# XOR prediction resets at every block and preserves special values

Set `RWS_XOR64=1` for experimental compressed writes. Only streams
where the new block encoding wins use the extra version bit. Earlier
readers reject those streams before loading any workspace bindings.
Leave the variable unset to write the original format.

The first 64-bit pattern starts a block. Following patterns are XORed
with the previous one. The writer shuffles the residual bytes and tries
one Zstandard frame. Decoding has a sequential dependency within a block.
This can help nearby values with similar mantissas. Independent noise
still pays for the trial when the experiment is enabled.
