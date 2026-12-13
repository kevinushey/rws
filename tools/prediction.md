# Experiments for smaller workspace files

Use `compress = TRUE` or `compress = "compact"` and set either or both switches before
writing. Both experiments take extra time to save. Neither changes the
default settings or requires an option at read time.

```r
Sys.setenv(RWS_ALIGN = "1", RWS_PREDICT = "1")
rws::rws_save("workspace.rws", compress = TRUE)
Sys.unsetenv(c("RWS_ALIGN", "RWS_PREDICT"))
```

## Byte alignment

`RWS_ALIGN=1` gives Zstandard another chance to find repeated values.
For example, two identical six-bit codes may start at different positions
within a byte. Padding them to eight bits can make matches easier to find.

For doubles packed in 5–7 or 9–15 bits, try rounding up to 8 or 16 bits
when the current best block already beats straight packing. Keep the
smaller encoding including its header. This uses the existing format.

## Prediction

`RWS_PREDICT=1` tries four ways of predicting integer or double values.
Each block competes with the existing encodings, including byte alignment
if enabled. The writer compares the winning block with any smaller
subdivision before committing to a format. Files that use prediction set
bit 12 of the format version.
Older readers reject them before restoring any bindings. Leave the switch
unset when sharing files with those readers.

* **Adjacent values.** Store differences from the previous nonmissing
  value in the block. A common divisor can reduce the differences further.
* **Common stride.** Divide values by their greatest common divisor before
  compression. Hourly timestamps in seconds often share a factor of 3,600.
* **Column differences.** Try the difference between the two most recent
  equal-length key columns. For example, a delay might be close to an
  actual time minus a scheduled time. Store the residual for every row.
* **Keyed lookup.** Sample up to 1,024 rows of the first eligible
  nonconstant block. Try one to three earlier equal-length columns.
  Keep the tuple with the most exact hits if it predicts over a quarter
  of the sample. Within each block, use 16,384 slots to predict the last value seen
  in the same slot. Write the XOR of the actual and predicted bits. The
  first occurrence, exceptions and hash collisions all round-trip exactly.

The three arithmetic methods work on signed 32-bit whole numbers with
one reserved code. That code represents integer NA or one exact double
bit pattern, such as NA, negative zero or a fractional outlier. Ineligible
blocks can still use keyed lookup. All four methods shuffle residual bytes
and compress them with Zstandard.

The writer and reader each keep up to 20 MiB of keys. The history holds
the first 524,288 rows of the last 20 integer, double or ordinary string
dictionary payloads with at least 1,024 rows. Payload references do not
advance this history. Whole numbers in range and dictionary indices
contribute their low 16 bits. Other doubles contribute
a hash of their bits. Later rows can still use adjacent values and common
strides. Object references, attributes and sharing follow the usual rules.

The search uses only previously written payloads. Column order, sampling,
history eviction and the row limit can all affect the savings. On unrelated
data the extra work may save nothing. Use the [compression diagnostics](diagnostics.md)
to see which methods win on a particular dataset.
