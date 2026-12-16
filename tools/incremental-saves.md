# Reusing compressed data on the next save

Can a session with a large unchanged data set save faster by copying
compressed blocks from its previous workspace? The next file must still
load on its own, including on a remote worker that has never seen the
previous file.

## What the archive experiment established

[Issue #281](https://github.com/kevinushey/rws/issues/281) and
[PR #300](https://github.com/kevinushey/rws/pull/300) explored retaining
several versions. The [prototype and reproduction instructions](https://github.com/kevinushey/rws/tree/e3eb7667b9c0a7b54d070c06658767394d76775c/tools/snapshots)
split completed compact files into 4–64 KiB pieces. A SQLite index found
candidates, a byte comparison verified each match, and an ordered list of
pieces reconstructed each version. Every save still compressed the entire
workspace.

On R 4.6.1, macOS arm64, rws `7976eae`, ten versions of 25,000 flights
with a different fitted model each time took 2,031,335 bytes as separate
files, 942,080 with a full base every five saves and 688,128 with shared
pieces. Ten complete rewrites of random data grew by 4.3% with sharing.

A larger run used the [flight analysis](benchmark.Rmd) plus a new fit
on 5,000 sampled training rows at each save. Sizes include the archive
index and manifests.

| Versions kept | Standalone files | Shared pieces | Space saved |
| --- | ---: | ---: | ---: |
| All ten | 278,418,221 bytes | 31,571,968 bytes | 88.7% |
| Versions 3, 8 and 10 | 83,526,132 bytes | 29,880,320 bytes | 64.2% |
| Latest only, pruning on every save | 27,840,945 bytes | 29,298,688 bytes | −5.2% |

For session suspension, compare against replacing **one** file. Keeping
only the latest version added 48 ms per update and 25 ms per restore in
the larger run. A standalone export reproduced the original bytes, so a
one-off remote job saved nothing on upload. Reusing data already at the
destination would require a separate cache and transfer protocol.

## Next experiment

1. Start with large ordinary integer and double vectors. Measure how much
   save time goes into compressing unchanged, independently decodable
   blocks. Use that as an upper bound before building a persistent index.
2. Try a bounded index from the preceding save, mapping type, length and
   fingerprint to a file offset and encoded length. Charge for creating
   and reading the index. Decode candidate blocks into bounded scratch
   space and compare the original bytes before reuse. Addresses can stay
   the same across mutations. Follow the [payload rules](payloads.md)
   around callbacks and mutable columns.
3. Rebuild bindings, attributes, object IDs and references on every save.
   Copy only compatible blocks, account for their required feature bits
   and update writer history as usual. Skip blocks that depend on prior
   bytes, prediction history or other objects. Fall back to ordinary
   compression on a miss or an unusable previous file.
4. Write to a temporary file and preserve the existing replacement
   semantics, even when the previous file is the destination. Interrupt
   a save and verify the previous workspace still loads. After success,
   remove the previous file and index and load the new file in a fresh
   process with the stock reader. Check exact bits, aliases and equal
   but independent vectors.

Compare fast, balanced and compact against ordinary saves with warm and
cold caches. Include the first save, unchanged data, a refit, isolated
edits, added or removed bindings and full rewrites. Record save and load
time separately, peak memory, bytes read and written, index space and
final file size. Include lookup, verification and copying in the timer.
Pursue reuse only if it shortens practical saves after those costs,
without making fresh restores depend on the cache.
