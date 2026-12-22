# Repeated atomic data

Fast and balanced modes sample vectors for repeated data. Compact mode uses the
full search. Set `RWS_DEDUP_PAYLOADS=0` to disable either search or
`RWS_DEDUP_PAYLOADS=1` to use the full search in balanced mode. Fast
mode always uses the sample when enabled. Uncompressed writes skip both.

## Selecting a candidate

The writer and reader keep up to 256 payloads in stream order. Each
literal logical, integer, double, complex or raw payload from 16 KiB
through the entire byte budget takes the next slot before its attributes.
The budget is 16 MiB in all three modes.
Evict the oldest entries until both the new payload and its slot fit.
Oversized vectors, aliases and references leave the ring alone. The
fingerprint search checks occupied slots from newest to oldest.

- The sampled search fingerprints nine eight-byte words from the start
  through the end of each payload.
  It checks the newest candidate with a matching type, length and
  fingerprint. This limits the cost to one full comparison even when
  many sparse columns agree on all the samples. A mismatch can hide
  a duplicate further back in the window.
- The full search hashes all the bytes of each payload.
  It checks all candidates with a matching type, length and hash.

Either search borrows the original bytes of its candidates, and the
reader copies them.

After checking for equality, all three modes can also search the same
history for a [transposed matrix](matrix-transpose.md). Transposed
references set bit 33. Ordinary equal-data references set bit 5.

All three modes skip payload reuse inside a `data.table`, including its
list columns and attributes. Each eligible literal there still
advances the ring and counts against the byte budget. An extracted
column has no reliable marker of its origin. Before inspecting
ALTREP metadata such as a class or
namespace spec, calling a wrapper, invoking R's serializer or handling
an interrupt, the writer copies any candidates it still
borrows. Each is copied at most once. The writer only visits the entries
added since the previous callback that are still in the ring. A save
with no callback after its first candidate copies none of them.

All modes finish copying borrowed blocks before callbacks can change
their source vectors. A fast file write defers interrupts until the
current vector is complete only if it can enter the payload history.
For example, the writer still checks between blocks of a vector over
16 MiB. Balanced and compact modes must also finish their prediction
histories, even with `RWS_DEDUP_PAYLOADS=0`.

## A reference as a column key

A vector written as a reference is not a literal, and enters no history
of literals: its bytes are in the payload history already. They have
often left the shorter histories that the columns after it are predicted
from, though. The [column history](columns.md#costs-and-limits) holds ten
keys, and a table that repeats a column of an earlier one usually comes
more than ten columns later. The columns that follow the repeat then have
nothing to be predicted from, where they would have had the column itself if
it had been written out
([#432](https://github.com/kevinushey/rws/issues/432)).

So an integer or double vector of at least 1,024 elements that is written
as a reference, transposed or not, becomes the newest key of the column
history, as a literal does. A reader has to do the same, or it numbers the
keys differently: a file sets feature bit 29 when a linear or
mixed-radix block follows such a reference. Every writer before the bit
left references out, so a reader refuses such a block in a file without it
([#556](https://github.com/kevinushey/rws/issues/556)). The key is
taken from the vector before the reference is written, while its bytes are
still those that were compared. The keys of
[columns coded from their contexts](contexts.md#the-history-of-keys) take
references as well, by their own rules and without bit 29.

The key histories of [numeric prediction](prediction.md) and of
[derived columns](columns.md) are left as they were. Each was tried, at
`1be1d1a` with [prefixes past filtered blocks](text-prefixes.md#blocks-with-a-filter),
on the 28 workspaces of `tools/workspaces.R`. These three are the ones
where any of it changes a compact file:

| Referenced vector is a key of | flight_models | health_survey | clinical_trial |
| --- | ---: | ---: | ---: |
| no history | 15,645,124 | 3,066,051 | 1,622,691 |
| numeric prediction | 15,645,124 | 3,066,051 | 1,622,691 |
| columns | 15,635,884 | 3,065,993 | 1,621,996 |
| derived columns | 15,645,124 | 3,078,289 | 1,626,422 |
| all three | 15,635,884 | 3,078,231 | 1,625,727 |
| `RWS_DEDUP_PAYLOADS=0` | 15,638,517 | 3,263,093 | 1,629,978 |

The sizes are of `rws_save()` in compact mode. In the derived history,
which [row maps](row-maps.md) share, a referenced vector made two of the
workspaces larger and none smaller. Which of their later columns lost by
it was not traced. Before the change the flight models were 6,607 bytes
smaller with the search switched off than with it on, and now they are
2,633 bytes larger. No save or load of the three took longer than two
copies of one build differ by, and balanced mode, which predicts from
no key of the column history unless `RWS_LINEAR` or `RWS_RADIX` is set, wrote the
same bytes for all 28.

## Compatibility

Both searches require byte-for-byte equality in the proposed order.
The writer marks only the reference types actually used. The reader
copies the earlier bytes into a new vector. Attributes and ordinary
references still follow the object graph.

The slot number occupies one byte, so it can name any of the 256 slots.
There is one history for every stream that refers to payloads. A reader
of a stream with ordinary references copies every eligible literal, up
to 16 MiB of them at a time, even if the stream refers only to an
early, small one. With transposed references alone, it copies only
those that could supply a transpose
([matrix-transpose.md](matrix-transpose.md)), though every eligible
literal still takes a slot. A stream that refers to a 16 KiB vector and
then holds 32 unrelated 8 MiB double vectors took about 5 ms longer to
read (7%, from 70 ms in fast mode) than with a reader that let literals
over 1 MiB pass uncopied, and 16 MiB more peak memory (473 MiB).
Without the reference, neither reader copies anything. At `5061ca1`, R 4.6.1, macOS arm64; two
copies of one build differed by under 2%.

In some development builds two feature bits together selected a 64 MiB
history, one of them bit 7, which now announces frame cells. The change
from `W` and `O` to `w` and `o` in the header keeps a reader from using
the wrong history and copying the wrong literal even when the checksum
matches.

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
of the flight analysis raised the peak memory of its process by 217 MB
rather than 299 MB, and a load of the flight models by 425 MB rather
than 498 MB. An equal pair of 24 MB vectors, like the large pair above,
is now out of reach of a reference in either mode. Compact mode still
writes doubles and integers once through derived columns, at 0.04% more
than the reference took and twice its time. It writes logical, raw and
complex vectors of that size twice.
