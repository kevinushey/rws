# Rows or columns of an earlier matrix

A training set, a test set and a subset of samples are rows or columns
of a matrix that the workspace also holds. All three compressed modes
can write such a matrix as a selection of the earlier one's lines
([#460](https://github.com/kevinushey/rws/issues/460)). Set
`RWS_MATRIX_SELECTIONS=0` to skip the search.
Readers need no switch. A file sets feature bit 41 only when it contains
a selection, so older readers reject such a file before restoring any
bindings. A selection of a source over 24 MiB sets bit 31 as well.

[Row maps](row-maps.md) do the same for the columns of a data frame.
They match columns by name and share one map among them. A matrix is
one vector, so it needs neither.

## Finding a selection

The matrix is an integer or double vector of at least 1,024 elements
with two dimensions of at least two each, outside a `data.table`. Its
source is an earlier literal of that kind and type in the
[history of row maps](row-maps.md#history-and-memory), kept whole: with
the same number of columns and at least as many rows, or the same
number of rows and at least as many columns, and at most 524,288 of
the lines selected from. The writer tries the newest such literal
first, its rows before its columns.

Rows are fingerprinted as for a row map, one column at a time, and
matched the same way: in order, or through a hash table for rows in
another order or rows that repeat. Columns are contiguous in memory and
each is hashed whole. A first look hashes only the first element of
every row, or the first eight of every column, which rules out an
unrelated matrix after one pass over a single column. At most four
candidates get past that. Where rows have 64 elements or more, a second
look hashes 16 of them, from columns spread over the matrix: it tells
most matrices of zeros and ones apart, which every first look finds
alike. Only then are whole lines hashed. A match is verified byte for
byte, so signed zeros and the bits of each `NaN` count.

Fast mode skips a source of more than 32 times the elements of the
matrix. So small a part of its source saves little next to what the
source takes, and a look through the source can take longer than writing
the matrix does.

The selection is written as a bitmap of the source's lines when they
are taken in order, and as the number of each line otherwise, or when
the lines are so few that their numbers take less than the bitmap. It
replaces the matrix only if it costs less than the ordinary blocks,
which are measured with the predictors they would be written with, and
only until they are the larger. A small matrix of constants, whose
blocks are a few bytes, stays as it is.

## Format

The marker (the largest unsigned 64-bit integer minus nine) takes the
place of the length. It is followed by the slot of the source in the
history of row maps, a mode byte, and two varints: the number of lines
selected, and the extent that the two matrices share, which is the
number of columns when the lines are rows and of rows when they are
columns. The mode is 1 for a bitmap and 2 for line numbers, plus 4 when
the lines are columns. A bitmap has one bit for each line of the source.
Line numbers are zero-based 32-bit integers in ordinary numeric blocks.
The attributes follow as usual, so the result has its own dimensions
and dimnames.

The reader divides the length of the source by the shared extent to
find its lines. It checks the slot, the type, that the source was kept
whole, the counts, and every bit or line number, and copies the lines
into a new vector.

The result is a literal to the histories of payloads, of numeric
prediction, of columns, derived columns and row maps, and of
[column contexts](contexts.md#the-history-of-keys), as a matrix written
through a [row dictionary](matrix-rows.md) is. A later copy or
[transpose](matrix-transpose.md) of it is a reference to it, and it can
be the source of another selection. Like that matrix, it takes no slot
in the history of [missing masks](missing-masks.md).

## History and memory

A source has to be in the history of row maps when its selection is
written: one of the last 32 integer or double literals of at least
1,024 elements, within 48 MiB. A literal over 24 MiB counts 24 MiB, and
keeps up to 64 MiB of itself: one over 64 MiB is no source, and the
reader keeps more than the first 24 MiB of one only in a file that sets
bit 31 (#457). The writer keeps that history from the first matrix of up
to 24 MiB that could be a source, as it does from the first eligible
data frame: two larger ones would fill it. Until then it keeps the 16
keys and 24 MiB of [derived columns](columns.md), if they are on, which
see the same keys either way, and of which the newest can still be the
source of the next matrix. Fast mode has no derived columns, and with
`RWS_DERIVED=0` the other modes have none either. The writer then keeps
nothing before that matrix, and one over 24 MiB is a source only after a
smaller one, or in the other modes a data frame.
The reader keeps the longer history from the start of a file that sets
bit 41.

Neither side copies a source to hold it. The writer's keys stay in the
vectors being written until a callback, and the reader's in the vectors
it has read until it gives one to other code: see
[columns.md](columns.md#costs-and-limits). A file whose only use of the
history is a selection can so cost a reader up to 48 MiB of copies from
its first handover on, or up to 128 MiB if it sets bit 31. Before a
callback the writer copies no more than the first 24 MiB of each key,
so a source of up to 24 MiB stays one, and a larger one is no source
after it.

An interrupt is a callback, and a write to a file in fast mode can look
for one between the blocks of a vector. It puts that off until the
vector is done if a key can hold all of it, as balanced and compact modes
do for every vector: R code that handled the interrupt could change the
vector, whose first blocks the reader would have from before the change
and whose key the writer would have from after it. Longer vectors are
still interrupted between blocks.

The writer's search takes scratch space for a hash of each line of the
source and of the matrix, a lookup table and the line numbers: at most
14 MiB, for a source of 524,288 lines. The reader needs the line
numbers, at most 2 MiB, and a bitmap of at most 64 KiB.

## What it does not find

- A source that has left the history. In the rna_seq workspace of
  `tools/workspaces.R` the counts of the filtered data set are 22,369
  of the 63,677 rows of the counts it was made from. As two matrices in
  a list they take 246,571 bytes instead of 442,118. In the workspace
  55 other numeric vectors are written between them, and the second
  matrix is written in full, in 201,921 bytes.
- A source over 64 MiB, or one over 24 MiB with a callback between it
  and its selection, such as R's serializer for a compiled function.
  In the digits workspace `x_train` and `x_test` are rows of `x`, which
  is 62.7 MB, and nothing between them calls out: as selections of it
  (#457), they took the compact file from 13,302,239 to 9,431,426 bytes,
  and its save from 554 to 341 ms.
- A selection of both rows and columns, or of a data frame's columns.
- A smaller layout of the same matrix. The selection is compared with
  the ordinary blocks only, so one that beats them is written even
  where a row dictionary would be smaller still. That takes a matrix
  with few distinct rows, and the two then cost about the same: half
  the rows of a QR matrix with 52 distinct rows, in sampled order, took
  18,947 bytes as line numbers and 18,238 as a dictionary. In order,
  the same rows took 189 bytes as a bitmap.

## Measurements

Compact mode at `8c1d54a` and with selections, alternated in one
process by `tools/compare-builds.R` on Apple silicon with R 4.6.1. Times
are the fastest of nine runs in milliseconds.

Of the 28 workspaces of `tools/workspaces.R`, two change. The other 26
keep their bytes, as all 28 do in balanced mode, and the round trip of
each is identical. Together the compact workspaces went from 246.13 MB
to 233.16 MB (5.3% smaller), and their saves from 12.05 to 12.01
seconds, with no save more than 1.5% slower.

| Workspace | Selections | Before | After | Saved | Save ms | Load ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| stock_returns | `train` and `test`, rows of `returns` | 20,511,459 | 14,158,827 | 31.0% | 415 → 389 | 14.7 → 11.1 |
| microarray | the B-cell samples, columns of all 128 | 18,987,430 | 12,375,737 | 34.8% | 27.4 → 23.9 | 7.6 → 6.2 |

In microarray the selected matrix has a copy and a transpose, which
were references to it before and still are. Peak resident memory of a
fresh R process that saves or loads either workspace stayed within
3 MiB: 352 MiB to save stock_returns and 172 MiB to load it, 469 and
182 MiB for microarray.

The matrix of the issue, 20,000 by 100 normal draws, with one or two
matrices taken from it:

| Taken from it | Before | After | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| The first 16,000 rows | 25,419,114 | 14,123,030 | 44.4% | 35.8 → 22.6 | 7.5 → 4.4 |
| The first 60 columns | 22,595,160 | 14,123,028 | 37.5% | 31.7 → 21.8 | 6.5 → 4.3 |
| 16,000 rows in sampled order, and the rest | 28,243,446 | 14,153,769 | 49.9% | 40.6 → 25.3 | 8.4 → 5.2 |
| 30 columns in sampled order | 18,359,211 | 14,123,048 | 23.1% | 27.2 → 22.0 | 5.2 → 4.1 |

Every matrix pays for the search, so these are sets of 30 matrices
that it has to look at. Each was measured in both orders of the two
builds, and the change is the geometric mean of the two ratios. Two
copies of one build differ by 1% to 3% on such saves.

| Matrices | Bytes | Save ms | Change |
| --- | ---: | ---: | ---: |
| 2,000 by 100 doubles, unrelated | 42,369,011 | 314 → 318 | +1.1% |
| 2,000 by 100 zeros and ones, unrelated | 753,919 | 880 → 892 | +1.1% |
| 100 columns of doubles, 3,900 down to 1,000 rows, unrelated | 51,896,325 | 87 → 88 | +1.4% |
| The first 1,500 rows of one matrix, each with one value changed | 2,484,457 | 148 → 156 | +6.2% |
| Bootstrap resamples of the rows of one matrix | 28,754,733 → 1,498,304 | 590 → 77 | |

Unrelated doubles fail the first look, at their first row, before any
lookup table is built. Zeros and ones pass it, as every first element
is in the source. When this was measured there was no second look, and
four candidates had whole rows hashed for each matrix. The edited copies
still do, and differ from their source in the last column. The resamples
loaded in 2.8 ms instead of 19.4.

The first look still reads one column of each candidate, however small
the matrix it is for. A 524,288 by 2 integer matrix followed by 31
unrelated matrices of 512 by 2 took 36 ms to save instead of 26. A
candidate stays in the history for at most the 31 numeric vectors of
1,024 elements or more that follow it, which bounds what one matrix
can cost those after it.

### Fast mode

Fast mode looks for selections since the
[scorecard](codec-scorecard.md) of 24 December 2026. Of the 29
workspaces, the same three change as in the other modes. Times are the
fastest of 25 saves to a file and of 25 loads, with the switch off and
on, on R 4.6.1 and an Apple M4 Pro:

| Workspace | Before | After | Saved | Save ms | Load ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| digits | 14,969,943 | 10,331,844 | 31.0% | 195.4 → 116.1 | 50.1 → 33.0 |
| stock_returns | 21,890,730 | 15,448,711 | 29.4% | 44.2 → 38.2 | 15.8 → 12.2 |
| microarray | 19,033,879 | 12,394,451 | 34.9% | 11.0 → 9.7 | 6.2 → 4.9 |

Peak resident memory of a fresh R process that saves or loads one of
them stayed within 1 MiB of what it was without selections.

Fast mode spends less on the rest of a matrix, so a search that finds
nothing shows more. These are the sets above, and the 524,288 by 2
matrix with 31 of 512 by 2 after it:

| Matrices | Save ms | Change |
| --- | ---: | ---: |
| 2,000 by 100 doubles, unrelated | 26.9 → 28.8 | +7% |
| 2,000 by 100 zeros and ones, unrelated | 10.3 → 13.7 | +33% |
| 100 columns of doubles, 3,900 down to 1,000 rows, unrelated | 33.8 → 35.4 | +5% |
| The first 1,500 rows of one matrix, each with one value changed | 21.3 → 31.6 | +48% |
| Bootstrap resamples of the rows of one matrix | 83.3 → 28.2 | −66% |
| 524,288 by 2 integers, then 512 by 2 | 1.4 → 1.6 | +19% |

Without the second look, zeros and ones took twice as long as with the
switch off, and without the limit on the size of a source the last set
took 61 ms.
