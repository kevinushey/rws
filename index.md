# rws

Fast, compact serialization for R objects and workspaces.

Compared to [`save.image()`](https://rdrr.io/r/base/save.html), `rws`
can save a workspace up to 100x faster, and up to 20x smaller. `rws` is
heavily optimized for workspaces containing:

- Multiple copies, or transformations, of data sets,
- Multiple shared instances of the same objects,
- Model fits, whose larger components (e.g. matrix outputs) can be
  replayed from their inputs.

`rws` also provides hooks for wrapping and unwrapping objects during
serialization, so that objects containing e.g. external pointers can be
re-materialized after serialization, and continue functioning without
issue.

## Installation

`rws` is not yet on CRAN. Install `rws` from
[R-universe](https://kevinushey.r-universe.dev/rws), which provides
pre-built binaries for Windows and macOS.

``` r

install.packages("rws", repos = "https://kevinushey.r-universe.dev")
```

Alternatively, install `rws` from source, using its GitHub repository.

``` r

# using pak
pak::pkg_install("kevinushey/rws")

# using renv
renv::install("kevinushey/rws")
```

## Usage

### Save a workspace

Use
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
to save an R environment / workspace.

``` r

library(rws)

# some example data
x <- 1; y <- "2"; z <- list(3L)
ls.str()
#> x :  num 1
#> y :  chr "2"
#> z : List of 1
#>  $ : int 3

# save to workspace, and clean up
rws_save()
rm(list = ls())
ls.str()

# load the workspace, and confirm everything was restored
rws_load()
ls.str()
#> x :  num 1
#> y :  chr "2"
#> z : List of 1
#>  $ : int 3
```

### Save a single object

Use
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
to write a single R object to file, and
[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
to read a single object originally saved via
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md).

``` r

rws_write(mtcars, "cars.rws")
cars <- rws_read("cars.rws")
identical(cars, mtcars)
#> [1] TRUE
```

Alternatively, if you’d like to serialize an R object to memory instead
of a file, you can use
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_unserialize()`](https://kevinushey.github.io/rws/reference/rws_write.md).

### Compression

`rws` includes a number of different codecs for compressing the data in
your workspace during serialization. Different codecs are optimized for
different data formats, and `rws` tries to pick the best codecs for your
data. You can control the codecs considered using the `compress`
argument:

- Use `compress = "none"` to turn compression off, for the fastest saves
  and the largest files.
- Use `compress = "fast"` to use a minimal set of codecs which offer
  fast but minimal compression.
- Use `compress = "balanced"` to use codecs which maintain high
  performance while offering reasonable compression.
- Use `compress = "compact"` to further trade off computational time for
  storage space.

The default is `"balanced"`. See the [benchmark](#benchmark) below for a
comparison, and [Choosing a compression
mode](https://kevinushey.github.io/rws/articles/compression.html) for
more details.

### Wrapping

Some R objects are only handles to data that live outside of R. For
example, a raster from the
[terra](https://cran.r-project.org/package=terra) package holds an
external pointer to a C++ object. That pointer means nothing in a new
session, so a raster saved with
[`save.image()`](https://rdrr.io/r/base/save.html) can’t be used after
it’s loaded. To avoid this, `rws` *wraps* such objects when saving,
converting them to regular R data, and *unwraps* them when loading,
rebuilding the original object. `rws` does this for terra objects by
default, and packages can [declare
wrappers](https://kevinushey.github.io/rws/articles/packages.html) for
their own classes.

If you’d rather save objects exactly as they are, use `wrap = FALSE`
when saving; note that any data behind external pointers can then be
lost. Use `unwrap = FALSE` when loading to get the wrapped data itself,
rather than the rebuilt object.

## Security

Only read files and raw vectors you trust, as you would with
[`load()`](https://rdrr.io/r/base/load.html) and
[`readRDS()`](https://rdrr.io/r/base/readRDS.html).

Reading a file can load installed packages and run their code:

- **Wrappers:** an object saved with a package’s wrapper is restored by
  loading that package and calling its `unwrap` method. Use
  `unwrap = FALSE` to skip this; the cases below still apply.
- **Namespaces:** a function from a package is saved with a reference to
  that package’s namespace. Restoring it calls
  [`..getNamespace()`](https://rdrr.io/r/base/ns-internal.html), as
  [`unserialize()`](https://rdrr.io/r/base/serialize.html) does, which
  loads the package and runs its `.onLoad()`.
- **Attached packages:** a reference to an attached package’s
  environment goes through R’s
  [`findPackageEnv()`](https://rdrr.io/r/base/base-internal.html), which
  can attach the package.
- **Data R serialized itself:** compiled code and some ALTREP vectors
  are read with R’s own `R_Unserialize()`. For an ALTREP vector, this
  can load the package that defines its class and call its methods.

`rws` assumes that you trust the packages you have installed. That
doesn’t make an untrusted file safe: a workspace can also hold
functions, promises and active bindings of its own. They don’t run while
the file is being read, but can run as soon as you use them, or when you
call a function that they mask. The file’s checksum detects accidental
damage, not tampering.

Use
[`rws_info()`](https://kevinushey.github.io/rws/reference/rws_info.md)
to check whether a file holds a workspace or a single object, and which
versions of `rws` and R wrote it. It reads only the start of the file,
so it restores no objects, loads no packages and runs no code.

``` r

x <- 1; y <- "2"; z <- list(3L)
rws_save("workspace.rws")
str(rws_info("workspace.rws"))
#> List of 6
#>  $ content    : chr "workspace"
#>  $ format     : int 2
#>  $ compressed : logi TRUE
#>  $ rws_version:Classes 'package_version', 'numeric_version'  hidden list of 1
#>   ..$ : int [1:3] 0 3 0
#>  $ r_version  :Classes 'R_system_version', 'package_version', 'numeric_version'  hidden list of 1
#>   ..$ : int [1:3] 4 6 1
#>  $ encoding   : chr "UTF-8"
```

This doesn’t tell you whether the rest of the file is safe to load.

## Benchmark

Consider the following R analysis, using the
[nycflights13](https://cran.r-project.org/package=nycflights13) dataset.

``` r

library(dplyr)
library(forcats)
library(ggplot2)
library(tidyr)

# the data, and some transformations of it
flights <- nycflights13::flights

completed <- flights |>
  drop_na(dep_delay, arr_delay) |>
  mutate(gain = dep_delay - arr_delay)

train <- completed |> filter(month < 12)
test <- completed |> filter(month == 12)

# plots
delay_plot <- ggplot(train, aes(dep_delay, arr_delay)) +
  geom_bin_2d(binwidth = c(5, 5)) +
  geom_abline(slope = 1, intercept = 0, linetype = "dashed") +
  coord_cartesian(xlim = c(-30, 120), ylim = c(-60, 150)) +
  scale_fill_viridis_c(transform = "log10", name = "Flights") +
  labs(x = "Departure delay (min)", y = "Arrival delay (min)")

carrier_plot <- ggplot(train, aes(gain, fct_reorder(carrier, gain))) +
  geom_vline(xintercept = 0, linetype = "dashed") +
  geom_boxplot(outliers = FALSE) +
  labs(x = "Minutes made up between departure and arrival", y = "Carrier")

# model fits
simple_fit <- lm(arr_delay ~ dep_delay, data = train)

adjusted_fit <- lm(
  arr_delay ~ dep_delay + distance + hour + carrier + origin,
  data = train
)

# predictions, and how well each model did
predictions <- test |>
  mutate(
    simple = predict(simple_fit, newdata = test),
    adjusted = predict(adjusted_fit, newdata = test)
  )

scores <- predictions |>
  select(arr_delay, unchanged = dep_delay, simple, adjusted) |>
  pivot_longer(-arr_delay, names_to = "forecast", values_to = "estimate") |>
  mutate(error = estimate - arr_delay) |>
  summarise(
    mae = mean(abs(error)),
    rmse = sqrt(mean(error^2)),
    .by = forecast
  )
```

Now, suppose you wanted to save this workspace, for use at a later date.
We’ll compare the performance of
[`save.image()`](https://rdrr.io/r/base/save.html) with
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and its various compression modes.

``` r

measure <- function(save, load) {
  path <- tempfile()
  on.exit(unlink(path))

  saves <- replicate(3, system.time(save(path))[["elapsed"]])
  loads <- replicate(3, system.time(load(path, envir = new.env()))[["elapsed"]])

  c(save = median(saves), load = median(loads), size = file.size(path) / 1e6)
}

results <- rbind(
  "save.image(compress = TRUE)" = measure(\(path) save.image(path, compress = TRUE), load),
  'rws_save(compress = "none")' = measure(\(path) rws_save(path, compress = "none"), rws_load),
  'rws_save(compress = "fast")' = measure(\(path) rws_save(path, compress = "fast"), rws_load),
  'rws_save(compress = "balanced")' = measure(\(path) rws_save(path, compress = "balanced"), rws_load),
  'rws_save(compress = "compact")' = measure(\(path) rws_save(path, compress = "compact"), rws_load)
)
```

| Method                            |    Save |    Load | File size |
|:----------------------------------|--------:|--------:|----------:|
| `save.image(compress = TRUE)`     | 9.439 s | 1.286 s | 100.12 MB |
| `rws_save(compress = "none")`     | 0.050 s | 0.041 s | 172.93 MB |
| `rws_save(compress = "fast")`     | 0.141 s | 0.073 s |  65.15 MB |
| `rws_save(compress = "balanced")` | 0.199 s | 0.047 s |   3.86 MB |
| `rws_save(compress = "compact")`  | 0.531 s | 0.140 s |   1.68 MB |

By default, `rws` saved this workspace 47x faster than
[`save.image()`](https://rdrr.io/r/base/save.html), loaded it 27x
faster, and wrote a file 26x smaller. With `compress = "compact"`, the
file was 60x smaller.

The [full
benchmark](https://kevinushey.github.io/rws/articles/benchmark.html)
covers more workspaces, and also compares `rws` with
[`saveRDS()`](https://rdrr.io/r/base/readRDS.html) and
[qs2](https://cran.r-project.org/package=qs2).

These results were produced with:

``` r

hardware <- system("system_profiler SPHardwareDataType", intern = TRUE)

writeLines(c(
  R.version.string,
  sessionInfo()$running,
  trimws(grep("Chip|Cores|Memory", hardware, value = TRUE))
))
#> R version 4.6.1 (2026-06-24)
#> macOS Golden Gate 27.2.1
#> Chip: Apple M4 Pro
#> Total Number of Cores: 14 (10 Performance and 4 Efficiency)
#> Memory: 48 GB
```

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
