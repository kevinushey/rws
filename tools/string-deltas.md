# Ordered string references

Balanced and compact modes look for small steps between consecutive
string ids after trying local dictionaries. A vector and the global
string table must each have at least 1,024 entries. At least 24 of 32
pairs sampled across the vector must be distinct known strings whose
ids differ by at most 256. Shuffled ids, new strings and long runs
normally keep the old encoding. This is a sample, so an unusual order
outside it can make the file larger. Set `RWS_STRING_DELTAS=0` to disable
this search. Fast mode skips it.

Version bit 25 permits the length marker `UINT64_MAX - 3` on a character
vector, followed by the actual length. The low bit of each string header
still distinguishes references from literals. The remaining bits of a
reference hold the zigzag encoding of the step modulo 2^32 from the
previous id. The previous id starts at zero in each vector, advances on
references and literals, and stays put at a missing value. Ordinary
vectors in the same stream continue to use absolute ids.

For the 200,000 identifiers in issue #237, the extra bytes for a second
vector on R 4.6.1 with bundled Zstandard were

| Order | Balanced before | Balanced after | Compact before | Compact after |
| --- | ---: | ---: | ---: | ---: |
| Copy | 475,409 | 99 | 474,179 | 98 |
| Half, sorted | 252,161 | 36,187 | 250,784 | 35,629 |
| Reversed | 475,994 | 108 | 474,475 | 107 |
| Shuffled | 535,287 | 535,287 | 533,507 | 533,507 |
| Split into 20 interleaved groups | 532,604 | 259 | 530,821 | 248 |

The minimum of four balanced writes of both vectors was 8 to 10 ms
before and 8 to 9 ms after. Reads took 13 to 21 ms before and 14 to
17 ms after. The decoder bypasses the batched absolute-id path for
vectors carrying differences.
