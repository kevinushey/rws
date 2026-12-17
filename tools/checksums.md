# Stream boundaries and checksums in format 1

A file or raw vector contains one stream. The end marker must consume
the last decoded byte. For compressed input the last block must also
consume the last stored byte. This catches a second stream appended by
mistake. It cannot detect a changed value that still has a valid encoding.

For [#304](https://github.com/kevinushey/rws/issues/304), keep the
writer unchanged and defer an optional checksum. The cost of hashing
depends heavily on the data. At the time, a check at the end also came
too late to prevent a workspace load from installing bindings. Since
[#347](https://github.com/kevinushey/rws/issues/347), `rws_load()`
assigns nothing until it has read the end marker, so a digest checked
there would stop a damaged load before any assignment. Applications that
need to verify a file before loading it can compare a separately stored
checksum first.

## Cost of hashing the stored bytes

These are medians in milliseconds on macOS arm64 with R 4.6.1. Save
and load are ordinary workspace file operations. The last two columns
time a separate pass over bytes already in memory, once for the file
contents and once for a raw vector from `rws_serialize()`. They estimate
the work of hashing alone. An integrated implementation could have
different cache and I/O costs.

| Data | Mode | File bytes | Save | Load | Hash file bytes | Hash raw vector |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Flights | none | 32,004,813 | 15.37 | 9.65 | 1.369 | 1.363 |
| Flights | fast | 5,073,658 | 24.41 | 14.46 | 0.226 | 0.225 |
| Flights | balanced | 3,726,394 | 38.29 | 15.50 | 0.166 | 0.166 |
| Flights | compact | 2,241,805 | 426.91 | 37.36 | 0.105 | 0.105 |
| Draws | none | 16,000,055 | 3.67 | 1.84 | 0.718 | 0.717 |
| Draws | fast | 14,120,031 | 11.09 | 4.84 | 0.616 | 0.617 |
| Draws | balanced | 14,120,031 | 11.23 | 5.21 | 0.624 | 0.620 |
| Draws | compact | 14,120,031 | 38.44 | 4.87 | 0.636 | 0.626 |

For the balanced flight table the hash took about 1% of the load
time. For the uncompressed matrix it took about 39%. The bundled
`XXH64_state_t` occupied 88 bytes on this build. Updating it directly
from the existing buffers needs no additional copy of the payload.

The inputs were `list(flights = nycflights13::flights)` and, after
`set.seed(304)`, `list(draws = matrix(rnorm(2000000), ncol = 20))`.
For each mode, save `list2env(x)` and load into a fresh environment.
Serialize the list itself for the raw vector. After a warm-up, time
seven saves, seven loads and 51 calls per input to the bundled XXH64
with `bench::hires_time()`. Feed up to 256 KiB per update in the order
below. Check the digest independently with `digest::digest()` using
`algo = "xxhash64"` and `serialize = FALSE` on the reordered bytes.

## How a future checksum could fit

A writer could set a new required feature bit only for streams carrying
a checksum. Older readers would then stop at the header. Leave the
end marker where it is and append one eight-byte little-endian XXH64
digest outside the final block, or directly after the marker without
compression. Require end of input immediately after the digest.

The final block can change the feature bitmap. To avoid rereading a
file after rewriting its header, initialize XXH64 with seed zero and
hash the stored bytes in two parts.

1. Hash everything after the bitmap as it is emitted, including any
   encoding name and the complete stored representation of the content
   and end marker. Exclude the digest itself.
2. Hash the finalized bytes from the magic through the bitmap, including
   the content type, version and bitmap length. A reader would retain
   these first `11 + bitmap length` bytes until the end (at most 266 bytes).

This would cover the same bytes for both output paths, including data
borrowed until the writer assembles a raw vector. No feature bit or
trailer is allocated by this proposal.
