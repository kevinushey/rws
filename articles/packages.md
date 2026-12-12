# Saving objects from other packages

A graph from igraph and a document from xml2 both contain an external
pointer. You can save the graph and ask for the shortest path between
two vertices after you read it back. To query the XML document again,
you need to take an extra step before saving it.

An external pointer refers to something outside R’s memory manager. As
with [`saveRDS()`](https://rdrr.io/r/base/readRDS.html), the pointer
comes back null. What matters is whether the package can reconstruct
what it needs from the R objects saved alongside the pointer.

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

## xml2 needs the document itself

An xml2 document keeps the XML tree behind a pointer. Saving the R
object directly loses the tree. Use `xml_serialize()` with `NULL` as the
connection to get a raw vector you can save. `xml_unserialize()` parses
the document again when you need it.

``` r

doc <- xml2::read_xml("<book><title>The Tempest</title></book>")
rws_write(xml2::xml_serialize(doc, NULL), path)

restored <- xml2::xml_unserialize(rws_read(path))
title <- xml2::xml_find_first(restored, "/book/title")
xml2::xml_text(title)
```

The query should return `"The Tempest"`. If the document belongs to a
larger workspace, keep the raw vector in that workspace and call
`xml_unserialize()` on it after loading.

## terra can pack a raster for storage

For a `SpatRaster`, use `terra::wrap()` to make an object you can save,
then `terra::unwrap()` to get a raster back. Here the six cell values
fit in the packed object.

``` r

raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6, crs = "EPSG:4326")
rws_write(terra::wrap(raster), path)

restored <- terra::unwrap(rws_read(path))
identical(terra::values(restored), terra::values(raster))
identical(terra::crs(restored), terra::crs(raster))
```

Both comparisons should return `TRUE`. For a large raster backed by
files, the packed object can refer to those files. For example,
`terra::wrap(raster, proxy = TRUE)` lets terra keep the source paths.
Keep the source files accessible at those paths if you move the `.rws`
file to another machine.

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
