# rws

rws saves and restores R workspaces while preserving shared objects. If
two data frames share a column, rws writes that column once. When you
load the workspace, the two data frames still share one copy in memory.
As usual in R, editing a value in one data frame leaves the other
unchanged.

rws requires R 3.6 or later on a little-endian platform. Compile rws
with standard IEEE 754 arithmetic. Fast-math optimizations can change
the values restored from compressed files. If your application embeds R,
see [Using rws from C and
Rust](https://kevinushey.github.io/rws/articles/embedding.html).

## Install the R package

To install the development version of rws from GitHub, you’ll need a C
compiler and the `remotes` package.

``` r

install.packages("remotes")  # if needed
remotes::install_github("kevinushey/rws")
```

If you already have a local checkout, run `R CMD INSTALL .` from the
repository root. All builds compile the bundled copy of Zstandard. See
[Building and testing
rws](https://kevinushey.github.io/rws/articles/development.html) for
instructions.

## Save and load a workspace

By default,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
saves everything in the global environment, including hidden names such
as `.Random.seed`. If the save fails before replacement, any existing
file at the destination stays intact. On POSIX systems, a warning that
the directory could not be synced means the new file is in place, but
its survival after a crash is uncertain.

``` r

library(rws)

sales <- c(12, 18, 20)
total <- function() sum(sales)

rws_save("workspace.rws")
```

Only read files and raw vectors you trust. Restoring an object can load
a package and run its reconstruction method. As with base R, loading
preserves stored attributes even when they no longer make sense for the
object. An operation that uses them may still fail.

`rws_load("workspace.rws")` restores the objects to the global
environment and can overwrite objects with the same names. To inspect a
workspace without replacing anything, load it into a new environment.
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
invisibly returns the names of the restored objects in sorted order.

``` r

restored <- new.env()
loaded <- rws_load("workspace.rws", envir = restored)
restored$total()  # 50
```

`restored$total()` uses `restored$sales`. You can change the figures in
the new environment and recalculate the total independently.

``` r

restored$sales[1] <- 22
restored$total()  # 60
total()           # 50

rws_save("revised.rws", envir = restored)
```

## Save a single object

Use
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
for one object. Like [`readRDS()`](https://rdrr.io/r/base/readRDS.html),
[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
returns the object so you can choose its name.

``` r

rws_write(mtcars, "cars.rws")
cars <- rws_read("cars.rws")
```

[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md),
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md)
use lossless compression by default. Set `compress = FALSE` for quicker,
uncompressed saves. Readers detect compression automatically.

To keep the data in memory, serialize the object to a raw vector.

``` r

bytes <- rws_serialize(mtcars)
cars <- rws_unserialize(bytes)
```

## Format compatibility

**The file format is provisional until the first CRAN release.** The API
may also still change.

This build reads and writes only format 1. It cannot read files or raw
vectors saved by earlier builds. Until rws is on CRAN, a later build may
not be able to read what you save now, so don’t make an rws file the
only copy of data you can’t recreate.

Starting with the first CRAN release, every subsequent release will be
able to read files and raw vectors saved by earlier releases. In all
compression modes, readers will preserve the saved values and the
documented behavior of shared objects and environment bindings.

The guarantee applies on supported platforms with compatible versions of
R, packages and any registered wrappers your objects use. It excludes
development builds.

An older reader can reject a newer file that needs a feature it lacks.
Writers can change compression choices and produce different bytes for
the same object. See [Choosing a compression
mode](https://kevinushey.github.io/rws/articles/compression.html) for
details.

If someone needs to read your data with base R, use
[`save()`](https://rdrr.io/r/base/save.html) for an `.RData` file or
[`saveRDS()`](https://rdrr.io/r/base/readRDS.html) for an `.rds` file.

## Further reading

- [Choosing a compression
  mode](https://kevinushey.github.io/rws/articles/compression.html)
  compares file sizes and the time it takes to save and load your data.
- [Why is my saved object so
  large?](https://kevinushey.github.io/rws/articles/object-size.html)
  shows how a small model or function can keep a large dataset alive.
- [Saving objects from other
  packages](https://kevinushey.github.io/rws/articles/packages.html)
  covers igraph, terra, lme4 and ggplot2. It also shows how to register
  your own wrappers.
- [How rws saves and restores a
  workspace](https://kevinushey.github.io/rws/articles/implementation.html)
  explains how sharing works and when objects can be duplicated.
- [Building and testing
  rws](https://kevinushey.github.io/rws/articles/development.html)
  covers the R package, C library, Rust crate and website.

See
[`?rws_save`](https://kevinushey.github.io/rws/reference/rws_save.md)
and
[`?rws_write`](https://kevinushey.github.io/rws/reference/rws_write.md)
for details and exceptions. If you installed rws with vignettes, use
`vignette(package = "rws")` to list them in R.
