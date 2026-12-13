# Measuring text compression

Run `Rscript tools/benchmark.R` with and without `RWS_TEXT_ZSTD=1` in
the environment. This developer experiment compares level 6 with the
usual level 1 and stored bytes for blocks of at least 4 KiB containing
strings, native serialization streams or metadata. A mixed buffer with
atomic payload data keeps the usual policy. No public options change.
The extra frame uses existing scratch space, although the Zstandard
context can grow at level 6. Compare clean runs in separate processes.
