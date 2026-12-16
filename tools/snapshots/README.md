# Keeping several workspace snapshots

**Keep ordinary session saves self-contained. Only consider shared
chunks for users who retain several versions.** For [#281](https://github.com/kevinushey/rws/issues/281),
ten compact workspaces with the same 25,000 flights and ten different fits
occupied 688,128 bytes together, down from 2,031,335. The extra work to
archive and restore them came to 14 ms per MiB saved. With ten fresh random
vectors the archive grew by 4.3% and pruning took 26 ms.

## One session or one remote job

When the next session only needs the latest workspace, compare against
**one** file. The `latest` trial adds each completed file to the shared
store, prunes all older manifests immediately and exports the current
version once. It checks each export against its standalone input. Here
are final sizes and median additional times from a separate seven-round
run, including pruning on each update.

| History | Latest file, bytes | Store, bytes | Extra update, ms | Extra restore, ms |
| --- | ---: | ---: | ---: | ---: |
| Same vector | 706,231 | 745,472 | 1.87 | 0.73 |
| One edit | 706,224 | 753,664 | 2.57 | 0.71 |
| Rewrites | 706,290 | 757,760 | 8.08 | 0.79 |
| Flights | 203,207 | 245,760 | 1.64 | 0.32 |
| Million doubles | 7,060,155 | 7,327,744 | 10.79 | 5.63 |

The extra index and database pages made each case larger. A standalone
export for a remote machine is byte-identical to the original file, so
it saves no transfer time. Sending only new pieces would require a cache
at the destination and a protocol to agree on which pieces it holds.

## Where reuse happens

Every save starts a fresh writer in `src/rws-api.c`. Sharing and
[partial copies](../vector-chunks.md) end at the file boundary. The
100,000 normals in the issue take 7,062,380 bytes over ten compact object
serializations on `7976eae`. With actual workspace bindings the ten
files take 7,062,310 bytes. Only one byte changes between the first two.

This experiment keeps the complete output of `rws_save()` in pieces.
A version is an ordered list of piece IDs and a SHA-256 checksum.
The original byte stream carries all binding and object IDs. There is
no need to identify equal R objects, force promises or reconstruct
sharing separately. The cost is that **every save still compresses the
entire workspace**. A change that disrupts compression can also disrupt
reuse downstream.

Both stores split at the first zero byte followed by a byte in 0–3
after skipping 4 KiB, or cut at 64 KiB. This lets matches resume
after insertions. CRC32 narrows the search. SQLite compares the entire
BLOB for equality before reusing an ID.

* **Delta** stores a full base on saves 1, 6, 11 and so on. Each of
  the next four saves can refer only to that base or store literals.
* **Chunks** indexes all retained pieces. Each manifest refers directly
  to the pieces it needs, even when their original version is gone.

## Storage and cost

Ten workspaces per row, including manifests, database pages, indexes and
both full bases for delta. Positive percentages are savings. The last two
columns charge for ten archives and one restore of each version, including
creating the database. Divide that added time by the difference in MiB
from keeping ten separate files. Pruning is a separate operation below.

| History | Files, bytes | Delta, bytes | Chunks, bytes | Chunks saved | Delta ms/MiB | Chunks ms/MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Same vector, changing counter | 7,062,310 | 1,462,272 | 745,472 | 89.4% | 4.55 | 3.87 |
| Edit one value | 7,062,241 | 2,322,432 | 1,224,704 | 82.7% | 6.02 | 4.47 |
| Add and remove a binding | 7,063,180 | 1,658,880 | 794,624 | 88.7% | 4.77 | 3.92 |
| All new values | 7,062,647 | 7,356,416 | 7,364,608 | −4.3% | — | — |
| Flights and changing fit | 2,031,335 | 942,080 | 688,128 | 66.1% | 16.30 | 13.98 |
| Aliases and independent copy | 7,062,680 | 1,462,272 | 745,472 | 89.4% | 4.98 | 3.87 |
| Same million doubles | 70,601,550 | 14,667,776 | 7,368,704 | 89.6% | 3.27 | 2.62 |

The fits predict arrival delay from departure delay and flight time on a
new sample of 1,000 rows at each save. Other cases use 100,000 normal
doubles unless specified. All include an iteration number.

### Latency and memory

Each cell gives the independent files, delta, then chunks. For save and
load, **add** the store time to the file time. For instance, an updated
flight analysis took 13.67 ms to save plus 1.09 ms to archive in the chunk
store. Restoring took 0.34 ms to export a standalone file and 1.46 ms to
load it. Store times include file I/O and checksum work.

| History | First save, ms | Later save, ms | Random load, ms | Process peak, MiB |
| --- | ---: | ---: | ---: | ---: |
| Same vector | 2.64 / 5.60 / 4.97 | 2.64 / 1.36 / 1.29 | 0.30 / 0.66 / 0.65 | 93 / 32 / 32 |
| One edit | 2.92 / 5.49 / 5.25 | 2.50 / 1.54 / 1.38 | 0.30 / 0.75 / 0.75 | 99 / 33 / 32 |
| Add and remove | 2.90 / 5.10 / 5.13 | 2.47 / 1.38 / 1.28 | 0.34 / 0.68 / 0.66 | 93 / 33 / 32 |
| Rewrites | 2.81 / 5.83 / 5.07 | 2.50 / 2.55 / 2.61 | 0.31 / 0.72 / 0.74 | 101 / 34 / 34 |
| Flights | 14.05 / 4.37 / 4.05 | 13.67 / 1.04 / 1.09 | 1.46 / 0.32 / 0.34 | 267 / 32 / 31 |
| Aliases | 2.83 / 5.73 / 5.33 | 2.70 / 1.51 / 1.31 | 0.40 / 0.68 / 0.67 | 110 / 33 / 32 |
| Million doubles | 20.67 / 22.72 / 21.35 | 20.77 / 10.80 / 9.51 | 2.65 / 5.26 / 5.19 | 144 / 33 / 33 |

Each peak is a fresh process high-water mark for a whole history.
R includes input generation, all ten versions and validation. Each Python
worker includes the interpreter, SQLite cache and pruning. These processes
ran separately. The prototype reads up to 64 KiB at a time but needs
temporary space for a standalone file and SQLite's transaction journal.

### Recovery and retention

One transaction writes the pieces and manifest. The tests abort a save
after inserting the first part, reopen the database and check all earlier
versions. They also force hash collisions and remove a part to check the
export checksum. Load only completed exports from a trusted store.

Pruning removes discarded manifests and then all unreferenced pieces
in one transaction with full auto-vacuum. Keeping versions 3, 8 and 10
discards both base manifests. All three versions must still export
byte for byte. Prune times include reclaiming database pages.

| History | Three files, bytes | Delta, bytes | Chunks, bytes | Prune ms, delta / chunks |
| --- | ---: | ---: | ---: | ---: |
| Same vector | 2,118,693 | 1,462,272 | 745,472 | 0.55 / 0.47 |
| One edit | 2,118,668 | 1,585,152 | 884,736 | 4.75 / 2.23 |
| Add and remove | 2,118,867 | 1,462,272 | 794,624 | 1.54 / 0.51 |
| Rewrites | 2,118,673 | 2,224,128 | 2,224,128 | 24.64 / 25.86 |
| Flights | 609,692 | 532,480 | 360,448 | 2.76 / 2.24 |
| Aliases | 2,118,804 | 1,462,272 | 745,472 | 0.60 / 0.50 |
| Million doubles | 21,180,465 | 14,647,296 | 7,348,224 | 1.40 / 1.15 |

Short retention changes the decision. After that prune the flight history
saves only 249,244 bytes. Charging all ten saves, ten restores and the
prune against **just the retained difference** exceeds a 20 ms/MiB budget.
The strongest case is frequent checkpoints with substantial common data
that users actually keep. Before shipping a separate tool, measure long
histories and cold caches, plan backup and recovery from damaged shared
pieces, and test concurrent access and process or power failure. This
single-writer experiment simulates an aborted transaction only.

## Reproduce

Run from the repository root on macOS or Linux with Python 3.9+ and
SQLite. The scripts use temporary files. Install rws from `7976eae`
in a separate library and set `R_LIBS` to that directory. Use the
default compression settings, nycflights13 and lobstr.

```sh
python3 -B tools/snapshots/test.py
python3 -B tools/snapshots/bench.py > histories.csv
```

Measurements used R 4.6.1 on macOS arm64, nycflights13 1.0.2,
lobstr 1.2.2, Python 3.15.3 and SQLite 3.55.0. Tables give medians
of seven histories. Within each, later saves and shuffled restores are
means over nine and ten operations respectively. In the CSV the three
store rows give additional time. Compare `latest` with `latest_file_bytes`.
For `latest` the update time includes pruning and restores are sequential.
The other two stores use shuffled restores. The ratio uses each round's
`initial_ms + 9 * update_ms + 10 * restore_ms` before taking the median.
Store runs use the same files in randomized scheme order.
R checks bindings, values, a locked alias, separate copies and a
self-reference. Every export is compared with the complete original
file outside the timer. Worker startup, opening the database for reads,
validation, temporary file removal and independent file deletion are
excluded. Sizes count logical file lengths after commit.
