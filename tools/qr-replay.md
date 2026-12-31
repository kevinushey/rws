# Replaying the QR matrix of a linear model

Balanced and compact modes can store the QR matrix that `lm()` and `glm()` keep as the
model matrix it was computed from, and compute it again on read. Set
`RWS_QR=0` to skip the trial. Fast and uncompressed writes skip it. The reader always recognizes the
layout. Only a file that uses it sets feature bit 42, so older readers
reject those files before restoring workspace bindings.

## Why a replay gives the same bits

`fit$qr$qr` has a row for each observation and a column for each
coefficient, in doubles that the other encodings shorten little: a row
dictionary does where rows repeat, or where they are alike in their
first columns. R computes it with LINPACK's `dqrdc2`. Below the first p rows,
column k of the result is

```
a = x[, k]
for l in 0 .. k-1:  a = a + t[l, k] * qr[, l]
qr[, k] = a * (1 / -qr[k, k])
```

where `x` is the model matrix, with each row multiplied by the square
root of its weight in a weighted fit, and `t[l, k]` is one scalar per
step. Each line is one call of `daxpy` or `dscal`, which work on every
row by itself. A reader that has `x`, the scalars and the first p rows
runs the same lines and gets the same bits. A model matrix is mostly
indicators, whole numbers and decimals, which the numeric blocks pack
far below 8 bytes an element.

How a step rounds depends on the BLAS that R was using. R's own BLAS
fuses the multiply and the add on arm64, and rounds the product first
on x86-64. The stream says which, and every reader has both loops.

## What the writer looks for

The trial runs for a double matrix with 2 to 256 columns and at least
1,024 rows below the first p. It needs nothing but the matrix: no class,
no name, and no other part of the fit.

1. Each Householder step of `dqrdc2` scales a column to length 1 from
   its diagonal down. A matrix in which some column is longer than 1
   below its diagonal is not a QR matrix. This rules out most other
   matrices within a few rows.
2. The product Q R gives each column of the model matrix to within
   rounding. A column is known to the bit if it is decimals of up to six
   places: for some number of places, every element below the first p
   rows, times that power of ten, is within 0.01 of a whole number, and
   within a millionth of the column's largest element times that power.
   It is also known if it is within a millionth of a vector with as many
   rows that the stream already holds as a
   [derived key](columns.md): a predictor that is no decimal is often a
   column of a data frame written before the fit. That is a millionth of
   each element, and for the small ones of 1, or of the column's largest
   element if that is less. Last come the
   [polynomial contrasts](#polynomial-contrasts) of a factor in the model
   frame. Only the rows below the first p are compared, since no reader
   uses the others. Any other column is written as it is.
3. If the first column is no decimal, each row may have a scale: the
   element that the first column's last step divided. Up to three
   doubles give the stored element. The columns after the first are then
   tried with each row divided by its scale. Where two candidates are
   left for a row, the one that more columns replay with is kept.
4. The scalars of a column are pinned by its rows above the diagonal.
   Each step of `dqrdc2` leaves in its own row what it computed there:
   what the steps before it left, plus the scalar times the element that
   the reflection keeps on its diagonal. The stored element allows the
   scalar one double, or a run of a few, whatever order the BLAS summed
   the dot product that gave it in. That needs the first p rows of the
   model matrix too, which scales leave unknown, and the kept element of
   each reflection before it, which a column gives once its own steps are
   pinned, whether it is replayed or not.
5. Where a run has more than one double, the scalar is taken as
   `dqrdc2` computed it: minus the dot product of the column, as the
   steps before it left it, with the reflection, divided by the kept
   element. R's own BLAS sums a dot product in order and rounds it as it
   rounds a step, and the writer does the same, which gives the scalars
   to the bit. A BLAS that sums in another order can have taken another
   double of the run. Where the rows below the diagonal then show it,
   rounds of trials let the sampled rows choose: each step with a run
   tries in turn the doubles up to eight places either side of its
   scalar, the steps after it are pinned again, and whatever gets fewer
   rows wrong is kept.
6. Pinned scalars are kept where they replay every row, the sign of each
   zero included: `dqrdc2` skips a step whose scalar is zero, and a
   replay does not. Otherwise, as in a weighted fit, the scalars come
   from least squares over a sample of up to 30,000 rows, then rounds of
   least squares on what the last round left, then moves of one scalar
   at a time by a few units in the last place, and the pinned ones are
   kept where they get no more rows wrong. One factorization of the
   sample serves every column. Every row is counted, as a column of the
   model matrix whose first row is a decimal of more places than the
   rows below it can have pinned scalars that get the sampled rows right
   and others wrong, or the other way round. A column whose scalars were
   counted on every row is replayed where no more than one in eight is
   wrong, whatever share of the sample that is.
7. The first column whose steps fit one way of rounding and not the
   other decides between the two. An indicator after an intercept fits
   both, so the trial keeps looking. The two are compared by the sample,
   which can hold none of the rows where they part: a column that only
   the rows it leaves out tell apart can then be written as it is.
8. Rows that the replay still gets wrong are written as corrections: the
   distance in rows from the last one and the 8 bytes of the element. A
   BLAS that computes a few rows differently costs those rows. A column
   with more than one row in eight wrong is written as it is.

The sample spreads at most 262,144 matrix elements, or 524,288 where
the first column below the first p rows has few different values.
For a fit with an intercept, those values give the scales of the rows
up to a multiplier. With few weights a smaller sample can miss the
rows that tell two scalars apart and cost whole columns. The writer
looks for more than four different values among up to 2,048 rows of
that column, spread over the first 524,288 below the first p.

Those rows are spread evenly over the ones that a single scale gives,
which can leave out every row of a rare level of a factor. Its indicator
is then zero in the sample, or a sum of the columns before it. Least
squares has no scalar for it, and no later column of the fit can be
replayed. So the sample also has, on top of the spread rows, up to one
row for each column: the one where its reflection weighs most. That is a row of the level. Where the scales of
all of them are uncertain, which the sample otherwise leaves out, it is
one of those: a row that weighs more than four times as much as any
certain one. It is taken with the least of its scales, and what that is
off by the moves can still mend.

A matrix none of whose first four columns can be replayed is given up.
Otherwise a matrix with columns as short as a reflection's, such as one
of small probabilities, would cost as much to rule out as it would to
factor. The limit also gives up a fit whose first four columns are all
unknown, as one without an intercept that starts with four spline terms
would be.

The search for scalars takes most of the trial's time, and a fit to a
factor of many levels has no use for it: its matrix has few different
rows, and a replay writes the first p rows and a scalar for each pair of
columns, whatever they hold. So for a matrix of 8 columns or more whose
sampled rows have at most four different ones for each column, the [row
dictionary](matrix-rows.md) is planned before the search. What it takes,
or what the ordinary blocks do if they take less, is then the most that
a replay may come to. A column takes at least its scalars or, written as
it is, its blocks. Where those and the first p rows are already too
much, there is no search. Otherwise it ends at the first column where
the least that the columns can take is over the limit: for those so far,
what neither the other way of rounding nor another choice of the scales
can bring down, so a row that is still wrong does not count, and for
those to come, the scalars or the blocks. The limit is on the size that
the writer estimates, by which it has always chosen between the two, so
to end there makes the same choice as to go on. The steps that moving
scalars gets are another matter: they are fewer the closer the two are,
and a replay that would come out a little smaller can be missed. A
narrower matrix is searched in less time than its dictionary takes,
so the replay goes first. When the replay takes less than one bit
per row, only matrices with few different rows in the sample get a
[row dictionary trial](matrix-rows.md#when-the-trial-runs).

The replay is written only if it is smaller than the ordinary blocks.
Those are measured first, as far as the most that the replay can come
to, and then the columns that the replay leaves as they are, until they
bring it to what the ordinary blocks take. What the replayed columns
take by themselves does not decide it: a column of two values packs into
a bit an element by itself, and not in a block that it shares with a
column that does not pack.
A [row dictionary](matrix-rows.md), for the matrix or for all its values
as one column, is written instead where that is smaller still. For the
matrix of a `glm()` fit a dictionary of its rows must also save more
than the [vectors that only the replay gives](glm-vectors.md#what-the-writer-looks-for)
would take.

## Columns looked up in the model frame

A column of the model matrix that stands for a factor has one value for
each level, whatever the contrasts, and `fit$model` has the factor. Such
a column is stored as those values
([issue #694](https://github.com/kevinushey/rws/issues/694)): the reader
numbers the different values of the factor in the order that it first
has them, and gives each row the value of its number. An intercept is
one too, of any factor. Set `RWS_QR_LOOKUPS=0` to write the columns as
vectors. A file with such a column sets feature bit 59, and so does one
with a fit that was put in order for it, below, and then had none.

The writer finds the columns of the model matrix as above, and then
compares each with every factor of the frame, the one that the last
column was looked up in first. The names, the contrasts and the terms
have no say. A factor is a column of the frame after the first, which is
the response, that is a factor, strings or logicals, and has at most 256
different values. A frame gives up to 32 of them.

`lm()` and `glm()` put `model` behind `qr`, and a reader has to have the
frame first. The writer therefore moves the matrix to right behind the
frame. The vectors that are [replayed from it](fit-replay.md) or
[computed from it](glm-vectors.md) follow the matrix, and all else keeps
its order. That matters in two places. The call can hold the data, as it
does after `do.call(lm, list(formula, data))`, and a frame that lost rows
to missing values is then written as which rows of the data it has. And
the `y` of a `glm()` fit has the numbers of the frame's response.

A frame can also follow from the matrix. A `glm()` fit then keeps its
order, and nothing is looked up:

- if the frame has `(weights)`, which are nearly the scales of the
  matrix over the weights of the fit;
- if the fit has no `y` and its response is in doubles, which the
  residuals give with the matrix;
- if the rows of the matrix have at most four different ones for each
  column, as with nothing but factors in the model. The row dictionary
  of the matrix has their combinations then, for the scales and the
  frame alike.

What a reader has of a factor must be what the writer numbered. A factor
that changes while the fit is written, as other code that a save runs can
do, is looked up only if it still has what went out. Strings are left
alone where the reader could get fewer different ones, which takes a
string that is not ASCII and not marked with its encoding.

### Polynomial contrasts

R gives an ordered factor the contrasts of `contr.poly()`, whose numbers
are no decimals, and Q R is not near enough to tell them to the bit: the
mean of a level can be thousands of units in the last place off. But they
follow from the number of levels alone. The writer computes them as R
does ([issue #697](https://github.com/kevinushey/rws/issues/697)), with
`dqrdc2` and `dqrqy`, the routines behind `qr()` and `qr.qy()`, and takes
a column that is within a millionth of one of them to be that one. The
replay then shows whether it is, as for any other column. The file has
the numbers themselves, so a reader computes no contrasts.

This takes a factor whose integers are all of those from 1 to the number
of its levels, at least 2 and at most 95. `lm()` and `glm()` drop unused
levels, so theirs are. The class does not matter: a factor that is not
ordered can have these contrasts as well.

The last bits depend on the BLAS and on the machine. So a fit that was
made on one setup and is saved on another, after it was loaded from a
file, can have contrasts that differ in them from those that the writer
computes. The replay then gets too many rows wrong, and the column is
written as it is. To be done with such a column early, the writer does
not go on to move its scalars by a few units in the last place where more
than half of the sampled rows are still wrong before that.

What this leaves:

- Other contrasts whose numbers are no decimals of up to six places, as
  `contr.poly()` gives for scores that are not evenly spaced.
- An ordered factor that comes first in a fit with few different weights.
  Few different rows then tell the scalars, and the search for them can
  end on others.
- An interaction, unless it is a function of one of its factors.
- `lm(..., model = FALSE)`, and a matrix that is saved by itself.

## Stream layout

In place of the vector's length, the writer emits the varint
`UINT64_MAX - 10`, then:

- the rows and columns, as varints;
- a flags byte: 1 if a step is fused, 2 if rows have scales, and under
  feature bit 52 two more for the matrix of a `glm()` fit: 4 if a
  multiplier for each column follows the scales, and 8 if a reader
  keeps the scales ([glm-vectors.md](glm-vectors.md#stream-layout));
- a byte for each column: 0 if it is written as it is, 1 if replayed,
  and under feature bit 59 also 2 if replayed from a column that is
  looked up;
- if any is looked up, the position of the model frame in the fit, and
  for each that is, the column of the frame and the number of different
  values in it, all as varints;
- the first p rows, as p × p doubles in column order;
- the scalars of each replayed column k, k of them;
- for each column that is looked up, the double of each different value;
- with scales, the scale of each row below the first p, as a vector is
  written: the count and the doubles, or a one-column row dictionary;
- for each column in order, its doubles below the first p rows if it is
  written as it is. Otherwise all n doubles of that column of the model
  matrix, unless it is looked up, the number of corrections, and the
  corrections;
- the XXH64 of the bytes of the whole matrix.

The doubles are payloads for the numeric blocks. A column of the model
matrix has every row, though the reader does not use the first p, so
that its blocks can be predicted from an earlier vector with as many
rows, as the columns of a data frame are. Only the whole matrix enters
the prediction histories. The row scales can use a
[shared dictionary](matrix-rows.md#sharing-a-dictionary-across-vectors).
An independent dictionary of scales up to 512 KiB takes a slot just as
a vector's dictionary does.

The matrix is then `fit$qr$qr`, and the frame an element of the list two
levels up from it, which the reader has open. Where the frame goes out
ahead of the matrix anyway, that list is written as it would be without
lookups. Otherwise it has its length as the varint `UINT64_MAX - 19`, the
length, and a byte for each element with its place in the list, in the
order that they are written. The marker of a
[reordered data frame](contexts.md#choosing-a-column-order) moves one run
of columns, and a fit can need more than one.

The reader checks the shape before allocating, the flags, the column
bytes, and that the corrections of a column are in rising rows. It checks
that a column to look up in is a vector of strings, integers or logicals
with as many elements as the matrix has rows, and as many different ones
as the stream says. It runs
k steps on each element of column k, so it looks for an interrupt after
each column. The limit of 256 columns bounds that work at what a fit
with as many coefficients takes.

The digest at the end of a file covers the bytes that were stored. It
cannot say that a reader's arithmetic gave the matrix they stand for,
and the check of the loops below tries one product. So the matrix has a
hash of its own, and a reader that computes another matrix refuses it
rather than return it. Hashing the 22 MB matrix of a fit took under
1 ms on an Apple M4 Pro.

## Limits

- `qr(x, LAPACK = TRUE)` keeps other reflections, and is written as
  before.
- In a fit of less than full rank, `dqrdc2` moves the columns it
  rejects to the end. The columns before them are replayed, and the
  moved ones are written as they are.
- A loop must round as IEEE 754 says: a fused step with one rounding,
  the other with two. The writer and the reader check each of their own
  loops on a product that only exact arithmetic gets right. A reader
  checks the one that the stream's flag names. If it fails, other code
  can have changed the rounding mode or have subnormals flushed to
  zero, so the reader goes on in the default mode, puts the caller's
  back at the end, and refuses the matrix only if the loop fails there
  too. A writer tries only the ways of rounding whose loops pass, and
  does not write the layout if neither does, as with fast-math. On
  x86-64 the fused loop is compiled for FMA instructions, by GCC, clang
  and MSVC alike, and used where the processor has them, which it asks
  at run time. Without them it uses a copy of musl's `fma()`, not the C
  library's: mingw-w64's, which Rtools links, rounds twice, and UCRT's
  gives +0 for a product that rounds to -0 plus +0, which the check
  cannot see. A build for another processor calls `fma()`, and uses the
  copy if that fails the check. The copy matched the FMA instruction on
  2.5 billion triples on arm64, 1.5 billion on x86-64 Windows built by
  GCC, and 300 million each built by MSVC and clang-cl. It is about 40
  times slower: reading the matrix of a fit of a million rows and ten
  columns took 0.43 s, against 0.011 s with the instruction. The loop
  that rounds each product before it adds it has a copy for AVX on
  x86-64, chosen at run time in the same way
  ([issue #785](https://github.com/kevinushey/rws/issues/785)). It takes
  four rows where the baseline's SSE2 takes two, and gives the same bits.
- Where the scalars are not pinned, they are not always found: in a fit
  with scales, and after a column that is not known. Least squares gives
  them to within a few units in the last place, and the search that
  follows moves one scalar at a time. It has least to go by in a fit
  that starts with the indicators of one factor, where the rows fall
  into as few patterns as a column has scalars. A fit of 26,000 rows and
  30 columns that starts with 27 such indicators takes as little as the
  same fit with them last when its scalars are pinned. Found by the
  search, two or three of its columns were written as they are, and
  which ones depended on the optimization level that the writer was
  compiled at. A weighted fit of the same model, with four weights,
  takes the search: in two draws it took 1.17 and 1.03 times the bytes
  of the fit with its indicators last with R's own BLAS on macOS arm64,
  and 2.56 and 1.46 times on x86-64 Windows. With OpenBLAS and
  Accelerate on arm64, the search also lost columns of the fits with
  their indicators last, which took up to 2.9 times what R's own BLAS
  gave. Such a column takes its 8 bytes a row, and the matrix is read
  back to the bit as any other.
- What a matrix takes depends on the BLAS that computed it, on the
  machine where the model was fitted, since a replay repeats that
  arithmetic. What is read back does not: the reader runs its own loops,
  and the writer compares its replay with the matrix element by element.
  A BLAS that rounds some rows of a step in neither of the two ways
  costs those rows as corrections, and one that does so for most rows
  of a column has that column written as it is. The tests therefore ask
  for a replay, and for a size, only of fits that R's own BLAS computed
  (`own_blas()` in `tests/suite/helper.R`), and of the matrices that
  `tests/fixtures/values.R` computes in R arithmetic. With another BLAS
  they ask that a fit comes back to the bit in no more bytes than
  without the replay. The Ubuntu check jobs run with OpenBLAS, which is
  the system BLAS that R is installed with there (0.3.32 on x86-64, and
  0.3.26 under R 3.6). They passed while the tests still asked for a
  replay and a size of every fit. [Other BLAS](#other-blas) has the
  tests and the sizes with the reference BLAS, ATLAS and MKL.
- Moving one scalar at a time costs most where it helps least: a column
  of k steps that no move mends costs its sampled rows times the square
  of k. The moves of a matrix are therefore given 64 steps on an element
  for each of its elements and each of its columns, 64 times what
  factoring it took. Past the limit a column keeps the scalars that
  least squares gave it. The trials between the doubles of a pinned run
  take from the same budget.
- The moves of a column are also given no more than 12,000 steps for
  each byte that they can save, each time that its scalars are looked
  for: once, or for both ways of rounding until one is decided on
  ([issue #819](https://github.com/kevinushey/rws/issues/819)). What
  they can save is the corrections of the rows that are wrong or, where
  those are too many for the column to be replayed, what its ordinary
  blocks take. The moves of a matrix that a dictionary holds get no more
  for each byte that the least a replay can take is under that
  dictionary. That least has the scalars of the columns to come too, so
  a trial that cannot win ends sooner. The moves are judged on up to
  1,000 rows that are wrong and as many others. A column that would
  still not be replayed gets a second and a third go, on the rows that
  the last one left. A go can leave more of the sample wrong than it
  found, so the best scalars of all are kept. Before, it was one go on
  5,000 rows of each kind, whatever there was to save.
- Ordinary fits reach the limit too
  ([issue #622](https://github.com/kevinushey/rws/issues/622)): at
  20,000 rows, weighted `lm()` fits and `glm()` fits from about 60
  columns, and unweighted fits that OpenBLAS computed. Since issue #819
  a weighted fit of 60 columns takes half of the limit, and one of 100
  still reaches it. A weighted fit of 250 columns that `lm()` computed in
  0.7 s took 9.4 s to save, against 0.11 s without the trial, and still
  does. So the trial looks for an interrupt wherever the search is
  charged for steps, and once a column, and an interrupt ends the save
  there. Under an R whose flags rws cannot find, the trial runs to its
  end.
- A fit to a factor of many levels no longer reaches it
  ([issue #676](https://github.com/kevinushey/rws/issues/676)), as a
  dictionary of its rows ends the search. A fit with many columns and
  more than four different rows for each, as one with a continuous
  predictor as well, is searched as before. With the rare levels in the
  sample, more columns of a `glm()` fit to such a factor can be replayed,
  and the search ends later: of 8,000 rows and 100 levels, a save takes
  0.16 s on an M4 Pro where it took 0.02, for the same bytes.
- The size that the writer estimates for a replay takes the first p rows
  as doubles that do not pack. Those of a fit to factors do, so a
  dictionary can be written where the replay would have taken less: for
  the matrix of 200 columns [below](#measurements), 366,959 bytes where a
  replay takes 257,996, in balanced mode. The estimate was the same
  before the dictionary ended the search.
- The trial took from half as long as `qr()` does on the same matrix, in
  `electricity`, to five times as long, in `census_income` and
  `baseball`. It works in the writer's scratch space, or in a second
  one if that has the plan of a dictionary. In those measurements the
  trial took six doubles for each row, up to 8 MiB for the sample and
  its factorization, and 80 kB a column for the rows that the scalars
  are settled on, now 16 kB.
  A sample of 100,000 rows took four times that for the sample, and
  saved at most 300 bytes more on a workspace below. Where the first
  column has many values, the sample and its factorization now take at
  most 4 MiB together ([issue #834](https://github.com/kevinushey/rws/issues/834)),
  and 5 MiB at 256 columns with the heavy rows.

## Measurements

[Issue #459](https://github.com/kevinushey/rws/issues/459), on R 4.6.1,
macOS arm64 (Apple M4 Pro), bundled Zstandard, compact mode.
`tools/compare-builds.R` compared commit `8c1d54a` with commit `2543b9d` on
the workspaces of `tools/workspaces.R`. Bytes are of the whole
workspace. Times are the fastest of seven in-memory writes and reads.

| Workspace | Bytes before | Bytes after | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `flights` | 21,238,346 | 9,634,240 | 54.6% | 842 → 1,316 | 75 → 95 |
| `flight_models` | 15,635,910 | 11,004,173 | 29.6% | 1,023 → 1,768 | 91 → 112 |
| `census_income` | 11,885,891 | 2,448,385 | 79.4% | 210 → 613 | 17 → 20 |
| `baseball` | 5,948,973 | 3,385,268 | 43.1% | 441 → 704 | 37 → 37 |
| `electricity` | 1,769,134 | 937,815 | 47.0% | 83 → 142 | 3.4 → 4.9 |
| `health_survey` | 3,065,944 | 2,970,368 | 3.1% | 1,785 → 1,809 | 20 → 20 |
| `diamonds` | 7,295,134 | 7,295,134 | 0.0% | 536 → 549 | 34 → 34 |

The other 21 workspaces came to the same bytes with both builds. Over
all 28, compact mode went from 246,125,744 to 216,961,795 bytes, 11.8%
less. Balanced mode, which did not try the replay
by default then, wrote the same bytes as before for these seven. `diamonds` kept
its row dictionary: its predictors are a logarithm and the contrasts of
an ordered factor, which no vector in the workspace holds, so only the
intercept would have been replayed. The writer has computed
[those contrasts](#polynomial-contrasts) since.

The QR matrices alone, written by themselves:

| Matrix | Rows × columns | Bytes before | Bytes after |
| --- | ---: | ---: | ---: |
| `flights`, `lm()` | 300,326 × 21 | 11,412,017 | 897,491 |
| `census_income`, `glm()` | 24,129 × 57 | 9,720,304 | 369,522 |
| `flight_models`, `glm()` | 300,326 × 18 | 5,157,305 | 1,484,106 |
| `baseball`, `lm()` | 11,358 × 34 | 2,590,758 | 180,986 |
| `electricity`, `lm()` | 35,088 × 27 | 892,492 | 106,545 |
| `health_survey`, `svyglm()` | 4,932 × 4 | 136,814 | 43,523 |

In a workspace a matrix can take less than it does alone. Two columns
of the `baseball` fit are averages that are no decimals. Alone they are
written as they are, and the matrix saves 2,409,772 bytes. After the
data frame that holds them, they are taken from it, and the workspace
saves 2,563,705.

Files written on arm64 were read on x86-64 Windows (Rtools 45, gcc
14.2), and the reverse, for an `lm()`, a weighted `lm()` and a
binomial `glm()` of 60,000 rows: every matrix came back with the bits
it was written from. [Other BLAS](#other-blas) has what such fits take
when another BLAS computed them.

[Issue #479](https://github.com/kevinushey/rws/issues/479) computed the
scalars where they can be. The fit of 26,000 rows and 30 columns from
the limits above, with its 27 indicators first and last, and three
other draws of it. Bytes are of the matrix alone, with no attributes,
and times are of one save, before and after.

| Seed | Indicators | Bytes before | Bytes after | Save s |
| ---: | --- | ---: | ---: | ---: |
| 461 | first | 148,388 | 100,940 | 0.18 → 0.08 |
| 461 | last | 102,404 | 102,404 | 0.09 → 0.07 |
| 1 | first | 176,425 | 100,966 | 0.21 → 0.08 |
| 1 | last | 102,484 | 102,484 | 0.09 → 0.07 |
| 2 | first | 204,841 | 100,886 | 0.21 → 0.08 |
| 2 | last | 106,510 | 102,459 | 0.09 → 0.07 |
| 3 | first | 147,236 | 100,838 | 0.17 → 0.08 |
| 3 | last | 106,657 | 102,488 | 0.09 → 0.06 |

On x86-64 Windows, with R 4.6.1's own BLAS, which rounds a step twice,
each matrix came to within 3 bytes of the numbers after. With OpenBLAS
and with Accelerate, both builds wrote the same bytes for seeds 461
and 2.

The `lm()` matrix of `tools/qr-blas.R` ([Other BLAS](#other-blas))
starts with an intercept and the four indicators of a factor. With R's
own BLAS it went from 171,361 bytes to 169,004 on macOS arm64, and from
191,084 to 169,004 on x86-64 Windows, where its fifth column had been
written as it is. Its other two matrices are of weighted fits, and with
Accelerate and OpenBLAS each of the three took the bytes it took before.

`tools/compare-builds.R` compared commit `ccc27ee` with commit
`eed512c`: all 29 workspaces came to the same bytes. In both orders of
the builds, compact saves of `electricity` took 8 to 9% less time, of
`baseball` 2% less and of `flight_models` 1 to 2% less, and of `flights`
1.6 to 2.0% more: its dot products run over all 300,326 rows, of which
least squares sampled 24,966. The others were within 2.5%, on a machine
busy with other work.

A second change for issue #479 pinned the scalars by the rows above the
diagonal, which serves every BLAS. The same draws, computed with
OpenBLAS 0.3.34 and with Accelerate on macOS arm64, before (commit
`4cd2cad`) and after:

| BLAS | Seed | Indicators | Bytes before | Bytes after | Save s |
| --- | ---: | --- | ---: | ---: | ---: |
| OpenBLAS | 461 | first | 240,572 | 100,818 | 0.21 → 0.09 |
| OpenBLAS | 461 | last | 102,404 | 102,404 | 0.09 → 0.07 |
| OpenBLAS | 1 | first | 199,108 | 101,231 | 0.22 → 0.11 |
| OpenBLAS | 1 | last | 102,484 | 102,484 | 0.09 → 0.07 |
| OpenBLAS | 2 | first | 169,469 | 100,808 | 0.18 → 0.11 |
| OpenBLAS | 2 | last | 102,459 | 102,459 | 0.09 → 0.07 |
| OpenBLAS | 3 | first | 176,952 | 100,825 | 0.20 → 0.08 |
| OpenBLAS | 3 | last | 118,233 | 102,488 | 0.10 → 0.07 |
| Accelerate | 461 | first | 181,573 | 100,829 | 0.20 → 0.11 |
| Accelerate | 461 | last | 102,404 | 102,404 | 0.08 → 0.07 |
| Accelerate | 1 | first | 194,477 | 101,211 | 0.21 → 0.11 |
| Accelerate | 1 | last | 102,484 | 102,484 | 0.08 → 0.07 |
| Accelerate | 2 | first | 191,941 | 100,834 | 0.21 → 0.10 |
| Accelerate | 2 | last | 102,459 | 102,459 | 0.09 → 0.07 |
| Accelerate | 3 | first | 239,617 | 100,812 | 0.22 → 0.09 |
| Accelerate | 3 | last | 108,027 | 102,488 | 0.09 → 0.07 |

With seed 461 and OpenBLAS, the matrix had not been replayed at all:
eight of its columns were written as they are, and the ordinary blocks
came under that. Where pinned scalars left rows of a column wrong, least
squares was tried as well, and found no better ones for any of these
matrices. With OpenBLAS and Accelerate, that took up to a seventh of the
limit on moves in a fit with its indicators first, and up to 0.03
seconds of its save. With R's own BLAS, each matrix took the bytes it took
before, on macOS arm64 and on x86-64 Windows. So did the weighted fits
of the limits above, with each of the three. With OpenBLAS the `lm()`
matrix of `tools/qr-blas.R` went from 187,742 bytes to 168,755, what R's
own BLAS gives. The test of `tests/suite/test-qr.R` computes a fit of
4,100 rows that starts with the 19 indicators of a factor, in R
arithmetic, with its dot products summed in four lanes: it went from
29,636 bytes to 18,605, against 18,604 for the same fit summed in order.

Balanced mode has tried the replay by default since. At `63989a4f` it was
compared with `RWS_QR=0` on the 29 workspaces, seven saves and loads
each, two workspaces at a time. The files came to 192.0 MB instead of
221.5, 13.3% less. The other 23 came to the same bytes.

| Workspace | Bytes before | Bytes after | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `census_income` | 12,070,957 | 2,618,711 | 78.3% | 71 → 282 | 14 → 15 |
| `flights` | 23,555,732 | 11,540,584 | 51.0% | 203 → 291 | 49 → 53 |
| `electricity` | 1,851,449 | 992,719 | 46.4% | 36 → 48 | 3.0 → 4.1 |
| `baseball` | 6,068,369 | 3,500,934 | 42.3% | 61 → 81 | 19 → 19 |
| `flight_models` | 17,487,210 | 13,028,875 | 25.5% | 218 → 387 | 57 → 63 |
| `health_survey` | 3,520,033 | 3,427,211 | 2.6% | 126 → 125 | 10 → 10 |

That is 19 ms for each MiB saved, and 2.2% more time to save at the 95th
percentile of the workspaces that it barely changes. Both are within what
[the scorecard](codec-scorecard.md) proposes for balanced mode, 25 ms and
3%. `diamonds` pays the most of those, 4% of its save: only the intercept
of its fit can be replayed, which comes within 2% of the ordinary blocks,
so both are measured in full before a row dictionary takes the matrix.

On x86-64 Windows (AMD Ryzen 9 5950X, Rtools 45, gcc 14.2) the trial
costs more. gcc at `-O2` makes vector code of a loop over rows only where
it knows the count, and its C library takes a call for `nearbyint()`,
which was half of the trial there. At `b8e50c77` the steps of a replay
and the sums behind a column take four rows at a time, and a column is
rounded to decimals without the call. Three of the workspaces then saved
as follows, fastest of nine; before, with the replay, they took 860, 216
and 243 ms.

| Workspace | Save ms | Load ms |
| --- | ---: | ---: |
| `census_income` | 129 → 412 | 29 → 31 |
| `baseball` | 91 → 146 | 25 → 27 |
| `electricity` | 47 → 72 | 5.9 → 6.9 |

That is 30 ms for each MiB saved, over the 25 that the scorecard
proposes; the other workspaces were not measured there. Most of what is
left is least squares, whose sums are added in order: adding them in
lanes would be faster, and would find other scalars.

[Issue #676](https://github.com/kevinushey/rws/issues/676) had the
dictionary end the search. Commit `78d0623` and the change, on macOS
arm64 with R 4.6.1, each fit written to memory by both builds in turn in
one process, the fastest of seven, or of two for a save over half a
second. `g` is a factor of the levels given, in 8,000 rows where no other
number is. The bytes are of the whole fit, and are the same before,
after, and with `RWS_QR=0`; the last column has the time with that.

| Fit | Mode | Bytes | Save ms, R's own BLAS | Save ms, OpenBLAS | `RWS_QR=0` |
| --- | --- | ---: | ---: | ---: | ---: |
| `lm(y ~ g)`, 10 levels | balanced | 135,863 | 4.6 → 5.2 | 7.9 → 5.7 | 3.9 |
| | compact | 66,110 | 5.6 → 5.1 | 5.7 → 5.2 | 3.4 |
| `lm(y ~ g)`, 50 levels | balanced | 169,262 | 19 → 17 | 23 → 17 | 5.2 |
| | compact | 93,495 | 25 → 15 | 31 → 17 | 6.9 |
| `lm(y ~ g)`, 100 levels | balanced | 243,344 | 48 → 14 | 64 → 14 | 8.1 |
| | compact | 160,027 | 64 → 21 | 88 → 30 | 16 |
| `lm(y ~ g)`, 200 levels | balanced | 510,550 | 147 → 21 | 2,316 → 22 | 14 |
| | compact | 410,538 | 179 → 41 | 2,362 → 59 | 36 |
| `lm(y ~ g)`, 300 levels | balanced | 3,284,126 | 31 → 31 | 30 → 30 | 31 |
| | compact | 3,266,678 | 63 → 63 | 64 → 64 | 63 |
| `aov(y ~ g)`, 99 levels, 7,382 rows | balanced | 228,607 | 49 → 13 | 69 → 13 | 7.8 |
| | compact | 152,318 | 61 → 18 | 88 → 26 | 14 |
| binomial `glm()`, 100 levels | balanced | 440,544 | 660 → 17 | 684 → 23 | 7.3 |
| | compact | 357,497 | 694 → 36 | 713 → 43 | 24 |
| binomial `glm()`, 50 levels, 40,000 rows | balanced | 1,054,019 | 731 → 25 | 704 → 27 | 17 |
| | compact | 981,786 | 786 → 59 | 761 → 59 | 45 |

The bytes and the last column are with R's own BLAS. With 300 levels a
matrix has more columns than a replay takes.

Planning the dictionary first costs balanced mode a millisecond or two
where the search was short: an `lm()` fit to two factors, with 10 to 14
columns, took up to a fifth more, 4.7 → 5.6 ms for 8,000 rows and 15.9 →
18.4 for 40,000. A `glm()` fit to the same factors gains more than that,
since it takes the long search: 28 → 14 ms for the latter, and 56 → 14
for factors of 12 and 3 levels. That is why the dictionary goes first
from 8 columns on, and not only from 16.

Fits with continuous predictors, `lm()`, `aov()`, weighted and binomial,
took the same bytes and within 3% of the time, or 0.2 ms. 841 writes of
fits of all these kinds came to the same bytes with both builds, with
R's own BLAS, with Accelerate and with OpenBLAS, as did 600 on x86-64
with R 4.3, and the eight workspaces of `tools/workspaces.R` that were
measured, `flights`, `flight_models` and `census_income` among them.
Those are not the matrices where such a limit goes wrong: a first
version of it wrote all of them as before too, and about one in a
hundred of the matrices of random fits with sorted factors and rare
levels otherwise. The change wrote each of 10,478 of those as before,
some computed with R's own BLAS, some with OpenBLAS and some in R
arithmetic, which rounds each step twice.

[Issue #694](https://github.com/kevinushey/rws/issues/694) had columns
looked up in the model frame. The 29 workspaces with `RWS_QR_LOOKUPS=0`
and without it, macOS arm64, R 4.6.1, the fastest of nine rounds in
balanced mode and five in compact:

| Workspace | Mode | Bytes | Saved | Save ms | Load ms |
| --- | --- | ---: | ---: | ---: | ---: |
| `flights` | balanced | 4,155,155 → 3,887,790 | 6.4% | 285 → 228 | 55 → 50 |
| | compact | 2,104,506 → 1,862,870 | 11.5% | 970 → 708 | 151 → 145 |
| `flight_models` | balanced | 7,060,498 → 6,863,048 | 2.8% | 354 → 307 | 69 → 65 |
| | compact | 4,794,568 → 4,622,884 | 3.6% | 1,073 → 852 | 174 → 168 |
| `census_income` | balanced | 1,956,813 → 1,883,519 | 3.7% | 284 → 250 | 16 → 16 |
| | compact | 1,687,751 → 1,617,313 | 4.2% | 424 → 369 | 22 → 22 |
| `electricity` | balanced | 506,203 → 502,203 | 0.8% | 53 → 41 | 4.4 → 4.2 |
| | compact | 380,261 → 377,886 | 0.6% | 101 → 75 | 7.8 → 7.7 |
| `baseball` | balanced | 3,285,133 → 3,270,205 | 0.5% | 80 → 72 | 16 → 16 |
| | compact | 2,475,390 → 2,463,549 | 0.5% | 481 → 457 | 85 → 85 |

Saves are faster because a column that is looked up needs no trial of
its own. `diamonds` grew by 18 bytes and 15, which is the order of a fit
that then had nothing to look up. The other 23 came to the same bytes.

Fits of random models tell more of the losses: `lm()` and `glm()` of 300
to 15,000 rows with up to five terms from strings, factors, logicals,
numbers and interactions, some with weights, offsets or missing values,
written alone or beside their data. The numbers and the model frame of
each of 2,238 came back to the bit in both modes. In all the files took
5.7% less in either. In balanced mode 872 were smaller and 202 larger, 5 of them by
over 1%; in compact mode 871 and 204, and 8. The largest share was 13% of
a `glm()` fit, 4,994 bytes. What is lost is what the frame was
predicted from while it came after the matrix, mostly through the
linear predictors and the weights of a `glm()` fit.

[Issue #697](https://github.com/kevinushey/rws/issues/697) had the
contrasts of ordered factors looked up too. On the `diamonds` of ggplot2,
whose `cut`, `color` and `clarity` are ordered, saved with their data in
balanced mode, macOS arm64, R 4.6.1, the fastest of seven rounds:

| Fit | Bytes | Save ms | Load ms |
| --- | ---: | ---: | ---: |
| `lm()`, `log(carat)` and the three | 1,507,292 → 500,845 | 70 → 32 | 3 → 4 |
| `glm()`, binomial, `depth`, `table` and the three | 4,589,495 → 872,194 | 69 → 57 | 4 → 5 |
| `lm()`, `log(carat)` and `cut` | 582,060 → 495,792 | 24 → 17 | 2 → 2 |

The first adds 143,430 bytes to its data, and 142,528 with treatment
contrasts. The same fits made with OpenBLAS and saved with R's own BLAS
took the bytes that they did before, in 110, 89 and 30 ms instead of 70,
69 and 26: the trial is made and lost. Made and saved with OpenBLAS, they
had every column of a factor looked up. With Accelerate, 15 of the 18
were in each of the first two, and the search did not find the scalars of
the others.

Of 480 saves of random `lm()` and `glm()` fits with one to three factors,
three in four of them ordered, 339 were smaller and none larger, for 58%
less in all. Of the 29 workspaces only `diamonds` changed. It went from
9,164,949 to 9,078,689 bytes in balanced mode and from 6,650,697 to
6,564,398 in compact, and its save from 219 to 212 ms and from 548 to
535.

[Issue #819](https://github.com/kevinushey/rws/issues/819) had the
heavy rows sampled and the search bounded by what it can save. What the
replay saves in balanced mode, and what it adds to a save and a load, on
a Ryzen 9 5950X (Windows, R 4.5.1), as the median of 12 paired runs in
cycles, the two builds in turns:

| Workspace | Saved KiB | Save ms | Load ms |
| --- | ---: | ---: | ---: |
| `census_income` | 5,142 → 9,622 | 827 → 168 | 4 → 4 |
| `flight_models` | 6,116 → 6,116 | 292 → 285 | 38 → 34 |
| `flights` | 11,818 → 11,818 | 60 → 65 | 28 → 18 |
| `baseball` | 2,522 → 2,522 | 26 → 26 | 1 → 3 |
| `electricity` | 843 → 843 | 13 → 14 | 2 → 2 |

That is 50.0 ms for each MiB saved before and 20.5 after. The `glm()`
fit of `census_income` has a level that 5 rows have. None of them was
sampled, so on x86-64 the 26 columns after that level's were lost, and
the search spent all that it was given on them. On macOS arm64, where
few columns were lost, that workspace takes 0.4% more in balanced mode
and 0.5% more in compact, and saves in 236 ms instead of 267 and 301
instead of 351.

What it costs: a `glm()` fit of 8,000 rows to a factor of 100 levels,
which a dictionary holds in a little less, saves in 0.15 s instead of
0.02 (issue #676). Most of its columns now replay, so the trial ends
later. Of 36 random weighted `lm()` and `glm()` fits to such factors, of
15 to 130 levels, some got larger, and in all they got smaller:

| Machine | Mode | kB | Save s | Over 1% larger | Most |
| --- | --- | ---: | ---: | ---: | ---: |
| arm64 | balanced | 5,650 → 4,711 | 9.9 → 5.1 | 10 | 29% |
| | compact | 5,107 → 3,901 | 10.4 → 5.4 | 12 | 35% |
| x86-64 | balanced | 5,823 → 5,727 | 57.4 → 10.0 | 7 | 37% |
| | compact | 5,223 → 4,789 | 58.1 → 10.4 | 9 | 56% |

The x86-64 build ran under Rosetta there. With 6,000 steps for each byte
the fits took 6,411 and 6,016 kB on it, and with 24,000 they took 5,244
and 4,399 kB in 11.5 and 12.0 s.

To compare sizes in one build, write a fit with `RWS_QR=0` and again
without it:

```r
set.seed(459)
n <- 50000
d <- data.frame(
  group = factor(sample.int(8, n, replace = TRUE)),
  visits = sample.int(60, n, replace = TRUE),
  price = round(runif(n, 1, 90), 2)
)
fit <- lm(rnorm(n) ~ group + visits + price, d)

Sys.setenv(RWS_QR = 0)
length(rws_serialize(fit$qr$qr, "compact"))
Sys.unsetenv("RWS_QR")
bytes <- rws_serialize(fit$qr$qr, "compact")
length(bytes)
identical(rws_unserialize(bytes), fit$qr$qr)
```

## Other BLAS

[Issue #478](https://github.com/kevinushey/rws/issues/478).
`tools/qr-blas.R` writes the QR matrices of three fits of 60,000 rows in
compact mode, with and without the replay: an `lm()` whose first
predictor is a factor of five levels, the same fit weighted, and a
binomial `glm()`. `.github/workflows/blas.yaml`, started by hand, runs
it and the tests with R 4.6.2 on GitHub's Ubuntu runners, loading in
turn the reference BLAS, ATLAS, OpenBLAS and MKL 2020 as Ubuntu packages
them, and oneMKL from PyPI. Measured on
2026-12-19 with rws at `ccc27ee`, and with R 4.6.1 on macOS arm64 (Apple
M4 Pro) and on Windows x86-64 (AMD Ryzen 9 5950X). Without the replay
the matrices take 443,680 to 443,809 bytes, 507,561 to 507,619, and
3,043,355.

| BLAS | Code | `lm()` | Weighted `lm()` | `glm()` |
| --- | --- | ---: | ---: | ---: |
| R's own, macOS arm64 | | 171,361 | 185,379 | 587,240 |
| Accelerate, macOS arm64 | | 169,004 | 184,492 | 587,240 |
| OpenBLAS 0.3.34, macOS arm64 | | 188,006 | 184,329 | 587,240 |
| R's own, Windows x86-64 | | 191,084 | 184,110 | 587,240 |
| Reference 3.12.0, Ubuntu 24.04 | x86-64 | 191,084 | 184,110 | 587,240 |
| Reference 3.12.1, Ubuntu 26.04 | x86-64-v3 | 169,004 | 184,110 | 587,240 |
| ATLAS 3.10.3, Ubuntu 24.04 | x86-64 | 171,375 | 198,253 | 587,240 |
| OpenBLAS 0.3.32 | AVX2 processor | 180,757 | 184,370 | 587,240 |
| OpenBLAS 0.3.32 | AVX-512 processors | 228,872 | 184,110 | 587,240 |
| MKL 2020.4 | generic | 173,619 | 222,933 | 587,240 |
| MKL 2020.4 | generic, AMD, `MKL_CBWR` unset | 169,004 | 185,632 | 587,240 |
| MKL 2020.4 | AVX2 | 217,698 | 184,110 | 587,240 |
| MKL 2020.4 | AVX-512 | 169,004 | 223,454 | 587,240 |
| oneMKL 2026.3 | generic | 170,825 | 185,732 | 587,240 |
| oneMKL 2026.3 | generic, AMD, `MKL_CBWR` unset | 170,827 | 184,110 | 587,240 |
| oneMKL 2026.3 | AVX2 | 170,845 | 185,503 | 587,240 |
| oneMKL 2026.3 | AVX-512 | 443,733 | 184,329 | 587,240 |

The runners had AMD EPYC 7763, 9V45 and 9V74 processors, and Intel Xeon
6973P-C, 6975P-C and Platinum 8573C, from one job to the next. OpenBLAS
and MKL choose their code by the processor: OpenBLAS gave one size on
the EPYC 7763, which has AVX2 and no AVX-512, and another on the EPYC
9V45 and 9V74 and the Xeon 6975P-C, which have both. MKL takes its
generic code on AMD processors, and on Intel processors the code that
`MKL_CBWR` names (`COMPATIBLE` for the generic one); unset, it took its
AVX-512 code on each of them. On AMD, MKL set to any `MKL_CBWR` computed
other bits than unset.

- Every matrix came back to the bit, and the tests passed with each
  BLAS. CRAN's additional checks do not run `test-packages.R`, which
  `.Rbuildignore` leaves out. With oneMKL's AVX-512 code and `MKL_CBWR`
  unset, its test of ggplot2 plots failed on two Intel runners, without
  a fault of rws: on a third, in one session, `layer_data()` of such a
  plot gave the smooth other last bits in 10 of 40 calls. With
  `MKL_CBWR` set it gave the same bits each time.
- The replay paid with each BLAS but one. The most a replayed matrix
  took was 0.52 of what it takes without, the `lm()` matrix with
  OpenBLAS on a processor with AVX-512. With oneMKL's AVX-512 code,
  which MKL runs by default on Intel processors that have it, that
  matrix was not replayed: two of its seven columns were not, and a
  replay with two columns as they are came to more than the ordinary
  blocks. The matrix took what it takes without, and the trial its
  time.
- What a column lost, it lost where the scalar search did not settle
  its scalars, and nothing found points to a BLAS that rounds the steps
  of some rows otherwise than those of the rest. In the first five
  columns of the `lm()` matrix, an intercept and the four indicators of
  the factor, the rows of one level held one element in each matrix
  that was kept to look at (R's own BLAS and OpenBLAS on arm64, and MKL
  2020 and oneMKL with each code), as either loop gives. In the matrix
  of oneMKL's AVX-512 code, the wrong rows of its fifth column were off
  by 368 units in the last place on average, and those of its seventh
  by 5, spread evenly over the rows. A search of ten thousand times the
  work, moving each scalar by up to 64 units in the last place, found
  no better scalars. Whether scalars exist that replay those columns is
  open. The scalars of a step come from the BLAS's dot product, which
  sums in an order of its own, so each BLAS sets the search its own
  problem. A column was written as it is under R's own BLAS on x86-64
  (the fifth), OpenBLAS on the EPYC 7763 (the fourth), MKL 2020's
  generic code (the fifth, weighted) and its AVX2 code (the third to
  the fifth): each an indicator in a fit that starts with them, the
  limit above, which
  [issue #479](https://github.com/kevinushey/rws/issues/479) is about.
  These were measured before the scalars were pinned, which takes each
  from what its step left on its row above the diagonal, whatever order
  the BLAS summed its dot product in.
- The reference BLAS of Ubuntu 24.04 gave the bytes that R's own gave
  on Windows, for each fit: both round each step twice. Ubuntu 26.04
  builds it for x86-64-v3, which has FMA, and its steps are fused.
  26.04 has no ATLAS: its `libatlas3-base` is built from the sources of
  the reference BLAS (3.12.1) and registers no ATLAS library.
