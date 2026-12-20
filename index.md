# rws

rws saves and loads R workspaces and single R objects. It is designed
to:

- **Preserve sharing.** R objects often share data. A ggplot keeps the
  data frame it plots, and a fitted model can keep the columns it was
  fit on. After loading, those objects still share the same data in
  memory, just as they did when you saved them. As usual in R, modifying
  one object leaves the others unchanged.
- **Avoid duplicating data.** rws writes shared data once. Base R’s
  [`save()`](https://rdrr.io/r/base/save.html) and
  [`saveRDS()`](https://rdrr.io/r/base/readRDS.html) write it again for
  every object that uses it, and loading their files gives each object
  its own copy. With the default compression, rws also stores identical
  copies once, even when they don’t share memory.
- **Be fast and compact.** Saves are quick and files are small.
  Compression is lossless, and you can trade speed for size.

## Benchmark

We analyzed delays on flights leaving New York in 2013. The workspace
includes the data, two ggplots and two linear models. Compared with base
R’s [`save.image()`](https://rdrr.io/r/base/save.html) and
[`load()`](https://rdrr.io/r/base/load.html), rws with its default
settings saved this workspace **about 48× faster**, loaded it **26×
faster** and wrote a **76% smaller file**.

| Method | Save | Load | File size | Sharing after loading |
|:---|---:|---:|---:|:--:|
| [`save.image()`](https://rdrr.io/r/base/save.html) | 10.027 s | 1.346 s | 100.12 MB | No |
| qs2 (default) | 0.896 s | 0.517 s | 95.35 MB | No |
| qs2 (4 threads) | 0.283 s | 0.321 s | 95.35 MB | No |
| qs2 (4 threads, level 22) | 22.869 s | 0.331 s | 73.83 MB | No |
| `rws_save(compress = "fast")` | 0.155 s | 0.073 s | 65.11 MB | Yes |
| [`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md) | 0.210 s | 0.051 s | 23.56 MB | Yes |
| `rws_save(compress = "compact")` | 1.499 s | 0.226 s | 8.22 MB | Yes |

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
dictionary). In compact mode, rws wrote **8.22 MB in 1.50 s**, about a
quarter of that size.

To reproduce the table, install rws and run this from the repository
root. The script installs any missing benchmark packages.

``` sh
Rscript --vanilla tools/benchmark.R 3 --qs2
```

Omit `--qs2` to compare just rws and base R, or `3` for a single run.
The [full
benchmark](https://github.com/kevinushey/rws/blob/main/tools/benchmark.Rmd)
covers additional workspaces.

## Installation

rws requires R 3.6 or later. To install the development version from
GitHub, you’ll need a C compiler and the `remotes` package.

``` r

install.packages("remotes")  # if needed
remotes::install_github("kevinushey/rws")
```

## Usage

[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
work like [`save.image()`](https://rdrr.io/r/base/save.html) and
[`load()`](https://rdrr.io/r/base/load.html).

``` r

library(rws)

rws_save("workspace.rws")  # saves the global environment
rws_load("workspace.rws")  # restores it

ws <- new.env()
rws_load("workspace.rws", envir = ws)  # loads into ws instead
```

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

Pass `compress = "fast"` for quicker saves, `compress = "compact"` for
smaller files or `compress = FALSE` to turn compression off.

As with [`load()`](https://rdrr.io/r/base/load.html) and
[`readRDS()`](https://rdrr.io/r/base/readRDS.html), only load files you
trust. Restoring an object can load a package and run its code.

## Format stability

The file format may change before the first CRAN release, and a later
build may not be able to read what you save now. Until then, don’t make
an rws file the only copy of data you can’t recreate. From the first
CRAN release on, every release will read files saved by earlier
releases.

## Learn more

- [Choosing a compression
  mode](https://kevinushey.github.io/rws/articles/compression.html)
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
