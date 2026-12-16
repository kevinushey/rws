# Repeated atomic data

Balanced mode samples vectors for repeated data. Compact mode uses the
full search. Set `RWS_DEDUP_PAYLOADS=0` to disable either search or
`RWS_DEDUP_PAYLOADS=1` to use the full search in balanced mode. Fast
and uncompressed writes skip both searches.

The writer and reader advance through 16 slots in stream order. Each
literal logical, integer, double, complex or raw payload of 16 KiB
through 1 MiB takes the next slot before its attributes. References
leave the slots alone. Changing the size limits or the slot count
would change how an existing reader interprets a slot number.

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
advances the ring. An extracted column has no reliable marker of
its origin. Before inspecting ALTREP metadata such as a class or
namespace spec, calling a wrapper, invoking R's serializer or checking
for interrupts, the sampled search copies any candidates it still
borrows. Each is copied at most once, so another callback costs no
more copies until a new literal enters the ring. As in the full
search, these snapshots occupy at most 16 MiB.

Even with `RWS_DEDUP_PAYLOADS=0`, balanced and compact modes finish
copying borrowed blocks before callbacks can change their source
vectors. Interrupt checks wait until the current atomic vector and
its prediction history are complete. This can delay an interrupt
while a large vector is being written.

Both searches require byte-for-byte equality before emitting a
reference. Only a stream that uses a reference sets the payload flag.
The reader then caches up to 16 MiB of payloads and copies the earlier
bytes into a new vector on a hit. Attributes and ordinary references
still follow the object graph.
