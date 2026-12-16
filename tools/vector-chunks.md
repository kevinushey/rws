# Partial copies of atomic vectors

Balanced and compact modes try this layout after [whole payload
reuse](payloads.md) and any matrix layout. Set `RWS_VECTOR_CHUNKS=0`
to skip just this trial or `RWS_DEDUP_PAYLOADS=0` to skip both searches.

## Format

Only a stream that uses this layout sets feature bit 29. The marker
`UINT64_MAX - 5` in place of a length precedes the actual element count,
one byte per 4 KiB chunk including a short tail, then the literal data.
The reader copies from the most recent eligible literal of any atomic
type, requiring the same type for a match. For a chunk at byte offset
`i` in a vector of size `n` and source of size `m`, map values mean

* 0 — take the next literal bytes from the stream
* 1 — copy from offset `i` in the source
* 2 — copy from offset `m - (n - i)` in the source

The map occupies at most 4 KiB before compression. Adjacent literal
chunks are compressed together with the usual block methods, with
cross-column prediction suspended. The writer compares this cost plus
the full map and an allowance for headers with ordinary compression.
The ordinary trial stops once the alternative is already smaller.
Fewer than a quarter of bytes matching skips the trial. So does an
aligned numeric copy when derived prediction is enabled and the first
256 KiB already compress to fewer than 512 bytes.
A vector larger than its source must fit within the reader's expansion
limit using bytes already emitted. A map can compress to only a few
bytes even when it describes two copies of the entire source.

Each literal of 256 KiB through 16 MiB replaces the single source before
its attributes. This includes matrices in original order and vectors
rebuilt from chunks. Object and whole-payload references leave the
source alone. Inside a `data.table` the writer skips the trial and
invalidates the source on each eligible literal. The reader always
owns a copy. The writer borrows until a callback or interrupt check
requires a snapshot. The additional snapshot fits in 16 MiB per side.

## Measurements

R 4.6.1 on Apple silicon, bundled Zstandard. Each pair gives
`RWS_VECTOR_CHUNKS=0` followed by the default. Times are the minimum
of five in-memory operations in milliseconds on the [issue examples](https://github.com/kevinushey/rws/issues/271).

| Input | Mode | Bytes | Write | Read |
| --- | --- | ---: | ---: | ---: |
| Three copies with one edit each between copies | balanced | 12,412,202 / 4,142,416 | 13 / 5 | 5 / 2 |
| Same | compact | 4,141,148 / 4,141,148 | 87 / 88 | 5 / 6 |
| Delete first value | balanced | 8,274,808 / 4,137,445 | 8 / 4 | 3 / 2 |
| Delete first value | compact | 8,274,808 / 4,137,445 | 50 / 27 | 3 / 2 |
| One edit every 8,192 doubles | balanced | 8,275,471 / 4,442,112 | 8 / 6 | 3 / 2 |
| Two unrelated uniform vectors | balanced | 8,274,573 / 8,274,573 | 9 / 9 | 3 / 4 |
| Two aliases | balanced | 4,137,416 / 4,137,416 | 4 / 4 | 1 / 1 |

Peak process RSS in separate runs serializing and restoring the three
copies in balanced mode was 142.0 / 134.1 MB, including the input and
result. At four million doubles per vector, both a single edit and
a deletion exceeded the history limit and produced unchanged sizes.

## Chunk sizes and shifted data

In a separate C scan of a million pseudorandom eight-byte values,
changing one every 8,192 values invalidated every 256 KiB and 64 KiB
chunk. At 4 KiB, 93.7% of the bytes still matched. Dropping the first
value gave no matches from the start at any of these sizes. Checking
from both ends recovered 100% in 0.18 ms.

An experimental rolling hash over eight words with boundaries at nine
zero low bits, 1 to 16 KiB chunks and a 16,384-slot direct index
recovered 96.5% of that deletion in 1.78 ms including indexing and
exact comparisons. It also recovered 96.3% after two separated deletions
near the tenth and ninetieth percentiles. The two-offset scan only
matched 20% there, below the trial threshold. The extra indexing and
search cost may be worth revisiting for workloads with many shifts.
