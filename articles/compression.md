# Choosing a compression mode

If you save a workspace every few minutes, you may care most about how
long each save takes. If you send the file to a colleague, a smaller
file may be worth the wait. Start by comparing the default
(`compress = TRUE`) with `compress = FALSE` on your own data.

All four modes are lossless. Pass `compress` to
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md),
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
or
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md).
Readers detect the encoding automatically.

| Mode | When to use it |
|----|----|
| `"none"` or `FALSE` | You want the quickest saves and loads. rws leaves compression off. |
| `"fast"` | You save frequently and still want small files. rws reuses decisions on similar blocks and looks for repeated vectors, transposed matrices and selections from earlier matrices. |
| `"balanced"` or `TRUE` (default) | You want a balance of time and size. rws also looks for derived columns, shared rows, model results that it can compute again, small integer differences and common scales in doubles. |
| `"compact"` | File size matters most. rws searches more thoroughly for repeated data and patterns across columns. Writes can take longer, reads of tables can too, and both can use more memory. |

[How rws compresses
data](https://kevinushey.github.io/rws/articles/codecs.html) explains
each encoding with small examples. [Encodings and what they
save](https://kevinushey.github.io/rws/articles/encodings.html) lists
the encodings each mode tries and measures what they save.

All three compressed modes can save space when character vectors share
keys in similar order. For example, if you save a table and a subset of
its rows together, rws can store the small steps between successive
string IDs in the subset.

When a workspace holds both an integer or double matrix and its
transpose, all three compressed modes can store the data once. They can
also store a matrix made of rows or columns of an earlier one, such as a
training set, as a selection from it. The restored matrices keep their
own dimensions and labels. Reading these files can require extra memory
to retain the earlier data.

When you save a data frame followed by a filtered or sorted copy,
balanced and compact modes can store one selection for several matching
integer or double columns. They also look for columns computed from
earlier ones, such as the difference between two measurements. The
reader restores separate vectors. These searches can use more time and
memory even when the tables turn out to be unrelated.

If several measurements are missing on the same rows, compact mode can
use an earlier column’s missing positions to restore later columns. It
compares the cost of storing just the remaining values and a reference
to those positions with the cost of storing each full column.

In tables of coded records, such as lab results, surveys and event logs,
the columns before a column often make its value likely without making
it certain: a unit usually follows from the test, a flag from the visit.
Compact mode can code such a column from those columns and the row
before, which made the clinical trial tables of our benchmark less than
half their size. The reader then decodes those columns a row at a time,
which made loading them take about twice as long. Compact mode can also
code the times of an event log from their steps, and the end of a visit
from its start, which made the synthetic health records of our benchmark
12% smaller. It can write related columns closer together or put a
predictor first, restoring their original positions on read. Set
`RWS_COLUMN_ORDER=0` to skip reordering, `RWS_CONTEXT_STEPS=0` to skip
steps and differences, or `RWS_CONTEXTS=0` to skip all three.

When an event log stores times as text such as `2023-01-28 09:18:10`,
balanced and compact modes can save the strings as integer seconds. The
reader recreates the original text even in a different time zone. Set
`RWS_TIMESTAMPS=0` to skip this trial. Compact mode can save dates such
as `2023-01-28` as years and days in the same way, unless `RWS_DATES=0`
is set.

Identifiers are often read as text even where they are numbers, such as
`100482` or `00417`. Balanced and compact modes can save the numbers and
spell them out again on read. For the census block identifiers of the
`commutes` benchmark workspace, that took 20.54% off the whole file in
balanced mode. Set `RWS_DIGITS=0` to skip this trial.

A grouped table, such as one from `dplyr::group_by()`, keeps a list of
the rows of each group. Balanced and compact modes can save the group of
each row instead and make the list again on read. For the keyed table of
the `livestock` benchmark workspace, that took 45.3% off the whole file
in balanced mode. Set `RWS_PARTITIONS=0` to skip this trial.

Short integer columns can represent successive days of a running total.
Compact mode can write the daily changes across each row, saving 10.17%
of the whole `covid` benchmark workspace. Set `RWS_ADJACENT=0` to skip
this trial.

## Compare two ways to record the same measurements

Suppose a meter records how many units of electricity a household uses
each hour. We can save either the hourly usage or the running total
shown on the meter.

``` r

library(rws)

set.seed(1)
usage <- sample(0:5, 65536, replace = TRUE)
reading <- cumsum(usage)
head(cbind(usage, reading))
```

    ##      usage reading
    ## [1,]     0       0
    ## [2,]     3       3
    ## [3,]     0       3
    ## [4,]     1       4
    ## [5,]     4       8
    ## [6,]     2      10

Both vectors contain the same number of integers. To compare their sizes
in bytes, we can serialize each one in all four modes.

``` r

modes <- c("none", "fast", "balanced", "compact")

sizes <- function(x) {
  bytes <- function(mode) length(rws_serialize(x, compress = mode))
  vapply(modes, bytes, numeric(1))
}

rbind(usage = sizes(usage), reading = sizes(reading))
```

    ##           none  fast balanced compact
    ## usage   262189 23155    23155   23155
    ## reading 262189 66777    24651   24303

Without compression, both vectors take the same space. In fast mode the
hourly values take less space because they all fit in three bits. The
meter readings span a much wider range. Balanced mode can store the
differences between successive readings, which puts us right back in the
range of 0 to 5. Reading gives back the original totals.

``` r

bytes <- rws_serialize(reading, compress = TRUE)
identical(rws_unserialize(bytes), reading)
```

    ## [1] TRUE

Balanced mode also samples numeric blocks to decide whether to set aside
outliers, split a block into smaller ranges or align packed values to
whole bytes. Compact mode tries more encodings on each block, even when
the sample suggests little benefit.

## Fitted models

A linear model keeps a QR matrix. When many observations have the same
predictors, rows of this matrix can repeat. Balanced and compact modes
can store each distinct row once and use an index to restore the
original order. Sorting also groups matching values in the first few
columns, even if a later predictor makes every row different.

``` r

group <- factor(sample.int(8, 10000, replace = TRUE))
response <- rnorm(length(group))
fit <- lm(response ~ group)
qr_matrix <- fit$qr$qr
sizes(qr_matrix)
```

    ##     none     fast balanced  compact 
    ##   640446    44203     4950     4881

``` r

identical(rws_unserialize(rws_serialize(qr_matrix)), qr_matrix)
```

    ## [1] TRUE

Fitted values, residuals and weights have one value per observation.
When observations share predictors, thousands of distinct values can
repeat far apart. Balanced and compact modes can then store a vector as
a matrix with one column: each distinct value once, and an index.

``` r

dose <- sample(1:3000 / 10, 100000, replace = TRUE)
outcome <- log(dose) + rnorm(length(dose))
sizes(fitted(lm(outcome ~ log(dose))))
```

    ##     none     fast balanced  compact 
    ##   800274   347882   181069   172507

Both modes compare the compressed sizes before choosing the row
dictionary. The comparison can add time even when it saves no space.
Balanced mode skips sorting when ordinary compression already uses less
than two bits per value.

When few rows repeat, balanced and compact modes can still save space.
In the next example, the group indicators, visit counts and prices
compress much better than the entries of the QR matrix. rws can save
those predictors and the multipliers used at each step of the QR
calculation. The reader can then [recover the exact QR matrix on another
computer](https://kevinushey.github.io/rws/articles/compression.html#reading-a-file-on-another-computer)
without fitting the model again.

``` r

visits <- sample.int(60, 10000, replace = TRUE)
price <- round(runif(10000, 1, 90), 2)
priced <- lm(response ~ group + visits + price)$qr$qr
sizes(priced)
```

    ##     none     fast balanced  compact 
    ##   800467   140460    31962    31742

``` r

identical(rws_unserialize(rws_serialize(priced)), priced)
```

    ## [1] TRUE

Working out how to rebuild the matrix can take much longer than fitting
the model. For example, [`lm()`](https://rdrr.io/r/stats/lm.html) took
0.7 seconds to fit a weighted model with 20,000 rows and 250 columns.
Saving it took 9 seconds. Most of that time went into trying different
multipliers for each step. rws limits this search to 64 times the number
of arithmetic operations in the QR factorization. Weighted fits and
[`glm()`](https://rdrr.io/r/stats/glm.html) fits with many columns can
reach that limit. The search ends early once rws estimates that storing
each different row once takes less, as it often does for a factor with
many levels. Interrupting the save also ends the search. Set the
environment variable `RWS_QR=0` to skip it.

A fit of [`lm()`](https://rdrr.io/r/stats/lm.html) also keeps its
effects and residuals, which R computed from the response and the QR
matrix. Balanced and compact modes can store the scalars of that
computation, one for each coefficient, and compute the two vectors again
when reading. The writer finds the scalars from the vectors themselves,
so this works whichever BLAS library R used for the fit. Set `RWS_FIT=0`
to skip it.

Both modes store four vectors of a
[`glm()`](https://rdrr.io/r/stats/glm.html) fit the same way: the linear
predictors, the weights, the fitted values and the residuals are
computed again on load from the rest of the fit. Set `RWS_GLM=0` to
store them as they are.

The scores of a principal component analysis are computed from the data
in the same sense. Compact mode can store the `x` of a
[`prcomp()`](https://rdrr.io/r/stats/prcomp.html) fit, or the `scores`
of a [`princomp()`](https://rdrr.io/r/stats/princomp.html) fit, as the
product of the data and the rotation, and multiply again when reading.
The data has to be a matrix that is saved with the fit and written
before it: in a list, put the data first.
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
takes care of the order in a workspace.

``` r

measures <- matrix(round(rnorm(20000, 50, 10), 1), ncol = 10)
pca <- prcomp(measures)
sizes(list(measures, pca))
```

    ##     none     fast balanced  compact 
    ##   321185   167727   167714    26534

``` r

sizes(list(pca, measures))
```

    ##     none     fast balanced  compact 
    ##   321185   167727   167714   167714

The reader does the multiplication again, which takes about as long as
it took R, so balanced mode stores the scores as they are. Set
`RWS_PRODUCTS=0` to do so in compact mode too.

Compact mode can also replay a column made with
`predict(fit, newdata = held)` when you save the fit and the table
together, in either order. For a linear regression the writer can store
the coefficients and refer to the table columns it used. It checks that
the calculation gives exactly the stored doubles. A different rounding
or an edit to even one row can make it use ordinary compression instead,
as do interactions and transformed predictors such as `log(x)`. Set
`RWS_PREDICTIONS=0` to skip the trial.

## Measure file size and time

For a file on disk, measure save and load times separately. Replace
`reading` below with a representative object. Times are in seconds and
can round to zero for small objects.

``` r

measure <- function(x, mode) {
  path <- tempfile(fileext = ".rws")
  on.exit(unlink(path))
  write <- system.time(rws_write(x, path, compress = mode))
  read <- system.time(rws_read(path))
  c(
    bytes = file.size(path),
    save = write[["elapsed"]],
    load = read[["elapsed"]]
  )
}

t(vapply(modes, function(mode) measure(reading, mode), numeric(3)))
```

The [README benchmark](https://github.com/kevinushey/rws#benchmark)
compares all four modes with
[`save.image()`](https://rdrr.io/r/base/save.html) on a flight analysis.
The [full
benchmark](https://kevinushey.github.io/rws/articles/benchmark.html)
covers more workspaces and adds
[`saveRDS()`](https://rdrr.io/r/base/readRDS.html) and qs2. How much you
save depends on the data. Random bytes barely compress at all.

## How rws chooses a Zstandard level

rws bundles [Zstandard](https://facebook.github.io/zstd/). All
compressed modes use level 1 for numeric data. In our measurements,
higher levels took several times longer to save and left numeric data no
smaller. Only text and code shrank further, by 12% to 20% at level 6.
For eligible text and metadata blocks, `"compact"` can also try [level 6
with or without a text
prefix](https://kevinushey.github.io/rws/articles/encodings.html#strings-and-text).
It keeps the smaller result.

Fast and balanced modes use level 1 for text and code too. By default,
compiled functions and plain text can therefore come out somewhat larger
than [`save()`](https://rdrr.io/r/base/save.html) writes them. If your
workspace is mostly functions or text, `compress = "compact"` usually
makes the file smaller than [`save()`](https://rdrr.io/r/base/save.html)
does.

## Sharing compressed files

Upgrade readers before writers. A newer writer can use an encoding that
an older reader lacks.

This build reads and writes only format 2, even with `compress = FALSE`.
Files and raw vectors in format 1, which development builds wrote, are
not supported: load them with the build that wrote them. The reader
checks the format version and required features before reading any
values. Other errors can occur later, but
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
assigns nothing until it has read the whole file.

There is no guarantee yet that later releases of rws can read files and
raw vectors written by this one. A writer may also choose a different
encoding for the same object.

rws runs only on little-endian platforms. Some compressed numeric
vectors require IEEE 754 double-precision arithmetic with rounding to
nearest. Use `compress = FALSE` to exchange files with a build that
evaluates expressions in extended precision. Compile rws without
fast-math in all cases. See [Building and testing
rws](https://kevinushey.github.io/rws/articles/development.html) for
compiler options.

## Reading a file on another computer

Suppose you send a fitted model to a colleague who uses a different
processor or linear algebra library (BLAS). If they run
[`lm()`](https://rdrr.io/r/stats/lm.html) on the same data, the last few
bits of their QR matrix may differ from yours. How can rws rebuild your
matrix bit for bit on their computer?

Consider two ways to calculate three tenths. R normally prints both
results as `0.3`. Printing more digits reveals the difference.

``` r

x <- c(3 / 10, 3 * 0.1)
x
```

    ## [1] 0.3 0.3

``` r

print(x, digits = 17)
```

    ## [1] 0.29999999999999999 0.30000000000000004

In the second calculation, R rounds `0.1` to a double before multiplying
by 3. That extra rounding changes the result.

**When you save the file**, rws tries the calculation the reader would
use and compares the result with the original bits. It can store the
first value as three tenths because `3 / 10` reproduces it exactly. The
second value needs a different representation.

The same check applies when rws stores a column as the difference of two
others or replays the steps that produced a QR matrix. The writer
records corrections wherever the bits differ. If too many entries need
corrections, it can store the column directly. This is why the BLAS you
used to fit the model can affect the file size.

**When your colleague reads the file**, rws repeats the calculation and
applies the corrections. The format fixes the order of operations, and
IEEE 754 specifies how to round each result. For these calculations rws
uses its own arithmetic, independent of R’s BLAS. It avoids the system’s
functions such as [`exp()`](https://rdrr.io/r/base/Log.html) and
[`log()`](https://rdrr.io/r/base/Log.html), which can vary across
libraries. The vectors of a [`glm()`](https://rdrr.io/r/stats/glm.html)
fit need [`exp()`](https://rdrr.io/r/base/Log.html), so rws carries its
own, which returns the correctly rounded result on every computer. It
also has its own logarithms, for columns such as `log(price)`. Those
return the same result on every computer, nearly always the correctly
rounded one.

Rounding matters in a QR step such as `a + b * c`, too. Separate
operations round the product and then the sum. A fused multiply-add
rounds only once, at the end. The file tells the reader which rule to
use. If the processor lacks a fused multiply-add instruction, rws can
perform it in software.

**What if a computer can’t round as required?** The writer skips
encodings that depend on that rounding rule. The reader stops with an
error if it can’t use a rule the file requires. For example, rws tests
`3 / 10` at startup on builds that support decimal packing and checks
the rounding of each QR column before replaying it.

As a final check, the writer saves a checksum of the original QR matrix.
After applying all corrections, the reader computes the checksum of the
restored matrix. If the two checksums differ, the reader stops with an
error.
