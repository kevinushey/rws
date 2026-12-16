# A bounded dictionary for text and code

Compact mode compares an independent block with a level 6 Zstandard
frame using a suffix of the preceding text or mixed blocks. It keeps
the smaller complete block, including the four bytes naming the prefix
length. Like the independent [level 6 trial](text-compression.md), this
requires at least 4 KiB of text or metadata. Atomic vector payloads
can occupy at most a quarter of the block. Other blocks end the writer's
run. Set `RWS_TEXT_PREFIX=0` to disable the prefix trial or
`RWS_TEXT_PREFIX=1` to try it in balanced mode.

Feature bit 17 announces that at least one block needs a prefix.
Older readers reject those files at the header. The reader retains up
to 2 MiB of consecutive unfiltered blocks of at least 4 KiB, including
any raw payloads it cannot distinguish from text. A block with codec 3
chooses the exact suffix it needs. The prefix must already be available.
The reader copies bytes before its caller can reuse or modify them.

## Mixed blocks after the record and text changes

On main at 6753fb1, record streams already won on 50,000 records with
decimal values, tags and counts. Trying a prefix on every mixed block
took 137 ms against 38 ms on main. Applying the level 6 limits to
prefixes took 36 ms. All three wrote 876,820 bytes.

The same limits preserved the reduction from 518,770 to 219,300 bytes
on a million ordered identifiers and from 1,913,571 to 1,721,007 bytes
on the tools namespace. Shuffled identifiers stayed at 3,565,862 bytes
and still cost 417 ms against 151 ms on main. These are medians of
five in-memory writes after warm-up on macOS arm64 with R 4.6.1.

## Choosing the window

Measurements for [#202](https://github.com/kevinushey/rws/issues/202)
used R 4.6.1 on Apple silicon and bundled Zstandard 1.6.0. The prototype
included independent level 6 trials on mixed buffers in every arm.
These sizes precede the four-byte length in each winning frame.
The table gives **file bytes / median write ms / median read ms** over
five writes and reads on a warm file cache.

| Workload | Independent | 256 KiB | 2 MiB |
| --- | ---: | ---: | ---: |
| Ordered identifiers | 518,770 / 106 / 129 | 263,600 / 164 / 137 | 218,526 / 287 / 143 |
| Shuffled identifiers | 3,565,534 / 135 / 145 | 3,565,534 / 251 / 143 | 3,565,534 / 383 / 123 |
| R NEWS lines | 590,000 / 19 / 3.8 | 555,940 / 34 / 4.2 | 547,505 / 39 / 4.2 |
| Deparsed functions | 1,006,350 / 35 / 8.7 | 940,339 / 63 / 9.6 | 921,330 / 82 / 9.5 |
| tools namespace | 1,913,571 / 222 / 38 | 1,806,006 / 307 / 37 | 1,724,550 / 389 / 40 |
| 50,000 records | 1,693,193 / 73 / 16 | 1,651,437 / 122 / 16 | 1,628,831 / 157 / 17 |
| Timestamp strings | 1,926,521 / 92 / 41 | 1,926,516 / 157 / 44 | 1,926,521 / 240 / 43 |
| Uniform doubles | 4,137,555 / 27 / 2.2 | 4,137,555 / 27 / 2.2 | 4,137,555 / 27 / 2.1 |

## Full-window search

The prototype retained 2 MiB but the default match table often lost
track of the earliest bytes. The final writer asks Zstandard for a
window large enough for the prefix plus the current block and uses
20 hash bits for histories longer than 1 MiB. A repeat exactly eight
blocks back in a stream of random letters then took 2,599 bytes
instead of 156,240. A repeat nine blocks back stayed independent.

On this branch, one million ordered identifiers took 219,300 bytes
and 319 ms to save, against 518,770 bytes and 114 ms with prefixes
disabled. Shuffled identifiers stayed at 3,565,534 bytes and writes
rose from 142 to 445 ms. A million uniform doubles took 4,137,555
bytes and about 28 ms either way.

The history itself costs at most 2 MiB per reader or writer. The
writer also needs space for Zstandard's match tables. Median peak
resident sizes in MiB across three fresh R processes, including the
R session and objects, with prefixes disabled and enabled on this branch.

| Object | In-memory serialization | File write | File read |
| --- | ---: | ---: | ---: |
| Ordered identifiers | 211 → 219 | 211 → 220 | 170 → 171 |
| tools namespace | 178 → 185 | 175 → 182 | 98 → 98 |
