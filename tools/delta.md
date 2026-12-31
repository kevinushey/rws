# Ordered integers and exact decimals can use adjacent differences

Balanced mode samples 24 adjacent pairs across an integer block unless
the best encoding already uses at most one bit per value. At least 12
pairs must have both values present, and the sampled range of differences
must suggest a saving of at least one eighth before the writer tries
the whole block.

Compact mode also tries exact decimals. It uses sampled differences
only as a lower bound on the space needed to encode the whole block.
It requires neither a minimum number of present pairs nor a margin
of savings. For doubles, it checks every eligible decimal scale before
ruling out a block on the sample alone. Set
`RWS_DELTA=1` to do the same in balanced mode or `RWS_DELTA=0` to
disable the method in either mode. Only streams where the encoding
wins use the extra feature bit.
Earlier readers reject those streams before loading any bindings.

Each block starts with an initial signed 64-bit integer and a minimum
difference. Bit-packed offsets represent following differences. An
integer NA reserves the top code and leaves the predictor unchanged.
An initial NA, nondecimal double or overly wide range falls back.
Whole numbers for doubles are verified at the selected decimal scale.
No floating-point subtraction or changes to ALTREP handling are needed.

## Stopping early

Most blocks that pass the sample still lose. The search stops as soon as
that is certain, and so chooses what a full scan would:

- It compares the range of the differences with the best encoding so far
  after every 256 of them. The range can only grow. A larger decimal
  scale multiplies it.
- A value that needs a larger scale moves the search to the first one that
  holds it. NA, a negative zero and other special doubles have none, so
  the first of them ends the search. It used to scan up to that value
  again for each of the ten scales.

On the 29 workspaces of `tools/workspaces.R`, the search took 57 ms of all
compact saves together before this and takes 6 ms now (M4 Mac, counted
instructions), for the same files. A count of losses, as
[prediction](prediction.md#passing-over-blocks) keeps, would have avoided
only 17% of the work on thirteen of them: most vectors are too short to
lose three blocks in a row and then pass over more.

## What needs it

Prediction, column contexts and other encodings have taken over most of
what differences used to save in compact mode. Exchange rates of `qrmdata`
and `EuStockMarkets`, 15% to 24% smaller with them once (#443), now come
out within 1.4% without them. In December 2026, 8 of 653 data sets of
installed packages were still over 2% larger without them:

| Data set | With | Without | What they encode |
|---|--:|--:|---|
| `mitools::pisamaths` | 56,451 | 71,727 | sorted dictionaries of five scores |
| `qrmdata::CSI` | 7,175 | 8,161 | daily index |
| `ggplot2::economics` | 4,379 | 5,038 | monthly series |
| `datasets::sunspot.m2014` | 4,484 | 4,668 | monthly series |
| `datasets::sunspots` | 3,994 | 4,153 | monthly series |
| `boot::manaus` | 2,814 | 2,899 | monthly series |
| `lmtest::moneydemand` | 1,184 | 1,240 | yearly series |
| `modeldata::grants_2008` | 72 | 93 | row numbers |

The dictionaries of `pisamaths` lose to ordinary blocks without differences,
so that all of what they save goes too.
