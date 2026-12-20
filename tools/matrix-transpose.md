# Reusing a matrix across a transpose

All three compressed modes can store `list(m, t(m))` for nearly the
cost of `m` alone. The two matrices keep their own storage, dimensions,
dimnames and other attributes. No method for `t()` runs during a save
or load. Set `RWS_TRANSPOSE=0` to skip this search. Disabling
[payload reuse](payloads.md) also disables transposes.

## Search and format

Use the existing payload history for integer and double matrices with
two ordinary integer dimensions of at least two each. This limits the
search to the last 256 eligible literals within 16 MiB. Each must
contain at least 16 KiB of elements. As with exact matches, skip contents of a `data.table`.

An equal payload wins first, including for a symmetric matrix. Otherwise
try earlier matrices with the same type and reversed dimensions, newest
first. Compare nine evenly spaced elements at their transposed positions,
then compare every byte of the first candidate that passes. A failed
comparison stops the search. Several sparse matrices can pass all nine
probes, so a more distant match can be missed. The writer and reader
both visit 32 by 32 tiles and need no temporary matrix.

Feature bit 33 marks streams containing a transposed reference. Its
length marker (the largest unsigned 64-bit integer minus seven) precedes
the slot byte and the row count of the result as a varint. Together
these take 12 to 15 bytes. The earlier payload supplies the element
count. The reader checks the slot, type and dimensions, then transposes
directly into the new vector. The attributes follow as usual. Neither
a transposed reference nor an ordinary payload reference adds a literal
to the payload history. Either is the next key of the
[column history](payloads.md#a-reference-as-a-column-key), in the order
of its own elements, for a reader of a file that sets bit 29.

An ordinary payload reference sets bit 5. Either type of reference can
require the extended window (bit 28).
With just transpose references, the reader can keep only the size and
slot of literals that cannot supply a transpose. Only integer and double
vectors with attributes need snapshots. This can still cost up to the
full history budget when there are many such vectors.

## Measurements

File writes and reads for [#277](https://github.com/kevinushey/rws/issues/277)
on R 4.6.1, macOS arm64, bundled Zstandard. Each pair compares
`529ee62` with the transpose search. Times in milliseconds are the
medians of nine interleaved measurements per build after two warm-ups.
Peak resident memory in MiB is the median of three separate fresh
R processes per operation, including R and the input or restored object.

| Matrix pair | Mode | Bytes | Save ms | Load ms | Save MiB | Load MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| rectangle | balanced | 2,824,339 / 1,412,170 | 2.44 / 1.68 | 0.97 / 0.73 | 70.4 / 71.1 | 71.0 / 71.2 |
| rectangle | compact | 2,824,339 / 1,412,170 | 10.89 / 5.25 | 1.00 / 0.73 | 82.1 / 75.4 | 70.0 / 72.6 |
| reverse | balanced | 2,824,339 / 1,412,252 | 2.48 / 1.63 | 1.01 / 0.70 | 72.0 / 71.3 | 70.3 / 71.1 |
| reverse | compact | 2,824,339 / 1,412,252 | 10.94 / 5.44 | 1.00 / 0.72 | 81.5 / 75.5 | 70.7 / 72.5 |
| square | balanced | 14,805,574 / 7,402,895 | 11.34 / 7.28 | 5.02 / 3.70 | 107.6 / 99.7 | 82.5 / 91.7 |
| square | compact | 14,805,574 / 7,402,895 | 47.06 / 25.23 | 4.95 / 3.69 | 130.9 / 112.1 | 84.0 / 91.7 |
| unrelated | balanced | 2,824,428 / 2,824,428 | 2.42 / 2.55 | 1.00 / 1.03 | 70.4 / 70.7 | 70.4 / 70.4 |
| unrelated | compact | 2,824,428 / 2,824,428 | 10.43 / 10.32 | 1.03 / 1.08 | 82.2 / 81.6 | 70.5 / 70.5 |
| near | balanced | 2,824,343 / 2,824,343 | 2.62 / 2.70 | 1.00 / 1.03 | 71.5 / 70.8 | 70.8 / 70.3 |
| near | compact | 2,824,343 / 2,824,343 | 11.08 / 11.34 | 1.04 / 1.05 | 81.8 / 81.5 | 70.2 / 70.6 |
| symmetric | balanced | 7,443,666 / 7,443,666 | 7.19 / 7.08 | 2.81 / 2.78 | 99.8 / 100.0 | 91.8 / 91.6 |
| symmetric | compact | 7,443,666 / 7,443,666 | 26.77 / 26.72 | 2.85 / 2.78 | 111.6 / 111.4 | 91.9 / 92.1 |
| integer | balanced | 786,547 / 393,312 | 0.97 / 0.82 | 0.17 / 0.25 | 70.0 / 70.0 | 69.1 / 70.7 |
| integer | compact | 786,547 / 393,312 | 11.17 / 6.02 | 0.18 / 0.26 | 78.8 / 74.1 | 69.5 / 70.1 |
| design | balanced | 539,538 / 167,882 | 16.66 / 10.98 | 3.97 / 1.44 | 107.4 / 99.7 | 96.8 / 89.1 |
| design | compact | 405,559 / 134,275 | 98.35 / 54.00 | 4.27 / 2.98 | 128.1 / 109.3 | 98.9 / 91.1 |
| late | balanced | 2,852,987 / 1,440,818 | 6.14 / 5.32 | 3.66 / 2.94 | 137.7 / 137.2 | 119.1 / 120.2 |
| late | compact | 2,852,987 / 1,440,818 | 30.51 / 24.66 | 3.83 / 3.01 | 183.9 / 178.1 | 118.9 / 120.4 |

A hit halved the random pairs and avoided compressing and decoding
the second matrix. The design matrix saved more because its transpose
cost more than the original. The integer example took about 0.08 ms
longer to read. The square pair added about 8 MiB of reader snapshots.
Small differences in timings and memory on the controls can be noise.

The late pair follows eight unrelated raw vectors of 6 MiB each.
The first prototype copied all eligible literals on read, raising
peak RSS to 132 MiB in balanced mode and 168 MiB in compact mode.
Skipping the raw snapshots brought both back to about 120 MiB.

The reader cannot yet see a vector's dimensions when the payload
arrives. Replacing each raw vector in that example with a 6 MiB double
vector containing its sequence number and a `unit = "ms"` attribute
raised the reader's peak RSS from 119 to 132 MiB in balanced mode and
from 118 to 168 MiB in compact mode. The extra copies took about 0.45 ms
per read in a separate 13-round run. The file still shrank by 1.35 MiB.

To compare sizes in one build, create the pairs below, set
`RWS_TRANSPOSE=0`, then unset it. Use `rws_write()` and `rws_read()`
for each pair and check `identical()` on the result.

```r
set.seed(7)
m <- matrix(rnorm(2e5), nrow = 1000)
mt <- t(m)
rectangle <- list(m, mt)
reverse <- list(mt, m)
near <- list(m, replace(mt, length(mt) - 3L, 0))
unrelated <- list(m, matrix(rnorm(length(m)), ncol = nrow(m)))
s <- matrix(rnorm(1024L^2), nrow = 1024L)
square <- list(s, t(s))
sym <- s + t(s)
symmetric <- list(sym, t(sym))
int <- matrix(sample.int(4096L, 262144L, replace = TRUE), nrow = 512L)
integer_pair <- list(int, t(int))
prefix <- lapply(1:8, function(i) {
  b <- raw(6L * 1024L * 1024L)
  b[seq(1, length(b), by = 4096)] <- as.raw(i)
  b[length(b)] <- as.raw(i + 20L)
  b
})
late <- c(prefix, rectangle)

d <- as.data.frame(nycflights13::flights)
d <- head(d[complete.cases(d[c("dep_delay", "arr_delay", "distance", "hour", "carrier")]), ], 50000)
x <- model.matrix(~ dep_delay + distance + hour + carrier, d)
design <- list(x, t(x))
```
