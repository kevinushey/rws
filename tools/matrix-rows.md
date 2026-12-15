# Sorted row dictionaries for numeric matrices

Balanced (the default) and compact modes try a row dictionary for
integer and double matrices. Set `RWS_MATRIX_ROWS=0` to disable the
trial in either mode. Fast and uncompressed writes skip it.
The reader always recognizes the layout. Only a file that uses it sets
version bit 23, so older readers reject those files before restoring
workspace bindings.

## Why sort the rows?

R stores a matrix one column at a time. Two identical rows in a tall
matrix can repeat values across many blocks. A row dictionary pays for
one index per original row and stores each distinct row once. Sorting
also puts equal values in the leading columns together, even when a
later column makes every row distinct.

The writer sorts row numbers lexicographically. It compares integer bit
patterns directly, including the sign, and orders doubles by flipping
the sign bit of nonnegative values and complementing negative ones.
This keeps signed zeros and individual NaN patterns distinct. The
original attributes, including dimensions and dimnames, follow the
payload as usual. The reader expands one column at a time using the
stored index, without sorting or running any R model code.

## When the trial runs

The prototype accepts 1,024 to 524,288 rows, 2 to 256 columns and at
most 64 MiB of numeric data. It samples up to 2,048 rows of the first
four columns, skipping constant samples. Four or more exact repeats
in the first varying sample trigger a size check. This heuristic
can miss useful dictionaries, especially with periodic rows.

The writer measures the usual blocks using the selected compression
mode. Balanced mode skips the sort if those blocks already take less
than two bits per element. This can miss savings on correlated binary
columns. Set `RWS_MATRIX_ROWS=1` to bypass this cutoff. Compact mode
always proceeds after the initial sample.

The writer then measures the index and dictionary blocks. It reserves
up to 40 bytes for the marker and three counts and checks the reader's
expansion limit. It encodes the winner again to
avoid keeping either compressed candidate in memory. The extra arrays
hold at most 8 MiB on write and 6 MiB on read. The original matrix
enters the ordinary prediction and payload histories once.

For example, a 131,072 by 16 matrix of random binary integers took
262,382 bytes with or without the trial. The median of six balanced
writes to memory was 1 ms with the trial disabled, 2 to 3 ms by default
and 50 ms with the cutoff disabled. Compact mode took
54 ms without the trial and 158 ms with it.

## Flight analysis

The flight version of `tools/benchmark.Rmd` fits two linear models to
300,326 flights from January through November 2013 and tests them on
December. The larger fit has 21 QR columns and 91,206 distinct QR rows.
Its QR matrix alone went from 39.80 MB to 12.11 MB in balanced mode
and from 39.17 MB to 11.41 MB in compact mode.

These are whole-workspace file sizes and median elapsed times over six
saves and loads per setting on Apple silicon with R 4.6.1. The benchmark
alternated settings in pairs, reading into a new environment each
time on a warm file cache. Both models reproduced the original QR
objects and predictions, and all five reference checks passed.

| Mode | Row dictionary | File bytes | Save (s) | Load (s) |
| --- | --- | ---: | ---: | ---: |
| Balanced | Disabled | 64,984,712 | 0.160 | 0.068 |
| Balanced | Default | 37,096,312 | 0.315 | 0.068 |
| Compact | Disabled | 55,759,346 | 1.559 | 0.155 |
| Compact | Default | 27,848,738 | 1.837 | 0.148 |

To try the main example with an installed build of the prototype,
run this in a fresh R session with `nycflights13` installed.

```r
library(rws)
train <- subset(
  nycflights13::flights,
  month < 12 & !is.na(dep_delay) & !is.na(arr_delay)
)
fit <- lm(arr_delay ~ dep_delay + distance + hour + carrier + origin, train)
x <- fit$qr$qr

for (mode in c("balanced", "compact")) {
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  before <- rws_serialize(x, mode)
  Sys.unsetenv("RWS_MATRIX_ROWS")
  after <- rws_serialize(x, mode)
  stopifnot(identical(x, rws_unserialize(after), num.eq = FALSE, single.NA = FALSE))
  print(data.frame(mode, before = length(before), after = length(after)))
}
```

## Matrices with few rows

The opposite shape benefits from a different layout (#239). A matrix
with 2 to 16 rows, at least 1,024 columns and 256 KiB to 64 MiB of data
can store each row as a separate run of numeric blocks. The writer
gathers one block of a row at a time. The reader scatters it back into
its original column-major positions. Both use up to 256 KiB of scratch
space. The marker (the largest unsigned 64-bit integer minus two) is
followed by the row and column counts. Only winning trials set version
bit 26. The ordinary attributes follow the payload.

Balanced mode samples 64 columns of integer matrices and tries row
runs if any row's range is less than a quarter of the overall range.
Compact mode also tries doubles and rows with similar ranges. As for
tall matrices, `RWS_MATRIX_ROWS=0` disables the search and
`RWS_MATRIX_ROWS=1` enables the full trial. It must beat the ordinary
blocks by more than the space for the three counts.

For the examples in [#239](https://github.com/kevinushey/rws/issues/239)
on Apple silicon with R 4.6.1, these are bytes written to memory.
The last columns are the minimum milliseconds per save over three
batches of five writes.

| Input | Mode | Before | After | Before (ms) | After (ms) |
| --- | --- | ---: | ---: | ---: | ---: |
| Four integer rows | Balanced | 171,014 | 65,930 | 0.4 | 2.2 |
| Parse data | Balanced | 122,118 | 56,539 | 0.6 | 2.4 |
| Four integer rows | Compact | 171,014 | 65,238 | 4.6 | 11.8 |
| Parse data | Compact | 122,118 | 56,058 | 2.6 | 7.8 |
| Coordinates | Compact | 1,002,920 | 887,468 | 2.6 | 10.4 |

The pixel matrix, the transpose of the four integer rows, and a
4 by 50,000 matrix of random integers retained their sizes in both
modes. The extra passes cost time even on a losing trial. Compact
writes of the random integers went from 2.4 to 6.4 ms, while balanced
mode skipped the trial and took 0.4 ms in both cases.
