# Encodings and what they save

A compressed rws stream can store a block of integers as packed bits, as
shuffled bytes or as differences from a prediction. It can store a whole
vector as a reference to an earlier one or as the rows it shares with
another table. The writer tries several of these encodings and keeps the
smallest, counting every header. This article lists the encodings, the
compression modes that try each one, how much each saved on data chosen
to suit it and published work on the same ideas.

For how the writer divides a stream into blocks and compares candidates,
see [How rws saves and restores a
workspace](https://kevinushey.github.io/rws/articles/implementation.html).
For advice on choosing a mode, see [Choosing a compression
mode](https://kevinushey.github.io/rws/articles/compression.html).

All encodings are lossless. The reader learns the encoding from each
block header or vector marker and needs no settings. A stream sets a bit
in its header for each extension it uses. A reader that lacks one stops
before restoring any bindings.

## Which modes try each encoding

Every compressed mode starts from the same pipeline. A numeric vector of
at least 4 KiB starts its own blocks, whose bytes are shuffled into
planes and compressed with Zstandard level 1, or whose values are packed
into a narrow range of bits. The modes differ in which other encodings
they also try.

In the table below

- **yes** means the writer tries the encoding on every eligible block or
  vector.
- **sampled** means it tries the encoding when a quick sample suggests a
  saving.
- **opt-in** means it skips the encoding unless the switch is `1`.
- **indexes** means it does only in the index of a row dictionary.
- **—** means the mode never tries it.

Writes with `compress = FALSE` use none of these encodings. Each switch
is an environment variable read when a write starts. Setting it to `0`
disables the encoding in every mode. Setting it to `1` enables an opt-in
encoding. In balanced mode it can also skip the sample, with the
exceptions below. Fast mode honors `0` for `RWS_STRING_DELTAS`,
`RWS_DEDUP_PAYLOADS` and `RWS_TRANSPOSE`. It never switches to full
hashes. The last column gives the header bits set by each encoding.

| Encoding | Fast | Balanced | Compact | Switch | Bit |
|:---|:--:|:--:|:--:|:---|---:|
| **Numeric blocks** |  |  |  |  |  |
| Shuffled bytes and Zstandard | yes | yes | yes |  |  |
| Packed bits, with a decimal scale and up to three exceptions | yes | yes | yes |  |  |
| Doubles left unshuffled | sampled | sampled | sampled |  |  |
| Reusing a choice on similar blocks | yes | yes | indexes |  |  |
| Outlier plan | — | yes | yes |  |  |
| Subdivision | — | yes | yes |  |  |
| Integer differences | — | sampled | yes | `RWS_DELTA` | 18 |
| Byte alignment | — | sampled | yes | `RWS_ALIGN` |  |
| Prediction | — | sampled | yes | `RWS_PREDICT` | 22 |
| Ordered doubles | — | opt-in | yes | `RWS_ORDERED` | 23 |
| Float32 values | — | yes | yes | `RWS_FLOAT32` | 19 |
| Float32 strides | — | sampled | sampled | `RWS_FLOAT32_STRIDES` | 19, 20 |
| Grid of products and ratios | — | yes | yes | `RWS_GRID` | 15 |
| Per-element scales | — | opt-in | yes | `RWS_SCALES` | 21 |
| Palette | — | opt-in | yes | `RWS_PALETTE` | 17 |
| Patches | — | opt-in | yes | `RWS_PATCHES` | 16 |
| Dominant values | — | — | sampled | `RWS_DOMINANT` | 46 |
| Numeric runs | — | — | sampled | `RWS_RLE` | 48 |
| **Columns** |  |  |  |  |  |
| Stable grouping | — | opt-in | opt-in | `RWS_GROUP` | 24 |
| Linear prediction | — | opt-in | yes | `RWS_LINEAR` | 24 |
| Mixed radix | — | opt-in | yes | `RWS_RADIX` | 24 |
| Derived columns | — | yes | yes | `RWS_DERIVED` | 25, 26, 27, 30, 31, 32 |
| Scattered changes | — | sampled | sampled | `RWS_CHANGES` | 25, 30, 31, 47 |
| Group lookup | — | opt-in | yes | `RWS_GROUP_LOOKUP` | 22 |
| Missing masks | — | opt-in | yes | `RWS_MISSING_MASKS` | 34 |
| Row maps | — | yes | yes | `RWS_ROW_MAPS` | 35, 36 |
| Column contexts | — | opt-in | yes | `RWS_CONTEXTS` | 43, 44 |
| Column steps and differences | — | opt-in | yes | `RWS_CONTEXT_STEPS` | 25, 30, 43, 45 |
| **Strings and text** |  |  |  |  |  |
| Local string dictionaries | yes | yes | yes |  | 2 |
| Large dictionaries | — | opt-in | yes | `RWS_LARGE_DICTIONARIES` | 2, 4 |
| String deltas | sampled | sampled | sampled | `RWS_STRING_DELTAS` | 14 |
| String planes | — | yes | yes | `RWS_STRING_PLANES` | 12 |
| Hexadecimal keys | — | yes | yes | `RWS_HEX` | 13 |
| Zstandard level 6 for text | — | opt-in | yes | `RWS_TEXT_ZSTD` |  |
| Text prefix | — | opt-in | yes | `RWS_TEXT_PREFIX` | 9, 10 |
| **Mixed blocks** |  |  |  |  |  |
| Records | — | sampled | yes | `RWS_RECORDS` | 11 |
| **Whole vectors** |  |  |  |  |  |
| Equal payloads | sampled | sampled | yes | `RWS_DEDUP_PAYLOADS` | 5, 29 |
| Transposed matrices | yes | yes | yes | `RWS_TRANSPOSE` | 29, 33 |
| Matrix selections | — | yes | yes | `RWS_MATRIX_SELECTIONS` | 31, 41 |
| Matrix row dictionary | — | sampled | sampled | `RWS_MATRIX_ROWS` | 37 |
| One-column row dictionary | — | sampled | sampled | `RWS_MATRIX_ROWS` | 37, 38 |
| Shared numeric dictionaries | — | sampled | sampled | `RWS_SHARED_DICTIONARIES` | 28, 37, 38 |
| Wide matrices | — | opt-in | yes | `RWS_MATRIX_ROWS` | 39, 40 |
| Replayed QR matrices | — | opt-in | yes | `RWS_QR` | 42 |

A few switches depend on others. Transposed matrices use the history of
equal payloads, so `RWS_DEDUP_PAYLOADS=0` turns both off. Group lookup
needs the full prediction search, so trying it in balanced mode takes
both `RWS_GROUP_LOOKUP=1` and `RWS_PREDICT=1`. `RWS_MATRIX_ROWS=0`
disables row dictionaries, including shared ones, and wide matrices. It
leaves replayed QR matrices to `RWS_QR`. Set `RWS_SHARED_DICTIONARIES=0`
to disable just sharing. Setting it to `1` keeps the one-column
eligibility checks and the sample of 32 distinct values used to estimate
overlap. `RWS_CONTEXTS=0` turns off column steps and differences as
well. Trying them in balanced mode takes `RWS_CONTEXTS=1`. Setting
`RWS_DERIVED=0` disables differences and scattered changes. Set
`RWS_CHANGES=0` to disable just scattered changes. `RWS_CHANGES=1` keeps
the sample and the balanced mode size estimate. For the row
dictionaries, `RWS_MATRIX_ROWS=1` keeps the sample but tries blocks of
under two bits per element, which balanced mode otherwise skips. A build
without exact IEEE 754 double division skips the grid, per-element
scales and replayed QR matrices.

## What each encoding saved

Each row compares two in-memory writes of one input. The first turns the
encoding off with its switch. The second uses the defaults of the mode
shown, with `RWS_GROUP=1` for the stable grouping example. The outlier
plan and subdivision have no switch, so their rows compare fast mode
with balanced mode. Where another switch also applies, the row names it.

The inputs are built to give each encoding something to find. The
savings show what an encoding can do, not what to expect on typical
data. On data without the pattern, an encoding usually saves nothing and
still costs the time of its trial.

| Encoding | Mode | Input | Bytes before | Bytes after | Saved | Save ms | Load ms |
|:---|:---|:---|---:|---:|---:|---:|---:|
| Outlier plan | fast → balanced, `RWS_MATRIX_ROWS=0` | decimals with 20 outliers | 782,594 | 350,139 | 55% | 2.7 → 3.2 | 1.0 → 0.1 |
| Subdivision | fast → balanced | decimals whose range changes | 147,381 | 89,470 | 39% | 2.0 → 9.7 | 0.6 → 0.2 |
| Integer differences | balanced | running total of small steps | 77,432 | 75,144 | 3% | 1.0 → 0.4 | 0.3 → 0.1 |
| Integer differences | balanced, `RWS_PREDICT=0` | running total of small steps | 203,759 | 75,144 | 63% | 0.6 → 0.4 | 0.1 → 0.1 |
| Prediction (stride) | balanced, `RWS_MATRIX_ROWS=0` | hourly timestamps | 525,029 | 365,854 | 30% | 1.0 → 2.0 | 0.4 → 0.5 |
| Prediction (column difference) | balanced | delay = actual − scheduled | 1,116,171 | 982,712 | 12% | 4.8 → 5.2 | 0.3 → 0.7 |
| Ordered doubles | compact | sorted fractional timestamps | 609,150 | 506,110 | 17% | 1.4 → 2.3 | 0.2 → 0.5 |
| Float32 values | balanced, `RWS_MATRIX_ROWS=0` | float32 temperatures in hundredths | 400,721 | 311,936 | 22% | 3.8 → 4.3 | 0.4 → 0.6 |
| Float32 strides | balanced | float32 grid with time first | 238,918 | 175,749 | 26% | 4.9 → 4.6 | 0.8 → 0.6 |
| Grid | balanced, `RWS_MATRIX_ROWS=0` | integers divided by 3 | 581,414 | 350,091 | 40% | 3.6 → 4.3 | 1.3 → 0.1 |
| Per-element scales | compact, `RWS_MATRIX_ROWS=0` | three significant digits | 472,960 | 328,658 | 31% | 8.8 → 14.2 | 0.2 → 0.4 |
| Palette | compact | 1,000 distinct doubles | 421,110 | 305,800 | 27% | 6.9 → 6.8 | 1.2 → 0.1 |
| Patches | compact | 0 to 15 with 400 large outliers | 108,300 | 102,516 | 5% | 7.4 → 7.4 | 0.2 → 0.4 |
| Dominant values | compact | 95% zeros with scattered random doubles | 99,245 | 83,832 | 16% | 6.5 → 6.8 | 0.2 → 0.1 |
| Numeric runs | compact | 10,000 measurements repeated 5 to 20 times each | 85,939 | 76,545 | 11% | 5.9 → 6.5 | 0.12 → 0.09 |
| Stable grouping | compact, `RWS_CONTEXTS=0` | departure minute by flight | 525,164 | 399,702 | 24% | 7.1 → 8.2 | 0.08 → 0.6 |
| Linear prediction | compact | width close to length | 470,998 | 454,439 | 4% | 9.7 → 9.9 | 1.1 → 0.6 |
| Mixed radix | compact | HHMM times and delays | 181,875 | 180,184 | 1% | 10.0 → 13.1 | 1.3 → 1.4 |
| Derived columns | compact | Fahrenheit from Celsius | 288,906 | 241,541 | 16% | 24.1 → 25.5 | 2.4 → 0.6 |
| Derived columns (sums) | compact | response, residuals and fitted values | 4,264,605 | 2,839,249 | 33% | 12.9 → 13.1 | 1.2 → 1.5 |
| Derived columns (quotients) | compact | batting averages | 454,941 | 261,385 | 43% | 19.2 → 19.5 | 2.0 → 0.7 |
| Derived columns (recycled tables) | compact | a grid and its departures from the mean of each cell | 984,864 | 368,081 | 63% | 32.1 → 38.5 | 1.2 → 0.7 |
| Scattered changes | balanced | normal doubles and a copy with 1% replaced by NA | 1,459,035 | 1,414,978 | 3% | 2.7 → 2.8 | 1.0 → 0.4 |
| Group lookup | compact | aircraft model by plane | 314,493 | 314,493 | 0% | 18.2 → 19.0 | 2.2 → 2.1 |
| Group lookup | compact, `RWS_CONTEXTS=0` | aircraft model by plane | 452,349 | 332,310 | 27% | 6.1 → 6.9 | 0.3 → 0.8 |
| Missing masks | compact | 10 double columns sharing NAs | 5,856,376 | 5,724,944 | 2% | 77.8 → 106.8 | 15.8 → 5.2 |
| Missing masks | compact | 10 logical columns sharing NAs | 193,509 | 109,629 | 43% | 18.6 → 46.4 | 0.4 → 3.4 |
| Row maps | compact | table and a sorted copy | 4,662,489 | 2,756,386 | 41% | 34.1 → 38.1 | 1.4 → 1.4 |
| Column contexts | compact | random tests and visits, a unit by test and a flag by visit | 272,161 | 249,006 | 9% | 24.9 → 48.4 | 1.7 → 3.5 |
| Column steps and differences | compact | visits a few common gaps apart, each a few common durations long | 539,202 | 336,202 | 38% | 25.7 → 36.3 | 1.4 → 10.3 |
| Large dictionaries | compact | 8,000 labels after 100,000 strings | 440,357 | 383,793 | 13% | 22.8 → 25.3 | 3.7 → 3.5 |
| String deltas | balanced | identifiers and a sorted half | 870,458 | 647,998 | 26% | 11.0 → 10.5 | 21.8 → 21.0 |
| String planes | balanced | phone numbers | 924,884 | 708,835 | 23% | 9.8 → 13.9 | 17.7 → 15.9 |
| Hexadecimal keys | balanced | mixed keys and UUIDs | 968,800 | 810,531 | 16% | 2.5 → 3.2 | 6.7 → 7.0 |
| Zstandard level 6 for text | compact | deparsed functions | 182,114 | 169,332 | 7% | 6.3 → 11.0 | 1.3 → 1.2 |
| Text prefix | compact | deparsed functions | 179,948 | 169,332 | 6% | 6.9 → 10.9 | 1.4 → 1.3 |
| Records | balanced | 20,000 small records | 766,888 | 335,250 | 56% | 9.9 → 12.8 | 7.0 → 6.1 |
| Equal payloads | balanced | `list(x, x + 0)` | 2,787,436 | 1,393,749 | 50% | 3.1 → 1.5 | 1.4 → 1.0 |
| Transposed matrices | balanced | `list(m, t(m))` | 2,824,351 | 1,412,182 | 50% | 1.9 → 1.0 | 0.9 → 0.6 |
| Matrix selections | compact | matrix, training rows and test rows | 2,824,467 | 1,414,723 | 50% | 4.4 → 3.2 | 0.8 → 0.5 |
| Matrix row dictionary | balanced | QR matrix of a model with two factors | 428,716 | 37,183 | 91% | 16.0 → 25.0 | 2.8 → 1.1 |
| One-column row dictionary | balanced | fitted values for 3,000 doses | 342,553 | 177,198 | 48% | 2.0 → 2.6 | 0.6 → 0.3 |
| Shared numeric dictionaries | compact | three samples from one price list | 692,846 | 591,550 | 15% | 12.9 → 11.9 | 0.7 → 0.6 |
| Wide matrices | compact | four rows of 50,000 integers | 176,799 | 25,210 | 86% | 4.8 → 9.7 | 0.2 → 0.5 |
| Replayed QR matrices | compact | QR matrix of a model with a factor, a count and a price | 406,986 | 153,890 | 62% | 31.0 → 67.4 | 0.8 → 0.5 |

These measurements come from commit `e5db931` with R 4.6.1 and the
bundled Zstandard on an Apple M4 Pro, except the float32 values row,
which comes from commit `a175739`. Sizes depend only on the build and
the input. Each time is the median over three R processes of the fastest
of seven runs. The one-column row dictionary was measured the same way
at commit `9e601e4`, float32 strides at commit `9efb07f`, sums of
derived columns at commit `a578922`, derived quotients at commit
`58898a9`, recycled tables at commit `a6581ab`, and matrix selections at
commit `844efa4`. The outlier plan, both prediction rows, ordered
doubles, the grid, per-element scales and mixed radix were measured at
commit `2121bfa`, large dictionaries at commit `3033521`, replayed QR
matrices at commit `2543b9d`, column contexts at commit `ed30160`,
dominant values at commit `a6f9466`, scattered changes at commit
`a492e4d`, numeric runs at commit `0f3dcf9` and shared numeric
dictionaries at commit `15f8544`. The stable grouping and group lookup
rows were measured when grouping became opt-in, with the same
three-process comparison. `tools/encodings.R` in the source repository
builds the inputs and repeats the measurements.

### When encodings overlap

Several encodings can find the same pattern. Turning one of them off
then lets another one win, and the row shows only what the first adds to
the rest. A running total of small steps saves 3% from integer
differences in balanced mode because prediction from adjacent values
already finds most of the pattern. With prediction off, integer
differences save 63%.

The one-column row dictionary wins on several inputs built for other
encodings, since their values repeat far apart. The rows that name
`RWS_MATRIX_ROWS=0` turn it off to show the encoding the input was built
for. The script also runs the grid and scales with the defaults. With a
million possible numerators instead of ten thousand, the grid wins on
thirds. At six significant digits instead of three, scales win on the
same lognormal draw. When a one-column dictionary trial measures the
ordinary blocks after building its index, it can reuse that index to
find each short decimal once across blocks. It does so for doubles with
at least four rows per distinct value. A column whose blocks the context
trial already measured uses that cost instead.

Column contexts can find the patterns in departure minutes and aircraft
models too. With contexts on, the departure minutes took 391,929 bytes
in compact mode and 399,702 with stable grouping enabled. The script
also turns contexts off to measure grouping and group lookup separately.
It compares a table of aircraft IDs and one random value per aircraft
with the same columns in a plain list. Only the table can use column
contexts. Group lookup still saves space on the list with the compact
defaults.

## Notes on each encoding

The notes in the `tools` folder of the source repository describe the
trials and their limits and give earlier measurements. They are linked
below.

### Numeric blocks

A block of numbers is first **shuffled** so the first byte of every
element is followed by the second byte of every element, and so on. Each
byte plane gets its own Zstandard frame unless a single frame for all of
them is smaller, which compact mode checks more often. Doubles with
repeated values are also tried unshuffled. **Packing** subtracts the
smallest value and stores each element in as few bits as the range
needs. Doubles with up to nine decimal places pack as whole numbers over
a power of ten. Up to three distinct exceptions, such as `NA` or
negative zero, keep their exact bits. Fast and balanced modes reuse the
choice made on a full block for up to seven blocks that look similar.
Compact mode considers every block on its own, except in the index of a
row dictionary. It searches those blocks as balanced mode does, adding
patches, dominant values, integer differences and, in blocks where many
rows repeat the one before, unshuffled frames.

For blocks of at least 8,192 doubles, the **outlier plan** packs a
narrower range and keeps up to three outlying values as exceptions.
**Subdivision** splits a block into smaller blocks with their own ranges
when a sample finds that the range changes inside it. When ordinary
packing fails, balanced mode requires two promising samples out of four.
Compact mode needs only one. The writer encodes every smaller block to
compare the total with the whole block, which costs time on save.

**Integer differences** pack the differences between successive
integers, and in compact mode exact decimals
([delta.md](https://github.com/kevinushey/rws/blob/main/tools/delta.md)).
**Byte alignment** pads packed doubles of 5 to 7 bits or 9 to 15 bits to
whole bytes so that Zstandard can match repeated values. It uses the
existing format. **Prediction** tries four methods: adjacent values, a
common stride, the first of two earlier columns minus the second, and a
lookup keyed on earlier columns. Balanced mode skips blocks of fewer
than 8,192 values and samples the rest. The reader keeps up to 20 MiB of
keys from earlier columns
([prediction.md](https://github.com/kevinushey/rws/blob/main/tools/prediction.md)).
**Ordered doubles** store first or second differences of the bit
patterns of nearly sorted doubles, treated as integers. **Float32
values** are blocks of doubles that are all single-precision floats, as
read from netCDF files and rasters, but for one other value such as
`NA`. Their 32-bit patterns become keys in the order of the values.
Balanced mode stores the differences between successive keys, and
compact mode also tries the keys themselves. Each byte plane of the four
gets its own Zstandard frame. Balanced writes of NOAA’s gridded
temperatures came out 2% to 33% smaller
([float32.md](https://github.com/kevinushey/rws/blob/main/tools/float32.md)).
In an array, both modes also sample whether differences from the key one
stride back, along a later dimension, take fewer bits, and store those
if so. With time or latitude first, NCEP’s temperatures came out another
13% to 15% smaller and CPC’s 3%. With longitude first, sizes stayed
within 0.03%.

The **grid** expresses doubles as integers multiplied by the reciprocal
of a power of ten or divided by an integer from 3 to 64. **Per-element
scales** give each double its own power of ten when the values have few
significant digits but different magnitudes
([grid.md](https://github.com/kevinushey/rws/blob/main/tools/grid.md),
[scales.md](https://github.com/kevinushey/rws/blob/main/tools/scales.md)).
Both check that the result gives back the original bits.

A **palette** replaces up to 2,048 distinct values in a block with codes
([palette.md](https://github.com/kevinushey/rws/blob/main/tools/palette.md)).
**Patches** pack a narrow range and store up to 1,024 exceptions with
their positions
([patches.md](https://github.com/kevinushey/rws/blob/main/tools/patches.md)).

Compact mode samples 64 elements for a **dominant value**. If the sample
suggests a majority, the writer checks the whole block. When at least
two thirds of the elements have the same bits, it can store that value
once. A block of mostly zeros, for example, can have thousands of
scattered measurements. The writer counts the zeros before each
measurement and compresses those gaps separately from the measurements.
If the replacements are all the same, as when they are all `NA`, it
writes just one. The context sample gets the same budget as before this
trial. The final choice uses the actual block sizes, including any
savings from dominant values. Set `RWS_DOMINANT=0` to skip the trial.

For **numeric runs**, compact mode samples 16 adjacent pairs in each of
eight stretches. At least 80 of the 128 pairs must match bit for bit and
the first value must change at least five times between stretches. This
skips many blocks of zeros with scattered exceptions. The writer looks
for run boundaries in at least six stretches. It also tries long runs,
where each stretch has at most one boundary.

The writer skips the trial if the column filter is already winning.
Otherwise it counts the runs. With at most one run per three elements on
average, the writer tries packing and compressing the run lengths and
the values separately. A measurement repeated 5 to 20 times, for
example, needs just four bits for its length after subtracting five.
Runs start over at each block boundary. Both streams and their headers
have to beat the other encodings, including unshuffled Zstandard. Set
`RWS_RLE=0` to skip the trial.

### Columns

The column encodings use earlier vectors with the same number of rows.
**Stable grouping** sorts values by one or two earlier columns, without
storing the order. Set `RWS_GROUP=1` to try it in balanced or compact
mode. The reader repeats the sort automatically. **Linear prediction**
subtracts a multiple of an earlier column. **Mixed radix** reads
integers such as 1359 as hours and minutes, so that 1359 and 1400 become
consecutive. **Derived columns** predict a column as a quotient, a
remainder or a linear function of an earlier one, or as the sum,
difference or quotient of two earlier ones, such as fitted values from a
response and residuals, or a rate from what it is a rate of. An array
that [`sweep()`](https://rdrr.io/r/base/sweep.html) or
[`scale()`](https://rdrr.io/r/base/scale.html) made of an earlier one is
that array less, or over, a table recycled along it, which is written
ahead of the array. They store the XOR of the predicted and actual bits
([columns.md](https://github.com/kevinushey/rws/blob/main/tools/columns.md)).
**Scattered changes** use the same history to find an earlier integer or
double vector that matches most of a block bit for bit. With at most one
change in three elements, the writer tries storing the positions and
replacements as for a dominant value. A cleaned copy with the same
missing value at every changed position stores that value once per
block. The reader copies the earlier values before applying the changes.
Balanced mode skips the trial when its sample suggests the gaps alone
would take more bytes than the current block, allowing one byte per gap.
**Group lookup** predicts a value from the last row with the same key
when too few sampled keys repeat for ordinary lookup.

**Missing masks** store the positions of missing values once for several
columns of the same length. Logical columns saved the most in our
measurements and took the longest to expand on load
([missing-masks.md](https://github.com/kevinushey/rws/blob/main/tools/missing-masks.md)).
**Row maps** store a data frame whose columns are a selection of the
rows of an earlier one as a bitmap or index of those rows. On the four
flight tables of issue
[\#272](https://github.com/kevinushey/rws/issues/272), row maps took the
file from 6.9 MB to 4.5 MB and the save from 1.20 to 0.70 seconds
([row-maps.md](https://github.com/kevinushey/rws/blob/main/tools/row-maps.md)).

**Column contexts** code a column of a data frame from what the columns
before it, and the row before, make likely: a unit that usually follows
from the test, or a flag that usually follows from the visit. The
column’s distinct values are written once, and each row is a number that
an adaptive model of counts gives fewer bits the likelier it is. The
reader keeps the same counts as it goes, so nothing of the model is
written. It suits columns of 1,024 to 2,097,152 rows: logical, integer
and double columns of up to a quarter as many distinct values as rows,
and character columns that take a local dictionary or have up to a
quarter as many labels as rows. The reader decodes a row at a time, so a
file that uses them loads more slowly. On the clinical trial tables of
the benchmark, the file went from 1.6 MB to 0.77 MB, and loading took
1.5 times as long
([contexts.md](https://github.com/kevinushey/rws/blob/main/tools/contexts.md)).
**Column steps and differences** number such a column of whole numbers
by its steps, or by its differences from an earlier column of as many
rows, and code those: the times of a sorted event log, whose gaps take a
few values, or the end of a visit, which is one of a few durations after
its start. Integer columns qualify, and double columns of whole numbers
of at most 2^52, such as dates and times in whole seconds. On the
synthetic health records of the benchmark, the file went from 2.38 MB to
2.10 MB, and loading took 1.5 times as long.

These encodings keep a bounded history of earlier columns on both sides:
up to 20 MiB of keys for grouping, linear prediction and mixed radix, 24
MiB for derived columns and 48 MiB for row maps, which matrix selections
share. A column counts no more than 24 MiB against either, but keeps up
to 64 MiB of itself for what follows from it, which a file that uses
more than its first 24 MiB marks with bit 31. Derived columns can also
use another 24 MiB of columns written through row maps. Both sides leave
the columns of the last three where they are. The writer copies those in
its history only before it calls anything that could change them, such
as R’s serializer for a compiled function. The reader copies them, and
each later one as it reads it, once it gives something it has read to
other code: an unwrap method, or R’s unserializer for an object that
refers to others. Column contexts keep a copy of their own of the last
24 columns, at four bytes a row, within 48 MiB.

### Strings and text

Every compressed mode can give a character vector of at least 1,024
elements a **local dictionary**: each distinct string once, then an
index per element packed like integers. The indices take only as many
bits as the column has labels, however many strings came before it. The
writer skips the dictionary for long runs or short cycles, which
ordinary references already compress well. A local dictionary holds up
to 4,096 labels and at most one for every two elements. For short
columns, or columns with fewer than 16 elements per label, the writer
estimates the cost before using one. **Large dictionaries** allow up to
16,384 labels for each region of 65,536 rows
([large-dictionaries.md](https://github.com/kevinushey/rws/blob/main/tools/large-dictionaries.md)).
A column of a data frame can have a dictionary of more labels, up to a
quarter of its rows, if its indices are coded from their contexts.

**String deltas** store references to earlier strings as small steps
from the previous one, which suits a sorted subset of an earlier vector.
The sample looks at 32 pairs of adjacent elements, so even fast mode
takes it
([string-deltas.md](https://github.com/kevinushey/rws/blob/main/tools/string-deltas.md)).
**String planes** shuffle the bytes of a block of new strings that all
have the same width, such as phone numbers or timestamps
([string-planes.md](https://github.com/kevinushey/rws/blob/main/tools/string-planes.md)).
**Hexadecimal keys** pack 32-digit keys and UUIDs into 16 bytes each
([hex.md](https://github.com/kevinushey/rws/blob/main/tools/hex.md)).

All modes compress with Zstandard level 1. At levels 6 and 9, filtered
numeric data came out within 1% of the same size and took two to six
times as long to write. For blocks with at least 4 KiB of text or
metadata, compact mode also tries a **text prefix** at **level 6** from
up to 2 MiB of the preceding text blocks. It tries level 6 independently
unless the prefix saved at least an eighth or string planes or
hexadecimal keys saved a sixteenth over the ordinary frame
([text-compression.md](https://github.com/kevinushey/rws/blob/main/tools/text-compression.md),
[text-prefixes.md](https://github.com/kevinushey/rws/blob/main/tools/text-prefixes.md)).
On a million ordered identifiers, the prefix took the file from 518,770
to 219,300 bytes and the save from 114 to 319 ms.

### Mixed blocks

**Records** gather the short numeric fields of small lists into separate
streams within a block, so a list of records compresses more like a
table. Balanced mode first checks that the first 32 values pack into at
most 24 bits each when the fields are all doubles or all nonscalar
integer vectors
([records.md](https://github.com/kevinushey/rws/blob/main/tools/records.md)).

### Whole vectors

These encodings store a vector by reference to an earlier one. The
restored vectors still occupy separate memory.

**Equal payloads** refer to an earlier vector with the same bytes. Both
sides keep up to 256 recent vectors of at least 16 KiB, within 16 MiB.
Fast and balanced modes compare a sample of nine words before checking
every byte
([payloads.md](https://github.com/kevinushey/rws/blob/main/tools/payloads.md)).
**Transposed matrices** refer to an earlier integer or double matrix
whose transpose has the same bytes
([matrix-transpose.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-transpose.md)).
**Matrix selections** store an integer or double matrix whose rows, or
whose columns, are those of an earlier matrix as a bitmap or index of
them, as a training set is of the data it was split from. The earlier
matrix has to be at most 64 MiB and still in the history of row maps,
which holds the last 32 integer or double vectors of at least 1,024
elements within 48 MiB. On two of the benchmark’s workspaces they took
31% and 35% off the file
([matrix-selections.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-selections.md)).

The **matrix row dictionary** stores each distinct row of a tall integer
or double matrix once, sorted, with an index per row. On the flight
analysis in the benchmark, it took the QR matrix of a linear model from
39.8 MB to 12.1 MB in balanced mode. The **one-column row dictionary**
stores other integer and double vectors the same way, when a sample
shows many distinct values repeating far apart, as fitted values and
residuals do. **Shared numeric dictionaries** let several vectors draw
from the same set of prices, for example. Each vector keeps its own
index and adds any prices missing from the earlier dictionary. The
writer measures the new index too, since each entry can take more bits.
**Wide matrices** of at least two rows and 1,024 columns store each row
as its own run of blocks, which takes bit 40 as well past 16 rows
([matrix-rows.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-rows.md)).

**Replayed QR matrices** store the QR matrix of an
[`lm()`](https://rdrr.io/r/stats/lm.html) or
[`glm()`](https://rdrr.io/r/stats/glm.html) fit as the model matrix it
was computed from, a scalar for each step of the computation and the
first rows of the result. The reader runs the steps again and gets the
same bits. The model matrix is mostly indicators, whole numbers and
decimals, which pack far below the 8 bytes that an element of the QR
matrix takes. On the flight analysis in the benchmark, the QR matrix of
the larger model went from 11.4 MB to 0.9 MB. The trial takes about as
long as the factorization did
([qr-replay.md](https://github.com/kevinushey/rws/blob/main/tools/qr-replay.md)).

## Measuring an encoding on your own data

Because the switches are read when a write starts, you can compare an
encoding on and off in one session. Here the grid stores integers
divided by three.

``` r

library(rws)

compare <- function(x, mode, switch) {
  on.exit(Sys.unsetenv(switch))
  do.call(Sys.setenv, setNames(list("0"), switch))
  off <- rws_serialize(x, compress = mode)

  Sys.unsetenv(switch)
  on <- rws_serialize(x, compress = mode)

  stopifnot(identical(rws_unserialize(on), x))
  c(off = length(off), on = length(on))
}

set.seed(1)
thirds <- sample.int(1e7L, 65536, replace = TRUE) / 3
compare(thirds, "balanced", "RWS_GRID")
```

    ##    off     on 
    ## 259470 196664

Use the encoding’s switch and the mode that tries it from the table
above. A switch set to `1` shows what an opt-in encoding would save in
balanced mode. If both sizes match, another encoding may have found the
same pattern. With only 10,000 distinct values, for example, the
one-column row dictionary stores `thirds` either way, and only
`RWS_MATRIX_ROWS=0` shows the grid.

## Published work on these encodings

Most of these encodings apply ideas published for column stores,
time-series databases and numeric compressors. The table below names
published work on the idea behind each encoding. The details in rws
differ from those in each paper. Encodings missing from the table, such
as mixed radix, missing masks and row maps, are ones for which we
haven’t found a paper to cite.

| Encoding | Published work on the same idea |
|:---|:---|
| Shuffled bytes, string planes | The shuffle filter of Blosc (Alted 2010) |
| Packed bits | Frame-of-reference coding (Goldstein et al. 1998) |
| Outlier plan, patches | Patched frame-of-reference coding (Zukowski et al. 2006; Lemire and Boytsov 2015) |
| Subdivision | Dividing a list into blocks with their own bit widths (Silvestri and Venturini 2010) |
| Sampled trials, reusing a choice on similar blocks | Choosing an encoding by compressing a sample (Kuschewski et al. 2023) |
| Packed bits with a decimal scale | ALP (Afroozeh et al. 2023) |
| Per-element scales | Pseudodecimal encoding in BtrBlocks (Kuschewski et al. 2023) |
| Dominant values | Frequency encoding in BtrBlocks (Kuschewski et al. 2023) |
| Numeric runs | Cascaded run-length encoding in BtrBlocks (Kuschewski et al. 2023) |
| Grid | The FloatMult mode of Pcodec (Loncaric et al. 2025) |
| Float32 values | The FloatQuant mode of Pcodec (Loncaric et al. 2025); differences between floats mapped to integers (Lindstrom and Isenburg 2006) |
| Float32 strides | Predicting a float in an array from the neighbours before it, with the Lorenzo predictor of fpzip (Lindstrom and Isenburg 2006) |
| Integer differences | Differential coding (Lemire and Boytsov 2015) |
| Prediction from adjacent values or a stride | Delta-of-delta coding of timestamps (Pelkonen et al. 2015); the delta encodings of Pcodec (Loncaric et al. 2025) |
| Prediction from the difference of two columns | Encoding a column against several reference columns in Corra (Liu et al. 2024) |
| Prediction keyed on earlier columns, group lookup | 1-to-1 and 1-to-N dictionaries (Glas 2023); hierarchical encoding in Corra (Liu et al. 2024) |
| Ordered doubles | Differences between floats mapped to integers (Lindstrom and Isenburg 2006); delta-of-delta coding (Pelkonen et al. 2015) |
| Linear prediction | Linear relations between pairs of columns (Glas 2023); relations between columns found automatically (Stoian et al. 2024) |
| Derived columns | Relations between columns found automatically (Stoian et al. 2024); the XOR of predicted and actual bits (Burtscher and Ratanaworabhan 2009) |
| Stable grouping | Sorting rows so that correlated values sit together (Raman and Swart 2006); coding each column given the columns it depends on (Gao and Parameswaran 2016) |
| Palette, string dictionaries, one-column row dictionary | Dictionary encoding in column stores (Abadi et al. 2006) |
| Shared numeric dictionaries | Dictionary sharing in C3 (Glas 2023, section 4.2.6) |
| Matrix row dictionary | Coding correlated columns together (Raman and Swart 2006) |
| Replayed QR matrices | The Householder factorization of LINPACK (Dongarra et al. 1979), which R’s `dqrdc2` adapts, run again from its input |
| Records | Splitting nested records into columns (Melnik et al. 2010) |
| Equal payloads | Storing each block once, identified by its content (Quinlan and Dorward 2002) |
| Zstandard, level 6 for text, text prefix | Zstandard and its dictionaries (Collet and Kucherawy 2021) |

### References

- Abadi, D., Madden, S. and Ferreira, M. (2006). Integrating compression
  and execution in column-oriented database systems. *Proceedings of the
  2006 ACM SIGMOD International Conference on Management of Data*,
  671–682. <https://doi.org/10.1145/1142473.1142548>
- Afroozeh, A., Kuffo, L. X. and Boncz, P. (2023). ALP: Adaptive
  lossless floating-point compression. *Proceedings of the ACM on
  Management of Data* 1(4), 1–26. <https://doi.org/10.1145/3626717>
- Alted, F. (2010). Why modern CPUs are starving and what can be done
  about it. *Computing in Science & Engineering* 12(2), 68–71.
  <https://doi.org/10.1109/MCSE.2010.51>
- Burtscher, M. and Ratanaworabhan, P. (2009). FPC: A high-speed
  compressor for double-precision floating-point data. *IEEE
  Transactions on Computers* 58(1), 18–31.
  <https://doi.org/10.1109/TC.2008.131>
- Collet, Y. and Kucherawy, M. (2021). Zstandard compression and the
  ‘application/zstd’ media type. RFC 8878.
  <https://doi.org/10.17487/RFC8878>
- Dongarra, J. J., Moler, C. B., Bunch, J. R. and Stewart, G. W. (1979).
  *LINPACK users’ guide*. Society for Industrial and Applied
  Mathematics. <https://doi.org/10.1137/1.9781611971811>
- Gao, Y. and Parameswaran, A. (2016). Squish: Near-optimal compression
  for archival of relational datasets. *Proceedings of the 22nd ACM
  SIGKDD International Conference on Knowledge Discovery and Data
  Mining*, 1575–1584. <https://doi.org/10.1145/2939672.2939867>
- Glas, T. (2023). *Exploiting column correlations for compression*.
  Master’s thesis, Technical University of Munich. The implementation is
  called C3. <https://homepages.cwi.nl/~boncz/msc/2023-ThomasGlas.pdf>
- Goldstein, J., Ramakrishnan, R. and Shaft, U. (1998). Compressing
  relations and indexes. *Proceedings of the 14th International
  Conference on Data Engineering*, 370–379.
  <https://doi.org/10.1109/ICDE.1998.655800>
- Kuschewski, M., Sauerwein, D., Alhomssi, A. and Leis, V. (2023).
  BtrBlocks: Efficient columnar compression for data lakes. *Proceedings
  of the ACM on Management of Data* 1(2), 1–26.
  <https://doi.org/10.1145/3589263>
- Lemire, D. and Boytsov, L. (2015). Decoding billions of integers per
  second through vectorization. *Software: Practice and Experience*
  45(1), 1–29. <https://doi.org/10.1002/spe.2203>
- Lindstrom, P. and Isenburg, M. (2006). Fast and efficient compression
  of floating-point data. *IEEE Transactions on Visualization and
  Computer Graphics* 12(5), 1245–1250.
  <https://doi.org/10.1109/TVCG.2006.143>
- Liu, H., Stoian, M., van Renen, A. and Kipf, A. (2024). Corra:
  Correlation-aware column compression. CloudDB workshop at VLDB 2024.
  <https://arxiv.org/abs/2403.17229>
- Loncaric, M., Jeppesen, N. and Zinberg, B. (2025). Pcodec: Better
  compression for numerical sequences.
  <https://arxiv.org/abs/2502.06112>
- Melnik, S., Gubarev, A., Long, J. J., Romer, G., Shivakumar, S.,
  Tolton, M. and Vassilakis, T. (2010). Dremel: Interactive analysis of
  web-scale datasets. *Proceedings of the VLDB Endowment* 3(1–2),
  330–339. <https://doi.org/10.14778/1920841.1920886>
- Pelkonen, T., Franklin, S., Teller, J., Cavallaro, P., Huang, Q.,
  Meza, J. and Veeraraghavan, K. (2015). Gorilla: A fast, scalable,
  in-memory time series database. *Proceedings of the VLDB Endowment*
  8(12), 1816–1827. <https://doi.org/10.14778/2824032.2824078>
- Quinlan, S. and Dorward, S. (2002). Venti: A new approach to archival
  storage. *Proceedings of the FAST 2002 Conference on File and Storage
  Technologies*, 89–102.
  <https://www.usenix.org/legacy/publications/library/proceedings/fast02/quinlan.html>
- Raman, V. and Swart, G. (2006). How to wring a table dry: Entropy
  compression of relations and querying of compressed relations.
  *Proceedings of the 32nd International Conference on Very Large Data
  Bases*, 858–869. <https://www.vldb.org/conf/2006/p858-raman.pdf>
- Silvestri, F. and Venturini, R. (2010). VSEncoding: Efficient coding
  and fast decoding of integer lists via dynamic programming.
  *Proceedings of the 19th ACM International Conference on Information
  and Knowledge Management*, 1219–1228.
  <https://doi.org/10.1145/1871437.1871592>
- Stoian, M., van Renen, A., Kobiolka, J., Kuo, P.-L., Grabocka, J. and
  Kipf, A. (2024). Lightweight correlation-aware table compression.
  Table Representation Learning workshop at NeurIPS 2024.
  <https://arxiv.org/abs/2410.14066>
- Zukowski, M., Héman, S., Nes, N. and Boncz, P. (2006). Super-scalar
  RAM-CPU cache compression. *Proceedings of the 22nd International
  Conference on Data Engineering*, 59.
  <https://doi.org/10.1109/ICDE.2006.150>
