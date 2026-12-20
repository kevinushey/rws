# Subdivision is tried only where a split has something to gain

Balanced and compact modes can write a block of at least 65,536 bytes as
smaller blocks with their own ranges. Trying a split means encoding
smaller blocks again, so the writer first tries up to four samples of
2,048 bytes. It stops encoding the pieces as soon as their combined
size reaches the best size for the whole block.
If the whole block packs, one sample must pack into at least five
fewer bits per value. If ordinary packing fails, balanced mode needs
two promising samples and compact mode needs one.

Two more tests compare the samples with what the whole block came to.
A sample has to pack into fewer bits per element than the block's
smallest encoding takes on average, and that encoding has to take at
least a thirty-second of the block. Zeros among other values pack into
no bits wherever they are sampled, and compress into as little in the
whole block.

A scratch build of `0e3a8a1` logged every trial of fourteen workspaces
of `tools/workspaces.R` and of the test suite, with the size of every
smaller block. In 255 of the 582 balanced trials on the workspaces a
sample packed into no bits. Of the trials on blocks that were written:

| Trials from | Mode | Trials | Wins | Saved | Still tried | Encoding work left | Wins kept | Lost |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Workspaces | balanced | 582 | 13 | 39.7 kB | 64 | 13% | 2 | 4.1 kB |
| Workspaces | compact | 545 | 6 | 1.2 kB | 60 | 16% | 0 | 1.2 kB |
| Test suite | balanced | 651 | 68 | 1,201.7 kB | 113 | 23% | 61 | 4.8 kB |
| Test suite | compact | 121 | 26 | 213.8 kB | 40 | 57% | 26 | 0 kB |

The workspaces take 183 MB in balanced mode and 148 MB in compact mode.
No win that the tests give up saved more than 1,748 bytes.

The thirty-second costs most on a block just under it. A block of
doubles whose range changes every 4,096 elements, with two values to a
range, comes to 6,837 bytes whole and 4,168 split, and stays whole.
Written without its row dictionary, the QR matrix of
`tools/encodings.R` takes 430,421 bytes instead of 428,716: one of its
blocks came to a sixty-fifth of its size, and a split saved 42% of it.
No other case of `tools/encodings.R` changed size.

A sixteenth left 7% of the encoding work on the workspaces in balanced
mode, and their balanced saves took 11.2% less instead of 9.6%, with
digits at 23% less instead of 14%. It gave up two more blocks of that QR
matrix, 438,943 bytes in all, and lost no more on the workspaces.

Neither the packing plans of the smaller blocks nor a running total
told wins from losses. Wins on the workspaces came from what Zstandard
made of the smaller blocks, not from their packed sizes: requiring the
packed sizes to add up to less than the whole block's encoding kept none
of them. Giving up once the smaller blocks so far exceeded their share
of that encoding by a quarter spared a quarter of the encoding work and
lost under 1 kB, and tighter shares lost the largest wins.

`tools/compare-builds.R` alternated this writer with that of `0e3a8a1`
in one process on Apple silicon with R 4.6.1, nine runs per workspace
and each writer first in turn. Balanced saves of the fourteen workspaces
took 1,636 ms instead of 1,810, with diamonds at 199 ms instead of 285
and digits at 260 instead of 303, for 4,171 bytes more. Compact saves
took 6,701 ms instead of 6,900, for 1,277 bytes more. Every workspace
read back identical.
