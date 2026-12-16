# Bit shuffling in compact mode

**Keep the existing numeric encodings.** Of 42 inputs in
[#274](https://github.com/kevinushey/rws/issues/274), three synthetic
vectors got smaller. Just one met our budget of 20 ms of extra round-trip
time per MiB saved. None of the measured datasets benefited, even with
a full search. We would need to support a new decoding method indefinitely.

## What competes with a bit shuffle?

A byte can mix a predictable high bit and seven bits of noise. Moving
each bit position into its own plane lets Zstandard see the predictable
bits together. This can beat a single byte-shuffled frame. But compact
mode already tries separate frames for the byte planes, packing and
other numeric encodings. On the example from the issue, the separate
byte frames win. On odd-width integers, packing usually needs just the
bits that vary, with no frame overhead.

Here are complete stream sizes in bytes at `7976eae`. Raw, byte and bit
use one level 1 Zstandard frame per eligible numeric block. The next
column gives each bit plane its own frame at the same level. The last
column is the current compact winner. All the forced layouts keep plain
storage if a frame would make the block larger.

| Input | Raw | Byte | Bit | Frame per bit | Current |
| --- | ---: | ---: | ---: | ---: | ---: |
| Single precision as doubles, #274 | 150,167 | 117,759 | 118,414 | 121,821 | 112,847 |
| Random normals | 251,254 | 237,526 | 237,186 | 240,344 | 231,313 |
| Uniform doubles from 1 to 1.25 | 188,206 | 144,617 | 131,252 | 132,041 | 133,317 |
| Sensor walk rounded to .001 | 63,914 | 186,449 | 191,165 | 190,822 | 28,732 |
| Same, one value in 64 off grid | 65,892 | 186,553 | 191,165 | 190,822 | 57,155 |
| 9-bit integers | 101,334 | 81,141 | 73,878 | 74,296 | 73,768 |
| Two integer fields, 512 values each | 179,410 | 160,439 | 148,468 | 148,221 | 156,947 |
| Flight model residuals | 2,519,449 | 2,391,014 | 2,410,625 | 2,478,901 | 2,325,238 |
| Weather humidity | 68,672 | 128,468 | 159,720 | 172,471 | 45,752 |

For the two integer fields we stored `a * 65536 + b` with independent
uniform draws from 0–511 and 1–512. Packing the entire range leaves a
gap between the two fields. A bit shuffle gathers those constant bits
together. None of the 11 contiguous widths from 9 to 29 in steps of two
benefited. Neither did normals rounded to 7 through 20 binary places,
the volcano matrix, diamond weights, departure delays or fitted values.

## Cost of searching

The full search adds both bit layouts after the ordinary whole-block
trials. They compete on size including the block header and can still
lose to subdivision. Sampling tries a single frame on 2 KiB from the
start of each quarter of the block. It skips the trial unless the
fraction of bytes remaining beats the current winner's. Blocks below
32 KiB bypass the sample. The cheaper variant tries just one frame
after the same sample.

| Input | Search | Bytes | Save ms | Load ms | Round trip ms | Extra ms/MiB saved |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Integer fields | Current | 156,947 | 1.690 | 0.142 | 1.831 | |
| | Full | 148,221 | 1.917 | 0.098 | 2.014 | 21.9 |
| | Sample | 148,221 | 1.870 | 0.098 | 1.971 | 16.7 |
| | Sample, one frame | 148,468 | 1.820 | 0.080 | 1.899 | 8.4 |
| Uniform 1 to 1.25 | Current | 133,317 | 0.676 | 0.086 | 0.758 | |
| | Sample, one frame | 131,252 | 0.772 | 0.093 | 0.868 | 55.7 |
| Uniform 1 to 1.5 | Current | 131,430 | 0.917 | 0.062 | 0.977 | |
| | Full | 131,204 | 1.070 | 0.101 | 1.171 | 900 |
| Flights table | Current | 2,241,787 | 426.6 | 36.0 | 462.5 | |
| | Full | 2,241,787 | 463.2 | 35.8 | 499.0 | |
| | Sample | 2,241,787 | 428.2 | 35.9 | 465.5 | |

The sample skipped 209 of 212 probes. It missed the 226-byte gain on
uniform doubles from 1 to 1.5. The only extra full trial it requested
outside the two larger wins was one of 142 probes on flights. Sampling
cut the observed round-trip penalty there from 37 to 3 ms. A difference
of a few ms on that table can be run-to-run noise.

Measurements used R 4.6.1 on macOS arm64 with Apple clang 21 and the
bundled Zstandard. Each timing column is a separate median of nine
in-memory runs, shuffling the order within each round after warmup.
The round trip times serialization followed by reading that stream,
including both transposes. Divide the difference of round-trip medians
by the MiB saved. Data generation and checks are outside the timers.
All 42 baseline streams matched an unpatched build byte for byte.

## Scratch space and exactness

The writer reuses two 256 KiB packing buffers for byte and bit planes
and writes the frame into an existing candidate buffer. The reader
reuses the 256 KiB code buffer alongside the ordinary filter workspace.
There is no new block allocation. The last zero to seven elements of
each byte plane stay in byte order at its end, with no padding.

The tests compare each bit to an independent R transpose and check
round trips by bytes for every tail length, including negative zero,
missing values, infinities and distinct NaNs. The full and sampled
searches must actually select the experimental method on the integer
fields. Fast and balanced mode must write their usual streams.

## Reproduce

Use this commit in a fresh temporary directory. The patch targets the
source at `7976eae` and only the benchmark build needs it. Its codec 10
and feature bit 34 are private to the experiment and overlap with those
in the entropy experiment. Never combine the two patches or keep
experimental streams as workspace files. The installed package and
format are unchanged.

These commands use R 4.6.1 with Zstandard support, bench 1.1.4,
nycflights13 1.0.2 and ggplot2 4.0.5. Run from the repository root.

```sh
set -e
tmp=$(mktemp -d)
git archive HEAD | tar -x -C "$tmp"
cd "$tmp"
git apply tools/bit-shuffle/hooks.patch
mkdir lib
export R_LIBS="$tmp/lib"
R CMD INSTALL -l "$R_LIBS" .
Rscript --vanilla tools/bit-shuffle/test.R
Rscript --vanilla tools/bit-shuffle/bench.R > timings.csv 2> trace.txt
```

In `timings.csv`, `off` is current compact. The forced layouts are
`raw`, `byte`, `bit` and `planes`. They replace the ordinary search on
nonconstant numeric blocks of at least 4 KiB. The extra candidates run
under `full`, `sample` and `one`. A separate untimed run logs sample
decisions to `trace.txt` for comparison. To summarize the CSV in R,

```r
d <- read.csv("timings.csv")
d$total_ms <- d$save_ms + d$load_ms
aggregate(cbind(bytes, save_ms, load_ms, total_ms) ~ input + mode, d, median)
```
