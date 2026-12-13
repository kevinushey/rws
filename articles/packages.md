# Saving objects from other packages

A graph from igraph and a document from xml2 both contain an external
pointer. You can save either directly with rws. After loading, try
asking for the shortest path between two vertices or looking up a title
in the XML document.

An external pointer refers to something outside R’s memory manager. The
address itself is useless in another session. Some packages can rebuild
what they need from the R objects saved alongside the pointer. For xml2
and terra, rws also knows how to ask the package for a representation it
can save. These defaults work regardless of which package you load
first. Reading the file in a fresh session loads the required namespaces
automatically.

Each example below uses one optional package. Run the setup once, then
try any example for which you have the package installed. Each one
replaces the same temporary file.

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

## Querying a restored XML document

rws uses
[`xml2::xml_serialize()`](http://xml2.r-lib.org/reference/xml_serialize.md)
and
[`xml2::xml_unserialize()`](http://xml2.r-lib.org/reference/xml_serialize.md)
for documents, nodes and node sets. You can leave them inside other
objects, as in this list.

``` r

doc <- xml2::read_xml("<book><title>The Tempest</title></book>")
rws_write(list(book = doc), path)

books <- rws_read(path)
title <- xml2::xml_find_first(books$book, "/book/title")
xml2::xml_text(title)
```

The query should return `"The Tempest"`. Saving the title element on its
own gives it a separate tree. If you save the element and its document
together, edits to the restored element are visible through the restored
document.

The XML parser can join adjacent text nodes when it reads a document. If
the number of text nodes changes, rws keeps separately saved text nodes
on their own trees to preserve their original values. To edit the text
in the document, select it again after loading.

## Letting terra pack a raster

For a `SpatRaster`, rws calls
[`terra::wrap()`](https://rspatial.github.io/terra/reference/wrap.html)
before writing and
[`terra::unwrap()`](https://rspatial.github.io/terra/reference/wrap.html)
after reading. The same applies to `SpatVector`, `SpatExtent`,
`SpatRasterDataset` and `SpatRasterCollection` when your version of
terra provides the corresponding methods.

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
once. Each separate call to
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
would start a new record of which objects it had seen.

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

## Registering methods in your package

Suppose your package defines a `squared` class that caches the square of
each value. You can save space by storing the values alone and
recomputing the squares when the object is read. Add rws to `Imports` in
your package’s `DESCRIPTION` and register the pair when your namespace
loads.

``` r

squared <- function(x) {
  structure(list(x = x, square = x^2), class = "squared")
}

.onLoad <- function(libname, pkgname) {
  rws::rws_register_wrapper("squared", wrap = function(obj) obj$x, unwrap = squared)
}

.onUnload <- function(libpath) {
  rws::rws_unregister_wrapper("squared")
}
```

The file records the class and your package’s name alongside the saved
values. Reading the file in a fresh session loads your namespace, which
registers the methods again. The installed version of your package needs
to understand the representation you saved. If you expect that format to
change, include a version number in the value returned by `wrap`.

Treat the values passed to both methods as read-only. For example, if
your object stores an XML node, return that node from `wrap` and keep it
in the object built by `unwrap`. Wait until loading finishes to navigate
to its ancestors or edit the tree.

See
[`?rws_register_wrapper`](https://kevinushey.github.io/rws/reference/rws_register_wrapper.md)
for how rws chooses a method when an object has several classes.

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
