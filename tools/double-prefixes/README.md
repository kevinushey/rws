# Prefix dictionaries for doubles

**Keep the existing compact format.** The best practical split in
[#273](https://github.com/kevinushey/rws/issues/273) used 13 high bits.
It saved 0.86% on flight residuals and 0.33% on the analysis containing
the model. A wider split saved 7.19% on synthetic clusters but nothing
on actual road coordinates. These gains look too small or too specific
to justify another required reader feature.

## Measurements

The baseline is the complete compact stream at `7976eae`. The temporary
build ran with prefix search disabled and enabled in random order in
each of 13 rounds after warming up. Each load reads the just-written
stream. Times in milliseconds are separate medians. The final column
is the median change within each round for one save and one load. It
can differ from subtracting the separate medians.

| Input | Bytes off → sampled | Save ms | Load ms | Paired change ms |
| --- | ---: | ---: | ---: | ---: |
| Issue example | 203,217 → 202,417 | 0.47 → 0.57 | 0.055 → 0.040 | +0.082 |
| Four tight clusters | 194,535 → 181,485 | 0.65 → 0.73 | 0.098 → 0.036 | +0.023 |
| Flight residuals | 2,325,238 → 2,306,881 | 6.72 → 7.43 | 0.645 → 0.286 | +0.370 |
| Fitted delays | 2,313,300 → 2,306,195 | 8.28 → 9.05 | 0.798 → 0.390 | +0.251 |
| Coefficients of 4,096 models | 112,476 → 112,476 | 0.26 → 0.31 | 0.022 → 0.028 | +0.039 |
| Luxembourg road coordinates | 126,919 → 126,919 | 10.75 → 10.81 | 0.203 → 0.203 | +0.111 |
| Relative humidity | 45,752 → 45,752 | 1.04 → 1.05 | 0.011 → 0.010 | −0.025 |
| Random normals | 231,379 → 230,239 | 0.65 → 0.71 | 0.067 → 0.031 | +0.048 |
| 512 × 512 normal matrix | 1,850,703 → 1,844,130 | 5.05 → 5.68 | 0.528 → 0.224 | +0.334 |
| Scaled cross product | 1,839,862 → 1,839,862 | 5.35 → 5.66 | 0.532 → 0.532 | +0.323 |
| Repeated doubles | 67,907 → 67,907 | 1.38 → 1.43 | 0.021 → 0.023 | +0.002 |
| Rounded doubles | 40,217 → 40,217 | 1.41 → 1.42 | 0.038 → 0.039 | +0.009 |
| Flights, model matrix and fit | 12,223,636 → 12,189,050 | 762.05 → 765.60 | 56.63 → 56.83 | +11.69 |

The issue example has three 16-bit prefixes. Two-bit indices plus
48-bit suffixes alone would need 204,800 bytes. This split never wins.
Sampling picked 22 bits and predicted 1,152 exceptions. The block
had 1,999. Fixing the
prefix width at 19 saved 2,287 bytes instead of 800. Fixing it at 25
saved 13,981 bytes on the clusters. Neither helped the flight residuals.

A fixed 13-bit prefix with five-bit indices saved 19,946 bytes on
residuals for 0.079 ms extra, or 4.1 ms per MiB saved. It also saved
9,772 bytes on fitted values while making the round trip 0.17 ms
faster. On the combined flight analysis the same split saved 40,165
bytes for 1.28 ms extra. That is 33 ms per MiB against a 20 ms target,
but the middle half of paired changes ranged from −2.79 to +9.70 ms.
The timing is too noisy to settle the decision. The small space gain
and permanent decoder cost weigh more heavily. Reducing the sample
from 1,024 to 256 values cut savings on the analysis to 11,800 bytes.

## How the prototype works

The [whole-value dictionaries](../palette.md) from #97 and #240 need
repeated patterns. Here we use original double bits to find repeated
*high* bits even among distinct values. The temporary build tries this
after the other whole-block encodings in compact mode. It skips blocks
below 4,096 doubles or already stored in at most 32 bits per value.
Normal subdivision can still win.

The writer samples 1,024 evenly spaced patterns from a block of at most
32,768 doubles. One radix sort groups equal high bits for every split
from 12 to 32 bits. For each width it counts runs, ranks prefixes by
frequency and estimates the cost of one to six index bits. Index zero
escapes to a packed stream of rare prefixes. A pair of index and
verbatim low bits must fit in 57 bits for an unaligned 64-bit load.
The estimate includes two bytes for the widths, one 32-bit entry per
nonzero index, both bit streams rounded up to bytes and eight padding
bytes per stream. It extrapolates exception counts from the sample.

Only the best estimated candidate is encoded. It must actually beat the
usual result, including block framing. The reader looks up each prefix
or takes the next exception, then reattaches the original low bits.
Neither direction uses floating-point arithmetic. The writer reuses a
candidate output buffer. With Apple clang 21 at `-O2`, `-fstack-usage`
reported 10,992 bytes for the encoder and 384 bytes for the decoder
on arm64. No additional heap allocation is needed.

## Reproduce

Run from the repository root with R and package build tools. These
runs used R 4.6.1 on Apple silicon, bench 1.1.4, nycflights13 1.0.2
and terra 1.9.62. Apply the patch only to the temporary archive.
Method `0x62` and feature bit 33 are local placeholders. Discard the
temporary files after the experiment. The package excludes this
directory from builds.

```sh
set -eu
root=$PWD/tools/double-prefixes
scratch=$(mktemp -d)
mkdir "$scratch/src" "$scratch/lib"
git archive 7976eaeaa844825d8ba175e4385d33aa409f87aa | tar -xf - -C "$scratch/src"
(cd "$scratch/src" && patch -p1 < "$root/hooks.patch")
cp "$root/rws-prefixes.c" "$scratch/src/src/"
R CMD INSTALL -l "$scratch/lib" "$scratch/src"
cd "$scratch/src"
export R_LIBS="$scratch/lib"
Rscript --vanilla "$root/test.R"
Rscript --vanilla "$root/bench.R" > "$scratch/results.csv"
Rscript --vanilla -e '
  x <- read.csv(commandArgs(TRUE)[1])
  print(aggregate(cbind(save_ms, load_ms, paired_ms) ~ input + split + bytes + wins + widths, x, median))
' "$scratch/results.csv"
```

The CSV records the trial setting in `split`. Zero disables trials,
one tests all widths, two reduces the sample to 256 values and 12
through 32 fix a prefix width with the full sample. The `widths`
column shows winning prefix/index widths. The tests exercise short
tails, multiple blocks, signed zeros, infinities, missing values and
distinct NaN payloads. They check that other compression modes and
losing trials keep their original bytes and that the temporary reader
rejects inconsistent parameters.
