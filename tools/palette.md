# Numeric palettes preserve distinct bit patterns

Compact mode tries this method by default. Set `RWS_PALETTE=0` to
disable it in compact mode or `RWS_PALETTE=1` to try it in balanced
mode. Only streams where the encoding wins use the extra feature bit.
Earlier readers reject those streams before loading any bindings.

Each block has at most 2,048 entries and a 16-bit count. A bounded hash
table looks up the exact four or eight bytes. Codes use the minimum bit
width required by the count. Compare the entire stored palette with the
usual compression winner. Highly skewed data can favor plain Zstandard.

## Larger dictionaries for doubles

Compact mode tries a compressed dictionary for blocks of 4,096 to
32,768 doubles with 2,049 to 16,384 distinct patterns. Set
`RWS_DOUBLE_DICTIONARY=0` to disable the trial in compact mode or
`RWS_DOUBLE_DICTIONARY=1` to enable it in balanced mode. Fast and
uncompressed modes always skip it. Only streams that use it set
feature bit 27.

The writer skips blocks with a packing plan and blocks already encoded
in at most 12 bits per element. It samples 1,024 evenly
spaced values and requires four exact matches in a small hash table.
Noise usually stops here. Otherwise the writer indexes all values by
their original bytes and gives up at the first value past the cap.
The dictionary is sorted by unsigned bit pattern with a radix sort.
Negative values sort in reverse, and NaNs and signed zeros stay
distinct. The sort, inverse permutation and byte shuffle reuse the
writer's existing packing buffers.

Method `0x52` holds the stored size, a 16-bit count, a Zstandard frame
of shuffled dictionary bytes and packed indices. Each index takes
12 to 14 bits. The index length follows from the decoded size and the
dictionary count, so the frame needs no separate length. The reader
checks the decoded frame length and every index. The dictionary fits
in the unused half of the reader's codes buffer. Diagnostics count
these blocks alongside palettes.

### Measurements

These measurements compare the balanced default with
`RWS_DOUBLE_DICTIONARY=1` on Apple silicon with R 4.6.1. They use
[in-memory examples from #240](https://github.com/kevinushey/rws/issues/240).
Times are minimum milliseconds per operation in three batches of five.
The ratios divide two independent samples of 300,000 integers from 1
to 80. Noise is 300,000 standard normal draws.

| Input | Before (bytes) | After (bytes) | Save (ms) | Load (ms) |
| --- | ---: | ---: | ---: | ---: |
| Group means | 1,326,195 | 783,666 | 5.8 → 8.0 | 1.6 → 0.2 |
| Taxed prices | 1,167,511 | 682,518 | 6.2 → 8.6 | 1.8 → 0.4 |
| Ratios | 950,464 | 658,816 | 6.4 → 9.4 | 1.8 → 0.4 |
| Residuals | 1,080,500 | 882,366 | 6.4 → 10.4 | 1.8 → 0.2 |
| Effects | 1,084,444 | 880,776 | 6.4 → 10.4 | 1.8 → 0.2 |
| Fitted values | 493,028 | 493,028 | 4.6 → 4.8 | 1.6 → 1.6 |
| Noise | 2,118,398 | 2,118,398 | 1.2 → 1.4 | 0.6 → 0.6 |

Compact mode reached the same sizes for the first five rows. Its
existing palette took 409,145 bytes for the fitted values. Allowing
the new method on that smaller dictionary took 399,121 bytes, a 2.5%
saving in compact mode. This implementation keeps the existing
encodings for blocks within the palette limit. Repeating a dictionary
in each block costs space compared with the whole-vector estimate in
the issue, especially for group means. It keeps decoding independent
across blocks and uses no extra vector history.

Balanced mode skips this trial by default because a few common values
can trigger expensive searches. In five vectors of 300,000 normal
draws with one sixth replaced by zeros, the trial added 5.8 ms to
the median save time and saved no bytes. In the flight workspace
from [the benchmark](benchmark.Rmd), it saved 401,802 bytes (1.1%)
at a cost of 37 ms for one save and one load, or 97 ms per MiB saved.
