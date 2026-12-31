# Which compression trials earn their place?

The scorecard measures what each trial adds to the other defaults in its
mode. It covers the switches in [codecs.csv](../inst/codecs.csv). A switch
ignored by a mode or only available by opt-in has no score in that mode.
The uncompressed writer runs no trials.

## Criteria

The scorecard answers two questions about each trial. They call for
different changes, so neither counts against the other.

### Is it worth its time?

This decides whether a trial belongs in a mode.

- **Cost.** Sum the extra time for one save and one load across all
  workspaces, including losses and unchanged files. Divide by the net
  MiB saved. Negative means faster.
- **Load.** Compare the total time to load every workspace once with
  the trial enabled to the total with it disabled.

A trial with no net savings fails on size. Otherwise the result is

- **pass** if it stays within both limits at both bounds (see below);
- **fail** if it misses a limit at both bounds;
- **unclear** if a limit lies between the bounds. Measure again with more
  rounds, or leave the mode as it is.

The limit on cost is the speed at which the file is written or sent for
the saving to pay for itself: 2 ms for each MiB is 500 MiB/s, 25 ms is
40 MiB/s and 250 ms is 4 MiB/s.

### Does it give up soon enough?

This is about how a trial is written. Look at each workspace that saves
less than 1%, including those that grow. It is **slow** if its save takes
longer by more than both overhead limits, at both bounds. A trial can
pass and still be slow somewhere: it needs an earlier way out, not
another mode. The limit in milliseconds leaves out small files, where a
few percent is nothing that anyone waits for.

| Mode | Cost (ms/MiB) | Load | Overhead |
|:-----|--------------:|-----:|---------:|
| Fast | 2 | 1% | 1% and 1 ms |
| Balanced | 25 | 5% | 3% and 1 ms |
| Compact | 250 | 25% | 5% and 1 ms |

The limits are proposals.

A mode can keep a trial that costs more than this for how much it saves.
Such a trial has limits of its own for cost and load, a little above what
it was measured at, so that it still fails if it gets slower. The table of
results marks it with "own limits". Its overhead is judged like that of
any other. So far there is one:

| Mode | Trial | Cost (ms/MiB) | Load |
|:-----|:------|--------------:|-----:|
| Compact | Column contexts | 450 | 90% |

Column contexts (#821) save 7.9% of the 29 workspaces, and more than 40% of
`flights`, `flight_models`, `flight_tables`, `clinical_trial` and
`hospital_events`. At `3dffb1f2` on 31 December 2026, with five rounds,
they cost 416 ms/MiB (398 to 429) and 76% on loads on a Ryzen 9 5950X, by
cycles. On an M4 Pro, by instructions, that was 266 ms/MiB and 83%. Loads
take that much longer because a coded column is decoded a row at a time.

### Does it save enough to be in the format?

A mode can drop a trial in any release. A reader has to support what a
release wrote for good. The script lists the switches that save neither
0.1% of all workspaces together nor both 2% and 32 KiB on one of them, in
any mode that tries them. All percentages use the result with the switch
off as their denominator, and the complete file, including headers and
any changes to later decisions. This does not affect the result above.
Group lookup and byte alignment need nothing of a reader that it would not
have anyway, so for those two it is only about the writer.
The workspaces are few, so check other data before removing anything.

## How the two sides are compared

Each save with a switch off has a default save of its own right before or
after it. The order reverses on alternate rounds. If the file changes, both
are loaded. If it does not, the load is the same operation and counts as
no difference.

Elapsed times can waver by more than a trial takes, so the percentage
comes from what the process computed: instructions on macOS, processor
cycles on Windows, and CPU time elsewhere. [cpu-work.c](cpu-work.c) reads
the counter. The time of the fastest default turns the percentage into
milliseconds. Instructions do not all take equally long, so a trial that
waits for memory can cost more than they say. `timed_ms` in
`scorecard.csv` has the difference by the clock, to compare with
`extra_ms`. Time spent waiting for the disk is not counted.

Every number is the median over the rounds. Its bounds are two of the
sorted values, chosen so that the median lies between them with at least
90% confidence whatever the noise looks like. For five rounds those are
the smallest and the largest, and fewer cannot give bounds: nothing passes
with fewer than five.

The control pairs the defaults with themselves. What it comes to is noise,
and the script says how many KiB a trial has to save to rise above it.

Change a mode only for a result that is clear, and that a second run on
the same build confirms.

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
usual download cache. Where needed it installs missing packages. It
builds the counter, which needs the same tools as installing rws from
source. Each round saves twice for every switch, about twice as often as
before 30 December 2026. It warms up the workspace, then checks the bindings
and compares R's serialization of each restored variable for the
default and each changed file on the first round. If a load or comparison
fails, the runner saves a `round-trip-*.rds` file in the output directory
(the repository root for the benchmark report). It includes the workspace, mode,
switch and round, the original bindings, the bytes written and, if the
load succeeded, the restored environment. References to the
workspace itself are mapped back to the original environment for this
comparison. Files identical to the default reuse its load time, since
the switch only affects the writer.

A change in the default bytes within a run, inconsistent sizes, a missing
measurement, counts of different kinds or a failed round trip stops the
comparison. Use a fresh directory for each build. To repeat a particular
workspace on the same build, append its name to the first command. To
repeat only some modes, add `--modes=fast,balanced`. Keep the run count
consistent within each mode.

### Reuse an earlier run

Most of a run times codecs whose place is not in doubt. To time only the
others, name the folder of an earlier run that has been scored:

```sh
Rscript --vanilla tools/measure-codecs.R build/scorecard 5 --previous=build/earlier --again=RWS_GRID
Rscript --vanilla tools/score-codecs.R build/scorecard
```

This first saves every workspace once for each switch to see what each codec
saves now. Sizes are exact and do not depend on what else the machine is
doing, so it checks several workspaces at a time: half as many as there are
cores and at most eight, or as given by `--jobs=`. For the 29 workspaces that
took seven minutes with eight at a time on a Ryzen 9 5950X. An earlier result
then holds if

- it was a pass, with its cost and load at no more than half their limits;
- it was timed on the same kind of machine, with as many workspaces;
- the codec saves at least 0.1% of all workspaces, then and now;
- that saving has moved by no more than 10% since it was timed.

Everything else is timed: new codecs, those that failed or were unclear, and
those named by `--again`. A failure is not reused, since a codec that fails
is the one being worked on. That a codec helps one workspace is no reason to
skip it either, since it can still cost too much over all of them.

The sizes are what makes this safe. A codec can lose its saving to another:
palettes saved 0.74% in compact mode on 26 December 2026 and passed with
room to spare, and 0.07% four days later, once prediction handled the same
matrix. On the runs of 24, 26 and 30 December, the rule reused 71 passes
from one run to the next, 45% and 42% of the time spent on saves, and the
next run agreed with all of them. Without the size check it would have
missed the palettes. These are few runs, and with the timings of before.

What the rule cannot see is a codec that got slower and writes the same
files, and it does not load the files of a codec that it reuses. So

- name the codecs whose code has changed with `--again`;
- time everything before a release, and after a change to code that all
  codecs share.

The table says which commit and day a reused result is from. The scores that
were kept are in `reused.csv` and the size check is in `sizes/`, so the new
folder is complete by itself and can be reused in turn. The saving is always
compared with that of the day the codec was timed. To pick up a run that
was interrupted, append the remaining workspaces to the first command and
leave out `--previous`. Delete `reused.csv` to time everything after all.

## Measurements

These are from before 30 December 2026. A run with the criteria above, on
Windows and a Ryzen 9 5950X, is what #819 to #831 go by. The tables here
use the four tests of that time, and the notes on single encodings
refer to those as well:

- **Size:** what is now asked for a place in the format, with net savings.
- **Cost** and **Load:** as above, but without bounds. Times were elapsed
  times, the fastest of all rounds for each side. All switches shared one
  default.
- **Save p95:** the 95th percentile of the percentage increases in save
  time among workspaces saving less than 1%, at most 1% in fast mode, 3%
  in balanced and 5% in compact.

A trial had to pass all four. The save test decided most of the results
that differed between runs, on workspaces where a few percent is a
fraction of a millisecond.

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
