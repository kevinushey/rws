# Coding columns from their contexts

Compact mode can code a column of a data frame from what the columns
before it, and the row before, make likely (#476). It tries the elements
of other lists and the variables of an environment as well: see
[Lists and environments](#lists-and-environments). Set `RWS_CONTEXTS=0`
to skip the trial, or `RWS_CONTEXTS=1` to try it in balanced mode. Fast
and uncompressed writes skip it. The reader always recognizes the
layout. Only a file that uses it sets feature bit 43, and bit 44 as well
for a string column of more labels than a local dictionary holds (#485),
so older readers reject those files before restoring workspace bindings.

A column of whole numbers can also be coded from its steps, or from its
differences from an earlier column (#486): see
[Steps and differences](#steps-and-differences). Set
`RWS_CONTEXT_STEPS=0` to skip those. A file that uses them sets bit 45
as well.

## Why

A column is written from its own values, or from one or two earlier
columns where an exact rule connects them: linear prediction,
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

## Choosing a column order

[Squish](https://doi.org/10.1145/2939672.2939867) chooses which columns
to code first so their values can help predict the others. Here the
writer tries one move in compact mode, reusing the context model. It
samples 16,384 rows in eight runs and writes the table once. The sample
estimates the gain. A different distribution in the rest of the table,
or the effect on later columns, can still make the file larger.

* For three adjacent columns where the first two are integers and
  their difference often equals the third, try the second and third
  first. For example, put the scheduled arrival and delay before the
  arrival time. Compare the estimated cost of coding the difference
  given the third column, plus that column, with the cost of the first.
  Count the predictors each of the first two columns could lose,
  including the first as a key for the second. Require half a bit per
  row in savings, even allowing the third to cost nothing in the
  original order. This trial needs steps and derived columns.
* A run of at least 24 columns that change little from row to row can
  push a useful key out of the history. Try the six columns before the
  run as keys for the first active column after it. Require a bit per
  row in savings over coding it alone or given the previous row. Then
  write the end of the run first, and all other columns after it in
  their order. The 13 to 18 columns that stay between the key and the
  active columns let six of those have the key, and can still have it
  themselves. If the key was written before, it is a reference and does
  not enter the history again. Then the active column and up to five
  after it go ahead of the run instead, next to where the key is,
  stopping before a column with over a quarter of its sample distinct.

The second move used to put the active columns there every time. That
made them older than the run's number columns, and a row map takes its
rows from the 32 newest. In `hospital_events`, the one workspace with
such a run, a smaller table then had no column left that paid for its
map, which cost far more time than the search (#823). In millions of
instructions on an Apple M4, the least of five:

| `hospital_events`, compact | File, bytes | Save | Load |
| --- | ---: | ---: | ---: |
| No move | 228,274 | 3,793 | 732 |
| Active columns before the run | 191,116 | 4,134 | 743 |
| End of the run first | 164,936 | 3,738 | 724 |

Columns at the end of the run lose the keys before it. That matters
where they are not attributes of a case, but fields that only some
events fill in. In synthetic logs of 131,072 events with such a run of
30 columns, the file was as large as with the active columns first for
30 attributes, 0.5% larger for 30 fields, and 1.4% larger for 20
attributes and then 10 fields. No move at all took 14 to 16% more than
either. Putting all of the run first cost 1.5% in the second case.

The end of the run goes ahead of every column, not just of the key, so
that the first columns are newer than it as well. With 12 columns of
random doubles before the key, a table and half of its rows took 6.24 MB
that way, and 7.86 MB with the end of the run right before the key.

This applies to data frames of 3 to 256 equal-length logical, integer,
double or character columns, with 16,384 to 2,097,152 rows. The writer
skips active row maps, class wrappers and columns with attributes more
complex than plain character vectors. It also skips ALTREP columns,
except that one of R's wrappers counts as the vector inside it, under
the conditions in [row-maps.md](row-maps.md) (#695).
It also skips tables that R has wrapped to change their attributes.
Set `RWS_COLUMN_ORDER=0` to disable both trials. Disabling contexts
also disables them.

A move sets bit 49 and adds 13 bytes before block compression. The
marker in place of an attributed list's length is followed by the length
and three zero-based bytes giving the first, middle and last positions.
The span from middle through last precedes the one from first through
middle minus one. Within each span the order stays the same. Object
numbers and compression histories follow stream order. The reader
checks the bounds and places each item directly in its original slot.
It needs no permutation array or extra copy of the table. An older
reader rejects the feature bit before restoring any bindings.

With `rws_write()` in compact mode, on the same tables with the switch
off and on, peak resident memory in MiB was the median of three fresh
R processes per measurement on macOS (`/usr/bin/time -l`). A write
includes loading the source data. A read starts from the file alone.

| Table | Bytes off | Bytes on | Write MiB off / on | Read MiB off / on |
| --- | ---: | ---: | ---: | ---: |
| `nycflights13::flights` | 1,620,338 | 1,514,003 | 283 / 288 | 163 / 168 |
| `eventdataR::hospital` | 234,026 | 187,823 | 494 / 488 | 236 / 239 |

Against `6d298f3`, `tools/compare-builds.R --runs=3` measured 29
workspaces as named lists in memory. Three shrank in compact mode,
by 106,335 bytes each for `flights` (1.29%) and `flight_models` (1.12%),
which contain the same table, and 46,019 bytes for `hospital_events`
(16.60%). Together the 29 went from 159,856,030 to 159,597,341 bytes
(0.16%). The other 26 and all 29 in balanced mode stayed the same size.
Compact writes took 14.28 s before and 14.39 s after in total, reads
1.73 s and 1.78 s. The benchmark uses the fastest time of each build
for each workspace. Timing differences this small vary between runs.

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
context is new. A model of more than 256 contexts for each coded byte
is not written (#557): a key of distinct ids makes a context on every
row without costing a bit, so a model could otherwise take hundreds of
MiB for a column of a few hundred bytes. At 00a7c0e, the 526 coded
columns of `tools/workspaces.R` make at most 12.4. The range coder is
Martin's of 1979, over 64 bits and in digits of a byte. The encoder adds
a carry to the bytes it has already made, which stay in memory until the
column is done, and the decoder keeps only how far the number it reads
is above the encoder's.

An earlier coder had no carries. In compact mode on clinical_trial,
health_records and hospital_events, this one took 17 to 98 bytes less,
and saves and loads took as long as before.

## The layout

A logical, integer or double vector has `RWS_CONTEXT_MARKER` in place of
its length, then

- the rows, the number of distinct values, a model byte and the number
  of contexts, as varints but for the two bytes;
- each context's key: 0 for the row before, or 1 for the newest key in
  the history below, 2 for the one before it, and so on to 24;
- the size of the coded bytes;
- the distinct values, in order of first use, as a payload of the
  vector's kind;
- the coded bytes.

The model byte holds the weight's power of two in its first two bits,
and in the third whether the counts of every context go up. Its fourth
and fifth bits say what the numbers are of: 0 for the values, 1 for the
steps and 2 for the differences from a key. A column of differences has
that key after the contexts' keys, as a varint, numbered as derived
columns number theirs: 1 for the newest key of the derived history, and
so on to 16, then 17 for the newest column written through a row map. A
string dictionary (`RWS_STR_DICT`) has the same fields in place of its
rows and labels, then its labels as strings, then the coded bytes of its
indices. A coded dictionary can have more labels than the 4,096 of an
ordinary one (#485). A file that has one sets bit 44 as well.

The reader rejects a stream without bit 43; bit 44 without bit 43 or
without dictionaries; a layout on a vector of another kind; rows outside
1,024 to 67,108,864; no distinct values or more than rows; a dictionary of
more than 4,096 labels without bit 44; a model byte with another bit set
or a weight of 8; more than three contexts; a key that is not in its
history or has another number of rows; fewer than 8 coded bytes, or
fewer than the rows need; a model that makes more than 256 contexts for
each coded byte; coded bytes that the decoder ends before or after, or
that are a number other than the encoder's; and numbers that use more or
fewer distinct values than the stream gave. It
also rejects steps or differences in a stream without bit 45, on a
vector that is not integer or double, or as the indices of a
dictionary; a fourth and fifth bit of 3; and a difference whose key is
not in the derived history of a stream with bit 25, has another number
of rows, or is a double for an integer column. Bit 45 without bit 43 is
an error in the header.

## The history of keys

Both sides keep the newest 24 logical, integer and double vectors of
1,024 to 67,108,864 elements, and the indices of string dictionaries of
that length, whether they were coded or not, as four bytes a row: the
values, or for doubles the two halves of their bits combined. The oldest
leave first until the 24 keys take at most 256 MiB. The writer keeps them
whenever it tries the layout, and the reader only for a stream with bit
43. A vector written as a [payload reference](payloads.md) enters the
history as well, and dictionary indices enter in the pieces that a
reader has them in. The keys for [prediction](prediction.md) and for
[column blocks](columns.md) share the copy of those that this history
makes. A character column written through a
[row map](row-maps.md#character-columns) has no indices, so it does not.

### Longer tables

The budget is that of [row maps](row-maps.md), and one key of the most
rows fills it. Up to 2,796,202 rows it holds all 24 keys, and fewer of
longer columns. In format 1 the history had 48 MiB, enough for 24 keys of
524,288 rows, and none of more than 2,097,152 (#769). Longer vectors were
the keys of a second history of 256 MiB, numbered from 25, so that readers
from before it still took the files of shorter tables. Format 2 has the
one history. A long vector now takes a number between a shorter key and
its column, which it did not in the first of the two.

A column that is coded as its differences from an earlier one of more
than 24 MiB has the file set bit 31, as a [selection](row-maps.md) from
such a column does: a reader
keeps the rows of a derived key past that many bytes only where a file
says it uses them.

A character column of more than 2,097,152 rows has a coded dictionary of
[more labels](#more-labels) only up to the 524,288 that one of that many
rows can have. The writer tries all of a dictionary's labels as text and
keeps its table of them for the next column, and neither grows with the
longer columns.

What a file can make a reader keep is bounded as before by the vectors
it has the reader make: the keys are those vectors, lent where they
are logical or integer, and four bytes a row for a double or a string,
whose own vector takes eight. The coded column's numbers take four
bytes a row, and no column has more than 16,384 rows for each of its
coded bytes. A writer gives back what coding a column took after each
table, down to 1 MiB an array, and the 4.3 MiB of a sample's counts after
one of more rows than a sample has. A reader decodes the numbers of a
logical, integer or double column in the vector that its values then
replace them in. It has an array for those of a string column alone, and
keeps that of the longest, and the coded bytes and distinct values of any
column, for the next one until the load ends: 16 MiB of numbers after a
table of 3,000,000 rows with strings and 256 MiB after one of 67,108,864,
as the arrays grow by doubling, where 8 MiB was the most.

The tables that find a context, and a number in one that has many, take 16
bytes a slot and double once they are three quarters full. That was at one
half until [#781](https://github.com/kevinushey/rws/issues/781). They were
the most that a compact save of `covid` held.

## What the writer tries

The trial runs on a column of a data frame of at least two columns, with
1,024 to 67,108,864 rows and at least two distinct values, and on some
[vectors outside one](#lists-and-environments). It comes before
those of the one-column dictionary and of missing masks. An integer or
double matrix of at least two rows and two columns has layouts of its own
and skips it. A logical, integer or double column can have no more distinct
values than a quarter of its rows, or three quarters from 16,384 rows on;
see [Many distinct values](#many-distinct-values). A character column takes the trial when
it takes a local dictionary, which holds up to 4,096 labels and at most one
for every two elements, and when it has more labels but no more than a
quarter of its rows, or than 524,288; see [More labels](#more-labels).

1. It takes a sample of 16,384 rows in eight runs spread over the
   column, so that the row before is usually the one before. A numeric
   column of more distinct values than a quarter of its rows gets 2,048.
2. It codes the sample with each key alone. With more than six keys and
   a sample of more than 2,048 rows, it first codes a separate sample of
   2,048 rows, in eight runs spread over the column as well. It keeps
   the best six keys. Below 32,768 rows the next trial visits over
   half the column, so it tries only the three best remaining keys at
   each level. The fourth can still pair with the first key chosen.
   A sample uses the same rows from one trial to the next. Each row keeps
   its context number in the levels already chosen, so a trial looks up
   only the level it adds. The counts, and so the choice, are those of the
   model that codes the column.
3. It adds a level while one makes the sample's bits 0.5% smaller, to
   at most three.
4. It tries the weights 1, 2 and 4, and counts going up in every
   context, on the contexts it chose.
5. It estimates the column's coded bytes from the sample's, and if that
   could beat the column's blocks, codes the whole column. For this
   estimate it adds back what group lookup, numeric runs, dominant values and
   [scattered changes](columns.md#scattered-changes) saved on the blocks.
   The sample pays for learning thousands of groups over fewer rows than
   the column does. The final comparison uses the actual cost of each
   numeric column or string dictionary index. In compact mode the blocks
   are measured only until they take more than the estimate, a sixteenth
   of it and the margin below. A column that codes in less than that has
   won, whatever the rest of its blocks take. For any other the rest is
   measured, and the column is weighed against all of its blocks. A column
   of one block is always measured in full. A column whose blocks take so
   little that coding it in no bytes would not save the margin is left to
   them before a sample is taken.
   When the sample chose no context, the coded bytes follow from how
   often each value comes up. The writer counts all of the rows for that,
   and does not code a column that cannot win. The count is a lower bound:
   on 583 columns of 1,024 to 200,000 rows, each at three weights, it was
   never over, and from 20,000 rows on at most 1% under. It also stands in
   for the sample's estimate where that is less, as it is for a column of
   thousands of values, of which a sample misses many.
6. When group lookup won a block and the sample chose the preceding
   row followed by a key, the writer also codes the whole column with
   that key alone, at weight four. It keeps the smaller header and
   coded numbers. This trial is for the original values and dictionary
   indices, since the lookup says nothing about steps or differences.

For example, a home block in `commutes` always belongs to the same
tract. At 7eea5f1 the sample picked the preceding tract first and
`h_geocode` second for `h_tract`. The reader had to learn 115,886
contexts, many for the same block with different preceding tracts.
Using just the block takes 20,989 contexts and 25,461 coded bytes
instead of 88,291. On an Apple M4 Pro the time to decode those
indices fell from 21 ms to 4 ms. The existing reader can load either
file. Files already written with both levels keep both until saved
again.

The coded layout is kept only if, with its distinct values, it is
smaller than the blocks by a sixteenth of them and by a byte for every
64 rows. A reader takes no layout that expands more than 65,536 times,
nor a vector of more than 65,536 times the bytes of its stream. So the
coded bytes, and the blocks they are written in, must come to at least
a 65,536th of the column's: a 16,384th of the rows for integers and
indices, an 8,192nd for doubles. A column that the model all but knows
is left to its blocks past about a million rows, which take little for
it anyway. So is one whose model makes more than 256 contexts for each
coded byte, such as a rare flag that follows a few ids repeated among
thousands that are not. A one-column dictionary or a missing mask has
to beat the coded size, not the blocks', to be used instead.

From 65,536 rows on, the writer first looks at the 16,384 rows that it
samples. If enough of them repeat a value, it measures blocks up to a byte
for every 64 rows. A column whose blocks end before that has nothing to
save, and is not numbered.

### Lists and environments

A list of vectors can hold the columns of a table, and so can the variables
of a workspace. The trial also runs on the elements of a list that is no
data frame, and on the variables of an environment, where there are two or
more. It is the same trial, with the same margin, and a reader needs
nothing new for it. Attributes, the cells of a pairlist and the only
element of a list are left out.

Most such vectors have nothing to do with one another, and a trial can take
as long as the rest of the write. Two things keep that down:

- A vector is not numbered if the 16,384 rows looked at first repeat too
  few values. A column of a data frame still is.
- Once three trials in a row lost on vectors of the same length, the writer
  passes over the next vector of that length, then 2, 4, 8 and 16 between
  the ones it tries, until one wins. It does the same for the
  [blocks of a vector](prediction.md#passing-over-blocks). A vector given
  up before its sample was coded leaves the count as it is. The columns of
  data frames are always tried and never count. The diagnostics count the
  trials that lost as `context_lost`, the vectors passed over as
  `context_waited`, and the columns and vectors that were counted and not
  coded as `context_ruled_out`.

One count for all lengths would have given up 4.4% of what the trial saves
on the workspaces, most of it on a list of models where fifty residual
vectors that lose come before those of the next model. With a count for
each length, it gives up 0.1%. The writer remembers the last four lengths.

[What this saves](#lists-and-environments-on-the-workspaces) is below.

### Many distinct values

A coordinate can have few rows for each value and still follow from
another column. So from 16,384 rows on, a numeric column takes the trial
with up to three quarters as many distinct values as rows. Only its own
values do: its steps and differences, and the labels of a character
column, keep the limit of a quarter, as does a shorter column. The reader
has always taken as many values as rows, so rws 0.3.0 reads these files.

Most such columns gain nothing, and coding a sample takes longer with
more values in it. Past a quarter the contexts are therefore chosen on
2,048 rows. [What it saves](#many-distinct-values-on-the-workspaces) is
below.

### More labels

A character column of more labels than a local dictionary holds has no
blocks of indices to beat, since no other dictionary can have so many
labels. It is written as its strings one by one, or in chunks of 65,536
rows with up to 16,384 labels each ([large-dictionaries.md](large-dictionaries.md)).
Its labels cost about the same in all three, so the coded indices have
to beat what the others take beyond them:

1. The column is tried as text, as the strings are written one by one,
   with references as steps from the one before where they would be
   written so, and so are its labels alone. The coded indices have to
   beat the difference by the margin above, a sixteenth of it and a byte
   for every 64 rows. A column of earlier strings in small steps can take
   less than its labels alone, and is then never coded. In compact mode,
   each block of the trial is matched against the text before it, as the
   writer matches a block of text against up to 2 MiB of the text before
   it: the trial starts from a copy of what the writer has. A table whose
   strings an earlier vector has in the same order then keeps them.
2. If chunks are not tried, the column is coded. If they are, the trial
   that `write_chunks()` makes of the column's first region is made. If it
   finds that a dictionary does not save there, no chunks would be
   written, and the column is coded. If it does, what the region then
   takes, for each row of the column, stands for chunks: the coded indices
   have to beat what that takes beyond the labels, by the margin. The trial
   starts with the indices, and ends there if the coded ones beat those
   alone, or if the region is [grouped](large-dictionaries.md#grouped-columns)
   and needs no trial against the strings.

Each step decides a column that the others would get wrong:

- Without step 2, beating only the strings, `playerID` of the
  Lahman batting table, whose rows run by player, was coded: 122,463
  bytes in the table, where chunks wrote it in 88,857, and the baseball
  workspace came out 0.7% larger.
- With the coded indices having to beat the same indices as blocks in
  place of step 2, `h_geocode` of the commutes table was left as it was:
  its indices came to 633,550 bytes as blocks and 603,721 coded, but
  chunks lose on it to the strings, which wrote 758,340 bytes. Coded,
  the table came to 1,090,424 bytes instead of 1,143,502.
- With step 2 asking only whether chunks save, `w_geocode` went to
  chunks too, and the commutes table came to 1,090,424 bytes instead of
  1,060,606. So did a table whose key numbers 17,220 labels as their
  first uses, at 216,171 bytes, twice what it takes coded: its indices
  take next to nothing as blocks, and chunks saved 0.7% over the
  strings.

There was one more step until
[#827](https://github.com/kevinushey/rws/issues/827): a column whose coded
indices beat the indices of one dictionary as blocks was coded without a
trial of chunks. `ENCOUNTER` of the health records' `observations` needed it,
since the trial of a whole region put chunks ahead by its own bytes, and the
table came to 824,324 bytes instead of 783,416. The trial of part of a region
does not. Measuring the blocks of that column and another took 2.5% of the
time that saving the workspace does.

## Steps and differences

The times of a sorted event log, and the end of a span, have about as
many values as rows. Their steps, and the end's difference from its
start, take a few: the common gaps between events, and the common
durations (#486). An integer or double column can be numbered by its
steps, each element less the one before it and the first as it is; or
by its differences from a key of the derived history with as many rows,
each element less the key's. The numbers are then coded as above, with
the contexts the trial picks for them. The reader decodes the numbers,
then adds up the steps, or adds back the key.

Integers are taken modulo 2^32, so that every integer column, NA too,
comes back. A difference of an integer column takes an integer key. A
double column is taken only if each element is a whole number of at
most 2^52 in magnitude, and not `-0`, and so is a double key; an integer
key counts NA as -2^31. Two such numbers differ by a double, and add
back to it, exactly. Dates and times of whole seconds are such doubles.
A number is taken for whole by its bits, after a round trip through an
integer, so that a subnormal is not, even for a program that treats
subnormals as zero. Rounding down makes a sum that cancels `-0`, which
both sides make `+0`.

After the trial of its values, a column of whole numbers has one more,
unless the values already take less than a byte for 96 rows:

1. Its steps, and its differences from each of the newest eight derived
   keys that keep them whole on the sample, are scored by the bits they
   take on a sample of 2,048 rows with no context, plus 16 for each
   distinct number. The best of them goes on, once a double key has been
   checked on every row.
2. It is scored again on 16,384 rows, unless the 2,048 put it at over 1.5
   times what it may take. Fewer rows make more of learning the numbers.
3. If that score, scaled to the column, is under what the values take,
   coded or in blocks, by a byte for 96 rows, it is tried as the values
   were. It is kept only if it is smaller than the values coded, or than
   the blocks by the same margin. A column of at most 2,048 rows is tried
   for any saving, and so is a difference where the values were not worth
   coding. The scores have no contexts, which may do much for a
   difference though they did nothing for the values: an arrival less its
   schedule is the delay, which may be a column of its own.

Contexts seldom take a transform far below its score with none, and a
trial costs what the values' did, whether it saves a few bytes or most
of the column. [What the trial costs](#what-the-trial-of-steps-costs) has
the counts behind these limits.

Differences use the derived history, which balanced and compact modes
keep unless `RWS_DERIVED=0`. A file of differences sets bit 25 so the
reader keeps the same keys.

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
| clinical_trial `adlb` | 83,652 × 115 | 1,030,853 | 418,597 (−59.4%) | −33.8% | −59.9% |
| clinical_trial `advs` | 65,032 × 105 | 459,567 | 253,447 (−44.9%) | −37.7% | −45.6% |
| `eventdataR::hospital` | 150,291 × 98 | 349,757 | 239,409 (−31.5%) | −31.9% | −44.5% |
| health_records `observations` | 299,697 × 8 | 996,172 | 996,172 (0.0%) | −28.9% | −30.9% |
| commutes `od` | 360,924 × 15 | 1,319,141 | 1,143,502 (−13.3%) | −25.2% | −34.0% |
| health_records `encounters` | 53,346 × 15 | 1,263,843 | 1,171,914 (−7.3%) | −18.4% | −20.7% |
| flight_tables `flight_weather` | 336,776 × 33 | 2,592,560 | 2,009,040 (−22.5%) | −17.2% | −28.3% |
| health_survey `nhanes` | 9,254 × 96 | 441,694 | 361,157 (−18.2%) | −15.0% | −19.1% |
| baseball `batting` | 128,598 × 22 | 1,178,193 | 1,002,918 (−14.9%) | −13.3% | −15.1% |
| flights `flights` | 336,776 × 19 | 2,241,802 | 1,699,552 (−24.2%) | −11.7% | −27.0% |
| covid `countries` | 229,743 × 10 | 2,141,200 | 2,033,216 (−5.0%) | −7.4% | −7.4% |
| growth_panel `pwt` | 12,810 × 52 | 1,174,830 | 1,168,370 (−0.5%) | −0.5% | −1.1% |

The loads of those with a coded column took 1.4 to 7 times as long:
`adlb` 45 → 75, `hospital` 46 → 66, `flights` 30 → 87, `nhanes` 3 → 20.

Those were measured before string columns of more labels than a local
dictionary holds could be coded (#485). With them, `observations` came
to 783,416 bytes (−21.4%), from `ENCOUNTER` (20,031 labels) and `VALUE`
(4,822), and the commutes table to 1,060,606 (−19.6%), from `h_geocode`
(20,989) and `w_geocode` (9,428). The other tables are unchanged: `batting` has such a column,
`playerID` (24,011 labels), which is left to chunks, and the rest have
none. The extra trial for `h_tract` is under
[What the writer tries](#what-the-writer-tries).

### The workspaces

The 29 workspaces of `tools/workspaces.R`, three runs each with
`tools/compare-builds.R`: main at 9376b12 against this branch at 177dd5c,
after which no commit changes what is written. Balanced files are
byte-identical, and every round trip is identical. In compact mode, 21
workspaces have a coded column; air_temperature, digits, exchange_rates,
github_events, microarray, portfolio, rna_seq and stock_returns do not.
Times are in milliseconds.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| clinical_trial | 1,596,480 | 774,497 | 51.5% | 913 → 2,076 | 81.8 → 124 |
| hospital_events | 410,505 | 286,911 | 30.1% | 418 → 883 | 52.8 → 73.6 |
| flight_tables | 3,084,874 | 2,200,336 | 28.7% | 1,276 → 2,045 | 63.5 → 215 |
| flights | 9,634,240 | 8,162,280 | 15.3% | 1,326 → 2,025 | 91.6 → 227 |
| commutes | 1,363,532 | 1,177,497 | 13.6% | 229 → 452 | 18.5 → 73.1 |
| flight_models | 11,004,173 | 9,580,472 | 12.9% | 1,733 → 2,453 | 103 → 242 |
| transit_ridership | 358,944 | 323,561 | 9.9% | 129 → 243 | 1.1 → 4.2 |
| baseball | 3,113,452 | 2,869,263 | 7.8% | 689 → 1,191 | 34.6 → 92.8 |
| electricity | 937,815 | 866,590 | 7.6% | 140 → 154 | 5.1 → 8.2 |
| health_survey | 2,966,601 | 2,770,834 | 6.6% | 1,798 → 2,958 | 20.1 → 58.2 |
| livestock | 138,344 | 130,411 | 5.7% | 5.9 → 14.6 | 0.4 → 1.8 |
| health_records | 2,499,413 | 2,376,679 | 4.9% | 213 → 364 | 30.0 → 39.9 |
| bike_trips | 1,814,287 | 1,750,436 | 3.5% | 168 → 232 | 16.0 → 25.5 |
| covid | 3,409,949 | 3,301,965 | 3.2% | 203 → 348 | 16.5 → 37.3 |
| storm_tracks | 603,077 | 593,754 | 1.5% | 24.1 → 74.5 | 5.6 → 8.6 |
| census_income | 2,325,456 | 2,297,902 | 1.2% | 603 → 725 | 20.1 → 28.3 |
| email_network | 1,106,753 | 1,101,032 | 0.5% | 91.6 → 131 | 5.4 → 8.9 |
| diamonds | 7,295,134 | 7,261,722 | 0.5% | 550 → 637 | 33.5 → 41.7 |
| growth_panel | 2,029,007 | 2,022,547 | 0.3% | 278 → 316 | 4.0 → 5.1 |
| single_cell | 14,098,177 | 14,072,929 | 0.2% | 829 → 846 | 47.4 → 49.5 |
| shakespeare | 7,114,145 | 7,108,547 | 0.1% | 484 → 483 | 79.0 → 83.4 |
| All 29 | 167,689,036 | 161,814,843 | 3.5% | 14,225 → 20,770 | 971 → 1,691 |

### Lists and environments on the workspaces

Main at f31f4cb2 against this branch at b4a3f52d, in compact mode, three
runs each. The other 22 workspaces came out the same, and every round trip
is identical.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| flight_models | 4,620,485 | 3,789,911 | 18.0% | 846 → 819 | 189 → 220 |
| diamonds | 6,509,970 | 5,537,230 | 14.9% | 528 → 729 | 30.7 → 125 |
| census_income | 1,618,365 | 1,492,713 | 7.8% | 384 → 408 | 24.4 → 31.7 |
| shakespeare | 7,018,168 | 6,845,201 | 2.5% | 240 → 320 | 103 → 129 |
| rna_seq | 17,116,178 | 16,884,605 | 1.4% | 266 → 341 | 167 → 222 |
| email_network | 1,068,237 | 1,067,258 | 0.1% | 120 → 123 | 10.0 → 11.9 |
| health_survey | 2,386,864 | 2,386,192 | 0.0% | 706 → 709 | 55.4 → 52.0 |
| All 29 | 125,807,534 | 123,472,377 | 1.9% | 8,401 → 8,567 | 1,661 → 1,835 |

Lists of 300,000 rows that contexts cannot help show what the trials cost.
"Every trial" is a build that ran each to its end, with neither the count
nor the lower bound:

| List | Before | Every trial | After |
| --- | ---: | ---: | ---: |
| 10 vectors of normal draws | 35 | 50 | 38 |
| 10 vectors of two decimals | 71 | 139 | 84 |
| 20 vectors of 50 codes | 40 | 127 | 48 |
| 20 vectors of 5,000 codes | 47 | 192 | 61 |
| 20 vectors of 50 labels | 33 | 132 | 45 |

### Many distinct values on the workspaces

Main at 94a918f2 against the limit of three quarters, in compact mode.
Every round trip is identical, and the other 25 files are as large as
before.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | ---: | ---: |
| bike_trips | 1,193,083 | 1,016,770 | 14.78% | +5.5% | +10.1% |
| covid | 2,964,377 | 2,844,732 | 4.04% | +9.4% | +30.9% |
| health_records | 1,964,281 | 1,937,461 | 1.37% | +3.6% | +4.2% |
| electricity | 872,716 | 864,083 | 0.99% | +2.1% | +12.5% |
| All 29 | 156,160,603 | 155,829,192 | 0.212% | +0.5% | +1.0% |

By the [scorecard](codec-scorecard.md), that is 231 ms for each MiB saved
(limit 250), with saves of the workspaces that gain under 1% at most 1.8%
slower at the 95th percentile (limit 5%). The machine was busy, so the
times are not wall times: they are the change in instructions, at each
workspace's own time per instruction. The control, main against main,
came to 0.07% at the 95th percentile.

What was tried, from the same base:

| Limit | Sample | Saved | ms/MiB |
| --- | ---: | ---: | ---: |
| 50% | 4,096 | 213,608 | 222 |
| 60% | 4,096 | 333,253 | 239 |
| 75% | 4,096 | 333,253 | 249 |
| 90% | 4,096 | 333,253 | 249 |
| 75% | 2,048 | 331,411 | 217 |

The last is what the writer does, and its 217 is from another run than
the 231. An earlier prototype raised the limit with no smaller sample,
which cost 876 ms/MiB, and for strings, which made the GitHub events
larger.

### More labels (#485)

The same 29 workspaces, main at ff6bee5 against 4229831, which adds
this change to it, one run each in both modes: balanced files are
byte-identical, and in compact mode the 26 workspaces without a string
column of that many labels are too. The other three, nine runs each, are in the table.
Every round trip is identical. Other jobs kept the machine's load
average between 8 and 23 through the comparison, so the times are higher
than those above.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| health_records | 2,376,679 | 2,162,311 | 9.0% | 328 → 404 | 37.3 → 52.0 |
| commutes | 1,177,497 | 1,094,598 | 7.0% | 425 → 470 | 66.2 → 86.2 |
| baseball | 2,869,263 | 2,854,463 | 0.5% | 1,079 → 1,112 | 87.6 → 88.2 |
| All 29 | 161,814,851 | 161,502,784 | 0.2% | | |

In baseball, `birthCity` of `people` (5,452 labels) is coded: the table
alone went from 761,415 bytes to 746,392. The `playerID` columns of
`batting`, `salaries` and `seasons` are written as they were, and their
trials are most of the 33 ms: each of those tables alone took 22, 9 and
11 ms longer to write.

### What was tried

- **The sample.** 8,192 rows left the flights workspace 3.8% larger;
  32,768 rows made the tables about 0.3% smaller.
- **Screening.** Ranking each key alone on 2,048 rows, and only then
  scoring the best six on the whole sample, cost no bytes on the
  tables above at bfe7bd2.
- **Settings.** Trying the weights and the update of every level took
  1% to 2% off the coded tables: the clinical trial workspace came to
  765,642 bytes with them, and 775,005 without, at an earlier margin.
- **The margin.** At bfe7bd2, without a byte per 64 rows, the clinical
  trial workspace came to 764,970 bytes, the event log to 262,166 and
  the commutes to 1,164,023, and they loaded in 178, 135 and 93 ms. With
  it, 775,093, 286,335 and 1,177,497 bytes in 141, 75 and 69 ms. A byte
  per 32 rows gave 785,929, 302,985 and 1,213,726 bytes.

### Steps and differences on the workspaces

The 29 workspaces again, compact mode, main at 28d6849 against 6a9a39e
(#486, with main merged). Every round trip is identical, and balanced
files are unchanged. The other 18 workspaces are byte-identical.

| Workspace | Before | After | Saved | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| health_records | 2,376,679 | 2,099,402 | 11.67% | 335 → 344 | 38.9 → 58.2 |
| hospital_events | 286,911 | 270,606 | 5.68% | 836 → 858 | 70.5 → 70.7 |
| bike_trips | 1,750,436 | 1,669,743 | 4.61% | 231 → 233 | 31.2 → 33.4 |
| flights | 8,162,280 | 8,138,450 | 0.29% | 1,965 → 1,996 | 195 → 204 |
| flight_models | 9,580,472 | 9,556,642 | 0.25% | 2,375 → 2,411 | 220 → 214 |
| storm_tracks | 593,755 | 592,596 | 0.20% | 60.3 → 64.2 | 8.5 → 9.6 |
| diamonds | 7,261,722 | 7,257,187 | 0.06% | 627 → 630 | 45.1 → 42.4 |
| livestock | 130,411 | 130,355 | 0.04% | 13.6 → 14.9 | 1.9 → 2.0 |
| health_survey | 2,770,833 | 2,769,657 | 0.04% | 2,640 → 2,699 | 52.9 → 53.1 |
| github_events | 2,959,985 | 2,959,012 | 0.03% | 301 → 307 | 56.9 → 55.5 |
| clinical_trial | 774,497 | 774,467 | 0.00% | 1,845 → 1,877 | 122 → 123 |
| All 29 | 161,814,826 | 161,384,962 | 0.27% | 19,877 → 20,314 | 1,609 → 1,633 |

The columns that gained most, in bytes before and after: the health
records' `STOP` from its differences from `START`, 136,628 → 29,743;
their `DATE` and `START` from their steps, 139,092 → 71,455 and
104,546 → 60,044; the bike trips' `ended` from `started`, 154,229 →
84,050, with no context; the event log's timestamps from their steps,
36,579 → 23,573. Doubles of dates and
times in whole seconds make up 335 KB of the 419 KB that the probe below
found.

The commutes table gains nothing. Its counts are sums of each other, but
the contexts already capture that: `SA01` takes 43,011 bytes from its
values and 43,031 from its differences from `S000`.

What was tried, with a probe at 4cd2cad that coded each column of whole
numbers from its values, its steps, and its differences from each of the
eight newest whole context keys, every one in full, and kept the
smallest:

- **Steps only.** 161,500,017 bytes (0.19%), in 23.3 s of saves against
  21.7 s on main. With differences, 161,283,293 (0.33%) in 32.1 s.
- **Screening.** Of the probe's 419 KB, the best candidate by the bits
  of its sample with no context finds 379 KB, and the best two 397 KB.
- **The gate.** With no gate, the workspaces came to 161,356,329 bytes in
  24.2 s of saves. On the 14 workspaces with a coded transform or a
  slower save, the gate keeps 400 KB of the 429 KB they gain (93%) and
  saves in 13.5 s instead of 14.7 (main: 12.8 s). Trying in full what
  the sample puts at up to 1.25 times the values kept 416 KB in 13.8 s.

### What the trial of steps costs

Compact mode, the 29 workspaces and 284 data sets of installed packages
(#822). The work is what `RWS_CONTEXT_STEPS` adds to a save, in millions
of instructions on an M4, before (89bc4e7e) and after. It includes the
moves of [the column order](#choosing-a-column-order) that count on a
difference, which this did not change.

| | Work | | Saved, bytes | |
| --- | ---: | ---: | ---: | ---: |
| | Before | After | Before | After |
| health_survey | 806 | 434 | 1,181 | 1,181 |
| flight_tables | 631 | 376 | 63,973 | 63,973 |
| flights | 607 | 340 | 149,979 | 149,979 |
| flight_models | 603 | 337 | 149,979 | 149,979 |
| baseball | 551 | 185 | 0 | 0 |
| census_income | 291 | 54 | 0 | 0 |
| hospital_events | 265 | 173 | 16,303 | 16,303 |
| commutes | 260 | 203 | 8,804 | 8,804 |
| clinical_trial | 206 | 20 | 0 | 0 |
| health_records | 190 | 176 | 264,146 | 264,146 |
| email_network | 188 | 179 | 0 | 0 |
| All 29 | 4,935 | 2,592 | 665,529 | 665,529 |
| 284 data sets | 17,820 | 5,591 | 268,389 | 267,586 |

Before, the workspaces had 478 columns of whole numbers to screen. The
best transform of 124 was tried in full, and 30 of those beat the values.
`health_survey` tried 38 and won 5, for 1 KB, and `baseball` tried 6 for
nothing. The screens took as long as the trials, since each of up to nine
candidates was scored on 16,384 rows. Now 401 are screened and 66 tried,
and the same number win in every workspace.

- **The screen.** In all 79 trials that won, on the workspaces and the
  data sets, 2,048 rows rank first the candidate that 16,384 do.
- **The margin.** A byte for 64 rows gives up all that `commutes` and
  `storm_tracks` save, and makes `dplyr::storms` 1.9% larger. A byte for
  96 rows keeps them. Of the five data sets that lose anything,
  `Lahman::FieldingOFsplit` grows most, by 0.34%.
- **The exception for differences.** Without it, one of 150 made-up tables
  of planned and actual times came out 35% larger. The order of its columns
  had been changed for a difference that was then not tried.
- **Giving up after a few losses.** Not built. By the recorded trials,
  stopping after three in a row that lose would take another 12% off the
  screens and trials of the workspaces and 51% off those of the data sets,
  and give up 1.5 KB. But it passes over whatever comes later, however
  good: before the margin, the flights had two losers ahead of a column
  whose differences take 340 KB less than its values.
- **Correcting the estimate.** `email_network` still tries a column whose
  steps are mostly rare. The estimate of its contexts is a third under
  what it takes. Scaling that by what the counts of every row say
  spares the trial, but also turns down steps that make sorted
  neighbours of nodes 7 to 10% smaller.

### Tables of more than 524,288 rows

Main at 16b66685, whose history had 48 MiB, against format 1's
[second history](#longer-tables) of 256 MiB, in compact mode, on two
tables drawn out to 3,000,000 rows and on their first rows: the 19 columns of `nycflights13::flights`, a day at a time,
and the 8 of Synthea's `observations`, a patient at a time. Every round
trip is identical, and the balanced files are the same bytes. Times are
in seconds, from one run of `rws_serialize()` and `rws_unserialize()`.

| Table | Rows | Before | After | Save | Load |
| --- | ---: | ---: | ---: | --- | --- |
| flights | 600,000 | 2,872,086 | 2,872,086 | 0.49 → 0.51 | 0.16 → 0.17 |
| | 1,100,000 | 7,169,580 | 6,610,614 (−7.8%) | 0.78 → 0.79 | 0.30 → 0.31 |
| | 2,000,000 | 11,979,548 | 10,976,009 (−8.4%) | 1.38 → 1.38 | 0.58 → 0.54 |
| | 2,200,000 | 25,171,041 | 11,594,479 (−53.9%) | 0.91 → 1.54 | 0.07 → 0.68 |
| | 3,000,000 | 34,957,075 | 16,649,647 (−52.4%) | 1.21 → 1.94 | 0.10 → 0.80 |
| observations | 600,000 | 1,369,183 | 1,369,183 | 0.31 → 0.30 | 0.12 → 0.12 |
| | 1,100,000 | 2,353,029 | 2,353,029 | 0.58 → 0.58 | 0.21 → 0.21 |
| | 2,000,000 | 4,165,171 | 4,165,171 | 0.99 → 0.98 | 0.35 → 0.35 |
| | 2,200,000 | 6,080,163 | 3,926,813 (−35.4%) | 0.32 → 1.13 | 0.12 → 0.44 |
| | 3,000,000 | 8,375,592 | 5,522,020 (−34.1%) | 0.44 → 1.42 | 0.18 → 0.61 |

The tables as they come, of 336,776 and 299,697 rows, take 1,513,718 and
698,094 bytes, and 3,081,869 and 1,011,571 with `RWS_CONTEXTS=0`: 50.9%
and 31.0% less, which the long ones now keep. Between 524,288 and
2,097,152 rows the wide table gains, since its 19 columns no longer push
each other out of 48 MiB, and the narrow one is written as before. The
29 workspaces of `tools/workspaces.R` are the same bytes in both modes.

The columns of a table of more than 2,097,152 rows are still written in
their own order. A [move](#choosing-a-column-order) there can count on
differences from a column that the derived history has room for only in
a shorter table: with moves, flights took 11,953,355 bytes at 2,200,000
rows (3.1% more) and 16,526,100 at 3,000,000 (0.7% less).

The peaks of a save and of a load, each in a process of its own that
holds the table, in MiB of resident memory:

| Table | Rows | Save | Load |
| --- | ---: | --- | --- |
| flights | 1,100,000 | 251 → 253 | 235 → 236 |
| | 2,200,000 | 342 → 444 | 335 → 384 |
| | 3,000,000 | 433 → 556 | 426 → 495 |
| observations | 1,100,000 | 296 → 296 | 249 → 248 |
| | 2,200,000 | 258 → 489 | 236 → 432 |
| | 3,000,000 | 317 → 561 | 291 → 491 |

That is what coding a column takes at any length: at 1,100,000 rows,
where both builds code, the balanced saves peak at 200 and 152 MiB. Most
of it is the model and the column's numbers, not the keys, which are the
vectors themselves wherever they are logical or integer. With a second
history of 96 MiB the same saves and loads peak within 10 MiB of these,
and flights takes 11,788,084 bytes at 2,200,000 rows and 17,366,841 at
3,000,000 (1.7% and 4.3% more); with 144 MiB, 11,594,479 and 16,724,094
(the same, and 0.4% more). Observations takes the same from 96 MiB.

The keys cost most where each is a copy. A table of 26 string columns
of 3,000,000 rows, each mostly a function of one value in 40, takes
50,867,746 bytes on main and 16,130,688 here. Its save peaks at 990 →
1,046 MiB and its load at 1,329 → 1,542, or 1,002 and 1,385 with 96 MiB,
for 16,132,356 bytes. It loads in 2.9 s instead of 0.5.

A table of 67,108,864 rows, the most a coded column has, with five
columns of which three follow from the first: 227,569,844 → 207,001,112
bytes, saved in 12.7 s instead of 5.8 and loaded in 3.0 s instead of
0.5, with a peak of 7.5 GB instead of 6.8 for the two in one process. The
passes that do more for a row than step through it look for an interrupt
every 1,048,576 rows or every block: the coder, the numbering of values
and of a dictionary's indices, the trials of strings as text, and a
reader's gathering of the values. Its filling in of a dictionary's
strings looks every 4,194,304 rows, as an ordinary dictionary's does. A
scan, a copy or a running sum of a column does not, at any length.

## How fast a column decodes

A coded column is decoded a row at a time, from counts that the rows
before it left (#487). At 4cd2cad, a row of the 603 coded columns of the
21 workspaces above took 18 to 52 ns on an Apple M4 Pro by workspace,
29 ns on average. On 67 columns of clinical_trial, flights and commutes,
a row took about 420 instructions in 120 cycles, so little of it was
spent waiting, on the range coder's two divisions or on memory. A 64-bit
division takes 2.2 ns there, and comparing products in place of the
second one made decoding 2% faster. Most columns had 100 to 8,000
contexts, few enough to stay in cache. A row took 1.04 coding steps on
average, and in 71% of rows the context searched had no tree and took
1.4 entries to search. The rest was the work of the model's loop, which
counts the bits of a sample, codes and decodes alike, so that the three
cannot disagree. It now

- has a loop of its own for one level and for two, the levels of 92% of
  the coded rows, whose loops over levels unroll;
- finds a context that the model has without a call;
- finds the contexts of the levels with keys, up to the first with the
  row before, 256 rows ahead of coding them, where their lookups
  overlap. Contexts are then made out of the order of the rows, which
  changes which ones the model makes only once it has as many as it can.
  With no level of the row before, the order is the same; with one, a
  column is found ahead only if its rows times its levels are at most
  `RWS_CONTEXT_MAX_CONTEXTS`;
- starts a search of a context's tree, whose room is a power of two,
  below the top. Since then, that is a tree of
  [wide nodes](#larger-contexts-and-the-row-before).

Every coded byte is the same. Each change was worth 2 to 6 points of
the decoder's time on the M4. The 603 columns decoded alone, from bytes
dumped from the workspaces, the fastest of five runs:

| Machine | Compiler | 4cd2cad | This change |
| --- | --- | ---: | ---: |
| Apple M4 Pro | Apple clang 21 | 991 ms, 29.3 ns a row | 746 ms, 22.0 ns (−24.7%) |
| AMD Ryzen 9 5950X | gcc 14.2 | 938 ms, 27.7 ns a row | 752 ms, 22.2 ns (−19.8%) |

Timed inside the reader, as the 21 workspaces load, the decoder went
from 941 to 766 ms (−18.6%), 27.8 to 22.6 ns a row. With
`tools/compare-builds.R`, nine runs in each order, 4cd2cad first and
then last, and the geometric mean of the two, all 29 workspaces came out
byte-identical in compact mode and their round trips identical. Those
with a coded column loaded and saved in 9% less time in total, since
the writer's trials run the same loop. Times are in milliseconds:

| Workspace | Load | Save |
| --- | --- | --- |
| flights | 243 → 204 (−15.9%) | 2,206 → 2,058 (−6.7%) |
| flight_models | 249 → 216 (−13.3%) | 2,594 → 2,468 (−4.9%) |
| flight_tables | 228 → 200 (−12.4%) | 2,188 → 2,039 (−6.8%) |
| health_survey | 60.6 → 50.7 (−16.3%) | 3,119 → 2,591 (−16.9%) |
| clinical_trial | 129 → 122 (−5.8%) | 2,209 → 1,825 (−17.4%) |
| baseball | 95.5 → 85.0 (−11.0%) | 1,220 → 1,058 (−13.3%) |
| commutes | 72.0 → 65.9 (−8.5%) | 459 → 421 (−8.2%) |
| health_records | 40.5 → 37.5 (−7.4%) | 377 → 325 (−13.8%) |
| hospital_events | 74.9 → 70.7 (−5.6%) | 926 → 856 (−7.5%) |
| 12 others | −5.3% to +1.6% | −23.3% to 0.0% |
| The 21 | 1,531 → 1,390 (−9.2%) | 19,714 → 17,915 (−9.1%) |

The 8 workspaces without a coded column were within 2.6% either way.

Against this change with contexts turned off, nine runs with
`tools/compare-builds.R`, the 21 loaded in 757 → 1,336 ms, 1.76 times
as long: clinical_trial 1.46, flights 2.05 and commutes 3.34 times,
where 4cd2cad took 1.5, 2.5 and 4.0 in the table above.

Two changes of the coded layout were measured and left:

- **A coder that decodes without dividing**, such as rANS. The two
  divisions are at most a fifth of a row's time even now, and dropping
  one of them gained 2%. rANS takes counts that sum to a power of two,
  which an adaptive model's counts would have to be rescaled to after
  every row.
- **Columns coded as independent segments and decoded interleaved**, so
  that one segment's row runs while another's waits. Each segment needs
  a model of its own, which learns again what the others learned.
  Coding each of the 603 columns as 2, 4 or 8 segments, each numbering
  its values by first use with the same contexts and model byte, came to
  −0.2%, 0.0% and +0.1% of the coded bytes in total, before writing how
  each segment's numbers map to the column's values. That leaves the
  tables the coder is for worse off: the clinical trial's columns +4.2%,
  +9.1% and +14.9%, the event log's +0.9%, +3.4% and +6.5%, against
  columns of many values seen once, such as livestock's, −8.8% to
  −34.8%, which a model that forgets old counts might get as well. How
  fast it would decode was not measured.

### Counts with no context

Vectors outside data frames often have thousands of values and no context.
Each row then found its number in a binary tree of the counts, 14 steps
deep for 10,000 values, each of which waits for the one before. That made
diamonds, whose random forest has 100 such vectors, load in 179 ms instead
of the 33 it took as blocks. Now

- the tree has 16 counts to a node, each holding what comes before it
  there, so 65,536 values take four steps, and each step adds to a node or
  searches it with vector instructions. A node of 32 loaded at most 4%
  faster;
- the decoder first looks at the number that has come up most, which can be
  that of half the rows, and needs no search if that is it;
- a new number is told from the others with a product, which spares it the
  second division;
- the range coder moves all the bytes that a row takes or gives at once,
  since how many there are is hard to predict.

Every coded byte is the same: a test has the hashes of what the binary tree
wrote. Nanoseconds a row, for 34,000 rows of which some share have one
number and the rest are drawn with the chance of number `i` as `1 / i`:

| Values | None | A fifth | Two fifths | Three fifths |
| ---: | --- | --- | --- | --- |
| 20 | 22 → 20 | 22 → 20 | 21 → 19 | 21 → 15 |
| 300 | 33 → 27 | 34 → 27 | 33 → 24 | 32 → 18 |
| 4,000 | 40 → 27 | 40 → 26 | 40 → 23 | 39 → 17 |
| 8,000 | 41 → 32 | 42 → 30 | 39 → 23 | 38 → 17 |

The writer also measured the distinct values of each coded vector and then
compressed them again to write them. It now keeps up to 4 MiB of the blocks
it measured, as it does for a literal. diamonds went from 825 to 729 ms to
save, and from 179 to 125 ms to load.

### Larger contexts, and the row before

Three more changes leave every coded byte the same. Times are nanoseconds a
row of the coder alone, on an Apple M4 Pro with Apple clang:

- A context of more than 16 numbers has a tree of the same nodes as the
  counts with no context, where it had a binary one. Over the columns of
  flight_models with one key and 17 to 4,096 values, a row went from 35 to
  29 to decode and from 26 to 18 to code.
- A tree starts with every number counted once. Numbers are in order of
  first use, so those still to come are after all that a search can reach,
  and a number's first use changes no node. Half the rows of the child IDs
  of a random forest are first uses.
- Where the first level is the row before, its contexts are in an array by
  that row's number. The decoder has the number only once it needs the
  context, so a search of the table made each row wait. Two vectors of
  rna_seq with 1,275,209 rows went from 42 to 35 to decode and from 19 to 15
  to code.

Whole saves and loads in compact mode, in milliseconds, the fastest of three
to seven runs with both builds in one process, or of eight on the Ryzen:

| Machine | Workspace | Save | Load |
| --- | --- | --- | --- |
| Apple M4 Pro | diamonds | 641 → 631 | 120 → 112 |
| | flight_tables | 436 → 402 | 142 → 130 |
| | flight_models | 659 → 649 | 170 → 163 |
| | rna_seq | 303 → 299 | 185 → 174 |
| | baseball | 340 → 332 | 80 → 76 |
| AMD Ryzen 9 5950X, gcc 14.2 | diamonds | 900 → 890 | 166 → 154 |
| | flight_tables | 635 → 615 | 184 → 172 |
| | rna_seq | 455 → 450 | 236 → 238 |

Two others were measured and left. Keeping the counts of the most frequent
number out of the tree, so that its rows change no node either, took 4% off
decoding diamonds and little or nothing off the others, for about 35 lines.
Fetching the contexts that are found ahead into the cache changed nothing on
the M4.

## Left out

- **Keys of many values.** The sample of 16,384 rows sees few repeats
  of a key with tens of thousands of values, so it neither finds what
  such a key says about a later column nor estimates well what a column
  of so many labels takes coded: `h_geocode` of the commutes table
  sampled at 280,514 bytes and coded at 603,721. A build that sampled
  every row found `h_tract` from `h_geocode`, at 25,461 bytes instead of
  136,584, and took the table to 916,502 bytes. The extra trial after
  group lookup now finds that key without increasing the sample.
  The sample still misses a sequence that repeats further apart than
  its runs of 2,048 rows:
  without chunks, 8,192 labels in the same order 16 times over are
  written as strings, at 53,320 bytes, where coded they took 36,993.
- **Chunks as their trial sees them.** The trial of a whole region put
  chunks ahead of the coded indices of `ENCOUNTER`, but the columns of
  `observations` up to it came to 505,785 bytes coded and 544,779 in
  chunks. The trial of part of a region gets that column right, and can
  misjudge another the same way.
- **String planes.** Strings written one by one can have their block
  transposed when most of its bytes are strings of one width, which the
  trial does not try and labels never get. That can only favor the
  strings by what it saves on the labels: about a byte a label for 6,000
  labels of ten characters in order, and coding still won each of six
  such tables by 9.8% or more.
- **More than one transform in full.** Trying the best two of the
  screen in full, instead of the best one, would have found 397 KB of
  the probe's 419 KB, where the best one finds 379 KB, at the cost of a
  second trial for every column of whole numbers.
- **Segments decoded interleaved** (#487). Measured for size only, in
  "How fast a column decodes" above.
