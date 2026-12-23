# The product of an earlier matrix

The scores of a principal component analysis are the data times the
rotation, and a workspace that keeps a `prcomp()` fit usually keeps the
data too. Compact mode can write such a matrix as the product it is,
which the reader computes again
([#644](https://github.com/kevinushey/rws/issues/644)). Set
`RWS_PRODUCTS=0` to skip the search, and `RWS_PRODUCTS=1` to search in
balanced mode too: [the measurements](#measurements) say why it does
not by itself. Fast and uncompressed writes never search.
Readers need no switch. A file sets feature bit 53 only when it contains
a product, so older readers reject such a file before restoring any
bindings. A product of a source or a factor over 24 MiB sets bit 31 as
well.

[QR replay](qr-replay.md) does the same for the QR matrix of a linear
model, and shares the arithmetic.

## Why the reader gets the same bits

`prcomp()` centres its data with `scale()`, which subtracts a center
from each column with `sweep()` and then, if asked to, divides each
column by a scale. Every subtraction and division is rounded once, on
every platform. It then keeps `x %*% rotation` as `x`. `princomp()`
computes its `scores` the same way, and keeps the center and the scale
that it used.

R multiplies with the BLAS routine `dgemm`. The reference BLAS, which is
the one R comes with, starts each column of the result at zero and adds
one column of the first matrix at a time, each times one element of the
second:

```
y[i, j] <- y[i, j] + rotation[l, j] * x[i, l]    for l in 1, 2, ...
```

The steps of one element happen in that order whichever loop is the
outer one, so a reader that repeats them gets the same doubles, provided
that it rounds each as the BLAS did. Compilers fuse the multiplication
and the addition on arm64 and do not on x86-64, so the stream says which
it was, as that of a replayed QR matrix does, and the reader uses the
same checked loops (`rws_product_rows()` in `src/rws-qr.c`). A processor
without FMA instructions computes fused steps with integer arithmetic.
A build whose arithmetic is not exact, such as one compiled with
`-ffast-math`, writes no product and refuses to read one.

A BLAS that sums in another order gives other last bits. The writer
compares every element of its own product with the matrix, so such
scores are written as the blocks they would have been: see
[Other BLAS](#other-blas). `%*%` takes a loop of R's own, with
accumulators of extended precision, when either matrix has a `NaN` or
`NA`. A product with a `NaN` in it is never taken for the matrix,
because the sign and payload of a computed `NaN` are the processor's.

## What the writer looks for

The matrix is a double vector with two dimensions, at least 1,024 rows
and from two to 4,096 columns, outside a `data.table`. The writer
looks for three things.

- **The source** is an earlier integer or double matrix with as many
  rows, in the [history of row maps](row-maps.md#history-and-memory) and
  kept whole. The newest four that have a factor are tried.
- **The factor** has a row for each column of the source and the columns
  of the result. It is one of the three newest double literals of that
  length in the same history, or else a double vector of that length
  that the list of the matrix wrote before it, which the product then
  carries. `prcomp()` returns the rotation just before the scores, so it
  is a key if it has 1,024 elements, and is carried if it has fewer. A
  square source can be its own factor.
- **A center and a scale** are double vectors with an element for each
  column of the source, written before the matrix in the same list. Up
  to four are tried in every
  pairing, starting with neither, since `prcomp()` keeps its standard
  deviations in a vector of that length too. The product carries the
  ones it uses.

What a product carries is a copy of what the file already holds. Only
the elements that the list has written count, and `prcomp()` and
`princomp()` return everything that their scores need before the
scores. A vector whose class has a [wrapper](../man/rws_wrappers.Rd)
does not count: the file holds what the wrapper returned of it. One
that is yet to be written could still get a wrapper, so the rule needs
no look at its class. A vector counts if it is not ALTREP, or is one of
R's own wrappers around such a vector: `princomp()` returns its
loadings in one. Nothing in the search runs R code. A list of more than
64 elements is not looked at: a fit is a short list, and every matrix
of a long one would look at all of it.

A reader refuses a vector of more bytes than its input can expand to,
which is 65,536 times its size, and a product takes the same few bytes
however large it is. So a matrix is no product if it has more bytes
than 65,536 times what the writer has sent on its way so far. Scores
are no wider than their data and stay far below that. The product of
two constant matrices can exceed it, and is written as blocks.

Each candidate is first computed for two columns of 16 rows, and then
for the other columns of those rows, which rules out an unrelated matrix
at next to no cost. For one that passes, the ordinary blocks are
measured with the predictors they would be written with, and only until
they exceed what the product writes. A candidate that takes more than
the blocks is passed over for the next one, which may carry less.
A product that is found is then the rival of the wide layout and of
the [row dictionaries](matrix-rows.md), as a replayed QR matrix is of
the dictionaries: scores with equal columns or a few distinct rows can
take less that way than a product that carries its factor. Then every row is
computed, in bands of at most 1,024 rows, and compared in every bit:
fused steps first, then steps that round twice. A product replaces the
matrix only if all of it matches. It carries no corrections, as a
replayed QR matrix does for the rows that differ: every product
[measured](#other-blas) either matched in every element or differed in
nearly all of them.

Computing the rows takes as long as reading them will, and runs inside a
literal, where the writer takes no interrupt. So the trial looks for one
between bands, ends when it sees one, and leaves the matrix to be
written as it is.

## Order of a workspace

A source has to be written before its product. `rws_save()` writes
bindings in the order of their names, [tables first](row-maps.md#order-of-a-workspace),
and `pca` sorts before the `x` it was computed from. So a list that
holds a double matrix after a double vector that could be its factor,
for a top-level matrix with as many rows, is written right behind that
matrix. Both matrices have at least two columns, as a source and a
product do. Nothing else moves, and `rws_load()` returns the names in the
order it always did. With `RWS_PRODUCTS=0`, and in the modes that do
not search, the order is the one it was.
Only lists of at most 64 elements that hold a double matrix of 1,024
rows or more are held against the matrices, so the look costs a
workspace of many variables next to nothing. A matrix whose class has a
wrapper is no source, as a vector with one is no factor. A workspace of
many such lists and many matrices looks at 2^24 of their vectors, from
the last name on, and leaves the lists it has not come to in the order
of their names.

Inside a list, `rws_write()` and `rws_serialize()` keep the order of the
elements, so the data has to come before the fit.

## Format

The marker (the largest unsigned 64-bit integer minus 16) takes the
place of the length of a double vector. It is followed by

- the rows and the columns of the result, as varints;
- a flags byte: 1 if the steps are fused, 2 for a center, 4 for a scale,
  8 if the factor is a key;
- the slot of the source in the history of row maps;
- the factor: its slot in that history, or its doubles, column by
  column;
- the center, if any, and then the scale: a double for each column of
  the source;
- the XXH64 of the bytes of the result, with seed 0.

Carried doubles are ordinary numeric blocks, each vector starting a
block. The attributes follow as usual, so the result has its own
dimensions and dimnames.

The reader divides the length of the source by the rows to find its
columns. It checks the flags, both slots, that each key was kept whole,
that the factor is doubles of the right length, and the dimensions
against the source and against what the input could hold. It allocates
the carried doubles and 32 KiB of working space, computes the result in
bands, looking for an interrupt after each, and compares the hash. A
machine that cannot compute the steps exactly refuses the file, with
the error that a replayed QR matrix gives.

The result is a literal to the histories of payloads, of numeric
prediction, of columns, derived columns and row maps, and of
[column contexts](contexts.md#the-history-of-keys), as a
[matrix selection](matrix-selections.md) is. A later copy or
[transpose](matrix-transpose.md) of it is a reference to it, and it can
be the source of a selection or of another product. It takes no slot in
the history of [missing masks](missing-masks.md).

## History and memory

Sources share the history of matrix selections, with
[its limits](matrix-selections.md#history-and-memory): the last 32
integer or double literals of at least 1,024 elements, within 48 MiB,
where a literal over 24 MiB counts 24 MiB and one over 64 MiB is no
source. The writer keeps that history from the first matrix of up to
24 MiB that could be a source, with either trial on, and the reader
keeps it from the start of a file that sets bit 53. After a callback the
writer has only the first 24 MiB of a key, so a larger source or factor
is none from then on.

The writer's trial takes scratch space for one band of the result and
the working space: at most 2 MiB, for a result of 4,096 columns, and
32 KiB. Peak resident memory of a
fresh R process that builds and saves the digits workspace in compact
mode stayed at 462 MiB, and that of one that loads it went from 222 to
223 MiB.

## What it does not find

- What `predict()` makes of new data, written apart from its model. In
  the digits workspace `test_scores` is `x_test`, centred, times the
  rotation: 2,000 by 50 doubles, about 0.7 MB. The center and the
  rotation are elements of `pca`, not of the workspace, so the writer
  has no vector to try. A fit with `center = FALSE` has none to find,
  and its predictions are products of the new data and the rotation
  where both were written before them.
- Scores whose data is not a matrix in the file: a data frame given to
  `prcomp()`, a formula, a subset taken in the call, or data that was
  removed before the save.
- Scores in a list written before their data. `rws_save()` moves a
  top-level list only.
- Scores that come before their rotation, center or scale in their
  list.
- A result of one column, such as `prcomp(x, rank. = 1)$x`, or the
  linear predictor of a model. R computes those with `dgemv`, in the same
  order, and the kernel computes them, but a vector has no rows to find
  its source by.
- A source that has left the history, one over 64 MiB, or one over
  24 MiB with a callback between it and the product.
- A product that another BLAS summed in another order, or one with a
  `NaN`.
- A factor of fewer than 1,024 elements is written twice: as the
  rotation and with the product. It is smaller than the scores by the
  ratio of the columns of the data to the rows.

## Measurements

Main at `cab96e49` and this trial, alternated in one process by
`tools/compare-builds.R` on Apple silicon (M4 Pro) with R 4.6.1 and its
own BLAS. Times are the fastest of seven runs in milliseconds.

Of the 29 workspaces of `tools/workspaces.R`, digits changes in compact
mode. The other 28 keep their bytes there, all 29 keep them in balanced
mode, and the round trip of each is identical. rna_seq also has a
`prcomp()` fit, of 8 samples by 22,369 genes: its scores are 8 by 8, and
its 1.4 MB are the rotation.

| digits | Before | After | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Compact | 8,925,160 | 6,111,752 | 31.5% | 345 → 369 | 16 → 42 |

The script writes one list for both builds, in the order of the newer
one. The files that each build's `rws_save()` wrote of the workspace,
each in its own order, went from 8,922,558 to 6,109,152 bytes.

`pca$x` is 8,000 by 50, from 784 columns of pixels: 314 million steps,
which take 25 ms. `prcomp()` itself took 7.6 seconds.

Against the limits of the [scorecard](codec-scorecard.md), over all 29
workspaces:

| Mode | Saved | Cost (ms/MiB) | Save p95 | Load | Limits |
| --- | ---: | ---: | ---: | ---: | --- |
| Compact | 1.80% | 29.1 | 1.9% | 2.6% | 250 ms/MiB, 5%, 25% |
| Balanced | none | | 1.6% | 0.0% | |

The cost is the extra time of one save and one load of every workspace
for each MiB saved, and the save is the 95th percentile over the
workspaces that keep their bytes, which do nothing new past a look at
the keys of the history: both include the noise of 58 measurements,
and balanced mode has only that. Digits alone costs 19 ms for each MiB
it saves, half of it in the save and half in the load.

### Why balanced mode does not search

A run of an earlier build of this trial (`2e1dc05b`, against main at
`e0632a9c`), which searched in both modes and ordered a workspace for a
product in both, gave for digits in balanced mode:

| digits | Before | After | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Balanced, searching | 10,331,247 | 7,517,880 | 27.2% | 127 → 153 | 35 → 60 |

Over the 29 workspaces that was 1.47% saved at 14.9 ms/MiB, 21.8 and
19.4 in two earlier runs, with a save percentile of 2.7% and loads 2.4%
longer, against limits of 25 ms/MiB, 3% and 5%. The 19 ms/MiB of the one
workspace with a product leave little room under 25, and its load took
72% longer, for a kind of fit that few workspaces have. Compact mode
allows 250 ms/MiB and loads 25% longer. `RWS_PRODUCTS=1` gives balanced
mode the search and the order.

Other fits, as a list of the data and the fit. The data is 8,000 by 100
doubles of eight factors and noise unless the row says otherwise.
Compact mode, fastest of nine:

| Fit | Before | After | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `prcomp(x)` | 11,403,437 | 5,784,898 | 49.3% | 19 → 18 | 3.7 → 8.8 |
| `prcomp(x, rank. = 20)` | 6,856,357 | 5,728,511 | 16.4% | 12 → 12 | 2.1 → 3.4 |
| `prcomp(x, scale. = TRUE, rank. = 5)` | 6,003,516 | 5,723,276 | 4.7% | 10 → 11 | 1.8 → 2.3 |
| `prcomp(x, center = FALSE, rank. = 5)` | 6,000,524 | 5,720,187 | 4.7% | 10 → 11 | 1.8 → 2.1 |
| Four of its columns, scaled | 455,029 | 229,177 | 49.6% | 1 → 1 | 0.1 → 0.1 |
| 8,000 by 40 integer counts | 2,472,200 | 193,858 | 92.2% | 13 → 11 | 1.1 → 1.6 |
| 200,000 by 10 doubles | 28,241,273 | 14,122,145 | 50.0% | 46 → 28 | 8.8 → 7.8 |

Balanced mode with `RWS_PRODUCTS=1` wrote the same bytes to within 100,
and its saves took from 5 ms less to 4 ms more. The scores of
`princomp(x)` and of
`princomp(x, cor = TRUE)` on 4,000 by 40 decimals took a list of the
data and the fit from 1,408,656 to 272,890 bytes and from 1,402,619 to
273,459.

Every double matrix of 1,024 rows or more pays for the search. A list
of that data, a 100 by 20 matrix and 30 matrices of 8,000 by 20:

| Matrices | Bytes | Compact save ms | Balanced save ms, searching |
| --- | ---: | ---: | ---: |
| Unrelated normal draws | 39,615,101 | 86 → 83 | 38 → 39 |
| The product of the first two, with its last element changed | 6,866,150 | 88 → 145 | 51 → 107 |

Unrelated matrices fail in two columns of their first 16 rows. Five
square ones of 1,024 rows after four vectors of 1,024 elements, where
each matrix could be the source and the factor of every later one with
any of the vectors as a center and a scale, took 267 → 278 ms in
compact mode, and 26 → 36 in balanced mode with the search.

Near misses cost more. The matrices of the second row match until the
last row, so each is computed whole and then written as it was: 1.9 ms
for a matrix of 1.3 MB, which is the most a matrix can cost for one
candidate.

## Other BLAS

`tools/product-blas.R` writes five fits with and without the product,
and `.github/workflows/blas.yaml`, started by hand, runs it and the
tests with each of several BLAS libraries on Linux. A probe computed
17 products with R 4.6.1 on macOS arm64 (Apple M4 Pro) and on Windows
x86-64 (AMD Ryzen 9 5950X), and compared each with the product in the
reference order: `prcomp()` with its defaults, with `rank.`, `tol`,
`scale.` and `center = FALSE`, on doubles, decimals and integer counts
from 4 to 3,000 columns wide, on a data frame and through a formula,
and `predict()` on new rows.

| BLAS | Steps | Same as the reference order |
| --- | --- | --- |
| R's own, macOS arm64 | fused | all 17 |
| R's own, Windows x86-64 | rounded twice | all 17 |
| Accelerate, macOS arm64 | fused | all 16 that `dgemm` computed; `dgemv` differs in 55 of 8,000 |
| OpenBLAS 0.3.34, macOS arm64 | fused | data of up to 512 columns; nine elements in ten differ from 513 |

OpenBLAS adds the columns of the data in blocks, 512 of them for this
processor, and sums each block from zero before it adds it to the
result. Within one block that is the reference order. The rows and the
columns of the result make no difference: a direct call of its `dgemm`
with 2,000 rows matched in every element for 64 to 512 columns of data
and 2 to 512 of the result, and differed at 513 and 784. The block is
chosen for each processor.

On Linux x86-64, [a run of the workflow](https://github.com/kevinushey/rws/actions/runs/51443725676)
wrote the five fits of `tools/product-blas.R`, of data of 20, 100, 100
(scaled), 784 and 60 (scaled counts) columns:

| BLAS | Replayed | Not replayed |
| --- | ---: | --- |
| Reference 3.12.0 and 3.12.1 | 5 of 5 | |
| OpenBLAS 0.3.32 | 4 of 5 | 784 columns |
| MKL 2020.4 and oneMKL 2026.3, `MKL_CBWR=COMPATIBLE` | 4 of 5 | 784 columns |
| ATLAS 3.10.3 | 1 of 5 | 60 columns and more |
| MKL 2020.4 and oneMKL 2026.3, default | 0 of 5 | all |

OpenBLAS ran on an Intel Xeon 6973P-C and the others on AMD EPYC
processors, where MKL takes its generic code unless it is asked for
another. Where between 100 and 784 columns OpenBLAS changes its order
there was not measured.

Where the order differs, the scores take the bytes they took before,
and the tests that count on a size run only with R's own BLAS.
