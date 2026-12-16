# XOR prediction resets at every block and preserves special values

Compact mode tries this method by default. Set `RWS_XOR64=0` to
disable it in compact mode or `RWS_XOR64=1` to try it in balanced
mode. Only streams where the encoding wins use the extra feature bit.
Earlier readers reject those streams before loading any bindings.

The first 64-bit pattern starts a block. Following patterns are XORed
with the previous one. The writer shuffles the residual bytes and tries
one Zstandard frame. Decoding has a sequential dependency within a block.
This can help nearby values with similar mantissas. Independent noise
still pays for the trial when the experiment is enabled.
