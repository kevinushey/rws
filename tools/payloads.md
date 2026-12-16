# Repeated atomic data

Balanced mode samples vectors for repeated data. Compact mode uses the
full search. Set `RWS_DEDUP_PAYLOADS=0` to disable either search or
`RWS_DEDUP_PAYLOADS=1` to use the full search in balanced mode. Fast
and uncompressed writes skip both searches.

## Selecting a candidate

The writer and reader keep up to 256 payloads in stream order. Each
literal logical, integer, double, complex or raw payload from 16 KiB
through the entire byte budget takes the next slot before its attributes.
The budget is 16 MiB in balanced mode and 64 MiB in compact mode.
Evict the oldest entries until both the new payload and its slot fit.
Oversized vectors, aliases and references leave the ring alone. The
fingerprint search checks occupied slots from newest to oldest.

- Balanced mode borrows the original bytes and fingerprints nine
  eight-byte words from the start through the end of each payload.
  It checks the newest candidate with a matching type, length and
  fingerprint. This limits the cost to one full comparison even when
  many sparse columns agree on all the samples. A mismatch can hide
  a duplicate further back in the window.
- The full search copies the payloads and hashes all their bytes.
  It checks all candidates with a matching type, length and hash.

Both modes skip payload reuse inside a `data.table`, including its
list columns and attributes. Each eligible literal there still
advances the ring and counts against the byte budget. An extracted
column has no reliable marker of its origin. Before inspecting
ALTREP metadata such as a class or
namespace spec, calling a wrapper, invoking R's serializer or checking
for interrupts, the sampled search copies any candidates it still
borrows. Each is copied at most once. The writer only visits the entries
added since the previous callback that are still in the ring.

Even with `RWS_DEDUP_PAYLOADS=0`, balanced and compact modes finish
copying borrowed blocks before callbacks can change their source
vectors. Interrupt checks wait until the current atomic vector and
its prediction history are complete. This can delay an interrupt
while a large vector is being written.

## Compatibility

Both searches require byte-for-byte equality before emitting a
reference. The writer sets the payload flag only on a hit. The reader
copies the earlier bytes into a new vector. Attributes and ordinary
references still follow the object graph.

The slot number still occupies one byte. Without version bit 28 the
reader uses the original 16 slots and 16 KiB through 1 MiB size range.
The first 16 eligible literals have the same slot numbers under both
rules as long as none exceeds 1 MiB. A reference after a larger eligible
literal or a seventeenth entry sets version bit 28 for the whole stream.
Earlier references still name the same slots. Header flag `0x80` selects
64 MiB instead of 16 MiB for that extended history. Older readers
reject either extension at the header.

## Measurements

File writes and reads from [#270](https://github.com/kevinushey/rws/issues/270)
on R 4.6.1, macOS arm64. Each pair compares `afe854b` with the extended
history. Times are median milliseconds over seven repetitions (three
for 32 columns), rounded to the nearest millisecond. Peak RSS is for
a fresh process per case including inputs and restored values, measured
with `/usr/bin/time -l`. Small timing and RSS differences can be noise.

| Input | Mode | Bytes before / after | Save ms | Load ms | Peak MiB |
| --- | --- | ---: | ---: | ---: | ---: |
| Equal pair | balanced | 2,787,423 / 1,393,736 | 3 / 2 | 2 / 1 | 81.1 / 82.7 |
| Equal pair | compact | 1,394,375 / 1,393,736 | 21 / 11 | 2 / 1 | 89.4 / 84.2 |
| 32 intervening vectors | balanced | 584,126 / 566,934 | 2 / 1 | 0 / 1 | 74.7 / 79.2 |
| 32 intervening vectors | compact | 584,126 / 566,934 | 20 / 19 | 0 / 1 | 75.5 / 76.2 |
| Large equal pair | balanced | 24,823,375 / 24,823,375 | 26 / 26 | 11 / 12 | 161.9 / 161.5 |
| Large equal pair | compact | 12,417,135 / 12,411,712 | 167 / 96 | 13 / 7 | 196.5 / 186.7 |
| 32 unrelated columns | balanced | 44,596,568 / 44,596,568 | 48 / 50 | 21 / 22 | 237.3 / 236.3 |
| 32 unrelated columns | compact | 44,596,568 / 44,596,568 | 634 / 671 | 22 / 22 | 262.2 / 294.8 |
| Flights | balanced | 5,027,957 / 5,027,957 | 29 / 30 | 12 / 12 | 276.0 / 264.9 |
| Flights | compact | 2,241,788 / 2,241,788 | 388 / 401 | 35 / 36 | 357.7 / 367.3 |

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
