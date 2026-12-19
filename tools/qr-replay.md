# Replaying the QR matrix of a linear model

Compact mode can store the QR matrix that `lm()` and `glm()` keep as the
model matrix it was computed from, and compute it again on read. Set
`RWS_QR=0` to skip the trial, or `RWS_QR=1` to try it in balanced mode.
Fast and uncompressed writes skip it. The reader always recognizes the
layout. Only a file that uses it sets feature bit 45, so older readers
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
   element if that is less. Only the rows below the first p are
   compared, since no reader uses the others. Any other column is
   written as it is.
3. If the first column is no decimal, each row may have a scale: the
   element that the first column's last step divided. Up to three
   doubles give the stored element. The columns after the first are then
   tried with each row divided by its scale. Where two candidates are
   left for a row, the one that more columns replay with is kept.
4. The scalars of a column are computed as `dqrdc2` computed them, where
   that can be done. Each is minus the dot product of the column, as the
   steps before it left it, with the reflection, divided by the element
   that the reflection keeps on its diagonal. That needs the first p
   rows of the model matrix too, which scales leave unknown, and the
   kept element of each reflection before it, which only a column whose
   scalars were computed gives. R's own BLAS sums a dot product in order
   and rounds it as it rounds a step, and the writer does the same.
   Whether the steps went as `dqrdc2`'s did shows in the rows above the
   diagonal, where each step leaves what it computed in its row.
5. Computed scalars are kept only where they replay every row, the
   sign of each zero included: `dqrdc2` skips a step whose scalar is
   zero, and a replay does not. Otherwise, as with a BLAS that sums in
   another order, the scalars come from least squares over a sample of
   up to 30,000 rows, then rounds of least squares on what the last
   round left, then moves of one scalar at a time by a few units in the
   last place. One factorization of the sample serves every column.
6. The first column whose steps fit one way of rounding and not the
   other decides between the two. An indicator after an intercept fits
   both, so the trial keeps looking.
7. Rows that the replay still gets wrong are written as corrections: the
   distance in rows from the last one and the 8 bytes of the element. A
   BLAS that computes a few rows differently costs those rows. A column
   with more than one row in eight wrong is written as it is.

A matrix none of whose first four columns can be replayed is given up.
Otherwise a matrix with columns as short as a reflection's, such as one
of small probabilities, would cost as much to rule out as it would to
factor. The limit also gives up a fit whose first four columns are all
unknown, as one without an intercept that starts with four spline terms
would be.

The replay is written only if it is smaller than the ordinary blocks.
A [row dictionary](matrix-rows.md), for the matrix or for all its values
as one column, is written instead where that is smaller still.

## Stream layout

In place of the vector's length, the writer emits the varint
`UINT64_MAX - 11`, then:

- the rows and columns, as varints;
- a flags byte: 1 if a step is fused, 2 if rows have scales;
- a byte for each column: 0 if it is written as it is, 1 if replayed;
- the first p rows, as p × p doubles in column order;
- the scalars of each replayed column k, k of them;
- with scales, the scale of each row below the first p, as a vector is
  written: the count and the doubles, or a one-column row dictionary;
- for each column in order, its doubles below the first p rows if it is
  written as it is. Otherwise all n doubles of that column of the model
  matrix, the number of corrections, and the corrections.

The doubles are payloads for the numeric blocks. A column of the model
matrix has every row, though the reader does not use the first p, so
that its blocks can be predicted from an earlier vector with as many
rows, as the columns of a data frame are. Only the whole matrix enters
the histories, and it enters them as any other matrix does.

The reader checks the shape before allocating, the flags, the column
bytes, and that the corrections of a column are in rising rows. It runs
k steps on each element of column k, so it looks for an interrupt after
each column. The limit of 256 columns bounds that work at what a fit
with as many coefficients takes.

## Limits

- `qr(x, LAPACK = TRUE)` keeps other reflections, and is written as
  before.
- In a fit of less than full rank, `dqrdc2` moves the columns it
  rejects to the end. The columns before them are replayed, and the
  moved ones are written as they are.
- Both loops must round as IEEE 754 says: a fused step with one
  rounding, the other with two. The writer and the reader check their
  own loops on a product that only exact arithmetic gets right. A build
  that fails the check, as one with fast-math or with a C library that
  computes `fma()` through a wider type can, does not write the layout
  and refuses to read it. On x86-64 the fused loop is compiled for FMA
  instructions and used where the processor has them. Without them it
  calls the C library's `fma()` for each element.
- Where the scalars are not computed, they are not always found: in a
  fit with scales, after a column that is not known, and with a BLAS
  other than R's own. Least squares gives them to within a few units in
  the last place, and the search that follows moves one scalar at a
  time. It has least to go by in a fit that starts with the indicators
  of one factor, where the rows fall into as few patterns as a column
  has scalars. A fit of 26,000 rows and 30 columns that starts with 27
  such indicators takes as little as the same fit with them last when
  its scalars are computed. Found by the search, two or three of its
  columns were written as they are, and which ones depended on the
  optimization level that the writer was compiled at. In two draws, the
  matrix took 1.65 and 2.35 times the bytes of the fit with its
  indicators last with OpenBLAS 0.3.34, and 1.77 and 1.87 times with
  Accelerate. With scales the rows fall into more patterns: a weighted
  fit of the same model with four weights took 1.17 times. Such a
  column takes its 8 bytes a row, and the matrix is read back to the
  bit as any other.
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
  factoring it took. With the search alone, the fits below spent up to
  19 times, and the fit of 26,000 rows and 30 columns above 24. Past the
  limit a column keeps the scalars that least squares gave it. A matrix
  of 1,280 rows and 256 columns made so that no column after the first
  can be replayed, and none computed, took 13 seconds to save without
  the limit and takes 1.6 with it, against 0.01 without the trial.
- The trial takes about as long as the factorization did. It is why
  compact saves of the workspaces below take longer. It works in the
  writer's scratch space, which is kept until the save ends: six doubles
  for each row, up to 8 MiB for the sample and its factorization, and
  80 kB a column for the rows that the scalars are settled on.
  A sample of 100,000 rows took four times that for the sample, and
  saved at most 300 bytes more on a workspace below.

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
less. Balanced mode wrote the same bytes as before for these seven. `diamonds` keeps
its row dictionary: its predictors are a logarithm and the contrasts of
an ordered factor, which no vector in the workspace holds, so only the
intercept would be replayed.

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
- The reference BLAS of Ubuntu 24.04 gave the bytes that R's own gave
  on Windows, for each fit: both round each step twice. Ubuntu 26.04
  builds it for x86-64-v3, which has FMA, and its steps are fused.
  26.04 has no ATLAS: its `libatlas3-base` is built from the sources of
  the reference BLAS (3.12.1) and registers no ATLAS library.
