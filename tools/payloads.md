# Repeated atomic data

Balanced mode samples vectors for repeated data. Compact mode uses the
full search. Set `RWS_DEDUP_PAYLOADS=0` to disable either search or
`RWS_DEDUP_PAYLOADS=1` to use the full search in balanced mode. Fast
and uncompressed writes skip both searches.

## Selecting a candidate

The writer and reader keep up to 256 payloads in stream order. Each
literal logical, integer, double, complex or raw payload from 16 KiB
through the entire byte budget takes the next slot before its attributes.
The budget is 16 MiB in both modes.
Evict the oldest entries until both the new payload and its slot fit.
Oversized vectors, aliases and references leave the ring alone. The
fingerprint search checks occupied slots from newest to oldest.

- Balanced mode fingerprints nine eight-byte words from the start
  through the end of each payload.
  It checks the newest candidate with a matching type, length and
  fingerprint. This limits the cost to one full comparison even when
  many sparse columns agree on all the samples. A mismatch can hide
  a duplicate further back in the window.
- The full search hashes all the bytes of each payload.
  It checks all candidates with a matching type, length and hash.

Either search borrows the original bytes of its candidates, and the
reader copies them.

After checking for equality, both modes can also search the same
history for a [transposed matrix](matrix-transpose.md). Transposed
references set bit 31. Ordinary equal-data references set bit 5.

Both modes skip payload reuse inside a `data.table`, including its
list columns and attributes. Each eligible literal there still
advances the ring and counts against the byte budget. An extracted
column has no reliable marker of its origin. Before inspecting
ALTREP metadata such as a class or
namespace spec, calling a wrapper, invoking R's serializer or handling
an interrupt, the writer copies any candidates it still
borrows. Each is copied at most once. The writer only visits the entries
added since the previous callback that are still in the ring. A save
with no callback after its first candidate copies none of them.

Even with `RWS_DEDUP_PAYLOADS=0`, balanced and compact modes finish
copying borrowed blocks before callbacks can change their source
vectors. Interrupt checks wait until the current atomic vector and
its prediction history are complete. This can delay an interrupt
while a large vector is being written.

## Compatibility

Both searches require byte-for-byte equality in the proposed order.
The writer marks only the reference types actually used. The reader
copies the earlier bytes into a new vector. Attributes and ordinary
references still follow the object graph.

The slot number still occupies one byte. Without feature bit 28 the
reader uses the original 16 slots and 16 KiB through 1 MiB size range.
The first 16 eligible literals have the same slot numbers under both
rules as long as none exceeds 1 MiB. A reference after a larger eligible
literal or a seventeenth entry sets feature bit 28 for the whole stream.
Earlier references still name the same slots. Older readers
reject the extension at the header.

## Measurements

File writes and reads from [#270](https://github.com/kevinushey/rws/issues/270)
on R 4.6.1, macOS arm64. Each pair compares `afe854b` with the extended
history. Times are median milliseconds from `bench::hires_time()` over
nine repetitions after warmup (five for 32 columns). Peak RSS comes
from separate runs of seven repetitions (three for 32 columns), with
`/usr/bin/time -l` and a fresh process per case including inputs and
restored values. Small timing and RSS differences can be noise.

| Input | Mode | Bytes before / after | Save ms | Load ms | Peak MiB |
| --- | --- | ---: | ---: | ---: | ---: |
| Equal pair | balanced | 2,787,423 / 1,393,736 | 3.49 / 2.03 | 1.34 / 0.79 | 81.1 / 82.7 |
| Equal pair | compact | 1,394,375 / 1,393,736 | 21.21 / 11.27 | 1.54 / 0.76 | 89.4 / 84.2 |
| 32 intervening vectors | balanced | 584,126 / 566,934 | 1.47 / 1.43 | 0.46 / 0.48 | 74.7 / 79.2 |
| 32 intervening vectors | compact | 584,126 / 566,934 | 20.53 / 20.42 | 0.46 / 0.47 | 75.5 / 76.2 |
| Large equal pair | balanced | 24,823,375 / 24,823,375 | 26.61 / 26.36 | 11.89 / 11.87 | 161.9 / 161.5 |
| Large equal pair | compact | 12,417,135 / 12,411,712 | 165.62 / 91.72 | 13.35 / 6.51 | 196.5 / 186.7 |
| 32 unrelated columns | balanced | 44,596,568 / 44,596,568 | 47.81 / 51.20 | 21.14 / 22.45 | 237.3 / 236.3 |
| 32 unrelated columns | compact | 44,596,568 / 44,596,568 | 638.68 / 672.37 | 21.86 / 22.33 | 262.2 / 294.8 |
| Flights | balanced | 5,027,957 / 5,027,957 | 28.38 / 28.72 | 11.71 / 12.00 | 276.0 / 264.9 |
| Flights | compact | 2,241,788 / 2,241,788 | 377.01 / 383.19 | 34.04 / 33.54 | 357.7 / 367.3 |

Start each example with `set.seed(270)`. The pairs use `list(x, x + 0)`
with `x <- runif(336776)` or `x <- runif(3000000)` for the large pair.
The gap case uses `x <- runif(4096)` and
`c(list(x), replicate(32, runif(4096), simplify = FALSE), list(x[]))`.
The controls use `replicate(32, runif(336776), simplify = FALSE)` and
`nycflights13::flights`.

Compact mode already compresses the equal pairs well through derived
columns. A direct reference avoids trying those filters on the second
copy. The cost of keeping more history shows up on unrelated columns,
where hashing and copying save no bytes.

When these were measured, compact mode's budget was 64 MiB, which
feature bit 7 selected, and its search copied every candidate.
[#431](https://github.com/kevinushey/rws/issues/431) gave it the 16 MiB
of balanced mode. On the seven workspaces of `tools/workspaces.R` the
compact files grew by 114 bytes in total, all in one workspace. A save
of the flight analysis raised the peak memory of its process by 209 MB
rather than 299 MB, and a load of the flight models by 431 MB rather
than 498 MB. An equal pair of 24 MB vectors, like the large pair above,
is now out of reach of a reference in either mode. Compact mode still
writes doubles and integers once through derived columns, at 0.04% more
than the reference took and twice its time. It writes logical, raw and
complex vectors of that size twice.
