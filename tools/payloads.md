# Repeated atomic data

Compact mode checks for repeated data by default. Set
`RWS_DEDUP_PAYLOADS=0` to disable this in compact mode or
`RWS_DEDUP_PAYLOADS=1` to try it in balanced mode.
The last 16 literal atomic payloads of 16 KiB through 1 MiB are cached
in stream order, up to 16 MiB per reader or writer. A writer hashes
their contents and confirms matching type, byte length and every byte.
The reader copies the earlier bytes into a new object. Attributes and
ordinary references still follow the object graph.

Only a stream that actually uses a payload reference requires a new
reader. Near-copies and data outside the window receive no benefit.
Hashing and copying can slow workloads dominated by distinct data.
