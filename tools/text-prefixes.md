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
The reader retains up to 2 MiB of
unfiltered blocks of at least 4 KiB, including any raw
payloads it cannot distinguish from text. A shorter unfiltered block
empties what it retains. A block with a filter changes nothing. A block with codec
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
it. A reader does the same, or it would have fewer bytes than a prefix
names.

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

## One set of tables for all blocks

At first each trial gave Zstandard the prefix as a raw dictionary, which
it loads into empty match tables. A block of 256 KiB came with up to 2 MiB
to load, so all text was indexed eight times over. In a profile of a
million random strings that took more than half of the save.

The writer now keeps its text in one buffer of 4 MiB, which it moves down
when it is full, and one Zstandard context whose tables outlast a block
(`rws_zstd_match()`). Each byte is indexed once. A frame still starts with
fresh entropy tables and offsets and names the length of its prefix, so
the format is the same and an older reader reads it. The writer puts the
limit that the reader has on every block: nothing before the prefix can
match, even where the tables still name it.

The tables of level 6 have room for 2^19 positions, and text from far back
can be gone from them before it is out of the window. Tables that were filled
for every block had 2^20 past 1 MiB of text. Those that last have 2^21, and
the writer looks at 16 places for each match where level 6 looks at eight. Of
12 blocks of random letters and digits that each repeated 32 KiB from an
earlier block, away from the start of a block, this many found it:

| Blocks back | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Tables for each block | 12 | 12 | 11 | 1 | 12 | 11 | 5 | 3 |
| Tables that last | 12 | 12 | 12 | 11 | 12 | 11 | 5 | 3 |
| Larger, with a deeper search | 12 | 12 | 12 | 11 | 12 | 12 | 12 | 12 |

The last step took shakespeare from 7,109,862 to 7,019,304 bytes and its save
from 196 to 216 ms, and github_events from 2,969,953 to 2,943,601 bytes and
from 119 to 129 ms. Passing over the other frames, below, had saved more time
than that in both.

A longer prefix was tried as well. One of 4 MiB took another 0.5% off
shakespeare and 1.1% off github_events, and one of 8 MiB 1.0% and 2.0%. It
would be a change to the format, and a reader would have to keep as much.

## Passing over blocks

Strings with nothing in common, such as random keys, lose every trial. In
a trace of single blocks, a prefix won none of random keys, digits or UUIDs,
56 of 57 in the shakespeare workspace and 55 of 55 in github_events. So
after a block that does better without a prefix, the writer passes over the
next seven. Each further loss in a row doubles the distance to the next
trial, up to 64 blocks. A trial that wins ends it.

These are blocks of the size of the one that lost. The writer first counted
blocks of any size, and a short one could then speak for 2 MiB: 16 kB of
other words in the middle of 1.5 MiB of prose cost the next four full blocks
their prefixes, and the file came out 24% larger. All text counts towards the
next trial, with the first block of a string, which has no prefix to try.

A block is tried all the same if its ordinary frame is more than a
sixteenth smaller or larger, for its size, than that of the block that
lost, since that is likely to be another kind of text. It is also tried if
it repeats something. The writer marks every 16th place of its text with
a hash of 16 bytes and looks for one in 64 parts of the block, which finds
a key of 32 digits or more that comes up again in a web address. The marks
take 512 KiB and are only made once a trial has lost.

A repeat that is short and rare can be missed for as long as blocks are
passed over: 4 KiB in one block of 256 KiB, say.

`RWS_TEXT_PREFIX=1` passes over the same blocks.

## Passing over the other frames

Where a prefix helps, it is the frames without one that come to nothing: the
ordinary one and, unless the prefix saves an eighth over that, one at level
6 by itself. In shakespeare and github_events the second was tried on 26
blocks that a prefix had helped with, and won one of them, by 181 bytes. So
after a block that a prefix wins, the writer starts with a prefix on the
next seven of its size. If the frame is no more than a sixteenth larger, for
its size, than the one that won, it tries no other frame. If it is, the block
is compared in full, as is the one after those seven.

The string planes and hexadecimal keys are tried all the same. They only run
on strings that look right for them, and can take less than a prefix that
does as well as the last. So can the records of a block of small objects.
Where one of these wins, the next block is compared in full.

## What it all saves

Random strings, one vector of each kind, in compact mode. Balanced mode
wrote the same bytes and is there for its time:

| Strings | Balanced | Compact before | Compact after | Bytes |
| --- | ---: | ---: | ---: | ---: |
| 1,000,000 of 20 letters and digits | 51 ms | 433 ms | 76 ms | 14,959,534 |
| 1,000,000 of 5 to 20 letters and digits | 43 ms | 211 ms | 63 ms | 10,517,955 |
| 1,000,000 of 12 digits | 67 ms | 387 ms | 99 ms | 5,198,169 |
| 300,000 of 32 hexadecimal digits | 20 ms | 222 ms | 38 ms | 4,840,640 |
| 300,000 UUIDs | 22 ms | 255 ms | 39 ms | 4,887,709 |

Five million strings of 20 letters and digits took `rws_save()` 2.41 s
before and 0.36 s after, with 0.29 s in balanced mode and 3.48 s for
`save.image()`.

Workspaces with text, in compact mode:

| Workspace | Save before | Save after | Bytes before | Bytes after |
| --- | ---: | ---: | ---: | ---: |
| shakespeare | 416 ms | 233 ms | 7,109,832 | 7,019,304 |
| github_events | 265 ms | 135 ms | 2,970,307 | 2,943,601 |
| health_records | 326 ms | 308 ms | 1,933,832 | 1,933,832 |
| email_network | 131 ms | 114 ms | 1,070,988 | 1,068,191 |
| bike_trips | 159 ms | 150 ms | 1,016,780 | 1,016,338 |
| hospital_events | 336 ms | 331 ms | 191,448 | 191,444 |
| baseball | 674 ms | 670 ms | 2,492,719 | 2,493,038 |

These are the fastest of five in-memory writes by `tools/compare-builds.R`,
with R 4.6.1 on Apple silicon, against 5cf116f8.

The files that `rws_save()` writes for all 29 workspaces went from
140,867,524 to 140,739,437 bytes, and the largest increase was that of
baseball, 313 bytes. What shares a block depends on the order of the objects,
so they were also written as lists in the order of their names: 151,936,623
bytes became 151,807,003, and baseball grew by 686. Balanced mode is not
affected.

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

The times in this section and the next are from before the writer kept its
tables. Measurements for [#202](https://github.com/kevinushey/rws/issues/202)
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

With the final writer, one million ordered identifiers took 219,300 bytes
and 319 ms to save, against 518,770 bytes and 114 ms with prefixes
disabled. Shuffled identifiers stayed at 3,565,534 bytes and writes
rose from 142 to 445 ms. A million uniform doubles took 4,137,555
bytes and about 28 ms either way.

The history costs a reader at most 4 MiB, twice what it keeps, so that
blocks that each use all of it do not each have it moved. The writer has
as much for it, a Zstandard context of its own and the marks. Median peak resident sizes in
MiB of three fresh R processes that write a file in compact mode, including
the R session and the object, before and after the writer kept its tables
and made them larger:

| Object | No write | Before | After |
| --- | ---: | ---: | ---: |
| Lines of Shakespeare | 90 | 104 | 113 |
| 100,000 random strings | 134 | 138 | 142 |
