# Doubles that are single-precision floats

Arrays read from netCDF files and rasters often hold doubles that are
exact float32 values. Their eight bytes shuffle badly: the float's 23
fraction bits sit five bits off the byte boundaries of the double, and
prediction does not apply because the values are neither whole numbers
nor decimals. Balanced and compact modes try storing such a block as
32-bit values instead (#380). Set `RWS_FLOAT32=0` to disable the trial.
Fast mode skips it. Only streams where it wins set feature bit 19.

## Layout

A block qualifies when every double in it is a float, except for one
other double pattern, most often `NA`, that may occur any number of
times. The writer skips blocks with a packing plan, as for ordered
doubles: whole numbers and decimals have better encodings.

Each float's 32-bit pattern becomes a key in the order of the values,
as for ordered doubles: positive patterns gain the sign bit and
negative ones are inverted. The code of each element is its key
(method 0), the zigzag difference from the previous key (method 1),
the first from the key of +0, or that from the key a stride back
(method 2, [below](#differences-along-a-later-dimension)).
The code `UINT32_MAX` stands for the one other double, whose eight bytes
the block stores, and leaves the previous key as it was. The float whose
key is `UINT32_MAX` can only be written as that double. The four bytes
of each code are planes, and each plane has its own Zstandard frame.

Filter tag 11 holds the method byte, the eight bytes of the double that
the reserved code stands for, the stride for method 2, and frames that
decode to the four planes in turn.

Narrowing and widening use integer operations only, so neither the
rounding mode nor flushing subnormals to zero changes which doubles
qualify or what the reader restores. A check of all 2^32 float patterns
confirmed that every pattern round-trips, that widening matches the
processor's conversion for every pattern that is not NaN, and that a
double qualifies exactly when converting it to float and back gives its
bits.

The writer checks the first 32 doubles one at a time so it can reject
ordinary doubles early. It then narrows groups of 32 normal floats,
signed zeros and copies of the known exception together. Other groups
and the tail use the same checks as the first 32. When the block has
an exception, a second array of keys carries the last real key across
each occurrence. Otherwise the keys themselves are the predictors.
This lets the writer compute differences independently before it
shuffles the codes into byte planes.

## Measurements

These sizes are bits per value, from in-memory writes on an Apple M4
Pro with R 4.6.1 at 56a5239 and at main, 4877429. Times are the
fastest of five runs in one process with both builds loaded.

- NCEP: NOAA PSL's NCEP/NCAR reanalysis `air.sig995.2023.nc`, the first
  400 of 1,460 six-hourly steps on a 144 × 73 grid, read with terra.
  The suffix names the dimensions from fastest to slowest: x is
  longitude, y latitude and t time. `points` takes every twelfth cell
  in both directions.
- CPC: NOAA PSL's CPC global `tmax.2023.nc`, the first 60 days on a
  720 × 360 grid, of which 76% is missing over the oceans. Land cells
  are those with a value on all 60 days, as a matrix of cells by days
  or of days by cells.
- terra's example rasters `elev_vinschgau.tif` and
  `sent2_L2A_2024-08-24.tif` are floats. `elev.tif`, `meuse.tif` and
  `nouragues.nc` are not, and come out unchanged.

| Data | Mode | Before | After | Saved | Save ms | Load ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| NCEP xyt | balanced | 13.57 | 9.09 | 33% | 84 → 108 | 15 → 13 |
| NCEP xyt | compact | 13.30 | 9.09 | 32% | 232 → 280 | 12 → 13 |
| NCEP txy | balanced | 13.20 | 10.29 | 22% | 75 → 98 | 15 → 14 |
| NCEP txy | compact | 10.77 | 10.05 | 7% | 162 → 199 | 1.8 → 11 |
| NCEP yxt | balanced | 13.97 | 10.82 | 23% | 87 → 107 | 14 → 13 |
| NCEP yxt | compact | 13.55 | 10.82 | 20% | 155 → 197 | 6.4 → 13 |
| NCEP points | balanced | 11.80 | 9.68 | 18% | 0.6 → 0.7 | 0.1 → 0.1 |
| NCEP points | compact | 11.77 | 9.67 | 18% | 1.7 → 2.1 | 0.1 → 0.1 |
| CPC xyt | balanced | 6.76 | 6.36 | 6% | 195 → 254 | 29 → 35 |
| CPC xyt | compact | 6.76 | 6.36 | 6% | 365 → 469 | 31 → 36 |
| CPC txy | balanced | 5.91 | 5.79 | 2% | 198 → 226 | 20 → 22 |
| CPC txy | compact | 5.91 | 5.78 | 2% | 340 → 387 | 20 → 23 |
| CPC land cells | balanced | 24.06 | 22.35 | 7% | 20 → 33 | 9.7 → 9.8 |
| CPC land cells | compact | 24.06 | 22.35 | 7% | 186 → 209 | 9.5 → 9.8 |
| CPC land days | balanced | 24.02 | 23.58 | 2% | 18 → 31 | 8.2 → 9.3 |
| CPC land days | compact | 24.01 | 23.54 | 2% | 140 → 161 | 8.7 → 8.9 |
| `elev_vinschgau.tif` | balanced | 11.13 | 11.13 | 0% | 2.4 → 2.6 | 0.1 → 0.1 |
| `sent2_L2A_2024-08-24.tif` | balanced | 6.79 | 6.79 | 0% | 0.3 → 0.3 | 0.1 → 0.1 |

Compact mode came to the same sizes on the two terra rasters. In
compact mode, ordered doubles had won most NCEP txy blocks and decoded
faster than the float32 blocks that replace them.

The keys themselves won 73 of the 108 float32 blocks of NCEP txy in
compact mode, and some blocks elsewhere. A build of 9158922 that tried
them in balanced mode as well wrote NCEP txy 1.8% smaller, and CPC
0.01 to 0.04 bits smaller, for about twice the added save time: 130 ms
instead of 107 ms on NCEP xyt. Balanced mode leaves them to compact
mode.

The issue proposed the existing integer prediction on the 32-bit
patterns. That compresses the four planes as one frame, and a block of
32,768 floats then has one Huffman table for all four planes. With a
frame for each plane, NCEP xyt came to 9.08 bits per value instead of
10.66. Handing rws the patterns as an integer vector gave 10.0 to 11.4.

On data that is not float32, the check stops at the second double that
is not a float. The flight workspace from `tools/benchmark.Rmd`, the
inputs of `tools/encodings.R`, `ggplot2::diamonds`,
`nycflights13::weather` and a linear model came out byte for byte the
same in both modes, with save times within 4% either way, the noise of
the measurement: 469.2 against 469.4 ms balanced and 1,871.9 against
1,872.7 ms compact for the workspace.

## Differences along a later dimension

In an array, the element before is not always the closest value. With
time first, as in NCEP txy, the same place six hours on is further off
than the next place at the same time. With latitude first, the next
latitude is further off than the next longitude.

A float32 block can store the differences from the key a stride back
(method 2), with the stride in four bytes after the special double.
Elements closer to the start of the block than the stride differ from
the previous key, and the element that takes the reserved code counts
as the key before it, so that a later element can refer to it. Streams
with such a block set bit 20, which requires bit 19.

When the stride is at least 32, the reader can restore 32 normal
values together after the first stride. All their predictors are
already available. The reader puts the unshuffled codes beside the
restored keys in the existing block buffer. At the first group with
a reserved code, zero, subnormal, infinity or NaN, it decodes that
group and the rest of the block one value at a time.

The candidate strides are the distances between neighbours along each
dimension after the first, as long as they leave a neighbour within a
block of 32,768 doubles: for a 73 × 144 × 400 array, 73 and 10,512. For
each block, both modes compare the bits that the zigzag differences
take, at every 16th element, with those a stride back. If a stride
takes fewer, that stride is encoded in place of the differences from
the previous key; otherwise nothing changes. Only keys 2^31 apart make
a difference of the reserved code; if the stride's differences meet
one, the encoder tries those from the previous key after all. Set
`RWS_FLOAT32_STRIDES=0` to disable strides, or `1` to make balanced
mode encode every stride as well as the differences. Compact mode
samples either way.

### Measurements

Bits per value of NOAA's grids and terra's rasters, written to memory
at c4f0a52 and at 9efb07f on an Apple M4 Pro with R 4.6.1. Times are
the fastest of 15 runs in one process with both builds loaded. The
last column is the extra time to save and load once, per MiB saved.

- NCEP and CPC are the files above, with yxt the order of
  `terra::as.array()`.
- Wind: NCEP `uwnd.sig995.2023.nc`, the first 400 steps, which has
  more noise than temperatures.
- Rain: CPC `precip.2023.nc`, the first 60 days, mostly zero on land
  and missing at sea.

| Data | Mode | Before | After | Saved | Save ms | Load ms | ms/MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| NCEP txy | balanced | 10.29 | 8.75 | 15% | 102 → 103 | 14 → 14 | 1 |
| NCEP txy | compact | 10.05 | 8.75 | 13% | 209 → 211 | 12 → 14 | 5 |
| NCEP yxt | balanced | 10.82 | 9.46 | 13% | 113 → 116 | 14 → 14 | 5 |
| NCEP yxt | compact | 10.82 | 9.46 | 13% | 210 → 213 | 14 → 14 | 5 |
| CPC txy | balanced | 5.79 | 5.62 | 3% | 238 → 237 | 24 → 26 | 4 |
| CPC yxt | balanced | 6.78 | 6.56 | 3% | 294 → 290 | 41 → 42 | < 0 |
| CPC land days | balanced | 23.58 | 22.14 | 6% | 32 → 33 | 9.5 → 10 | 3 |
| CPC land days | compact | 23.54 | 22.14 | 6% | 167 → 169 | 9.6 → 10 | 4 |
| Wind txy | balanced | 16.32 | 15.62 | 4% | 97 → 111 | 24 → 21 | 33 |
| Wind yxt | balanced | 15.83 | 15.58 | 2% | 94 → 106 | 25 → 22 | 75 |
| Rain txy | balanced | 5.05 | 4.81 | 5% | 430 → 431 | 37 → 45 | 21 |
| Rain txy | compact | 4.70 | 4.61 | 2% | 572 → 579 | 48 → 46 | 28 |
| Rain yxt | balanced | 5.35 | 5.14 | 4% | 337 → 331 | 45 → 53 | 6 |
| `elev_vinschgau.tif` | balanced | 11.22 | 11.12 | 1% | 2.8 → 2.8 | 0.1 → 0.2 | |

CPC txy and yxt saved the same in compact mode. NCEP xyt, wind xyt,
the land cells of CPC, whose stride is longer than a block, and
`sent2_L2A_2024-08-24.tif` came out byte for byte the same in both
modes, in the same time, as did rain xyt in compact mode. A few blocks
of CPC xyt and of rain xyt in balanced mode took a stride, and the
files came out 0.02% and 0.04% smaller. In compact mode, palette
blocks keep most of the wind, and keys most of the rain.

Wind and rain cost more time per MiB than the 20 ms budget of #299.
On wind txy, 62 of the 131 blocks became stride blocks where main
wrote them with Zstandard alone; writing took 14 ms longer and reading
2 ms less.

Encoding every stride saved 5.7% more on NCEP points, 9.12 bits
instead of 9.67, from the stride of a time step, which the sample
missed. It saved 0.5% more on NCEP txy and at most 0.05% on the others.
At 9efb07f, where `RWS_FLOAT32_STRIDES=1` did this in compact mode too,
it wrote NCEP xyt 13% slower and CPC xyt 9% slower there for nothing,
so compact mode samples as balanced mode does. A prototype that encoded
the sampled stride as well as the differences came to the same sizes
on the ten arrays it was run on, and wrote them up to 29% slower.

The sample counts bits, which follow how large the differences are,
while Zstandard gains from how few distinct values they take. On these
grids the two agreed, but not on synthetic arrays of linear steps plus
uniform noise, where a smaller step means fewer bits and no less noise.
On an 8 × 8 × 400 grid with steps of 0.03 and 0.40 along the later
dimensions, the sample took the stride of 8, and encoding every
stride took that of 64 and came out about 10% smaller. In a fuzz of 300
such arrays of 2 to 4 dimensions, with missing and other special
values, 10 of the 600 writes in both modes came out larger than without
strides, by up to 16%. Before the fallback for the reserved code, 24
did, by up to 65%.

On data that is not a float32 array, nothing changes: in balanced and
compact modes, strides share the matrix layouts' lookup of `dim`. The
inputs of `tools/encodings.R`, `ggplot2::diamonds`,
`nycflights13::weather`, a linear model on the diamonds, `volcano` and a
matrix of uniform doubles came out byte for byte the same in both
modes.

### Not kept

These were measured with a program outside the package. Where float32
blocks won every block, it came to the sizes above within 0.01 bits.

- The 2-D Lorenzo predictor, the key before plus the key a stride
  back less the key a stride before that, saved 1% to 3% more than the
  stride alone on smooth temperatures: CPC txy 5.47 bits against
  5.62, CPC land days 21.59 against 22.14, NCEP xyt 9.01 against 9.09.
  It did worse on NCEP yxt, 9.76 against 9.45, and on rain, and took
  twice the bits of the stride on wind: 31.11 against 15.91 on wind
  txy. The 3-D Lorenzo predictor did no better than the 2-D one on any
  array.
- Reaching into the previous block for neighbours saved at most 1.7%
  more, except 3% on the land cells of CPC, whose stride is longer than
  a block. Blocks would then depend on each other.
- Picking among strides and Lorenzo predictors by the bits of their
  differences chose the Lorenzo predictor on NCEP yxt, where the
  stride was 3% smaller. Bits approximate what Zstandard makes of four
  byte planes only roughly.

## Floats nearest to decimals

Many float32 files hold measurements that were kept to a decimal place
before they were stored: NCEP's temperatures are tenths of a kelvin. A
tenth is not a float, so the file has the float nearest each, and the
keys of neighbouring values differ by amounts that look like noise.
283.1 and 283.2 are 3,277 floats apart, 283.2 and 283.3 are 3,276. A
float32 block can store the whole numbers instead (method 3, #776):
element i is the float nearest `(k[i] - offset) / 10^places`, for a
whole number `k[i]` and an offset that holds over a run of elements.
Streams with such a block set bit 63, which requires bit 19. Set
`RWS_FLOAT32_LATTICE=0` to disable the trial, which balanced and compact
modes run on every block that is float32.

### Layout

After the method byte and the special double come

- the places, one byte, from 1 to 9;
- the number of strides, one byte, from 0 to 3, and four bytes for each.
  They ascend, from 1 to one less than the number of elements, and a
  single stride is not 1;
- the number of runs, one byte, at least 1, and for each run four bytes
  for its length, at least 1, and eight for its offset, a double that is
  zero or from 2^-32 to 1 in size. The lengths add up to the block;
- the frames of the four byte planes of the codes.

A code is the zigzag difference of `k` from its prediction, modulo
2^32. The prediction is the Lorenzo predictor over the strides: the sum
of `k` a stride back, less `k` at each sum of two strides, plus `k` at
the sum of all three. An element takes as many of the strides, from the
first, as have a sum no more than its index, and with none it takes the
`k` before it, which is zero ahead of the first element. So no strides
give the differences from the element before, one stride gives those
from a stride back, and 1 with the distances between neighbours along
the dimensions of an array predicts an element from the other corners
of the cell that it closes. The reserved code stands for the special
double, and repeats the `k` before it.

The reader subtracts the offset from `k` as doubles, divides by the
power of ten and converts the quotient to float: three IEEE operations,
with nothing from libm, so every reader that divides exactly
([grid.md](grid.md)) computes the same floats, and others refuse the
block. The limits on the places and the offset keep each result zero or
a normal float, which flushing subnormals to zero does not change.
`tools/test-fast-math.sh` reads such a block in a build with
reciprocal math, which fails to load before it could give other bits.
With 1 first among the strides, an element is the one before plus a
step, and the step depends only on steps a stride or more back. The
reader finds the steps first and adds them up after, which leaves one
addition between an element and the next.

### What the writer does

The trial reads the block and, for the strides, the `dim` of the array
it is in. It keeps nothing between blocks, so a block that is not
written this way leaves nothing behind.

1. Thirty-two elements are tried at each number of places, from 1, and
   the first at which all are within 1/16 of whole numbers is taken.
   The lattice must be coarser than the floats: at an element where
   fewer than four floats lie between two whole numbers, the trial
   ends. That holds tenths to floats below 262,144 and hundredths to
   those below 32,768, keeps every `k` under 2^22 in size, and leaves
   out infinities and NaN.
2. One pass rounds each element to its `k` and works out which offsets
   would leave its float the nearest one: an interval around the
   difference of `k` from the scaled element. A run goes on while the
   intervals of its elements meet. Its offset is zero if that is among
   them, and otherwise the one with the fewest binary places, up to 32.
   A block has at most 255 runs.
3. Every element is then computed as a reader would, and compared. If
   the pass or the comparison fails, the next number of places that the
   sample allows is tried, once: tenths with the odd hundredth among
   them are hundredths.
4. The strides are chosen as [above](#differences-along-a-later-dimension),
   by the bits of the codes at every 16th element, among each distance
   alone, 1 with each distance, and 1 with each pair of the first three
   distances.
5. The lattice is encoded first, and the differences and strides of the
   other methods after it, each frame stopping once it passes the best
   size so far. A block is never larger than without the trial.

A column of a table is coded from its contexts instead, if that saves a
margin on its blocks (`margin_for()` in `src/rws-contexts.c`). A lattice
makes the blocks smaller, and a coding that is smaller still, but no
longer by the margin, lost to them: `survey::apipop` came out 547 bytes
larger than main in compact mode, and 7 of 15 synthetic tables of
hundredths did. So while a column's blocks are measured against its
coding, the other float32 methods are encoded as if there were no
lattice, what the lattice takes off them is counted, and the margin is
that of the blocks without it (`margin_over()`). The coding still has
to be smaller than the blocks with the lattice. The other methods are
then not cut short by the lattice's size, which is the time that a
build without lattices takes for them.

Negative zero, infinities, NaN other than the special double and
subnormals have no `k`, and a block with one is written as before. So
is a block with more runs than 255 and one whose elements are not
floats. A float32 block has at least 512 elements, as before, so
shorter vectors do not change either.

### The three steps of #776

The issue asked which of three steps is worth its machinery. Bytes of
NCEP yxt, the first 400 steps, in balanced mode, which compact mode
matches, from builds of this change with parts turned off:

| Step | Bytes | Saved |
| --- | ---: | ---: |
| main | 4,970,303 | |
| (a) whole numbers, differences from the element before | 4,769,438 | 4.0% |
| (a) with one stride | 4,648,207 | 6.5% |
| (a) with the Lorenzo predictor | 4,582,522 | 7.8% |
| (b) offsets over runs, differences from the element before | 3,743,256 | 24.7% |
| (b) with one stride | 3,009,956 | 39.4% |
| (c) offsets and the Lorenzo predictor | 2,611,719 | 47.5% |

Without offsets, 22 of the 129 blocks qualify. A time step holds either
the floats nearest tenths or the floats nearest numbers 2^-12 of a
tenth short of them, 957 and 503 of the year's 1,460 steps, and the
first 400 steps make 174 runs of the two. Step (a)
adds a byte to the header and the pass that rounds and checks. Step (b)
adds the runs, twelve bytes each, and the intervals that find them.
Step (c) adds up to three strides to the header and seven loads to a
prediction. The Lorenzo predictor did little on the keys of the floats
([above](#not-kept)): on whole numbers it has no noise from the floats
to add up.

### Measurements

Bits per value of the NCEP file, written to memory by main at 16b6668
and by 0d84325 on an Apple M4 Pro with R 4.6.1. Times are the fastest
of 9 runs of `tools/compare-builds.R`, with both builds in one process.
The last column is the extra time to save and load once, per MiB saved.
Every array came back bit for bit. The arrays are the first 400 steps
[as above](#measurements), `vector` is xyt without its `dim`, and
`year` is all 1,460 steps.

| Data | Mode | Before | After | Saved | Save ms | Load ms | ms/MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| NCEP xyt | balanced | 9.09 | 4.91 | 46% | 108 → 116 | 13.5 → 9.0 | 4 |
| NCEP xyt | compact | 9.09 | 4.91 | 46% | 261 → 263 | 13.5 → 8.8 | 0 |
| NCEP yxt | balanced | 9.46 | 4.97 | 47% | 113 → 120 | 10.4 → 8.6 | 3 |
| NCEP yxt | compact | 9.46 | 4.97 | 47% | 191 → 190 | 10.5 → 8.3 | < 0 |
| NCEP txy | balanced | 8.75 | 8.75 | 0% | 101 → 103 | 9.9 → 10.0 | |
| NCEP txy | compact | 8.75 | 8.75 | 0% | 190 → 196 | 10.1 → 10.3 | |
| NCEP points | balanced | 9.53 | 5.32 | 44% | 3.0 → 3.4 | 0.4 → 0.2 | 6 |
| NCEP points | compact | 9.53 | 5.32 | 44% | 7.2 → 7.4 | 0.4 → 0.2 | 3 |
| NCEP vector | balanced | 9.09 | 5.60 | 38% | 110 → 115 | 14.0 → 8.6 | 3 |
| NCEP vector | compact | 9.09 | 5.60 | 38% | 267 → 267 | 14.0 → 8.6 | < 0 |
| NCEP year | balanced | 9.06 | 4.94 | 45% | 401 → 432 | 51 → 33 | 4 |
| NCEP year | compact | 9.06 | 4.94 | 45% | 962 → 973 | 49 → 33 | 1 |

With time first nothing is written this way. Every element passes at
one place, but the offset then changes between neighbours, and a block
has thousands of runs. Its trial ends at the 255th, twice, which is the
2% to 3% that txy takes longer to write. A period of offsets, one for
each place along the first dimension, would cover it; the year has 601
runs along time, so that needs more than a byte of them and was not
built.

On the Windows machine (R 4.6.1, gcc 14.2 of Rtools45, x86-64) the same
build wrote the same bytes for NCEP yxt, in 148 → 161 ms balanced and
248 → 247 ms compact, and read them in 16.2 → 17.4 ms, where the Mac
reads them faster than before. That is 6 ms for each MiB saved in
balanced mode. Why reading costs more there was not looked into.

The scorecard of `tools/codec-scorecard.md`, for this switch alone over
the 29 workspaces of `tools/workspaces.R`, five runs:

| Mode | Smaller | Larger | Saved | ms/MiB | Save p95 | Load | Result |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| balanced | 1 | 0 | 1.43% | −0.5 | 0.62% | −0.09% | pass |
| compact | 1 | 0 | 1.79% | 1.7 | 2.60% | −0.07% | pass |

The one workspace is air_temperature, 5,079,985 → 2,721,401 bytes in
both modes (46.4%), saved in 158 → 166 ms balanced and 306 → 305 ms
compact and loaded in 18.4 → 16.7 ms. The other 28 came out byte for
byte as main writes them. The controls, the defaults against
themselves, had a save p95 of 1.8% and 1.5%.

Other float32 data on this Mac:

- terra's `elev_vinschgau.tif`, `sent2_L2A_2024-08-24.tif` and
  `test.grd` are floats and not decimals, and came out byte for byte
  the same. So did NCEP in degrees Celsius, whose doubles are no longer
  floats.
- Of the 862 data sets that the packages installed here have, written
  by main and by this build in both modes, four come out smaller and
  none larger: `micsr::cigmales` (53,952 → 43,990 bytes balanced,
  37,949 → 33,945 compact), `mlogit::RiskyTransport` (40,139 → 34,427
  balanced), `survey::apipop` (220,516 → 215,358 balanced) and
  `mlogit::JapaneseFDI` (99,335 → 97,113 balanced, 85,756 → 85,305
  compact). They have columns of at least 512 floats nearest decimals:
  prices to three places, ratings in fifths, averages to hundredths.
  In all: 73,550,392 → 73,527,338 bytes balanced and 62,654,896 →
  62,650,441 compact, and every one comes back as it was.

A block that passes the sample and is not on a lattice costs the pass
that finds that out, up to twice. On four million synthetic floats,
those nearest tenths with 1% replaced by uniform draws took 90 → 95 ms
to write in balanced mode and 175 → 179 ms in compact mode, and tenths
whose offset changes every 50 elements took 121 → 125 and 174 → 179 ms.
Thirds and normal draws fail the sample, in the same time as before.
Tenths with no pattern to them at all, uniform over 0 to 99.9, came out
34% smaller in balanced mode and 8% in compact mode.

In a fuzz of 400 arrays of one to four dimensions, with one to five
places, offsets, missing and other special values, elements off the
lattice and floats too coarse for one, 367 of the 800 writes in both
modes came out smaller, none larger, and all came back bit for bit.
With the switch off, all 800 were the bytes that main writes. Steady
steps of tenths are near ties, a few bytes either way: of 6,000 such
writes none came out larger, once the frames of the differences had
room past the lattice's size to end in.

What is still one file's worth of evidence is the offsets. To measure
next: CPC's `tmax.2023.nc` and `precip.2023.nc` and NCEP's
`uwnd.sig995.2023.nc`, which the tables above used and which are no
longer on this Mac; a NOAA OISST or GPCP file; a Daymet or PRISM tile;
and Stata files with `float` variables, such as `nhanes2.dta` and
`nlsw88.dta` of Stata's manuals.

### Not built

- An adaptive coder for the codes, and a predictor fitted to the block,
  which #776 left out.
- Offsets that repeat with a period, for arrays with time first (above).
- More than two passes. A third would find thousandths that a sample of
  tenths and one of hundredths both missed.
- Scales other than powers of ten. Floats nearest multiples of 1/3 or
  of 0.25 are either not a lattice here or already short patterns.
