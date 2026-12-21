# Grouping and predicting column values

Compact mode tries linear prediction, mixed radix and derived columns by
default, along with [alignment and numeric prediction](prediction.md).
Balanced mode already tries derived columns. Set `RWS_GROUP=1` to try
stable grouping in either mode. Group lookup (`RWS_GROUP_LOOKUP`) is an
independent prediction method and stays on in compact mode.

Set a switch to `0` to disable that method. This example adds grouping,
linear prediction and mixed radix to balanced mode.

```r
Sys.setenv(RWS_GROUP = "1", RWS_LINEAR = "1", RWS_RADIX = "1")
rws::rws_save("workspace.rws", compress = TRUE)
Sys.unsetenv(c("RWS_GROUP", "RWS_LINEAR", "RWS_RADIX"))
```

Only a smaller block, counting headers, can replace the current winner.
The writer still compares that result with any proposed subdivision.
Grouping, linear and mixed-radix blocks set bit 24 in the feature
bitmap, and one that follows a [payload reference](payloads.md) to at
least 1,024 integers or doubles sets bit 29 as well. Derived blocks set
bit 25. Sums and differences set bit 26 as well, and quotients bit 27.
A derived block that names a column of a row map sets bit 30,
an array that carries recycled tables sets bit 32, and a block that
takes a key past its first 24 MiB sets bit 31.
Readers check the required features before restoring bindings and need
no switches.

For a format 1 reader that supports only the first three methods, set
`RWS_DERIVED=0` when writing. The file still uses format 1 and requires
support for any other features it uses.

## What the writer tries

* **Stable grouping** (`RWS_GROUP`) sorts values by one or two earlier
  columns with the same number of rows. Rows with equal keys keep their
  relative order. The writer samples up to 512 values and ranks orders by
  the widths of successive differences. It tries the best single key and
  a pair if the sample improves on the single key. It skips orders that
  do not improve on the original sample. It compresses the grouped bytes
  and, when possible, the differences between grouped values. The reader
  repeats the sort and puts each value back in its original position.
  The permutation takes no space in the file. For example, grouping
  destination codes by carrier and flight number can expose long runs.
* **Linear prediction** (`RWS_LINEAR`) samples earlier columns, picks the
  strongest correlation with a usable slope, and tries the next fit if
  a double residual would use the reserved exception code. The slope
  travels in the block as a signed integer in units of 1/65536. The reader
  multiplies the key by that integer, divides by 65536 with truncation
  toward zero, and adds the exact residual. This can help with measurements,
  such as the lengths and widths of diamonds. The writer also samples
  adjacent pairs. If a majority of the pairs with changing keys agree
  on a nonzero slope, it can try that slope even when the overall
  correlation is low. For example, subtracting 3,600 times the hour
  from an hourly timestamp can leave a constant for each day.
* **Mixed radix** (`RWS_RADIX`) tries mapping integers of the form
  `100 * q + r` to `60 * q + r`, with nonnegative `q` and `0 <= r < 60`.
  It tries both the recoded values and successive differences. For example,
  1359 and 1400 become consecutive integers. The method also tries the
  difference of the two most recent eligible integer columns after this
  mapping to predict another column, such as a delay. The writer skips
  a key if any value in the block cannot be recoded. A missing key
  contributes zero. A missing target stays missing. There is no date,
  time zone or midnight adjustment.
* **Derived columns** (`RWS_DERIVED`) use full-precision earlier numeric
  values. The writer samples 64 rows for a quotient or remainder with
  divisor 10, 60, 100 or 1,000. For example, two columns might hold the
  hour and minute of a third column given in HHMM. For negative keys
  division rounds down. Fractional keys, missing values and keys outside
  the range of nonmissing R integers predict zero for these two methods.
  The writer also tries `a * x + b`, fitting up to 16 consecutive groups
  per block. This can help with unit conversions and values normalized
  separately by group. A run of eight misses can start a new group.
  Boundaries and coefficients go in the block. The reader repeats the
  arithmetic with separate binary64 rounding after each operation.
  A build without suitable floating-point arithmetic skips these fits
  and refuses files that require them. As a separate trial, the writer
  tries the sum, difference or quotient of two earlier columns. In a
  linear model without an offset, `lm.fit()` computes the fitted values as
  the response less the residuals, so whichever of the three comes last
  follows from the other two. A rate is the quotient of two columns that
  are often stored with it, as a batting average is of hits and at bats,
  or a Wald statistic of an estimate and its standard error. On 64
  sampled rows the writer compares the target with the sum and both
  differences of every pair of keys, and for doubles with both quotients,
  and tries the pair that comes within about ten significant digits, or
  rounds to the same integer, on the most rows, if that is at least seven
  in eight. Ties go to sums, then to differences. R gives a double for
  every quotient, so an integer is never tried as one, but its keys can
  be integers, divided as doubles as R divides them. A missing or infinite
  term, and a result that is not finite, as over a zero divisor, predict
  zero. The same arithmetic and refusal apply as for the fits.
  The arithmetic methods store the XOR of the predicted and actual bits,
  shuffled and compressed. [Scattered changes](#scattered-changes)
  store gaps and replacements. Every miss is corrected, including
  negative zeros and individual NaN patterns. A response written after its
  fitted values and residuals can miss their sum in the last bit. So can
  fitted values in rows with zero weight, which `lm.wfit()` computes
  separately, and in a fit with an offset, which it adds back. Those rows
  cost a few bits.
* **Recycled tables** (`RWS_DERIVED`) are what `sweep()` and `scale()`
  leave: an array of doubles that is an earlier array of its length less,
  or over, a table with an entry for each cell of some of its dimensions.
  The departures of a grid from the mean of each of its cells are one, and
  so are counts over a size factor for each column. Every block of the
  array needs the whole table, so the array carries it ahead of its data,
  and its blocks name the earlier array as their key. The table itself
  need not be in the workspace, or be written before the array: variables
  are written by name, and `anomaly` comes before `cell_mean`. The writer
  makes the table from the two arrays. For each run of consecutive
  dimensions, smallest table first, it takes 16 entries and three
  elements of each, and goes on if the elements of most entries agree on
  what was subtracted from them, or on what they were divided by, and the
  entries differ. An entry is then the value that gives the most of up to
  eight of its elements to the bit. For a division that can be a
  neighbour of what any one element says, since a quotient of rounded
  numbers can be one off in its last place. `scale()` subtracts and then
  divides, and nothing in its result tells the two tables apart, so they
  are taken from where it leaves them, the attributes `scaled:center` and
  `scaled:scale`. The writer then measures the blocks that the key covers
  with the table and without, until they have saved more than the table
  takes, and drops the table if they never do. A row dictionary, a wide
  layout or a missing mask is measured against the blocks and the table
  together, and has no use for a table: the table is written only if the
  array is written as ordinary blocks. Each block then tries the table
  after its other encodings, so that those are chosen as they would be
  without it. The reader subtracts
  and divides as R does, with a separate binary64 rounding after each, and
  the same refusal applies as for the fits. A key or a result that is not
  finite predicts zero.

Column names and classes play no part in the search. A block holds at most
65,536 integers or dictionary indices, or 32,768 doubles. Each block has
its own ordering and arithmetic state. For the first three methods, the
writer verifies decimal doubles by converting back and comparing all
eight bytes. Exceptional patterns
travel verbatim with the residuals. If more than one eighth of the block
needs exceptions, the writer drops the arithmetic trial.

## Costs and limits

On the 29 [benchmark workspaces](workspaces.R), skipping stable grouping
in compact mode cut total save time from 20.28 to 16.56 seconds and added
792,840 bytes (0.50%) and 27 ms of load time. The largest increase was
5.11% on `diamonds`. Skipping linear prediction as well would have made
that file 15.95% larger. See the [scorecard](codec-scorecard.md) for the
build and measurements.

The first three methods share up to 20 MiB of keys per writer or reader
and 512 KiB of sorting space. This is in addition to the separate history
used by `RWS_PREDICT` when enabled. The history keeps the first 524,288
rows of the last ten keys of at least 1,024 rows.
These are literal integer vectors and doubles, and ordinary string
dictionary indices.
All three can compress ordinary dictionary indices. A dictionary enters
the history after its first block and becomes available
once all retained rows are filled. An integer or double vector written
as a reference to an
[equal or transposed payload](payloads.md#a-reference-as-a-column-key)
is a key too, and takes one of the ten slots as a literal does. A reader
counts it only in a file that sets bit 29, which either kind of reference
can require. The stored keys follow the original row order.

Integer and dictionary keys retain their signed 32-bit values. Doubles in
[-2097152, 2097152) are multiplied by 1024 and truncated toward zero.
Other doubles contribute zero. Loss of key precision affects how well
prediction works. The residuals and stable tie order preserve the values.

For a grouped block, the writer and reader use counting sort when the
number of buckets is at most the number of rows. Each integer from the
smallest to the largest nonmissing key gets a bucket, with one more at
the front for missing keys if present. The counts reuse the radix sort's
scratch space. Wider ranges use radix sort. Both sorts place row numbers
in their original order on the first pass, preserving ties. For two keys,
this choice applies to the secondary key, sorted first. A stable radix
sort by the primary key then preserves that order within each group.

Derived columns have a separate 24 MiB budget for up to 16 earlier literal
integer and double vectors with at least 1,024 rows. A long key can use
space that would otherwise hold several short ones. One over the whole
budget counts as all of it, and keeps up to 64 MiB of itself. Older keys
leave first, the same ones as if a long key kept only its first 24 MiB,
which is all of it that a reader keeps without bit 31 (#457).
Dictionary indices and references do not advance this history. The
reader only keeps it when the file uses a derived block. The writer's
keys stay in the vectors they were written from until a callback could
change those, as the candidates of [equal payloads](payloads.md) do, and
are copied before it, no further than their first 24 MiB: the writer
refers to no more of them after that. The reader's stay in the vectors
it has read, each of which it holds, whole, for as long as a key points
into it. No other
code can reach those vectors until the reader gives something it has
read to an unwrap method, or to R's unserialization as an object that
what it reads refers to. Before the first time it does, the reader copies its
keys, and from then on it copies each key as it reads it: what the code
was given can stay within its reach, and R code runs at more points of a
load than a reader could copy at, down to the event handlers of each
look for an interrupt.

In balanced and compact modes a table that selects rows of an earlier one
usually takes a [row map](row-maps.md). Its columns go into a second
history of up to 32 keys within another 24 MiB, also oldest first, so
that a model fit to the table can use its response as a key. They never
push the source of a later map out of the first history. A block names
these keys after the first 16, newest first, and a reader keeps them from
the start of a file that sets bit 30. In the benchmark workspace of
`tools/benchmark.Rmd`, the fitted values of both models follow from the
response and residuals, and each table's `gain` from its two delays.
That took the compact file from 23.46 to 21.25 MB, with no measurable
change in save or load time. Peak memory grew by 27 MB on save and 22 MB
on load.

A recycled table is looked for in arrays of two to four dimensions and
at least 1,024 doubles, over runs of dimensions that leave each entry at
least four elements. The tables of `scale()` are taken as they are, for
a matrix of two rows or more. A table over two dimensions that are not next to
each other, as `sweep(x, c(1, 3), t)` takes, is not found, and neither
are the tables of an array that was centred and scaled without
`scale()`. The tables are a copy: where the workspace also holds the
table, it is written twice. For 100 layers of a 73 by 144 grid of
decimals, the mean of each cell and the departures from it, written in
that order, the compact file went from 8,433,656 to 1,866,970 bytes, of
which the copy is 26,214. For 327,346 flights by six columns and their
`scale()` it went from 2,310,396 to 1,570,424.

The earlier array has to be written first. The variables of a workspace
are written by name, and with the departures ahead of the grid they came
from, the grid is found as the departures less a table of the negated
means. That holds only to the last bit or two, and the departures, the
larger of the two, are written in full: the same three variables as a
workspace went from 8,164,090 to 6,646,652 bytes.

A key over 64 MiB gives tables only for the blocks that its first 64 MiB
cover, and a table along the last dimensions has only the entries that
those elements take. In the air_temperature workspace of `tools/workspaces.R`, whose
grid is 33.6 MB, the departures went from 22.4 MB to 5.7 MB, all of it
in the last quarter, and the file from 27.43 to 10.73 MB. It saved in 327
ms where it took 320, and loaded in 24 ms where it took 33. Of the other
27 workspaces only rna_seq changed, by 0.2%. That was while a key kept
only its first 24 MiB: since it keeps all of the grid, the departures
take 56,878 bytes and the file 5.08 MB, which saves in 350 ms where it
took 344, and loads in 24 ms where it took 26. A callback between the
grid and the departures, such as R's serializer for a deferred string,
takes the file back to 10.73 MB. Sixteen arrays of one shape
that match nothing compare each with up to 15 earlier ones, which added
no measurable time to a compact write of 787 ms.

The writer tries the first promising key of the same length, newest first
across both histories, and looks at every key that a block can name: up
to 16 of the first history and 32 of the second. A model's own vectors
come after the table it was fit to, and a search of only the newest 16
keys can miss the table's response behind them (#456). The search
for sums, differences and quotients compares every pair of those keys, and leaves a
pair once it has missed more of the sampled rows than a winner may. On a data
frame of 20 columns of 100,000 independent doubles, where the last four
columns compare 16 keys, it added no measurable time to a compact write of
115 ms, and comparing quotients as well added none measurable to a write
of 105 ms. Where 16 selections of a table and 16 literals of their length
come ahead of 20 unrelated columns, every block of those compares 48
keys, and a compact write took 216 to 219 ms where it took 213 with the newest
16 keys. Without leaving pairs early it took 232 ms. In a case of that
shape with selections of 50,000 rows, comparing quotients as well took 1
to 2% longer: 201.6 to 203.5 ms where main took 199.4 to 200.0.
Of the 28 workspaces of `tools/workspaces.R`, quotients took 4.5% from
rna_seq, whose DESeq2 data set holds five Wald statistics, each a
coefficient over its standard error, and 4.6% from baseball's batting
averages. They took 1.5% from clinical_trial's ratios to baseline, which
are missing where the baseline is zero, and 0.1% from single_cell. No
workspace saved or loaded measurably slower. growth_panel's GDP per person
is out of reach: 28 numeric columns of the Penn World Table come between
it and the GDP it divides.

Grouping in particular costs time on both write and read. Compare file
sizes and timings on representative workspaces before using these switches.
See [compression diagnostics](diagnostics.md) for counts of winning trials.

## Three-part counts

The `commutes` table reports jobs by age, earnings and industry. Within
each group, the last count equals the total less the preceding two counts.
The writer tests those two keys against earlier totals using the same
64 sample positions as sums and differences. It requires at least two
matches on nonzero counts and fewer misses than the best pair. The
writer keeps the existing bounded key history and compares the complete
block against the other candidates. Balanced mode tries it by default.
Set `RWS_PARTITIONS=0` to skip it or `RWS_PARTITIONS=1` to try it in
compact mode, where other encodings already capture most of the saving.

Method 14 of the integer column filter requires bits 25 and 53. Its
eight-byte header holds the method, the total, the two parts (one byte
per key) and the four-byte row offset. Subtraction is exact in binary64
for all three signed 32-bit inputs. A missing term or a result outside
the nonmissing integer range predicts zero. A header alone means every
row matched. Otherwise the usual shuffled XOR frame follows the header.

## Scattered changes

A cleaned copy can differ from its source in every block. For example,
the copy in [#501](https://github.com/kevinushey/rws/issues/501) replaces
one value in a hundred with `NA`. Predicting each value from the original
leaves a different XOR at every replacement. Storing the replacements
themselves takes just one double per block and a list of positions.

Balanced and compact modes compare 64 scattered positions per block
against the same positions in each derived key of the same length and
type. The key with the most bitwise matches wins the sample, newest
first on ties. The writer needs at least 38 matches to compare the full
block. Balanced mode also estimates one byte per gap from the sample
and skips the trial if those alone would exceed the current block size.
This saves time when unrelated count columns agree on many zeros.
Compact mode tries compressing the gaps even then.

The block needs at least one change and at most one per three elements.
The gaps and replacement values use the same two blocks as a dominant
value. The writer counts both headers and the outer header when comparing
this trial with the others.

Column method 13 stores the key number, a 16-bit change count and a
32-bit starting row ahead of the two blocks. The reader checks the key,
its width and the range it covers. It copies the earlier bytes and
applies the replacements to the copy. Even a key that was itself stored
this way is already decoded, so no chain of references is followed.
The trial shares the existing history and block buffers. A winning block
sets bit 47 along with bit 25. Set `RWS_CHANGES=0` to skip just this
trial or `RWS_DERIVED=0` to skip all derived blocks.

### Measurements

On R 4.6.1, macOS arm64, at `a492e4d`, the table gives the extra bytes
over saving `x` alone in compact mode. For each row start with
`set.seed(1)`, draw `x <- rnorm(1e6)`, pick positions with
`sample.int(length(x), count)` and replace those positions in a copy
`y` with `NA_real_` or `rnorm(count)`. Save `list(original = x, cleaned = y)`.
The first two columns of sizes turn off derived blocks, the first also
turning off prediction, grouping, linear prediction and mixed radix.
The third turns off only scattered changes, leaving the writer free to
use XOR corrections. The last uses all trials.

| Changed | Replacements | Blocks | With prediction | With derived XOR | With changes |
| ---: | --- | ---: | ---: | ---: | ---: |
| 0.1% | NA | 7,061,516 | 6,696,909 | 25,743 | 2,683 |
| 0.1% | Random | 7,060,176 | 6,695,335 | 24,776 | 10,497 |
| 1% | NA | 7,067,800 | 6,720,552 | 232,192 | 13,599 |
| 1% | Random | 7,060,088 | 6,710,545 | 230,022 | 89,994 |
| 5% | NA | 7,074,704 | 6,801,523 | 1,000,196 | 38,991 |
| 5% | Random | 7,060,193 | 6,827,030 | 1,366,855 | 413,965 |
| 25% | NA | 6,051,237 | 5,979,838 | 3,251,997 | 113,115 |
| 25% | Random | 7,060,285 | 6,996,843 | 6,870,844 | 1,976,983 |
| 50% | NA | 4,224,434 | 4,224,434 | 4,224,434 | 4,224,434 |
| 50% | Random | 7,060,448 | 7,060,448 | 7,060,448 | 7,060,448 |

For 1% NA, enabling the trial took compact writes from 31.8 to 32.3 ms
and reads from 4.7 to 2.1 ms, fastest of five in memory. Balanced mode
wrote the same sizes in 13.1 and 13.6 ms and read them in 4.8 and 2.0 ms.
At 25% random replacements the extra work was more noticeable, with
compact writes up from 25.6 to 30.7 ms and reads down from 6.6 to 3.0 ms
(fastest of three). For 16 unrelated vectors of 100,000 normal doubles,
compact writes took 69–71 ms without the trial and 71–72 ms with it in
two runs of seven, with identical sizes. Peak RSS for the 1% NA pair was
131 MiB with either build (median of three fresh processes measured with
`/usr/bin/time -l`, comparing `55e9393` with `a492e4d`).

Two unrelated vectors of a million doubles can come between the original and
the copy. A third evicts the original under the 24 MiB budget. With
32,768 doubles per vector, the 16-key limit comes first. Adding the copy
to an unnamed list took 452 bytes after 15 intervening vectors and
231,628 bytes after 16.
