# Products and ratios of small integers

Balanced and compact modes try this encoding after both the ordinary
decimal plan and the outlier plan fail. Set `RWS_GRID=0` to disable it
in either mode. Fast mode skips the trial even with `RWS_GRID=1`.

A sample of 32 values suggests a scale. The writer rounds to an integer
and checks that applying the scale gives back the original bits. The two
operations are multiplication by the binary64 reciprocal of a power of
ten (1 through 9 decimal places) and division by an integer from 3
through 64. In particular, multiplying by 0.1 and dividing by 10 can
produce different values. A sample can miss a useful scale. An arbitrary
multiplier or an accumulated rounding error can also prevent packing.

Up to three distinct exceptions fit in the ordinary special slots. With
patches enabled, up to 1,024 exceptional elements can instead be saved
with their positions. Each trial competes on total bytes including the
header. Only winning blocks require the grid feature bit. Earlier readers
reject such streams before restoring any bindings, and a build without
exact binary64 arithmetic skips the trial and cannot read these blocks.

To compare output sizes and verify the original bits, run the following
in a fresh R session with the package installed.

```r
library(rws)
set.seed(203)
k <- sample.int(10000L, 1e6, TRUE)
for (x in list(k * 0.1, k * 0.01, k / 3, k / 60, k / 10, runif(1e6))) {
  print(sapply(0:1, function(on) {
    Sys.setenv(RWS_GRID = on)
    bytes <- rws_serialize(x, "compact")
    stopifnot(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
    length(bytes)
  }))
}
Sys.unsetenv("RWS_GRID")
```
