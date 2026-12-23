# Date strings

The [baseball workspace](workspaces.R) keeps the days of each player's
first and last games as text such as `2004-04-02`. Each of those three
columns has about 24,000 rows and 10,000 different dates, too many for
a dictionary, and [timestamp strings](timestamps.md) take only text
with a time. [#649](https://github.com/kevinushey/rws/issues/649) asked
which other layouts of dates and times could be integers.

## Which layouts

The 29 workspaces have 31 character vectors of 1,024 or more elements
where every value is a `YYYY-MM-DD` date or missing. Most have few
different dates, which dictionaries and column contexts already store
well. Writing just the labels of the new dictionaries in the clinical
trial tables as dates could save at most 8,551 bytes, or 1.1% of that
workspace.

`YYYY-MM-DDTHH:MM:SS` occurs only in the clinical trial tables, mixed
with partial dates, so no whole column has it. One column of the
`covid` workspace has the layout `M/D/YY`. No column has `HH:MM` or
`HH:MM:SS`. None of those layouts could pay for its trial here.

The clinical records that `health_records` reads with readr have
`2010-01-23T17:45:28Z` times. Read with `read.csv()` instead, they stay
text. Spelled as the timestamps that rws takes already, they made that
workspace 2.51% smaller in compact mode. This encoding leaves them out.

## Years and days

Replacing the dates with integers in R before saving showed how to
split them. These are the savings on the whole baseball workspace,
compared with the original strings.

| Integers | Balanced | Compact |
|:--|--:|--:|
| Days since 1970 | 2.28% | 1.61% |
| Year, month and day of the month | 4.19% | 4.94% |
| Year and day of the year | 4.37% | 5.03% |

Players start and finish at the same times of each year, and there are
only about 150 years. A single count of days hides both. These savings
are larger than those of the encoding below, which replaces just the
three columns with the most dates and codes neither integer from its
context. Contexts would have taken 88,538 bytes off the compact
workspace rather than about 60,000, for around 800 ms per MiB saved.

## When to try it

Let the dictionaries have the column first. Go on only if it has more
different strings than an ordinary dictionary takes: half the rows, or
4,096. With fewer, the trials cost time and made the clinical trial
workspace 137 bytes larger.

For vectors of 1,024 to 1,048,576 elements, sample 32 positions, which
must all be dates or missing, with at least eight dates. `read.csv()`
reads a missing date as an empty string, so that counts as missing too.
Its year is the missing integer and its day zero, where a missing
string has both missing. Then check every string as it is priced. One partial date, one that doesn't exist
such as `2023-02-29`, or one in another layout keeps the whole vector
as strings.

Compare the integers with the strings under the fast text codec alone,
and require them to save a sixteenth to allow for the stronger codecs.
If the integers packed into the bits of their ranges win by that much
already, write them without compressing a trial of each.

A date takes a string ID where the vector first has it. Later columns
can then refer to it, and the integers can be predicted from, or serve
as predictors of, other integer columns.

## Tables of people

Only one workspace has columns that this can encode, so we also tried
it on four public files, each read with `read.csv()` and saved alone in
compact mode. The first three have a row per person, chosen because
birth dates seemed likely to suit it.

| File | Rows | Off (bytes) | On (bytes) | Saved | Save ms | Load ms |
|:--|--:|--:|--:|--:|--:|--:|
| [Olympic athletes](https://github.com/KeithGalli/Olympics-Dataset) | 145,500 | 2,099,129 | 1,957,409 | 6.75% | 189 → 166 | 46 → 42 |
| [Former members of Congress](https://github.com/unitedstates/congress-legislators) | 12,234 | 325,345 | 309,519 | 4.86% | 39 → 42 | 4 → 4 |
| [NFL players](https://github.com/nflverse/nflverse-data) | 26,513 | 1,778,921 | 1,739,952 | 2.19% | 318 → 309 | 35 → 34 |
| [Daily weather in Central Park](https://www.ncei.noaa.gov/products/land-based-station/global-historical-climatology-network-daily) | 57,683 | 274,445 | 269,531 | 1.79% | 347 → 344 | 26 → 27 |

All three tables of people have empty strings among their dates. Without
the code for them, none of the three changed. A table with many rows for
each person gains less: the clinical records above, read with
`read.csv()`, were 0.59% smaller. Times are the fastest of 15 saves and
loads. We downloaded the files on 2026-12-23.

## Measurements

R 4.6.1, bundled Zstandard, writer `37c6221`, compact mode. Compare the
default with `RWS_DATES=0` on the same build. Times are the fastest of
three batches of ten.

| Input | Off (bytes) | On (bytes) | Saved | Save ms | Load ms |
|:--|--:|--:|--:|--:|--:|
| `people$debut` | 63,637 | 40,677 | 36.08% | 2.5 → 3.1 | 0.6 → 0.7 |
| `people$finalGame` | 57,677 | 36,859 | 36.09% | 2.5 → 3.2 | 0.5 → 0.6 |
| `careers$debut` | 63,484 | 40,571 | 36.09% | 2.5 → 3.0 | 0.6 → 0.6 |
| Sorted `people$debut` | 36,881 | 8,317 | 77.45% | 2.2 → 2.2 | 0.5 → 0.6 |
| Eight dates repeated | 140 | 140 | 0% | | |
| 100,000 random days of 153 years | 311,421 | 212,591 | 31.74% | 16.3 → 9.0 | 2.5 → 2.5 |

The writer keeps eight bytes per row until close for the numeric
histories. The reader makes each date once, and finds it again in a
table with a row for each year in the vector.

## Scorecard

The [codec scorecard](codec-scorecard.md) ran nine rounds in compact
mode across all 29 workspaces, with the switches under test restricted
to `RWS_DATES`. All round trips passed. Only `baseball` changed, from
2,772,677 to 2,712,086 bytes.

| Trial | Total saved | Best workspace | Save p95 | Load | Result |
|:--|--:|--:|--:|--:|:--|
| `RWS_DATES` | 0.039% | 2.19%, 60,591 bytes | 1.44% | 0.07% | Pass |
| Defaults against themselves | | | 1.67% | 0.62% | |

The scorecard divides the extra time of all the workspaces by the bytes
saved. With 28 of them unchanged, that is mostly noise: -673 ms per MiB
in this run. A run of five rounds with other work on the machine gave
378, over the limit of 250, but its control was also over the limit for
saves, at 5.54%. An earlier build gave 207. `baseball` alone took 3.5 ms
longer to save and 1.1 ms longer to load in the nine rounds, about 80 ms
per MiB. Counts of processor cycles, which other work disturbs less,
gave 22 million more for its save and 8 million more for its load, or
about 130 ms per MiB at 4 GHz. Saving each of the other workspaces took
the same number of instructions to within 0.2%.

Balanced mode leaves the trial off. It would save 90,093 bytes of
`baseball`, 2.57%, but by the same count of cycles it takes 33 to 36 ms
for each MiB saved, over the limit of 25. The table of Olympic athletes
would be 6.70% smaller, at about 40 ms per MiB. Set `RWS_DATES=1` to use
it anyway.
