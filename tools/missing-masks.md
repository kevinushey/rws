# Sharing missing positions across columns

Compact mode can store the missing positions of several columns once.
It applies to ordinary logical, integer and double literals with 4,096
through 1,048,576 rows. Set `RWS_MISSING_MASKS=0` to disable the trial
or `RWS_MISSING_MASKS=1` to enable it in balanced mode. Fast mode skips it.

## Stream layout

The first column uses its ordinary encoding or its
[contexts](contexts.md). Both sides recover a bitmap
from that literal. The first row is bit zero of the first byte. A set bit
means the original pattern was `0x80000000` for an integer or logical, or
`0x7ff00000000007a2` for a double. Other NaNs, including quieted NAs, stay
in the data. The writer finds the missing rows 64 at a time. It checks the
row count, the numbers of missing values and of their runs, and every
word of the bitmap before reusing a mask across types.

Each new mixed pattern takes the next of eight slots, starting at zero
and wrapping after seven. A previously seen mask leaves the slots alone
even when ordinary compression wins. All-present and all-missing literals,
object and payload references, and special matrix layouts skip this history.
The slots own their bits across callbacks. A masked column still enters
the ordinary payload and prediction histories with its original values.

A winning layout sets feature bit 34. Earlier readers reject it before
restoring workspace bindings. Instead of the vector length, the writer
emits the varint `UINT64_MAX - 6` and a one-byte slot number. The slot
gives both the original length and the number of remaining values.
Those values follow in row order, compressed in numeric blocks without
column predictors. The reader fills the beginning of the output vector
and expands backwards in place.

The comparison includes the marker, slot and block headers. The writer
skips the trial for fewer than one run of missing values per 128 rows.
In the sparse and clustered examples below, trying dense blocks saved
less than 0.1% and added over 20 ms per save. This cutoff can miss useful
patterns. Only the writer uses it.

Two more rules leave out columns that a mask helps too little for the time
it takes to compress the values present
([#826](https://github.com/kevinushey/rws/issues/826)). Neither can change
which masks have slots.

- The ordinary blocks take less than one byte for each 128 bytes of the
  values present, uncompressed. A mask cannot save more than they take.
- The column is coded from its contexts in less than a byte for each value
  present. The contexts then mostly have its gaps as well, from a column
  with the same ones.

A larger coded column is compared with the bytes that its coding makes,
without the margin that coding had to win by. Counting that margin made
masks win where they left the file larger.

The number of missing positions and their runs do not say how much a mask
saves. In the `growth_panel` workspace the positions of a column would
take about 214 bytes, and its mask saves about 1,500: gaps among doubles
also spoil the byte planes of the values around them.

## Measurements

[Issue #275](https://github.com/kevinushey/rws/issues/275) on R 4.6.1,
macOS arm64, compact mode with the switch off and on. Times in ms are
medians of five file writes and reads on a warm filesystem. Each case
has ten columns of 100,000 rows unless specified. The shared mask is
20% missing by default.

| Columns | Bytes off | Bytes on | Save off / on | Load off / on |
| --- | ---: | ---: | ---: | ---: |
| Doubles | 5,839,362 | 5,708,376 | 65.90 / 92.13 | 12.38 / 4.82 |
| Two double columns | 1,216,734 | 1,201,184 | 8.39 / 11.76 | 1.62 / 1.28 |
| Integers, 20 values | 464,084 | 456,946 | 66.26 / 89.61 | 5.53 / 3.62 |
| Logicals | 193,769 | 109,394 | 17.87 / 42.66 | 0.34 / 3.03 |
| Doubles, 50% missing | 3,653,196 | 3,565,500 | 119.09 / 142.88 | 14.70 / 5.77 |
| Doubles, 0.1% missing | 7,062,595 | 7,062,595 | 42.04 / 45.07 | 2.14 / 2.29 |
| First 20,000 rows missing | 5,651,441 | 5,651,441 | 55.32 / 58.08 | 2.03 / 2.08 |
| Independent masks | 6,391,908 | 6,391,908 | 66.49 / 67.87 | 5.64 / 5.64 |
| One bit changed per mask | 5,839,497 | 5,839,497 | 65.61 / 67.69 | 12.41 / 12.40 |
| All missing | 116 | 116 | 2.75 / 2.79 | 0.13 / 0.12 |
| No missing values | 7,061,539 | 7,061,539 | 42.01 / 43.25 | 2.16 / 2.14 |

On `nycflights13::flights`, `arr_delay` and `air_time` share a pattern
with one missing run per 225 rows. Trying these columns took save time
from 370 to 424 ms with no change in size. The 128-row cutoff avoids
that trial. Repeating the comparison gave 386 ms with the switch off
and on, both at 2,241,788 bytes.

The first ordinary column accounts for most of the difference between
the shared double result and the hand-built estimate in #275. Logical
columns save the most space but take longer to expand than ordinary
packed values. A search measures both layouts. For up to 1 MiB of values
present it keeps the blocks of both, and the winner is written without
compressing it again. Longer columns are compressed again if the mask
wins, to bound memory.

The eight bitmaps and one temporary bitmap take at most 1,152 KiB plus
slot metadata. The writer reuses one additional 256 KiB block. Median
peak resident memory across three fresh processes, including R, data,
one save and one load, went from 114.4 to 114.7 MiB for shared doubles,
125.9 to 126.1 MiB for independent masks and 118.5 to 118.9 MiB for the
one-bit changes.

To repeat the size comparison in a fresh session, run

```r
set.seed(5)
missing <- runif(1e5) < 0.2
columns <- replicate(10, replace(rnorm(1e5), missing, NA_real_), simplify = FALSE)
for (enabled in 0:1) {
  Sys.setenv(RWS_MISSING_MASKS = enabled)
  bytes <- rws::rws_serialize(columns, "compact")
  print(length(bytes))
  stopifnot(identical(rws::rws_unserialize(bytes), columns))
}
Sys.unsetenv("RWS_MISSING_MASKS")
```
