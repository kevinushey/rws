# Small records

The experiment in [#206](https://github.com/kevinushey/rws/issues/206)
compared two ways of gathering the numbers in a list of small records.

## Bounded side streams

Balanced and compact modes compare eligible mixed blocks with a second layout.
Within that block, the writer gathers logical, integer and double payloads
shorter than 4 KiB into separate streams. Single integers have a fourth
stream because a sequence of ids often spans a much wider range than the
other integer fields. Each stream can use packing or shuffling. The
remaining bytes, including names, attributes, tags and references, stay
in order. A map describes how to put the payloads back between them.

The first 16 short payloads in a block stay in place, avoiding an
allocation for small lists. The trial needs at least 4 KiB of eligible
data after that and roughly one payload per 96 bytes. A sparser trial
nearly doubled save time on the model list below without saving space.
The writer compares sizes including the map and all headers. Only a
winning block sets feature bit 21. Older readers reject such a stream
before loading any bindings.

The reader restores the original bytes of one block before it reads
items. The object table and the order of object creation stay unchanged.
The extra working space is bounded by three 256 KiB buffers plus counters
for the writer and two buffers of that size for the reader.

In balanced mode, if the eligible payloads are all doubles or all
nonscalar integer vectors, the writer checks the first 32 values
across payloads before gathering the block. It tries the layout only
if those values pack into at most 24 bits each. This avoids a second
compression pass on many lists of random numbers. A noisy prefix can
hide savings later in a block. Scalar integer ids, logicals and mixed
streams skip this extra check.

Set `RWS_RECORDS=0` to disable the trial or `RWS_RECORDS=1` to bypass
the sample in balanced mode. Compact mode skips the sample and fast
mode skips the trial. In [the diagnostic writer](diagnostics.md),
`record_blocks` and `record_bytes` count the outer block once, including
its header.

## Full columns

A separate C prototype recognized lists of plain named records with the
same field names, types and lengths. It stored the names and lengths
once, concatenated each field into one column, including string fields,
and encoded those columns with compact mode. A table of earlier slots
kept repeated records and field vectors shared. The inverse rebuilt the
records and their separate names vectors. The checks covered equal
values and pointer identity for a repeated row and a repeated field.

This prototype handled a complete list in isolation. Integrating it
would also require preserving references from outside the list and
falling back for records with additional attributes, ALTREP fields
or irregular shapes. It saved the most on the records with names and
tags, at the cost of a pass to check the shape, working space that grew
with the list and a second way of constructing objects. The bounded
layout works on irregular lists too.

## Measurements

R 4.6.1 on Apple Silicon. Each cell gives bytes and then save/load
milliseconds, the best of seven runs per operation in one process.
The full-column times include gathering and reconstruction. The two
block layouts were measured with the same build and input, switching
`RWS_RECORDS` off and on. Reference counts can affect sizes slightly.

| Input | Ordinary compact | Side streams | Full columns |
| --- | ---: | ---: | ---: |
| 50,000 decimal records | 1,917,542 · 27.2/16.4 | 835,165 · 33.2/14.2 | 678,372 · 48.6/12.3 |
| 50,000 integer records with flags | 863,171 · 14.0/8.8 | 374,046 · 17.1/8.0 | 366,366 · 24.8/6.7 |
| 50,000 records with eight uniform doubles | 2,586,764 · 15.1/12.0 | 1,703,787 · 20.6/10.4 | 1,683,779 · 30.6/8.7 |
| 10,000 irregular nested lists | 285,649 · 3.4/2.7 | 111,146 · 4.7/2.5 | ineligible |
| 500 lm fits on samples of mtcars | 607,980 · 2.7/1.8 | 607,980 · 2.6/1.7 | ineligible |
| 20 ggplot objects | 122,763 · 4.2/2.2 | 122,763 · 4.2/2.2 | ineligible |
| Data frame of 100,000 rows | 626,594 · 5.5/0.2 | 626,594 · 5.4/0.2 | ineligible |

On the decimal records, incremental peak R heap usage while saving
and loading was 1.9/36.0 MiB for ordinary compact, 0.9/36.0 MiB for
side streams and 11.0/43.6 MiB for full columns. These are changes in
the high-water marks from `gc(reset = TRUE)` and exclude native
buffers. The full-column prototype allocated its temporary index on
the R heap.

To repeat the size comparison for the two supported layouts in a
fresh R process, run

```r
library(rws)
set.seed(206)
records <- lapply(seq_len(5e4), function(i) list(
  id = i,
  name = paste0("record-", i),
  x = round(runif(8), 2),
  tags = sample(letters, 3),
  n = sample.int(100L, 5)
))
for (enabled in 0:1) {
  Sys.setenv(RWS_RECORDS = enabled)
  bytes <- rws_serialize(records, "compact")
  print(length(bytes))
  stopifnot(identical(rws_unserialize(bytes), records))
}
Sys.unsetenv("RWS_RECORDS")
```
