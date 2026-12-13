# Grouping and predicting column values

Compact mode tries all three methods by default, along with
[alignment and numeric prediction](prediction.md). Set a switch to
`0` to disable that method in compact mode. This example adds the
three column methods to the balanced defaults, which already sample
blocks for integer differences and byte alignment.

```r
Sys.setenv(RWS_GROUP = "1", RWS_LINEAR = "1", RWS_RADIX = "1")
rws::rws_save("workspace.rws", compress = TRUE)
Sys.unsetenv(c("RWS_GROUP", "RWS_LINEAR", "RWS_RADIX"))
```

Only a smaller block, counting headers, can replace the current winner.
The writer still compares that result with any proposed subdivision. If a
new method wins, the file sets bit 13 of the version and older readers
reject the file before restoring bindings. Reading needs no switches.
Leave all three off to share files with readers predating these methods.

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
  such as the lengths and widths of diamonds.
* **Mixed radix** (`RWS_RADIX`) tries mapping integers of the form
  `100 * q + r` to `60 * q + r`, with nonnegative `q` and `0 <= r < 60`.
  It tries both the recoded values and successive differences. For example,
  1359 and 1400 become consecutive integers. The method also tries the
  difference of the two most recent eligible integer columns after this
  mapping to predict another column, such as a delay. The writer skips
  a key if any value in the block cannot be recoded. A missing key
  contributes zero. A missing target stays missing. There is no date,
  time zone or midnight adjustment.

Column names and classes play no part in the search. A block holds at most
65,536 integers or dictionary indices, or 32,768 doubles. Each block has
its own ordering and arithmetic state. The writer verifies decimal doubles
by converting back and comparing all eight bytes. Exceptional patterns
travel verbatim with the residuals. If more than one eighth of the block
needs exceptions, the writer drops the arithmetic trial.

## Costs and limits

Each writer or reader using this extension can keep up to 20 MiB of keys
and 512 KiB of sorting space. This is in addition to the separate history
used by `RWS_PREDICT` when enabled. The history keeps the first 524,288
rows of the last ten eligible literal payloads of at least 1,024 rows.
These are integer vectors, doubles and ordinary string dictionary indices.
All three methods can compress ordinary dictionary indices. A dictionary
enters the history after its first block and becomes available
once all retained rows are filled. Reusing a payload does not advance the
history. The stored keys follow the original row order.

Integer and dictionary keys retain their signed 32-bit values. Doubles in
[-2097152, 2097152) are multiplied by 1024 and truncated toward zero.
Other doubles contribute zero. Loss of key precision affects how well
prediction works. The residuals and stable tie order preserve the values.

Grouping in particular costs time on both write and read. Compare file
sizes and timings on representative workspaces before using these switches.
See [compression diagnostics](diagnostics.md) for counts of winning trials.
