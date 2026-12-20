# A bounded dictionary for text and code

Compact mode compares an independent block with a level 6 Zstandard
frame using a suffix of the preceding text or mixed blocks. It keeps
the smaller complete block, including the four bytes naming the prefix
length. Like the independent [level 6 trial](text-compression.md), this
requires at least 4 KiB of text or metadata. Atomic vector payloads
can occupy at most a quarter of the block. Another block without a
filter ends the writer's run. A block with a filter, such as packed
numbers or the index of a string dictionary, is left out of the run,
which goes on after it: see [below](#blocks-with-a-filter). Set
`RWS_TEXT_PREFIX=0` to disable the prefix trial or `RWS_TEXT_PREFIX=1`
to try it in balanced mode.

Feature bit 9 announces that at least one block needs a prefix.
Readers that do not recognize that bit reject the file at the header.
Some earlier development builds used bit 9 for palettes. They reject
the new content byte instead. The reader retains up to 2 MiB of
unfiltered blocks of at least 4 KiB, including any raw
payloads it cannot distinguish from text. A shorter unfiltered block
empties what it retains. A block with a filter does too, unless the
file sets feature bit 10, and then changes nothing. A block with codec
3 chooses the exact suffix it needs. The prefix must already be
available. The reader copies bytes before its caller can reuse or
modify them.

## Blocks with a filter

At first every block that was not text ended the run, with a filter or
without. Text is rarely next to text, though. A table has numeric
columns between its character columns, and the index of a string
dictionary is itself a block of packed integers, so a column that took
a dictionary cut the text after it off from the text before it.

The github_events workspace of `tools/workspaces.R` showed what that
costs ([#432](https://github.com/kevinushey/rws/issues/432)). Its table
of commits has the columns `repo`, `sha`, `author` and `message`, and
the list of push events written after it holds the address of each
commit, which ends in its `sha`. In compact mode `author` takes a
[large dictionary](large-dictionaries.md), which saved 2.1 kB on the
table and made the push events 64.7 kB larger, since their blocks no
longer found the `sha` column. With large dictionaries off the workspace was
60.7 kB (2.0%) smaller.

So a block with a filter is now left out of the run instead of ending
it. A reader has to do the same to have the bytes that a prefix names,
and one that ends its run there would have fewer. Feature bit 10 tells
it to, and is set only by a file with a frame whose prefix reaches back
past such a block. Bit 10 requires bit 9.

In compact mode this changes 9 of the 28 workspaces, and none grows:

| Workspace | Before | After | Saved |
| --- | ---: | ---: | ---: |
| github_events | 3,039,425 | 2,959,985 | 79,440 B (2.6%) |
| microarray | 19,015,205 | 18,987,430 | 27,775 B (0.1%) |
| health_records | 2,501,201 | 2,498,405 | 2,796 B (0.1%) |
| baseball | 5,951,178 | 5,948,974 | 2,204 B |
| shakespeare | 7,115,932 | 7,114,147 | 1,785 B |
| bike_trips | 2,112,925 | 2,112,320 | 605 B |
| clinical_trial | 1,622,342 | 1,622,240 | 102 B |
| single_cell | 23,017,887 | 23,017,869 | 18 B |
| email_network | 1,106,768 | 1,106,754 | 14 B |

These are in-memory writes by `tools/compare-builds.R` at 1be1d1a, with
R 4.6.1 on Apple silicon. Each block of text that follows a filter now
has a prefix to try where it had none. The bike_trips save went from 172
to 183 ms (6.5%) and the shakespeare save from 522 to 547 ms (4.6%), each
the fastest of five. Two copies of one build differed by up to 2.9% on a
save and 8.7% on a load in the same run, and no other save and no load
was slower by more than that. Balanced mode tries no prefix and wrote
the same bytes. With the change, large dictionaries make github_events
10.4 kB smaller instead of 60.7 kB larger.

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
