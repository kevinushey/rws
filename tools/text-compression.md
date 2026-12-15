# Measuring text compression

Balanced mode compares level 5 with level 1 and stored bytes. Compact
mode makes the same comparison with level 6. Both consider blocks
containing at least 4 KiB of strings, native serialization streams or
metadata. Atomic vector payloads may occupy at most a quarter of the
block and do not count toward the 4 KiB minimum. A single integer can
therefore share a block with text without disabling the comparison.

The upper limit matters when [record streams](records.md) already
compress the numeric fields. With 50,000 records containing decimal
values, tags and counts, trying level 6 on the entire block increased
write time from 33 to 73 ms for the same 834,579 bytes. The quarter
limit brought that back to 33 ms. On the tools namespace as a list,
the same limit retained the full reduction from 2.26 to 1.91 MB at a
cost of 168 to 213 ms. These are medians of seven in-memory writes
after warm-up on macOS arm64 with R 4.6.1, compared with 4f52ff9.

Balanced mode skips the second pass on blocks with more than one new
string per 24 bytes. This avoids spending the extra time on long
columns of short identifiers. The count is approximate when a literal
crosses a block boundary. Set `RWS_TEXT_ZSTD=0` to disable the extra
trial or `RWS_TEXT_ZSTD=1` to try level 6 without the density limit.
Fast mode ignores the switch.

The extra frame uses existing scratch space, although the Zstandard
context can grow at level 6. Compare clean runs in separate processes.

## Comparing levels in balanced mode

For [#238](https://github.com/kevinushey/rws/issues/238), the prototype
wrote the tools namespace closures and one million shuffled ids with
the density limit disabled. Times are the minimum of five in-memory
writes on macOS arm64 with R 4.6.1 and bundled Zstandard. Peak RSS
includes R and the tools closures in a fresh process for each option.

| Passes | Tools bytes | Tools ms | Tools peak MiB | Shuffled bytes | Shuffled ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 2,348,925 | 154 | 220 | 3,490,985 | 57 |
| 4 | 2,017,447 | 177 | 223 | 3,715,203 | 92 |
| 1 and 4 | 2,017,447 | 194 | 220 | 3,490,985 | 112 |
| 5 | 1,944,189 | 184 | 221 | 3,686,780 | 102 |
| 1 and 5 | 1,944,189 | 199 | 219 | 3,490,985 | 122 |
| 1 and 6 | 1,851,144 | 222 | 219 | 3,490,985 | 143 |

The second pass at level 5 saved 73,258 more bytes on tools than the
one at level 4 for another 5 ms. Keeping the level 1 result available
prevented growth on shuffled identifiers. With the density limit the
shuffled write took 58 ms. Ordered ids also skipped the trial, giving
up a reduction from 496,051 to 424,718 bytes.

| Object | Level 1 bytes | Balanced bytes | Level 1 ms | Balanced ms |
| --- | ---: | ---: | ---: | ---: |
| tools closures | 2,348,925 | 1,944,189 | 154 | 206 |
| stats closures | 1,847,200 | 1,535,429 | 73 | 111 |
| utils closures | 1,017,118 | 844,311 | 42 | 63 |
| R NEWS | 109,834 | 96,801 | <1 | 3 |
| Eight sourced functions | 183,563 | 177,861 | 1 | 2 |
| A scatterplot of mtcars | 116,928 | 94,766 | 4 | 6 |
| 30 linear fits | 27,072 | 27,072 | <1 | <1 |
| Two numeric columns | 2,240,284 | 2,240,284 | 1 | 1 |

These measurements compare writers. The reader and format are unchanged.
