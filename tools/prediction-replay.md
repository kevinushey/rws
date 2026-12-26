# Exact replay of linear predictions

A saved table often has a column made with `predict(fit, newdata = held)`.
When the fit is in the same workspace or top-level list, compact mode
can replace that column's doubles with a short list of terms and a hash.
Everything needed for the calculation is in the file. The codec never
calls a prediction method or evaluates a formula. It needs no external
training data.

Set `RWS_PREDICTIONS=0` to turn the trial off, or `RWS_PREDICTIONS=1`
to try it in balanced mode too. Fast and uncompressed writes skip it.

## How the writer decides

A workspace writes its largest tables first. The fit may come later,
so the writer looks ahead for named double vectors called `coefficients`
in ordinary top-level lists. It uses the same inspection of stored
bindings as the workspace ordering code. It does not force promises or
read active bindings for this search. The usual `rws_save()` policy for
forcing promises still applies.

A callback can replace a pending binding or list element with a fit
whose wrapper omits the coefficients. When wrappers are enabled and at
least one is registered, the writer waits until it has written the
coefficients themselves before using them. A table that precedes the
fit can still use them when no wrappers are registered or with
`wrap = FALSE`. After a callback the writer checks that a pending fit
still holds those coefficients before using them. The writer also
compares the coefficient bytes with a private copy, including when
a fit refers to data written earlier. If a later callback removes or
changes coefficients already used for replay and their original values
never get written, the save fails before replacing the destination
file. The writer does not run callbacks a second time.

Names suggest an intercept, an earlier number column, or an indicator
for a string or a factor level. For ordered factors the writer also
tries the polynomial contrasts used by QR replay. It keeps the contrast
values themselves because the last bits can depend on the writer's BLAS.
A coefficient with no matching term can be left out, for instance when a
level in the training set is absent from the new rows.

Every input column comes from the bounded histories used for row maps.
The trial starts with 16 rows. It tries the two roundings of matrix
products, with a fused multiply-add or with a rounding before the add.
It must reproduce every byte of the complete vector with one rounding,
give finite results and beat the cost of ordinary blocks. If an exact
match is too expensive, the writer can still try a fit with fewer
terms against the same measured block cost. Any mismatch,
including a single edited value, leaves the other compact encodings
available. A string that could merge with another when translated to a
different native encoding rules out the trial.

The search covers tables of 1,024 to 524,288 rows and up to 256 columns.
It considers up to 16 candidate vectors from fits of at most 64 elements,
with up to 64 coefficients per vector. For a top-level list it looks
ahead only if the list has at most 256 elements. The writer looks for a
representative of a string in the first 1,024 rows and tries polynomial
contrasts with at most 16 levels. For each prediction column the search
stops at 16 MiB of name and label comparisons across all fits. It
compares each distinct label in a sample once per suffix. After a
match, the separate portability check counts repeated
strings once per column. It declines replay above 4,096 distinct strings
in a column or 16 MiB of text across the columns it checks. The search
can miss a rare category, an evicted key, transformed terms, interactions
or a sum in a different order.

## Format

A stream sets bit 61 only when it uses the prediction marker in place
of a double vector's length. An older reader rejects the feature in the
header. The marker is followed by the row count, rounding, term count,
the terms, the coefficients and the XXH64 of the result. Each term
specifies an intercept or a history slot. An indicator gives a level
number or the row of an example string. A contrast carries a short
lookup table. A selected string source uses the last row map.

The reader constructs at most 256 rows of the design matrix at a time,
checks the arithmetic for each band and verifies the hash of all the
restored doubles. The result enters the same histories as a matrix
product. A reader that cannot compute the advertised rounding refuses
the replay. No correction vector or approximation is used.

## Measurements

We compared compact mode at `1257a3e2` and `5303e752` on an Apple M4
Pro with R 4.6.1 and its reference BLAS. We installed the builds in
separate libraries. Each command starts a fresh R session.

```sh
Rscript --vanilla tools/compare-builds.R --modes=compact --runs=5 \
  --output=build/all3.csv build/before build/refine3
Rscript --vanilla tools/compare-builds.R --modes=compact --runs=5 \
  --workspaces=flights --output=build/isolated3.csv build/before build/refine3
```

The script writes each workspace in memory as a named list in workspace
order. Builds alternate in one process. Each table reports the fastest
save and load in milliseconds for each build. The total sums those
minima. Other tests ran during part of the full comparison, so small
timing differences are inconclusive. Every binding serialized to the
same bytes in R before and after both round trips.

### All 29 workspaces in one session

The comparison script loads dependencies for all selected workspaces
before it measures the first one. Loading `terra` for `air_temperature`
registers class wrappers, so neither linear fit in `flights` can supply
coefficients to the earlier table. No workspace changed size in this run.
The fit in `electricity` uses transformations of temperature and time
that the search does not evaluate.

| Workspace | Bytes before | Bytes after | Saved | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|---:|---:|
| flights | 1,862,885 | 1,862,885 | 0.00% | 713.5 | 714.2 | 154.3 | 151.7 |
| flight_models | 4,620,359 | 4,620,359 | 0.00% | 880.7 | 870.3 | 183.0 | 177.9 |
| flight_tables | 2,103,942 | 2,103,942 | 0.00% | 603.9 | 605.4 | 148.2 | 148.5 |
| diamonds | 6,509,970 | 6,509,970 | 0.00% | 545.3 | 547.7 | 33.3 | 33.3 |
| air_temperature | 5,079,985 | 5,079,985 | 0.00% | 313.8 | 316.6 | 18.9 | 19.6 |
| shakespeare | 7,018,168 | 7,018,168 | 0.00% | 245.7 | 244.1 | 107.6 | 109.7 |
| portfolio | 28,780,135 | 28,780,135 | 0.00% | 44.1 | 43.5 | 9.6 | 9.6 |
| rna_seq | 17,310,767 | 17,310,767 | 0.00% | 319.4 | 320.1 | 142.6 | 141.5 |
| microarray | 12,374,915 | 12,374,915 | 0.00% | 20.8 | 20.9 | 5.1 | 5.2 |
| single_cell | 13,491,406 | 13,491,406 | 0.00% | 872.8 | 868.6 | 39.3 | 42.1 |
| health_survey | 2,385,584 | 2,385,584 | 0.00% | 750.5 | 755.4 | 55.0 | 55.1 |
| storm_tracks | 588,400 | 588,400 | 0.00% | 39.8 | 39.4 | 8.0 | 7.9 |
| stock_returns | 5,229,804 | 5,229,804 | 0.00% | 324.0 | 323.2 | 19.6 | 19.9 |
| electricity | 375,128 | 375,128 | 0.00% | 73.1 | 73.7 | 7.6 | 7.5 |
| clinical_trial | 707,268 | 707,268 | 0.00% | 549.0 | 552.4 | 95.5 | 100.6 |
| health_records | 1,933,829 | 1,933,829 | 0.00% | 250.7 | 248.8 | 75.5 | 75.7 |
| bike_trips | 946,522 | 946,522 | 0.00% | 101.1 | 100.2 | 22.3 | 21.7 |
| commutes | 847,190 | 847,190 | 0.00% | 258.2 | 255.8 | 66.2 | 65.3 |
| covid | 2,844,731 | 2,844,731 | 0.00% | 233.1 | 233.2 | 42.0 | 41.5 |
| email_network | 1,068,235 | 1,068,235 | 0.00% | 106.2 | 105.5 | 8.2 | 8.2 |
| growth_panel | 1,970,205 | 1,970,205 | 0.00% | 131.3 | 131.1 | 4.3 | 4.2 |
| baseball | 2,448,726 | 2,448,726 | 0.00% | 460.0 | 457.8 | 86.7 | 84.0 |
| digits | 6,111,753 | 6,111,753 | 0.00% | 318.4 | 316.9 | 40.0 | 41.1 |
| census_income | 1,617,303 | 1,617,303 | 0.00% | 354.1 | 352.4 | 21.6 | 22.2 |
| github_events | 2,932,082 | 2,932,082 | 0.00% | 138.2 | 139.3 | 55.7 | 54.8 |
| hospital_events | 191,001 | 191,001 | 0.00% | 281.5 | 283.4 | 46.0 | 44.6 |
| exchange_rates | 254,274 | 254,274 | 0.00% | 13.1 | 12.9 | 0.7 | 0.7 |
| transit_ridership | 324,524 | 324,524 | 0.00% | 53.0 | 53.2 | 3.4 | 3.4 |
| livestock | 130,310 | 130,310 | 0.00% | 8.9 | 9.0 | 1.8 | 1.8 |
| **Total** | 132,059,401 | 132,059,401 | 0.00% | 9,004.0 | 8,994.9 | 1,502.2 | 1,499.4 |

### The flight analysis in its own session

With just its own dependencies loaded, `flights` saved 155,747 bytes
from two prediction columns. Loading `terra` before running the same
comparison reproduced the full suite's result.

| Workspace | Bytes before | Bytes after | Saved | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|---:|---:|
| flights | 1,862,885 | 1,707,138 | 8.36% | 692.0 | 690.1 | 142.2 | 150.6 |

A separate file check using `rws_save()` with the switch off and on
gave 1,862,870 and 1,707,123 bytes. The 15-byte difference from the
table above is the difference between bindings and a named list.
Loading both files preserved the prediction columns bit for bit.

### A separate holdout example

The benchmark's `diamonds` workspace has no such held-out predictions.
To exercise ordered factors, we also compared a separate workspace with
these three variables, using the same script and settings.

```r
training <- ggplot2::diamonds[seq(1L, nrow(ggplot2::diamonds), by = 2L), ]
held <- ggplot2::diamonds[seq(2L, nrow(ggplot2::diamonds), by = 2L), ]
fit <- lm(price ~ carat + cut + color + depth + table, data = training)
held$prediction <- predict(fit, newdata = held)
```

It fell from 430,671 to 258,360 bytes (40.0%). Save time was 95.6 and
94.3 ms, and load time was 10.6 and 10.7 ms. Both builds passed the
same round-trip check. This example is outside the 29-workspace totals.
