# Computing four vectors of a glm fit

Balanced and compact modes write the `linear.predictors`, `weights`,
`fitted.values` and `residuals` of a `glm()` fit as what a reader
computes from the rest of the fit. Set `RWS_GLM=0` to write them as any
other vector. Fast and uncompressed writes do so. The reader always
recognizes the layout. Only a file that uses it sets feature bit 52, so
older readers reject those files before restoring workspace bindings.

## Why a reader gets the same bits

Each of the four is a vector of doubles with a row for each observation,
which the numeric blocks shorten little. `glm.fit()` ends with

```r
eta <- drop(x %*% start)
mu <- linkinv(eta <- eta + offset)
residuals <- (y - mu) / mu.eta(eta)
wt[good] <- w^2
```

where `x` is the model matrix, `start` the coefficients with zero for
those that are `NA`, and `w` what each row of `x` was multiplied by
before the last QR factorization. A fit keeps `eta` as
`linear.predictors`, `mu` as `fitted.values` and `wt` as `weights`.

A [replayed QR matrix](qr-replay.md) is stored as the columns of `x`
and, in a fit with an intercept, `w` as the scale of each row. So a
reader that replays it has what two of the vectors are computed from:

- **Linear predictors.** R's own BLAS computes the product a column at
  a time: each column of `x` times its coefficient, added to what the
  columns before it gave. That is the step of the replay, and it rounds
  as the replay's steps do, fused or not. The reader runs it on each
  column of the model matrix as it reads it.
- **Weights.** Each is the square of a scale.

The other two are functions of the linear predictors, and for the
residuals of the response `y`, which the fit also keeps:

| Link | `linkinv(eta)` | `mu.eta(eta)` |
| --- | --- | --- |
| identity | `eta` | 1 |
| log | `pmax(exp(eta), .Machine$double.eps)` | the same |
| logit | `e / (1 + e)` | `e / (1 + e)^2` |
| inverse | `1 / eta` | `-1 / eta^2` |

For the logit link `e` is `exp(eta)`, and outside -30 to 30 the two are
computed from `.Machine$double.eps` as `logit_linkinv()` and
`logit_mu_eta()` of R's `family.c` do. A reader takes the same
operations in the same order, each rounded by itself, as R's are: these
expressions have no product for a compiler to fuse with a sum, and the
reader's are compiled so that none is.

Division and multiplication are correctly rounded everywhere. `exp()`
is not. Over 20 million arguments from -30 to 30, the C library's
differed from the correctly rounded exponential, never by more than one
unit in the last place, in this share of them:

| Platform | `exp()` | logit fitted values | logit residuals |
| --- | ---: | ---: | ---: |
| macOS 27 arm64 | 0.162% | 0.082% | 0.091% |
| glibc 2.39 to 2.44, arm64 and x86-64 with FMA | 0.077% | 0.039% | 0.043% |
| glibc 2.39 x86-64 without FMA | 0.097% | 0.049% | 0.054% |
| Windows, Rtools 45 (UCRT) | 0.032% | 0.017% | 0.018% |

So a reader does not call the C library. It computes the correctly
rounded exponential with a copy of `cr_exp()` of
[CORE-MATH](https://core-math.gitlabpages.inria.fr/) (`src/rws-exp.c`),
which gave the same bits for 102 million arguments on each of these
platforms, whether a compiler fused its products or not. Its fused
steps use the instruction, or the copy of musl's `fma()` that the QR
replay uses where a processor has none. The elements where the writer's
R got another double are written as corrections: about one in a
thousand.

`tests/qr/exp-test.c` and `tests/suite/test-glm.R` hold a hash of what it
gives for two million fixed arguments, so every compiler and processor
that CI has, MSVC among them, is held to the same doubles.
`rws_exp_exact()` checks seven known results before each vector that
needs them, and a build that gets one wrong computes none.

Whatever else differs is a correction too: the first p weights, whose
rows have no scale, and a linear predictor whose row of the model
matrix the QR matrix did not need to the bit, which only the first p
can be.

## What the writer looks for

A list of 16 to 256 elements is looked at if it has an element named
`linear.predictors` that is a vector of at least 1,024 doubles. The
other elements are found by name as well: `qr`, `coefficients`,
`weights`, `fitted.values`, `residuals`, `y` and `offset`. Nothing is
asked of the class, except that a data frame is no fit, and a list
with only some of them has only those vectors computed. Each vector
must have as many elements as the linear predictors, and be an ordinary
vector, or one that R wrapped to give it names, as the response often
is.

1. The linear predictors are the product if the fit has no offset, its
   `qr` is a list with the matrix as `qr` and a `pivot`, the
   coefficients are as many as its columns and none is infinite, and the
   matrix is replayed. Every column whose coefficient is not zero must
   be replayed, since a reader has the model matrix of no other.
2. The weights are the squares of the scales if that matrix is replayed
   with scales.
3. The fitted values and the residuals are tried with each link on
   their first 64 elements. The link that gives the most of them is
   kept, if it gives at least seven in eight.
4. A vector is then compared with what is computed, element by element.
   One with more than one element in eight wrong is written as it is,
   and so is one whose corrections would take more than its ordinary
   blocks do: a vector that is all one value, for example.

The matrix of a fit to factors or whole numbers has few different rows,
and a [dictionary of them](matrix-rows.md) can take less than the
replay. The first two vectors are then written in full, which can cost
far more than the dictionary saves
([issue #666](https://github.com/kevinushey/rws/issues/666)). So where
the dictionary is the smaller, the writer works out what the replay
would keep, and measures the two vectors as they would be written
without it. The weights are measured after the linear predictors, which
they mostly follow from: where those repeat, the weights can take next
to nothing. The replay is written if it takes no more than the
dictionary and what it spares of the two. It spares nothing of a vector
that goes out as a reference. Nor is anything counted for a fit inside
another that has yet to take what its own matrix kept: a reader keeps
that for one matrix at a time. A replay also ends what an earlier matrix
kept for a later fit with the same one, which the choice leaves out: it
matters only if the first of those fits did not take it, as when its
linear predictors were changed.

A dictionary can also end the [search for the
replay](qr-replay.md#what-the-writer-looks-for) before it is known what
the replay would keep. There the most that it can spare counts for it:
all that the two vectors take without it.

In the list that `glm()` returns, the residuals and the fitted values
are elements 2 and 3, before the linear predictors and the response
that they are computed from. The writer moves the two behind them, as
it moves the columns of a data frame
([column order](columns.md), feature bit 49), and as it moves the
effects and the residuals of an `lm()` fit. `RWS_GLM=0` turns this off;
`RWS_COLUMN_ORDER=0`, which is for data frames, does not.
A reader puts each element back in its place. Where the model matrix is
[looked up in the model frame](qr-replay.md#columns-looked-up-in-the-model-frame),
the QR matrix goes behind that frame, and the four vectors behind the
matrix. `RWS_QR_LOOKUPS=0` turns that off.

The two name what they are computed from by its place in the list, as
the effects and residuals of an `lm()` fit do
([issue #642](https://github.com/kevinushey/rws/issues/642)), and what
makes a place safe to compute from is the same:

- A reader has at a place the bytes that went out of it. The writer
  hashes the linear predictors and the response as their bytes go out
  of their places in the list, and hashes them again when a vector that
  needs them is written. R code that ran in between can have changed
  one, or put another in its place for a while: the hash then differs,
  or nothing went out of the place, and the vector that needs it is
  written as it is.
- One that was written before its place in the fit was reached, by
  itself or as the data of a wrapper, goes out of that place as a
  reference. Nothing is computed from it, or for it.
- R wraps a vector of a fit that it names while something else has it.
  In a fit that `glm()` has just made that is the response under the
  gaussian family, which the model frame has too, and with some links
  the fitted values. Such a vector is computed, or computed from, as any
  other: what else has the data is written later, as a reference to what
  went out of the fit.
- A reader computes from vectors in memory. Once it has handed something
  that it read to other code, which an unwrap method or a package's
  ALTREP class is, that code can have changed them. No fitted values or
  residuals are computed in a fit that follows such an object. The
  linear predictors and the weights still are: they are computed from
  the stream.
- A list whose class has a wrapper is written as it is, and so is a
  vector that has one.

A list is one kind of fit. One whose effects or residuals are replayed
as those of an `lm()` fit ([fit-replay.md](fit-replay.md)) is that
one's alone, in whatever order: none of these vectors is computed in
it.

## Stream layout

Under feature bit 52, the flags byte of a
[replayed QR matrix](qr-replay.md#stream-layout) can have two more
bits:

- 4: after the scales, a multiplier for each column, as doubles. The
  reader starts a vector of zeros with a row for each row of the matrix,
  and adds to it each replayed column of the model matrix times its
  multiplier, in the order of the columns, rounding as a step of the
  replay does. A column that is written as it is has a multiplier of
  zero.
- 8: the reader keeps the scales. This needs the flag for scales.

A reader keeps each for one vector, and frees it with the next QR
matrix that keeps one or when the read ends.

In place of the length of a double vector that is an element of a list,
the writer emits the varint `UINT64_MAX - 15`, then:

- the length, as a varint, which is not zero;
- a kind byte: 0 for the product, 1 for the weights, 2 for fitted
  values, 3 for residuals;
- for kinds 2 and 3, a link byte: 0 identity, 1 log, 2 logit,
  3 inverse; then the place of the linear predictors and, for kind 3,
  the place of the response. A place is a byte for its depth, 1 to 4,
  and that many varints: a position in the list being read, and then in
  the list that the position before it led to;
- the number of corrections and, for each, the distance in elements
  from the one before it and the 8 bytes of the element;
- the XXH64 of the bytes of the vector.

Kind 0 is the product that the last QR matrix kept, and kind 1 is zero
for each of the first p elements and then the squares of the scales.
A place must lead to a vector of that length that the reader has
already: of doubles, or for the response of doubles or integers. The
writer names only elements of the fit's own list.

The reader checks the kind, the link, the places and that the
corrections are in rising elements, and refuses a record without what
it is computed from. As for a QR matrix, the digest of a file cannot
say that a reader's arithmetic gave the vector, so the vector has a
hash of its own, and a reader that computes another vector refuses it
rather than return it.

## Limits

- Only the identity, log, logit and inverse links are computed. Those
  are the defaults of the gaussian, poisson, binomial and Gamma
  families, and of their quasi counterparts. With probit, cloglog,
  cauchit, sqrt, `1/mu^2` or a power link, the fitted values and the
  residuals are written as they are. The first three call `pnorm()`,
  `expm1()` and `pcauchy()`, which would each need a correctly rounded
  copy as `exp()` did. The linear predictors and the weights of such a
  fit are still computed.
- The linear predictors of a fit with an offset are written as they
  are: the offset comes after them in the list, and is no part of the
  product. Its fitted values and residuals are computed from them.
- The product needs the model matrix, so the linear predictors are
  written as they are where the QR matrix is not replayed, or a column
  with a coefficient is not. A predictor that is no decimal is replayed
  only if the stream already holds it, as a column of a data frame
  written before the fit.
- The weights need the scales, which a QR matrix has where its first
  column is one value times `w`: a fit with an intercept. Rows whose
  prior weight is zero are not in the QR matrix, and such a fit has
  neither vector computed from it. Its fitted values and residuals are
  computed.
- Vectors of fewer than 1,024 rows are written as they are.
- Before R 4.0 the fitted values and the linear predictors of a fit with
  the identity link are two wrappers of one vector, until something
  copies it, as `summary()` does. The fitted values are written first,
  and the linear predictors as a reference to them, so neither they nor
  the residuals are computed in such a fit there. Later versions keep a
  vector for each.
- A QR matrix keeps the product before the writer has compared it with
  the linear predictors. Where another BLAS rounded those otherwise, they
  are written as they are, and the coefficients that the matrix kept for
  the product take some 80 bytes for nothing. A fit of which no other
  vector is computed either is that much larger than without `RWS_GLM`.
- The fitted values and the residuals come before the `effects` and the
  QR matrix in a fit, and behind them once they are moved. Where the
  predictors have few different values, as factors do, so have the fitted
  values, and what comes after them can take less for it: the `effects`
  of `binomial` and `poisson` fits, and the QR matrix of `gaussian` and
  `Gamma` ones. Such a fit can be larger with the computed vectors than
  without: of ten fits of 4,000 rows to one factor, to two, and to one
  with a whole number, `binomial` on one factor was by 0.4%, and the
  other nine were 0.1% to 21% smaller.
- What the linear predictors and the weights would take without the
  replay is measured when the matrix is written, each by itself. What
  goes out after the matrix and before them can make them cheap, and the
  replay is then the larger choice. `Gamma("log")`, called in a function,
  gives the fit's family an environment that leads to the variables of
  that function. Where the data is one of them, a factor in it comes
  between: [such fits](#choosing-the-replay) were up to 0.85% larger.
- The `effects` of a `glm()` fit are those of the working response of
  the last iteration, which the fit does not keep. They are written as
  they are.
- The arithmetic must be exact. A build with fast-math, or a processor
  mode that rounds a division or a fused step otherwise, fails the
  checks that the writer and the reader run before each vector. The
  writer then writes the vector as it is. The reader goes on in the
  default mode, and refuses the file if that fails as well, as it does
  a QR matrix that it cannot replay. `tools/test-fast-math.sh`
  compiles the library with regrouped arithmetic and asks for the same
  records.
- A reader looks for an interrupt after each vector, and counts an
  element of the fitted values or the residuals as eight bytes of a
  block.

## Measurements

[Issue #643](https://github.com/kevinushey/rws/issues/643), on R 4.6.1,
macOS arm64 (Apple M4 Pro), bundled Zstandard. `tools/compare-builds.R`
compared commit `8afa103`, which has the replayed fit vectors of
[`lm()` fits](fit-replay.md) that this builds on, with commit `125999b`
on the 29 workspaces of `tools/workspaces.R`. Bytes are of the whole
workspace. Times are the fastest of nine in-memory writes and reads.

Compact mode, which was then the only one to compute the vectors by
default:

| Workspace | Bytes before | Bytes after | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `flight_models` | 8,217,531 | 5,387,113 | 34.4% | 1,427 → 1,438 | 245 → 249 |
| `census_income` | 2,349,693 | 1,687,744 | 28.2% | 524 → 499 | 25 → 24 |
| `health_survey` | 2,589,166 | 2,514,160 | 2.9% | 1,163 → 1,160 | 47 → 47 |
| `rna_seq` | 17,663,647 | 17,659,445 | 0.0% | 567 → 571 | 159 → 157 |

Balanced mode with `RWS_GLM=1`, which the first build does not read:

| Workspace | Bytes before | Bytes after | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `flight_models` | 11,788,714 | 8,824,190 | 25.1% | 395 → 370 | 82 → 73 |
| `census_income` | 2,618,717 | 1,956,787 | 25.3% | 302 → 295 | 16 → 17 |
| `health_survey` | 3,427,173 | 3,332,889 | 2.8% | 129 → 129 | 10 → 10 |
| `rna_seq` | 18,054,890 | 18,050,683 | 0.0% | 183 → 175 | 168 → 172 |

The other 25 workspaces came to the same bytes with both builds, and
every workspace came back as it was. Over all 29, compact mode went
from 148,431,968 to 144,860,393 bytes, 2.4% less, and balanced mode
with the switch from 183,965,392 to 180,240,447, 2.0% less. Balanced
mode without the switch wrote the same bytes with both builds for all
29. Against the limits of the [scorecard](codec-scorecard.md):

| | Compact | Limit | Balanced, `RWS_GLM=1` | Limit |
| --- | ---: | ---: | ---: | ---: |
| Save time, 95th percentile of the workspaces that save under 1% | +1.0% | 5% | +1.7% | 3% |
| Load time, all workspaces | 0.0% | 25% | +1.6% | 5% |
| Extra save and load time per MiB saved | −9 ms | 250 ms | −8 ms | 25 ms |

Balanced mode without the switch, where a list is only asked for its
names: +1.3% in the first row and −1.4% in the second, which is what
two runs of one build differ by on this machine.

Commit `6aaa330` merges later commits of the fit replay, which made it
compact mode's alone. One run of each build at `c715cab`, the tip that
was merged, and at `6aaa330`: 148,431,915 and 144,860,340 bytes in
compact mode, with the four workspaces of the first table as they are
there, and 192,008,259 with both in balanced mode.

Fits of 4,000 rows and four predictors, written by themselves in compact
mode as `glm()` returned them, without and with the computed vectors:

| Fit | Bytes without | Bytes with | Saved |
| --- | ---: | ---: | ---: |
| `binomial`, logit | 245,062 | 138,645 | 43.4% |
| `poisson`, log | 246,360 | 139,500 | 43.4% |
| `Gamma`, inverse | 248,029 | 140,108 | 43.5% |
| `Gamma`, log | 194,658 | 113,974 | 41.4% |
| `gaussian`, identity | 139,594 | 112,419 | 19.5% |
| `gaussian`, log | 247,931 | 140,363 | 43.4% |
| `quasibinomial`, logit | 242,972 | 136,556 | 43.8% |
| `quasipoisson`, log | 245,864 | 138,993 | 43.5% |
| `binomial`, logit, prior weights | 247,457 | 140,341 | 43.3% |
| `binomial`, logit, a response of proportions | 248,291 | 141,528 | 43.0% |

### Choosing the replay

The vectors count in the choice between a replay and a dictionary of the
rows since [issue #666](https://github.com/kevinushey/rws/issues/666).
Before and after that, on the machine above, for 413 simulated
`binomial`, `poisson` and `Gamma("log")` fits of 1,200, 4,000 and 40,000
rows to factors, whole numbers and decimals:

| Mode | All bytes | Smaller | Larger | Most saved | Most added |
| --- | ---: | ---: | ---: | ---: | ---: |
| Compact | −4.11% | 147 | 0 | 26.0% | |
| Compact, fitted in a function | −3.43% | 128 | 16 | 26.0% | 0.85% |
| Balanced, `RWS_GLM=1` | −4.13% | 147 | 0 | 19.0% | |

Changes of 20 bytes or less are not counted. The 16 are `Gamma("log")`
fits: see [Limits](#limits). The smaller of the two layouts for each fit
would have come to −4.15% in balanced mode: 12 fits keep the dictionary
where the replay would take less, by up to 6%. On x86-64, under R 4.3
with its own BLAS, compact mode came to −4.22%, with 144 fits smaller
and none larger.

`flight_models`, `census_income` and `health_survey`, whose matrices are
replayed anyway, take the same bytes. Of a `binomial` fit of 40,000 rows,
fastest of 25 writes in compact mode:

| Terms | Written as | Bytes before | Bytes after | Save ms |
| --- | --- | ---: | ---: | ---: |
| a factor and a whole number | replay, no longer a dictionary | 187,596 | 173,477 | 33 → 38 |
| a factor | dictionary | 142,176 | 142,176 | 34 → 38 |
| two factors and their interaction | dictionary | 182,912 | 182,912 | 216 → 220 |
| a factor and a decimal | replay | 439,591 | 439,591 | 50 → 50 |

### Memory

Peak resident memory of a fresh process, the median of three, for two
fits of 300,000 rows (logit and log), in MiB without and with the
computed vectors: 316 and 280 to save in balanced mode, 397 and 364 in
compact; 255 and 239 to load in balanced mode, 337 and 321 in compact.
A reader keeps `n` doubles for the product and `n - p` for the scales,
each from the QR record until the vector that takes it, and frees what
no vector took at the next record or when it closes.

## Other BLAS

The linear predictors depend on the BLAS that R was using when the
model was fitted, as the QR matrix does. One that sums the product in
another order gets other doubles in some rows, which cost a correction
each, and the vector is written as it is past one row in eight. What is
read back is the same either way. The tests ask for the product, and
for a size, only of fits that R's own BLAS computed (`own_blas()` in
`tests/suite/helper.R`), and of the fits that `tests/fixtures/values.R`
computes in R arithmetic. The other three vectors do not go through a
BLAS.
