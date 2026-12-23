# Which compression trials earn their place?

The scorecard measures what each trial adds to the other defaults in its
mode. It covers the switches in [codecs.csv](../inst/codecs.csv). A switch
ignored by a mode or only available by opt-in has no score in that mode.
The uncompressed writer runs no trials.

## Criteria

- **Size.** Require a net saving across all workspaces and either 0.1%
  of their combined size or both 2% and 32 KiB on the same workspace.
  Count the complete file, including headers and any changes to later
  decisions. All percentages use the result with the switch off as
  their denominator.
- **Cost.** Sum the extra time for one save and one load across all
  workspaces, including losses and unchanged files. Divide by the net
  MiB saved. Negative means faster. With no net savings the size test
  fails and the cost is undefined.
- **Save.** Take the 95th percentile of the percentage increases in save
  time among workspaces saving less than 1%. Include files that grow.
  If every workspace saves at least 1%, this test does not apply.
- **Load.** Compare the total time to load every workspace once with
  the trial enabled to the total with it disabled.

A trial passes if it meets the size requirement and stays within every
applicable limit. Compare the measurements before rounding.

| Mode | Cost (ms/MiB) | Save p95 | Load |
|:-----|--------------:|---------:|-----:|
| Fast | 2 | 1% | 1% |
| Balanced | 25 | 3% | 5% |
| Compact | 250 | 5% | 25% |

The limits are proposals. The control compares the defaults with
themselves. If the control exceeds a limit, repeat the measurements
before attributing a similar difference to a codec. Small byte savings
also make the cost per MiB especially sensitive to timing noise.

## What a switch measures

A switch can include other trials that need it. Disabling payload reuse
also disables transposes. Disabling matrix row dictionaries includes
one-column dictionaries, their shared dictionaries and wide matrices.
Disabling prediction includes group lookup. Disabling float32 includes
its strides. Disabling derived columns includes missing terms, scattered
changes and context differences. Disabling contexts includes steps, differences
and column reordering. Disabling records includes adjacent columns.
These savings overlap and cannot be added.

The common block pipeline, local string dictionaries, the outlier plan
and subdivision have no independent switches. Comparing different modes
would change several decisions at once. See the
[encodings article](../vignettes/encodings.Rmd) for the inputs that
exercise individual methods.

The tests below measure the case for enabling a writer trial. A new
decoding rule also needs a review of its memory bounds, peak memory
measurements, round-trip and rejection tests, and format fixtures.
Disabling a writer trial does not remove the need to read existing files.

## Reproduce

Install the checkout before measuring. The runners check that the installed
package has the same catalogue as the checkout. Run from the repository root.

```sh
Rscript --vanilla tools/measure-codecs.R build/scorecard 5
Rscript --vanilla tools/score-codecs.R build/scorecard
```

The runner uses [the workspace definitions](workspaces.R) and their
usual download cache. Where needed it installs missing packages.
It warms up the workspace and brackets each round with two default
saves, reversing the order on alternate rounds. It checks the bindings
and compares R's serialization of each restored variable for the
default and each changed file on the first round. If a load or comparison
fails, the runner saves a `round-trip-*.rds` file in the output directory
(the repository root for the benchmark report). It includes the workspace, mode,
switch and round, the original bindings, the bytes written and, if the
load succeeded, the restored environment. References to the
workspace itself are mapped back to the original environment for this
comparison. Files identical to the default reuse its load time, since
the switch only affects the writer.

As in [compare-builds.R](compare-builds.R), take the fastest save
and load separately. Here the times include file I/O. A change in the
default bytes within a run, inconsistent sizes, a missing measurement
or a failed round trip stops the comparison. Use a fresh directory for
each build. To repeat a particular workspace on the same build, append
its name to the first command. To repeat only some modes, add
`--modes=fast,balanced`. Keep the run count consistent within each mode.

## Measurements before stable grouping was dropped

The tables below use the defaults at the time of the measurement,
including stable grouping in compact mode. Grouping has since been
[dropped from the format](columns.md#stable-grouping). A separate
five-round comparison on the same build and 29 workspaces reproduced the 792,840 bytes saved by grouping.
Disabling it made files 0.50% larger, cut save time by 18.35% and raised
load time by 1.61%, all relative to the previous compact defaults.
[Linear prediction](columns.md#costs-and-limits) stays enabled.

We measured the 29 [workspaces](workspaces.R) on 20 December 2026
with rws at `d380077`, R 4.6.1 and bundled Zstandard on an Apple M4 Pro. Each
workspace ran in a fresh R process. The first run timed five rounds
per setting. Running workspaces concurrently made even the two sets
of default saves differ at the 95th percentile by 13.66% in fast,
25.80% in balanced and 8.97% in compact.

The tables use the repeats for fast and balanced (nine rounds, two
workspaces at a time). For compact, the 14 workspaces where the two
default save times differed by more than 5% in either direction were
measured again for five rounds. The repeat replaced all trials on
each of those workspaces, independent of the results for any codec.
All comparisons passed the round-trip checks. These measurements
describe this build and machine. Treat results near a limit with care.

Of 56 trials, 45 passed the size test and 23 passed all four tests.
Three results illustrate why a failed trial deserves a closer look.

- Matrix row dictionaries saved 21.86% overall in balanced mode. They
  failed only on save overhead. On `transit_ridership`, saving took
  10.82 ms instead of 6.19 ms for exactly the same number of bytes.
  On `census_income`, it took 71.31 ms instead of 44.99 ms for less
  than 1% saved.
- Column contexts cut the compact `clinical_trial` file in half, but
  running the search across the corpus cost 1,060 ms per MiB saved
  and increased total load time by 54%.
- In fast mode, transposes passed at 0.99% save overhead and the
  payload reuse group missed at 1.46%. The control measured 0.90%
  against a 1% limit. Removing payload reuse would also remove
  transposes. Repeat this comparison before deciding on either.

The switch column omits `RWS_`. The example shows the workspace
with the highest percentage saving that meets both specialist thresholds,
or the largest percentage saving when none qualifies. The last column
names every criterion missed.

### Fast

3 of 3 meet the size criterion and 2 pass all four.

|Switch                |  Saved|Example                          | ms/MiB| Save p95|   Load|Result    |
|:---------------------|------:|:--------------------------------|------:|--------:|------:|:---------|
|Defaults vs. defaults |     0%|—                                |      —|    0.90%|  0.34%|Control   |
|`TRANSPOSE`           |  1.73%|microarray 25.65% (6,567,632 B)  |  -1.23|    0.99%| -0.11%|Pass      |
|`STRING_DELTAS`       | 0.686%|email_network 19.66% (339,729 B) |  -1.21|    0.46%|  0.43%|Pass      |
|`DEDUP_PAYLOADS`      |  5.09%|microarray 47.62% (17,306,451 B) |  -1.48|    1.46%| -0.11%|Fail save |

### Balanced

17 of 18 meet the size criterion and 9 pass all four.

|Switch                |   Saved|Example                               | ms/MiB| Save p95|   Load|Result    |
|:---------------------|-------:|:-------------------------------------|------:|--------:|------:|:---------|
|Defaults vs. defaults |      0%|—                                     |      —|    1.46%|  0.44%|Control   |
|`MATRIX_SELECTIONS`   |   7.31%|microarray 34.88% (6,639,428 B)       |  -7.80|    1.61%| -2.46%|Pass      |
|`DEDUP_PAYLOADS`      |   2.97%|microarray 34.64% (6,567,757 B)       |  -6.46|    1.09%| -0.18%|Pass      |
|`TRANSPOSE`           |   2.84%|microarray 34.64% (6,567,632 B)       |  -0.92|    0.98%| -0.09%|Pass      |
|`FLOAT32`             |   1.15%|air_temperature 31.82% (2,371,976 B)  |  14.48|    1.02%| -0.10%|Pass      |
|`STRING_DELTAS`       |   1.13%|email_network 21.96% (339,729 B)      |  -5.59|    1.39%| -1.00%|Pass      |
|`STRING_PLANES`       |  0.602%|hospital_events 25.00% (211,971 B)    |  13.89|    1.87%| -1.09%|Pass      |
|`ALIGN`               |  0.356%|flight_tables 8.15% (650,932 B)       |  16.03|    2.19%| -0.81%|Pass      |
|`FLOAT32_STRIDES`     |  0.318%|air_temperature 12.35% (716,246 B)    |  15.22|    1.37%|  0.09%|Pass      |
|`SHARED_DICTIONARIES` |  0.312%|health_survey 4.61% (170,253 B)       |  22.85|    1.33%| -0.28%|Pass      |
|`MATRIX_ROWS`         |   21.9%|flight_models 62.81% (29,538,350 B)   |   3.24|   60.95%| -7.56%|Fail save |
|`DERIVED`             |   12.7%|air_temperature 81.47% (22,351,924 B) |   2.84|    6.66%| -0.85%|Fail save |
|`ROW_MAPS`            |    6.5%|bike_trips 26.85% (714,692 B)         |  -4.65|    6.44%| -3.20%|Fail save |
|`PREDICT`             |   3.54%|flight_tables 18.78% (1,696,630 B)    |  19.95|    1.67%|  7.12%|Fail load |
|`GRID`                | 0.0672%|bike_trips 2.05% (40,819 B)           |  58.64|    2.50%| -0.10%|Fail cost |
|`CHANGES`             | 0.0613%|health_survey 2.59% (93,505 B)        |  25.59|    2.73%| -0.76%|Fail cost |
|`HEX`                 | 0.0541%|health_records 3.77% (121,630 B)      |  58.45|    1.03%| -0.10%|Fail cost |
|`RECORDS`             | 0.0231%|storm_tracks 7.80% (51,863 B)         |    156|    1.63%| -0.02%|Fail cost |
|`DELTA`               | 0.0137%|email_network 1.82% (22,339 B)        |  21.68|    1.04%|  0.00%|Fail size |

### Compact

25 of 35 meet the size criterion and 12 pass all four.

|Switch                |    Saved|Example                               | ms/MiB| Save p95|    Load|Result                |
|:---------------------|--------:|:-------------------------------------|------:|--------:|-------:|:---------------------|
|Defaults vs. defaults |       0%|—                                     |      —|    1.75%|   0.38%|Control               |
|`DERIVED`             |    15.9%|air_temperature 81.47% (22,351,924 B) |  23.69|    3.54%|  -5.07%|Pass                  |
|`QR`                  |    15.5%|census_income 80.46% (9,449,163 B)    |  73.73|    2.22%|   1.64%|Pass                  |
|`MATRIX_SELECTIONS`   |    9.33%|microarray 34.82% (6,611,387 B)       |  -9.31|    2.28%|  -0.37%|Pass                  |
|`ROW_MAPS`            |    6.66%|flights 37.98% (4,983,944 B)          |   -271|    3.33%| -11.41%|Pass                  |
|`DEDUP_PAYLOADS`      |    3.99%|microarray 34.20% (6,431,525 B)       |   -105|    2.95%|  -0.07%|Pass                  |
|`TRANSPOSE`           |    3.89%|microarray 34.20% (6,431,463 B)       |  -6.03|    3.36%|  -0.12%|Pass                  |
|`FLOAT32`             |    1.45%|air_temperature 29.75% (2,152,258 B)  |  82.48|    4.38%|   0.77%|Pass                  |
|`STRING_PLANES`       |   0.666%|hospital_events 11.17% (34,085 B)     |  18.98|    3.92%|  -0.54%|Pass                  |
|`PALETTE`             |   0.623%|digits 9.07% (889,806 B)              |    223|    4.93%|   0.20%|Pass                  |
|`FLOAT32_STRIDES`     |   0.448%|air_temperature 12.35% (716,129 B)    |    201|    4.02%|   0.09%|Pass                  |
|`MISSING_MASKS`       |    0.11%|health_survey 4.53% (121,845 B)       |   -713|    4.67%|   0.23%|Pass                  |
|`GROUP_LOOKUP`        |  0.0395%|commutes 6.00% (62,829 B)             |   -781|    4.39%|  -1.32%|Pass                  |
|`MATRIX_ROWS`         |    10.6%|single_cell 41.09% (9,348,114 B)      |  54.57|   13.70%|  -4.23%|Fail save             |
|`CONTEXTS`            |    3.92%|clinical_trial 49.96% (771,140 B)     |  1,060|   39.76%|  54.37%|Fail cost, save, load |
|`PREDICT`             |     2.6%|single_cell 11.78% (1,790,368 B)      |  1,075|  109.31%|  -1.40%|Fail cost, save       |
|`STRING_DELTAS`       |    1.54%|email_network 18.93% (254,881 B)      |  56.46|    7.84%|   0.89%|Fail save             |
|`TEXT_PREFIX`         |   0.769%|github_events 14.41% (498,212 B)      |    725|   32.02%|   3.96%|Fail cost, save       |
|`DOMINANT`            |   0.749%|digits 5.29% (498,019 B)              |    352|    5.36%|  -2.79%|Fail cost, save       |
|`GROUP`               |   0.496%|diamonds 4.86% (349,783 B)            |  5,197|   33.59%|  -2.23%|Fail cost, save       |
|`ORDERED`             |   0.439%|health_survey 6.12% (167,419 B)       |    290|    9.88%|   0.39%|Fail cost, save       |
|`SHARED_DICTIONARIES` |   0.411%|health_survey 7.06% (195,061 B)       |    280|    3.56%|  -0.09%|Fail cost             |
|`CONTEXT_STEPS`       |   0.261%|health_records 12.30% (264,125 B)     |  1,263|    9.79%|   3.48%|Fail cost, save       |
|`RADIX`               |   0.243%|flight_tables 5.37% (124,747 B)       |  1,785|    7.93%|  -1.72%|Fail cost, save       |
|`HEX`                 |   0.128%|health_records 9.73% (203,138 B)      |    500|    3.31%|   0.20%|Fail cost             |
|`TEXT_ZSTD`           |  0.0835%|health_records 1.81% (34,687 B)       |  2,979|    7.15%|   1.08%|Fail size, cost, save |
|`LINEAR`              |  0.0712%|transit_ridership 0.93% (3,054 B)     |  2,520|    5.84%|  -1.82%|Fail size, cost, save |
|`RECORDS`             |  0.0326%|storm_tracks 8.07% (51,859 B)         |  4,754|    5.86%|   0.08%|Fail cost, save       |
|`LARGE_DICTIONARIES`  |  0.0286%|baseball 1.89% (53,422 B)             |  7,143|    9.78%|   1.53%|Fail size, cost, save |
|`PATCHES`             |  0.0225%|electricity 3.49% (31,390 B)          |  6,817|    6.92%|  -0.37%|Fail size, cost, save |
|`GRID`                |  0.0176%|growth_panel 0.94% (19,163 B)         |  1,922|    3.01%|   0.33%|Fail size, cost       |
|`ALIGN`               |   0.014%|hospital_events 1.12% (3,064 B)       |  8,603|    3.75%|  -1.66%|Fail size, cost       |
|`DELTA`               |  0.0135%|exchange_rates 1.44% (6,350 B)        |  3,946|    3.69%|   0.20%|Fail size, cost       |
|`SCALES`              | 0.00349%|livestock 1.66% (2,249 B)             | 45,759|    7.68%|   0.27%|Fail size, cost, save |
|`RLE`                 | 0.00337%|email_network 0.55% (6,041 B)         | 55,418|    6.68%|  -1.92%|Fail size, cost, save |
|`CHANGES`             | 0.00323%|clinical_trial 0.39% (3,008 B)        | 45,769|    8.44%|   0.02%|Fail size, cost, save |
