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
forcing promises still applies. If a wrap method could register another
wrapper for the fit or coefficients, the writer waits until it has
written the coefficients themselves before using them. In particular,
if any wrapper is registered, a table that precedes a classed fit
cannot use its coefficients. A wrapper for an unrelated class could
register one for the fit later in the same write.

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

We compared compact mode at `1257a3e2` and `1e73de0a` on an Apple M4
Pro with R 4.6.1 and its reference BLAS. We installed the builds in
separate libraries and ran this command from the second checkout.

```sh
Rscript --vanilla tools/compare-builds.R --modes=compact --runs=5 \
  --output=build/ordered.csv build/before build/ordered
```

The script writes each workspace in memory as a named list in workspace
order. Builds alternate in one process. The table reports the fastest
save and load in milliseconds for each build. Times in the last row
sum those minima. Each binding in all 29 workspaces serialized to the
same bytes in R before and after both round trips.

| Workspace | Bytes before | Bytes after | Saved | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|---:|---:|
| flights | 1,862,885 | 1,707,138 | 8.36% | 697.3 | 688.8 | 147.1 | 143.9 |
| flight_models | 4,620,359 | 4,620,359 | 0.00% | 846.8 | 850.5 | 177.7 | 167.8 |
| flight_tables | 2,103,942 | 2,103,942 | 0.00% | 580.8 | 579.4 | 140.3 | 139.4 |
| diamonds | 6,509,970 | 6,509,970 | 0.00% | 524.0 | 524.2 | 31.8 | 31.9 |
| air_temperature | 5,079,985 | 5,079,985 | 0.00% | 304.7 | 302.2 | 18.6 | 18.4 |
| shakespeare | 7,018,168 | 7,018,168 | 0.00% | 225.5 | 226.0 | 92.8 | 93.6 |
| portfolio | 28,780,135 | 28,780,135 | 0.00% | 42.2 | 41.7 | 9.3 | 9.3 |
| rna_seq | 17,310,767 | 17,310,767 | 0.00% | 307.4 | 308.0 | 132.3 | 136.1 |
| microarray | 12,374,915 | 12,374,915 | 0.00% | 19.9 | 19.7 | 4.5 | 4.8 |
| single_cell | 13,491,402 | 13,491,402 | 0.00% | 872.6 | 858.9 | 40.9 | 41.2 |
| health_survey | 2,385,584 | 2,385,584 | 0.00% | 751.5 | 754.7 | 55.5 | 55.8 |
| storm_tracks | 588,400 | 588,400 | 0.00% | 39.4 | 38.9 | 8.0 | 7.9 |
| stock_returns | 5,229,804 | 5,229,804 | 0.00% | 322.8 | 323.6 | 19.3 | 20.1 |
| electricity | 375,128 | 375,128 | 0.00% | 73.3 | 73.0 | 7.5 | 7.6 |
| clinical_trial | 707,268 | 707,268 | 0.00% | 547.5 | 549.7 | 98.3 | 101.4 |
| health_records | 1,933,829 | 1,933,829 | 0.00% | 249.4 | 251.4 | 75.5 | 75.2 |
| bike_trips | 946,522 | 946,522 | 0.00% | 100.8 | 101.4 | 22.3 | 22.2 |
| commutes | 847,190 | 847,190 | 0.00% | 254.7 | 253.9 | 65.0 | 64.7 |
| covid | 2,844,731 | 2,844,731 | 0.00% | 234.0 | 232.4 | 42.2 | 42.2 |
| email_network | 1,068,237 | 1,068,237 | 0.00% | 105.0 | 106.0 | 8.1 | 8.2 |
| growth_panel | 1,970,206 | 1,970,206 | 0.00% | 131.0 | 132.1 | 4.3 | 4.3 |
| baseball | 2,448,726 | 2,448,726 | 0.00% | 457.8 | 457.0 | 84.8 | 85.1 |
| digits | 6,111,753 | 6,111,753 | 0.00% | 316.3 | 316.4 | 40.1 | 40.2 |
| census_income | 1,617,303 | 1,617,303 | 0.00% | 350.9 | 351.9 | 22.1 | 22.2 |
| github_events | 2,932,082 | 2,932,082 | 0.00% | 136.6 | 137.1 | 54.7 | 55.1 |
| hospital_events | 191,001 | 191,001 | 0.00% | 279.6 | 281.1 | 44.2 | 45.4 |
| exchange_rates | 254,274 | 254,274 | 0.00% | 12.9 | 12.8 | 0.6 | 0.6 |
| transit_ridership | 324,524 | 324,524 | 0.00% | 52.3 | 51.8 | 3.3 | 3.2 |
| livestock | 130,310 | 130,310 | 0.00% | 8.7 | 8.9 | 1.8 | 1.8 |
| **Total** | 132,059,400 | 131,903,653 | 0.12% | 8,845.6 | 8,833.7 | 1,452.9 | 1,449.5 |

The two predictions in `flights` accounted for all 155,747 bytes saved.
Total save and load times each changed by less than 0.3%. The small
timing differences are within run-to-run variation.

A separate file check using `rws_save()` with the switch off and on
gave 1,862,870 and 1,707,123 bytes. The 15-byte difference from the
table above is the difference between bindings and a named list.
Loading both files preserved the prediction columns bit for bit.
The fit in `electricity` uses transformations of temperature and time
that the search does not evaluate.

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

It fell from 430,671 to 258,360 bytes (40.0%). Save time was 99.3 and
98.0 ms, and load time was 11.0 and 10.9 ms. Both builds passed the
same round-trip check. This example is outside the 29-workspace totals.
