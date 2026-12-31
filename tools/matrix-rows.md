# Sorted row dictionaries for numeric matrices

Balanced (the default) and compact modes try a row dictionary for
integer and double matrices, and for [other integer and double
vectors](#plain-vectors) as a single column. Set `RWS_MATRIX_ROWS=0` to
disable the trial in either mode. Fast and uncompressed writes skip it.
The reader always recognizes the layout. Only a file that uses it sets
feature bit 37, so older readers reject those files before restoring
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

Only distinct rows are sorted. The writer first hashes every row, reading
one column at a time, numbers rows by hash as they first appear, and
checks every row against the first row of its number, again one column
at a time. It then sorts only those first rows. That gives the order and
the index that sorting every row would, so the bytes are the same.
Sorting every row compared duplicates in every column, and the matrices
this layout pays for are the ones with many duplicates (#406). Rows that
share a hash but differ, or probe chains past the first slot that
average eight a row, make the writer sort every row instead, as for a
[single column](#plain-vectors).

Balanced mode wrote the QR matrix of the larger flight fit below, 300,326
rows by 21 columns with 91,206 distinct rows, in 99 ms instead of 178,
and the smaller fit's, by 2 columns with 519 distinct rows, in 8 ms
instead of 26. `tools/compare-builds.R` measured balanced saves of its
flights workspace in 270 ms instead of 371 and of flight_models in 343 ms
instead of 470; compact saves took 9 to 10% less. These alternated the
writer with that of `bae8451`, which sorted every row, in one process on
Apple silicon with R 4.6.1, and the bytes were the same in every
workspace and mode. The matrices of those workspaces averaged at most
0.03 probes a row past the first slot, and integer and double matrices
of flights columns at most 0.23. None fell back to sorting every row.

## When the trial runs

The reader accepts 1,024 to 524,288 rows, 1 to 256 columns and at
most 64 MiB of numeric data. The matrix trial needs at least two columns. It samples up to 2,048 rows of the first
four columns, skipping constant samples. Four or more exact repeats
in the first varying sample trigger a size check. This heuristic
can miss useful dictionaries, especially with periodic rows.

Balanced mode leaves a matrix alone if the usual blocks already take
less than two bits per element. This can miss savings on correlated
binary columns. Set `RWS_MATRIX_ROWS=1` to bypass this cutoff and the
other checks of balanced mode below. Compact mode skips them too.

In both modes, if a [QR replay](qr-replay.md) takes less than one bit
per row, the writer tries a row dictionary only where the sample of up
to 2,048 rows has at most four different rows per column (#833). With
more, the index alone usually takes more than the replay. For the
larger flight fit below the index took 637,002 bytes against a replay
estimated at 7,144. An unusually regular index can still beat that
estimate, so this can miss a smaller dictionary. In balanced mode the
matrix's values are not tried as a single column either, as below.

The writer sorts the rows, measures the index and dictionary blocks, and
then measures the usual blocks only until they are the larger, so most
of the literal is never encoded when the dictionary wins. It reserves up
to 40 bytes for the marker and three counts and checks the reader's
expansion limit. The blocks that measuring makes are kept, for the index
and dictionary as for the literal, and the winner's are written as they
are. Those of a dictionary with over three quarters of the rows are not
kept, as they would take as much memory as the literal's and seldom win.

Balanced mode also asks for a sign that the dictionary will save enough
to pay for its time (#820):

- A matrix needs whole rows that repeat, in a sample of up to 2,048
  rows: enough repeats that at most three quarters of all rows are
  likely to be different. The sampled rows are not evenly spaced, or
  copies of a table on top of each other could look all different. Where
  rows hardly repeat, a dictionary is the literal in another order with
  an index added, and that order has to suit the columns. So the sampled
  rows are sorted, and the values that this puts next to an equal one
  have to make up at least eight times the bits of an index. The QR
  matrix of a fit to a factor and a number does so where no replay gives
  it: the rows of a level come together, and with them all the columns
  of the factor. A replay that takes less than an index would is not
  competed with. In the workspaces and package data sets no matrix did,
  and two of those turned away would have won: one of the rna_seq
  workspace and `spam::USprecip`. Both now take a dictionary of their
  values as a single column instead, in fewer bytes.
- The values of a matrix next to a replay that takes under a bit for each
  are left to the replay. In a fit to numbers and then a factor, such as
  that of the baseball workspace, every row of the indicator columns has
  values of its own, which can look like a column worth numbering.
- A single column has its first block measured before the sort. If that
  takes under a quarter of the bits that an index would take, by the
  estimate under [plain vectors](#plain-vectors), the rest is measured
  too, and the sort is skipped if all of it does. An index whose codes
  repeat in runs compresses well below those bits: the wages of
  `mlogit::JapaneseFDI` take 5.0 bits each as blocks and 4.6 with a
  dictionary, whose index has codes of 12. For the values of a
  matrix whose layouts were tried or turned away, the test is the
  stricter one described there. Measuring stops and goes on between
  blocks, so no block is measured twice.

Three more cases have balanced mode measure the usual blocks first, in
full, and the dictionary then only until it is the larger. One is a
matrix that may fall under the cutoff, which then needs no sort: four
samples of the usual blocks, at most a sixteenth of the elements or 1,024
of them, take under four bits per element. Another is a dictionary of
over three quarters of the rows, which is the literal with an index added
and takes as long to measure. The last is the column whose first block
said little of the rest. None of the three changes what is written. Where
the dictionary went first, the literal is measured as far as the cutoff
needs.

These checks cut the time that dictionaries add to a balanced save about
in half on the 29 workspaces of the [scorecard](codec-scorecard.md), and
made one of them 5 KiB smaller (#820):

| Balanced mode | Saved | Added time before | After |
| --- | ---: | ---: | ---: |
| M4 Pro, all kinds | 5,127 KiB | 176 ms (35 ms/MiB) | 85 ms (17 ms/MiB) |
| Single columns alone | 4,833 KiB | | 72 ms (15 ms/MiB) |
| Matrices alone | 321 KiB | | 20 ms (64 ms/MiB) |
| Ryzen 9 5950X, all kinds | 5,049 KiB | 426 ms (87 ms/MiB) | 255 ms (52 ms/MiB) |

The M4 rows are counted instructions at a fixed speed. The Ryzen was
shared, and its rounds ranged from 31 to 66 ms/MiB after the change. A
column of a matrix can win as either kind, so the kinds add up to more
than the whole. Without those of matrices, `flight_models` would be 2.7%
larger and `census_income` 1.8%.

The index takes the block search of balanced mode, in compact mode
too, with four of compact mode's further searches added back: patches
and dominant values, for rows that are nearly all a few of the
dictionary's; deltas, for rows in a slowly changing order; and plain
frames, for runs of equal rows.
Plain frames are tried only on blocks where at least a quarter of the
rows repeat the row before, as none stored a block smaller below that. Compact
mode's full search nearly doubled the time to write an index. The rest
of it stored one smaller only once on the workspaces below, by 154
bytes in the benchmark workspace, and by under 1% on generated matrices
whose rows were nearly all four or sixteen of the dictionary's. With
this search, compact mode wrote the QR matrix of the larger flight
model to the same bytes in 233 ms instead of 323. For a matrix, the
extra arrays hold at most 16 MiB on write and 6 MiB on read. The original matrix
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
and from 39.17 MB to 11.41 MB in compact mode. These sizes and the
table below predate the [QR replay](qr-replay.md), which now stores this
matrix in less space by default.

The table gives whole-workspace file sizes and median elapsed times over six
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

To try the main example, run this in a fresh R session with rws and
`nycflights13` installed. It turns off the QR replay, which would
otherwise store the matrix both times.

```r
library(rws)
train <- subset(
  nycflights13::flights,
  month < 12 & !is.na(dep_delay) & !is.na(arr_delay)
)
fit <- lm(arr_delay ~ dep_delay + distance + hour + carrier + origin, train)
x <- fit$qr$qr

Sys.setenv(RWS_QR = 0)
for (mode in c("balanced", "compact")) {
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  before <- rws_serialize(x, mode)
  Sys.unsetenv("RWS_MATRIX_ROWS")
  after <- rws_serialize(x, mode)
  stopifnot(identical(x, rws_unserialize(after), num.eq = FALSE, single.NA = FALSE))
  print(data.frame(mode, before = length(before), after = length(after)))
}
Sys.unsetenv("RWS_QR")
```

## Plain vectors

Model objects also keep vectors with one value per observation, such as
fitted values, residuals, working weights and linear predictors. When
observations share predictors, these vectors repeat thousands of distinct
doubles far apart. Blocks of 256 KiB see each value only a few times,
and their palettes hold at most 2,048 values. The writer can instead
store an integer or double vector of 1,024 to 524,288 elements as a
matrix of one column, in the same layout as above. This includes
one-column matrices, single rows and arrays of more than two dimensions,
whose dimensions follow as ordinary attributes. It also includes a
two-dimensional matrix that neither matrix layout writes (#404): one
with fewer than 1,024 rows, or with more than 256 columns, that the
wide layout skips, as it does by default in balanced mode, and in
compact mode below 1,024 columns or 256 KiB; one whose first varying
column shows fewer than four repeats in the row dictionary's sample;
and one that a layout measured and found larger. A file
that uses it sets feature bit 38 as well as bit 37, so earlier readers
reject it before restoring workspace bindings. Without bit 38, a reader
rejects a single column as an invalid matrix.

The trial runs after the matrix layouts and before missing masks. It samples
up to 2,048 elements and skips a vector when most of them are `NA`,
including `NA` quieted by arithmetic. Leaving out `NA`, it needs four or
more exact repeats, but repeats among at most two in five sampled
values: with fewer distinct values, the usual blocks already pack or
match most of what a dictionary saves. It skips integers whose distinct
sampled values fill an eighth of their sampled range, as flight numbers
do, since blocks pack them into at most three bits more than their index
would take. At least a quarter of sampled neighbors must rise and a
quarter fall, so nearly sorted vectors such as times and dates are
skipped. Their repeats already sit together. The other rules above apply
unchanged, including the size check, the two-bit cutoff in balanced mode
and the prediction history.

After a matrix layout loses, the trial knows the size of the usual
blocks without measuring them again, and skips values that these blocks
pack about as tightly as an index would. It estimates the number of
distinct values from the sample: among values that repeat about evenly,
`s` samples with `h` repeats suggest about `s²/2h`. The trial runs only
if the blocks take more bits per element than the index needs for that
many values, plus one bit for the estimate. Matrices of decimals with a
fixed number of places, such as prices to the cent, take about 17 bits
per element as blocks, against 17 for the index. A dictionary rarely
saves anything there, and trying it more than doubled the time to save
them in balanced mode. A vector, or a matrix that no layout measured,
has no such size to compare. Compact mode then tries the dictionary
whenever the sample allows. Balanced mode goes by the first block, as
[above](#when-the-trial-runs), and compares a matrix that it turned away
unmeasured as strictly as one whose layout lost.

[Column contexts](contexts.md) also measure the blocks of a column of a
table, mostly in compact mode, whether or not they win. The comparison
above then turned down columns of a few thousand distinct values that a
dictionary makes smaller: an index of values that are not equally likely
takes less than its bits, and few values cost little beside it. So such a
column also tries the dictionary where the sample suggests at most one
distinct value for every eight rows. That leaves out prices to the cent,
which gain nothing.

These are bytes and the fastest of nine saves in compact mode, for data
frames of six columns of 300,000 random numbers, with the writer of
`45e608ed` and with this one, on Apple silicon with R 4.6.1.

| Columns | Distinct | Before | After | Saved | Save (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normal, two decimals | 7,000 | 2,929,662 | 2,718,162 | 7.2% | 58 → 69 |
| Uniform, four decimals | 10,000 | 3,150,570 | 3,012,650 | 4.4% | 57 → 67 |
| Whole numbers as doubles | 20,000 | 3,375,570 | 3,234,055 | 4.2% | 75 → 89 |
| Whole numbers as doubles | 3,000 | 2,700,570 | 2,625,157 | 2.8% | 69 → 76 |
| Prices to the cent | 100,000 | 3,825,570 | 3,825,570 | 0% | 65 → 62 |

Measured columns seldom have such values. The 29 workspaces of
`tools/workspaces.R` keep their sizes and save times. Of 152 tables of
1,024 rows or more in installed packages, `pharmaverseadam::adeg` takes
0.59% less and `mlogit::JapaneseFDI` 187 bytes more. Its `wage` takes a
dictionary that is a little larger than its coded numbers were, as those
have to win by the margin in [contexts.md](contexts.md), and loads in
less than half the time.

A looser limit costs more than it saves. With contexts off, which always
tries the dictionary, 3,000 to 25,000 evenly spread values took at most
310 ms for each MiB saved with eight rows for each value, and up to
655 ms with four. 50,000 of them, which blocks pack into 16 bits, gained
nothing either way. The limit gives up 4% on 10,000 distinct values in
40,000 rows.

A vector that takes the dictionary skips the trial of missing masks,
which would otherwise come next. The reader records masks only for
ordinary literals, so trying masks first would need a way to measure
them without changing their history. On the flights with
`na.action = na.exclude` model output, masks saved nothing on top of
`arr_delay` in compact mode, while the dictionary saved 27% of the
fitted values and 38% of the residuals.

A single column numbers its distinct values as they first appear, in a
hash table at most half full, and then sorts only those, with a radix
sort of 11 bits per pass that skips passes where every value shares a
digit. That gives the order and the first rows that a stable sort of
every row would, in about a third of the time on the fits below. The
table and the sort take the place of the column buffer, so the writer's
extra arrays hold up to 16 MiB for a single column of 524,288 elements.
The hash is fixed, so values chosen to collide in it would make the
table quadratic: 150,000 such values in 524,288 elements took 18 s
(#388). Once probes past the first slot average eight a row, the writer
sorts every row instead, which numbers them the same way. That vector
then takes 0.06 s. Model fits, flights columns and sampled numbers
averaged under 0.3 probes a row, with no chain longer than 12.

These are bytes written to memory and the minimum of nine save times,
alternating the writer of `74c7655` with that of `506add5` in one
process on Apple silicon with R 4.6.1. The benchmark workspace holds the flight analysis
of `tools/benchmark.Rmd`. The glm fit predicts `arr_delay > 15` from
`dep_delay`, `distance` and `carrier` on its training flights. The lmer
fit adds random intercepts for `carrier / origin` to `arr_delay ~
dep_delay + distance`. The forest has 50 ranger trees for
`ggplot2::diamonds` prices. Loads took at most 3 ms more in balanced
mode and 5 ms more in compact mode. The last column is the extra save
time per MiB saved. In compact mode the benchmark workspace and the glm
fit were saved faster than before, because their QR matrices take the
lighter index search described above.

| Mode | Input | Before | After | Saved | Save (ms) | ms/MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Balanced | Benchmark workspace | 32,979,647 | 31,433,457 | 4.7% | 299 → 314 | 11 |
| Balanced | glm fit | 17,336,742 | 13,296,236 | 23.3% | 221 → 236 | 4 |
| Balanced | lmer fit | 5,716,765 | 4,530,665 | 20.7% | 56 → 68 | 10 |
| Balanced | Random forest | 9,631,201 | 9,048,822 | 6.0% | 199 → 254 | 97 |
| Compact | Benchmark workspace | 24,594,936 | 23,325,737 | 5.2% | 1,147 → 1,065 | < 0 |
| Compact | glm fit | 13,502,704 | 11,234,025 | 16.8% | 829 → 675 | < 0 |
| Compact | lmer fit | 4,685,346 | 3,729,919 | 20.4% | 244 → 250 | 6 |
| Compact | Random forest | 6,586,425 | 6,342,082 | 3.7% | 447 → 572 | 533 |

`ggplot2::diamonds`, `nycflights13::weather` and 300,000 random doubles
and integers kept their sizes, taking at most 1 ms longer. A winning
trial then encoded the dictionary twice, to measure and to write it,
which cost most where the dictionary saves least. In the forest, 39% of
the split values are distinct, and the dictionary saves 5% to 11% of
each tree's split values. No sampled measure tried separated those
vectors from fitted values: neither the share of distinct values, nor
the bits each value takes, nor whether the values pack as decimals,
since the forest mixes decimal split points with full-precision leaf
means.

A matrix that no layout measured pays what its values pay as a vector.
Measured with `tools/compare-builds.R` against `bae8451`, values
resampled from 5,000 doubles in five shapes (256 by 257, 1,024 by 257,
20,000 by 4 behind a column of ids, 16 by 4,096 and 2 by 32,768) took
60% fewer bytes in balanced mode at 3 ms per MiB saved, and 27% fewer
in compact mode at 7, where the wide layout measured the last two and
they kept their bytes. The predictions of 200 bootstrap fits
of a diamond price model for 1,000 diamonds, a 1,000 by 200 matrix,
took 2.7% fewer in balanced mode at 165 ms per MiB, and 7.5% fewer in
compact mode at 84, as the same values did as a vector. The workspaces
of `tools/workspaces.R` kept their bytes and save times.

Matrices that a layout measured and found larger were measured the
same way against `660fd8a`, before they could take the dictionary.
Bootstrap resamples of that model's residuals, 5,000 by 100, and
permutations of 4,000 prices with ties, 4,000 by 100, took 58.7% fewer
bytes in balanced mode at 1 ms per MiB saved, and 57.3% fewer in
compact mode, in less time than before. Distances to the 10 nearest
neighbours of 5,000 points took 21.4% fewer in balanced mode at 9 ms
per MiB. In compact mode the row dictionary wins on them narrowly and
is kept. The five shapes above took 3.7% fewer in compact mode, also in
less time: the wide layout loses on the 16 by 4,096 matrix, which now
takes the dictionary, and still wins on the 2 by 32,768 one.
Matrices of prices to the cent and of uniforms to four or five places,
5,000 by 50, kept their bytes and save times, as the size check skips
them. An earlier build without the check, measured against #413's,
took 26.4 ms instead of 10.5 to save them in balanced mode for 0.3%
fewer bytes, and 122 ms instead of 85 in compact mode for 1.3%. The
check gives up the 1% to 4% that the dictionary saves on the
uniforms to four places. The workspaces of `tools/workspaces.R` kept
their bytes, and their save times moved by at most 1.3%.

## Sharing a dictionary across vectors

Two samples of the same prices can agree in hardly any positions and
still contain almost all the same prices. In the example in
[#506](https://github.com/kevinushey/rws/issues/506), each of three
samples includes over 19,850 of the 20,000 prices. The second matches
the first in only two of 100,000 positions.

Balanced and compact modes keep the last four independent one-column
dictionaries of at most 512 KiB each. Integers and doubles take slots
in the same order. To choose a dictionary of the right type, the writer
looks up 32 evenly spaced distinct values. It tries the dictionary with
the most matches, at least three, preferring fewer entries on a tie.
It merges the two sorted lists by bit pattern and assigns codes after
the last retained code to values missing from the earlier dictionary.
Only this vector can use those extra values. Identical dictionaries
need neither the merge nor a second measurement of the index.

The writer measures the remapped index and extra values as blocks and
allows two bytes for the reference. A wider index can cost more than the
values it saves. The winner still has to beat the ordinary blocks and
any competing layout. Where the two dictionaries are identical, the
shared form alone is measured. The trial fits in the sort's scratch
space. Set `RWS_SHARED_DICTIONARIES=0` to skip it and retain no
dictionaries.

The ordinary blocks are measured as far as the dictionary even where
those of several columns have lost to it. Passing over the next 1 to 16
of them saved 281 million instructions on the diamonds workspace, about
22 ms on an M4, and nothing on six others. But a column that follows from an
earlier vector needs its blocks measured to show it, and a sample missed
some: a difference of two columns took 145,883 bytes instead of 109 (#820).

The reader keeps the same slots only when the stream sets bit 28. It
checks the slot, element width, extension count and every index. A
reference without extra values reads directly from the slot. Otherwise
the reader copies the retained values ahead of the extension in its
temporary column. The two vectors have separate storage and attributes.

### Measurements

Whole files with sharing off and on, compact mode, R 4.6.1 on macOS
arm64. Times are the fastest of seven alternating writes or reads.
Memory is the increase in peak resident size in a fresh process for
each operation, including the result on read. Allocator reuse makes
small differences noisy. The slots themselves hold at most 2 MiB.

| Input | Bytes | Write ms | Read ms | Write MiB | Read MiB |
|:--|--:|--:|--:|--:|--:|
| Three samples from #506 | 692,846 → 591,550 | 13.75 → 12.46 | 0.76 → 0.64 | 7.17 → 6.97 | 4.88 → 2.97 |
| No overlap | 575,766 → 575,766 | 5.89 → 5.92 | 0.51 → 0.51 | 5.83 → 5.33 | 3.50 → 2.12 |
| 10% | 575,784 → 569,336 | 6.38 → 7.06 | 0.52 → 0.53 | 5.41 → 5.77 | 2.12 → 3.39 |
| 25% | 575,808 → 555,718 | 6.46 → 7.11 | 0.53 → 0.52 | 6.09 → 6.23 | 2.11 → 2.05 |
| 50% | 575,731 → 529,085 | 6.13 → 6.49 | 0.53 → 0.50 | 5.20 → 6.00 | 3.56 → 2.36 |
| 75% | 575,795 → 499,597 | 6.14 → 5.49 | 0.53 → 0.47 | 6.00 → 5.39 | 2.12 → 2.31 |
| 90% | 575,745 → 481,167 | 6.19 → 5.71 | 0.51 → 0.50 | 5.23 → 5.75 | 2.12 → 2.31 |
| 100% | 575,803 → 467,671 | 6.40 → 5.30 | 0.51 → 0.47 | 5.23 → 5.59 | 2.12 → 2.11 |
| Wider index loses | 291,347 → 291,347 | 6.83 → 7.04 | 0.20 → 0.20 | 4.39 → 5.45 | 1.72 → 2.06 |
| Prices | 266,864 → 266,864 | 7.48 → 7.47 | 0.18 → 0.17 | 4.11 → 4.02 | 1.11 → 0.38 |
| Price per carat | 573,568 → 439,761 | 12.51 → 10.89 | 0.70 → 0.50 | 4.97 → 5.08 | 2.00 → 2.20 |
| Price per carat in three orders | 659,957 → 525,820 | 13.72 → 11.70 | 0.96 → 0.79 | 4.58 → 4.94 | 1.92 → 1.91 |
| Humidity by airport | 44,129 → 44,129 | 1.31 → 1.31 | 0.12 → 0.11 | 1.06 → 1.00 | 0.30 → 0.28 |
| Four full slots, then reuse the first | 3,676,554 → 3,334,513 | 35.23 → 32.76 | 2.22 → 2.04 | 15.83 → 16.66 | 14.67 → 15.20 |

For the overlap sweep, take two sets of 20,000 standard normal draws
with the stated number in common, repeat each five times and shuffle
independently. Reversing the first vector also saved 19%. Sorting one
vector left the file at 408,639 bytes either way round. The one-column
trial skips sorted data.

For each of 4,096, 8,192 and 16,384 distinct doubles, and one fewer
and one more, adding one new value to the second set and shuffling
eight copies of each set saved 14–16%. In contrast, selecting every
fourth value of 8,192 and shuffling 64 copies would widen codes from
11 to 13 bits. The independent dictionary won.

The prices are three bootstrap samples of `ggplot2::diamonds` prices
or prices divided by carats. The three orders sort the same observations
by `x`, `depth` and `table`. Humidity is `nycflights13::weather$humid`
split by origin. Both the dollar amounts and the humidity already
compress well in blocks. Each full slot holds 65,536 distinct doubles.

## Wide matrices

The opposite shape benefits from a different layout (#239). A matrix
with 2 to 65,536 rows, at least 1,024 columns and 256 KiB to 64 MiB of
data can store each row as a separate run of numeric blocks. The writer
gathers one block of a row at a time. The reader scatters it back into
its original column-major positions. Both use up to 256 KiB of scratch
space. The marker (the largest unsigned 64-bit integer minus two) is
followed by the row and column counts. Only winning trials set feature
bit 39. Those of more than 16 rows set bit 40 as well: readers from
before it took such a matrix for a corrupt file, and now stop at the
header instead. The ordinary attributes follow the payload.

Only compact mode tries this layout by default, for both integer and
double matrices. Set `RWS_MATRIX_ROWS=1` to opt in to the full trial in
balanced mode or `RWS_MATRIX_ROWS=0` to disable both matrix layouts.
Fast mode skips the search. The row runs must beat the ordinary blocks
by more than the space for the three counts. A matrix that the layout
skips or measures larger still gets the row dictionary's trial, if it
has 1,024 or more rows and at most 256 columns, and then the one-column
trial.

For the examples in [#239](https://github.com/kevinushey/rws/issues/239)
on Apple silicon with R 4.6.1, these are bytes written to memory.
The last columns are the minimum milliseconds per save over three
batches of five writes. The balanced results compare the default
with the explicit opt-in.

| Input | Mode | Before | After | Before (ms) | After (ms) |
| --- | --- | ---: | ---: | ---: | ---: |
| Four integer rows | Balanced | 171,014 | 65,930 | 0.4 | 2.0 |
| Parse data | Balanced | 122,118 | 56,539 | 0.6 | 2.2 |
| Four integer rows | Compact | 171,014 | 65,238 | 4.6 | 11.8 |
| Parse data | Compact | 122,118 | 56,058 | 2.6 | 7.8 |
| Coordinates | Compact | 1,002,920 | 887,468 | 2.6 | 10.4 |

The pixel matrix, the transpose of the four integer rows, and a
4 by 50,000 matrix of random integers retained their sizes in both
modes. The extra passes cost time even on a losing trial. Compact
writes of the random integers went from 2.4 to 6.4 ms. Balanced
mode skips the trial by default.

### Many rows

Until #461 the layout took at most 16 rows. Seurat's `ScaleData()`
leaves a matrix of 2,000 genes by 2,638 cells in the single_cell
workspace of `tools/workspaces.R`, in which most cells of a gene share
one value. Its columns interleave 2,000 such rows, and blocks find too
few repeats a column apart: by columns it took 13,475,158 bytes in
compact mode, and `t()` of it 4,515,014. By rows it takes 4,576,749.
A made-up matrix of the same kind, 2,000 by 2,500 doubles in which a
tenth of the values add an exponential draw to their row's value,
takes 13,757,186 bytes by columns, 4,678,128 by rows and 4,615,719 as
its transpose. With a few hundred rows, blocks find the repeats a
column apart, and the layout gains little: at 1,024 columns, 7% for
500 rows against 61% for 1,000.

With 1,024 columns or more in 64 MiB, the writer reaches at most 16,384
rows of integers or 8,192 of doubles. A round trip of 16,384 by 1,024
integers, each row nearly one value, took 2,045,623 bytes against
5,456,109 by columns, and 1.1 s to save. The reader takes up to 65,536
rows, so that a smaller column minimum would need no new bit.

On the 28 workspaces of `tools/workspaces.R`, measured with
`tools/compare-builds.R` (fastest of five runs) against `e7faeb8`, only
single_cell changed, and only in compact mode: 23,017,913 bytes to
14,119,504 (38.7% fewer), saves 441 to 886 ms, loads 62 to 54 ms. The
compact total went from 229.39 MB to 220.49 MB. Every other workspace
kept its bytes in both modes, and its save time to within 1%.

A matrix whose rows win was compressed twice until #736: once to
measure its rows, and again to write them. The writer now keeps the
blocks that measuring the rows makes and writes those, as it does for a
literal whose other layouts lose (`rws_measured` in
`src/rws-internal.h`). A row is gathered into a buffer that the next row
reuses, so a block that is stored unchanged is copied too, where a
literal's would stay in its vector. The blocks kept for one matrix are
limited to 64 MiB, as a literal's are, and past that the rows are
compressed again. The limit is of the rows alone: the blocks of the
matrix's literal, measured before them, are kept under a limit of their
own until one of the two is written, so the two together can take twice
that. A trial that stops early or loses keeps nothing.
Measured with `tools/compare-builds.R` (fastest of five runs) against
`de43a0c` on x86-64 Linux, single_cell saves in 1,178 ms instead of
1,576 in compact mode. No workspace changed its bytes in either mode,
and the other 28 kept their compact save times to within 5% either way,
6,920 to 6,922 ms in total in balanced mode.

Rows that lose mostly lose by a little. A matrix that has nothing to
tell its rows apart takes by rows what it takes by columns, and a few
bytes more, so its trial ends at the last row with as many bytes of
blocks kept for the rows as for the literal, and only the literal's are
written (#754). The trial therefore compares the rows as it goes with
their share of what they have to beat: the literal's bytes, times the
part of the matrix that is measured. Rows that have taken more than
that keep at most 4 MiB of blocks, which is what a writer keeps between
vectors. Past it, the blocks kept start over with the next block of a
row. If the rows win after all, those ahead of the blocks kept are
compressed again, and the rest are written as they were measured. Rows
that are never behind keep every block, as before.
Against `968fc47` on arm64 macOS, each save in an R process of its own
and the median of five, the peak resident memory of a compact save of
`matrix(rnorm(4500000), 50)` rose by 39.9 MiB instead of 66.5, and that
of 400 by 20,000 doubles, a made-up expression matrix with its samples
in rows, by 58.0 MiB instead of 103.1, both in the time they took
before. Three matrices of 2,000 by 4,000 whose rows win with 6, 12 and
32 MB of blocks kept their memory and their time. Two whose rows win
after a bad start had the start compressed again: one with 300 rows of
noise ahead of 1,700 nearly constant ones saved in 542 ms instead of
514, and four series of two million doubles each, the first of them
noise, in 416 ms instead of 396, each with about 8 MiB less at the
peak. Only
single_cell and email_network have a matrix that reaches the trial,
and the rows of neither fall behind: all 29 workspaces kept their bytes
in both modes, and their save times to within the noise of the
comparison.

Two variants were measured and left out:

- Blocks that run across rows. Each row is written as its own run of
  blocks, so thousands of short rows make thousands of small blocks.
  Filling each block with whole rows instead took the Seurat matrix to
  4,500,545 bytes (1.7% less) and the made-up one to 4,607,967 (1.5%
  less), but the parse data of #239 to 10.3% more, as its rows have
  ranges of their own, and moved save times both ways: 593 to 347 ms
  on the made-up matrix, 488 to 572 ms on the Seurat one. Cutting the
  row-major data into blocks regardless of rows, as `t()` would, gave
  about the same, and the four integer rows of #239 14.4% more. The
  reader reads rows from the stream of blocks whatever their bounds,
  so either would need no format change.
- A lower minimum of columns. The 10,000 by 784 integer matrix of
  images in the digits workspace takes 1,890,567 bytes by columns,
  and 1,631,329 by rows only when blocks run across rows; with a run
  of blocks per row it loses the trial. A minimum of 256 columns, with
  a run per row, left all 28 workspaces at their bytes in compact mode
  while digits took 566 to 2,109 ms to save and stock_returns 426 to
  1,559 ms.
