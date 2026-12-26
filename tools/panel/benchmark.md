# Panel codec versus compact mode

Of the 28 workspaces besides `flights`, **only `flight_models` used
the panel format**. It shares the same source table. The archive was
12.57% smaller, at 126 times the save time and 448 times the load
time of compact mode. None of the workspaces using other source data
showed a compression gain from the panel coder.

| All 28 workspaces | Compact | Panel with fallback |
| --- | ---: | ---: |
| Total bytes | 130,206,456 | 129,486,856 |
| Uncompressed / compressed | 10.51× | 10.57× |
| Total save time | 8.10 s | 115.06 s |
| Total load time | 1.29 s | 75.62 s |

The 0.55% combined size reduction cost 14.2× as much time to save
and 58.8× as much to load. On the 27 fallbacks the median of the
per-workspace time ratios was 1.34× for saving and 1.04× for loading.
These small load times are sensitive to measurement noise.

## Size and time by workspace

Each pair shows **compact / panel with fallback**. Ratios divide
uncompressed RWS bytes by file bytes, so higher is better. Save and
load times are in milliseconds. The table includes all metadata.

| Workspace | Bytes | Ratio | Save (ms) | Load (ms) |
| --- | ---: | ---: | ---: | ---: |
| `air_temperature` | 5,082,504 / 5,082,505 | 13.25× / 13.25× | 305.73 / 344.47 | 18.00 / 19.04 |
| `baseball` | 2,448,683 / 2,448,668 | 10.54× / 10.54× | 452.90 / 626.05 | 88.59 / 91.00 |
| `bike_trips` | 946,310 / 946,299 | 12.85× / 12.85× | 100.04 / 144.78 | 25.39 / 27.67 |
| `census_income` | 1,617,313 / 1,617,197 | 15.89× / 15.89× | 349.03 / 473.62 | 21.37 / 21.61 |
| `clinical_trial` | 708,091 / 707,915 | 89.21× / 89.23× | 557.19 / 717.78 | 93.80 / 97.36 |
| `commutes` | 847,193 / 847,196 | 23.70× / 23.70× | 251.81 / 853.69 | 64.40 / 65.10 |
| `covid` | 2,844,769 / 2,844,761 | 8.79× / 8.79× | 232.53 / 302.91 | 41.18 / 42.62 |
| `diamonds` | 6,509,984 / 6,509,934 | 9.80× / 9.80× | 519.80 / 621.96 | 30.81 / 32.56 |
| `digits` | 6,111,737 / 6,111,733 | 26.38× / 26.38× | 315.47 / 421.38 | 40.09 / 40.88 |
| `electricity` | 377,884 / 377,836 | 37.05× / 37.06× | 73.82 / 86.18 | 7.89 / 7.82 |
| `email_network` | 1,068,249 / 932,728 | 8.70× / 9.96× | 107.18 / 105.25 | 8.66 / 8.04 |
| `exchange_rates` | 254,281 / 254,281 | 5.30× / 5.30× | 13.29 / 15.44 | 0.76 / 0.93 |
| `flight_models` | 4,620,359 / 4,039,507 | 50.43× / 57.68× | 836.62 / 105,000.01 | 166.15 / 74,448.37 |
| `flight_tables` | 2,103,988 / 2,103,978 | 48.07× / 48.07× | 568.37 / 700.71 | 133.78 / 138.74 |
| `github_events` | 2,932,201 / 2,928,177 | 4.94× / 4.94× | 135.13 / 293.25 | 55.98 / 57.24 |
| `growth_panel` | 1,970,220 / 1,970,192 | 4.54× / 4.54× | 131.02 / 138.04 | 4.66 / 4.65 |
| `health_records` | 1,933,824 / 1,933,835 | 9.47× / 9.47× | 248.88 / 426.91 | 73.02 / 75.29 |
| `health_survey` | 2,385,621 / 2,385,413 | 17.20× / 17.20× | 749.88 / 822.01 | 54.12 / 57.47 |
| `hospital_events` | 191,028 / 191,009 | 540.92× / 540.98× | 280.08 / 405.68 | 45.34 / 50.00 |
| `livestock` | 132,839 / 132,835 | 7.17× / 7.17× | 9.67 / 13.44 | 1.90 / 2.05 |
| `microarray` | 12,375,286 / 12,375,240 | 3.59× / 3.59× | 20.59 / 44.14 | 5.19 / 5.73 |
| `portfolio` | 28,780,174 / 28,780,166 | 1.14× / 1.14× | 42.12 / 67.11 | 10.28 / 11.24 |
| `rna_seq` | 17,310,751 / 17,310,406 | 3.20× / 3.20× | 302.16 / 623.70 | 137.46 / 141.63 |
| `shakespeare` | 7,018,914 / 7,018,910 | 2.28× / 2.28× | 230.69 / 423.14 | 86.87 / 94.97 |
| `single_cell` | 13,491,444 / 13,491,393 | 8.99× / 8.99× | 853.38 / 914.18 | 39.45 / 40.45 |
| `stock_returns` | 5,229,865 / 5,229,855 | 15.70× / 15.70× | 326.73 / 370.25 | 20.16 / 20.82 |
| `storm_tracks` | 588,431 / 590,380 | 7.01× / 6.99× | 34.84 / 51.01 | 7.88 / 8.23 |
| `transit_ridership` | 324,513 / 324,507 | 7.45× / 7.45× | 52.50 / 56.10 | 3.42 / 3.60 |

## What the fallback measures

The planner checks the largest top-level data frame by row count.
Twelve workspaces failed the whole-number check, one had an unsupported
column type, six had tables outside the row or column limits, three
had no table, four lacked repeated groups and one lacked a recurring key.

All 27 skipped trials produced ordinary RWS files. Reloading the same
uncompressed snapshot and saving it in compact mode alone reproduced
all 27 file sizes. This accounts for the apparent gain on `email_network`
and the small increases on some workspaces. On `flight_models`, the
same control took 4,619,958 bytes, so the panel coder saved 580,451
bytes relative to that control. The remaining 139,149 bytes of the
total 719,600-byte difference came from re-saving.

## Reproducing the comparison

Use the [codec setup](README.md#use), `bench`, `callr` and the packages
and cached downloads for [the benchmark](../benchmark.Rmd). From the
repository root, choose an unused output path and run

```sh
Rscript --vanilla tools/panel/benchmark.R build/other.csv $(
  Rscript --vanilla -e 'source("tools/workspaces.R"); cat(setdiff(names(workspaces), "flights"))'
)
```

This run used R 4.6.1 on an Apple M4, with rws at `d224edaa`.
The harness built each [workspace](../workspaces.R) in a fresh R
process and performed both saves and loads there. Compact saved the
live environment directly. Panel timing included writing an uncompressed
snapshot, reloading it, trying compact mode, planning, packing and
copying the selected file. Loading included format detection. Setup,
compiling the executable, explicit garbage collection before each
measurement and validation were outside the timed intervals. Each
operation reports the median of three runs, or one run when the first
exceeded 1.5 seconds. Only the two panel operations on `flight_models`
ran once. Totals sum the reported times.

Across the 28 workspaces both readers matched all 200 bindings against
the uncompressed snapshot. The harness compares values with strict
`identical()` and, for objects with environment references, compares
serialized bytes after mapping the workspace root to a common token.
It records differing binding names in the CSV. This check does not
establish that every cross-object reference is preserved.
