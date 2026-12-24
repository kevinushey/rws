# rws

rws saves and loads R workspaces and single R objects. It preserves
sharing and offers lossless compression.

- **Shared objects.** A ggplot can share its data frame with another
  plot, and two models can share columns of the same data. Base R’s
  [`save()`](https://rdrr.io/r/base/save.html) and
  [`saveRDS()`](https://rdrr.io/r/base/readRDS.html) can write a shared
  vector or list once for each reference to it. rws writes a shared
  column once and restores it as one vector. R still copies the column
  when you modify it in one data frame. Changes to a shared environment
  remain visible through every reference.
- **Separate copies.** With compression on, rws can also store matching
  data from independent vectors once. The vectors stay independent after
  loading.

## Installation

rws requires R 3.6 or later on a little-endian platform. To install the
development version from GitHub, you’ll need a C compiler and the
`remotes` package.

``` r

install.packages("remotes")  # if needed
remotes::install_github("kevinushey/rws")
```

## Usage

Only read files and raw vectors you trust. Restoring an object can load
a package and run its code.

### Save a workspace

[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
saves the global environment by default, including hidden names. To
inspect a saved workspace separately, load it into a new environment.
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
invisibly returns the names it loaded.

``` r

library(rws)

fit <- lm(mpg ~ wt, data = mtcars)
rws_save("workspace.rws")

ws <- new.env()
loaded <- rws_load("workspace.rws", envir = ws)
loaded
coef(ws$fit)
```

**By default, `rws_load("workspace.rws")` loads into the global
environment, even inside a function.** It can replace variables with the
same names and leaves other variables alone. To load into the current
function call, as base R’s [`load()`](https://rdrr.io/r/base/load.html)
does by default, pass `envir = environment()`.

### Save a single object

[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
work like [`saveRDS()`](https://rdrr.io/r/base/readRDS.html) and
[`readRDS()`](https://rdrr.io/r/base/readRDS.html).
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_unserialize()`](https://kevinushey.github.io/rws/reference/rws_write.md)
use a raw vector instead of a file.

``` r

rws_write(mtcars, "cars.rws")
cars <- rws_read("cars.rws")

bytes <- rws_serialize(mtcars)
cars <- rws_unserialize(bytes)
```

All three writers use balanced compression by default. Pass
`compress = "fast"` for quicker saves, `compress = "compact"` for
smaller files or `compress = FALSE` to turn compression off.

By default, rws uses [class-specific
wrappers](https://kevinushey.github.io/rws/reference/rws_wrappers.html)
to save and restore objects such as terra rasters. Pass `unwrap = FALSE`
to any reader to inspect the packed values. Pass `wrap = FALSE` to any
writer to skip all wrappers for that call. This can lose data behind
external pointers.

## Format stability

The file format is stable from rws 0.3.0 on: every release will read
files saved by earlier releases, back to 0.3.0. Builds older than 0.3.0
wrote formats that this one may not read.

## Benchmark

We analyzed delays on flights leaving New York in 2013. The workspace
includes the data, two ggplots and two linear models. Compared with base
R’s [`save.image()`](https://rdrr.io/r/base/save.html) and
[`load()`](https://rdrr.io/r/base/load.html), rws with its default
balanced compression saved this workspace **about 33× faster**, loaded
it **25× faster** and wrote an **88% smaller file**.

| Method | Save | Load | File size | Sharing after loading |
|:---|---:|---:|---:|:--:|
| [`save.image()`](https://rdrr.io/r/base/save.html) | 9.515 s | 1.314 s | 100.12 MB | No |
| qs2 (default) | 0.863 s | 0.505 s | 95.01 MB | No |
| qs2 (4 threads) | 0.284 s | 0.316 s | 95.01 MB | No |
| qs2 (4 threads, level 22) | 21.634 s | 0.322 s | 73.78 MB | No |
| `rws_save(compress = "fast")` | 0.148 s | 0.075 s | 65.12 MB | Yes |
| `rws_save(compress = "balanced")` | 0.290 s | 0.053 s | 11.54 MB | Yes |
| `rws_save(compress = "compact")` | 1.200 s | 0.208 s | 2.67 MB | Yes |

Times are medians of three runs on an Apple silicon Mac with R 4.6.1 and
qs2 0.5.0. Each method used one thread unless noted. We loaded the same
ten objects into a fresh environment and checked whether both plots
still shared the training table and both models shared its departure
delays.

We also tried stronger compression. `save.image(compress = "xz")` wrote
38.63 MB. In a separate run, writing the 410 MB uncompressed `.RData`
file and compressing it with `zstd --max` (Zstandard 1.6.0, one thread)
took 66.4 s and produced a 36.45 MB file. The smallest archive we made
from the same `.RData` file was 32.73 MB with 7-Zip (LZMA2, 256 MiB
dictionary). In compact mode, rws wrote **2.67 MB in 1.20 s**, about a
twelfth of that size.

To reproduce the table, use R 4.1 or later, install rws and run the
following command from the repository root. The script installs any
missing benchmark packages.

``` sh
Rscript --vanilla tools/benchmark.R 3 --qs2
```

Omit `--qs2` to compare just rws and base R, or `3` for a single run.
The [full
benchmark](https://github.com/kevinushey/rws/blob/main/tools/benchmark.Rmd)
covers additional workspaces.

## Learn more

- [Choosing a compression
  mode](https://kevinushey.github.io/rws/articles/compression.html)
- [How rws compresses
  data](https://kevinushey.github.io/rws/articles/codecs.html)
- [Why is my saved object so
  large?](https://kevinushey.github.io/rws/articles/object-size.html)
- [Saving objects from other
  packages](https://kevinushey.github.io/rws/articles/packages.html)
- [Using rws from C and
  Rust](https://kevinushey.github.io/rws/articles/embedding.html)
- [How rws saves and restores a
  workspace](https://kevinushey.github.io/rws/articles/implementation.html)
- [Encodings and what they
  save](https://kevinushey.github.io/rws/articles/encodings.html)
- [Building and testing
  rws](https://kevinushey.github.io/rws/articles/development.html)
