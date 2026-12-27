# Bins have to save a quarter of a bit per element

Compact mode can write the codes of a packed block in bins, as
[Pcodec](https://arxiv.org/abs/2502.06112) does: each code as one of up
to 256 ranges, which a tabled asymmetric numeral system codes in four
interleaved lanes, and its distance from the lowest code of that range
in whole bits. The codes are the ones that packing plans, so decimals,
grids, missing integers and up to three special doubles keep their
meaning, and the block header keeps its packing. The bins can also be
of the differences between successive codes. `src/rws-bins.c` has the
layout.

The writer looks at 512 codes of every block of at least 4 KiB that has
a packing plan. If they could come under the block's best encoding so
far, it sorts 4,096 of them, cuts them into up to 127 ranges of about as
many each, and joins neighbours wherever one bin costs fewer bits than
two. That gives the size to within about 1% before anything is coded.
Differences are sampled as well only where neighbours are at least half
a bit closer to each other than codes half a block apart.

Bins come after every other trial on the block and have to save a
quarter of a bit per element over the best of them. An entropy coder
reads every element one at a time, whatever it saves, and several
encodings read far faster on blocks that they fit. One million logicals
with 1% `TRUE` take 12,791 bytes and 0.3 ms to read. In bins they take
about 2 kB less, and about 3 ms.

## Single vectors

These are the inputs of [the earlier trial](entropy/README.md) of an
entropy coder, which coded the high bits of each code with rANS and
kept the low bits as they were. Bytes are of the whole serialized
object in compact mode, with `RWS_BINS=0` and with the default. Times
are the fastest of seven writes and reads in ms.

| Input | Bytes off → on | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: |
| 1% TRUE | 12,791 → 12,791 | 0 | 6.8 → 6.8 | same file |
| Five skewed integers | 282,461 → 265,371 | 6.1% | 27.0 → 30.2 | 1.4 → 2.1 |
| Geometric counts, p = 0.01 | 1,075,588 → 1,017,329 | 5.4% | 28.3 → 32.6 | 2.6 → 3.0 |
| Poisson counts, mean 1,000 | 956,234 → 888,543 | 7.1% | 33.0 → 37.4 | 2.2 → 3.0 |
| Departure delays | 285,049 → 244,305 | 14.3% | 18.7 → 20.4 | 0.9 → 1.2 |
| Air time | 388,151 → 343,868 | 11.4% | 19.0 → 20.8 | 1.1 → 1.2 |
| Positive steps | 251,736 → 172,509 | 31.5% | 22.2 → 26.4 | 2.1 → 3.2 |
| Walk with 90% zero steps | 130,293 → 84,147 | 35.4% | 24.4 → 28.9 | 1.5 → 3.0 |
| Key and noisy linear response | 1,194,595 → 1,171,416 | 1.9% | 47.9 → 53.0 | 2.2 → 3.1 |
| Uniform logicals | 125,154 → 125,154 | 0 | 18.8 → 19.4 | same file |
| Minute of departure | 194,888 → 194,888 | 0 | 15.8 → 16.0 | same file |
| Runs of 1,024 equal integers | 577 → 577 | 0 | 7.4 → 7.4 | same file |
| Entire flights table | 1,513,720 → 1,514,650 | −0.06% | 583 → 590 | 176 → 166 |

The synthetic vectors have a million elements. A block that bins
decline costs the glance at 512 codes, and for doubles the codes
themselves: up to 3% of the time to save a vector of nothing else.

The table grows by 930 bytes. With bins off, departure times are coded
from their contexts in 97,790 bytes. Their blocks take 121,755 bytes on
their own and 103,384 in bins, which is within the margin that a coded
column has to save on its blocks, so the blocks are kept. They are also
quicker to read.

## Workspaces

`tools/compare-builds.R` alternated this writer with that of `40fd191`
in one process, five runs per workspace, in compact mode. Of the 29
workspaces of `tools/workspaces.R`, 24 could be built where this was
measured: `air_temperature`, `single_cell`, `health_records` and
`commutes` need downloads and `rna_seq` a package that were out of
reach.

| | `40fd191` | With bins |
| --- | ---: | ---: |
| Bytes, 24 workspaces | 93,155,545 | 92,673,868 |
| Save, ms | 13,117 | 13,204 |
| Load, ms | 2,313 | 2,295 |

Bins save 481,677 bytes, 0.52% of the total, for 0.7% more time to save.
Loads take about as long: bins read more slowly than the blocks they
replace and faster than the coded columns they replace. Against the
limits of the [scorecard](codec-scorecard.md) for compact mode, on
these workspaces and this machine:

| Test | Limit | Bins |
| --- | ---: | ---: |
| Net saving | 0.1% of the total, or 2% and 32 KiB of one workspace | 0.52%; 8.9% and 139 KiB of `census_income` |
| Extra save and load time per MiB saved | 250 ms | 151 ms |
| Save time, 95th percentile where under 1% is saved | +5% | +3.8% |
| Load time, all workspaces | +25% | −0.8% |

The scorecard itself saves and loads files with one switch at a time
set to zero (`tools/measure-codecs.R`), which was not run. Three runs of
an earlier state of the writer on 20 workspaces gave 345 ms per MiB:
the times of single workspaces differ by several percent from run to
run, and the saving is small, so treat the cost as near the limit.

The workspaces that change by 0.5% or more:

| Workspace | Bytes before → after | Saved |
| --- | ---: | ---: |
| `census_income` | 1,608,632 → 1,465,720 | 8.9% |
| `covid` | 2,844,739 → 2,745,322 | 3.5% |
| `email_network` | 1,069,201 → 1,041,513 | 2.6% |
| `transit_ridership` | 296,694 → 290,901 | 2.0% |
| `health_survey` | 2,424,234 → 2,393,709 | 1.3% |
| `stock_returns` | 5,227,109 → 5,170,698 | 1.1% |
| `flight_tables` | 2,103,951 → 2,089,797 | 0.7% |
| `exchange_rates` | 254,213 → 252,726 | 0.6% |
| `digits` | 6,112,617 → 6,077,793 | 0.6% |
| `baseball` | 2,448,700 → 2,435,271 | 0.5% |
| `shakespeare` | 7,019,181 → 6,981,682 | 0.5% |

`flights` and `flight_models` grow by 930 bytes each, for the departure
times above. `microarray`, `portfolio` and `livestock` do not change.
The writer put 377 blocks in bins, 6.1 MB of what it wrote, and declined
1,174. Every workspace read back identical, except for an igraph object
of `email_network` that does not with either writer under the igraph
that was installed.

## What was left out

- **Counting every code.** Bins and weights taken from all the codes of
  a block, rather than from 4,096 of them, came to 0.2% to 0.9% less on
  seven synthetic blocks and took two to three times as long to write.
  A sample of 1,024 came to between 0.4% less and 2.6% more.
- **Bins in the index of a row dictionary.** No size in
  `tools/encodings.R` or the examples here changed with them, and the
  index keeps the searches that `tools/matrix-rows.md` settled on.
- **Residuals of the predictors.** Only blocks with a packing plan are
  tried, and differences of their codes. The earlier trial also coded
  the residuals of column predictions, which stay in Zstandard frames.
- **A smaller table.** Tables of 1,024, 2,048 and 4,096 states read at
  the same speed and differed by under 0.1% in size. A full block gets
  4,096 and a block of fewer than 4,096 codes 1,024.
- **A reader that checks four numbers at once.** One load for the four
  lanes and no check for each number read 7% slower than checking each.

Reading a full block of 65,536 integers in bins took 133 µs in a
harness, against about 240 µs to write it and 3 to 5 µs to decline it.

## What a reader needs

Feature bit 62, of the 64 that the bitmap holds in 8 bytes: one is
left. A reader builds a table of at most 4,096 entries of 8 bytes on
its stack and reads the bins from the work area that every block uses,
so it keeps no more memory than before. The writer keeps 659 KiB more
from its first trial on. `tests/suite/test-bins.R` has the rejection
tests, `tests/fixtures/v1/bins.rws` the format fixture, and the fuzzer's
mutator rewrites the bytes of a block in bins where they are.

## Reproduce

Measured with R 4.3.3 on an Intel Xeon virtual machine with Ubuntu
24.04, gcc 13 and `-O2`, not on the machine of the other notes. Install
the writer and its base in two libraries, as
[Compare two builds](../vignettes/development.Rmd) has it, and run

```sh
Rscript tools/compare-builds.R --modes=compact --runs=5 ../lib-base ../lib-change
```

The rows of `vignettes/encodings.csv` and the benchmark article were
not measured again: `tools/encodings.R` has two cases for bins, heights
around their average and a reading that drifts by small steps, which
came to 9.2% and 22.8% less here.
