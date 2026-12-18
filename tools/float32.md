# Doubles that are single-precision floats

Arrays read from netCDF files and rasters often hold doubles that are
exact float32 values. Their eight bytes shuffle badly: the float's 23
fraction bits sit five bits off the byte boundaries of the double, and
prediction does not apply because the values are neither whole numbers
nor decimals. Balanced and compact modes try storing such a block as
32-bit values instead (#380). Set `RWS_FLOAT32=0` to disable the trial.
Fast mode skips it. Only streams where it wins set feature bit 11.

## Layout

A block qualifies when every double in it is a float, except for one
other double pattern, most often `NA`, that may occur any number of
times. The writer skips blocks with a packing plan, as for ordered
doubles: whole numbers and decimals have better encodings.

Each float's 32-bit pattern becomes a key in the order of the values,
as for ordered doubles: positive patterns gain the sign bit and
negative ones are inverted. The code of each element is its key
(method 0) or the zigzag difference from the previous key (method 1),
the first from the key of +0.
The code `UINT32_MAX` stands for the one other double, whose eight bytes
the block stores, and leaves the previous key as it was. The float whose
key is `UINT32_MAX` can only be written as that double. The four bytes
of each code are planes, and each plane has its own Zstandard frame.

Filter tag 11 holds the method byte, the eight bytes of the double that
the reserved code stands for, and frames that decode to the four planes
in turn. Bit 11 and tag 11 were first the XOR encoding (#368), which
development builds always compressed with Zstandard. This filter is
stored, so the reader rejects those blocks as invalid rather than
misreading them.

Narrowing and widening use integer operations only, so neither the
rounding mode nor flushing subnormals to zero changes which doubles
qualify or what the reader restores. A check of all 2^32 float patterns
confirmed that every pattern round-trips, that widening matches the
processor's conversion for every pattern that is not NaN, and that a
double qualifies exactly when converting it to float and back gives its
bits.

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

## Not tried

Differences along a second dimension of an array with `dim`, such as
the previous row or the previous time step, which #380 suggests next.
