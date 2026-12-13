# Numeric palettes preserve distinct bit patterns

Compact mode tries this method by default. Set `RWS_PALETTE=0` to
disable it in compact mode or `RWS_PALETTE=1` to try it in balanced
mode. Only streams where the encoding wins use the extra version bit.
Earlier readers reject those streams before loading any bindings.

Each block has at most 2,048 entries and a 16-bit count. A bounded hash
table looks up the exact four or eight bytes. Codes use the minimum bit
width required by the count. Compare the entire stored palette with the
usual compression winner. Highly skewed data can favor plain Zstandard.
