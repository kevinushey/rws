# Sparse numeric patches keep the exact bytes of exceptions

Compact mode tries this method by default. Set `RWS_PATCHES=0` to
disable it in compact mode or `RWS_PATCHES=1` to try it in balanced
mode. Only streams where the encoding wins use the extra feature bit.
Earlier readers reject those streams before loading any bindings.

Sample eight regions and test two ranges. Compare actual costs including
the stream of up to 1,024 ordered pairs of positions and original values.
A trial ends once its exceptions alone take what is left of the best size
so far. It does not start if 128 sampled values have over four times that
share of exceptions.
The decoder restores each patch after unpacking. No floating-point
approximation is permitted. This bounded search can miss a useful plan
when the samples contain many exceptions.
