# Predicting column values

Compact mode tries linear prediction, mixed radix and derived columns by
default, along with [alignment and numeric prediction](prediction.md).
Balanced mode already tries derived columns. Group lookup
(`RWS_GROUP_LOOKUP`) is an independent prediction method and stays on
in compact mode.

Set a switch to `0` to disable that method. This example adds linear
prediction and mixed radix to balanced mode.

```r
Sys.setenv(RWS_LINEAR = "1", RWS_RADIX = "1")
rws::rws_save("workspace.rws", compress = TRUE)
Sys.unsetenv(c("RWS_LINEAR", "RWS_RADIX"))
```

Only a smaller block, counting headers, can replace the current winner. The
writer still compares that result with any proposed subdivision. Linear and
mixed-radix blocks set bit 24 in the feature bitmap. Derived blocks set bit
25. Those that add or subtract two earlier columns set bit 26 as well, and
those that divide them bit 27. A block with a fill for
[missing terms](#missing-terms) sets bit 56, and one of
[logarithms](#logarithms) bit 60. A derived block that names a column of a row
map sets bit 30, an array that carries recycled tables sets bit 32, and a
block that takes a key past its first 24 MiB sets bit 31. A column [coded by
its differences](contexts.md#steps-and-differences) from an earlier one uses
the same history, so it sets bit 25, and bit 30 for a column of a row map,
besides the bits of its own. Readers check the required features before
restoring bindings and need no switches.

## What the writer tries

* **Linear prediction** (`RWS_LINEAR`) samples earlier columns, picks the
  strongest correlation with a usable slope, and tries the next fit if
  a double residual would use the reserved exception code. The slope
  travels in the block as a signed integer in units of 1/65536. The reader
  multiplies the key by that integer, divides by 65536 with truncation
  toward zero, and adds the exact residual. This can help with measurements,
  such as the lengths and widths of diamonds. The writer also samples
  adjacent pairs. If a majority of the pairs with changing keys agree
  on a nonzero slope, it can try that slope even when the overall
  correlation is low. For example, subtracting 3,600 times the hour
  from an hourly timestamp can leave a constant for each day.
* **Mixed radix** (`RWS_RADIX`) tries mapping integers of the form
  `100 * q + r` to `60 * q + r`, with nonnegative `q` and `0 <= r < 60`.
  It tries both the recoded values and successive differences. For example,
  1359 and 1400 become consecutive integers. The method also tries the
  difference of the two most recent eligible integer columns after this
  mapping to predict another column, such as a delay. The writer skips
  a key if any value in the block cannot be recoded. A missing key
  contributes zero. A missing target stays missing. There is no date,
  time zone or midnight adjustment. A block or a key needs a value of at
  least 100. Below that the mapping changes nothing, and
  [prediction](prediction.md) tries the same differences where neither key
  has such a value. Where only one does, as 130 less 30 for an hour, the
  difference is not tried: most columns that stay below 100 are counts,
  codes or flags, and would take the place of a key. The difference
  of two columns is tried only if it comes close to the target on 24 of
  128 sampled rows, within an eighth of the gap to a distant row.
* **Derived columns** (`RWS_DERIVED`) use full-precision earlier numeric
  values. The writer samples 64 rows for a quotient or remainder with
  divisor 10, 60, 100 or 1,000. For example, two columns might hold the
  hour and minute of a third column given in HHMM. For negative keys
  division rounds down. Fractional keys, missing values and keys outside
  the range of nonmissing R integers give no prediction for these two methods.
  The writer also tries `a * x + b`, fitting up to 16 consecutive groups
  per block. This can help with unit conversions and values normalized
  separately by group. A run of eight misses can start a new group.
  Boundaries and coefficients go in the block. The reader repeats the
  arithmetic with separate binary64 rounding after each operation.
  A build without suitable floating-point arithmetic skips these fits
  and refuses files that require them. As a separate trial, the writer
  tries the sum, difference or quotient of two earlier columns. In a
  linear model without an offset, `lm.fit()` computes the fitted values as
  the response less the residuals, so whichever of the three comes last
  follows from the other two. A rate is the quotient of two columns that
  are often stored with it, as a batting average is of hits and at bats,
  or a Wald statistic of an estimate and its standard error. On 64
  sampled rows the writer compares the target with the sum and both
  differences of every pair of keys, and for doubles with both quotients,
  and tries the pair that comes within about ten significant digits, or
  rounds to the same integer, on the most rows, if that is at least seven
  in eight. Ties go to sums, then to differences. R gives a double for
  every quotient, so an integer is never tried as one, but its keys can
  be integers, divided as doubles as R divides them. A missing or infinite
  term, and a result that is not finite, as over a zero divisor, predict
  what the block says: see [Missing terms](#missing-terms). The same
  arithmetic and refusal apply as for the fits.
  The arithmetic methods store the XOR of the predicted and actual bits,
  shuffled and compressed. [Scattered changes](#scattered-changes)
  store gaps and replacements. Every miss is corrected, including
  negative zeros and individual NaN patterns. A response written after its
  fitted values and residuals can miss their sum in the last bit. So can
  fitted values in rows with zero weight, which `lm.wfit()` computes
  separately, and in a fit with an offset, which it adds back. Those rows
  cost a few bits.
* **Recycled tables** (`RWS_DERIVED`) are what `sweep()` and `scale()`
  leave: an array of doubles that is an earlier array of its length less,
  or over, a table with an entry for each cell of some of its dimensions.
  The departures of a grid from the mean of each of its cells are one, and
  so are counts over a size factor for each column. Every block of the
  array needs the whole table, so the array carries it ahead of its data,
  and its blocks name the earlier array as their key. The table itself
  need not be in the workspace, or be written before the array: variables
  are written by name, and `anomaly` comes before `cell_mean`. The writer
  makes the table from the two arrays. For each run of consecutive
  dimensions, smallest table first, it takes 16 entries and three
  elements of each, and goes on if the elements of most entries agree on
  what was subtracted from them, or on what they were divided by, and the
  entries differ. An entry is then the value that gives the most of up to
  eight of its elements to the bit. For a division that can be a
  neighbour of what any one element says, since a quotient of rounded
  numbers can be one off in its last place. `scale()` subtracts and then
  divides, and nothing in its result tells the two tables apart, so they
  are taken from where it leaves them, the attributes `scaled:center` and
  `scaled:scale`. The writer then measures the blocks that the key covers
  with the table and without, until they have saved more than the table
  takes, and drops the table if they never do. A row dictionary, a wide
  layout or a missing mask is measured against the blocks and the table
  together, and has no use for a table: the table is written only if the
  array is written as ordinary blocks. Each block then tries the table
  after its other encodings, so that those are chosen as they would be
  without it. The reader subtracts
  and divides as R does, with a separate binary64 rounding after each, and
  the same refusal applies as for the fits. A key or a result that is not
  finite gives no prediction.

Column names and classes play no part in the search. A block holds at most
65,536 integers or dictionary indices, or 32,768 doubles. Each block has
its own arithmetic state. For the first two methods, the
writer verifies decimal doubles by converting back and comparing all
eight bytes. Exceptional patterns
travel verbatim with the residuals. If more than one eighth of the block
needs exceptions, the writer drops the arithmetic trial.

## Passing over blocks

A derived plan is chosen on 64 sampled rows, and a linear fit on 512.
Trying either means applying it to every row of the block and compressing
what is left, which takes far longer than choosing it. A plan that fits the
sample can still lose. In a table of taxi trips the surcharges, which hold
one amount on most rows and pack into very little as they are, had a
derived plan on most blocks that won on few. The next block of such a
column has mostly the same plan, and loses as well.

So after three blocks in a row whose plan lost, the writer passes over the
next block, then 2, 4, 8 and 16 blocks between the blocks it tries. A plan
that wins ends it. A block that no plan is found for costs little: it
neither counts as a loss nor ends a run of them. The counts are kept for
each vector, in balanced and compact mode alike. There are two. One is of
the linear fits and the mixed-radix trials, which are one trial of a block.
The other is of the derived plans: the fits, quotients and remainders and
the sums, differences and quotients of two columns. Scattered changes,
logarithms and recycled tables are tried on every block as before.
The diagnostics count the blocks that lost as `column_lost` and
`derived_lost`, and those passed over as `column_waited` and
`derived_waited`. [Numeric prediction](prediction.md#passing-over-blocks)
keeps a third count in the same way.

A column whose plan starts to win inside a run that is passed over is
written without it until the next block that is tried, at most 16 blocks
later.

## Costs and limits

The first two methods share up to 20 MiB of keys per writer or reader.
This is in addition to the separate history
used by `RWS_PREDICT` when enabled. The history keeps the first 524,288
rows of the last ten keys of at least 1,024 rows.
These are literal integer vectors and doubles, and ordinary string
dictionary indices.
Both can compress ordinary dictionary indices. A dictionary enters
the history after its first block and becomes available
once all retained rows are filled. An integer or double vector written
as a reference to an
[equal or transposed payload](payloads.md#a-reference-as-a-column-key)
is a key too, and takes one of the ten slots as a literal does.

Integer and dictionary keys retain their signed 32-bit values. Doubles in
[-2097152, 2097152) are multiplied by 1024 and truncated toward zero.
Other doubles contribute zero. Loss of key precision affects how well
prediction works. The residuals preserve the values.

The reader leaves a key in the vector it read it into, which it holds
meanwhile ([#743](https://github.com/kevinushey/rws/issues/743)). An
integer key is that vector's elements. A key of doubles is converted once
a block names it, which few are: of the 42 keys in the flights workspace
of `tools/workspaces.R`, blocks name four in compact mode. Before the reader gives
anything it has read to code that could change the vectors, it copies the
integers and converts the doubles, and from then on does so for each key
as it reads it. The indices of a dictionary are in no vector, so their key
is always a copy. Up to 524,288 of them are the copy that the [context
keys](contexts.md#the-history-of-keys) keep, where there are those.

The writer leaves a key in the vector it wrote it from in the same way
([#753](https://github.com/kevinushey/rws/issues/753)). Linear prediction
finds the keys to try from 512 sampled rows of a block and their
neighbours, which it converts where they are, and converts all of a key of
doubles once it codes a block with it. Mixed radix reads integer keys
only, which are never converted. Before a callback, which could change a
vector or drop it, it copies the integers and converts the doubles that
are still in one. The key of a vector written as a payload reference is a
copy from the start, as that of a dictionary is: the writer need not have
that vector for longer. The numbers it makes of digit strings, dates and
timestamps and writes as a literal are in vectors that it holds until it
is done, and their keys stay in those like any other's.

Where an integer key is all of its vector, the copy made then is the one
that the payloads, derived columns, row maps and contexts keep of the
vector, on either side, and it is freed when the last of them lets go of
it ([#760](https://github.com/kevinushey/rws/issues/760)). A compact save
of ten integer columns of 524,288 rows, with a callback after them, copies
20 MiB for its histories in place of 40. A key that is the first 524,288
elements of a longer vector stays a copy of its own. Shared, it would keep
all of the vector's copy for as long as it lasts, and the other histories
let go of a long vector sooner than this one does: with two tables of six
integer columns of 2,000,000 rows, each followed by a callback, a writer
that shared those too held 4 MiB less at the first callback and 7.4 MiB
more at the second.

Derived columns have a separate 256 MiB budget for up to 32 earlier literal
integer and double vectors with at least 1,024 rows. A long key can use
space that would otherwise hold several short ones. One over the whole
budget counts as all of it, and keeps that much of itself. Older keys
leave first. A long key counts all of itself in every file, but a reader
keeps more than its first 24 MiB only with bit 31 (#457). [Longer
tables](#longer-tables) has where the limits come from. Dictionary
indices and references do not advance this history. The reader only keeps it
when the file sets bit 25, as derived blocks, recycled tables and [coded
differences](contexts.md#steps-and-differences) do, or uses a [row
map](row-maps.md) or [matrix selection](matrix-selections.md). The writer's
keys stay in the vectors they were written from until a callback could
change those, as the candidates of [equal payloads](payloads.md) do, and are
copied before it, no further than their first 24 MiB: the writer refers to
no more of them after that. The reader's stay in the vectors it has read,
each of which it holds, whole, for as long as a key points into it. No other
code can reach those vectors until the reader gives something it has read to
an unwrap method, or to a method of a package's ALTREP class, which R's
unserialization calls. Before the first time it does, the reader copies its
keys, and from then on it copies each key as it reads it: what the code was
given can stay within its reach, and R code runs at more points of a load
than a reader could copy at, down to the event handlers of each look for an
interrupt. The file does not say where such a vector is. The reader sees one
coming in what R reads (`watch_for_altrep()`), and copies for nothing where
it cannot tell the class from one of R's own, as with the second sequence
among the constants of one function (#741).

In balanced and compact modes a table that selects rows of an earlier one
usually takes a [row map](row-maps.md). Its columns go into a second
history of up to 32 keys within another 24 MiB, also oldest first, so
that a model fit to the table can use its response as a key. They never
push the source of a later map out of the first history. A block names
these keys by the numbers from 17 to 48, newest first, and a reader keeps
them from the start of a file that sets bit 30. The keys of the first
history have the numbers up to 16 and from 49 on: it had room for 16 when
the numbers were given out, and files from then mean what they did. In the benchmark workspace of
`tools/benchmark.Rmd`, the fitted values of both models follow from the
response and residuals, and each table's `gain` from its two delays.
That took the compact file from 23.46 to 21.25 MB, with no measurable
change in save or load time. Peak memory grew by 27 MB on save and 22 MB
on load.

A recycled table is looked for in arrays of two to four dimensions and
at least 1,024 doubles, over runs of dimensions that leave each entry at
least four elements. The tables of `scale()` are taken as they are, for
a matrix of two rows or more. A table over two dimensions that are not next to
each other, as `sweep(x, c(1, 3), t)` takes, is not found, and neither
are the tables of an array that was centred and scaled without
`scale()`. The tables are a copy: where the workspace also holds the
table, it is written twice. For 100 layers of a 73 by 144 grid of
decimals, the mean of each cell and the departures from it, written in
that order, the compact file went from 8,433,656 to 1,866,970 bytes, of
which the copy is 26,214. For 327,346 flights by six columns and their
`scale()` it went from 2,310,396 to 1,570,424.

The earlier array has to be written first. The variables of a workspace
are written by name, and with the departures ahead of the grid they came
from, the grid is found as the departures less a table of the negated
means. That holds only to the last bit or two, and the departures, the
larger of the two, are written in full: the same three variables as a
workspace went from 8,164,090 to 6,646,652 bytes.

A key over 256 MiB gives tables only for the blocks that its first 256 MiB
cover, and a table along the last dimensions has only the entries that
those elements take. In the air_temperature workspace of `tools/workspaces.R`, whose
grid is 33.6 MB, the departures went from 22.4 MB to 5.7 MB, all of it
in the last quarter, and the file from 27.43 to 10.73 MB. It saved in 327
ms where it took 320, and loaded in 24 ms where it took 33. Of the other
27 workspaces only rna_seq changed, by 0.2%. That was while a key kept
only its first 24 MiB: since it keeps all of the grid, the departures
take 56,878 bytes and the file 5.08 MB, which saves in 350 ms where it
took 344, and loads in 24 ms where it took 26. A callback between the
grid and the departures, such as R's serializer for a deferred string,
takes the file back to 10.73 MB. Sixteen arrays of one shape
that match nothing compare each with up to 15 earlier ones, which added
no measurable time to a compact write of 787 ms.

The writer tries the first promising key of the same length, newest first
across both histories, and looks at every key that a block can name: up
to 32 of each history. A model's own vectors
come after the table it was fit to, and a search of only the newest 16
keys can miss the table's response behind them (#456). The times below
are from when the first history had 16 keys. The search
for sums, differences and quotients compares every pair of those keys, and leaves a
pair once it has missed more of the sampled rows than a winner may. On a data
frame of 20 columns of 100,000 independent doubles, where the last four
columns compare 16 keys, it added no measurable time to a compact write of
115 ms, and comparing quotients as well added none measurable to a write
of 105 ms. Where 16 selections of a table and 16 literals of their length
come ahead of 20 unrelated columns, every block of those compares 48
keys, and a compact write took 216 to 219 ms where it took 213 with the newest
16 keys. Without leaving pairs early it took 232 ms. In a case of that
shape with selections of 50,000 rows, comparing quotients as well took 1
to 2% longer: 201.6 to 203.5 ms where main took 199.4 to 200.0.
Of the 28 workspaces of `tools/workspaces.R`, quotients took 4.5% from
rna_seq, whose DESeq2 data set holds five Wald statistics, each a
coefficient over its standard error, and 4.6% from baseball's batting
averages. They took 1.5% from clinical_trial's ratios to baseline, which
are missing where the baseline is zero, and 0.1% from single_cell. No
workspace saved or loaded measurably slower. growth_panel's GDP per person
is out of reach: 28 numeric columns of the Penn World Table come between
it and the GDP it divides.

Compare file sizes and timings on representative workspaces before using
these switches.
See [compression diagnostics](diagnostics.md) for counts of winning trials.

### Longer tables

Until #771 the history had 24 MiB for 16 keys. A column of 3,145,728
doubles is 24 MiB, so a table of a few million rows had one or two keys,
and one of 336,776 flights with 19 columns about filled it. Sizes in
bytes of what `rws_save()` writes, with those limits and with 256 MiB for
32 keys, on Windows with R 4.5.1:

| Data | Mode | 24 MiB, 16 keys | 256 MiB, 32 keys | |
| --- | --- | ---: | ---: | ---: |
| 3,066,766 taxi trips | balanced | 39,195,731 | 38,991,772 | −0.5% |
| the same with three computed columns | balanced | 52,419,902 | 44,692,293 | −14.7% |
| | compact | 26,879,911 | 26,423,477 | −1.7% |
| flights, resampled to 3,000,000 rows | balanced | 31,390,659 | 28,916,939 | −7.9% |
| digits | balanced | 10,327,970 | 6,299,898 | −39.0% |
| rna_seq | balanced | 17,456,328 | 17,261,868 | −1.1% |

The trips are the yellow taxis of New York in January 2023, and the
computed columns their minutes, the tip as a share of the fare and the hour
of the pickup. With 128 MiB that table saved 0.2%, and with 512 MiB no more
than with 256. Of the 29 workspaces of `tools/workspaces.R`, rna_seq,
clinical_trial, health_survey and baseball take the longer list of keys, by
0.1 to 1.1%, and digits the larger budget, for a matrix of 62.7 MB. None
is larger. In compact mode the trips without the computed columns keep
their size, and the resampled flights take 0.03% more.

The search costs a long table what it costs a short one. Of 300,000
trips it took 11% of a balanced save, and 15% with the computed columns, of
which it saved 14%. A key is in the vector it came from until other code
runs, so an ordinary save or load takes no more memory. One that does run
code after the table copies what the history holds: for the 3,000,000
flights the peak of a load went from 480 to 732 MiB.

Both limits can be raised again without changing what a file means. Keys
are numbered from the newest, so a longer history only adds numbers. They
cannot be lowered, as a reader would no longer have a key that a file
names.

## Stable grouping

Before format 1 was frozen, `RWS_GROUP=1` sorted a block by one or two
earlier columns, and a reader repeated the sort to put the values back.
No mode tried it by default: on the 29 [benchmark workspaces](workspaces.R)
it took compact saves from 16.56 to 20.28 seconds in total for 792,840
bytes (0.50%), at most 5.11% on `diamonds` (see the
[scorecard](codec-scorecard.md)). Every reader would have had to keep the
sorts for files that almost nobody writes, so the format went without it.

## Missing terms

A column computed from two others is missing where either of them is, and
often in more rows. In `pharmaverseadam::adlb` the change from baseline
`CHG` is `AVAL - BASE` in every row that has all three, but is also `NA` in
9,013 rows that have both terms. A block used to predict zero where a term
was missing or a divisor zero, so each of those rows cost a correction, and
so did each target missing on its own ([#652](https://github.com/kevinushey/rws/issues/652)).

Every derived method except scattered changes can now have a **fill**, what
it predicts in the rows without a finite prediction. The writer counts what
the target has in those rows and picks the commonest of zero, R's `NA` and
the quiet `NA` that arithmetic leaves of it on most platforms (integers
have one `NA`). The fill comes from the file and never from the processor,
as the payload and sign of a NaN depend on the platform and the order of
the operands.

A block with a fill also has one correction set aside for a target that is
R's `NA` where the prediction is not: 1 in its highest byte and zeros in
the rest. Predictions close enough to win hardly ever need that correction.
Where one does, it trades places with the correction that would have given
`NA`, so every bit pattern still has exactly one correction. After the
shuffle these rows take one byte plane of zeros and ones, and the rest
compress as if nothing was missing.

The high nibble of the method byte holds the fill: 1 for zero, 2 for `NA`
and 3 for the quiet `NA`, which only doubles can have. It is zero in a
block without a fill, which predicts zero and has no correction set aside,
as in files from before. The writer gives a block a fill only if some
target in it is missing, so other files need no new feature. Set
`RWS_MISSING_TERMS=0` to skip fills.

The table compares `cab96e49` with fills added to it, on the [workspaces](workspaces.R)
whose size changed by more than two bytes in either mode (23 December
2026, R 4.6.1, macOS arm64).

| Workspace | Compact before | Compact after | Balanced before | Balanced after |
| --- | ---: | ---: | ---: | ---: |
| clinical_trial | 780,906 | 737,834 | 2,420,301 | 2,316,364 |
| flight_tables | 2,269,648 | 2,221,574 | 7,334,028 | 7,159,048 |
| health_survey | 2,589,166 | 2,577,036 | 3,427,173 | 3,414,777 |
| hospital_events | 231,213 | 231,031 | 635,900 | 634,887 |
| growth_panel | 2,021,441 | 2,021,442 | 2,123,889 | 2,123,529 |

Over all 29 that is 0.07% in compact and 0.15% in balanced mode. Fills for
missing terms alone took 13.7 KB from clinical_trial in compact mode and all
of the 48 KB from flight_tables; the marker took another 25.9 KB from
clinical_trial.
`CHG` and `R2BASE` then cost next to nothing after their terms, but
`R2ANRLO` and `R2ANRHI` come before two of theirs, and 15 KB of what they
take stays out of reach.

Against the same build without fills, all the saves together took as long
in both modes, to within 0.1%. The 95th percentile of the workspaces that
saved less than 1% was 2.3% more in compact and 2.9% more in balanced mode,
where the limit is 3%, and loads took 0.8% less and 0.6% more. An earlier
balanced run with other work on the machine gave 3.6%. Retired instructions
repeat better, within 0.1%: 0.3% and 0.9% more at that percentile.

The sample that finds a quotient or remainder still counts a missing
target as a miss, so a column with more than a few per cent missing
is not tried as one.

## Logarithms

A model of prices keeps `log(price)`, and returns are
`diff(log(prices))`. Neither compresses, and both follow from a column that
is often still in the workspace. `RWS_LOG` predicts them from it
([#689](https://github.com/kevinushey/rws/issues/689)).

R takes `log()`, `log1p()`, `log2()` and `log10()` from the C library, and
libraries round some results differently. The prediction does not have to
be right: it has to be the same for every writer and reader, and close
enough that few rows need a correction. `src/rws-log.c` computes it with
binary64 additions, multiplications and one division, none of them fused.
On a sample of the arguments in `tests/qr/log-test.c`, checked against 200-bit
arithmetic, it gave the nearest double for every `log()`, `log2()` and
`log10()` and all but 0.015% of `log1p()`. The C library of macOS 27 missed
0.003% to 0.03%. That test and `tests/suite/test-logarithms.R` hold hashes
of what it gives for 1.9 million arguments, so a compiler that changes a
result fails them. A build that computes something else skips these
trials and refuses files that need them.

Method 12 is a logarithm of the key, with the function in place of the
divisor: 1 for `log()`, 2 for `log1p()`, 3 for `log2()` and 4 for
`log10()`. Method 13 is the difference of the natural logarithms of two
rows of the key. It has the lag, in rows, in place of the divisor and four
more bytes after the header. Those are zero for a vector as long as the
key, whose first `lag` rows have no prediction. Otherwise they give the
rows in each column of the vector, and each column of the key is `lag`
rows longer. That is what `diff()` leaves, and what is left when the row
of `NA` that xts puts there is dropped. A row takes the block's
[fill](#missing-terms) if it has no earlier term or if an argument has no
logarithm: `x`, or `1 + x` for `log1p()`, has to be positive, and `x` finite
and not subnormal. The format knows nothing of groups. Where returns were
computed by group, the first row of each is predicted from the last row of
the group before, and its `NA` costs the correction set aside for one. Both
methods set bit 60.

The writer looks for a key once for each vector of doubles, newest key first
across the ordinary ones and those of row maps. It samples up to 64 values
that are finite and not zero, and goes no further if more than 16 of them
have six decimals or fewer. Most columns of a wide table stop there. A key
of the same length is tried with each function and with a lag of one. For a
longer key, the difference in length divided by the number of columns is the
lag. The first key that agrees with nearly all of the sample is used for
every block, and each block still has to beat its other encodings. The
writer does not find a lag over one in a vector as long as its key, a
logarithm to another base, or `log(x / y)`.

### Measurements

The table compares the defaults with `RWS_LOG=0` at `30f9c54`, on the
[workspaces](workspaces.R) whose size changed in either mode (25 December
2026, R 4.6.1, macOS arm64).

| Workspace | Compact before | Compact after | Balanced before | Balanced after |
| --- | ---: | ---: | ---: | ---: |
| stock_returns | 11,673,705 | 5,230,540 | 11,736,236 | 5,293,071 |
| exchange_rates | 407,720 | 254,321 | 464,116 | 307,132 |
| diamonds | 6,648,215 | 6,594,019 | 9,162,485 | 9,026,159 |
| growth_panel | 2,578,235 | 2,526,997 | 2,722,233 | 2,670,995 |

Over all 29 that is 4.21% in compact and 3.32% in balanced mode, nearly
all of it from `stock_returns`.

Against the limits of the [scorecard](codec-scorecard.md), with the
fastest of five rounds and two workspaces at a time:

| Mode | Cost (ms/MiB) | Save p95 | Load | Limits | Control p95 |
| --- | ---: | ---: | ---: | --- | ---: |
| Compact | 3.48 | 0.78% | +0.19% | 250, 5%, 25% | 1.10% |
| Balanced | 2.33 | 1.31% | +0.75% | 25, 3%, 5% | 0.93% |

`stock_returns` takes 20.3 ms to load instead of 17.6 ms in balanced mode,
as each logarithm takes 5 to 7 ns, and 125 ms to save instead of 118 ms.
The search costs most where it finds nothing in many short columns: 60
columns of 1,024 or 4,096 normal doubles take 5 to 6% longer to save in
balanced mode, under 0.2 ms.

## Scattered changes

A cleaned copy can differ from its source in every block. For example,
the copy in [#501](https://github.com/kevinushey/rws/issues/501) replaces
one value in a hundred with `NA`. Predicting each value from the original
leaves a different XOR at every replacement. Storing the replacements
themselves takes just one double per block and a list of positions.

Balanced and compact modes compare 64 scattered positions per block
against the same positions in each derived key of the same length and
type. The key with the most bitwise matches wins the sample, newest
first on ties. The writer needs at least 38 matches to compare the full
block. Balanced mode also estimates one byte per gap from the sample
and skips the trial if those alone would exceed the current block size.
This saves time when unrelated count columns agree on many zeros.
Compact mode tries compressing the gaps even then.

The block needs at least one change and at most one per three elements.
The gaps and replacement values use the same two blocks as a dominant
value. The writer counts both headers and the outer header when comparing
this trial with the others.

Column method 11 stores the key number, a 16-bit change count and a
32-bit starting row ahead of the two blocks. The reader checks the key,
its width and the range it covers. It copies the earlier bytes and
applies the replacements to the copy. Even a key that was itself stored
this way is already decoded, so no chain of references is followed.
The trial shares the existing history and block buffers. A winning block
sets bit 47 along with bit 25. Set `RWS_CHANGES=0` to skip just this
trial or `RWS_DERIVED=0` to skip all derived blocks.

### Measurements

On R 4.6.1, macOS arm64, at `a492e4d`, the table gives the extra bytes
over saving `x` alone in compact mode. For each row start with
`set.seed(1)`, draw `x <- rnorm(1e6)`, pick positions with
`sample.int(length(x), count)` and replace those positions in a copy
`y` with `NA_real_` or `rnorm(count)`. Save `list(original = x, cleaned = y)`.
The first two columns of sizes turn off derived blocks, the first also
turning off prediction, stable grouping, linear prediction and mixed radix.
The third turns off only scattered changes, leaving the writer free to
use XOR corrections. The last uses all trials.

| Changed | Replacements | Blocks | With prediction | With derived XOR | With changes |
| ---: | --- | ---: | ---: | ---: | ---: |
| 0.1% | NA | 7,061,516 | 6,696,909 | 25,743 | 2,683 |
| 0.1% | Random | 7,060,176 | 6,695,335 | 24,776 | 10,497 |
| 1% | NA | 7,067,800 | 6,720,552 | 232,192 | 13,599 |
| 1% | Random | 7,060,088 | 6,710,545 | 230,022 | 89,994 |
| 5% | NA | 7,074,704 | 6,801,523 | 1,000,196 | 38,991 |
| 5% | Random | 7,060,193 | 6,827,030 | 1,366,855 | 413,965 |
| 25% | NA | 6,051,237 | 5,979,838 | 3,251,997 | 113,115 |
| 25% | Random | 7,060,285 | 6,996,843 | 6,870,844 | 1,976,983 |
| 50% | NA | 4,224,434 | 4,224,434 | 4,224,434 | 4,224,434 |
| 50% | Random | 7,060,448 | 7,060,448 | 7,060,448 | 7,060,448 |

For 1% NA, enabling the trial took compact writes from 31.8 to 32.3 ms
and reads from 4.7 to 2.1 ms, fastest of five in memory. Balanced mode
wrote the same sizes in 13.1 and 13.6 ms and read them in 4.8 and 2.0 ms.
At 25% random replacements the extra work was more noticeable, with
compact writes up from 25.6 to 30.7 ms and reads down from 6.6 to 3.0 ms
(fastest of three). For 16 unrelated vectors of 100,000 normal doubles,
compact writes took 69–71 ms without the trial and 71–72 ms with it in
two runs of seven, with identical sizes. Peak RSS for the 1% NA pair was
131 MiB with either build (median of three fresh processes measured with
`/usr/bin/time -l`, comparing `55e9393` with `a492e4d`).

The history had 24 MiB for 16 keys when this was measured. Two unrelated
vectors of a million doubles could come between the original and
the copy. A third evicted the original under that budget. With
32,768 doubles per vector, the 16-key limit came first. Adding the copy
to an unnamed list took 452 bytes after 15 intervening vectors and
231,628 bytes after 16.
