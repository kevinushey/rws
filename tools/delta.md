# Ordered integers and exact decimals can use adjacent differences

Compact mode tries this method by default. Set `RWS_DELTA=0` to
disable it in compact mode or `RWS_DELTA=1` to try it in balanced
mode. Only streams where the encoding wins use the extra version bit.
Earlier readers reject those streams before loading any bindings.

Each block starts with an initial signed 64-bit integer and a minimum
difference. Bit-packed offsets represent following differences. An
integer NA reserves the top code and leaves the predictor unchanged.
An initial NA, nondecimal double or overly wide range falls back.
Whole numbers for doubles are verified at the selected decimal scale.
No floating-point subtraction or changes to ALTREP handling are needed.
