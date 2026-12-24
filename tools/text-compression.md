# Measuring text compression

Compact mode compares level 6 with level 1 and stored bytes for blocks
containing at least 4 KiB of strings, native serialization streams or
metadata. Atomic vector payloads may occupy at most a quarter of the
block and do not count toward the 4 KiB minimum. A single integer can
therefore share a block with text without disabling the comparison.

A [prefix](text-prefixes.md) already uses level 6. The writer skips the
independent level 6 frame when a prefix saves at least an eighth over
the ordinary frame, or string planes or hexadecimal keys save at least
a sixteenth. This can miss a smaller independent frame. The higher bar
for a prefix keeps the trial on `Lahman::Batting$playerID`, where the
prefix saved 10% on the second block of labels and the independent
frame saved another 1,278 bytes (#494). The blocks after one that a prefix
has won can go without either frame: see
[Passing over the other frames](text-prefixes.md#passing-over-the-other-frames).

The upper limit matters when [record streams](records.md) already
compress the numeric fields. With 50,000 records containing decimal
values, tags and counts, trying level 6 on the entire block increased
write time from 33 to 73 ms for the same 834,579 bytes. The quarter
limit brought that back to 33 ms. On the tools namespace as a list,
the same limit retained the full reduction from 2.26 to 1.91 MB at a
cost of 168 to 213 ms. These are medians of seven in-memory writes
after warm-up on macOS arm64 with R 4.6.1, compared with 4f52ff9.

Set `RWS_TEXT_ZSTD=0` to disable the extra trial in compact
mode or `RWS_TEXT_ZSTD=1` to try it in balanced mode.
`tools/benchmark.Rmd` sets the switch itself for the comparison.

The extra frame uses existing scratch space, although the Zstandard
context can grow at level 6. Compare clean runs in separate processes.
