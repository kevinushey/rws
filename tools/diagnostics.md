# Compression diagnostics

Diagnostics measure `compress = TRUE` (balanced). By default the writer
samples blocks for integer differences and byte alignment and checks
vectors for [repeated data](payloads.md). Set `RWS_DELTA=0`,
`RWS_ALIGN=0` and `RWS_DEDUP_PAYLOADS=0` for a baseline without these
searches.
Set an individual switch to `1` to try that method on all eligible blocks.
Compact mode enables all these methods by default. Both modes honor `0`
to disable individual methods. Fast mode and uncompressed writes ignore
the switches.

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
contributes to the block and byte totals.

`dict_cost` counts eligible columns rejected by the cost comparison.
For accepted dictionaries the estimates compare packed indices with
subsequent global references at actual widths before compression.
First occurrences are common to both.
The estimates exclude framing and do not predict final byte savings.

With [prediction](prediction.md) enabled, `predict_blocks` and
`predict_bytes` cover all prediction methods together. The counters
`adjacent`, `stride`, `difference`, `lookup`, `first_order` and
`second_order` count winning blocks by
method. Byte-aligned blocks use the existing repacked counters.

The [column methods](columns.md) report `column_blocks` and
`column_bytes` in total. The counts `grouped`, `linear`, `radix` and
`derived` identify which methods won. The first three include dictionary
index blocks. The linear count includes slopes from adjacent differences.
