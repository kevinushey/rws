# Saving objects from other packages

An external pointer refers to something outside R’s memory manager. The
address itself is useless in another session. By default, external
pointers come back as null pointers and weak references come back empty.
Some packages, such as igraph, can rebuild what they need from the R
objects saved alongside the pointer.

Other packages need a wrapper. Its `wrap` function extracts the data
behind the pointer, and `unwrap` rebuilds the object from the saved
data. For example, rws calls terra’s methods to pack and unpack a
raster, even inside a list or workspace. A package can declare its own
wrappers without depending on rws.

Only read files and raw vectors you trust. Reading can load packages and
run code even with unwrapping disabled.

Run the setup once, then try any example for which you have the package
installed. The examples reuse the same temporary file.

``` r

library(rws)
path <- tempfile(fileext = ".rws")
```

## igraph keeps enough to rebuild the graph

The R representation of an igraph graph contains the information igraph
needs to rebuild its internal data structures. Save the graph directly.
To check the result, try a calculation that uses the edges.

``` r

graph <- igraph::make_ring(10)
rws_write(graph, path)

restored <- rws_read(path)
igraph::distances(restored, v = 1, to = 6)
```

On a ring of ten vertices, vertices 1 and 6 are five edges apart in
either direction. The result is a one-by-one matrix containing 5.

## Letting terra pack a raster

By default, when the terra namespace is loaded, rws calls
[`terra::wrap()`](https://rspatial.github.io/terra/reference/wrap.html)
before writing a `SpatRaster`. On read, rws loads terra if needed and
calls
[`terra::unwrap()`](https://rspatial.github.io/terra/reference/wrap.html).
The same applies to `SpatVector`, `SpatExtent`, `SpatRasterDataset` and
`SpatRasterCollection` when your version of terra provides the
corresponding methods.

``` r

raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6, crs = "EPSG:4326")
rws_write(raster, path)

restored <- rws_read(path)
identical(terra::values(restored), terra::values(raster))
identical(terra::crs(restored), terra::crs(raster))
```

Both comparisons should return `TRUE`. Here the six cell values fit in
the packed object. For a large raster backed by files, terra can keep
the source paths. Keep those files accessible at the same paths if you
move the `.rws` file to another machine.

To load a workspace now and unpack its raster later, use
`unwrap = FALSE`. rws leaves every wrapped object in the workspace
packed without warning. It won’t load terra to find the method.

``` r

rws_save(path, list2env(list(map = raster)))
ws <- new.env()
rws_load(path, ws, unwrap = FALSE)

map <- terra::unwrap(ws$map)
identical(terra::values(map), terra::values(raster))
```

Keep wrapping enabled when saving a raster. With `wrap = FALSE`, rws
skips all wrappers, including terra’s, and the data behind the external
pointer can be lost.

In some versions of terra, if even one layer has no unit, packing the
raster drops the units of every layer. Custom R attributes can also be
lost. Save these fields alongside the raster and restore them after
reading.

``` r

raster <- terra::rast(nrows = 2, ncols = 3, nlyrs = 2, vals = 1:12)
terra::units(raster) <- c("kg", "")
attr(raster, "provenance") <- "manual"
saved <- list(
  raster = raster,
  units = terra::units(raster),
  provenance = attr(raster, "provenance")
)
rws_write(saved, path)

saved <- rws_read(path)
restored <- saved$raster
terra::units(restored) <- saved$units
attr(restored, "provenance") <- saved$provenance
```

To choose packing options yourself, you can still save the result of
`terra::wrap(raster, proxy = TRUE)`. Reading that file gives you the
packed object, which you can pass to
[`terra::unwrap()`](https://rspatial.github.io/terra/reference/wrap.html).

## lme4 can make predictions again

An lme4 model fit holds pointers to C++ objects. Like igraph, lme4 can
rebuild what it needs from the rest of the fit. We can check this by
predicting reaction times for two subjects from the study.

``` r

fit <- lme4::lmer(Reaction ~ Days + (Days | Subject), data = lme4::sleepstudy)
subjects <- data.frame(Days = c(1, 5), Subject = c("308", "309"))
expected <- predict(fit, newdata = subjects)
rws_write(fit, path)

restored <- rws_read(path)
identical(predict(restored, newdata = subjects), expected)
```

The predictions should match, including the contribution of the random
effects for each subject.

## ggplot2 plots can share their data

Suppose we plot fuel economy against weight and horsepower. Both plots
keep the same data frame. Save them together so rws can write the data
once. Separate calls to
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
would each write the data, since every call starts a new record of the
objects it has seen.

``` r

library(ggplot2)

plots <- list(
  weight = ggplot(mtcars, aes(wt, mpg)) + geom_point(),
  power = ggplot(mtcars, aes(hp, mpg)) + geom_point()
)
rws_write(plots, path)

restored <- rws_read(path)
identical(layer_data(restored$weight), layer_data(plots$weight))
identical(layer_data(restored$power), layer_data(plots$power))
```

Both comparisons should return `TRUE`. Calling `layer_data()` makes
ggplot2 build the plot, so the comparison checks the points it would
draw.

Do the two plots still share the fuel economy column? On builds of R
with memory profiling,
[`tracemem()`](https://rdrr.io/r/base/tracemem.html) gives us an
identifier for each vector. A match means both plots use the very same
vector.

``` r

if (capabilities("profmem")) {
  x <- restored$weight$data$mpg
  y <- restored$power$data$mpg
  print(identical(tracemem(x), tracemem(y)))
  untracemem(x)
}
```

If the plots already have names in a workspace,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
preserves sharing across those names too.

## Recovering from a wrapper warning

Suppose a workspace contains a terra raster named `map`. The warning
tells you which step failed and what you can recover.

- **“saved as it is”** means
  [`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
  couldn’t pack the raster. The file may still contain a `SpatRaster`,
  but its pointer will be null on read. Fix the cause of the warning and
  save again while you still have the original raster.
- **“loaded still wrapped”** means
  [`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
  read the packed raster but couldn’t unpack it. If terra was missing,
  install it and run `map <- terra::unwrap(map)` or reload the original
  file. Keep that file until you’ve checked the result with
  `terra::values(map)`. If you save the packed value again, rws will
  read it back as a packed value even after you install terra.

If R needs the original object, for example as a function’s enclosing
environment,
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
stops before assigning any variables. This also applies when you set
`unwrap = FALSE`. The [single-object
functions](https://kevinushey.github.io/rws/reference/rws_write.html)
always stop on wrapper errors.

## Declaring methods in your package

Suppose your package represents a scanned page as a logical matrix of
class `image_mask`. Each pixel is `TRUE` for ink or `FALSE` for paper.
The margins and the spaces between letters contain long runs of blank
pixels. With run-length encoding, each run takes just a value and a
count.

Put the following code in your package, for example in `R/image-mask.R`.
Each entry in the private list `.rws$wrappers` names a class your
package defines and supplies two functions, `wrap` and `unwrap`. Other
entries in `.rws` are reserved for future use.

``` r

mask_wrapper <- list(
  wrap = function(object) {
    list(
      dimensions = dim(object),
      pixels = rle(as.vector(object))
    )
  },
  unwrap = function(object) {
    structure(
      inverse.rle(object$pixels),
      dim = object$dimensions,
      class = "image_mask"
    )
  }
)

.rws <- list(
  wrappers = list(image_mask = mask_wrapper)
)
```

You don’t need to export `.rws` or add rws to `DESCRIPTION`. To see what
the wrapper saves, draw a vertical stroke 20 pixels wide on a blank page
and call the methods directly.

``` r

pixels <- matrix(FALSE, nrow = 1000, ncol = 800)
pixels[201:800, 391:410] <- TRUE
mask <- structure(pixels, class = "image_mask")
packed <- mask_wrapper$wrap(mask)
str(packed)
```

    ## List of 2
    ##  $ dimensions: int [1:2] 1000 800
    ##  $ pixels    :List of 2
    ##   ..$ lengths: int [1:41] 390200 600 400 600 400 600 400 600 400 600 ...
    ##   ..$ values : logi [1:41] FALSE TRUE FALSE TRUE FALSE TRUE ...
    ##   ..- attr(*, "class")= chr "rle"

``` r

identical(mask_wrapper$unwrap(packed), mask)
```

    ## [1] TRUE

[`as.vector()`](https://rdrr.io/r/base/vector.html) reads the matrix
down each column in turn. Each of the 20 columns that cross the stroke
contributes a run of 600 ink pixels. Including the blank stretches
before, between and after them, the 800,000 pixels form just 41 runs.
[`inverse.rle()`](https://rdrr.io/r/base/rle.html) expands the runs back
into a vector. The saved dimensions tell `unwrap` how to arrange those
pixels into 1,000 rows and 800 columns.

The check should return `TRUE`. Here the mask’s only attributes are its
dimensions and class. If your masks also carry a resolution or other
metadata, save those fields in `wrap` and restore them in `unwrap`.

When you save an object, rws looks for `.rws` in loaded namespaces. It
records the class and package names alongside the value returned by
`wrap`. In a fresh session, rws loads your namespace to find `unwrap`.
If you expect to change the format of the saved value, include a version
number so that `unwrap` can read older files.

## Setting a wrapper for your session

To try the wrapper at the console, run the setup at the top of this
article and the two examples in the previous section. Defining `.rws` in
your global environment has no effect on its own. Set the `rws` option,
then write the mask with and without the wrapper to compare file sizes
in bytes.

``` r

old <- options(rws = list(
  wrappers = list(image_mask = mask_wrapper)
))

rws_write(mask, path, wrap = FALSE)
direct <- file.size(path)

rws_write(mask, path)
identical(rws_read(path, unwrap = FALSE), packed)
```

    ## [1] TRUE

``` r

identical(rws_read(path), mask)
```

    ## [1] TRUE

``` r

options(old)

c(direct = direct, wrapped = file.size(path))
```

    ##  direct wrapped 
    ##     353     176

Both writes use the default compression. Only the first skips the
wrapper. The wrapper saves space for this mask, but a small mask or one
with many short runs can take less space when written directly. The two
reads show what the wrapper saved and what it restored.

`options(old)` restores the previous settings. To restore the mask
later, set the option again. Even if a package declares a wrapper for
`image_mask`, the session wrapper takes precedence when writing. For a
file written with a package wrapper, rws looks for `unwrap` only in that
package.

Setting `options(rws = ...)` replaces the entire option. To add just one
wrapper while keeping your other settings, start with the current value.

``` r

config <- getOption("rws", list())
config$wrappers$image_mask <- mask_wrapper
old <- options(rws = config)
identical(rws_read(path), mask)
```

    ## [1] TRUE

``` r

options(old)
```

Treat the inputs to `wrap` and `unwrap` as read-only. See
[`?rws_wrappers`](https://kevinushey.github.io/rws/reference/rws_wrappers.html)
for the full requirements, how rws handles multiple classes and how to
migrate existing wrappers.

## Checking another package

Try the operation you’ll need after restoring the object. A class name
can survive even when the data it refers to is gone. For an object you
plan to use in another session, write to a permanent path, start a fresh
R session, load the package that defines the class and repeat the
operation there. This also catches dependencies on functions or data
that happen to be in your global environment.

If the operation fails, check the package’s advice for
[`saveRDS()`](https://rdrr.io/r/base/readRDS.html). A package that
provides a way to pack its objects for R’s serializer can usually use
the same approach with rws.
