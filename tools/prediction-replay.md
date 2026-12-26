# Exact replay of linear predictions

A saved table often has a column made with `predict(fit, newdata = held)`.
When the writer has already saved the fit's coefficients, compact mode
can replace that column's doubles with a short list of terms and a hash.
Everything needed for the calculation is in the file. The codec never
calls a prediction method or evaluates a formula. It needs no external
training data.

Set `RWS_PREDICTIONS=0` to turn the trial off, or `RWS_PREDICTIONS=1`
to try it in balanced mode too. Fast and uncompressed writes skip it.

## How the writer decides

In `list(fit, held)` a fit can supply coefficients for a later table.
In `list(held, fit)` it cannot. Workspace saves still move large tables
to the front, which can put them before their fits. The writer leaves
that order alone.

When writing a fit in a workspace or a top-level list, the writer
recognizes a member called `coefficients`. It keeps a private copy of
the named doubles as it writes them. If the member goes out as a
reference or a wrapper omits it, that member supplies no new candidate.
A callback can replace a later fit or change an earlier one in place
without invalidating any prediction. The trial never consults a
pending fit or looks up a binding again.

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
with up to 64 coefficients per vector. For a top-level list the search
is limited to lists of at most 256 elements. The writer looks for a
representative of a string in the first 1,024 rows and tries polynomial
contrasts with at most 16 levels. For each prediction column the search
has a 16 MiB budget across all fits. It charges the pointers in each
string sample and its dictionary as well as the bytes compared in
names and labels. It compares each distinct label in a sample once
per suffix. After a match, the separate portability check counts
repeated strings once per column. It declines replay above 4,096 distinct strings
in a column or 16 MiB of text across the columns it checks. The search
can miss a rare category, an evicted key, transformed terms, interactions
or a sum in a different order.

The writer starts retaining extra shared string vectors for prediction
only after it has written eligible coefficients. A character vector
written earlier on its own may have no entry in the history when a
table refers to it. Such a table can miss replay even if it follows
the fit. This avoids copying strings' pointers at callbacks solely for
a fit the writer might never encounter. A callback can also cause a
miss by copying a shared predictor. If the copy has no column name,
the writer has no way to match it to the later reference and uses
ordinary compression.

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

We compared compact mode at `1257a3e2` and `4164978e` on an Apple M4
Pro with R 4.6.1 and its reference BLAS. Each build was installed in
a separate library.

```sh
Rscript --vanilla tools/compare-builds.R --modes=compact --runs=5 \
  --output=build/all.csv build/before build/after
Rscript --vanilla tools/compare-builds.R --modes=compact --runs=5 \
  --workspaces=flights --output=build/flights.csv build/before build/after
```

The script writes each workspace in memory as a named list in workspace
order. It alternates builds and reports the fastest of five saves and
loads in milliseconds. The total sums those minima. Small timing
differences are inconclusive. Every binding serialized to the same
bytes in R before and after both round trips.

### Standard workspace order

All 29 workspaces stayed the same size. In `flights`, the prediction
table goes out before either fit. A separate run of just that workspace
gave the same size. With `rws_save()`, the two files with replay disabled
and enabled were byte-for-byte identical at 1,862,870 bytes. Saving
the bindings directly takes 15 fewer bytes than saving the named list.

| Workspace | Bytes in both builds | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|
| flights | 1,862,885 | 719.9 | 719.5 | 153.2 | 151.8 |
| flight_models | 4,620,359 | 882.1 | 881.0 | 188.5 | 175.8 |
| flight_tables | 2,103,942 | 606.0 | 606.3 | 152.0 | 151.1 |
| diamonds | 6,509,970 | 546.2 | 546.9 | 33.4 | 33.2 |
| air_temperature | 5,079,985 | 320.1 | 321.7 | 19.6 | 19.5 |
| shakespeare | 7,018,168 | 269.9 | 262.5 | 120.0 | 118.3 |
| portfolio | 28,780,135 | 45.3 | 44.7 | 9.8 | 9.9 |
| rna_seq | 17,310,767 | 333.9 | 333.8 | 169.0 | 167.1 |
| microarray | 12,374,915 | 21.7 | 21.9 | 5.7 | 5.8 |
| single_cell | 13,491,403 | 901.7 | 897.6 | 42.4 | 43.7 |
| health_survey | 2,385,584 | 790.2 | 786.5 | 59.2 | 58.1 |
| storm_tracks | 588,400 | 41.1 | 41.3 | 8.4 | 8.4 |
| stock_returns | 5,229,804 | 337.7 | 337.9 | 21.0 | 21.2 |
| electricity | 375,128 | 78.8 | 78.3 | 8.1 | 7.9 |
| clinical_trial | 707,268 | 596.2 | 595.4 | 103.3 | 104.0 |
| health_records | 1,933,829 | 264.1 | 264.1 | 82.4 | 81.0 |
| bike_trips | 946,522 | 108.6 | 107.5 | 28.4 | 27.8 |
| commutes | 847,190 | 277.6 | 275.0 | 81.0 | 72.5 |
| covid | 2,844,731 | 268.6 | 271.3 | 49.3 | 50.1 |
| email_network | 1,068,237 | 126.5 | 124.4 | 9.0 | 9.1 |
| growth_panel | 1,970,210 | 139.6 | 139.4 | 4.7 | 4.5 |
| baseball | 2,448,726 | 489.2 | 490.0 | 90.7 | 91.5 |
| digits | 6,111,753 | 345.3 | 359.9 | 48.6 | 44.3 |
| census_income | 1,617,303 | 401.5 | 407.9 | 25.3 | 24.9 |
| github_events | 2,932,082 | 196.5 | 204.0 | 75.0 | 82.8 |
| hospital_events | 191,001 | 306.2 | 311.5 | 50.4 | 48.4 |
| exchange_rates | 254,274 | 13.6 | 13.6 | 0.7 | 0.7 |
| transit_ridership | 324,524 | 56.2 | 55.9 | 3.5 | 3.6 |
| livestock | 130,310 | 9.7 | 9.7 | 2.0 | 1.9 |
| **Total** | 132,059,405 | 9,493.9 | 9,509.8 | 1,644.6 | 1,619.0 |

### When the fit comes first

These separate comparisons used the same order in both builds for
each row. The benchmark inputs and the workspace writer are unchanged.
The flight example moves `adjusted_fit` and `simple_fit` just ahead of
`predictions`, keeping the other variables in their usual order.
Changing the order also affects other encodings, so the saving within a
row can exceed the improvement over the original workspace.

| Input | Bytes before | Bytes after | Saved | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|---:|---:|
| flights, normal order | 1,862,885 | 1,862,885 | 0.00% | 750.7 | 748.1 | 163.2 | 168.7 |
| flights, fits just before predictions | 2,008,932 | 1,853,157 | 7.75% | 813.4 | 804.6 | 186.9 | 166.8 |
| diamonds holdout, normal order | 430,671 | 430,671 | 0.00% | 102.8 | 103.5 | 11.5 | 11.4 |
| diamonds holdout, fit before held-out table | 430,765 | 258,454 | 40.00% | 107.0 | 105.4 | 11.3 | 11.6 |

The holdout is separate from the benchmark's `diamonds` workspace.
It exercises polynomial contrasts for ordered factors. To reproduce
the two orders, build the following objects and serialize
`list(held = held, training = training, fit = fit)` and
`list(training = training, fit = fit, held = held)` in compact mode.

```r
training <- ggplot2::diamonds[seq(1L, nrow(ggplot2::diamonds), by = 2L), ]
held <- ggplot2::diamonds[seq(2L, nrow(ggplot2::diamonds), by = 2L), ]
fit <- lm(price ~ carat + cut + color + depth + table, data = training)
held$prediction <- predict(fit, newdata = held)
```
