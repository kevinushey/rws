# Grouping and predicting column values

Compact mode tries all four methods by default, along with
[alignment and numeric prediction](prediction.md). Set a switch to
`0` to disable that method in compact mode. This example adds the
full column searches to the balanced defaults. Balanced mode samples
linear and derived relationships on blocks of at least 8,192 values.
It skips grouping and mixed radix unless explicitly enabled.

```r
Sys.setenv(RWS_GROUP = "1", RWS_LINEAR = "1", RWS_RADIX = "1", RWS_DERIVED = "1")
rws::rws_save("workspace.rws", compress = TRUE)
Sys.unsetenv(c("RWS_GROUP", "RWS_LINEAR", "RWS_RADIX", "RWS_DERIVED"))
```

Only a smaller block, counting headers, can replace the current winner.
The writer still compares that result with any proposed subdivision. If a
grouping, linear or mixed-radix block wins, the file sets bit 13 of the
version. Derived blocks set bit 14. Older readers reject unsupported
versions before restoring bindings. Reading needs no switches. Set
`RWS_DERIVED=0` to share files with readers that support only the first
three methods.

## What the writer tries

* **Stable grouping** (`RWS_GROUP`) sorts values by one or two earlier
  columns with the same number of rows. Rows with equal keys keep their
  relative order. The writer samples up to 512 values and ranks orders by
  the widths of successive differences. It tries the best single key and
  a pair if the sample improves on the single key. It skips orders that
  do not improve on the original sample. It compresses the grouped bytes
  and, when possible, the differences between grouped values. The reader
  repeats the sort and puts each value back in its original position.
  The permutation takes no space in the file. For example, grouping
  destination codes by carrier and flight number can expose long runs.
* **Linear prediction** (`RWS_LINEAR`) samples earlier columns, picks the
  strongest correlation with a usable slope, and tries the next fit if
  a double residual would use the reserved exception code. The slope
  travels in the block as a signed integer in units of 1/65536. The reader
  multiplies the key by that integer, divides by 65536 with truncation
  toward zero, and adds the exact residual. This can help with measurements,
  such as the lengths and widths of diamonds. The writer also samples
  adjacent pairs. If a majority of the pairs with changing keys agree
  on a nonzero slope, it can try that slope even when the overall
  correlation is low. For example, subtracting 3,600 times the hour
  from an hourly timestamp can leave a constant for each day.
* **Mixed radix** (`RWS_RADIX`) tries mapping integers of the form
  `100 * q + r` to `60 * q + r`, with nonnegative `q` and `0 <= r < 60`.
  It tries both the recoded values and successive differences. For example,
  1359 and 1400 become consecutive integers. The method also tries the
  difference of the two most recent eligible integer columns after this
  mapping to predict another column, such as a delay. The writer skips
  a key if any value in the block cannot be recoded. A missing key
  contributes zero. A missing target stays missing. There is no date,
  time zone or midnight adjustment.
* **Derived columns** (`RWS_DERIVED`) use full-precision earlier numeric
  values. The writer samples 64 rows for a quotient or remainder with
  divisor 10, 60, 100 or 1,000. For example, two columns might hold the
  hour and minute of a third column given in HHMM. For negative keys
  division rounds down. Fractional keys, missing values and keys outside
  the range of nonmissing R integers predict zero for these two methods.
  The writer also tries `a * x + b`, fitting up to 16 consecutive groups
  per block. This can help with unit conversions and values normalized
  separately by group. A run of eight misses can start a new group.
  Boundaries and coefficients go in the block. The reader repeats the
  arithmetic with separate binary64 rounding after each operation.
  A build without suitable floating-point arithmetic skips these fits
  and refuses files that require them. All derived methods store the XOR
  of the predicted and actual bits, shuffled and compressed. Every miss
  is corrected, including negative zeros and individual NaN patterns.

Column names and classes play no part in the search. A block holds at most
65,536 integers or dictionary indices, or 32,768 doubles. Each block has
its own ordering and arithmetic state. For the first three methods, the
writer verifies decimal doubles by converting back and comparing all
eight bytes. Exceptional patterns
travel verbatim with the residuals. If more than one eighth of the block
needs exceptions, the writer drops the arithmetic trial.

## Costs and limits

By default the balanced writer keeps the four newest fixed-point keys
(up to 8 MiB) and up to 12 MiB of full-precision keys. Both histories
number keys newest first, just as the reader does. Short columns still
advance them even when their blocks are too small for a trial.
Enabling grouping or mixed radix expands the fixed-point history
but sampled linear prediction still checks only its four newest keys.

In the full search and on read the first three methods share up to 20 MiB of keys
and 512 KiB of sorting space. This is in addition to the separate history
used by `RWS_PREDICT` when enabled. The history keeps the first 524,288
rows of the last ten eligible literal payloads of at least 1,024 rows.
These are integer vectors, doubles and ordinary string dictionary indices.
All three can compress ordinary dictionary indices. A dictionary enters
the history after its first block and becomes available
once all retained rows are filled. Reusing a payload does not advance the
history. The stored keys follow the original row order.

Integer and dictionary keys retain their signed 32-bit values. Doubles in
[-2097152, 2097152) are multiplied by 1024 and truncated toward zero.
Other doubles contribute zero. Loss of key precision affects how well
prediction works. The residuals and stable tie order preserve the values.

Derived columns use up to 16 earlier literal integer and double vectors
with at least 1,024 rows. Older keys leave first. A source larger than
the whole budget contributes only its first 12 MiB in sampled mode or
its first 24 MiB in the full search and on read.
The writer tries the first promising key of the same length, newest first.
Dictionary indices and references do not advance this history. The reader
only keeps it when the file uses a derived block.

Grouping in particular costs time on both write and read. Compare file
sizes and timings on representative workspaces before using these switches.
See [compression diagnostics](diagnostics.md) for counts of winning trials.
