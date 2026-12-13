# Sparse numeric patches keep the exact bytes of exceptions

Set `RWS_PATCHES=1` for experimental compressed writes. Only streams
where the new block encoding wins use the extra version bit. Earlier
readers reject those streams before loading any workspace bindings.
Leave the variable unset to write the original format.

Sample eight regions and test two ranges. Compare actual costs including
the stream of up to 1,024 ordered pairs of positions and original values.
The decoder restores each patch after unpacking. No floating-point
approximation is permitted. This bounded search can miss a useful plan
when the samples contain many exceptions.
