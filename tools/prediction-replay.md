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

A workspace writes its largest tables first, so a fit can come after
the table that it predicted. Before writing anything, the writer looks
through the variables of a workspace, or the elements of a top-level
list, for lists with a member called `coefficients`, and copies the
named doubles. It forces no promise and calls no active binding. A fit
or a vector of coefficients that a class wrapper writes supplies none.

The copies are only hints. A prediction carries the coefficients it
uses, so the reader never needs the fit. The writer compares every byte
before it replays a column. A callback can therefore remove, replace or
change a fit after its table is written without making the prediction
wrong, and the save goes ahead. The coefficients that a prediction uses
are then in the file even if the fit is not. The saved rows need not
determine them: the coefficient of a factor level that none of the rows
has is in the file too. Set `RWS_PREDICTIONS=0` for a save that must
keep nothing of a fit that is hidden while it runs.

Names suggest an intercept, an earlier number column, or an indicator
for a string or a factor level. For ordered factors the writer also
tries the polynomial contrasts used by QR replay. It keeps the contrast
values themselves because the last bits can depend on the writer's BLAS.
A coefficient with no matching term can be left out, for instance when a
level in the training set is absent from the new rows.

Input columns come from the extended numeric keys, mapped columns and
the character history.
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

The writer retains extra shared string vectors for prediction only
when it has found eligible coefficients. This avoids copying strings'
pointers at callbacks where there is no fit to predict from. A callback
can cause a miss by copying a shared predictor. If the copy has no
column name, the writer has no way to match it to the later reference
and uses ordinary compression.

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

We compared compact mode at `1257a3e2` with this change on x86-64 Linux
with R 4.6.2 and its reference BLAS. Each build was installed in a
separate library.

```sh
Rscript --vanilla tools/compare-builds.R --modes=compact --runs=9 \
  --workspaces=flights build/before build/after
```

The script writes each workspace in memory as a named list in the order
of `rws_save()`. It alternates builds and reports the fastest save and
load in milliseconds. Every binding serialized to the same bytes in R
before and after both round trips.

| Input | Bytes before | Bytes after | Saved | Save before | Save after | Load before | Load after |
|:---|---:|---:|---:|---:|---:|---:|---:|
| flights | 1,862,891 | 1,707,138 | 8.36% | 1,366.6 | 1,382.8 | 291.6 | 299.9 |
| diamonds holdout | 430,009 | 258,318 | 39.93% | 173.1 | 168.5 | 21.4 | 21.7 |

Both predictions in `flights` replay. The files that `rws_save()` writes
shrink as much, from 1,862,873 to 1,707,120 bytes and from 430,006 to
258,315. With `RWS_PREDICTIONS=0` they are as large as before. The order
of the fit and the held-out table makes little difference: a list with
the fit first takes 258,415 bytes.

Seventeen other workspaces kept their size to the byte: `flight_models`,
`flight_tables`, `diamonds`, `shakespeare`, `portfolio`,
`health_survey`, `storm_tracks`, `electricity`, `clinical_trial`,
`bike_trips`, `email_network`, `baseball`, `digits`, `census_income`,
`github_events`, `transit_ridership` and `livestock`. The remaining 11
were not measured for this version, as their data or packages were out
of reach. The fit in `electricity` transforms temperature and time,
which the search does not evaluate.

The holdout is separate from the benchmark's `diamonds` workspace.
It exercises polynomial contrasts for ordered factors.

```r
training <- ggplot2::diamonds[seq(1L, nrow(ggplot2::diamonds), by = 2L), ]
held <- ggplot2::diamonds[seq(2L, nrow(ggplot2::diamonds), by = 2L), ]
fit <- lm(price ~ carat + cut + color + depth + table, data = training)
held$prediction <- predict(fit, newdata = held)
```
