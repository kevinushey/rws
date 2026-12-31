# Decimals with different magnitudes

For a vector such as `signif(rlnorm(1e6, 0, 4), 3)`, the values have
few significant digits but need different powers of ten. When ordinary
decimal packing and the outlier plan both fail, compact mode samples 32
values before trying a separate scale for each. Blocks that already take at
most two bits per value are left alone. Set `RWS_SCALES=0` to
disable the trial or `RWS_SCALES=1` to enable it in balanced mode.
Fast mode ignores the switch.

The writer searches for the coarsest scale from −22 through 22 that
gives back exactly the original bits with signed 32-bit digits. Positive
powers multiply, and negative powers divide by exact binary64 integers.
A sample can miss a useful plan. Up to 1,024 exceptions keep their
original bytes, including any signed zeros and NaN payloads.

Blocks that pass the sample and lose mostly have too many exceptions: in
the split values of a random forest about one in eight, where three
misses in 32 still pass. The writer therefore goes through a block in 37
passes over every 37th value, and gives up as soon as it has met 48 more
exceptions than a block at the limit would have shown by then. Those
blocks take a few hundred conversions and not some 8,000. A block that
wins converts each value once, as it would in order, and its bytes are the
same. A trial that would have fit can still end early if its exceptions
repeat every 37 values, or by chance if they come close to the limit.

The writer packs the differences from the minimum digit value and
compresses these separately from the scale bytes. A trial wins only if
the whole block, including its header and exceptions, is smaller. These
blocks count toward the repacked totals in the compression diagnostics.
Only streams using this encoding need its feature bit. Older readers
reject them at the header. Building without exact binary64 arithmetic
disables the trial and reading these blocks.

To compare sizes in a fresh R session with the package installed, run

```r
library(rws)
set.seed(204)
x <- signif(rlnorm(1e6, 0, 4), 3)
for (value in list(x, round(x, 2), runif(1e6))) {
  print(sapply(0:1, function(on) {
    Sys.setenv(RWS_SCALES = on)
    bytes <- rws_serialize(value, "compact")
    stopifnot(identical(writeBin(value, raw()), writeBin(rws_unserialize(bytes), raw())))
    length(bytes)
  }))
}
Sys.unsetenv("RWS_SCALES")
```
