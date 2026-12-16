# Ordered string references

Fast, balanced and compact modes look for small steps between
consecutive string ids after trying local dictionaries. A vector and
the global string table must each have at least 1,024 entries. The
writer samples one adjacent pair in each of 32 equal intervals. It
varies the offset deterministically to avoid repeatedly sampling the
same part of a periodic pattern. At least 24 pairs must be distinct
known strings whose ids differ by at most 256.

Shuffled ids, new strings and long runs normally keep the old encoding.
An unusual order outside the sample can still make the file larger.
Set `RWS_STRING_DELTAS=0` to disable the sample in all three modes.
Uncompressed writes always use ordinary references.

Feature bit 25 permits the length marker `UINT64_MAX - 3` on a character
vector, followed by the actual length. The low bit of each string header
still distinguishes references from literals. The remaining bits of a
reference hold the zigzag encoding of the step modulo 2^32 from the
previous id. The previous id starts at zero in each vector, advances on
references and literals, and stays put at a missing value. Ordinary
vectors in the same stream continue to use absolute ids.

For the 200,000 identifiers in issue #237, the extra bytes for a second
vector on R 4.6.1 with bundled Zstandard were

| Order | Fast and balanced before | Fast and balanced after | Compact before | Compact after |
| --- | ---: | ---: | ---: | ---: |
| Copy | 475,409 | 99 | 474,179 | 98 |
| Half, sorted | 252,161 | 36,187 | 250,784 | 35,629 |
| Reversed | 475,994 | 108 | 474,475 | 107 |
| Shuffled | 535,287 | 535,287 | 533,507 | 533,507 |
| Split into 20 interleaved groups | 532,604 | 259 | 530,821 | 248 |
| Shuffled except for the first pair in each interval | 535,122 | 535,122 | 533,353 | 533,353 |

The last case took 550,494 bytes in balanced mode when sampling
the first pair in every interval. With varied offsets all three modes
retain the ordinary encoding.

Taking the minimum of four fast writes per case, saving both vectors
took 8 to 11 ms before and 8 to 9 ms after. Reads took 15 to 19 ms
before and 13 to 17 ms after. The decoder bypasses the batched
absolute-id path for vectors carrying differences.
