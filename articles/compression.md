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
| `"none"` or `FALSE` | Leave compression off for quick saves and loads. |
| `"fast"` | Save frequently and keep files small. Reuse decisions on similar blocks and look for repeated vectors and transposed matrices. |
| `"balanced"` or `TRUE` (default) | Also look for derived columns, shared rows, matrix selections, small integer differences and common scales in doubles. |
| `"compact"` | Search more thoroughly for repeated data and patterns across columns when file size matters most. Writes can take longer, reads of tables can too, and both can use more memory. |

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
transpose, all three compressed modes can store the data once. The
restored matrices keep their own dimensions and labels. Reading these
files can require extra memory to retain the earlier data.

When you save a data frame followed by a filtered or sorted copy,
balanced and compact modes can store one selection for several matching
integer or double columns. They also look for subsets of the rows or
columns of an earlier matrix and for columns computed from earlier ones,
such as the difference between two measurements. The reader restores
separate vectors. These searches can use more time and memory even when
the tables or matrices turn out to be unrelated.

When a column’s values tend to be similar within groups, such as
departure times for the same flight, set `RWS_GROUP=1` to try sorting by
earlier columns in balanced or compact mode. The extra sorts take time
even when another encoding wins. The reader restores the original order
without needing the switch.

If several measurements are missing on the same rows, compact mode can
use an earlier column’s missing positions to restore later columns. It
compares the cost of storing just the remaining values and a reference
to those positions with the cost of storing each full column.

In tables of coded records, such as lab results, surveys and event logs,
a column is often likely but not certain given the columns before it: a
unit usually follows from the test, a flag from the visit. Compact mode
can code such a column from those columns and the row before, which made
the clinical trial tables of our benchmark about half their size. The
reader then decodes those columns a row at a time, which made loading
them take 1.5 times as long. It can also code the times of an event log
from their steps, and the end of a visit from its start, which made the
synthetic health records of our benchmark 12% smaller. Compact mode can
also write related columns closer together or put a predictor first,
restoring their original positions on read. Set `RWS_COLUMN_ORDER=0` to
skip reordering, `RWS_CONTEXT_STEPS=0` to skip steps and differences, or
`RWS_CONTEXTS=0` to skip all three.

When an event log stores times as text such as `2023-01-28 09:18:10`,
balanced and compact modes can save the strings as integer seconds. The
reader recreates the original text even in a different time zone. Set
`RWS_TIMESTAMPS=0` to skip this trial.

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
    ## usage   262181 23147    23147   23147
    ## reading 262181 66769    24643   24295

Without compression, both vectors take the same space. In fast mode the
hourly values take less space because they all fit in three bits. The
meter readings span a much wider range. Balanced mode can store the
differences between successive readings, which puts us right back in the
range of 0 to 5. We can read the original totals directly.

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
    ##   640438    44718     4942     4873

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
    ##   800266   344264   178809   170741

Both modes compare the compressed sizes before choosing the row
dictionary. The comparison can add time even when it saves no space.
Balanced mode skips sorting when ordinary compression already uses less
than two bits per value.

When predictors differ from one observation to the next, no rows of the
QR matrix repeat. Both modes can then store the model matrix that R
computed the QR matrix from, and compute it again when reading. Each
step of that computation works on one row at a time, so the reader gets
the same bits. Predictors are mostly whole numbers and decimals, which
take far less space than the matrix does.

``` r

visits <- sample.int(60, 10000, replace = TRUE)
price <- round(runif(10000, 1, 90), 2)
priced <- lm(response ~ group + visits + price)$qr$qr
sizes(priced)
```

    ##     none     fast balanced  compact 
    ##   800459   140945    31946    31726

``` r

identical(rws_unserialize(rws_serialize(priced)), priced)
```

    ## [1] TRUE

Finding the steps again can take several times as long as factoring the
model matrix did, so saving a workspace with large fits takes longer.
Set the environment variable `RWS_QR=0` to skip the search.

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

In one benchmark, a data frame with ten million rows and six columns of
mixed types took **22% of the uncompressed space** with
`compress = TRUE`. Saving took just over three times as long and loading
took about 1.5 times as long. Random bytes barely compressed at all.

## How rws chooses a Zstandard level

rws bundles [Zstandard](https://facebook.github.io/zstd/). All
compressed modes use level 1 for numeric data. In our measurements,
higher levels took several times longer to save and left numeric data no
smaller. Only text and code shrank further, by 12% to 20% at level 6.
For eligible text and metadata blocks, `"compact"` can also try [level 6
with or without a text
prefix](https://kevinushey.github.io/rws/articles/encodings.html#strings-and-text).
It keeps the smaller result.

## Sharing compressed files

Upgrade readers before writers. A newer writer can use an encoding that
an older reader lacks. Until the first CRAN release, keep a separate
copy of the original data and test representative files with the new
reader before replacing a working one.

This build reads and writes only format 1, even with `compress = FALSE`.
It can read compatible files and raw vectors from earlier builds. Those
written before the format codes were renumbered are incompatible, even
if they report version 1. The reader checks the format version and
required features before reading any values. Other errors can occur
later, but
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
assigns nothing until it has read the whole file.

The format is provisional until the first CRAN release. A later build
may be unable to read files or raw vectors written now. Starting with
the first CRAN release, every subsequent release will be able to read
files and raw vectors from earlier releases, in any compression mode. A
writer may choose a different encoding for the same object. The
guarantee covers restored values and documented sharing and binding
behavior. It excludes development builds and assumes a supported
platform and compatible R, packages and wrapper methods.

Some compressed numeric vectors require IEEE 754 double-precision
arithmetic with rounding to nearest. Use `compress = FALSE` to exchange
files with a build that evaluates expressions in extended precision.
Compile rws without fast-math in all cases. See [Building and testing
rws](https://kevinushey.github.io/rws/articles/development.html) for
compiler options.
