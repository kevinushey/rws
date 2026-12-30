# Lists of row numbers

A grouped table keeps the rows of each group beside its columns.
`dplyr::group_by()` stores them in the `.rows` column of the `groups`
attribute, and a tsibble in its `key` attribute. Each element is an
integer vector of row numbers. Written one by one, a vector of under
1,024 rows goes into the mixed buffer with no numeric filter, and a
longer one gets blocks of its own. For `nycflights13::flights` grouped
by month and day, the 365 vectors took 913,197 bytes of a 4,354,205
byte file in balanced mode, and as much in compact mode
([#775](https://github.com/kevinushey/rws/issues/775)).

The list is a partition: every row number from one to the number of
rows is in exactly one element, and each element is increasing. One
integer vector with the group of each row says the same thing. It is in
the order of the table, so it is a few long runs where the table is
sorted by its groups, and elsewhere it is a column that the table's own
columns can predict.

## When to try it

Balanced and compact modes look at every list that is not a data frame
and is not inside a fit that is being [replayed](fit-replay.md). The
list qualifies if

- every element is an integer vector without attributes that is not
  ALTREP;
- the elements have at least 1,024 rows between them and are no more
  than the rows;
- each element is strictly increasing, with values from one to the
  number of rows, and no row is in two of them;
- either all or none of the elements have the growable bit, on versions
  of R that serialize it;
- no element already has an object id, and no element is in the list
  twice.

Nothing here looks at a class or a name, so `split(seq_along(x), x)`
and the folds of a cross-validation qualify as well, with or without
names and other attributes on the list. So does a list with one row
number in each element, which is what `dplyr::rowwise()` keeps. Empty
groups are fine if each
has a vector of its own. `dplyr::group_by(.drop = FALSE)` gives all its
empty groups one shared vector, so a table with two or more of them
keeps the ordinary encoding, which writes the second as a reference to
the first.

The writer then builds the vector of groups and compares what it takes
with an estimate of what the elements take as they are. The vectors of
1,024 rows and more are measured as integer blocks. The shorter ones
go into the mixed buffer, so the trial lays them out as the buffer
would have them, in blocks of 256 KiB, and takes the smaller of two
measures for each block: the block compressed as it is, and the block
as [records](records.md). For the second it builds the streams that
the buffer would gather (the map, the headers, the vectors of one
number and the others, with the first 16 payloads of a block left in
place) and encodes them with the code that writes records,
`encode_streams()` in `src/rws-compress.c`. A long element ends the
block ahead of it, as it does in the buffer, unless an earlier vector
has the same bytes and it is written as a reference. The estimate stops
as soon as it passes the cost of the groups, and the list keeps its
ordinary encoding unless it does.

In a table that is being filled, the groups are a literal that takes a
place among the [sources of rows](row-maps.md), which short elements do
not. They pin the sources that later columns of the table select, as a
new column does. Where the table selects from every source that could
give its place up, one of them has to go, and the column that selected
from it is written in full: the bytes of that column are added to the
cost of the groups, so they are written only if they save more.

The estimate leaves out anything the elements would share with other
vectors of the file, and there is one case where that makes a file
larger. A vector that goes out as a literal can be the source of a
later one: a copy of it becomes a reference, and the fitted values of a
fit are its response less its residuals. An element that the reader
rebuilds from the groups is in none of those histories, and the trial
looks only for an earlier vector that a long element repeats. A fit whose
response is, object for object, one group of a list written before it
is still replayed, as the elements that take ids are noted as its
sources, but its fitted values are written in full: 30,286 bytes
against 12,336 for a fit of 3,000 rows in the tests.

The groups are written as an integer item, as a column. In compact
mode the [contexts](contexts.md) of the columns before it apply, which
is how a table that is not sorted by its groups gets them from the
columns they were made from. If anything else may hold one of the
elements, all of them take object ids, in order, so a later reference
finds its element.

## What the reader does

After `RWS_PARTITION_MARKER` come a byte of flags, the length of the
list and the integer item. The reader checks that the list is no longer
than the item and that every group is between one and that length,
counts the rows of each group, allocates the elements and writes each
row number into the next place of its group. The list's own attributes
follow as for any list.

The elements take four bytes per row, like the item, and there are no
more elements than rows. The item is an ordinary integer vector whose
length is checked against the input, so a file cannot ask for more
memory here than it can with a list of empty vectors. Besides the
elements, the reader holds the item, a count and a pointer per group
until the list is filled.

## Measurements

R 4.6.1, `aarch64-apple-darwin23`, bundled Zstandard, writer `d59b5bf`
against the base commit `16b66685`. `tools/compare-builds.R` wrote and
read each table with both builds in one process, in both orders. Every
round trip was identical.

| Table | Groups | Mode | Before (bytes) | After (bytes) | Saved |
|:--|--:|:--|--:|--:|--:|
| `flights` by carrier | 16 | Balanced | 3,641,381 | 3,575,988 | 1.8% |
| | | Compact | 1,712,831 | 1,514,420 | 11.6% |
| `flights` by month, day | 365 | Balanced | 4,354,205 | 3,443,024 | 20.9% |
| | | Compact | 2,426,303 | 1,514,951 | 37.6% |
| `flights` by origin, dest | 224 | Balanced | 3,924,362 | 3,471,134 | 11.5% |
| | | Compact | 1,977,581 | 1,516,906 | 23.3% |
| `flights` by tailnum | 4,044 | Balanced | 4,440,923 | 3,953,102 | 11.0% |
| | | Compact | 2,512,176 | 1,529,754 | 39.1% |
| `diamonds` by cut, color | 35 | Balanced | 429,248 | 388,657 | 9.5% |
| | | Compact | 298,494 | 241,344 | 19.1% |
| `storms` by name, year | 693 | Balanced | 132,188 | 82,750 | 37.4% |
| | | Compact | 113,494 | 63,677 | 43.9% |
| `tsibbledata::aus_livestock` | 54 | Balanced | 130,619 | 58,794 | 55.0% |
| | | Compact | 111,640 | 39,694 | 64.4% |

`flights` without groups takes 3,441,632 bytes in balanced mode and
1,513,730 in compact. In compact mode the groups of the four grouped
copies cost 690 to 16,024 bytes on top of that. In balanced mode a
table that is sorted by its groups gets the same, and one that is not
pays for the groups as a column on its own: about three bits per row for
the 16 carriers.

Of the [29 workspaces](workspaces.R), `livestock` holds a keyed table
and went from 158,560 to 86,742 bytes in balanced mode and from 130,310
to 58,371 in compact. `electricity` lost 42 bytes in balanced mode.
The other 27 came out byte for byte the same in both modes.

Across the lists that the tests generate (sorted, scattered and
alternating groups, groups of one row, one group, pairs and triples),
no list came out larger with the encoding than without it.

### Tables with a few rows to a group

A table grouped by a player or a patient has thousands of groups of a
few rows. Their vectors go into the mixed buffer and its records, which
is what the trial has to measure them against. Ten such tables, as
tibbles grouped by their first key column:

| Table | Mode | Not grouped | Grouped, before | Grouped, after |
|:--|:--|--:|--:|--:|
| `Lahman::Fielding` | Balanced | 1,395,519 | 1,462,963 | 1,417,551 |
| | Compact | 1,020,067 | 1,103,511 | 1,047,332 |
| `Lahman::Batting` | Balanced | 1,445,062 | 1,509,110 | 1,461,352 |
| | Compact | 990,539 | 1,054,587 | 1,002,911 |
| `Lahman::Pitching` | Balanced | 1,140,614 | 1,173,975 | 1,148,004 |
| | Compact | 782,382 | 815,743 | 788,509 |
| `Lahman::FieldingOFsplit` | Balanced | 301,942 | 318,113 | 307,757 |
| | Compact | 220,925 | 248,638 | 234,352 |
| `Lahman::AwardsPlayers` | Balanced | 56,572 | 65,149 | 58,299 |
| | Compact | 44,146 | 58,574 | 50,059 |
| `Lahman::HallOfFame` | Balanced | 35,854 | 40,982 | 36,820 |
| | Compact | 19,114 | 26,935 | 22,343 |
| `Lahman::CollegePlaying` | Balanced | 87,832 | 92,255 | 90,227 |
| | Compact | 72,780 | 77,911 | 74,352 |
| `lme4::toenail` | Balanced | 5,355 | 6,783 | 6,036 |
| | Compact | 3,319 | 4,747 | 4,000 |
| `pharmaverseadam::adrs_onco` | Balanced | 30,005 | 40,315 | 31,003 |
| | Compact | 25,228 | 35,651 | 25,994 |
| `pharmaverseadam::adpp` | Balanced | 26,736 | 33,518 | 27,342 |
| | Compact | 25,215 | 31,674 | 25,747 |

What is left over the table without groups is mostly the table of keys
that `group_by()` keeps beside the rows, one string for each group.

A wider run took every data set of the installed packages between
64 KiB and 64 MiB (284), 120 of them again as tibbles grouped by their
first key column, ten grouped tables and 500 generated lists, most of
which almost qualify: 1,034 cases in each mode. None was larger than
on the base, and each round trip compared with its input as it does on
the base. Of the 120 grouped tables, 119 were smaller; the other has
1,000 rows, under the minimum. Grouping added 2,226,653 bytes to them
in balanced mode and 2,048,880 in compact on the base, and adds
343,649 and 131,757 now.

### What a replay from the key columns would add

The other way to write the list is to recompute it on read from the
columns that the table is grouped by, which would take a few bytes.
That needs the reader to sort and match values as the package that
made the groups did. Measured with the groups as an extra column of
the ungrouped table, the difference from what was built is

| Table | Balanced (bytes) | Compact (bytes) |
|:--|--:|--:|
| `flights` by carrier | 134,000 | 600 |
| `flights` by month, day | 1,100 | 900 |
| `flights` by origin, dest | 293,000 | 2,800 |
| `flights` by tailnum | 504,000 | 8,700 |
| `diamonds` by cut, color | 31,000 | 100 |
| `storms` by name, year | 1,900 | 1,500 |
| `aus_livestock` | 200 | 100 |

In compact mode the contexts already find the groups in the columns. In
balanced mode a replay would be worth 4% to 13% of a table that is not
sorted by its groups.

### Time and memory

The fastest of nine runs of each build, with the builds loaded in both
orders and the better of the two taken, base → writer `d59b5bf`:

| Table | Mode | Save (ms) | Load (ms) |
|:--|:--|--:|--:|
| `flights` by carrier | Balanced | 35.9 → 36.2 | 12.6 → 12.7 |
| | Compact | 323.1 → 337.6 | 101.8 → 103.7 |
| `flights` by month, day | Balanced | 36.0 → 35.2 | 12.4 → 12.0 |
| | Compact | 320.4 → 330.3 | 102.4 → 102.1 |
| `flights` by origin, dest | Balanced | 37.0 → 38.8 | 12.0 → 13.3 |
| | Compact | 325.5 → 338.0 | 102.6 → 103.7 |
| `flights` by tailnum | Balanced | 36.3 → 36.9 | 12.4 → 12.6 |
| | Compact | 320.6 → 340.1 | 103.1 → 104.7 |
| `diamonds` by cut, color | Balanced | 4.18 → 4.02 | 0.82 → 0.91 |
| | Compact | 45.2 → 47.3 | 9.96 → 10.25 |
| `storms` by name, year | Balanced | 1.90 → 2.00 | 0.45 → 0.46 |
| | Compact | 29.3 → 32.1 | 3.15 → 3.13 |
| `aus_livestock` | Balanced | 1.95 → 2.01 | 0.19 → 0.18 |
| | Compact | 6.48 → 7.98 | 1.69 → 1.68 |
| `flights`, not grouped | Balanced | 34.5 → 34.5 | 11.9 → 11.9 |
| | Compact | 318.6 → 320.0 | 101.6 → 102.2 |

Other work was running. The compact save pays for coding the groups
from their contexts: 11 to 77 ms for each MiB saved on the `flights`
tables. The reader counts and places the rows a run at a time where
the groups come in long runs, and row by row otherwise; either way it
is under a millisecond for the 336,776 rows of `flights`.

The writer holds the vector of groups, four bytes per row, until it
closes, because the numeric histories may refer to it. It holds no more
than 64 MiB of them (`RWS_PARTITION_BUDGET`); a list that would pass
that keeps its ordinary encoding. In separate R processes, the sum of
the node and vector heap maxima from `gc()` for `flights` by tailnum
rose from 82.1 to 83.4 MiB over a balanced save and from 122.4 to
123.3 MiB over the load. For a list of 8 million rows in 5,000 groups
it rose from 67.5 to 94.6 MiB over the save and from 102.5 to 129.1 MiB
over the load, as the list itself takes 30.5 MiB. This excludes native
allocation outside R's heap.

## Scorecard

The [codec scorecard](codec-scorecard.md) ran five rounds in balanced
and compact mode across all 29 workspaces, with the switches under test
restricted to `RWS_PARTITIONS` and writer `0ce280d`, which is before
the trial measured short elements as records. That changed no size
among the 29 workspaces; the times have not been taken again. All round
trips passed. Only `livestock`, a keyed tsibble, has such a list: it changed
from 161,089 to 89,265 bytes in balanced mode and from 132,839 to
60,894 in compact, as the scorecard writes it.

| Mode | Trial | Total saved | Best workspace | ms/MiB | Save p95 | Load | Result |
|:--|:--|--:|--:|--:|--:|--:|:--|
| Balanced | `RWS_PARTITIONS` | 0.044% | 44.59%, 71,824 bytes | -74 | 0.68% | -0.02% | Pass |
| | Defaults against themselves | | | | 1.30% | 1.33% | |
| Compact | `RWS_PARTITIONS` | 0.055% | 54.16%, 71,945 bytes | 20 | 1.29% | 0.00% | Pass |
| | Defaults against themselves | | | | 1.45% | 0.30% | |

The total is under the 0.1% of the first size rule because 28 of the 29
workspaces hold no grouped or keyed table; the encoding passes on the
second, one workspace with 2% and 32 KiB. An earlier three-round run
on a busier machine failed the balanced save limit at 3.69%, with the
defaults against themselves at 3.14%, over the 3% limit as well.
