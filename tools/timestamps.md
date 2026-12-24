# Timestamp strings

In the [bike trips workspace](workspaces.R), `started_at` and
`ended_at` are character vectors with many different labels but the
same calendar format. The independent seconds trial in
[#550](https://github.com/kevinushey/rws/issues/550) saved 31.33% of
the compact workspace and 27.40% of the balanced one. A hand-written
R transformation replaced those columns with integers and restored the
original strings after loading.

[CLP](https://www.usenix.org/system/files/osdi21-rodrigues.pdf#page=4)
stores timestamps as milliseconds and remembers their format. rws
recognizes one layout at second precision. The integer column can
participate in the same predictions as other integers, including
predicting a numeric time elsewhere in the table. Dates without a time
have [an encoding of their own](dates.md).

## When to try it

Let the dictionaries take repetitive labels first. For vectors of
1,024 to 1,048,576 elements, sample 32 positions. Require 24 new,
nonmissing strings. Then check every element, looking for exactly
`YYYY-MM-DD HH:MM:SS` in native ASCII or a missing value. A second
of 60, a nonexistent date or a time outside `1901-12-13 20:45:53`
through `2038-01-19 03:14:07` keeps the whole vector as strings.
The missing integer takes the remaining code.

The trial compresses the ordinary literals and references, including
string deltas and planes, and measures the integer blocks. An exact
hit in the payload history costs just its marker and slot.
Require more than half the entries to be distinct and leave 32 bytes
for framing. These are vector costs. Block boundaries, the text prefix
and predictions available to later columns can change the file cost.

Each nonmissing row gets a string ID, even on a repeat. That lets
the reader fill its string table in order without a second lookup
table. Later columns can refer to the first occurrence, which matters
when the workspace also contains a subset of the table.

## Measurements

R 4.6.1, bundled Zstandard, writer `8b591dd`. Compare the defaults
with `RWS_TIMESTAMPS=0` on the same build. Save and load the whole
workspace with `rws_save()` and `rws_load()` and compare every
binding, including attribute order and floating-point representations.

| Input | Mode | Off (bytes) | On (bytes) | Saved |
|:--|:--|--:|--:|--:|
| Bike trips | Balanced | 1,947,384 | 1,444,230 | 25.84% |
| Bike trips | Compact | 1,671,893 | 1,192,890 | 28.65% |
| Start times in trip order | Compact | 228,070 | 149,860 | 34.29% |
| Sorted start times | Compact | 126,399 | 50,736 | 59.86% |
| Eight start times repeated | Compact | 151 | 151 | 0% |
| Start times and their subset | Compact | 239,696 | 158,597 | 33.83% |

The last four rows use `rws_serialize()` with `trips$started_at`,
its sorted copy, its first eight values repeated to the original length
and a list of the original and `short$started_at`. Reading the 56,075
timestamps in trip order took 5.3 ms before and 4.5 ms after, including
string allocation. The sorted input took 8.3 and 8.7 ms. These are
the fastest of three batches of ten reads, with other work running.

The writer holds four bytes per literal row until close for numeric
histories, up to 4 MiB per vector. A payload reference releases its
temporary after writing. The parser reuses the writer's dictionary
table. The reader allocates the integer vector
and the character vector and can keep the integers in its existing
bounded numeric histories. In separate R processes, the sum of the
node and vector heap maxima from `gc()` over a save and load rose
from 74.2 to 75.1 MiB in balanced mode and 74.9 to 75.7 MiB in compact
mode. This excludes native allocation outside R's heap.

## Scorecard

The [codec scorecard](codec-scorecard.md) ran three rounds in both
modes across all 29 workspaces, with the switches under test restricted
to `RWS_TIMESTAMPS`. All round trips passed. The warmed global
environment gave slightly different file sizes from the separate
environment above. Only `bike_trips` changed, saving 503,156 bytes
in balanced mode and 479,005 in compact.

| Mode | Total saved | Extra ms/MiB | Save p95 | Load | Result |
|:--|--:|--:|--:|--:|:--|
| Balanced | 0.224% | -11.61 | 1.48% | -0.34% | Pass |
| Compact | 0.300% | -114.41 | 1.96% | -0.25% | Pass |

The save p95 for the default against itself was 1.50% in balanced
mode and 2.11% in compact. Treat small timing differences as noise.
