# Sharing row selections across data frames

Balanced and compact modes look for a common selection in earlier integer
and double columns. Set `RWS_ROW_MAPS=0` to skip this trial. Fast and
uncompressed writes skip it. Readers
need no switch. A file uses feature bit 35 only when it contains a row
map, bit 36 only when it pins the sources of one, and bit 62 only when a
map takes its rows from a table of more than 524,288 rows (see below for
both), so older readers reject such a file before restoring any bindings.

## Finding a selection

For a data frame with 2 to 256 columns, match vectors without dimensions to
full-precision numeric snapshots by name and type. Try the pair of
source and target lengths with the most matches, at least two.
The source must have 1,024 to 524,288 rows, or up to 4,194,304 as a
[longer table](#longer-tables). A target may have the same number of
rows or fewer, down to 1,024.
A column that is one of R's wrappers counts as the vector inside it,
on either side, when the wrapper records nothing about that vector
(neither sortedness nor the absence of missing values) and the vector
is not ALTREP itself. The writer already writes such a wrapper as that
vector, and reading the vector runs no package code. `as.POSIXct()` of
text, `as.difftime()` and `structure()` on a long vector return such
wrappers ([#462](https://github.com/kevinushey/rws/issues/462)). In
the bike_trips workspace of [workspaces.R](workspaces.R), two such
columns of a table that the workspace also selects from took compact
mode from 2,112,320 to 1,814,287 bytes, with save and load times
unchanged; the other 27 workspaces kept their bytes. Leave other
ALTREP columns to their usual serialization path.

Combine the columns into one fingerprint per row and try to match
the target fingerprints in order. If this fails, use a hash table to
find a permutation, allowing repeated rows. If neither works, try
two smaller sets of keys, taking alternate columns in case a field
has changed. Duplicate keys can hide a match. A candidate always
needs byte-for-byte verification of each column at the point where
that column is written. This also catches changes made by callbacks.

The first column using a map must cover its entire cost. Measure the
compressed cost of a selection bitmap, or, for reordered rows or
subsets so sparse that raw row numbers are smaller than the bitmap,
of a zero-based integer index. A contiguous selection compresses to
a few bytes, so even a short table of low-entropy columns can pay
for it. Include room for the marker, length, source slot and mode.
Subsequent references carry just a marker, slot and mode. This can
miss a saving spread across several small columns. Matching a column
leaves its attributes, object ID and references intact. Each mapped
payload decodes into a fresh vector and advances none of the literal
histories except that of [column contexts](contexts.md#the-history-of-keys).
When derived columns are on, it also enters a history of its own that
[derived blocks](columns.md) and
[coded differences](contexts.md#steps-and-differences) use.

## Character columns

A character column can use the map that the numeric columns of its table
found ([#688](https://github.com/kevinushey/rws/issues/688)), which sets
feature bit 58. It takes no part in finding one, so a table without a map
costs no search, and a table with fewer than two matching numeric columns
gets none. Set `RWS_STRING_ROW_MAPS=0` to skip this; `RWS_ROW_MAPS=0`
skips it too.

The source is the newest character vector of that column's name with as
many elements as the map's source has rows. R keeps one string for each
spelling and encoding, so comparing pointers compares both. The column is
a marker, a slot and a mode in place of its length, exactly as a numeric
one, and the map itself if it is the first column to use it. A leading
character column writes the map if a numeric column still to come would
have paid for it, or if its own strings take more than the map.

Character vectors have a history and slots of their own. Each one of
1,024 to 524,288 elements enters it once its elements are complete and
before its attributes, whatever encoding it took, except one that is
itself written through a map. It keeps the newest 128, of at most 6 Mi
elements together, and evicts the oldest first, whatever a selection
still needs: it has no pins. A table whose character columns do not all fit
therefore loses all of them, as each that misses its source is written in
full and evicts the source of the next.

Both sides borrow the vectors as they do numeric ones, and before other
code can run copy their pointers, at most 48 MiB. The strings themselves
need no copy, since both sides hold every string of a stream to its end. A
vector whose strings went out with a callback in between is no source: it
only takes its slot, as does one that is not a column.

Once a character column has written the map, a cheap numeric column after
it is a reference too, where it would have been a literal next to an unpaid
map. That is smaller, but the literal would have been a newer source. When
a third table is a selection of the second, and at least two columns of the
second were literals, the newest sources of its columns can then be in the
orders of two tables, and the search above finds neither. It happens among
numeric columns alone as well. In 9,872 writes of random tables, with
cells edited in three selections of ten, 3,804 used a character row map.
Those took 13.0% fewer bytes together, and 90 of them took more, by up to
12%. No workspace of [workspaces.R](workspaces.R) grew.

The seven that changed, in bytes and milliseconds, as the fastest of seven
runs of [compare-builds.R](compare-builds.R) on Apple silicon with R 4.6.1:

| Workspace | Mode | Bytes off | Bytes on | Save off / on | Load off / on |
| --- | --- | ---: | ---: | ---: | ---: |
| flights | balanced | 6,001,271 | 4,154,984 | 295 / 286 | 53 / 63 |
| flights | compact | 2,667,525 | 2,104,521 | 1,058 / 998 | 217 / 147 |
| flight_models | balanced | 8,824,191 | 7,057,978 | 365 / 356 | 69 / 66 |
| flight_models | compact | 5,386,618 | 4,792,042 | 1,197 / 1,110 | 240 / 177 |
| bike_trips | balanced | 1,444,450 | 1,313,793 | 40 / 39 | 18 / 15 |
| bike_trips | compact | 1,016,329 | 946,522 | 128 / 106 | 31 / 26 |
| clinical_trial | balanced | 2,316,364 | 2,274,967 | 94 / 93 | 45 / 46 |
| clinical_trial | compact | 735,486 | 707,268 | 607 / 577 | 101 / 100 |
| baseball | balanced | 3,303,019 | 3,285,417 | 82 / 82 | 16 / 17 |
| baseball | compact | 2,493,029 | 2,475,427 | 514 / 516 | 91 / 90 |
| storm_tracks | balanced | 614,391 | 609,128 | 10 / 10 | 5 / 5 |
| storm_tracks | compact | 592,415 | 588,400 | 35 / 35 | 8 / 9 |
| hospital_events | balanced | 560,406 | 552,674 | 45 / 44 | 26 / 27 |

The slower load of flights in balanced mode is R's garbage collector: with
a collection before each load, it took 52 ms before and 50 ms after.

## Longer tables

A table of 524,289 to 4,194,304 rows can be a source as well
([#762](https://github.com/kevinushey/rws/issues/762)), which sets feature
bit 62. Set `RWS_LONG_ROW_MAPS=0` to skip this; `RWS_ROW_MAPS=0` skips it
too. A file sets the bit only when a column takes its rows from such a
table. A file without a table of that length has the bytes it had before,
as the 29 workspaces of [workspaces.R](workspaces.R) have, and so does one
whose longer tables give no plan. A plan that no column then uses, since
each is a reference or cheaper as it is, has what such a plan from a
shorter table has always had: while its table is written, a data frame
inside it plans no rows of its own, and compact mode tries no other
[column order](contexts.md#choosing-a-column-order).

The row limit is not all that kept these tables out. The history
[below](#history-and-memory) holds 48 MiB, which six columns of a million
doubles fill, so with the limit alone raised a subset finds only the last
columns of its table. Flights resampled to a million rows in their
original order, and the 74% of them that arrived and flew over 500 miles,
then took 26% fewer bytes in balanced mode and 17% fewer in compact mode,
and two million rows took 2% fewer. With the history described here both
took 38% to 41% fewer.

So these sources have a history of their own. Every integer or double
literal of 524,289 to 4,194,304 elements enters it whole, beside its place
in the other history, which is the same with and without bit 62. It keeps
the newest 64, of at most 256 MiB together, and evicts the oldest first.
Character vectors of that length have another, of at most 16 Mi elements
together. The mode byte of a map has the bit of value 8 when its slot is
one of these, for a numeric and for a character column alike. A reader
keeps these histories only for a file that sets bit 62: the numbers where
it also sets bit 35, and the strings where it sets bit 58.

Neither history has pins. A table that takes more than 256 MiB has lost
its first columns by the time it ends, and where a subset of it has more
than 524,288 rows itself, each column that misses its source is a literal
that takes room here, and evicts the sources of later columns once it
needs theirs. A subset of fewer rows than its table gives back more than
it takes, so later columns still find their sources: flights stacked to
3.5 million rows take 294 MiB of numbers and still saved 19%, and four
million rows 8%.
A [replayed prediction](prediction-replay.md) still covers tables of up to
524,288 rows, and names no long source.

The writer plans a table from the shorter sources first, and from these
only where those give no map, so a table of more rows with the same names
takes no map from a file that had one. It finds a source by the name of
its column, so it keeps the vector of a long source only once that has a
name. A matrix or a plain vector of that length takes its slot, as it
does for the reader, and nothing else. The writer borrows the columns as it does shorter ones, and
before other code can run copies them: at most 256 MiB of numbers, of
which the keys of the other history share what they would have copied
themselves, and 128 MiB of pointers to strings. With a function that R
compiles between the table and its subset, a save of the three million
rows below copied 343 MiB at that point in balanced mode and 357 MiB in
compact mode, where it copied 57 and 77 MiB with the switch off, and one
of the million rows 114 and 151 MiB against 42 and 89. The bytes were
those of the table below. The reader copies none until it gives something
it has read to other code. The search takes up to 96 MiB of scratch space
for a source of 4,194,304 rows, and both sides 16 MiB for the row numbers
and 512 KiB for a bitmap.

Flights again and again, each time a year later, and the same 74% of the
rows, as the fastest of three runs on Apple silicon with R 4.6.1. At one
and at three million rows, the peak memory of a save was between 2 MiB
lower and 14 MiB higher, and that of a load between 11 MiB lower and
7 MiB higher.

| Rows | Mode | Bytes off | Bytes on | Save off / on (s) | Load off / on (s) |
| ---: | --- | ---: | ---: | ---: | ---: |
| 600,000 | balanced | 11,455,423 | 7,062,548 | 0.10 / 0.07 | 0.04 / 0.03 |
| 600,000 | compact | 4,983,394 | 3,027,608 | 0.86 / 0.54 | 0.29 / 0.18 |
| 1,000,000 | balanced | 21,311,215 | 12,737,152 | 0.15 / 0.11 | 0.06 / 0.04 |
| 1,000,000 | compact | 9,986,113 | 6,162,895 | 1.27 / 0.80 | 0.40 / 0.24 |
| 2,000,000 | balanced | 45,509,248 | 26,872,284 | 0.28 / 0.21 | 0.11 / 0.08 |
| 2,000,000 | compact | 16,295,338 | 9,609,843 | 2.60 / 1.64 | 1.19 / 0.70 |
| 3,000,000 | balanced | 69,745,419 | 41,066,136 | 0.41 / 0.31 | 0.16 / 0.12 |
| 3,000,000 | compact | 62,999,966 | 37,144,354 | 2.19 / 1.42 | 0.18 / 0.13 |
| 3,500,000 | balanced | 81,803,655 | 66,692,222 | 0.46 / 0.40 | 0.18 / 0.16 |
| 3,500,000 | compact | 74,084,191 | 59,910,465 | 2.50 / 2.04 | 0.19 / 0.18 |
| 4,000,000 | balanced | 93,886,768 | 86,514,379 | 0.53 / 0.52 | 0.21 / 0.21 |
| 4,000,000 | compact | 85,229,698 | 77,628,570 | 2.84 / 2.74 | 0.23 / 0.23 |

A search that finds nothing costs what it costs for a shorter table, in
proportion. A second table with every row of the first in another order
but one, which is new, took a save in balanced mode from 0.16 to 0.21 s
at a million rows and from 0.60 to 0.69 s at four million, and one in
compact mode 3% longer, for the same bytes. The peak of the save at four
million rows rose by 87 MiB. With a second table that has none of the
rows, the save in balanced mode went from 0.08 to 0.10 s and from 0.32 to
0.33 s, and the one in compact mode took 1 to 2% longer.

## Order of a workspace

A table written before its source never finds it. `rws_save()` writes
bindings in the order of their names, and a model frame or plot
whose name sorts first holds the columns of a table and writes them
before the table they were selected from. So the tables a map can
use, data frames with 2 to 256 columns and at least 1,024 rows, come
first, longer before shorter, followed by the other bindings in the
order of their names. A table that is ALTREP, has ALTREP row names, or
is bound to an unforced promise or an active binding is left in place:
looking at it could run R code before anything is written. Shadowed
bindings stay behind the visible binding of their name. `rws_load()`
sorts the names it returns, so they still come back in the order
`ls()` gives them. Objects nested inside one binding keep their order.

One more binding moves: a list that may hold the
[product](matrix-products.md#order-of-a-workspace) of a matrix whose
name sorts after its own is written right behind that matrix.

## History and memory

The trial reuses the [derived column history](columns.md). From the first
eligible data frame, or the first matrix of up to 24 MiB that could be the
source of a [matrix selection](matrix-selections.md), the writer can keep up
to 32 snapshots totalling 48 MiB. Derived predictors still see only the
first 16 keys within 24 MiB. Each literal counts at most 24 MiB, though it
can keep up to 64 MiB of itself in a file that sets bit 31. The reader keeps
the extended history from the start of the file when bit 35, 36 or 41 is
set. Keys are numbered newest first, so any extra older keys on read cannot
change the slot of a referenced column. The columns written through a map
take up to another 24 MiB outside these limits: on write whenever derived
columns are on, and on read when a derived block or a coded difference uses
one of them, which sets bit 30. The writer copies only the keys that a
callback finds in either history, before the callback runs. The reader
copies none until it gives something it has read to other code, and all of
them from then on: see [columns.md](columns.md).

The writer uses up to 12 MiB of scratch space for fingerprints and the
lookup table. Both sides need at most 2 MiB for the current row numbers
and 64 KiB for a bitmap, and more for a [longer table](#longer-tables).
While a frame uses the one available map,
nested frames keep their ordinary layout. The next selection replaces
the previous map. Unrelated tables can cost extra time and memory
even when the output is identical.

## Pinned sources

A full history evicts its oldest key, and the oldest keys are often the
first columns of the table that a selection uses first. When the
selection's first column is new, or another table has already evicted
the first source, that column becomes a literal and evicts the next
source, and so on until every column of the selection is a literal
([#377](https://github.com/kevinushey/rws/issues/377)).

So before a column of the selection that is not mapped evicts one of the
selection's sources, the writer puts a pin marker and a mask of the sources'
slots in place of that column's length. Until the selection ends, eviction
takes the oldest key without a pin, or the oldest key if every key has one.
A source no longer counts once its own column is written, nor when that
column was edited after the selection or will be a reference to something
written before it: an object, a wrapper's data, an earlier column of the
same table, one that wraps the same data, or a payload. Nor does it count
when the column will be written through a class wrapper. The writer
decides that only with a pin at stake, from what the table has written so
far, so a payload that a later literal pushes out of the history leaves a
needed source without a pin, and a column whose literal costs less than its
map pins its source for nothing. The other sources keep their pins either
way. The writer adds no pin where no source would be evicted, so other
streams keep their bytes. A reader with extra older keys evicts those first,
then the same keys as the writer. Only the selection's own columns add a
pin. A literal in a nested list or an attribute adds none, but while pins
are active it evicts around them like any other key.

Every case under Measurements below wrote the same bytes with pins as
without. Two other cases lost every column of the selection without
pins, and the table compares them in compact mode: with row maps off,
with row maps on at `main` (`c4f0a52`), which has no pins, and with
pins. Times are the minimum milliseconds of five runs.

| Data | Bytes, maps off | `main` | Pins | Write `main` / pins | Read `main` / pins |
| --- | ---: | ---: | ---: | ---: | ---: |
| Eight columns, 24 others, odd rows with a new first column | 1,543,554 | 1,543,554 | 1,502,493 | 34 / 32 | 1 / 1 |
| Flights, 20 columns of 2,048 rows, `train` | 4,439,592 | 4,439,591 | 3,323,934 | 723 / 476 | 59 / 47 |

## Measurements

File bytes and minimum write/read milliseconds over three runs in
compact mode on Apple silicon with R 4.6.1. The flight data are the
four tables in [#272](https://github.com/kevinushey/rws/issues/272)
and the workspace that [`benchmark.Rmd`](benchmark.Rmd) saves. Written
in the order of its names, that workspace took 27,650,492 bytes with
or without maps.
The other pairs start with 100,000 rows, one shuffled integer ID and
three columns of independent normal draws.

| Data | Bytes off | Bytes on | Write off / on | Read off / on |
| --- | ---: | ---: | ---: | ---: |
| Flights, completed, train, test | 6,917,960 | 4,468,764 | 1,204 / 703 | 125 / 70 |
| Completed, test | 2,550,149 | 2,427,067 | 434 / 429 | 37 / 35 |
| Benchmark workspace, `rws_save()` | 27,147,876 | 24,725,335 | 1,823 / 1,323 | 194 / 158 |
| Same tables in reverse order | 6,918,237 | 6,918,237 | 1,178 / 1,154 | 98 / 98 |
| Sorted by ID | 4,662,476 | 2,756,373 | 29 / 34 | 1 / 1 |
| Sampled with replacement | 4,969,617 | 3,063,874 | 47 / 55 | 6 / 6 |
| Odd rows with one changed value | 3,496,819 | 2,684,457 | 16 / 19 | 1 / 1 |
| Independent table with the same names | 4,662,381 | 4,662,381 | 28 / 33 | 1 / 1 |

Peak resident memory measured by `/usr/bin/time -l` in separate R
processes writing the flight tables grew from 361 to 382 MiB.
Writing two unrelated tables of ten double columns and 336,776 rows
each took 224 and 254 MiB respectively. These totals include R and
the source data.
