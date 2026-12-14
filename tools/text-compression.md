# Measuring text compression

Compact mode compares level 6 with level 1 and stored bytes for blocks
containing at least 4 KiB of strings, native serialization streams or
metadata. Small atomic vectors can share such a block. Their payloads
do not count toward the 4 KiB minimum, so a buffer of mostly raw or
numeric data with just a few hundred bytes of tags skips the trial.

Set `RWS_TEXT_ZSTD=0` to disable the extra trial in compact
mode or `RWS_TEXT_ZSTD=1` to try it in balanced mode, and render
`tools/benchmark.Rmd` in that process.

The extra frame uses existing scratch space, although the Zstandard
context can grow at level 6. Compare clean runs in separate processes.
