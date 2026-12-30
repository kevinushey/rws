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
its strides and decimals. Disabling derived columns includes missing terms, logarithms,
scattered changes and context differences. Disabling contexts includes steps, differences
and column reordering. Disabling records includes adjacent columns.
Disabling QR replay includes model matrix lookups.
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

## Measurements

We measured the 29 [workspaces](workspaces.R) on 24 December 2026 with R
4.6.1 and bundled Zstandard on an Apple M4 Pro. Compact mode is as of
`fd2acc1`, with five rounds per setting. Fast and balanced modes are
from the change after it, which turned on `RWS_FIT` and `RWS_GLM` in
balanced mode and `RWS_MATRIX_SELECTIONS` in fast mode, and left the
files of compact mode as they were. Balanced has nine rounds. Both ran
with three workspaces at a time. Fast has 25 rounds with one workspace
at a time: with three, two sets of default saves differed at the 95th
percentile by 2.84%, against a limit of 1%. `STRING_ROW_MAPS` came later
(#688) and was measured on its own against the other defaults, with nine
rounds in balanced mode, five in compact mode and three workspaces at a
time; the other rows do not include what it saves. `QR_LOOKUPS` (#694)
was measured the same way after that. All comparisons
passed the round-trip checks. These measurements describe this build and
machine. Treat results near a limit with care.

Of 77 trials, 68 passed the size test and 45 passed all four tests.

- The three switches turned on by that change pass in their new modes.
  Balanced files went from 190,953,988 to 179,186,506 bytes in all and
  fast ones from 372,539,965 to 354,841,736. `RWS_FIT` is the nearest to
  a limit, at 2.81% of 3% for the save time of balanced files that it
  leaves alone. `electricity` takes 13% longer to save for half the
  bytes, 51.7 ms instead of 45.6 ms.
- Of the other searches that compact mode has and balanced mode does
  not, matrix products came nearest. They passed in balanced mode too,
  but `digits` took 73% longer to load. In fast mode, row maps saved 4.9%
  for up to 22% more save time on files that they left alone.
- In fast mode, the other three trials miss the limit for save time by
  0.23 to 0.81 points. Each saves time over all workspaces.
- Eight trials of compact mode and one of balanced fail the size test.
  They stay on: turning seven of them off in compact mode made its saves
  2.6% faster, and 27 of 248 data sets from outside this corpus grew by
  more than 2%.

The switch column omits `RWS_`. The example shows the workspace
with the highest percentage saving that meets both specialist thresholds,
or the largest percentage saving when none qualifies. The last column
names every criterion missed.

### Fast

4 of 4 meet the size criterion and 1 passes all four.

|Switch                | Saved|Example                          | ms/MiB| Save p95|   Load|Result    |
|:---------------------|-----:|:--------------------------------|------:|--------:|------:|:---------|
|Defaults vs. defaults |    0%|—                                |      —|    0.79%| -0.19%|Control   |
|`MATRIX_SELECTIONS`   | 4.76%|microarray 34.88% (6,639,428 B)  |  -6.27|    0.91%| -2.68%|Pass      |
|`DEDUP_PAYLOADS`      | 2.35%|microarray 34.64% (6,567,757 B)  |  -2.18|    1.81%| -0.13%|Fail save |
|`TRANSPOSE`           | 1.82%|microarray 34.64% (6,567,632 B)  |  -0.62|    1.61%| -0.13%|Fail save |
|`STRING_DELTAS`       | 0.72%|email_network 19.66% (339,729 B) |  -1.98|    1.23%|  0.03%|Fail save |

### Balanced

26 of 27 meet the size criterion and 16 pass all four.

|Switch                |   Saved|Example                               | ms/MiB| Save p95|   Load|Result          |
|:---------------------|-------:|:-------------------------------------|------:|--------:|------:|:---------------|
|Defaults vs. defaults |      0%|—                                     |      —|    2.06%| -0.79%|Control         |
|`QR`                  |   14.9%|census_income 83.34% (9,787,415 B)    |  17.21|    2.16%|  0.91%|Pass            |
|`MATRIX_SELECTIONS`   |      9%|stock_returns 35.44% (6,441,328 B)    |  -8.37|    2.17%| -2.70%|Pass            |
|`PREDICT`             |   4.39%|flight_tables 19.15% (1,696,630 B)    |  14.54|    1.84%|  1.43%|Pass            |
|`FIT`                 |    4.3%|electricity 49.01% (486,533 B)        |  -3.19|    2.81%| -1.71%|Pass            |
|`DEDUP_PAYLOADS`      |   3.65%|microarray 34.64% (6,567,757 B)       |  -9.06|    1.23%| -1.02%|Pass            |
|`TRANSPOSE`           |   3.54%|microarray 34.64% (6,567,632 B)       |  -2.58|    1.49%| -0.14%|Pass            |
|`STRING_ROW_MAPS`     |   2.13%|flights 30.75% (1,846,291 B)          |  -6.19|    1.81%|  0.11%|Pass            |
|`GLM`                 |   2.04%|census_income 25.28% (661,914 B)      | -13.92|    1.30%| -1.97%|Pass            |
|`DECIMAL_PREDICTION`  |   1.53%|stock_returns 18.40% (2,646,104 B)    |   6.30|    2.73%|  0.99%|Pass            |
|`FLOAT32`             |   1.44%|air_temperature 31.82% (2,371,976 B)  |  13.96|    1.70%| -0.57%|Pass            |
|`STRING_DELTAS`       |   1.13%|bike_trips 19.49% (350,226 B)         | -16.01|    1.42%| -1.93%|Pass            |
|`DIGITS`              |  0.441%|commutes 20.51% (340,171 B)           | -17.50|    1.48%| -0.41%|Pass            |
|`FLOAT32_STRIDES`     |  0.398%|air_temperature 12.35% (716,246 B)    |  11.39|    2.85%| -0.37%|Pass            |
|`QR_LOOKUPS`          |  0.323%|flights 6.43% (267,365 B)             |   -313|    1.39%| -1.20%|Pass            |
|`TIMESTAMPS`          |   0.28%|bike_trips 25.80% (503,151 B)         |  13.73|    2.84%| -0.26%|Pass            |
|`HEX`                 | 0.0678%|health_records 3.77% (121,630 B)      |  10.90|    1.55%| -0.10%|Pass            |
|`DERIVED`             |   16.4%|air_temperature 81.47% (22,351,924 B) |   4.13|    7.68%| -2.94%|Fail save       |
|`ROW_MAPS`            |      9%|flights 56.34% (7,747,600 B)          |  -1.67|   10.94%| -4.38%|Fail save       |
|`MATRIX_ROWS`         |   3.01%|flight_models 22.50% (2,562,029 B)    |  45.48|   13.86%| -2.96%|Fail cost, save |
|`SHARED_DICTIONARIES` |  0.393%|health_survey 4.87% (170,253 B)       |  19.64|    3.09%| -0.12%|Fail save       |
|`MISSING_TERMS`       |  0.163%|clinical_trial 4.29% (103,938 B)      |  69.33|    1.59%|  0.05%|Fail cost       |
|`ALIGN`               |  0.143%|hospital_events 8.51% (52,143 B)      |  29.29|    1.69%| -1.12%|Fail cost       |
|`GRID`                | 0.0864%|bike_trips 2.74% (40,819 B)           |    109|    2.14%| -0.28%|Fail cost       |
|`CHANGES`             | 0.0688%|health_survey 2.42% (82,298 B)        |    186|    2.49%| -0.16%|Fail cost       |
|`STRING_PLANES`       | 0.0639%|bike_trips 5.23% (79,906 B)           |  81.76|    5.42%| -0.37%|Fail cost, save |
|`RECORDS`             | 0.0289%|storm_tracks 7.80% (51,863 B)         |  56.26|    2.45%| -0.03%|Fail cost       |
|`DELTA`               | 0.0172%|email_network 1.85% (22,339 B)        |    179|    1.88%| -0.03%|Fail size, cost |

### Compact

38 of 46 meet the size criterion and 28 pass all four.

|Switch                |     Saved|Example                               | ms/MiB| Save p95|    Load|Result                |
|:---------------------|---------:|:-------------------------------------|------:|--------:|-------:|:---------------------|
|Defaults vs. defaults |        0%|—                                     |      —|    1.20%|   0.55%|Control               |
|`QR`                  |       18%|census_income 85.29% (9,784,360 B)    |  31.89|    0.96%|   1.42%|Pass                  |
|`MATRIX_SELECTIONS`   |     10.4%|digits 35.81% (3,409,529 B)           | -13.55|    0.74%|  -0.45%|Pass                  |
|`ROW_MAPS`            |     7.15%|flights 64.23% (4,794,943 B)          |   -117|    1.25%| -13.61%|Pass                  |
|`FIT`                 |     5.28%|flights 67.09% (5,443,440 B)          |  -6.51|    0.89%|  -0.46%|Pass                  |
|`DEDUP_PAYLOADS`      |     4.46%|microarray 34.20% (6,431,560 B)       | -31.89|    0.59%|  -0.57%|Pass                  |
|`TRANSPOSE`           |     4.37%|microarray 34.20% (6,431,463 B)       |  -2.47|    0.67%|  -0.11%|Pass                  |
|`GLM`                 |     2.47%|flight_models 34.45% (2,830,421 B)    |  -4.64|    1.03%|   0.17%|Pass                  |
|`PRODUCTS`            |     1.96%|digits 31.52% (2,813,405 B)           |  24.89|    1.24%|   1.48%|Pass                  |
|`DECIMAL_PREDICTION`  |     1.75%|stock_returns 17.56% (2,485,864 B)    | -16.86|    1.14%|   0.35%|Pass                  |
|`FLOAT32`             |     1.64%|air_temperature 29.75% (2,152,258 B)  |  36.87|    1.31%|   0.15%|Pass                  |
|`STRING_DELTAS`       |     1.43%|bike_trips 25.72% (352,700 B)         | -14.12|    0.68%|  -0.26%|Pass                  |
|`TEXT_PREFIX`         |    0.951%|github_events 15.16% (523,945 B)      |    107|    2.40%|   1.17%|Pass                  |
|`STRING_ROW_MAPS`     |    0.906%|flights 21.09% (563,009 B)            |   -302|    1.42%|  -7.71%|Pass                  |
|`DOMINANT`            |    0.858%|digits 7.54% (498,284 B)              |    123|    2.54%|  -3.35%|Pass                  |
|`LINEAR`              |    0.768%|diamonds 10.04% (742,427 B)           |  91.21|    3.56%|  -2.19%|Pass                  |
|`PALETTE`             |    0.693%|digits 12.71% (889,806 B)             |  68.27|    3.78%|  -0.80%|Pass                  |
|`FLOAT32_STRIDES`     |    0.506%|air_temperature 12.35% (716,129 B)    |  11.51|    0.79%|  -0.17%|Pass                  |
|`SHARED_DICTIONARIES` |    0.455%|health_survey 7.13% (183,280 B)       |  51.41|    0.86%|   0.02%|Pass                  |
|`DIGITS`              |    0.389%|hospital_events 16.88% (38,807 B)     |   -159|    0.98%|   1.67%|Pass                  |
|`QR_LOOKUPS`          |    0.357%|flights 11.48% (241,636 B)            | -1,268|    0.63%|  -0.75%|Pass                  |
|`TIMESTAMPS`          |    0.336%|bike_trips 31.79% (474,814 B)         |   0.63|    0.85%|  -0.22%|Pass                  |
|`RECORDS`             |    0.274%|covid 10.55% (335,535 B)              |  69.71|    1.43%|  -0.02%|Pass                  |
|`ADJACENT`            |    0.238%|covid 10.55% (335,535 B)              |  84.30|    0.73%|  -0.03%|Pass                  |
|`COLUMN_ORDER`        |    0.184%|hospital_events 19.61% (46,613 B)     |    225|    1.09%|   0.52%|Pass                  |
|`HEX`                 |    0.145%|health_records 9.56% (204,821 B)      |  -3.22|    0.78%|  -0.09%|Pass                  |
|`MISSING_TERMS`       |   0.0717%|clinical_trial 5.53% (43,073 B)       |    163|    0.84%|   0.19%|Pass                  |
|`STRING_PLANES`       |   0.0672%|bike_trips 6.45% (70,273 B)           |    164|    1.06%|   0.11%|Pass                  |
|`DATES`               |    0.043%|baseball 2.37% (60,584 B)             |    157|    0.60%|   0.05%|Pass                  |
|`DERIVED`             |     18.1%|air_temperature 81.47% (22,351,924 B) |   7.48|    6.68%|  -4.30%|Fail save             |
|`MATRIX_ROWS`         |     9.34%|single_cell 40.93% (9,348,114 B)      |  54.31|   10.07%|  -3.34%|Fail save             |
|`CONTEXTS`            |     6.91%|clinical_trial 56.30% (948,727 B)     |    331|   47.21%|  93.89%|Fail cost, save, load |
|`PREDICT`             |     3.09%|single_cell 12.26% (1,885,731 B)      |    221|   13.50%|  -3.46%|Fail save             |
|`ORDERED`             |    0.424%|health_survey 5.92% (150,286 B)       |    342|    9.64%|   0.66%|Fail cost, save       |
|`CONTEXT_STEPS`       |    0.398%|health_records 12.00% (264,146 B)     |    776|   14.21%|   3.87%|Fail cost, save       |
|`RADIX`               |     0.19%|flight_tables 5.45% (128,112 B)       |    624|    3.42%|  -1.52%|Fail cost             |
|`TEXT_ZSTD`           |   0.0976%|health_records 1.86% (36,768 B)       |  1,142|    7.45%|   0.51%|Fail size, cost, save |
|`MISSING_MASKS`       |   0.0857%|health_survey 2.68% (65,821 B)        |  1,133|    2.21%|  -0.09%|Fail cost             |
|`LARGE_DICTIONARIES`  |    0.043%|baseball 2.08% (53,032 B)             |  1,445|    4.36%|   0.26%|Fail cost             |
|`PATCHES`             |   0.0313%|electricity 8.37% (34,734 B)          |  1,097|    1.09%|   0.06%|Fail cost             |
|`RLE`                 |   0.0236%|clinical_trial 1.14% (8,512 B)        |    539|    1.88%|  -1.78%|Fail size, cost       |
|`GRID`                |   0.0233%|electricity 0.97% (3,721 B)           |    814|    1.57%|   0.35%|Fail size, cost       |
|`ALIGN`               |   0.0173%|hospital_events 0.79% (1,524 B)       |  2,951|    2.36%|  -0.27%|Fail size, cost       |
|`SCALES`              |  0.00238%|livestock 1.66% (2,249 B)             |  5,760|    1.27%|  -0.05%|Fail size, cost       |
|`DELTA`               |  0.00216%|email_network 0.19% (1,999 B)         | 20,383|    1.55%|   0.11%|Fail size, cost       |
|`CHANGES`             |  0.00113%|clinical_trial 0.07% (516 B)          | 30,974|    1.29%|   0.39%|Fail size, cost       |
|`GROUP_LOOKUP`        | -0.00459%|—                                     |      —|    2.44%|  -0.15%|Fail size             |
