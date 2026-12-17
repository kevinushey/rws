# Packing hexadecimal strings

Balanced and compact modes can pack new 32-digit hexadecimal keys
with or without the four UUID hyphens. Plain keys, dashed keys and
references can occur in any order. Each key can use upper or lower
case throughout. Set `RWS_HEX=0` to skip this trial. Fast mode skips
it even if the switch is set.

## Which blocks qualify

[Byte planes](string-planes.md) already come close to 16 bytes per
key on uniform random input. References, missing strings and different
lengths interrupt the regular pattern. Try packing in buffered blocks
with at least 4 KiB of text and metadata and at most a quarter of the
bytes in atomic vector data. Skip a block if its current winner takes
at most 40% of its input size or if byte planes use at most 16.5 bytes
per stride.

Look for complete keys in eight windows of 128 possible starting
positions each. With at least 16 matches, try the layout on the whole
block. The match includes the two bytes of the ordinary native string
header. Every transformation operates on bytes, so even a match in
the middle of some other value reverses exactly. The existing layout
wins ties after counting the block headers.

## Format and memory

Feature bit 32 announces codec 8. The first eight bytes give the offset
of the Zstandard frame from the beginning of the payload and the
uncompressed length of that frame, as little-endian 32-bit integers.
The bytes between that header and the frame hold 16 bytes per key,
first digit in the high nibble, in input order.

The frame holds the commands and literal runs. Commands 0 through 3
consume one key. Bit 0 requests hyphens after digits 8, 12, 16 and
20. Bit 1 requests uppercase. Other commands copy the next 1 through
252 bytes of the frame, with the count given by the command minus
three. This covers mixed-case exceptions, split keys, encoding marks,
references and any other bytes between keys. Restore the original block
before updating the text prefix or reading strings.

Both sides reuse existing block scratch buffers. The writer reserves
eight bytes for the feature bitmap, adding four bytes per stream relative
to `529ee62`, even for modes that skip packing. Readers from before
that commit accepted the longer bitmap if all unknown bits were clear.

## Measurements

R 4.6.1 on macOS arm64, bundled Zstandard. Each pair compares
`RWS_HEX=0` with `RWS_HEX=1` in the same build. Save and load times are
medians in milliseconds over 13 in-memory rounds after warmup, with
randomized order within each round. Peak resident memory in MiB is the
median of three fresh R processes per setting, including input and
output, measured with `/usr/bin/time -l`. Small differences can be noise.

| Input, 50,000 strings | Mode | Bytes off / on | Save ms | Load ms | Peak MiB |
| --- | --- | ---: | ---: | ---: | ---: |
| Mixed | Balanced | 968,792 / 810,523 | 2.56 / 3.30 | 4.22 / 4.30 | 78.1 / 77.6 |
| Mixed | Compact | 968,762 / 810,523 | 41.19 / 40.77 | 4.78 / 4.55 | 89.3 / 88.5 |
| 5% dashed | Balanced | 844,977 / 804,735 | 4.35 / 4.95 | 4.60 / 3.61 | 78.6 / 78.3 |
| Every fifth key repeated | Balanced | 739,628 / 648,081 | 3.86 / 4.36 | 4.13 / 3.18 | 75.4 / 75.7 |
| Plain hex | Balanced | 806,918 / 806,918 | 3.64 / 3.65 | 5.17 / 5.16 | 77.8 / 77.5 |
| Dashed | Balanced | 814,495 / 814,495 | 4.20 / 4.20 | 5.38 / 5.38 | 78.1 / 78.1 |
| Random 32-letter strings | Balanced | 957,610 / 957,610 | 3.74 / 3.78 | 5.03 / 5.11 | 78.2 / 78.3 |

In balanced mode, the mixed example saved 16.3% at an extra
5.4 ms per MiB saved for one save and one load. Alphabetically sorting
the mixed example reduced the saving to 12.8%. Numbered patient IDs,
ordered and shuffled file paths and timestamps, and R's NEWS kept
their earlier sizes. Those patterns would need a separate experiment.

To reproduce the mixed example from [#278](https://github.com/kevinushey/rws/issues/278),
run this from a fresh R process with the package installed.

```r
set.seed(8)
b <- as.raw(sample.int(256L, 16L * 50000L, replace = TRUE) - 1L)
id <- do.call(paste0, as.data.frame(matrix(format(b), ncol = 16, byrow = TRUE)))
uuid <- sub("^(.{8})(.{4})(.{4})(.{4})(.{12})$", "\\1-\\2-\\3-\\4-\\5", id)
mixed <- ifelse(sample(c(TRUE, FALSE), length(id), TRUE), id, uuid)
for (enabled in 0:1) {
  Sys.setenv(RWS_HEX = enabled)
  bytes <- rws::rws_serialize(mixed, "balanced")
  print(length(bytes))
  stopifnot(identical(rws::rws_unserialize(bytes), mixed))
}
Sys.unsetenv("RWS_HEX")
```
