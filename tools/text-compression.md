# Measuring text compression

Compact mode compares level 6 with level 1 and stored bytes for blocks
of at least 4 KiB containing strings, native serialization streams or
metadata. A mixed buffer with atomic payload data keeps the usual
policy. Set `RWS_TEXT_ZSTD=0` to disable the extra trial in compact
mode or `RWS_TEXT_ZSTD=1` to try it in balanced mode, and render
`tools/benchmark.Rmd` in that process.

The extra frame uses existing scratch space, although the Zstandard
context can grow at level 6. Compare clean runs in separate processes.
