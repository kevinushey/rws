# Dictionaries of record layouts

Keep the current record layout. In [#279](https://github.com/kevinushey/rws/issues/279)
a dictionary saved 8.6% on flights converted to individual records, at
113 ms per MiB saved. The flights table itself and all 500 model fits
took the same space either way. Even the most favorable cost among the
four wins was 51.5 ms per MiB, above the 20 ms budget. A new reader
requirement and the extra work on losing inputs make that hard to justify.

## Measurements

These are complete compact streams including definitions, indices,
literal runs, the numeric map and all headers. Each row compares the
same patched build with the trial disabled and enabled. Save and load
times are medians in ms over nine rounds after warm-up. Each round
shuffles the order and checks both restored objects outside the timers.
The last column divides the median **paired** change in save plus load
time by MiB saved. It need not equal the difference of the separate
medians. Small timing differences on unchanged sizes are noisy.

| Input | Bytes off → on | Saved | Save ms | Load ms | Extra ms/MiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| 50,000 results from the issue | 822,324 → 822,324 | 0 | 22.31 → 24.20 | 11.98 → 11.98 | — |
| Alternating two classes and units | 822,587 → 822,587 | 0 | 25.21 → 27.28 | 14.15 → 14.01 | — |
| Random mix of 16 classes and units | 886,313 → 851,223 | 3.96% | 27.28 → 28.43 | 14.44 → 14.35 | 55.9 |
| 50,000 decimal records from #206 | 835,293 → 791,682 | 5.22% | 38.34 → 41.08 | 15.08 → 15.69 | 51.5 |
| 20,000 flight records | 249,984 → 228,509 | 8.59% | 18.87 → 19.98 | 9.67 → 10.05 | 113.4 |
| 26,115 weather records | 425,564 → 425,564 | 0 | 31.09 → 31.71 | 13.22 → 13.12 | — |
| 10,000 nested JSON records | 56,512 → 55,365 | 2.03% | 3.92 → 4.36 | 3.12 → 3.30 | 531.7 |
| 500 lm fits | 514,824 → 514,824 | 0 | 3.28 → 3.31 | 1.80 → 1.78 | — |
| 20,000 unique layouts | 96,791 → 96,791 | 0 | 5.11 → 5.34 | 3.56 → 3.46 | — |
| Full flights table | 2,241,794 → 2,241,794 | 0 | 426.68 → 423.04 | 35.65 → 35.33 | — |

Flight and weather records use selected fields from nycflights13 and
omit missing values so the shape can change from row to row. The last
row uses the original table with all columns. The JSON input is a
synthetic document parsed by jsonlite. The models fit samples of mtcars.

The [side streams from #206](../records.md) already give Zstandard a
regular sequence of tags and attributes when every row looks alike.
Moving attributes out by hand on the first input actually grew the
stream to 830,580 bytes. Turning off record gathering changed the
comparison to 921,714 versus 905,752 bytes. The earlier full-column
prototype reached 678,372 bytes on the decimal example, with 11 MiB of
temporary R heap during saving. That historical result required
reconstructing an isolated list of same-shaped records. Here the
dictionary still leaves strings in row order and can handle aliases
from outside the list.

The trial adds 448 KiB plus counters to the writer for up to 8,192
spans and one 256 KiB buffer. The reader stages the trial bytes in
the existing destination. Each direction uses a 2 KiB table on the
stack on 64-bit systems. The median incremental R heap peak on the
flight records changed from 0.3 to 0.2 MiB on save and 20.6 to 20.7 MiB
on load. The largest load in the table used 38.7 MiB both ways.
These figures sum the changes in the two R heap high-water marks
after `gc(reset = TRUE)`, rounded to 0.1 MiB per heap. They exclude
the native buffers above.

## What the trial can represent

Within a mixed block the writer marks short, attributed lists after
the usual first 16 numeric payloads. Offsets refer to the bytes left
after gathering those payloads. A definition keeps the list header,
the tag, count and remaining body size of each field, then the exact
attribute bytes including names, class, order, references and flags.
Only matching bytes can reuse a definition. Each occurrence emits a
one-byte slot and the varying field bodies. The first use of a slot
also emits the definition. A zero token introduces a literal run.

The writer checks up to four of 255 slots per lookup. The limits are
16 fields, a one-byte element count for each atomic field, 255 residual
bytes per field including its header, and 255 attribute bytes. Field
attributes, irregular fields, unresolved collisions and objects spanning
blocks fall back to literals. Inner records take precedence over
enclosing lists. A block still needs to qualify for numeric gathering.
We compare compressed lengths including the nested header and keep
the existing bytes on a tie. The reader expands the residual and
applies the unchanged numeric map before constructing any objects.
This keeps every object id and string reference in place.

## Reproduce

Run from the repository root. Measurements used R 4.6.1 on Apple
Silicon with bench 1.1.4, nycflights13 1.0.2, jsonlite 2.0.0 and
lobstr 1.2.2. The package build excludes this directory. Apply the
patch only to the temporary archive below. It uses the high bit of
the record stream mask privately, with no public feature assignment.
Use self-generated inputs and discard the temporary streams.

```sh
set -eu
root=$PWD/tools/layouts
scratch=$(mktemp -d)
mkdir "$scratch/src" "$scratch/lib"
git archive 7976eaeaa844825d8ba175e4385d33aa409f87aa | tar -xf - -C "$scratch/src"
(cd "$scratch/src" && patch -p1 < "$root/hooks.patch")
cp "$root/rws-layouts.c" "$scratch/src/src/"
R CMD INSTALL -l "$scratch/lib" "$scratch/src"
export R_LIBS="$scratch/lib"
cd "$scratch/src"
Rscript --vanilla "$root/test.R"
Rscript --vanilla "$root/bench.R" > "$scratch/timings.csv"
Rscript --vanilla "$root/summary.R" "$scratch/timings.csv"
(cd "$scratch/src/tests" && RWS_LAYOUTS=1 Rscript --vanilla run.R)
```

The focused test requires a smaller stream on a mixed fixture and
checks sharing across records and outside the list, equal but distinct
allocations, attribute order, signed zero, missing values, S4 and
object flags, and unchanged controls in other modes.

To repeat the manual attribute comparison, run in a fresh R process
with the temporary library on the search path.

```r
size <- function(x) length(rws::rws_serialize(x, "compact"))
set.seed(9)
records <- lapply(seq_len(50000), function(i) {
  structure(list(estimate = rnorm(1), stderr = runif(1), pvalue = runif(1)),
            class = "result", unit = "ms")
})
bare <- lapply(records, function(x) {
  attributes(x) <- NULL
  x
})
Sys.unsetenv(c("RWS_LAYOUTS", "RWS_RECORDS"))
print(c(full = size(records), once = size(list(attributes(records[[1]]), bare))))
Sys.setenv(RWS_RECORDS = 0)
print(c(full = size(records), once = size(list(attributes(records[[1]]), bare))))
Sys.unsetenv("RWS_RECORDS")
```
