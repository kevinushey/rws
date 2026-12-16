# Fixed-width strings

Balanced and compact compare one additional Zstandard frame when a
block consists mostly of new character vector entries of the same
encoded width. A new literal votes only if the vector has at least
1,024 elements and the literal fits entirely in this block. Its width
must be 2 through 64 bytes including the varint header. Different
widths cancel in pairs. If the remaining votes account for more than half a
block of at least 4 KiB, the writer tries that stride. The trial uses
existing scratch space. Fast mode skips it, as does
`RWS_STRING_PLANES=0`.

Version bit 24 announces codec 7. Its first byte is a stride from 2
through 64. One level 1 frame holds the bytes at offsets 0, stride,
2 × stride and so on, then those at 1, stride + 1 and so on through
the last plane. The last row can be incomplete. The reader undoes
the permutation before interpreting any items or retaining a text
prefix. Headers, encoding marks, missing values, references and even
unrelated metadata therefore need no special handling. A misjudged
stride can cost a trial. The ordinary encoding wins ties and remains
available for every block.

## Measurements

The examples in [#236](https://github.com/kevinushey/rws/issues/236)
on macOS arm64, R 4.6.1 and bundled Zstandard, with and without the
trial. Times are the minimum of five in-memory operations, in ms.

| Balanced | Bytes before | Bytes after | Write before / after | Read before / after |
| --- | ---: | ---: | ---: | ---: |
| Ordered ids | 99,951 | 10,914 | 5 / 6 | 12 / 11 |
| Shuffled ids | 673,282 | 474,602 | 9 / 11 | 24 / 24 |
| Sorted timestamps | 750,388 | 325,882 | 9 / 12 | 28 / 28 |
| Shuffled timestamps | 1,218,049 | 762,301 | 15 / 20 | 35 / 36 |
| Hex keys | 1,069,815 | 817,204 | 3 / 4 | 9 / 10 |
| Phone numbers | 2,020,469 | 1,323,160 | 12 / 16 | 16 / 16 |
| Repeated dates | 281,076 | 281,076 | 1 / 1 | <1 / <1 |

Compact reached the same sizes on the six high-cardinality examples.
The dictionary of dates, lines from R's NEWS and a 200-element vector
stayed the same size in each mode.
