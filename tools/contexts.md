# Coding columns from their contexts

Compact mode can code a column of a data frame from what the columns
before it, and the row before, make likely (#476). Set `RWS_CONTEXTS=0`
to skip the trial, or `RWS_CONTEXTS=1` to try it in balanced mode. Fast
and uncompressed writes skip it. The reader always recognizes the
layout. Only a file that uses it sets feature bit 46, so older readers
reject those files before restoring workspace bindings.

## Why

A column is written from its own values, or from one or two earlier
columns where an exact rule connects them: grouping, linear prediction,
derived columns. A column that another column only makes likely gets
nothing from that. A unit that follows from the test nine times in ten,
or a flag that follows from the visit but for one row in twenty, costs
about what it would cost with no test or visit beside it. Clinical,
survey and event-log tables are mostly columns of that kind.

In the example of the issue, 100,000 rows of random tests and visits:

| Column | Written as before | Its entropy given the other | Coded |
| --- | ---: | ---: | ---: |
| `unit`, by `test` | 15,111 | 8,033 | 8,287 |
| `flag`, by `visit` | 8,375 | 3,580 | 3,647 |

#205 and #280 measured an entropy coder with one table of frequencies per
block and no context, and found 0.06% on the flights table. The gain here
is from the other columns, which a coder without contexts cannot have.

## The model

The values of a column are numbered in order of first use, so that one
not seen before is always the next number. Doubles are told apart by
their bits, so that `-0`, `NA` and each `NaN` keep their own number.
The numbers are range-coded, row by row, from counts that the model keeps
as it goes. The reader keeps the same counts the same way, so nothing of
the model is written but its settings.

The model is a PPM. It has up to three contexts, each the one before it
with another key added. A key is an earlier vector with as many rows, or
the number of the row before. The most specific context that has counts
codes the number, or an escape to the next one down. Below them all are
counts with no context, which code a number or the escape to a new one;
a new number needs nothing more, since it is the next. A context codes a
number with its count times a weight of 1, 2 or 4, and an escape with
one more than the numbers it has seen. Then the counts of the number go
up by one, either in every context that the row reached, or only in
those from where it was coded up.

Everything is integer arithmetic, so both sides agree on every platform.
A context is found by a 64-bit hash of what it is made of, and two
contexts whose hashes are equal are one, on both sides. A model has at
most 2,097,152 contexts; past that, a row has none at a level whose
context is new. The range coder is Subbotin's, without carries, over 64
bits.

## The layout

A logical, integer or double vector has `RWS_CONTEXT_MARKER` in place of
its length, then

- the rows, the number of distinct values, a model byte and the number
  of contexts, as varints but for the two bytes;
- each context's key: 0 for the row before, or 1 for the newest key in
  the history below, 2 for the one before it, and so on;
- the size of the coded bytes;
- the distinct values, in order of first use, as a payload of the
  vector's kind;
- the coded bytes.

The model byte holds the weight's power of two in its first two bits,
and in the third whether the counts of every context go up. A string
dictionary (`RWS_STR_DICT`) has the same fields in place of its rows and
labels, then its labels as strings, then the coded bytes of its indices.

The reader rejects a stream without bit 46; a layout on a vector of
another kind; rows outside 1,024 to 2,097,152; no distinct values or more
than rows; a model byte with another bit set or a weight of 8; more than
three contexts; a key that is not in the history or has another number
of rows; fewer than 8 coded bytes, or fewer than the rows need; coded
bytes that the decoder ends before or after; and numbers that use more
or fewer distinct values than the stream gave.

## The history of keys

Both sides keep the newest 24 logical, integer and double vectors of
1,024 to 2,097,152 elements, and the indices of string dictionaries of
that length, whether they were coded or not, as four bytes a row: the
values, or for doubles the two halves of their bits combined. The oldest
leave first until the 24 keys take at most 48 MiB. The writer keeps them
whenever it tries the layout, and the reader only for a stream with bit
46. A vector written as a [payload reference](payloads.md) enters the
history as well, and dictionary indices enter in the pieces that a
reader has them in.

## What the writer tries

The trial runs on a column of a data frame, after the matrix trials,
with 1,024 to 2,097,152 rows and at least two distinct values. A
logical, integer or double column can have no more distinct values than
a quarter of its rows. A character column takes the trial only when it
takes a local dictionary, which holds up to 4,096 labels and at most one
for every two elements.

1. It takes a sample of 16,384 rows in eight runs spread over the
   column, so that the row before is usually the one before.
2. It codes the sample with each key alone, on the first 2,048 rows
   first, and keeps the six best for the whole sample.
3. It adds a level while one makes the sample's bits 0.5% smaller, to
   at most three.
4. It tries the weights 1, 2 and 4, and counts going up in every
   context, on the contexts it chose.
5. It estimates the column's coded bytes from the sample's, and if that
   could beat the column's blocks, codes the whole column.

The coded layout is kept only if, with its distinct values, it is
smaller than the blocks by a sixteenth of them and by a byte for every
64 rows. A reader takes no layout that expands more than 65,536 times,
so the coded bytes must be at least a 16,384th of the rows: a column
that the model all but knows is left to its blocks past about a million
rows, which take little for it anyway. A one-column dictionary or a missing mask has to beat the coded
size, not the blocks', to be used instead.

## Measurements

Sizes are in bytes and times in milliseconds, on an Apple M4 Pro with R
4.6.1, each the fastest of three runs.

### The tables of the issue

Each table written alone in compact mode, with `RWS_CONTEXTS=0` and with
the defaults, beside what the issue's prototype wrote. "Per column" is
the prototype's estimate for an encoder in which a column left as it was
can still use a coded one as a key, as here.

| Table | Rows × columns | Before | After | Prototype | Per column |
| --- | --- | ---: | ---: | ---: | ---: |
| clinical_trial `adlb` | 83,652 × 115 | 1,030,853 | 416,166 (−59.6%) | −33.8% | −59.9% |
| clinical_trial `advs` | 65,032 × 105 | 459,567 | 256,397 (−44.2%) | −37.7% | −45.6% |
| `eventdataR::hospital` | 150,291 × 98 | 349,757 | 238,935 (−31.7%) | −31.9% | −44.5% |
| health_records `observations` | 299,697 × 8 | 996,172 | 990,432 (−0.6%) | −28.9% | −30.9% |
| commutes `od` | 360,924 × 15 | 1,319,141 | 1,143,502 (−13.3%) | −25.2% | −34.0% |
| health_records `encounters` | 53,346 × 15 | 1,263,843 | 1,171,914 (−7.3%) | −18.4% | −20.7% |
| flight_tables `flight_weather` | 336,776 × 33 | 2,592,560 | 2,006,295 (−22.6%) | −17.2% | −28.3% |
| health_survey `nhanes` | 9,254 × 96 | 441,694 | 361,157 (−18.2%) | −15.0% | −19.1% |
| baseball `batting` | 128,598 × 22 | 1,178,193 | 1,002,918 (−14.9%) | −13.3% | −15.1% |
| flights `flights` | 336,776 × 19 | 2,241,802 | 1,659,453 (−26.0%) | −11.7% | −27.0% |
| covid `countries` | 229,743 × 10 | 2,141,200 | 2,033,216 (−5.0%) | −7.4% | −7.4% |
| growth_panel `pwt` | 12,810 × 52 | 1,174,830 | 1,168,370 (−0.5%) | −0.5% | −1.1% |

Their loads took 1.4 to 6 times as long: `adlb` 48 → 89, `hospital` 51
→ 70, `flights` 30 → 108, `nhanes` 3 → 19. The string columns left out
below account for most of the gap on `observations` and the commutes
table.

### The workspaces

The 29 workspaces of `tools/workspaces.R`, main at ccc27ee against this
branch, with `tools/compare-builds.R`. Balanced files are byte-identical,
and every round trip is identical. In compact mode, 21 workspaces have a
coded column; air_temperature, digits, exchange_rates, github_events,
microarray, portfolio, rna_seq and stock_returns do not.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| clinical_trial | 1,596,480 | 775,093 | 51.4% | 971 → 1,907 | 81 → 145 |
| hospital_events | 410,505 | 286,335 | 30.2% | 444 → 885 | 54 → 76 |
| flight_tables | 3,084,874 | 2,197,591 | 28.8% | 1,363 → 2,076 | 69 → 234 |
| flights | 9,634,240 | 8,122,180 | 15.7% | 1,413 → 1,981 | 99 → 257 |
| commutes | 1,363,532 | 1,177,497 | 13.6% | 243 → 445 | 19 → 73 |
| flight_models | 11,004,173 | 9,540,372 | 13.3% | 1,860 → 2,427 | 113 → 264 |
| transit_ridership | 358,944 | 323,561 | 9.9% | 135 → 253 | 1.2 → 4.3 |
| baseball | 3,113,452 | 2,868,916 | 7.9% | 719 → 1,242 | 39 → 96 |
| electricity | 937,815 | 866,590 | 7.6% | 152 → 166 | 5.5 → 8.4 |
| health_survey | 2,966,601 | 2,770,834 | 6.6% | 1,899 → 3,164 | 22 → 62 |
| livestock | 138,344 | 130,411 | 5.7% | 6.1 → 15.2 | 0.4 → 2.0 |
| health_records | 2,499,413 | 2,369,967 | 5.2% | 223 → 341 | 31 → 56 |
| bike_trips | 1,814,287 | 1,750,647 | 3.5% | 182 → 240 | 23 → 35 |
| covid | 3,409,949 | 3,301,965 | 3.2% | 208 → 365 | 17 → 41 |
| storm_tracks | 603,077 | 593,754 | 1.5% | 26 → 77 | 6.0 → 9.3 |
| census_income | 2,325,456 | 2,297,902 | 1.2% | 647 → 779 | 21 → 30 |
| diamonds | 7,295,134 | 7,261,722 | 0.5% | 589 → 677 | 37 → 45 |
| email_network | 1,106,751 | 1,101,030 | 0.5% | 96 → 144 | 6.1 → 9.6 |
| growth_panel | 2,029,009 | 2,022,549 | 0.3% | 293 → 340 | 4.5 → 5.8 |
| single_cell | 14,098,172 | 14,072,924 | 0.2% | 892 → 905 | 51 → 54 |
| shakespeare | 7,114,145 | 7,108,547 | 0.1% | 524 → 528 | 106 → 112 |
| All 29 | 167,689,053 | 161,725,087 | 3.6% | 15,142 → 21,217 | 1,094 → 1,912 |

### What was tried

- **The sample.** 8,192 rows left the flights workspace 3.8% larger;
  32,768 rows made the tables about 0.3% smaller.
- **Screening.** Ranking each key alone on 2,048 rows, and only then
  scoring the best six on the whole sample, cost no bytes on the
  tables above.
- **Settings.** Trying the weights and the update of every level took
  1% to 2% off the coded tables: the clinical trial workspace came to
  765,642 bytes with them, and 775,005 without, at an earlier margin.
- **The margin.** Without a byte per 64 rows, the clinical trial
  workspace came to 764,970 bytes, the event log to 262,166 and the
  commutes to 1,164,023, and they loaded in 178, 135 and 93 ms. With it,
  775,093, 286,335 and 1,177,497 bytes in 141, 75 and 69 ms. A byte per
  32 rows gave 785,929, 302,985 and 1,213,726 bytes.

## Left out

- **String columns with more labels than a local dictionary holds.**
  `ENCOUNTER` (20,031 labels) and `VALUE` (4,822) of the health records'
  `observations`, and both geocodes of the commutes table, are written
  as they were. Numbering them by first use and coding the numbers
  estimates `observations` at 22.1% smaller instead of 0.6%, and the
  commutes table at 23.8% smaller instead of 13.3%. The coded layout
  would have to beat the chunked large dictionaries and the other string
  layouts, which needs a trial of its own.
- **Steps and differences.** The issue's prototype could code a
  whole-number column's steps, or its difference from an earlier
  whole-number column. The commutes table's counts are sums of each
  other, which may be some of its remaining gap.
- **A faster decoder.** Each row takes 30 to 50 ns to decode, most of it
  waiting on the range coder's divisions.
