# Byte alignment and numeric prediction

Balanced mode samples blocks for byte alignment and prediction.
Compact mode runs both full searches, that for byte alignment on fewer
blocks. Set either switch to `0` to disable that method in either mode.
Set both to `1` for the full search in balanced mode. Reading needs no
switches.

```r
Sys.setenv(RWS_ALIGN = "1", RWS_PREDICT = "1")
rws::rws_save("workspace.rws", compress = TRUE)
Sys.unsetenv(c("RWS_ALIGN", "RWS_PREDICT"))
```

## Byte alignment

Byte alignment gives Zstandard another chance to find repeated values.
For example, two identical six-bit codes may start at different positions
within a byte. Padding them to eight bits can make matches easier to find.

For doubles packed in 5–7 or 9–15 bits, try rounding up to 8 or 16 bits
when the current best block already beats straight packing. Balanced
mode first compresses 1 KiB of aligned codes from the start of the
block. It skips the trial if the sample would cover more than a quarter
of the block or suggests a saving of less than one sixteenth per value.
The writer keeps the smaller complete encoding including its header.
This uses the existing format.

Compact mode compresses all of the aligned codes, but not of a block
that decimal and integer differences, prediction or the other trials
before it have made an eighth smaller (#825). When alignment came first
it won 796 of 1,267 trials over the workspaces of `tools/workspaces.R`
and took only 24 KiB off the files, since later trials won nearly all of
those blocks. It still comes before the lengths and values of runs,
which often take more than the same runs aligned. The sample of balanced
mode does not help there: with it, the files came out larger than
without alignment.

## Prediction

`RWS_PREDICT=1` tries four ways of predicting integer or double values.
Each block competes with the existing encodings, including byte alignment
if enabled. The writer compares the winning block with any smaller
subdivision. Methods 0–3 set bit 22 in the feature bitmap.
`RWS_PREDICT=0` excludes these four methods. Ordered doubles use a
separate switch and set bit 23. Decimal prediction sets bit 29.
Readers reject unknown required
features before restoring bindings.

* **Adjacent values.** Store differences from the previous nonmissing
  value in the block. A common divisor can reduce the differences further.
* **Common stride.** Divide values by their greatest common divisor before
  compression. Hourly timestamps in seconds often share a factor of 3,600.
* **Column differences.** Of the two most recent equal-length key
  columns, subtract the newer from the older. For example, a delay
  written after an actual time and then a scheduled time might be close
  to the first minus the second. Store the residual for every row.
* **Keyed lookup.** Sample up to 1,024 rows of the first eligible
  nonconstant block. Try one to three earlier equal-length columns.
  Keep the tuple with the most exact hits if it predicts over a quarter
  of the sample. Within each block, use 16,384 slots to predict the last value seen
  in the same slot. Write the XOR of the actual and predicted bits. The
  first occurrence, exceptions and hash collisions all round-trip exactly.

The three arithmetic methods work on signed 32-bit whole numbers with
one reserved code. That code represents integer NA or one exact double
bit pattern, such as NA, negative zero or a fractional outlier. Ineligible
blocks can still use keyed lookup. All four methods shuffle residual bytes
and compress them with Zstandard.

Balanced mode skips blocks with fewer than 8,192 values or an existing
encoding below four bits per value. For lookup it tries single keys and
pairs on 256 sampled rows, requiring more than half to hit.

To score a tuple, the writer gives equal target bit patterns the same
sample ID and compares IDs directly in the prediction slots. A new
range of IDs for each tuple makes a slot left by an earlier tuple a
miss. Every 64 rows the writer checks how many repeats remain in the
sample. Only repeats can score a hit, so it stops as soon as a tuple can
at best tie the earlier winner.

Compact mode scores every key and every pair, then the best pair with
each other key added. It finds that pair even where a single key beats it,
since the third key can still make up for that. Where no pair has a hit, as
in a sample that goes through the combinations of three keys in turn, it
goes on with the two newest keys. Up to 20 keys give at most
228 tuples. Scoring all 1,140 triples as well took most of the time of the
search. Of the 29 workspaces of `tools/workspaces.R`, only `commutes` has a
triple that saves anything to speak of, 17 kB, and the shorter search finds
it too. A triple can be missed if none of its pairs stands out.

In balanced mode the writer samples 64 rows before converting a whole
block to integers.
A hit means the prediction error is at most one eighth of the nonzero
gap to a distant row. Adjacent prediction needs 48 hits and column
differences need 24. The writer tries a separate stride only if the
common divisor is at least 32 and neither lookup nor adjacent prediction
has produced a smaller frame than the raw block.

Compact mode already has the integers for adjacent prediction. Before
converting two keys and compressing the differences it samples the same
64 rows ([#836](https://github.com/kevinushey/rws/issues/836)). It asks
whether subtracting the prediction cuts the gap to a distant row to
one eighth of what it was. A common offset in the residuals can still
compress well. The keys keep only the low 16 bits, so the sample measures
gaps modulo 65,536. It needs hits on three eighths of the pairs of
distinct, nonmissing values. With no such pair it still tries the
difference, which can help a sparse column. A sample can miss a useful
difference and leave a larger file. The full trial still stores every
bit of each residual.

The balanced writer reserves four recent key slots (up to 4 MiB).
A short column still advances the history, so the reader uses the same
key numbers. For doubles the writer only retains keys if at least 32
of 64 samples are whole numbers or a 256-row sample finds two repeat
hits. NA and other NaNs do not count as repeats.

The writer samples eligible numeric columns directly, in the vectors
they were written from, with either search
([#753](https://github.com/kevinushey/rws/issues/753)). A block that is
coded with a key converts its own rows of it to 16 bits, and keeps none
of them ([#781](https://github.com/kevinushey/rws/issues/781)). A key that
many columns follow from is converted again for each: twelve columns of
262,144 doubles looked up by one integer key took as long to save and
load in balanced mode as when the key kept its codes. The writer builds
the 16-bit keys of whole columns only before a callback can change the
original bytes, so eviction can discard a column without converting it.
The numbers it makes of digit strings, dates and timestamps are in vectors
that it holds until it is done, and are keys like any other.

Dictionary indices come through a reusable block buffer, so they are
copied at once. In a writer or for a file with [context
keys](contexts.md#the-history-of-keys), that is the copy which those keep,
of four bytes a row, and the prediction key takes the low halves of it as
it does those of an integer vector. If the context keys let go of it first,
the prediction key converts it to 16 bits. Without context keys the indices
are converted as they come.

The reader leaves an eligible numeric column in the vector it read it
into, which it holds meanwhile, and converts the rows of each block that
names the column as a key. It builds the 16-bit keys of whole columns
before it gives anything it has read to other code, such as an unwrap
method, which could change the vector. From then on it converts each
column as it reads it.

The full search and the reader keep up to 20 MiB of keys. The full history holds
the first 524,288 rows of the last 20 integer, double or ordinary string
dictionary payloads with at least 1,024 rows, and all the rows of the
newest of them: see [below](#columns-of-more-than-524288-rows). Payload
references do not
advance this history. Whole numbers in range and dictionary indices
contribute their low 16 bits. Other doubles contribute
a hash of their bits. Rows that a key does not keep can still use adjacent
values and common
strides. Object references, attributes and sharing follow the usual rules.

The search uses only previously written payloads. Column order, sampling,
history eviction and the rows that a key keeps can all affect the savings. On unrelated
data the extra work may save nothing. Use the [compression diagnostics](diagnostics.md)
to see which methods win on a particular dataset.

### Columns of more than 524,288 rows

A key was the first 524,288 rows of its column, and a block past those
could use adjacent values and common strides alone
([#770](https://github.com/kevinushey/rws/issues/770)). Each key still
keeps those rows, which are the 20 MiB above, and the newest keys keep all
of theirs. Going from the newest key, each keeps all its rows while the
16-bit codes past the first 524,288 rows of the keys up to it fit in
64 MiB, and each key from the first that does not fit keeps 524,288. A key
counts all the rows of its column, whether or not a writer sampled it and
before the last indices of a dictionary are in it, so the two sides agree
on what every key keeps without a word in the file. The writer names no
row that a key does not keep. The reader rejects a block that does, as a
reader from before rejects every block that starts past row 524,288: the
files need no feature bit, and those written before read as they did.

A key that is still in its vector takes no codes past those of the block
being coded, wherever that is. It takes those of all the rows it keeps
before a callback. The indices of a dictionary are in no vector, so
without context keys to share a copy with, their key is all the rows it
keeps from the start: a table of 3,000,000 coded records with four such
columns takes 19 MiB more to read in balanced mode, and gains nothing if
no number in it follows from a code. A key that a block has looked up
stays in its vector, as one that no block names always did. For the
numbers that the reader makes to rebuild strings, that is until twenty
more keys have come.

The flights of `nycflights13`, resampled a day at a time to 3,000,000
rows, show what the rows past the first 524,288 were missing. Prediction
takes 27.5% off the balanced size of the table as published, and of its
first rows resampled it took less the more of them there were:

| Rows | Balanced before | After | Off, before → after | Compact before | After |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 600,000 | 6,584,609 | 6,375,431 | 23.9% → 26.3% | 2,872,086 | 2,822,981 |
| 1,100,000 | 13,107,501 | 11,543,794 | 16.6% → 26.5% | 7,169,580 | 6,475,514 |
| 2,200,000 | 27,717,358 | 23,137,653 | | 25,171,041 | 20,421,616 |
| 3,000,000 | 38,268,273 | 31,502,305 | 10.8% → 26.6% | 34,957,075 | 27,940,468 |

At 3,000,000 rows a balanced save took 0.26 s before and 0.28 s after, and
a compact one 1.20 s and 1.35 s, or 1.26 s once blocks whose predictions
keep losing are [passed over](#passing-over-blocks). Loading took 0.14 s and 0.15 s, and
0.14 s and 0.18 s, with resident peaks of 451 and 473 MiB, and 455 and
486 MiB: the table is about 410 MiB itself. A callback after the table
makes a compact writer convert every key it still has, and its peak went
from 827 to 882 MiB. Synthea's observations, resampled a patient at a time
to the same length, are the coded records above: the same bytes in
balanced mode, 2.8% fewer in compact mode, and 19 MiB more to read in
either. Of the workspaces of `tools/workspaces.R`, three of 58 files
changed and none grew: `single_cell` took 1.4% less in balanced mode and
2.4% less in compact mode, and `digits` 49% less in compact mode.

The 64 MiB are three keys of up to 11.7 million rows. Flights resampled to
7,000,000 rows took 19.5% less in balanced mode with them and 10.7% less
with 32 MiB. At 5,000,000 rows it took 18.9% less with either, and nothing
less with 16 MiB, which is one key there.

The keys of [column blocks](columns.md) still keep their first 524,288
rows. With this rule and 64 MiB of their own, which are four bytes for
each row, flights at 3,000,000 rows took 24.2% less in compact mode in
place of 20.1%, and observations 5.1% less in place of 2.8%, for peaks 23
and 38 MiB higher on reading. None of the 58 files changed with them.

## Passing over blocks

Compact mode tries adjacent values on every block of integers, and a
lookup on every block of a vector that it chose keys for. Each is the whole
block converted and compressed. On a table of 3,066,766 taxi trips the four
methods took 7.5% of the time of a compact save, and 0.13% off the file.
Balanced mode tries a method only where its sample passes, and that can
lose as well.

So the writer counts the blocks in a row whose predictions were compressed
and lost, as it does for the [column methods](columns.md#passing-over-blocks).
After three, it passes over the next block, then 2, 4, 8 and 16 blocks
between the blocks it tries, until a prediction wins. A block that nothing
is compressed for, as one that the sample of balanced mode turns down,
leaves the count as it is. The count is of the four methods together, for
each vector. Ordered doubles, decimal prediction and repeated groups are
tried as before. The diagnostics count the blocks that lost as
`predict_lost` and those passed over as `predict_waited`.

With this and the same count for linear prediction and mixed radix, compact
mode saved a table of 3,066,766 taxi trips in 5.4% less time for 0.025%
more bytes, and one of 3,000,000 flights in 4.7% less time for the same
bytes. The 29 workspaces of `tools/workspaces.R` came out the same in both
modes, 1.0% sooner in compact mode and no sooner in balanced mode.

Those were measured with keys of 524,288 rows. With the
[longer keys](#columns-of-more-than-524288-rows) more blocks have a lookup
or a difference to try: on the taxi table the four methods then took 17.8%
of a compact save for 1.4% of the file, and passing over blocks took 11.8%
off the save for 0.04% more bytes. The flights took 6.5% less time for the
same bytes.

## Repeated groups in compact mode

A column joined by aircraft registration can contain the same model for
every flight of a plane. With thousands of planes, fewer than a quarter
of the sampled rows may repeat a registration. Compact mode tries one
extra lookup on numeric blocks and ordinary string dictionary indices.
This works in the original row order, with the same lookup method and
feature bit 22.

For a block of at least 4,096 values, sample 1,024 evenly spaced rows.
Consider earlier keys of the same length. All sampled repeats of a key
must agree on the target bits. Count a repeat only when its key differs
from the immediately preceding row, since runs already compress well.
Try the key with the most such repeats, at least 16. The full trial
corrects every miss, including hash collisions and exceptions outside
the sample. A dictionary joins the history one block at a time, so the
writer checks key positions again for each block.

Require at least 4 KiB saved against the best other whole block, including
headers, before comparing with subdivisions. The trial reuses the writer's
packing buffer. The first winning prediction anywhere in the file can
activate up to 20 MiB of keys on read, and the 64 MiB of long columns,
even for earlier columns. Set
`RWS_GROUP_LOOKUP=0` to skip the extra trial or `RWS_PREDICT=0` to
exclude all four prediction methods. To test the extra trial in balanced
mode set both `RWS_GROUP_LOOKUP=1` and `RWS_PREDICT=1`.

## Decimal prediction

Before discarding the integers from a successful decimal packing plan,
try adjacent prediction on them at stride one. For blocks with at
least 4,096 elements, compare adjacent and distant values at 64 rows.
At least 24 adjacent steps must be at most an eighth as large as the
distant steps. Balanced mode also requires a saving of more than a
sixteenth over the current candidate. Regular values must fit
between −2,147,483,647 and 2,147,483,647. The missing code can carry
one exceptional double pattern, including negative zero. The original
doubles remain available to the other trials and to later columns.

Method 6 uses the adjacent predictor's 16-byte header with three zero
key bytes and the decimal exponent (1 through 9) in place of the stride.
The reader divides each restored integer by that power of ten. The
same exact division check as for decimal packing applies. Bit 29 permits
the method without activating the reader's key history.
Set `RWS_DECIMAL_PREDICTION=0` to skip this trial.

## Differences of ordered double patterns

Compact mode also samples double blocks of at least 4 KiB that have
no ordinary packing plan. At 32 points it compares the distance to
the next value with the distance to a value 1/64 of a block away.
If the neighbour is closer at least 24 times, a second sample picks first
or second differences, or neither. Set `RWS_ORDERED=0` to disable both or
`RWS_ORDERED=1` to try the same policy in balanced mode.

Flip the sign bit of nonnegative patterns and complement the negative
ones. Differences of these keys wrap modulo 2^64. Both the previous
key and the previous difference start at zero in each block. Methods 4
and 5 of PREDICT8 use a one-byte method followed by Zstandard frames
for the eight byte planes of the zigzag codes. These methods require
feature bit 23 only when selected. They need no earlier column and
reuse the existing block buffers.

### Which differences to try

Smooth noise passes the first sample as well as a sorted column does, and
the writer used to make both differences of each such block. A trial that
lost took nearly as long as one that won: the high planes compress to next
to nothing, so it went over the size to beat only in the fifth to seventh
of its eight planes.

So the second sample estimates the bits that each kind takes, from 64
differences evenly spaced over the block:

- The low planes are mostly noise. A difference counts for the bits of its
  zigzag code, less the low bits that are zero in all 64, as in numbers from
  `runif()`, which have 32 bits.
- One equal to an earlier one of the sample counts for nothing, as in a
  sorted column of few values.
- Second differences are made if they take over two bits a value less than
  first differences, and first differences otherwise. Second ones won
  few blocks, by little.
- Neither is made if the estimate is more than a byte a value over the best
  encoding so far.

A block that float32 encoded is passed over without a sample. Float32 stores
first differences of the same values in half the bytes, so its trial comes
first.

Over the workspaces of `tools/workspaces.R` and 284 package data sets, the
rule makes one kind of difference on 587 of the 1,252 blocks that had both
made. It keeps 99.99% of what these took off the blocks of the workspaces,
and 98% on those of the data sets.

Counting the blocks in a row that lost, as for the
[methods above](#passing-over-blocks), did less. Of the blocks of `diamonds`
that lost, 152 of 153 were in vectors of one or two blocks, where a count
comes too late. The extra instructions of compact saves and loads for each
MiB saved, on the seven workspaces of #824 and an M4 Mac:

| Writer | Billions per MiB |
| --- | ---: |
| Both differences of every block | 5.9 |
| The same, with a count of the blocks that lost | 4.9 |
| The same, after float32 and only where it lost | 4.0 |
| The sample, before float32 | 2.0 |
| The sample, after float32 and only where it lost | 1.2 |

Floats that second differences suit come out larger than when both were
tried on them: the squares of a sequence by 16%, and the running totals of a
grid of temperatures by 5%. Real grids and rasters came out the same: NCEP
air temperatures in three orders of their dimensions, in kelvin and in
degrees Celsius, and the examples of terra.
