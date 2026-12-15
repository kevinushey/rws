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
