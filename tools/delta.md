# Ordered integers and exact decimals can use adjacent differences

Balanced mode samples 24 adjacent pairs across an integer block unless
the best encoding already uses at most one bit per value. At least 12
pairs must have both values present, and the sampled range of differences
must suggest a saving of at least one eighth before the writer tries
the whole block.

Compact mode also tries exact decimals. It uses sampled differences
only as a lower bound on the space needed to encode the whole block.
It requires neither a minimum number of present pairs nor a margin
of savings. For doubles, it checks every eligible decimal scale before
ruling out a block on the sample alone. Set
`RWS_DELTA=1` to do the same in balanced mode or `RWS_DELTA=0` to
disable the method in either mode. Only streams where the encoding
wins use the extra feature bit.
Earlier readers reject those streams before loading any bindings.

Each block starts with an initial signed 64-bit integer and a minimum
difference. Bit-packed offsets represent following differences. An
integer NA reserves the top code and leaves the predictor unchanged.
An initial NA, nondecimal double or overly wide range falls back.
Whole numbers for doubles are verified at the selected decimal scale.
No floating-point subtraction or changes to ALTREP handling are needed.
