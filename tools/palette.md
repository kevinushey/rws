# Numeric palettes preserve distinct bit patterns

Set `RWS_PALETTE=1` for experimental compressed writes. Only streams
where the new block encoding wins use the extra version bit. Earlier
readers reject those streams before loading any workspace bindings.
Leave the variable unset to write the original format.

Each block has at most 2,048 entries and a 16-bit count. A bounded hash
table looks up the exact four or eight bytes. Codes use the minimum bit
width required by the count. Compare the entire stored palette with the
usual compression winner. Highly skewed data can favor plain Zstandard.
