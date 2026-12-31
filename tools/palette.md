# Numeric palettes preserve distinct bit patterns

Compact mode tries this method by default. Set `RWS_PALETTE=0` to
disable it in compact mode or `RWS_PALETTE=1` to try it in balanced
mode. Only streams where the encoding wins use the extra feature bit.
Earlier readers reject those streams before loading any bindings.

Each block has at most 2,048 entries and a 16-bit count. A bounded hash
table looks up the exact four or eight bytes. Codes use the minimum bit
width required by the count. Compare the entire stored palette with the
usual compression winner. Highly skewed data can favor plain Zstandard.

The entries and the codes take a known number of bytes, so the size to
beat says how many entries a palette can have. The writer counts
distinct values up to that number and gives up at the next one. It
tries a palette after prediction and float32, which leave it the least
room. On the workspaces of `tools/workspaces.R`, palettes were smaller
than Zstandard for 313 blocks, and those two were smaller still for 257
of them.
