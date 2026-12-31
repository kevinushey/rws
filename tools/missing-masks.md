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

The examples of [issue #275](https://github.com/kevinushey/rws/issues/275)
on R 4.6.1, macOS arm64, compact mode with the switch off and on. Times in
ms are the fastest of 25 file writes and reads on a warm filesystem. Each
case has ten columns of 100,000 rows unless specified. The shared mask is
20% missing by default.

| Columns | Bytes off | Bytes on | Save off / on | Load off / on |
| --- | ---: | ---: | ---: | ---: |
| Doubles | 6,379,910 | 5,708,396 | 26.66 / 34.78 | 6.82 / 3.31 |
| Two double columns | 1,276,120 | 1,201,523 | 5.47 / 6.66 | 1.42 / 1.07 |
| Integers, 20 values | 604,328 | 456,935 | 14.69 / 20.09 | 1.03 / 1.36 |
| Logicals | 193,739 | 109,401 | 14.95 / 23.85 | 0.45 / 0.81 |
| Doubles, 50% missing | 4,223,889 | 3,599,645 | 64.27 / 71.50 | 6.66 / 2.56 |
| Doubles, 0.1% missing | 7,062,848 | 7,062,848 | 13.53 / 13.97 | 2.90 / 2.85 |
| First 20,000 rows missing | 5,651,793 | 5,651,793 | 26.83 / 27.15 | 2.65 / 2.61 |
| Independent masks | 6,396,318 | 6,396,318 | 25.17 / 25.32 | 6.70 / 6.65 |
| One bit changed per mask | 6,380,212 | 6,380,212 | 25.81 / 26.02 | 6.67 / 6.66 |
| All missing | 136 | 136 | 1.37 / 1.34 | 0.19 / 0.18 |
| No missing values | 7,061,959 | 7,061,959 | 13.68 / 13.97 | 2.89 / 2.92 |

Three of the 29 workspaces in `tools/workspaces.R` gain from masks:
`health_survey` 67 KiB (2.8%), `growth_panel` 47 KiB (2.5%) and `baseball`
6 KiB (0.3%). Without masks the largest increases among 284 data sets of
installed packages are 5.6% for `sandwich::InstInnovation` and 4.1% for
`pwt10::pwt10.0` and `pwt10::pwt10.01`.

The rule of one byte for each value is no higher because of columns such as
a sequence number that is missing where another column is. With half of the
rows missing, trying a mask only from 1.5 bytes on made two such tables 41
and 48% larger. It changed no workspace and none of the data sets, and
saved 2.4 ms on `health_survey`.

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
one-bit changes. The blocks kept of the values present take at most
2 MiB more. With them, one save of the shared doubles went from 88.2 to
89.6 MiB.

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
