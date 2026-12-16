# Entropy coding of packed values and residuals

**Keep the current compact format.** In [#280](https://github.com/kevinushey/rws/issues/280)
we found good cases for an entropy coder, especially walks with a few
likely step sizes. The full flights table saved 1,354 bytes for 59 ms of
additional save time. Restricting trials to the winning filter saved no
bytes there. Even successful trials usually made loading slower. That
trade-off does not warrant a new reader requirement.

## Measurements

We first rebuilt [#218](https://github.com/kevinushey/rws/pull/218)
at `65db0fe` and ran its `tools/code-entropy.R`. One million logicals
with 1% TRUE went from 17,641 to 10,647 bytes. Load time rose from 0.42
to 1.30 ms. Departure delays stayed at 285,020 bytes. The narrow coder
only covered the one- to eight-bit codes from ordinary packing.

The following measurements use the same generator on `cbdcaf5` with the
experiment disabled and then enabled in compact mode. Each row includes
the complete serialized object. Times in ms are medians of seven rounds
after a warm-up, with the settings shuffled within each round. Each load
consumes the just-written stream. Both generation and the checks are
outside the timers. All enabled rows here use four interleaved states.

| Input | Bytes off → on | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: |
| 1% TRUE | 17,646 → 10,700 | 39.4% | 7.30 → 11.95 | 0.40 → 1.11 |
| Five skewed integers | 282,437 → 250,666 | 11.2% | 30.22 → 36.15 | 0.38 → 3.08 |
| Geometric counts, p = 0.01 | 1,075,575 → 1,013,430 | 5.8% | 22.98 → 27.53 | 2.08 → 3.64 |
| Departure delays | 285,025 → 251,541 | 11.7% | 15.97 → 17.97 | 0.84 → 1.44 |
| Positive steps | 251,712 → 172,318 | 31.5% | 20.63 → 26.12 | 1.92 → 2.88 |
| Walk with 90% zero steps | 153,489 → 81,177 | 47.1% | 17.12 → 26.01 | 1.83 → 2.20 |
| Key and noisy linear response | 1,194,571 → 1,156,900 | 3.2% | 28.50 → 34.94 | 1.47 → 1.78 |
| Uniform logicals | 125,130 → 125,130 | 0 | 15.87 → 18.82 | 0.17 → 0.17 |
| Runs of 1,024 equal integers | 2,214 → 2,214 | 0 | 8.44 → 17.82 | 0.20 → 0.20 |
| Short vector, 37 integers | 101 → 101 | 0 | 0.01 → 0.01 | <0.01 → <0.01 |
| Entire flights table | 2,241,787 → 2,240,433 | 0.06% | 417.88 → 476.83 | 36.59 → 35.16 |

The synthetic vectors have one million elements except for the pair of
524,288-element columns and the short control. On the wide geometric
counts, throughput in uncompressed MiB/s fell from 166 to 139 on save
and 1,834 to 1,048 on load. For positive steps it fell from 185 to 146
and 1,987 to 1,325. The departure delay column alone saves about 33 KiB,
but the whole table already has predictors that use earlier columns.

### Interleaving

The three trials use the same frequency model. Four states cost twelve
more bytes per block than one before rounding and renormalization.
Independent states reduce the time spent waiting for the previous
symbol's result.

| Input | Bytes with 1 / 2 / 4 states | Save ms | Load ms |
| --- | ---: | ---: | ---: |
| 1% TRUE | 10,529 / 10,586 / 10,700 | 14.78 / 12.76 / 11.95 | 3.71 / 1.95 / 1.11 |
| Geometric counts | 1,013,263 / 1,013,316 / 1,013,430 | 30.71 / 28.59 / 27.53 | 5.60 / 4.30 / 3.64 |
| Departure delays | 251,427 / 251,467 / 251,541 | 18.98 / 18.29 / 17.97 | 2.01 / 1.63 / 1.44 |
| Positive steps | 172,149 / 172,205 / 172,318 | 28.88 / 27.08 / 26.12 | 4.83 / 3.48 / 2.88 |
| Key and response | 1,156,817 / 1,156,847 / 1,156,900 | 39.08 / 36.23 / 34.94 | 3.01 / 2.16 / 1.78 |

### Cost of searching

The full search chose delta codes on both walks and column prediction
on the noisy linear pair. We also retained the ordinary winning filter
and tried entropy coding only on its codes, using four states. This
selects the arithmetic predictor on the walks and exposes its actual
residuals, including block resets.

| Input | Winner-only bytes | Save ms | Load ms |
| --- | ---: | ---: | ---: |
| Positive steps | 172,590 | 24.63 | 3.07 |
| Walk with 90% zero steps | 81,194 | 20.59 | 2.43 |
| Key and response | 1,156,900 | 32.35 | 1.78 |
| Departure delays | 285,025 | 17.21 | 0.83 |
| Geometric counts | 1,075,575 | 23.07 | 2.08 |
| Runs | 2,214 | 10.29 | 0.20 |
| Entire flights table | 2,241,787 | 428.55 | 36.41 |

Searching less preserved much of the benefit on the walks. It lost the
savings on the wide counts and delays. Long runs illustrate the risk of
a frequency model that ignores order. Zstandard already does well on
these, yet a losing entropy trial can double save time.

### Working memory

Each enabled writer reserves two 256 KiB candidate buffers and 256 KiB
for codes, plus bookkeeping and small stack tables. The reader reuses
its code buffer and adds a 4,096-entry decode table (24 KiB on the
stack). State storage is at most 16 bytes. The model resets each block.

Median peak RSS in MiB over three fresh R processes per cell includes R
and reading the input. Differences of a few MiB can reflect allocator
and startup variation. Treat the explicit scratch sizes as the better
guide to incremental memory.

| Input | Save off → four states | Load off → four states |
| --- | ---: | ---: |
| 1% TRUE | 75.5 → 75.0 | 70.7 → 70.6 |
| Five skewed integers | 83.2 → 83.2 | 71.5 → 70.9 |
| Geometric counts | 84.7 → 85.0 | 71.5 → 71.1 |
| Departure delays | 78.3 → 77.8 | 71.3 → 69.6 |
| Positive steps | 83.6 → 83.2 | 72.3 → 70.0 |
| Walk with 90% zero steps | 82.6 → 83.4 | 71.8 → 71.1 |
| Key and response | 87.9 → 87.7 | 71.5 → 71.7 |
| Entire flights table | 198.9 → 198.4 | 160.7 → 160.6 |

## Scope of the prototype

The temporary build tries rANS for streams of at least 1,024 codes,
one to 24 bits wide. A histogram estimates the cost of coding up to
eight high bits, with the remaining bits packed verbatim. It includes
the dense 16-bit frequency table, parameters, initial states and raw low
bits. Only the most promising split is encoded. Frequencies sum to
4,096. Ordinary packing keeps its base and special values. Delta blocks
keep their first value, minimum and flags. Arithmetic predictors retain
their headers and first residual, with subsequent codes biased by one
to give the exception marker code zero. Column exceptions stay verbatim.

The experiment considers ordinary packing, legal fixed-width deltas and
arithmetic residuals that improved their respective Zstandard trials.
Lookup, raw, derived and ordered frames are outside this search. An
entropy candidate must beat the usual unsplit winner by at least 3%
including headers and payload. Normal splitting can still win. These
are prototype choices, so the result applies to this search and model.

## Reproduce

Run from the repository root with R and the package build tools, plus
`bench`, `ggplot2` and `nycflights13`. The measurements above used an
Apple M4 Pro, R 4.6.1, bench 1.1.4, ggplot2 4.0.5 and nycflights13 1.0.2.
Only apply the patch to the temporary archive of the pinned revision.
Use self-generated benchmark inputs and discard all temporary output.
Codec 10 and feature bit 34 are local placeholders with no compatibility
guarantee. The package build excludes this directory.

```sh
set -eu
root=$PWD/tools/entropy
scratch=$(mktemp -d)
mkdir "$scratch/src" "$scratch/lib" "$scratch/inputs"
git archive cbdcaf51c6c900b3c8b7f46bbc590011c50d908e | tar -xf - -C "$scratch/src"
(cd "$scratch/src" && patch -p1 < "$root/hooks.patch")
cp "$root/rws-entropy.c" "$scratch/src/src/"
R CMD INSTALL -l "$scratch/lib" "$scratch/src"
cd "$scratch/src"
export R_LIBS="$scratch/lib"
Rscript --vanilla "$root/test.R"
Rscript --vanilla "$root/bench.R"
```

`test.R` checks the selected filters and state counts, wide remainders,
partial interleaving groups, exceptional doubles and missing integers.
It also exercises the restricted search, controls that should keep
their original bytes, and other compression modes.

For peak RSS, continue in the same shell. On macOS read the maximum
resident set size in bytes from `time -l`. Repeat three times and take
the median for each setting and operation.

```sh
Rscript --vanilla "$root/bench.R" "$scratch/inputs"
for name in sparse1 skew5 wide delays deltas predicted linear flights runs; do
  for k in 0 4; do
    for op in save load; do
      echo "$name $k $op"
      /usr/bin/time -l Rscript --vanilla "$root/peak.R" "$scratch/inputs/$name" "$k" "$op"
    done
  done
done
```
