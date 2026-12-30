# Sharing row selections across data frames

Balanced and compact modes look for a common selection in earlier integer
and double columns. Set `RWS_ROW_MAPS=0` to skip this trial. Fast and
uncompressed writes skip it. Readers need no switch. A file uses feature
bit 35 for numeric maps, bit 36 for pins and bit 58 for character sources.

This changes the meaning of some slots in the pre-release format.
The character slots and pins described below distinguish those cases.
Use the same build to write and read development files.

## Finding a selection

For a data frame with 2 to 256 columns, match vectors without dimensions to
full-precision numeric snapshots by name and type. Try the two pairs of
source and target lengths with the most matches, at least two per pair.
Both tables need at least 1,024 rows. The target can have as many rows
as its source, provided its four-byte row numbers fit in 32 MiB. The
source columns must fit together in the [history](#history-and-memory).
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

Before spending over 2 MiB on a search, check whether the first target
row occurs in either set of alternate columns. This can rule out
two unrelated tables of the same shape without allocating a lookup table,
and a table too large for one without scanning it for the rows in order.
Such a table is only ever scanned by all its columns together, so it is
ruled out unless one of its rows has all of them.
A table ruled out this way does not count as one of the two pairs of
lengths, unless it has as many rows as the target and so might be the
target with its rows in place: several newer tables with the same
column names would otherwise keep an older source from being tried.
Combine the columns into one fingerprint per row and try to match
the target fingerprints in order. If this fails, use a hash table to
find a permutation, allowing repeated rows. If neither works for
either pair of lengths, try two smaller sets of keys, taking alternate
columns in case a field has changed. All the columns of the second
pair come before some columns of the first: a larger unrelated table
can share one column, such as a constant, and a map found by that
column alone would keep the actual source from being tried.
The second pair is not looked at, not even for the first row, where
all the columns of the first give the map.
Duplicate keys can hide a match. A candidate always
needs byte-for-byte verification of each column at the point where
that column is written. This also catches changes made by callbacks.

When the fingerprints and lookup table together would exceed 96 MiB,
scan the source in order instead. Compare the numeric columns directly
with the next target row and record each match. Stop when too few rows
remain. This finds an ordered subset with just the output index. A
shuffle, repeated row or edited column can make this search fail, in
which case the writer can still compress each column on its own.

If either search fails and both tables have the same number of rows,
check for two unchanged numeric columns and try the rows in place.
In the `flight_tables` workspace the join with weather leaves the
flights in order but changes four date columns. Keeping more columns
in the history brings all four into the search, so neither set of
alternate columns matches.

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
1,024 to 16,777,216 elements enters it once its elements are complete and
before its attributes, whatever encoding it took, except one that is
itself written through a map. It keeps the newest 128, of at most 16 Mi
elements together, and evicts the oldest first, whatever a selection
still needs: it has no pins. A table whose character columns do not all fit
therefore loses all of them, as each that misses its source is written in
full and evicts the source of the next.

An earlier build skipped character vectors longer than 524,288 elements.
If a slot counts one of those vectors, including the source itself,
set the high bit of the slot byte. This applies to predictions too.
An earlier reader rejects the slot as out of range. This reader checks
that the bit agrees with the vectors it counted. Otherwise a long
vector between two tables could silently change which column is read.

Both sides borrow the vectors as they do numeric ones, and before other
code can run copy their pointers, at most 128 MiB on a 64-bit build.
The strings need no copy, since both sides hold every string to the end. A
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

The numeric history holds up to 32 whole integer or double literals
within 256 MiB. A literal takes a slot if it has at least 1,024 elements
and fits by itself. A larger one clears the history. This includes
matrices and unnamed vectors. The writer only needs the bytes of
named columns. It starts keeping slots
at the first eligible data frame. A reader starts at the beginning of
a file that sets bit 35 or 36. Slots count from the newest, so any
extra older keys on read leave the slot of a referenced column alone.

The [derived column history](columns.md) keeps its own 16 keys within
24 MiB, extended to 32 within 48 MiB for matrices, predictions and
files with pins.
Columns written through a map take up to another 24 MiB on write when
derived columns are enabled and on read when bit 30 is set. A writer
copies borrowed sources before a callback. A reader copies them when
it first gives something to other code and takes copies from then on.
When a source and a derived key need the same bytes they share the copy.
A derived block can name a source as a key once the derived history has
let the column go: see [whole columns](columns.md#whole-columns). It
sets bit 35 for that, so a file with the bit need not hold a map.

Both sides need at most 32 MiB for row numbers and 8 MiB for a bitmap.
While a frame uses the one available map, nested frames keep their
ordinary layout. The next selection replaces
the previous map. Unrelated tables can cost extra time and memory
even when the output is identical.

## Pinned sources

Bit 32 of the pin mask marks pins on whole numeric sources. An earlier
reader rejects the mask, since there are only 32 slots. A mask without
this bit pins the extended predictor keys as in earlier files. From
that pin on, numeric row maps in the file refer to those keys. Eviction
around a pin can affect slot numbers even after the pin expires.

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
