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
stops at 16 MiB of name and label comparisons across all fits. It
compares each distinct label in a sample once per suffix. After a
match, the separate portability check counts repeated
strings once per column. It declines replay above 4,096 distinct strings
in a column or 16 MiB of text across the columns it checks. The search
can miss a rare category, an evicted key, transformed terms, interactions
or a sum in a different order.

The writer starts retaining extra shared string vectors for prediction
only after it has written eligible coefficients. A character vector
written earlier on its own may have no entry in the history when a
table refers to it. Such a table can miss replay even if it follows
the fit. This avoids copying strings' pointers at callbacks solely for
a fit the writer might never encounter.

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

We compared compact mode at `1257a3e2` and `cdad13be` on an Apple M4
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
loads in milliseconds. The total sums those minima. Other tests ran
during part of the comparison. Small timing differences are inconclusive.
Every binding serialized to the same bytes in R before and after both
round trips.

### Standard workspace order

All 29 workspaces stayed the same size. In `flights`, the prediction
table goes out before either fit. A separate run of just that workspace
gave the same size. With `rws_save()`, the two files with replay disabled
and enabled were byte-for-byte identical at 1,862,870 bytes. Saving
the bindings directly takes 15 fewer bytes than saving the named list.

| Workspace | Bytes in both builds | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|
| flights | 1,862,885 | 746.0 | 733.1 | 161.6 | 155.0 |
| flight_models | 4,620,359 | 896.2 | 895.3 | 195.6 | 185.6 |
| flight_tables | 2,103,942 | 618.0 | 617.2 | 152.5 | 152.3 |
| diamonds | 6,509,970 | 554.7 | 555.5 | 34.5 | 33.2 |
| air_temperature | 5,079,985 | 319.6 | 318.9 | 19.6 | 19.4 |
| shakespeare | 7,018,168 | 253.4 | 264.3 | 114.8 | 115.5 |
| portfolio | 28,780,135 | 45.0 | 44.6 | 9.7 | 9.9 |
| rna_seq | 17,310,767 | 334.7 | 328.7 | 165.1 | 156.0 |
| microarray | 12,374,915 | 21.0 | 21.0 | 4.6 | 4.7 |
| single_cell | 13,491,403 | 903.9 | 907.9 | 41.4 | 43.2 |
| health_survey | 2,385,584 | 797.5 | 795.3 | 60.4 | 59.7 |
| storm_tracks | 588,400 | 41.7 | 41.7 | 8.6 | 8.5 |
| stock_returns | 5,229,804 | 326.8 | 328.4 | 20.7 | 20.5 |
| electricity | 375,128 | 74.4 | 74.5 | 7.6 | 7.7 |
| clinical_trial | 707,268 | 554.8 | 555.0 | 96.9 | 102.9 |
| health_records | 1,933,829 | 250.9 | 252.1 | 77.3 | 77.2 |
| bike_trips | 946,522 | 101.5 | 102.9 | 22.4 | 22.4 |
| commutes | 847,190 | 262.7 | 264.9 | 68.3 | 69.4 |
| covid | 2,844,731 | 244.2 | 245.3 | 44.7 | 44.8 |
| email_network | 1,068,235 | 115.8 | 114.5 | 8.6 | 8.7 |
| growth_panel | 1,970,212 | 137.1 | 137.9 | 4.7 | 4.6 |
| baseball | 2,448,726 | 480.3 | 477.5 | 89.3 | 89.2 |
| digits | 6,111,753 | 329.2 | 329.1 | 42.6 | 42.8 |
| census_income | 1,617,303 | 360.7 | 360.6 | 22.4 | 22.7 |
| github_events | 2,932,082 | 142.3 | 144.5 | 59.9 | 60.9 |
| hospital_events | 191,001 | 284.4 | 284.6 | 45.7 | 45.1 |
| exchange_rates | 254,274 | 13.1 | 13.0 | 0.7 | 0.6 |
| transit_ridership | 324,524 | 53.5 | 54.0 | 3.5 | 3.5 |
| livestock | 130,310 | 9.0 | 9.3 | 1.9 | 1.9 |
| **Total** | 132,059,405 | 9,272.7 | 9,271.5 | 1,585.6 | 1,567.8 |

### When the fit comes first

These separate comparisons used the same order in both builds for
each row. The benchmark inputs and the workspace writer are unchanged.
The flight example moves `adjusted_fit` and `simple_fit` just ahead of
`predictions`, keeping the other variables in their usual order.
Changing the order also affects other encodings, so the saving within a
row can exceed the improvement over the original workspace.

| Input | Bytes before | Bytes after | Saved | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|---:|---:|
| flights, normal order | 1,862,885 | 1,862,885 | 0.00% | 709.7 | 706.4 | 150.9 | 160.3 |
| flights, fits just before predictions | 2,008,932 | 1,853,157 | 7.75% | 833.8 | 827.4 | 185.6 | 169.3 |
| diamonds holdout, normal order | 430,671 | 430,671 | 0.00% | 104.9 | 104.8 | 11.4 | 11.4 |
| diamonds holdout, fit before held-out table | 430,765 | 258,454 | 40.00% | 104.8 | 103.1 | 11.3 | 11.5 |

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
