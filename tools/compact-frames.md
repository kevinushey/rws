# Sampling extra frames in compact mode

A shuffled double block can use eight Zstandard frames, one per byte
position. Two more trials can sometimes beat those frames. One leaves
the doubles intact so that Zstandard can match repeated values. The
other keeps the shuffle and compresses all eight planes together so
that matches can span planes.

On blocks of at least 64 KiB, compact mode now samples before running
these two trials. A single prefix can miss a change halfway through a
column. Four large windows can still miss a sparse region between them.

* **Unshuffled doubles.** Check the first and last 4 KiB, then a third
  4 KiB sample made of 32 runs spread through the interior. Compare
  the low four bytes of each double so that distinct numbers with the
  same fractional part can also qualify. For example, fitted values
  can repeat in a regression on integer observations, leaving residuals
  with many shared bytes. In any one sample, 24 repeats or matches at
  eight distinct hash slots are enough to try a frame. When the best
  encoding so far saves at most one byte per double, two matching slots
  suffice. A block whose sample suggests runs of equal values tries the
  frame as well.
* **One shuffled frame.** Keep the trial when separate frames together
  take less than 8 KiB or save at most one byte per double. Otherwise
  look for a four-byte match at any of 16 positions across any pair of
  planes. Short matches let the check pick up planes that differ in a
  few bytes, for example when scaling integers introduces carries.

Missing a pattern can cost space. No sample decides what bytes to restore.
The writer compares actual sizes including headers for the trials it runs.
The reader and file format are unchanged. The writer uses a 4 KiB stack
buffer for the interior sample and retains no extra data between blocks.

## Measurements

The baseline was [1f06a4e](https://github.com/kevinushey/rws/commit/1f06a4ea85fa7c57f47ecda29a6b1f3c6a449d31).
The workspace contains the [flight analysis](benchmark.Rmd), including
all 336,776 flights, two linear fits, two ggplot2 objects, predictions
and scores, plus the weather and airports tables from nycflights13.
Both package builds used R 4.6.1, Apple clang and bundled Zstandard
on macOS arm64.

Times are medians in milliseconds across 11 paired writes and loads
of local files after warmup. Each pair ran in random order in the
same R process. Each mode produced byte-identical files before and
after. Each reader also loaded the other writer's file. Checks included
both models' predictions and the plotted data from ggplot_build().

| Mode | File bytes | Save before | Save after | Load before | Load after |
| --- | ---: | ---: | ---: | ---: | ---: |
| Fast | 65,383,184 | 141.0 | 140.7 | 65.0 | 65.0 |
| Balanced | 37,332,806 | 308.6 | 308.9 | 65.8 | 65.7 |
| Compact | 28,055,655 | 1,823.3 | 1,763.8 | 137.3 | 138.1 |

Compact wrote faster in 11 of 11 pairs. The median paired saving was
65.3 ms on write and 62.7 ms for a save plus one load. The latter
had a median absolute deviation of 6.4 ms. The changes in fast,
balanced and load times were within the observed variation.
