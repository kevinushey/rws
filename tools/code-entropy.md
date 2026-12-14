# Entropy coding of packed values

For [#205](https://github.com/kevinushey/rws/issues/205), compact mode
tries a byte-oriented range asymmetric numeral systems (rANS) coder
on blocks of at least 4 KiB whose ordinary packing uses one to eight
bits. The new block must beat the smallest other encoding of the same
block by at least 3%, including the headers. The writer can compare
smaller blocks separately. Set `RWS_ENTROPY=0` to disable the trial.

A prototype with the bundled Zstandard library's FSE functions saved
about 40% for a 1% logical vector. Those functions are private to the
library. Builds using an external Zstandard must work even when the
bundled sources are absent. The portable rANS coder in `rws-filter.c`
gives a similar result and works in both builds.

## Layout

Codec 4 requires version bit 20 and a packing filter. Its data follows
the existing stored-size field. It consists of one 16-bit frequency
for each possible code in order, four 32-bit rANS states and the bytes
for renormalization. Integers are little-endian. Frequencies sum to
4096. Each observed code has at least one slot. The writer starts all
states at 2^23 and works backwards through the codes. The reader goes
forwards and must finish at the starting states with no bytes left.

## Measurements

Install rws, bench, nycflights13 and ggplot2, then run
`Rscript --vanilla tools/code-entropy.R` from the repository root.
The script measures complete compact streams with the trial off and
on. These are median times in milliseconds for seven serializations and
unserializations in memory on macOS arm64, R 4.6.1, bundled Zstandard.
Each synthetic vector below holds a million values.

| Data | Bytes off → on | Save ms | Load ms |
|---|---:|---:|---:|
| Logical, 1% true | 17,641 → 10,647 | 10.13 → 12.96 | 0.36 → 1.10 |
| Logical, 5% true | 48,301 → 36,286 | 12.27 → 15.69 | 0.34 → 1.37 |
| Five skewed levels | 282,432 → 250,612 | 31.59 → 35.84 | 0.36 → 2.97 |
| Twenty skewed levels | 365,568 → 304,795 | 31.99 → 36.26 | 1.09 → 3.32 |
| Geometric counts | 406,600 → 369,466 | 29.19 → 33.29 | 0.93 → 3.09 |
| diamonds cut | 16,888 → 13,494 | 1.72 → 1.99 | 0.11 → 0.16 |
| Logical, 50% true | 125,125 → 125,125 | 17.84 → 19.49 | 0.17 → 0.17 |
| Runs of 1,024 integers | 2,209 → 2,209 | 11.92 → 13.79 | 0.18 → 0.19 |

Decoding spends more time on the skewed vectors. Even losing trials
can add save time. With a simple smallest-size rule the color and
minute controls saved under 1% while loading several times more slowly.
The 3% threshold left those streams unchanged.

Wider codes, including the flight delay example, keep their previous
encodings. The existing delta and prediction filters also keep their
own residual layouts. Writing simulated delta codes separately reduced
236,940 bytes to 171,996, and separate zigzag codes for the adjacent
and linear examples went from 118,831 to 80,855. These estimates omit
predictor headers and resets at block boundaries. The original series
and pairs of columns did not shrink.
