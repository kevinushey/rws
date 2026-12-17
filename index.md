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

We saved the workspace from a short analysis of 2013 New York flights,
with the data, two ggplots and two linear models. On an Apple silicon
Mac with R 4.6.1:

| Method | Save time | File size | Sharing after loading |
|:---|---:|---:|:--:|
| [`save.image()`](https://rdrr.io/r/base/save.html) | 9.4 s | 100 MB | No |
| qs2 `qs_save()` | 0.88 s | 95 MB | No |
| `rws_save(compress = "fast")` | 0.15 s | 65 MB | Yes |
| [`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md) | 0.34 s | 33 MB | Yes |
| `rws_save(compress = "compact")` | 1.3 s | 25 MB | Yes |

See
[`tools/benchmark.Rmd`](https://github.com/kevinushey/rws/blob/main/tools/benchmark.Rmd)
to run it yourself.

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
