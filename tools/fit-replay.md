# Replaying the effects and residuals of a linear model

Compact mode can store the `effects` and the `residuals` of an `lm()`
fit as the scalars of the steps that computed them, and compute them
again on read from the response and the QR matrix that the fit also
keeps. Set `RWS_FIT=0` to skip the trial, or `RWS_FIT=1` to have
balanced mode run it too. Fast and uncompressed writes skip it. The
reader always recognizes the layout. Only a file that uses it sets
feature bit 51, so older readers reject those files before restoring
workspace bindings.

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
both loops.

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
4. The first loop is run from the response. Each step leaves its own
   row as the effects have it, which pins its scalar to a double or a
   few, as a step of the [QR replay](qr-replay.md) is pinned. Among
   those, the one nearest the dot product is taken. A scalar that is
   further from the dot product than any way of summing it could be ends
   the trial: the vectors are then of another fit than these elements
   give, as the effects of a `glm()` are, which come from its working
   response.
5. The second loop leaves nothing to pin a scalar by, since the steps
   after it change its row too. Its scalars are the dot products, summed
   in order and rounded as the steps are, which is what R's own BLAS
   computes.
6. A vector is written as a replay if every element comes out to the
   bit, and if its ordinary blocks would take more than the scalars. The
   way of rounding that gives the first step its scalar is tried first,
   then the other. Either vector can be a replay without the other.

In the list that `lm()` returns, `residuals` and `effects` come before
`qr`, `model`, `weights` and `offset`. A reader computes a vector from
elements it has read, so the writer puts every element that the vectors
follow from ahead of them, with the marker that a data frame's moved
columns have ([feature bit 49](contexts.md#choosing-a-column-order)):
the elements from the first of those to the last of them, then the ones
from the earlier of the two vectors up to there. What follows the last
of them stays where it is. The list comes back in its own order.
`RWS_COLUMN_ORDER=0` does not turn this off, and `RWS_FIT=0` does.

## Stream layout

In place of the vector's length, the writer emits the varint
`UINT64_MAX - 14`, then:

- the length of the vector, as a varint;
- a flags byte: 1 if a step is fused, 2 for the residuals, 4 if the fit
  has weights, 8 if it has an offset;
- the number of steps, as a varint;
- the place of the QR matrix, of `qraux`, of the response and, with their
  flags, of the weights and of the offset;
- a double for each step of the first loop, and with flag 2 one for each
  step of the second, by column;
- the XXH64 of the bytes of the vector.

A place is a byte of how many positions, 1 to 4, and the positions as
varints: the first in the list being read, and each later one in the
list that the one before led to, counted from 0 in the list's own order.
`fit$qr$qr` is position 6, then 0. The reader has the elements of the
list it is reading, so a place needs no id, and an element that is
written nowhere else needs none either.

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
  a balanced save of `single_cell` with `RWS_FIT=1`, which has no fit.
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

- With a BLAS that sums a dot product in another order than R's own,
  only the effects are replayed: the scalars of the second loop are then
  a few units in the last place from the ones that this writer computes,
  and the residuals are written as they are. That is OpenBLAS and
  Accelerate, among others: see [Other BLAS](#other-blas).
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
  JSON, that is 1 to 2% of a balanced save with `RWS_FIT=1`.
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

Balanced mode, which now writes these bytes with `RWS_FIT=1`:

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

Balanced mode met its limits. The trial is on in compact mode only for
now, all the same: this is the first layout that a reader computes from
other vectors it has read, balanced is the mode a save uses unless told
otherwise, and its figure for save times is the one nearest its limit.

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
vectors were replayed. R 4.6.1 on macOS arm64 (Apple M4 Pro), rws at
`c1022da`:

| BLAS | `lm()` | Weighted `lm()` | Replayed |
| --- | ---: | ---: | --- |
| R's own | 1,413,988 → 571,287 | 1,448,361 → 602,886 | effects and residuals |
| OpenBLAS 0.3.34 | 1,413,956 → 994,849 | 1,447,333 → 1,025,337 | effects |
| Accelerate | 1,413,842 → 994,849 | 1,447,431 → 1,025,502 | effects |

Every fit came back to the bit, and the `glm()` fit took the same bytes
with and without. The tests ask for both vectors, and for a size, only
of fits that R's own BLAS computed and of the fits that
`tests/fixtures/values.R` computes in R arithmetic; with another BLAS
they ask that a fit comes back to the bit in no more bytes.

Taking the scalars of the second loop from the dot product of the
session's own BLAS replayed the residuals of all four fits tried with
OpenBLAS, and of none with Accelerate. Moving each scalar by up to six
units in the last place for as long as fewer sampled rows differ, as the
QR replay settles its scalars, found them for a fit of 2,000 rows and
two columns and for none of 60,000 rows. Neither is in the writer.
