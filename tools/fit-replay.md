# Replaying the effects and residuals of a linear model

Balanced and compact modes can store the `effects` and the `residuals`
of an `lm()` fit as the scalars of the steps that computed them, and
compute them again on read from the response and the QR matrix that the
fit also keeps. Set `RWS_FIT=0` to skip the trial. Fast and uncompressed
writes skip it. The reader always recognizes the layout. Only a file that uses it sets
feature bit 51, and only one with [corrections](#stream-layout) sets
bit 57, so older readers reject those files before restoring workspace
bindings.

## Why a replay gives the same bits

Both vectors have an element for each observation, in doubles that the
other encodings shorten little. `lm.fit()` and `lm.wfit()` get them from
LINPACK's `dqrsl`. With k the rank of the fit,

```
x = y, less the offset, times the square root of each row's weight
for j in 0 .. k-1:  t = -dot(v[j], x) / v[j][j];  x = x + t * v[j]
effects = x
x[0 .. k-1] = 0
for j in k-1 .. 0:  t = -dot(v[j], x) / v[j][j];  x = x + t * v[j]
residuals = x, over the square root of each row's weight
```

over rows j and on, where `v[j]` is column j of `fit$qr$qr` from its
diagonal down, with `fit$qr$qraux[j]` on the diagonal. Each update is one
call of `daxpy`, which works on every row by itself. A reader that has
the response, the matrix and the scalars `t` runs the same lines and
gets the same bits: 8 bytes a step where the vector takes 8 a row. The
QR matrix is usually a [replay](qr-replay.md) itself, of the model
matrix.

As for the QR matrix, how a step rounds depends on the BLAS that R was
using: R's own fuses the multiply and the add on arm64, and rounds the
product first on x86-64. The stream says which, and every reader has
both loops. A BLAS can do both in one call. OpenBLAS fuses the steps of
16 rows at a time on x86-64 processors with AVX2, and rounds the rows
left over at the end twice. Those rows are corrections.

The scalars are in the stream, so a reader needs no dot product. That
matters, because a BLAS sums one in whatever order suits it: R's own
goes from the first row to the last, and others keep many partial sums.
For a fit of 60,000 rows, a scalar of the second loop from OpenBLAS or
oneMKL is a median of 45 units in the last place from the sum in order,
and at times more than a thousand.

## What the writer looks for

The trial runs for a list with a name for each element, among them `qr`,
`effects` or `residuals`, and `y` or `model`. Nothing is asked of the
class: the fits of `lm()` and `aov()` are such lists.

1. `qr` is a list with `qr`, `qraux` and `rank`: a double matrix of at
   least 1,024 rows, and a rank of 1 to 256 that is below the number of
   rows. The steps are those of the first `rank` columns, which is where
   `dqrdc2` leaves the columns it kept in a fit of less than full rank.
2. The response is `y`, or the first column of `model` in a fit without
   it, in doubles or integers. `weights` and `offset` are used if the
   fit has them.
3. Each of these is a plain vector of as many rows, or a wrapper that R
   made around one when it changed an attribute, as `lm.fit()` does to
   the QR matrix of a fit that left a column out.
4. The first loop is run from the response, with the dot products summed
   in order, as R's own BLAS sums them. Each step leaves its own row as
   the effects have it, which pins its scalar to a double or a few, as a
   step of the [QR replay](qr-replay.md) is pinned. Among those, the one
   nearest the dot product is taken. If the first scalar is further from
   the dot product than any way of summing it could be, the trial ends:
   the vectors are then of another fit than these elements give, as the
   effects of a `glm()` are, which come from its working response.
5. If that gives the effects to the bit, the second loop is run, with
   its dot products for scalars. The way of rounding that gives the first
   step its scalar is tried first, then the other.
6. If neither way gives every element of both vectors, the BLAS was
   another one. The scalars are then found from the vectors, as described
   [below](#finding-the-scalars-without-the-blas).
7. A vector is written as a replay if its ordinary blocks would take
   more than the scalars and the corrections. No more than one row in
   eight is corrected. Either vector can be a replay without the other.
   But only the effects give the scalars of the first loop, so without
   them the residuals are a replay only if step 5 finds it. That is a fit
   that has no effects, or keeps them where a reader comes to them before
   it has what they follow from.

In the list that `lm()` returns, `residuals` and `effects` come before
`qr`, `model`, `weights` and `offset`. A reader computes a vector from
elements it has read, so the writer puts every element that the vectors
follow from ahead of them, with the marker that a data frame's moved
columns have ([feature bit 49](contexts.md#choosing-a-column-order)):
the elements from the first of those to the last of them, then the ones
from the earlier of the two vectors up to there. What follows the last
of them stays where it is. The list comes back in its own order.
`RWS_COLUMN_ORDER=0` does not turn this off, and `RWS_FIT=0` does.
[Looking the model matrix up](qr-replay.md#columns-looked-up-in-the-model-frame)
in the model frame then moves the matrix, and the two vectors with it,
behind that frame.

## Finding the scalars without the BLAS

A step changes its own row and the rows after it. So row i, of the first
k, is changed by steps 0 to i and by no other, in either loop: the
second takes its steps in reverse, and its row i is zero until step i.
Once the scalars of the steps before i are known, what the vector has in
row i says that of step i. A greater scalar leaves no less there, so
those that leave what is stored are a run of neighbouring doubles, which
bisection finds. Most runs are of one or two. Taken from the first row
on, the first k rows of the effects give the scalars of the first loop,
and those of the residuals give the scalars of the second.

Where a row allows more than one, the rows below the first k choose. The
search starts from the double nearest the scalar that the dot products
in order gave, or from the middle of the run where they gave none. The
writer replays up to 30,000 rows, spread evenly, and adds up how far
each is from what is stored, by its own size. Then it moves one scalar
at a time along its run, by half of the run at first and by less each
time, pins the scalars after it again, and keeps what brings the sample
nearer. It goes by that distance and not by how many rows differ, since
at first all of them can. A row counts for a share of 1e-8 of its size
at most, so that one the BLAS rounded otherwise does not outweigh the
rest.

Where the search starts matters for a fit that is all but exact. The
scalars of its last steps are of what the steps before them rounded off.
One of those that is a double away changes the later ones altogether, and
moving one scalar at a time then finds nothing nearer. Starting from the
middle of each run, the writer replayed neither vector of such a fit of
5,000 rows that OpenBLAS or Accelerate had computed.

This is done for steps that are fused and for steps that round twice,
and the nearer of the two is taken. The second is left out if the first
already gets at most a few rows wrong and the other nearly all. Then
both loops are run once over every row, and the rows that differ are
the corrections.

Moving the scalars is bounded at 8,192 steps on an element for each row
of the fit. A fit of a few columns takes a few of those.

## Stream layout

In place of the vector's length, the writer emits the varint
`UINT64_MAX - 14`, then:

- the length of the vector, as a varint;
- a flags byte: 1 if a step is fused, 2 for the residuals, 4 if the fit
  has weights, 8 if it has an offset, 16 for corrections;
- the number of steps, as a varint;
- the place of the QR matrix, of `qraux`, of the response and, with their
  flags, of the weights and of the offset;
- a double for each step of the first loop, and with flag 2 one for each
  step of the second, by column;
- with flag 16, a varint count of corrections, one or more, and for each
  the varint distance in rows from the one before it, from the first row
  for the first, and the 8 bytes of the element;
- the XXH64 of the bytes of the vector.

A place is a byte of how many positions, 1 to 4, and the positions as
varints: the first in the list being read, and each later one in the
list that the one before led to, counted from 0 in the list's own order.
`fit$qr$qr` is position 6, then 0. The reader has the elements of the
list it is reading, so a place needs no id, and an element that is
written nowhere else needs none either.

Flag 16 needs feature bit 57, which only a file that has corrections
sets, and which needs bit 51. The corrections of the effects are not used for the residuals,
which start from what the steps leave.

The reader checks the flags, that there are 1 to 256 steps and fewer
than the vector has elements, and that each place leads to a vector of
the type and length it needs that is no ALTREP object, which is how a
writer's vectors are read. It looks for an interrupt after each vector.
As for a QR matrix, the vector has a hash of its own: a reader whose
arithmetic gives another vector refuses it rather than return it.

The writer's trial looks at the flags that R notes an interrupt in
before each step. One ends the trial: the writer takes it there, and the
fit is written without a replay if R code that handles it resumes the
save.

## What a reader has when it computes

A replay is right only if the reader computes from what the writer
compared. Three things can come between them.

- **R code during the save.** A wrapper method, or the method of an
  ALTREP class, can change a vector by reference after the trial, or put
  another in its place, and can put either back before the replay is
  written. So the writer takes nothing from how things are by then. It
  sees each vector go out: a vector that the fit is replayed from has to
  go out as itself, with the hash that the trial had if the writer has
  got ready for R code since the trial. A response whose data went out
  with a wrapper around it is read as a wrapper, and never goes out as
  itself. The writer also sees what the list of the fit, the list of the
  QR matrix and the model frame write in each position that a place
  names, which has to be the element that the trial looked at. The
  vector to replay is compared by hash with what the trial had, if R
  code has run since.
- **A response that went out earlier.** The response is usually the
  column of a data frame that the workspace holds too, and went out with
  it. Each integer or double vector of 1,024 elements or more that has
  an id and is no matrix is noted as it goes out. When the writer next
  gets ready for R code, it takes the hash of each one noted since the
  last time, which is still what went out. A fit is replayed from such
  a vector only if no R code has run since, or the hash is what the
  vector has now. A save that runs no R code takes no hash. One that
  does hashes those vectors once, at ten gigabytes a second or so: 2% of
  a balanced save of `single_cell`, which has no fit.
- **R code during the load.** A reader computes from vectors in memory.
  Once it has handed something it read to other code, that code can
  reach those vectors and change them. So no fit is replayed after an
  object that a wrapper's `unwrap` method is given, or after one that R
  itself reads through a package's ALTREP class, which gets the state
  that was saved for it. Compiled functions that keep their source are
  read by R too, with the environment of the source file, but no
  package's code runs on that: they do not count, or a session that
  keeps source would replay nothing.

## Limits

- The first k rows of each vector give its scalars, so they have to be
  as the steps leave them, all rounded one way. A BLAS that took the first
  few rows of a call by themselves, and rounded them otherwise, would have
  some of its fits written with many corrections and others as before. None
  of those [measured](#other-blas) does.
- A BLAS that shares a call out among threads leaves rows over at the end
  of each thread's part. One that took 64 parts of 16 rows at a time, as
  OpenBLAS would with as many threads, was tried in place of the BLAS: fits
  of 12,000 to 200,000 rows had 232 to 1,522 corrections.
- A fit of more than a hundred columns or so can run into the bound of
  the search if it has few rows for them: one of 5,000 rows and 200
  columns that R's own BLAS did not compute is written as before. The
  two vectors are 1% of such a fit.
- Without its effects, a fit has its residuals replayed only if the BLAS
  sums in order: nothing else gives the scalars of the first loop.
- `lm()` with several responses keeps matrices, and `glm()` keeps the
  effects of its last iteration and residuals on another scale. Both are
  written as before.
- A fit with weights of zero has fewer rows in its QR matrix than
  observations, and is written as before.
- A weighted fit is replayed with the square root that IEEE 754
  defines, which is the processor's instruction on x86-64 and arm64. R's
  own `sqrt()` is one off in the last place under R before 4.6 on
  Windows, for about one argument in 4,000
  ([issue #627](https://github.com/kevinushey/rws/issues/627)): a
  weighted fit made there is replayed only if none of its weights is
  one of those.
- A fit of fewer than 1,024 rows saves too little to ask a reader for
  the feature.
- A fit whose QR matrix went out before it, because the workspace holds
  that matrix by itself too, is written as before: matrices are not
  noted as they go out. So is a fit whose list of the QR matrix, or whose
  model frame if the response is there, went out before it: the writer
  did not see what that list wrote in each position, and it can be a
  list that is still being written.
- A vector of the fit that the workspace holds by itself too, and that
  went out before the fit, is a reference in the fit and no replay.
- The elements that go ahead of the vectors are read ahead of them. A
  data frame's columns are moved only if nothing in them can run other
  code while the table is read; the elements of a fit are whatever the
  fit has, `terms` and its environment among them. If one of them is
  handed to other code by a reader (see above), and that code reaches
  the fit it is in and looks at it, it finds the fit without the vectors
  and the elements between them, where a read in the fit's own order
  would have had them. The writer learns of the hand-over when it writes
  the element, after the order is in the file: the vectors then go out
  as they are, in the other order all the same. No object tried does
  this. Ruling it out would take a look through all that such an
  element leads to, environments included, before the trial.
- R before 4.0 keeps the `effects` and `residuals` of an `lm()` without
  weights as ALTREP wrappers of the vectors it computed: `lm.fit()`
  copies a named response for each, and a shallow copy of a wrapper is a
  wrapper there. A wrapper is written as it is. Fits with weights, and
  those of `lm.fit()` called with a response that is no wrapper, are
  replayed there as under later versions.
- Every list with attributes is asked for an element named `qr`, by the
  one string that R keeps of a name. In `github_events`, which is parsed
  JSON, that is 1 to 2% of a balanced save.
- What a fit takes depends on the BLAS that computed it. What is read
  back does not: the writer compares its replay with each vector
  element by element, and the reader checks the hash.

## Measurements

[Issue #642](https://github.com/kevinushey/rws/issues/642), on R 4.6.1,
macOS arm64 (Apple M4 Pro), bundled Zstandard, R's own BLAS.
`tools/compare-builds.R` compared commit `e0632a9` with commit `c1022da`,
which ran the trial in balanced mode as well, on the 29 workspaces of
`tools/workspaces.R`. Bytes are of the whole workspace. Times are the fastest of nine in-memory writes and reads in
each of two runs of the tool, and the faster of the two.

Balanced mode:

| Workspace | Bytes before | Bytes after | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `flights` | 11,540,716 | 6,001,270 | 48.0% | 289 → 288 | 53 → 58 |
| `flight_models` | 13,028,934 | 11,788,714 | 9.5% | 392 → 373 | 69 → 75 |
| `diamonds` | 9,743,187 | 9,164,734 | 5.9% | 222 → 221 | 30 → 28 |
| `electricity` | 990,135 | 503,596 | 49.1% | 46 → 53 | 4.3 → 4.5 |
| `baseball` | 3,501,231 | 3,303,018 | 5.7% | 79 → 81 | 16 → 16 |

Compact mode:

| Workspace | Bytes before | Bytes after | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `flights` | 8,111,349 | 2,668,497 | 67.1% | 1,249 → 1,241 | 220 → 221 |
| `flight_models` | 9,365,543 | 8,217,531 | 12.3% | 1,390 → 1,367 | 242 → 243 |
| `diamonds` | 7,198,951 | 6,650,458 | 7.6% | 574 → 575 | 33 → 34 |
| `electricity` | 870,110 | 386,284 | 55.6% | 111 → 111 | 6.8 → 7.0 |
| `baseball` | 2,769,835 | 2,553,043 | 7.8% | 655 → 667 | 88 → 88 |

The other 24 workspaces came to the same bytes with both builds, and
every workspace came back as it was saved. Over all 29, balanced mode
went from 192,008,277 to 183,965,406 bytes, 4.19% less, and compact mode
from 156,271,951 to 148,431,976, 5.02% less. The `glm()` fits of
`flight_models` and `census_income` are tried and written as before.

A vector that is replayed is not compressed, which pays for the trial in
compact mode. Balanced mode compresses faster than the trial runs, as
`electricity` shows. The loads of `flights` and `flight_models` rise by
5 and 6 ms in balanced mode. `flight_models` rises by 5 ms in the
control too, where both builds are the same, and read in a process of
its own, the data frame and the two fits of `flights` took 36.0 ms
without the replay and 36.3 ms with it in balanced mode, and 125 ms
either way in compact mode.

By the criteria of the [scorecard](codec-scorecard.md), with two runs
that compare `e0632a9` with a second build of itself as the control:

| Mode | ms per MiB saved | Save p95 where under 1% is saved | Load | Limits |
| --- | ---: | ---: | ---: | --- |
| Balanced | 3.1 | +2.2% (control +1.3%) | +3.2% (control -0.1%) | 25, 3%, 5% |
| Compact | -1.3 | +1.1% (control +0.8%) | +0.1% (control +0.2%) | 250, 5%, 25% |

Balanced mode met its limits. The trial was left to compact mode at
first, all the same: this is the first layout that a reader computes from
other vectors it has read, balanced is the mode a save uses unless told
otherwise, and its figure for save times is the one nearest its limit.
Balanced mode has run it since the [scorecard](codec-scorecard.md) of
24 December 2026, where it met the limits again: −3.2 ms per MiB saved,
save times up by 2.8% at that percentile (control +2.1%), and loads 1.7%
faster.

Other work ran on the machine. The two runs by themselves gave +1.6%
and +3.0% for the save times of balanced mode, and two runs of the
commit before, `f715986`, +1.9% and +3.7%. The largest rise that every
run shows is `single_cell`, by 2 to 4% of a balanced save, for the
hashes described under
[What a reader has when it computes](#what-a-reader-has-when-it-computes).

The tool ran twice more at `974dd22`, which has the trial in compact
mode only and judges by what it saw go out, on a busier machine. In
balanced mode every workspace came to the bytes of `e0632a9`. In compact
mode the bytes were those above, at 5.8 ms per MiB saved, with save
times up by 2.3% at the 95th percentile where under 1% is saved, and
loads 2.1% faster in all. Two builds that do the same work in balanced
mode differed by 1.4% at that percentile in the same runs.

Files written on x86-64 Windows (R 4.6.1 and 4.5.1, Rtools 45 and 44,
R's own BLAS), of an `lm()` fit, a weighted one and one with an offset
of 20,000 rows after their data frame, had all six vectors replayed and
were read on arm64 as `readRDS()` read them. The fixture written on
arm64 is read there, with the steps of its `lm.fit()` fused in software.

## Other BLAS

`tools/qr-blas.R` also writes the elements of its three fits of 60,000
rows in compact mode, with and without this replay, and says which
vectors were replayed and how many elements were corrected. R 4.3.3 on
Ubuntu 24.04, on an Intel Xeon with AVX-512, where every fit now has
both vectors replayed
([issue #660](https://github.com/kevinushey/rws/issues/660)):

| BLAS | `lm()` | Weighted `lm()` | Corrections of each |
| --- | ---: | ---: | ---: |
| Reference 3.12.0 | 1,399,641 → 571,319 | 1,432,678 → 601,647 | 0 |
| ATLAS 3.10.3 | 1,399,689 → 571,317 | 1,446,829 → 615,793 | 0 |
| OpenBLAS 0.3.26 | 1,414,073 → 571,621 | 1,448,649 → 603,494 | 16 |
| OpenBLAS 0.3.26, code for SSE4.2 | 1,399,777 → 571,321 | 1,432,791 → 601,651 | 0 |
| BLIS 0.9.0 | 1,414,046 → 571,383 | 1,451,137 → 605,702 | 2 |
| oneMKL 2026.3 | 1,414,012 → 571,318 | 1,447,285 → 601,868 | 0 |

OpenBLAS had neither vector replayed before that: the rows at the end of
each call that it rounds otherwise were enough to rule a vector out.

R 4.6.1 on macOS arm64 (Apple M4 Pro), rws at `fa2bfac`:

| BLAS | `lm()` | Weighted `lm()` | Corrections of each |
| --- | ---: | ---: | ---: |
| R's own | 1,413,989 → 571,288 | 1,448,362 → 602,887 | 0 |
| OpenBLAS 0.3.34 | 1,413,957 → 571,287 | 1,447,334 → 601,838 | 0 |
| Accelerate | 1,413,843 → 571,287 | 1,447,432 → 602,003 | 0 |

Before that, at `c1022da`, OpenBLAS and Accelerate had only the effects
replayed there, in 994,849 bytes for the `lm()` fit.

Every fit came back to the bit, and the `glm()` fit took the same bytes
with and without, before and after. The tests ask for both vectors of
the fits that this session's BLAS computes, whichever it is, and of fits
computed in R arithmetic with dot products summed in four other ways and
with the steps of some rows fused.

An earlier attempt moved each scalar by up to six units in the last
place from the dot product summed in order, for as long as fewer sampled
rows differed. It found those of a fit of 2,000 rows and two columns,
and stalled for 60,000 rows, where the right ones are further away than
that. Taking the dot products of the session's own BLAS replayed all
four fits tried with OpenBLAS on arm64 and none with Accelerate, and
would replay no fit that another BLAS had computed.
