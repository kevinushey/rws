# Encodings and what they save

A compressed rws stream can store a block of integers as packed bits, as
shuffled bytes or as differences from a prediction. It can store a whole
vector as a reference to an earlier one or as the rows it shares with
another table. The writer tries several of these encodings and keeps the
smallest, counting every header. This article lists the encodings, the
compression modes that try each one, how much each saved on data chosen
to suit it and published work on the same ideas.

For a worked example of each encoding, see [How rws compresses
data](https://kevinushey.github.io/rws/articles/codecs.html). For how
the writer divides a stream into blocks and compares candidates, see
[How rws saves and restores a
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
- **indexes** means it does so only in the index of a row dictionary.
- **—** means the mode never tries it.

Writes with `compress = FALSE` use none of these encodings. Each switch
is an environment variable read when a write starts. Setting it to `0`
disables the encoding in every mode. Setting it to `1` enables an opt-in
encoding. In balanced mode it can also skip the sample, with the
exceptions below. Fast mode honors `0` for `RWS_STRING_DELTAS`,
`RWS_DEDUP_PAYLOADS`, `RWS_TRANSPOSE` and `RWS_MATRIX_SELECTIONS`. It
never switches to full hashes. The last column gives the header bits set
by each encoding.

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
| Decimal prediction | — | sampled | sampled | `RWS_DECIMAL_PREDICTION` | 29 |
| Ordered doubles | — | opt-in | yes | `RWS_ORDERED` | 23 |
| Float32 values | — | yes | yes | `RWS_FLOAT32` | 19 |
| Float32 strides | — | sampled | sampled | `RWS_FLOAT32_STRIDES` | 19, 20 |
| Float32 decimals | — | yes | yes | `RWS_FLOAT32_LATTICE` | 19, 63 |
| Grid of products and ratios | — | yes | yes | `RWS_GRID` | 15 |
| Per-element scales | — | opt-in | yes | `RWS_SCALES` | 21 |
| Palette | — | opt-in | yes | `RWS_PALETTE` | 17 |
| Patches | — | opt-in | yes | `RWS_PATCHES` | 16 |
| Dominant values | — | — | sampled | `RWS_DOMINANT` | 46 |
| Numeric runs | — | — | sampled | `RWS_RLE` | 48 |
| **Columns** |  |  |  |  |  |
| Linear prediction | — | opt-in | yes | `RWS_LINEAR` | 24 |
| Mixed radix | — | opt-in | yes | `RWS_RADIX` | 24 |
| Derived columns | — | yes | yes | `RWS_DERIVED` | 25, 26, 27, 30, 31, 32 |
| Missing terms | — | yes | yes | `RWS_MISSING_TERMS` | 25, 56 |
| Scattered changes | — | sampled | sampled | `RWS_CHANGES` | 25, 30, 31, 47 |
| Logarithms | — | sampled | sampled | `RWS_LOG` | 25, 30, 31, 60 |
| Group lookup | — | opt-in | yes | `RWS_GROUP_LOOKUP` | 22 |
| Missing masks | — | opt-in | yes | `RWS_MISSING_MASKS` | 34 |
| Row maps | — | yes | yes | `RWS_ROW_MAPS` | 35, 36 |
| Character row maps | — | yes | yes | `RWS_STRING_ROW_MAPS` | 58 |
| Column contexts | — | opt-in | yes | `RWS_CONTEXTS` | 43, 44 |
| Column steps and differences | — | opt-in | yes | `RWS_CONTEXT_STEPS` | 25, 30, 31, 43, 45 |
| Column order | — | — | sampled | `RWS_COLUMN_ORDER` | 49 |
| **Strings and text** |  |  |  |  |  |
| Local string dictionaries | yes | yes | yes |  | 2 |
| Large dictionaries | — | opt-in | yes | `RWS_LARGE_DICTIONARIES` | 2, 4 |
| String deltas | sampled | sampled | sampled | `RWS_STRING_DELTAS` | 14 |
| Timestamp strings | — | sampled | sampled | `RWS_TIMESTAMPS` | 50 |
| Date strings | — | opt-in | sampled | `RWS_DATES` | 55 |
| Digit strings | — | sampled | sampled | `RWS_DIGITS` | 54 |
| String planes | — | yes | yes | `RWS_STRING_PLANES` | 12 |
| Hexadecimal keys | — | yes | yes | `RWS_HEX` | 13 |
| Zstandard level 6 for text | — | opt-in | yes | `RWS_TEXT_ZSTD` |  |
| Text prefix | — | opt-in | yes | `RWS_TEXT_PREFIX` | 9 |
| **Mixed blocks** |  |  |  |  |  |
| Records | — | sampled | yes | `RWS_RECORDS` | 11 |
| Adjacent columns | — | — | sampled | `RWS_ADJACENT` | 10, 11 |
| Lists of row numbers | — | yes | yes | `RWS_PARTITIONS` | 62 |
| **Whole vectors** |  |  |  |  |  |
| Equal payloads | sampled | sampled | yes | `RWS_DEDUP_PAYLOADS` | 5 |
| Transposed matrices | yes | yes | yes | `RWS_TRANSPOSE` | 33 |
| Matrix selections | yes | yes | yes | `RWS_MATRIX_SELECTIONS` | 31, 41 |
| Matrix products | — | opt-in | yes | `RWS_PRODUCTS` | 31, 53 |
| Replayed predictions | — | opt-in | yes | `RWS_PREDICTIONS` | 25, 30, 58, 61 |
| Matrix row dictionary | — | sampled | sampled | `RWS_MATRIX_ROWS` | 37 |
| One-column row dictionary | — | sampled | sampled | `RWS_MATRIX_ROWS` | 37, 38 |
| Shared numeric dictionaries | — | sampled | sampled | `RWS_SHARED_DICTIONARIES` | 28, 37, 38 |
| Wide matrices | — | opt-in | yes | `RWS_MATRIX_ROWS` | 39, 40 |
| Replayed QR matrices | — | yes | yes | `RWS_QR` | 42 |
| Model matrix lookups | — | yes | yes | `RWS_QR_LOOKUPS` | 59 |
| Replayed fit vectors | — | yes | yes | `RWS_FIT` | 49, 51, 57 |
| Computed vectors of glm fits | — | yes | yes | `RWS_GLM` | 49, 52 |

A few switches depend on others.

- Transposed matrices use the history of equal payloads, so
  `RWS_DEDUP_PAYLOADS=0` turns both off.
- Group lookup needs the full prediction search, so trying it in
  balanced mode takes both `RWS_GROUP_LOOKUP=1` and `RWS_PREDICT=1`.
- `RWS_MATRIX_ROWS=0` disables row dictionaries, including shared ones,
  and wide matrices. It leaves replayed QR matrices to `RWS_QR`. For the
  row dictionaries, `RWS_MATRIX_ROWS=1` keeps the sample but tries
  blocks of under two bits per element, which balanced mode otherwise
  skips.
- `RWS_ROW_MAPS=0` disables both character row maps and replayed
  predictions. Both rely on the histories that row maps keep. With
  `RWS_STRING_ROW_MAPS=0`, predictions cannot use strings. With
  `RWS_DERIVED=0`, they cannot use numbers selected by a row map.
- `RWS_SHARED_DICTIONARIES=0` disables just sharing. Setting it to `1`
  keeps the one-column eligibility checks and the sample of 32 distinct
  values used to estimate overlap.
- `RWS_RECORDS=0` turns off both records and adjacent columns.
- `RWS_FLOAT32=0` turns off float32 strides and decimals too. Float32
  decimals take the distances between neighbours in an array from
  float32 strides, so with `RWS_FLOAT32_STRIDES=0` they predict each
  number from the one before it.
- Computed vectors of glm fits take the linear predictors and the
  weights from a replayed QR matrix, so `RWS_QR=0` leaves those two as
  they are. The fitted values and the residuals need the list of the fit
  in another order. `RWS_COLUMN_ORDER=0` is for the columns of data
  frames, and does not turn that off.
- `RWS_CONTEXTS=0` also turns off column steps, differences and
  reordering. Trying steps and differences in balanced mode takes
  `RWS_CONTEXTS=1`. Only compact mode tries reordering the columns of a
  data frame. The elements of a fit are reordered by `RWS_FIT`,
  `RWS_GLM` and `RWS_QR_LOOKUPS` alone.
- Model matrix lookups are for the columns of a replayed QR matrix, so
  `RWS_QR=0` turns them off too.
- `RWS_DERIVED=0` disables differences, missing terms, logarithms and
  scattered changes. `RWS_MISSING_TERMS=0` disables just missing terms
  and `RWS_LOG=0` just logarithms. `RWS_CHANGES=0` disables just
  scattered changes. `RWS_CHANGES=1` keeps the sample and the balanced
  mode size estimate.

A build without exact IEEE 754 double division skips decimal prediction,
the grid, per-element scales, float32 decimals, replayed QR matrices,
replayed fit vectors, computed vectors of glm fits, matrix products and
replayed predictions.

## What each encoding saved

We measured every row with the writer at commit f1c4e58, R 4.6.1 and the
bundled Zstandard on an Apple silicon Mac. Each time is the median of
three R processes, each reporting its fastest of seven runs. The inputs
were chosen to expose particular patterns. On other data the same trial
can take time without saving any space. The [earlier
table](https://github.com/kevinushey/rws/blob/0cb1faf/vignettes/encodings.Rmd#what-each-encoding-saved)
combined measurements from several builds. New encodings can change how
much an older one saves.

Each row compares two in-memory writes of one input. **Before** turns
the encoding off with its switch. **After** uses the mode’s default.
Other switches shown in the Mode column apply to both writes. The
outlier plan and subdivision have no switch, so those rows compare fast
and balanced modes. The arrows show the change from before to after.

| Encoding | Mode | Input | Bytes before | Bytes after | Saved | Save ms | Load ms |
|:---|:---|:---|---:|---:|---:|---:|---:|
| Outlier plan | fast → balanced, `RWS_MATRIX_ROWS=0` | decimals with 20 outliers | 782,600 | 350,145 | 55% | 2.70 → 3.14 | 0.99 → 0.11 |
| Subdivision | fast → balanced | decimals whose range changes | 147,387 | 89,476 | 39% | 1.81 → 9.45 | 0.62 → 0.20 |
| Byte alignment | balanced | minutes with frequent quarter hours | 132,303 | 105,906 | 20% | 0.50 → 0.75 | 0.14 → 0.12 |
| Integer differences | compact | European stock market indices | 13,420 | 13,420 | 0% | 1.27 → 1.26 | 0.02 → 0.02 |
| Integer differences | balanced | running total of small steps | 77,438 | 75,150 | 3% | 0.72 → 0.20 | 0.28 → 0.12 |
| Integer differences | balanced, `RWS_PREDICT=0` | running total of small steps | 203,765 | 75,150 | 63% | 0.17 → 0.20 | 0.07 → 0.12 |
| Prediction (stride) | balanced, `RWS_MATRIX_ROWS=0` | hourly timestamps | 525,035 | 365,860 | 30% | 1.08 → 2.05 | 0.41 → 0.41 |
| Prediction (column difference) | balanced | delay = actual - scheduled | 980,144 | 980,144 | 0% | 4.33 → 4.76 | 0.67 → 0.57 |
| Prediction (column difference) | balanced, `RWS_DERIVED=0` | delay = actual - scheduled | 1,116,177 | 982,718 | 12% | 3.91 → 4.31 | 0.33 → 0.51 |
| Decimal prediction | balanced | European stock market indices | 17,677 | 13,420 | 24% | 0.69 → 0.66 | 0.01 → 0.02 |
| Ordered doubles | compact | sorted fractional timestamps | 609,156 | 506,116 | 17% | 0.74 → 1.60 | 0.19 → 0.44 |
| Float32 values | balanced, `RWS_MATRIX_ROWS=0` | float32 temperatures in hundredths | 400,727 | 311,942 | 22% | 3.79 → 4.24 | 0.43 → 0.58 |
| Float32 strides | balanced | float32 grid with time first | 238,924 | 175,755 | 26% | 4.63 → 4.35 | 0.67 → 0.34 |
| Grid | balanced, `RWS_MATRIX_ROWS=0` | integers up to 10,000 divided by 3 | 581,420 | 350,097 | 40% | 3.68 → 4.34 | 1.33 → 0.06 |
| Grid | compact | integers up to 10,000 divided by 3 | 335,222 | 335,222 | 0% | 7.05 → 9.95 | 0.26 → 0.25 |
| Grid | compact | integers up to a million divided by 3 | 775,246 | 500,099 | 35% | 8.40 → 8.67 | 1.19 → 0.07 |
| Per-element scales | compact | three significant digits | 319,199 | 319,199 | 0% | 5.16 → 9.04 | 0.30 → 0.30 |
| Per-element scales | compact | six significant digits | 1,435,966 | 578,634 | 60% | 5.02 → 10.28 | 0.98 → 0.27 |
| Per-element scales | compact, `RWS_MATRIX_ROWS=0` | three significant digits | 711,378 | 328,664 | 54% | 6.02 → 11.08 | 1.23 → 0.44 |
| Palette | compact | 1,000 distinct doubles | 421,116 | 305,806 | 27% | 4.41 → 4.88 | 1.13 → 0.15 |
| Patches | compact | 0 to 15 with 400 large outliers | 108,306 | 102,522 | 5% | 5.99 → 6.04 | 0.14 → 0.07 |
| Dominant values | compact | 95% zeros with scattered random doubles | 99,253 | 83,840 | 16% | 7.17 → 7.40 | 0.22 → 0.09 |
| Numeric runs | compact | 10,000 measurements repeated 5 to 20 times each | 85,946 | 76,552 | 11% | 6.33 → 6.83 | 0.12 → 0.10 |
| Missing masks | compact | 10 double vectors sharing NAs | 6,393,316 | 5,724,950 | 10% | 23.59 → 41.37 | 5.95 → 2.80 |
| Missing masks | compact | 10 logical vectors sharing NAs | 193,515 | 109,635 | 43% | 13.95 → 34.34 | 0.31 → 0.75 |
| Linear prediction | compact | width close to length | 477,386 | 454,445 | 5% | 19.83 → 13.38 | 5.08 → 0.40 |
| Mixed radix | compact | HHMM times and delays | 182,445 | 180,754 | 0.927% | 29.96 → 32.52 | 0.75 → 0.74 |
| Derived columns | compact | Fahrenheit from Celsius | 212,728 | 210,409 | 1% | 23.76 → 21.62 | 7.66 → 6.93 |
| Scattered changes | balanced | normal doubles and a copy with 1% replaced by NA | 1,459,043 | 1,414,986 | 3% | 2.81 → 2.94 | 0.98 → 0.44 |
| Derived columns (sums) | compact | response, residuals and fitted values | 4,264,611 | 2,839,255 | 33% | 7.24 → 7.64 | 1.23 → 1.22 |
| Derived columns (quotients) | compact | batting averages | 279,693 | 261,391 | 7% | 25.38 → 23.71 | 2.67 → 0.71 |
| Derived columns (recycled tables) | compact | a grid and deviations from each cell’s mean | 978,285 | 361,502 | 63% | 30.19 → 27.54 | 1.25 → 0.74 |
| Group lookup | compact | one random value per aircraft in a data frame | 318,868 | 318,868 | 0% | 18.18 → 19.72 | 2.33 → 2.31 |
| Group lookup | compact | one random value per aircraft in a list | 611,775 | 503,032 | 18% | 8.06 → 11.47 | 0.20 → 1.34 |
| Group lookup | compact | aircraft model by plane | 314,504 | 314,504 | 0% | 15.20 → 15.78 | 2.06 → 2.06 |
| Group lookup | compact, `RWS_CONTEXTS=0` | aircraft model by plane | 452,356 | 332,317 | 27% | 5.79 → 6.53 | 0.29 → 0.81 |
| Records | balanced | 20,000 small records | 766,894 | 335,256 | 56% | 10.41 → 12.11 | 8.29 → 6.65 |
| Adjacent columns | compact | daily counts in 600 short integer columns | 405,595 | 175,853 | 57% | 1.21 → 6.08 | 0.56 → 0.51 |
| Level 6 text | compact | deparsed functions | 182,120 | 169,338 | 7% | 5.38 → 7.29 | 1.39 → 1.37 |
| Level 6 text | compact | mixed keys and UUIDs | 810,537 | 810,537 | 0% | 24.79 → 24.80 | 9.42 → 8.17 |
| Text prefix | compact | deparsed functions | 179,954 | 169,338 | 6% | 6.02 → 7.28 | 1.36 → 1.34 |
| Timestamp strings | balanced | timestamp strings from one month | 635,178 | 536,688 | 16% | 14.81 → 18.67 | 22.32 → 19.99 |
| String planes | balanced | phone numbers | 924,890 | 708,841 | 23% | 9.33 → 12.98 | 23.02 → 22.35 |
| Hexadecimal keys | balanced | mixed keys and UUIDs | 968,806 | 810,537 | 16% | 2.42 → 3.10 | 7.82 → 8.37 |
| String deltas | balanced | identifiers and a sorted half | 870,464 | 648,004 | 26% | 9.87 → 9.86 | 13.07 → 12.40 |
| Large dictionaries | compact | 8,000 labels after 100,000 strings | 440,363 | 383,777 | 13% | 19.59 → 22.30 | 3.82 → 3.52 |
| Large dictionaries | compact | mixed keys and UUIDs | 810,537 | 810,537 | 0% | 25.29 → 25.04 | 8.99 → 9.12 |
| Equal payloads | balanced | `list(x, x + 0)` | 1,394,394 | 1,393,755 | 0.046% | 3.54 → 1.40 | 1.48 → 0.69 |
| Equal payloads | balanced, `RWS_DERIVED=0` | `list(x, x + 0)` | 2,787,442 | 1,393,755 | 50% | 2.77 → 1.40 | 1.22 → 0.68 |
| Transposed matrices | balanced | `list(m, t(m))` | 2,824,357 | 1,412,188 | 50% | 1.77 → 0.93 | 0.84 → 0.56 |
| Matrix row dictionary | balanced, `RWS_QR=0` | QR matrix of a model with two factors | 430,427 | 37,189 | 91% | 13.99 → 11.61 | 2.59 → 0.33 |
| One-column row dictionary | balanced | fitted values for 3,000 doses | 342,559 | 177,204 | 48% | 1.89 → 1.98 | 0.53 → 0.12 |
| Shared numeric dictionaries | compact | three samples from one price list | 692,853 | 591,557 | 15% | 11.86 → 10.79 | 0.66 → 0.56 |
| Wide matrices | compact | four rows of 50,000 integers | 176,805 | 25,216 | 86% | 2.87 → 6.06 | 0.18 → 0.13 |
| Replayed QR matrix | compact | QR matrix of a model with a factor, a count and a price | 406,930 | 151,530 | 63% | 30.15 → 47.53 | 0.82 → 0.64 |
| Row maps | compact | table and a sorted copy | 4,662,495 | 2,756,392 | 41% | 13.80 → 16.66 | 1.38 → 0.95 |
| Matrix selections | compact | matrix, training rows and test rows | 2,824,473 | 1,414,729 | 50% | 4.41 → 3.34 | 0.84 → 0.48 |
| Column contexts | compact | units by test and flags by visit | 297,259 | 249,005 | 16% | 17.84 → 32.37 | 1.75 → 3.16 |
| Column steps and differences | compact | visits with common gaps and durations | 539,208 | 336,162 | 38% | 21.48 → 29.89 | 1.19 → 8.57 |
| Column order | compact | arrival before scheduled time and delay | 356,054 | 355,302 | 0.211% | 34.12 → 42.27 | 14.04 → 12.92 |

The [saved
measurements](https://github.com/kevinushey/rws/blob/main/vignettes/encodings.csv)
record the writer, input, modes and switches for each row. See [Measure
individual
encodings](https://kevinushey.github.io/rws/articles/development.html#measure-individual-encodings)
to reproduce the table.

### When encodings overlap

Several encodings can find the same pattern. Turning one of them off
then lets another one win, and the row shows only what the first adds to
the rest. A running total of small steps saves 3% from integer
differences in balanced mode because prediction from adjacent values
already finds most of the pattern. With prediction off, integer
differences save 63%. In compact mode they save nothing on the stock
indices, where decimal prediction stores the same differences.

In balanced mode, prediction from a column difference saves no space on
the departure delays. Reusing equal payloads saves just 639 bytes on two
equal vectors. The writer can derive the delay from the other two
columns and the second vector from the first. With derived columns
disabled (`RWS_DERIVED=0`), prediction saves 12% and reusing equal
payloads saves 50%.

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

Column contexts can find the pattern in aircraft models too, so the
script also turns contexts off to measure group lookup separately. It
compares a table of aircraft IDs and one random value per aircraft with
the same columns in a plain list. At the commit measured here, only the
table could use column contexts, and group lookup still saved space on
the list with the compact defaults. Contexts now code the values of the
list too, and leave group lookup nothing to save there.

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
Compact mode needs only one. The writer encodes the smaller blocks in
turn, stopping as soon as their combined size reaches the best size for
the whole block.

**Integer differences** pack the differences between successive
integers, and in compact mode exact decimals
([delta.md](https://github.com/kevinushey/rws/blob/main/tools/delta.md)).
**Byte alignment** pads packed doubles of 5 to 7 bits or 9 to 15 bits to
whole bytes so that Zstandard can match repeated values. Compact mode
tries it only on blocks that prediction and most of the other encodings
have not made much smaller. **Prediction** tries four methods: adjacent
values, a common stride, the first of two earlier columns minus the
second, and a lookup keyed on earlier columns. Balanced mode skips
blocks of fewer than 8,192 values and samples the rest. The reader keeps
up to 20 MiB of keys from earlier columns, and up to 64 MiB more of
columns with more than 524,288 rows
([prediction.md](https://github.com/kevinushey/rws/blob/main/tools/prediction.md)).
**Decimal prediction** uses the exact integers from decimal packing. It
tries adjacent differences when the integers fit in 32 bits and there is
at most one special bit pattern. It needs no column history. **Ordered
doubles** store first or second differences of the bit patterns of
nearly sorted doubles, treated as integers. **Float32 values** are
blocks of doubles that are all single-precision floats, as read from
netCDF files and rasters, except for at most one other value such as
`NA`. Their 32-bit patterns become keys in the order of the values.
Balanced mode stores the differences between successive keys, and
compact mode also tries the keys themselves. Each of the four byte
planes gets its own Zstandard frame. Balanced writes of NOAA’s gridded
temperatures came out 2% to 33% smaller
([float32.md](https://github.com/kevinushey/rws/blob/main/tools/float32.md)).
In an array, both modes also sample whether differences from the key one
stride back, along a later dimension, take fewer bits, and store those
if so. With time or latitude first, NCEP’s temperatures came out another
13% to 15% smaller and CPC’s 3%. With longitude first, sizes stayed
within 0.03%.

**Float32 decimals** are float32 blocks whose values are the floats
nearest decimals, such as temperatures kept to a tenth of a degree. The
block stores the whole numbers, 2831 for 283.1, whose neighbours differ
by far less than the patterns of the floats do. In an array, a number is
predicted from the corners of the cell that it closes, along up to three
dimensions. Some files hold the floats nearest numbers that are a little
off their decimals, by the same amount over a whole time step, so a
block stores an offset for each run of elements. The reader subtracts
the offset, divides by the power of ten and rounds to a float, and the
writer checks that this restores every element. NCEP’s temperatures came
out 45% to 47% smaller with time last. With time first, where the offset
changes from one element to the next, they stayed as they were.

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
writes just one. Context coding is weighed against the actual block
sizes, including any savings from dominant values. Set `RWS_DOMINANT=0`
to skip the trial.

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

The column encodings use earlier vectors with the same number of rows,
or with a few more for the differences that
[`diff()`](https://rdrr.io/r/base/diff.html) leaves. **Linear
prediction** subtracts a multiple of an earlier column. **Mixed radix**
reads integers such as 1359 as hours and minutes, so that 1359 and 1400
become consecutive. **Derived columns** predict a column as a quotient,
a remainder or a linear function of an earlier one, or as the sum,
difference or quotient of two earlier ones, such as fitted values from a
response and residuals, or a rate from its numerator and denominator. An
array that [`sweep()`](https://rdrr.io/r/base/sweep.html) or
[`scale()`](https://rdrr.io/r/base/scale.html) made from an earlier one
equals that array minus, or divided by, a table recycled along it. The
writer puts the table ahead of the array. Derived columns store the XOR
of the predicted and actual bits
([columns.md](https://github.com/kevinushey/rws/blob/main/tools/columns.md)).
**Missing terms** let such a block predict `NA` where a value it is
computed from is missing, and mark the rows where only the result is.
**Logarithms** predict a column as
[`log()`](https://rdrr.io/r/base/Log.html),
[`log1p()`](https://rdrr.io/r/base/Log.html),
[`log2()`](https://rdrr.io/r/base/Log.html) or
[`log10()`](https://rdrr.io/r/base/Log.html) of an earlier one, or as
the differences of the logarithms of its rows, as `diff(log(prices))`
leaves them. The writer samples the column against each earlier one that
is long enough. Both sides compute the logarithms with code of rws’s
own, as C libraries round some of them differently, and the XOR restores
what R had. **Scattered changes** use the same history to find an
earlier integer or double vector that matches most of a block bit for
bit. With at most one change in three elements, the writer tries storing
the positions and replacements as for a dominant value. A cleaned copy
with the same missing value at every changed position stores that value
once per block. The reader copies the earlier values before applying the
changes. Balanced mode skips the trial when its sample suggests the gaps
alone would take more bytes than the current block, allowing one byte
per gap. **Group lookup** predicts a value from the last row with the
same key when too few sampled keys repeat for ordinary lookup.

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
**Character row maps** let character columns use the rows that the
numeric columns of the same table found, at a few bytes for each column.

**Column contexts** code a column of a data frame from what the columns
before it, and the row before, make likely: a unit that usually follows
from the test, or a flag that usually follows from the visit. The writer
also tries the vectors of other lists and of a workspace, and passes
over some of them once those of the same length keep gaining nothing.
The column’s distinct values are written once. Each row is then a
number, to which an adaptive model of counts gives fewer bits the
likelier it is. The reader keeps the same counts as it goes, so nothing
of the model is written. It suits columns of 1,024 to 67,108,864 rows:
logical, integer and double columns of up to a quarter as many distinct
values as rows (three quarters from 16,384 rows on), and character
columns that take a local dictionary or have up to a quarter as many
labels as rows and no more than 524,288. The reader decodes a row at a
time, so a file that uses them loads more slowly. On the clinical trial
tables of the benchmark, the file went from 1.77 MB to 0.78 MB, and
loading took about twice as long
([contexts.md](https://github.com/kevinushey/rws/blob/main/tools/contexts.md)).
**Column steps and differences** code such a column of whole numbers as
its steps, or as its differences from an earlier column with the same
number of rows. Examples are the times of a sorted event log, whose gaps
take a few values, and the end of a visit, which is one of a few
durations after its start. Integer columns qualify, and double columns
of whole numbers of at most 2^52, such as dates and times in whole
seconds. On the synthetic health records of the benchmark, the file went
from 2.23 MB to 1.97 MB, and loading took a third longer.

**Column order** lets the writer put a useful predictor first. For
example, a flight’s arrival time can be easier to code after its
scheduled time and delay. A sample can also suggest bringing related
columns closer together in a wide table. The reader puts each column in
its original position as it goes. Set `RWS_COLUMN_ORDER=0` to keep the
input order on disk. That is the order of the columns of a data frame.
Replayed fit vectors and computed vectors of glm fits write the elements
of a fit in another order with the same marker, whatever these two
settings are. Model matrix lookups do so with a marker that gives the
place of every element. `RWS_FIT=0`, `RWS_GLM=0` and `RWS_QR_LOOKUPS=0`
together keep the fit in its own order.

These encodings keep a bounded history of earlier columns on both sides:
up to 20 MiB of keys for linear prediction and mixed radix, 256 MiB for
derived columns, extended to 512 MiB for matrix selections, products and
predictions. A derived key counts and keeps no more than 256 MiB. A file
that uses more than a derived key’s first 24 MiB sets bit 31, and a
reader keeps only that much of each key in any other file. Derived
columns can also use another 24 MiB of columns written through row maps.

Row maps keep up to 32 whole numeric columns within 256 MiB and up to
128 character vectors with 16,777,216 elements in all. The row numbers
take four bytes each, up to 32 MiB. When a lookup table and the row
fingerprints would need more than 96 MiB, the writer looks only for rows
in their original order. A filter can still use a map in this case.

The histories of derived columns, row maps and repeated or transposed
vectors leave the data where they are, on both sides. The writer copies
those in its history only before it calls anything that could change
them, such as a wrapper method, or R’s serializer for a vector of a
package’s ALTREP class. The reader copies them, and each later one as it
reads it, once it gives something it has read to an unwrap method or to
a method of a package’s ALTREP class. The reader does the same with the
keys for linear prediction and mixed radix, except that it converts a
column of doubles once a block is predicted from it. The writer leaves
those where they are as well, until it calls such code or predicts a
block from a column of doubles.

Column contexts keep up to 24 recent columns. Each row counts as four
bytes against a 256 MiB budget for context IDs. Until the reader folds
doubles into IDs, they take eight bytes per row, so this history can
keep up to 512 MiB of double vectors alive. These include temporary
vectors used to reconstruct strings of digits.

Both sides leave these columns in place until the same calls. Both keep
their own copy of the numbers that stand for the strings of a dictionary
and fold a double column into keys once a later column is coded from it.
The writer also copies the key of a column written as a reference to an
earlier vector.

### Strings and text

Every compressed mode can give a character vector of at least 1,024
elements a **local dictionary**: each distinct string once, then an
index per element packed like integers. The indices take only as many
bits as the column has labels, however many strings came before it. The
writer skips the dictionary for long runs or short cycles, which
ordinary references already compress well. A local dictionary holds up
to 4,096 labels and at most one for every two elements. For vectors with
fewer than 4,096 elements or fewer than 16 elements per label on
average, the writer estimates the cost before using a dictionary.
**Large dictionaries** allow up to 16,384 labels for each region of
65,536 rows
([large-dictionaries.md](https://github.com/kevinushey/rws/blob/main/tools/large-dictionaries.md)).
A column of a data frame can have a dictionary of more labels, up to a
quarter of its rows and 524,288, if its indices are coded from their
contexts.

**String deltas** store references to earlier strings as small steps
from the previous one, which suits a sorted subset of an earlier vector.
The sample looks at 32 pairs of adjacent elements, so even fast mode
runs it
([string-deltas.md](https://github.com/kevinushey/rws/blob/main/tools/string-deltas.md)).
**Timestamp strings** of the form `YYYY-MM-DD HH:MM:SS` can be written
as integer seconds, counting every day as 86,400 seconds. The writer
checks the dates and the range of the integers and tries both the
seconds and the original strings. A repeated timestamp can still be
referenced by its string ID
([timestamps.md](https://github.com/kevinushey/rws/blob/main/tools/timestamps.md)).

**Date strings** of the form `YYYY-MM-DD` can be written as two integer
vectors, the years and the days within them, where a column has more
different dates than a dictionary would take
([dates.md](https://github.com/kevinushey/rws/blob/main/tools/dates.md)).

**Digit strings** spell whole numbers of up to 15 digits, all with the
same text around them, and are written as an integer or double vector.
Leading zeros are kept if every string has at least as many digits as
the longest one that starts with a zero. The numbers can use any
encoding of a numeric vector. This trial comes before the dictionaries,
and compares the numbers with an estimate of what references or indices
would take
([digits.md](https://github.com/kevinushey/rws/blob/main/tools/digits.md)).

**String planes** shuffle the bytes of a block of new strings that all
have the same width, such as phone numbers or timestamps
([string-planes.md](https://github.com/kevinushey/rws/blob/main/tools/string-planes.md)).
**Hexadecimal keys** pack 32-digit keys and UUIDs into 16 bytes each
([hex.md](https://github.com/kevinushey/rws/blob/main/tools/hex.md)).

All modes compress with Zstandard level 1. At levels 6 and 9, filtered
numeric data came out within 1% of the same size and took two to six
times as long to write. For blocks with at least 4 KiB of text or
metadata and at most a quarter of the block occupied by atomic vector
data, compact mode can also try a **text prefix** at **level 6** from up
to 2 MiB of the preceding text blocks, with a deeper search and larger
tables than that level has. [The
writer](https://github.com/kevinushey/rws/blob/main/src/rws-compress.c)
skips the independent level 6 trial if the prefix saved at least an
eighth or string planes or hexadecimal keys saved at least a sixteenth
over the ordinary frame
([text-compression.md](https://github.com/kevinushey/rws/blob/main/tools/text-compression.md),
[text-prefixes.md](https://github.com/kevinushey/rws/blob/main/tools/text-prefixes.md)).
On an hour of GitHub events, the prefix took the file from 3,271,164 to
2,839,889 bytes and the save from 114 to 125 ms. Text with nothing in
common, such as random keys, gains nothing from a prefix, so after a
trial that loses the writer tries one only now and then, unless a block
repeats earlier text or compresses differently. After one that wins, it
tries the frames without a prefix only now and then, unless the prefix
does worse.

### Mixed blocks

**Records** gather the short numeric fields of small lists into separate
streams within a block, so a list of records compresses more like a
table. Balanced mode first checks that the first 32 values pack into at
most 24 bits each when the fields are all doubles or all nonscalar
integer vectors
([records.md](https://github.com/kevinushey/rws/blob/main/tools/records.md)).

**Adjacent columns** use the record map to find short integer vectors of
equal length. Compact mode samples one row of each consecutive pair and
tries grouping when at least half the differences are zero or reduce a
value to a signed byte. Within each row it stores the first count and
the changes since the preceding column, shuffles the four byte planes
and compresses them at level 6. It compares the full sizes of the
original block, grouped literals and grouped differences.

**Lists of row numbers** hold the rows of each group of a table, as
`dplyr::group_by()` and `split(seq_along(x), x)` make them: integer
vectors, each increasing, that between them have every number from one
to the number of rows once. The writer stores one integer vector with
the group of each row instead, which is in the order of the table, and
the reader puts each row number back into its group. In compact mode
that vector is coded as a column, so the columns of the table that the
groups came from are its contexts. The list needs 1,024 rows, and the
writer compares the vector with an estimate of what the list takes as it
is
([partitions.md](https://github.com/kevinushey/rws/blob/main/tools/partitions.md)).

### Whole vectors

These encodings store a vector by reference to an earlier one. The
restored vectors still occupy separate memory.

**Equal payloads** refer to an earlier vector with the same bytes. Both
sides keep up to 256 recent vectors of at least 16 KiB, within 16 MiB.
Fast and balanced modes compare a sample of nine words before checking
every byte. Copies of a vector of 4 to 16 KiB that come close together
share a compressed block instead
([payloads.md](https://github.com/kevinushey/rws/blob/main/tools/payloads.md)).
**Transposed matrices** refer to an earlier integer or double matrix
whose transpose has the same bytes
([matrix-transpose.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-transpose.md)).
**Matrix selections** store an integer or double matrix whose rows, or
whose columns, are taken from an earlier matrix as a bitmap or index of
them. A training set is such a selection of the data it was split from.
The earlier matrix has to be at most 256 MiB and still in the extended
key history, which holds the last 64 integer or double vectors of at
least 1,024 elements within 512 MiB. On two of the benchmark’s
workspaces they took 31% and 35% off the file
([matrix-selections.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-selections.md)).

**Matrix products** store a double matrix that is an earlier matrix
times another as the two it was multiplied from, with a center and a
scale for the columns of the first where there were any. The scores of
[`prcomp()`](https://rdrr.io/r/stats/prcomp.html) and
[`princomp()`](https://rdrr.io/r/stats/princomp.html) are such a product
of the data and the rotation. The reader multiplies again, one column of
the data at a time, as the BLAS that R comes with does, and gets the
same bits. A hash of the result follows, as for a replayed QR matrix.
The writer compares every element first, so scores that another BLAS
summed in another order stay as they were. The data has to be a matrix
written before the scores and still in the extended key history, so
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
writes a model after a matrix that it may have been fitted to. On the
handwritten digits of the benchmark, the scores took 32% off the compact
file, and loading them took 26 ms longer, which is why balanced mode
leaves them as they are unless `RWS_PRODUCTS=1` asks
([matrix-products.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-products.md)).

**Replayed predictions** store a column of linear predictions as
coefficients and references to earlier columns. The writer looks for
fits among the variables of a workspace, or in a list, before it writes
the first of them. It checks every prediction to the bit, and the reader
checks a hash after repeating the arithmetic. Both can use integer and
double columns, indicators for strings or factor levels and polynomial
contrasts for ordered factors. This took 8.4% off the compact file of
the flight analysis in the benchmark
([prediction-replay.md](https://github.com/kevinushey/rws/blob/main/tools/prediction-replay.md)).

The **matrix row dictionary** stores each distinct row of a tall integer
or double matrix once, sorted, with an index per row. On the flight
analysis in the benchmark, it took the QR matrix of a linear model from
39.8 MB to 12.1 MB in balanced mode with `RWS_QR=0`. By default,
replaying the matrix takes even less space. The **one-column row
dictionary** stores other integer and double vectors the same way, when
a sample shows many distinct values repeating far apart, as fitted
values and residuals do. **Shared numeric dictionaries** let several
vectors draw from the same set of prices, for example. Each vector keeps
its own index and adds any prices missing from the earlier dictionary.
The writer measures the new index too, since each entry can take more
bits. **Wide matrices** of at least two rows and 1,024 columns store
each row as its own run of blocks. Past 16 rows this sets bit 40 as well
([matrix-rows.md](https://github.com/kevinushey/rws/blob/main/tools/matrix-rows.md)).

**Replayed QR matrices** take advantage of the simple values in the
model matrix of an [`lm()`](https://rdrr.io/r/stats/lm.html) or
[`glm()`](https://rdrr.io/r/stats/glm.html) fit. Indicators, whole
numbers and short decimals can take far less than the 8 bytes per QR
entry. In the flight benchmark, replay reduced the size of the larger
model’s QR matrix from 11.4 MB to 0.9 MB.

The writer stores the first rows of the QR matrix. For each column it
can replay, it stores the corresponding column of the model matrix, a
multiplier for each step and any corrections. The file also records [how
to round each
step](https://kevinushey.github.io/rws/articles/compression.html#reading-a-file-on-another-computer)
so the reader can reproduce the same bits on another computer. After
applying the corrections, the reader checks the entire matrix against a
checksum of the original and stops with an error on a mismatch. Finding
the multipliers can take many times as long as the original
factorization. Interrupting the save ends the search
([qr-replay.md](https://github.com/kevinushey/rws/blob/main/tools/qr-replay.md)).

**Model matrix lookups** replace the columns of the model matrix that
stand for a factor. The model frame of the fit has the factor itself, so
the writer puts the frame ahead of the QR matrix, and each such column
is stored as one number for each level of the factor. Text and logical
predictors count as factors, and any contrasts will do whose numbers the
writer can recover. Those that R gives an ordered factor it computes
itself, as [`contr.poly()`](https://rdrr.io/r/stats/contrast.html) does
([qr-replay.md](https://github.com/kevinushey/rws/blob/main/tools/qr-replay.md#columns-looked-up-in-the-model-frame)).

**Replayed fit vectors** store the `effects` and the `residuals` of an
[`lm()`](https://rdrr.io/r/stats/lm.html) fit as a scalar for each step
of the computation that R made them with, from the response and the QR
matrix of the same fit. Each names those by where they are in the fit,
and the writer puts them ahead of the two vectors, as it moves the
columns of a data frame (bit 49). The reader runs the steps again and
checks a hash of each vector. On the flight analysis in the benchmark,
the four vectors of its two linear models were most of what compact mode
had left: the file went from 8.1 MB to 2.7 MB, and that of balanced mode
from 11.5 MB to 6.0 MB. BLAS libraries sum in different orders, which
changes the last digits of the scalars, so the writer reads each scalar
off the element that its step left. The few rows that a library rounds
differently from the rest are stored as corrections (bit 57)
([fit-replay.md](https://github.com/kevinushey/rws/blob/main/tools/fit-replay.md)).

**Computed vectors of glm fits** store four vectors of a
[`glm()`](https://rdrr.io/r/stats/glm.html) fit, each with a double for
every observation, as what follows from the rest of the fit. The linear
predictors are the model matrix times the coefficients, and the weights
are the squares of what each row was multiplied by: a replayed QR matrix
has both. The fitted values and the residuals are functions of the
linear predictors and the response, through the identity, log, logit or
inverse link. The reader computes the exponential with correctly rounded
code of its own, since the C library’s differs in the last bit from one
platform to the next, and the few elements where the writer’s R got
another double are stored. A hash of each vector follows it, as for the
QR matrix
([glm-vectors.md](https://github.com/kevinushey/rws/blob/main/tools/glm-vectors.md)).

## Measuring an encoding on your own data

The writer reads the switches at the start of each write. This helper
compares the size in bytes with an encoding disabled and with the mode’s
default setting. It checks that both writes restore the input and puts
the switch back as it was, even if a check fails.

``` r

library(rws)

compare <- function(x, mode, switch, enabled = NULL) {
  old <- Sys.getenv(switch, unset = NA_character_)
  set <- function(value) {
    if (is.null(value) || is.na(value))
      Sys.unsetenv(switch)
    else
      do.call(Sys.setenv, setNames(list(value), switch))
  }
  on.exit(set(old))

  measure <- function(value) {
    set(value)
    bytes <- rws_serialize(x, compress = mode)
    stopifnot(identical(rws_unserialize(bytes), x))
    length(bytes)
  }

  label <- if (is.null(enabled)) "default" else "on"
  setNames(c(measure("0"), measure(enabled)), c("off", label))
}

set.seed(1)
thirds <- sample.int(1e7L, 65536, replace = TRUE) / 3
compare(thirds, "balanced", "RWS_GRID")
```

    ##     off default 
    ##  259478  196672

For an opt-in encoding, pass `enabled = "1"` to compare off and on.
Palettes are off by default in balanced mode. Here a column repeats
1,000 different doubles.

``` r

set.seed(12)
repeated <- sample(runif(1000), 65536, replace = TRUE)
compare(repeated, "balanced", "RWS_PALETTE", enabled = "1")
```

    ##    off     on 
    ## 139981  97987

For some sampled encodings, setting the switch to `1` can also force a
full trial in balanced mode. If both sizes match, another encoding may
have found the same pattern. With only 10,000 possible numerators, for
example, the one-column row dictionary stores `thirds` either way.
Setting `RWS_MATRIX_ROWS=0` isolates the effect of the grid.

## Published work on these encodings

Most of these encodings apply ideas published for column stores,
time-series databases and numeric compressors. The table below names
published work on the idea behind each encoding. The details in rws
differ from those in each paper. Encodings missing from the table, such
as byte alignment, mixed radix and transposed matrices, are ones for
which we haven’t found a paper to cite.

| Encoding | Published work on the same idea |
|:---|:---|
| Timestamp strings | Integer timestamps in [CLP, §2.1](https://www.usenix.org/system/files/osdi21-rodrigues.pdf#page=4) (Rodrigues, Luo and Yuan 2021) |
| Digit strings | Splitting strings by a common pattern into parts with encodings of their own, in PIDS (Jiang et al. 2020) |
| Shuffled bytes, string planes | The shuffle filters of HDF5 (HDF Group 2002) and Blosc (Alted 2010) |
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
| Float32 decimals | Decimals as integers in ALP (Afroozeh et al. 2023); floats as multiples of a base in the FloatMult mode of Pcodec (Loncaric et al. 2025); the Lorenzo predictor of fpzip (Lindstrom and Isenburg 2006) |
| Integer differences, string deltas | Differential coding (Lemire and Boytsov 2015) |
| Decimal prediction | Decimals as integers in ALP (Afroozeh et al. 2023), then differential coding (Lemire and Boytsov 2015) |
| Prediction from adjacent values or a stride | Delta-of-delta coding of timestamps (Pelkonen et al. 2015); the delta encodings of Pcodec (Loncaric et al. 2025) |
| Prediction from the difference of two columns | Encoding a column against several reference columns in Corra (Liu et al. 2024) |
| Prediction keyed on earlier columns, group lookup | 1-to-1 and 1-to-N dictionaries (Glas 2023); hierarchical encoding in Corra (Liu et al. 2024); predicting the last value stored under a hash, as FPC does (Burtscher and Ratanaworabhan 2009) |
| Ordered doubles | Differences between floats mapped to integers (Lindstrom and Isenburg 2006); delta-of-delta coding (Pelkonen et al. 2015) |
| Linear prediction | Linear relations between pairs of columns (Glas 2023); relations between columns found automatically (Stoian et al. 2024) |
| Derived columns | Relations between columns found automatically (Stoian et al. 2024); the XOR of predicted and actual bits (Burtscher and Ratanaworabhan 2009) |
| Logarithms | A logarithm from a table and a short series (Tang 1990); the XOR of predicted and actual bits (Burtscher and Ratanaworabhan 2009) |
| Scattered changes | The Equality scheme of C3, a copy of another column with exceptions (Glas 2023, section 4.2.1) |
| Missing masks | Storing the positions of the values that aren’t null apart from the values (Abadi 2007) |
| Row maps, matrix selections | Storing a version of a table as a list of the records it holds, in OrpheusDB (Huang et al. 2017) |
| Column contexts | Prediction by partial matching (Cleary and Witten 1984), with escapes and counts much as in method C (Moffat 1990); coding each column given the columns it depends on, in Squish (Gao and Parameswaran 2016); range coding (Martin 1979); trees of cumulative counts (Fenwick 1994) |
| Column steps and differences | Differential coding (Lemire and Boytsov 2015); non-hierarchical encoding in Corra (Liu et al. 2024) |
| Column order | Rearranging the columns of a table to compress it (Buchsbaum, Fowler and Giancarlo 2003); choosing which columns to code first, in Squish (Gao and Parameswaran 2016) |
| Palette, string dictionaries, large dictionaries, one-column row dictionary | Dictionary encoding in column stores (Abadi et al. 2006) |
| Shared numeric dictionaries | Dictionary sharing in C3 (Glas 2023, section 4.2.6) |
| Matrix row dictionary | Coding correlated columns together (Raman and Swart 2006) |
| Replayed QR matrices | The Householder factorization of LINPACK (Dongarra et al. 1979), which R’s `dqrdc2` adapts, run again from its input |
| Replayed fit vectors | LINPACK’s `dqrsl` (Dongarra et al. 1979), which applies that factorization to a response, run again from its input |
| Computed vectors of glm fits | The last steps of iteratively reweighted least squares, as R’s [`glm.fit()`](https://rdrr.io/r/stats/glm.html) takes them, run again from the fit; correctly rounded elementary functions (Sibidanov, Zimmermann and Glondu 2022) |
| Matrix products | The matrix product of the Level 3 BLAS (Dongarra et al. 1990), in the order of its reference implementation, run again from its operands |
| Records | Splitting nested records into columns (Melnik et al. 2010) |
| Adjacent columns | Horizontal differencing in [TIFF 6.0, §14](https://www.itu.int/itudoc/itu-t/com16/tiff-fx/docs/tiff6.pdf#page=64) and [Polypress column groups](https://github.com/potJim80/PolyPressApp/blob/372a9de792284d862c91c882ee5fa6054338bb29/work/csrc/ppz_encode.c#L738-L794) |
| Hexadecimal keys | The binary form of a UUID (Davis, Peabody and Leach 2024) |
| Equal payloads | Storing each block once, identified by its content (Quinlan and Dorward 2002) |
| Zstandard, level 6 for text, text prefix | Zstandard and its dictionaries (Collet and Kucherawy 2021) |

rws also uses some published code and small algorithms that aren’t
encodings themselves:

- The checksum at the end of a stream, and the hashes that find equal
  payloads in compact mode, are XXH64 from
  [xxHash](https://github.com/Cyan4973/xxHash) by Yann Collet, in the
  copy that Zstandard bundles.
- The hash of a column context ends with the 64-bit finalizer of
  [MurmurHash3](https://github.com/aappleby/smhasher) by Austin Appleby.
- Samples for derived columns and scattered changes pick their rows with
  a multiplier from [a hash function by
  degski](https://gist.github.com/degski/6e2069d6035ae04d5d6f64981c995ec2).
- The logarithms that columns are predicted with split an argument into
  its exponent and a piece of the table as the
  [`log()`](https://rdrr.io/r/base/Log.html) of Arm’s [optimized
  routines](https://github.com/ARM-software/optimized-routines) does.
- Replaying a QR matrix on a processor without a fused multiply-add uses
  the `fma()` that Szabolcs Nagy wrote for
  [musl](https://www.musl-libc.org).
- The fitted values and residuals of a glm fit with a log or logit link
  are computed with the correctly rounded
  [`exp()`](https://rdrr.io/r/base/Log.html) that Alexei Sibidanov wrote
  for [CORE-MATH](https://core-math.gitlabpages.inria.fr/).

### References

- Abadi, D. J. (2007). Column-stores for wide and sparse data.
  *Proceedings of the 3rd Biennial Conference on Innovative Data Systems
  Research (CIDR)*.
  <https://www.cs.umd.edu/~abadi/papers/abadicidr07.pdf>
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
- Buchsbaum, A. L., Fowler, G. S. and Giancarlo, R. (2003). Improving
  table compression with combinatorial optimization. *Journal of the
  ACM* 50(6), 825–851. <https://doi.org/10.1145/950620.950622>
- Burtscher, M. and Ratanaworabhan, P. (2009). FPC: A high-speed
  compressor for double-precision floating-point data. *IEEE
  Transactions on Computers* 58(1), 18–31.
  <https://doi.org/10.1109/TC.2008.131>
- Cleary, J. and Witten, I. (1984). Data compression using adaptive
  coding and partial string matching. *IEEE Transactions on
  Communications* 32(4), 396–402.
  <https://doi.org/10.1109/TCOM.1984.1096090>
- Collet, Y. and Kucherawy, M. (2021). Zstandard compression and the
  ‘application/zstd’ media type. RFC 8878.
  <https://doi.org/10.17487/RFC8878>
- Davis, K., Peabody, B. and Leach, P. (2024). Universally unique
  identifiers (UUIDs). RFC 9562. <https://doi.org/10.17487/RFC9562>
- Dongarra, J. J., Du Croz, J., Hammarling, S. and Duff, I. S. (1990). A
  set of level 3 basic linear algebra subprograms. *ACM Transactions on
  Mathematical Software* 16(1), 1–17.
  <https://doi.org/10.1145/77626.79170>
- Dongarra, J. J., Moler, C. B., Bunch, J. R. and Stewart, G. W. (1979).
  *LINPACK users’ guide*. Society for Industrial and Applied
  Mathematics. <https://doi.org/10.1137/1.9781611971811>
- Fenwick, P. M. (1994). A new data structure for cumulative frequency
  tables. *Software: Practice and Experience* 24(3), 327–336.
  <https://doi.org/10.1002/spe.4380240306>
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
- HDF Group (2002). Performance evaluation report: gzip, bzip2
  compression with and without shuffling algorithm.
  <https://support.hdfgroup.org/archive/support/HDF5/doc_resource/H5Shuffle_Perf.pdf>
- Huang, S., Xu, L., Liu, J., Elmore, A. J. and Parameswaran, A. (2017).
  OrpheusDB: Bolt-on versioning for relational databases. *Proceedings
  of the VLDB Endowment* 10(10), 1130–1141.
  <https://doi.org/10.14778/3115404.3115417>
- Jiang, H., Liu, C., Jin, Q., Paparrizos, J. and Elmore, A. J. (2020).
  PIDS: Attribute decomposition for improved compression and query
  performance in columnar storage. *Proceedings of the VLDB Endowment*
  13(6), 925–938. <https://doi.org/10.14778/3380750.3380761>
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
- Martin, G. N. N. (1979). Range encoding: An algorithm for removing
  redundancy from a digitised message. Video & Data Recording
  Conference, Southampton.
- Melnik, S., Gubarev, A., Long, J. J., Romer, G., Shivakumar, S.,
  Tolton, M. and Vassilakis, T. (2010). Dremel: Interactive analysis of
  web-scale datasets. *Proceedings of the VLDB Endowment* 3(1–2),
  330–339. <https://doi.org/10.14778/1920841.1920886>
- Moffat, A. (1990). Implementing the PPM data compression scheme. *IEEE
  Transactions on Communications* 38(11), 1917–1921.
  <https://doi.org/10.1109/26.61469>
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
- Sibidanov, A., Zimmermann, P. and Glondu, S. (2022). The CORE-MATH
  project. *2022 IEEE 29th Symposium on Computer Arithmetic (ARITH)*,
  26–34. <https://doi.org/10.1109/ARITH54963.2022.00014>
- Silvestri, F. and Venturini, R. (2010). VSEncoding: Efficient coding
  and fast decoding of integer lists via dynamic programming.
  *Proceedings of the 19th ACM International Conference on Information
  and Knowledge Management*, 1219–1228.
  <https://doi.org/10.1145/1871437.1871592>
- Stoian, M., van Renen, A., Kobiolka, J., Kuo, P.-L., Grabocka, J. and
  Kipf, A. (2024). Lightweight correlation-aware table compression.
  Table Representation Learning workshop at NeurIPS 2024.
  <https://arxiv.org/abs/2410.14066>
- Tang, P.-T. P. (1990). Table-driven implementation of the logarithm
  function in IEEE floating-point arithmetic. *ACM Transactions on
  Mathematical Software*, 16(4), 378–400.
  <https://doi.org/10.1145/98267.98294>
- Zukowski, M., Héman, S., Nes, N. and Boncz, P. (2006). Super-scalar
  RAM-CPU cache compression. *Proceedings of the 22nd International
  Conference on Data Engineering*, 59.
  <https://doi.org/10.1109/ICDE.2006.150>
