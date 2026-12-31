# Compression diagnostics

Diagnostics measure `compress = TRUE` (balanced). By default the writer
looks for integer differences, byte alignment, [numeric grids](grid.md),
[short records](records.md), [repeated data](payloads.md) and
[matrix row dictionaries](matrix-rows.md). For a baseline without those
trials, set `RWS_DELTA=0`, `RWS_ALIGN=0`, `RWS_GRID=0`, `RWS_RECORDS=0`,
`RWS_DEDUP_PAYLOADS=0` and `RWS_MATRIX_ROWS=0`.
Set `RWS_DELTA`, `RWS_ALIGN`, `RWS_RECORDS` or `RWS_DEDUP_PAYLOADS`
to `1` to bypass that method's balanced sampling check. Grid detection
always uses a sample. Set `RWS_MATRIX_ROWS=1` to try sorting even when
ordinary blocks use less than two bits per element, or when no whole
rows repeat. The counters include only the chosen matrix layout, except
for two of the trials themselves: `numbered_rows` is how many rows this
one numbered, and `blocks_measured` how many blocks all trials made only
for their size.

Balanced mode also samples [numeric prediction](prediction.md).
Set `RWS_PREDICT=0` and `RWS_DECIMAL_PREDICTION=0` to exclude both the
ordinary predictors and decimal differences from the balanced baseline.
Set `RWS_PREDICT=1` for the full search over the ordinary predictors.
Balanced mode tries [derived columns](columns.md),
[row maps](row-maps.md) and [matrix selections](matrix-selections.md).
Set `RWS_DERIVED=0`, `RWS_ROW_MAPS=0` and `RWS_MATRIX_SELECTIONS=0` to
exclude them, and `RWS_PRODUCTS=1` to try
[matrix products](matrix-products.md) or `RWS_PREDICTIONS=1` to try
[replayed predictions](prediction-replay.md) as compact mode does. Set
`RWS_FLOAT32=0`, `RWS_QR=0`, `RWS_FIT=0`, `RWS_GLM=0`,
`RWS_TIMESTAMPS=0`, `RWS_DIGITS=0` and `RWS_PARTITIONS=0` to exclude
[float32 values](float32.md), [QR replay](qr-replay.md) with its
[lookups](qr-replay.md#columns-looked-up-in-the-model-frame),
[fit replay](fit-replay.md), [computed glm vectors](glm-vectors.md),
[timestamp strings](timestamps.md), [digit strings](digits.md) and
[lists of row numbers](partitions.md).
Linear prediction remains off by default in balanced mode.

Compact mode enables all these methods by default. Both modes honor `0`
to disable individual methods. Of these searches, fast mode has only
those for payloads, which it samples, for
[transposes](matrix-transpose.md) and for matrix selections. It honors
`RWS_DEDUP_PAYLOADS=0`, `RWS_TRANSPOSE=0` and `RWS_MATRIX_SELECTIONS=0`.

All three compressed modes sample [ordered string references](string-deltas.md).
Set `RWS_STRING_DELTAS=0` to exclude that sample from a baseline, including
in fast mode.

Run `Rscript tools/diagnostics.R --equal-payloads results.csv`
after installing the package. The optional equality probe counts duplicate
bytes in ordinary, unclassed top-level atomic elements of lists with at
most 128 eligible elements. It skips aliases and ALTREP. The result covers
the selected elements only. NA indicates a skipped or disabled probe.

The CSV includes one clean file write and read per dataset in seconds.
Use `tools/benchmark.Rmd` for repeated timings. A separate instrumented
pass runs the compressed writer in memory and checks its byte total against
the file size. Ordinary calls leave the counters disabled.

Metadata includes the stream header, attributes outside their payloads
and structural records. Character vectors include their references and
local dictionary indices. Native means R serialization blobs. Raw and
numeric count atomic payloads. A block spanning categories is charged
entirely to mixed. Winning method totals include block headers and exclude
the stream header.

Packing counters record failed plans by reason, decimal plans, skipped
attempts and planned blocks that did not win. A skipped attempt can also
lose, and a block can have multiple attempts. Decimal plans include
alternatives that encode outliers separately. Only the final winner
contributes to the block and byte totals. `shuffle_stopped` counts trials
where the separate shuffled frames already cost more than packing and
the writer could skip the remaining planes.

With `RWS_DELTA=1`, `delta_scan_skipped` counts blocks where the sample
rules out a full scan. `delta_codes_skipped` counts blocks where that scan
stopped, at a double without a decimal scale or at too wide a range, before
generating the codes. `delta_groups` counts the groups of 256 differences
after which the scans compared the range with the best encoding.

With `RWS_PALETTE=1`, `palette_skipped` counts blocks too small to fit
two values and one bit per index, and `palette_rows` counts the values read
of the others, up to the one at which a block is given up. With `RWS_PATCHES=1`,
`patch_width_skipped` counts widths ruled out by the cost of the codes and
one exception.

Balanced and compact modes also compare [string planes](string-planes.md)
for blocks dominated by fixed-width character vectors. To exclude this
trial from the baseline set `RWS_STRING_PLANES=0`. Winning frames count
toward `shuffled_blocks` and `shuffled_bytes`.

Both modes can [pack hexadecimal keys](hex.md) in mixed text blocks.
Set `RWS_HEX=0` to exclude this trial. Winning blocks count toward
`packed_blocks` and `packed_bytes`.

`dict_cost` counts eligible columns rejected by the cost comparison.
For accepted dictionaries the estimates compare packed indices with
subsequent global references at actual widths before compression.
First occurrences are common to both.
The estimates exclude framing and do not predict final byte savings.

With [prediction](prediction.md) enabled, `predict_blocks` and
`predict_bytes` cover all prediction methods together. The counters
`adjacent`, `stride`, `difference`, `lookup`, `first_order` and
`second_order` count winning blocks by method. Decimal differences
contribute to `adjacent` and to both prediction totals.
`predict_key_rows` counts the rows that a key gets 16-bit codes of its own
for: those of dictionary indices without a copy to share, and of the keys
saved before callbacks. It excludes rows inspected only by a sample, and
those converted for one block. Byte-aligned blocks use the existing repacked
counters.

Blocks of [float32 values](float32.md) count toward `float32_blocks`
and `float32_bytes`.

The [column methods](columns.md) report `column_blocks` and
`column_bytes` in total. The counts `linear`, `radix` and
`derived` identify which methods won. The first two include dictionary
index blocks. The linear count includes slopes from adjacent differences.
`column_key_rows` counts the rows that the writer converts or copies
for keys of its own: those of dictionary indices without a copy to share,
of payload references, of doubles that a block is coded with, and of the keys
saved before callbacks, whether or not one of those shares its copy with
another history. It excludes rows inspected only by a sample.
