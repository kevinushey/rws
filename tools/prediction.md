# Byte alignment and numeric prediction

Balanced mode samples blocks for byte alignment and prediction.
Compact mode runs both full searches. Set either switch to `0`
to disable that method in either mode. Set both to `1` for the full
search in balanced mode. Reading needs no switches.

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

Before converting a whole block to integers, the writer samples 64 rows.
A hit means the prediction error is at most one eighth of the nonzero
gap to a distant row. Adjacent prediction needs 48 hits and column
differences need 24. The writer tries a separate stride only if the
common divisor is at least 32 and neither lookup nor adjacent prediction
has produced a smaller frame than the raw block.

The balanced writer reserves four recent key slots (up to 4 MiB).
A short column still advances the history, so the reader uses the same
key numbers. For doubles the writer only retains keys if at least 32
of 64 samples are whole numbers or a 256-row sample finds two repeat
hits. NA and other NaNs do not count as repeats.

The writer samples eligible numeric columns directly, in the vectors
they were written from, with either search
([#753](https://github.com/kevinushey/rws/issues/753)). It builds the
16-bit keys of a column when a lookup is coded with it, or before a
callback can change the original bytes. A difference converts the rows
of its block from the two vectors, 256 at a time, and keeps none of
them. Eviction can therefore discard an unused column without
converting it. The writer copies dictionary indices from the reusable
block buffer immediately. The numbers it makes of digit strings, dates
and timestamps are in vectors that it holds until it is done, and are
keys like any other.

The reader leaves an eligible numeric column in the vector it read it
into, which it holds meanwhile. It builds the 16-bit keys when a block
names the column as a key, or before it gives anything it has read to
other code, such as an unwrap method, which could change the vector.
From then on it converts each column as it reads it. Most columns
leave the history without predicting anything, so most are never
converted: loading the flights workspace of `tools/workspaces.R` in
balanced mode took 5% less time.

The full search and the reader keep up to 20 MiB of keys. The full history holds
the first 524,288 rows of the last 20 integer, double or ordinary string
dictionary payloads with at least 1,024 rows. Payload references do not
advance this history. Whole numbers in range and dictionary indices
contribute their low 16 bits. Other doubles contribute
a hash of their bits. Later rows can still use adjacent values and common
strides. Object references, attributes and sharing follow the usual rules.

The search uses only previously written payloads. Column order, sampling,
history eviction and the row limit can all affect the savings. On unrelated
data the extra work may save nothing. Use the [compression diagnostics](diagnostics.md)
to see which methods win on a particular dataset.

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
activate up to 20 MiB of keys on read, even for earlier columns. Set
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
If the neighbour is closer at least 24 times, try first and second
differences. Set `RWS_ORDERED=0` to disable both or `RWS_ORDERED=1`
to try the same policy in balanced mode.

Flip the sign bit of nonnegative patterns and complement the negative
ones. Differences of these keys wrap modulo 2^64. Both the previous
key and the previous difference start at zero in each block. Methods 4
and 5 of PREDICT8 use a one-byte method followed by Zstandard frames
for the eight byte planes of the zigzag codes. These methods require
feature bit 23 only when selected. They need no earlier column and
reuse the existing block buffers.
