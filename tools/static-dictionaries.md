# Static dictionaries

Balanced mode can write a column of a data frame that an earlier column
all but gives as a dictionary of its values for each value of that
column (#534). Set `RWS_STATIC_DICTIONARIES=0` to skip the trial, or
`RWS_STATIC_DICTIONARIES=1` to try it in compact mode, which skips it by
default. Fast and uncompressed writes skip it. The reader always
recognizes the layout. A file that uses it sets feature bit 49, and bit
43 with it, so older readers reject those files before restoring
workspace bindings.

## Why

Compact mode codes such columns from their contexts (#476), and the
reader decodes them a row at a time: on the 29 workspaces, loads of
balanced files took 1,120 ms, and 2,167 ms with `RWS_CONTEXTS=1`, for
16.1 MB (7.2%) less. #504 measured static dictionaries, as C3 (Glas et
al., 2023) has them, against that coder. They were larger in compact
mode wherever contexts code a column, by 5% to 38%, and decoded 2 to 15
times as fast. This is the layout for balanced mode, where contexts are
not tried and loads are meant to stay as fast as ordinary blocks.

## The layout

A coded column (`RWS_CONTEXT_MARKER`, see [contexts.md](contexts.md))
whose model byte is `0x20`, with one level, whose key is a vector of the
context history. The column's distinct values are written once, as for
contexts. The coded bytes are

- a varint of how many ids the key has in the column, which are
  numbered by first use;
- a varint for each id of how many numbers its dictionary has;
- the numbers of each dictionary in turn, each in as many bytes as the
  largest number of the column needs, least significant first;
- the position of each row's number in its id's dictionary, in row
  order, in as few bits as that dictionary needs (none for a dictionary
  of one number), filling each byte from its lowest bit, the last with
  zeros.

They are compressed as binary blocks, like the coded bytes of contexts.
The writer puts the numbers of a dictionary most frequent first, so that
the positions zstd sees are small, but the reader does not depend on
that order. The reader rejects a count of ids other than the key's, a
dictionary of no numbers or of more than the column's values, a number
past them, more numbers in all than rows, a position past its
dictionary, values out of the order of their first use, and coded bytes
that end early or late or pad with ones.

A unit that follows from the test takes no bits where the test has one
unit, and one where it has two. Positions have a fixed width, so a test
with one common unit and three rare ones takes two bits a row before
zstd, where contexts take a fraction of one: that is most of what
contexts save over this layout.

## What the writer tries

The keys are those of the context history: the newest 24 logical,
integer or double vectors of 1,024 to 2,097,152 elements, and indices of
string dictionaries of that length, in tables or not, at four bytes an
element within 48 MiB (see [contexts.md](contexts.md)). Balanced mode now keeps
it, which it did not before.

For each column of a table with as many rows as a key:

1. **Screen.** A sample of a quarter of the rows, at most 4,096, in 8
   runs spread over the column, numbers its values by first use. Each
   key with as many rows codes them with an adaptive model of counts,
   one for each of the key's ids. A number seen with the id before costs
   `log2(r / c)` bits, where `r` counts the id's rows so far, this one
   included, and `c` the number's. A new one costs `log2(r)` and then
   `log2` of the sample's distinct values. The key of the fewest bits
   wins if it takes fewer than no key. The model's cost does
   not depend on the order of the rows, but scanning in order lets a
   key stop once it is past the best so far. A key keeps the ids of its
   sample rows, since every column of as many rows samples the same
   rows.
2. **Reach.** The column's ordinary blocks are measured, and the
   dictionaries are tried only if the sample's bits, scaled to the
   column's rows, come to under 1.5 times those blocks. Scaling the
   sample's bits scales what learning each dictionary costs as well,
   which the column pays once, so the estimate runs high.
3. **Encode.** The column is written with the chosen key's
   dictionaries, and kept if those, its distinct values and the header
   come to less than its blocks by the margin of contexts: a sixteenth
   of the blocks and a byte for 64 rows.

A string column is tried the same way on the indices of its local
dictionary, at most 4,096 labels; only contexts code columns of more
labels (#485). With both trials on, in compact mode with
`RWS_STATIC_DICTIONARIES=1`, the two compete for each column: contexts
by their coded bytes, which zstd rarely shrinks, and static
dictionaries by their compressed blocks.

## Measurements

The 29 workspaces of [workspaces.R](workspaces.R), each read from a
balanced file and saved in balanced mode with the trial off and on, on
an Apple M4 Pro with R 4.6.1. Times are the fastest of five, alternating
the order of the two from run to run. Other processes kept the load
average between 3 and 9, so times within about 5% are noise.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| flight_tables | 7,339,397 | 3,431,541 | 53.2% | 108 → 244 | 38.2 → 46.9 |
| flight_models | 17,486,644 | 16,210,673 | 7.3% | 215 → 294 | 56.4 → 70.5 |
| clinical_trial | 2,422,785 | 1,231,216 | 49.2% | 89.3 → 197 | 46.2 → 54.2 |
| flights | 23,591,935 | 22,403,016 | 5.0% | 203 → 272 | 48.6 → 55.6 |
| health_records | 3,101,254 | 2,757,477 | 11.1% | 48.2 → 68.9 | 20.8 → 22.1 |
| health_survey | 3,519,727 | 3,287,024 | 6.6% | 126 → 264 | 10.2 → 16.5 |
| hospital_events | 635,892 | 476,013 | 25.1% | 43.4 → 93.1 | 30.4 → 33.1 |
| diamonds | 9,796,468 | 9,645,851 | 1.5% | 215 → 219 | 29.0 → 30.3 |
| bike_trips | 1,947,384 | 1,820,666 | 6.5% | 31.6 → 45.2 | 14.4 → 14.6 |
| baseball | 6,068,384 | 5,960,794 | 1.8% | 58.0 → 102 | 17.6 → 19.9 |
| electricity | 1,871,829 | 1,807,829 | 3.4% | 33.5 → 41.2 | 2.97 → 3.11 |
| commutes | 1,656,124 | 1,608,689 | 2.9% | 19.7 → 53.9 | 11.7 → 13.1 |
| transit_ridership | 478,773 | 450,905 | 5.8% | 11.1 → 20.8 | 0.96 → 1.44 |
| census_income | 12,068,346 | 12,044,723 | 0.2% | 70.9 → 80.2 | 14.4 → 15.1 |
| single_cell | 23,286,125 | 23,265,047 | 0.1% | 159 → 162 | 57.9 → 57.7 |
| growth_panel | 2,119,919 | 2,117,110 | 0.1% | 27.0 → 50.8 | 3.64 → 3.88 |
| storm_tracks | 610,248 | 607,971 | 0.4% | 9.23 → 12.4 | 5.44 → 5.44 |
| email_network | 1,056,040 | 1,054,361 | 0.2% | 20.8 → 19.2 | 4.66 → 4.98 |
| The 11 others | 105,532,849 | 105,532,849 | 0.0% | 798 → 842 | 350 → 360 |
| Total | 224,590,123 | 215,713,755 | 3.95% | 2,286 → 3,084 | 764 → 828 |

The 11 others are air_temperature, covid, digits, exchange_rates,
github_events, livestock, microarray, portfolio, rna_seq, shakespeare
and stock_returns, whose files did not change. Of them, covid took 56
→ 97 ms to save, livestock 3.7 → 6.6 and the rest about the same; their
loads read the same bytes, and shakespeare's 69 → 77 ms is noise. Every
round trip was identical.

Scored as [codec-scorecard.md](codec-scorecard.md) scores a trial,
with `score_codec()` on these runs rather than its runner, and with the
loads of unchanged files counted as equal, as the runner counts them:

- 3.95% saved; 18 workspaces smaller and none larger.
- 101 ms of saves and loads for each MiB saved, against balanced mode's
  limit of 25.
- 80% more save time at the 95th percentile of the 16 workspaces that
  saved under 1%, against 3%: growth_panel +88%, livestock +78% and
  covid +71% were the most.
- Loads 7.2% slower, against 5%.

It fails the three limits. They are proposals, and balanced mode's
defaults already include trials that fail the save limit: matrix row
dictionaries, derived columns and row maps.

#504's prototype estimated 10.9 MB saved, 72% of what contexts save in
balanced mode. These save 8.9 MB, 55%.

### Memory

How far one save or one load raised the high-water mark of a new R
process's resident memory, as [benchmark.Rmd](benchmark.Rmd) measures
it, in MiB, the median of three processes. A save first loads its
workspace, which can hide part of what the save needs.

| Workspace | Save | Load |
| --- | --- | --- |
| flight_models | 35.7 → 84.3 | 534 → 594 |
| flight_tables | 1.8 → 47.0 | 125 → 171 |
| covid | 8.5 → 35.9 | 39.1 → 39.1 |
| commutes | 2.1 → 23.3 | 28.0 → 47.1 |
| microarray | 2.1 → 23.1 | 102 → 103 |
| flights | 132 → 151 | 279 → 312 |
| hospital_events | 7.5 → 20.0 | 154 → 175 |

Across the 29, saves rose by a median of 7.6 MiB and at most 48.6, and
loads by a median of 2.9 and at most 60.4. The writer of balanced mode
now keeps the history of keys, up to 48 MiB, of every logical, integer
or double vector of 1,024 to 2,097,152 elements it writes, and the
indices of string dictionaries of that length, in a table or not, though
only columns of tables are tried; the reader does the same
for any file with a column written this way. In a build that could stop the trial at
each step, covid's save rose by 9.2 MiB with the trial off, 21.7 with
the keys kept and nothing tried, 23.2 once the screen and the blocks
were measured, and 35.2 with the trial on. Covid writes nothing this
way: the last 12 MiB are the buffers of columns that the reach gate let
through and that came out larger than their blocks, numeric columns of
2,000 to 40,000 distinct values whose blocks use the order of the rows.

## What was tried

Totals over the 29 workspaces against the trial off, in bytes and
milliseconds of saves. Each group comes from one run of all its
variants and its own baseline, under the load described above.

- **Keys tried on every row.** The best key of the screen: −8,885,913
  bytes, +987 ms. The best two: −9,334,256, +1,373 ms. A second key
  saved 0.45 MB for another 386 ms.
- **The reach gate**, with a sample of 4,096 rows: at 1, −8,387,199,
  +825 ms; at 1.5, −8,868,164, +886 ms; at 2, −8,873,181, +913 ms;
  without it, −8,877,651, +992 ms.
- **The sample.** 4,096 rows: −8,868,164, +899 ms. A quarter of the
  rows, at most 4,096, as chosen: −8,876,368, +813 ms. An eighth:
  −8,862,867, +773 ms. A sixteenth: −8,850,091, +745 ms.
- **A screen in two stages.** Every key on every fourth row of the
  sample, then the best three on all of it: −8,365,819, +790 ms, against
  −8,868,164, +906 ms for every key on all of it. Keys of many ids that
  repeat only across longer runs fall out in the first stage. Contiguous
  quarters instead of every fourth row lost 0.47 MB on the flight
  workspaces alone.
- **Columns of 16,384 rows or more only:** −8,573,996, +620 ms, against
  −8,876,368, +821 ms. That lost all of health_survey's 235 KB.
- **A screen in closed form.** The model's cost does not depend on the
  order of the rows, so it can be summed per id:
  `Σ log2(r!) − Σ log2((c − 1)!)` and the new numbers, with `r` the rows
  of each id and `c` the count of each of its numbers. Grouping the
  sample by id for that took the screen from +255 ms to +436 ms.

In a run with a sample of 4,096 rows, which took 889 ms more than the
trial off, the screen took about 255 of them, measuring the blocks of
every column that a key won the screen for about 360, and encoding those
that the reach gate let through about 270.

## Left out

- **Contexts in balanced mode.** They save 16.1 MB where these save
  8.9, but double the time of loads.
- **Variable-width positions.** A Huffman code of each dictionary would
  close part of the gap to contexts, for a table per id in the file and
  a slower reader. Zstd already takes some of it from the fixed-width
  positions.
- **Pairs of keys.** A dictionary for each pair of ids of two keys
  needs a screen of pairs, which the cost of the screen above leaves no
  room for.
