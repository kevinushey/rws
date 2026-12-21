# Register a pair of serialization methods for a class

A package can register methods in `.onLoad()` to save just what it needs
to reconstruct an object. For instance, a package that keeps data behind
an external pointer can write the data and create a new pointer on read.
Remove the registration in `.onUnload()`.

## Usage

``` r
rws_register_wrapper(class, wrap, unwrap)

rws_unregister_wrapper(class)
```

## Arguments

- class:

  A single non-empty class name. The first registered name in the
  object's explicit `class` attribute wins.

- wrap:

  A function of one argument, the object to write. It returns the
  representation to save, which can be any serializable R value,
  including `NULL`.

- unwrap:

  A function of one argument, the representation read back. It returns
  the complete object, including its class and attributes.

## Value

Both functions return `NULL` invisibly.

## Details

rws checks each object it writes, including list elements, attributes
and workspace bindings. Multiple references to one object share one call
to each method. A save that runs out of memory for compression starts
again without it, and then calls `wrap` again. Only one explicit pair
can be registered per class. Unregister the old pair before replacing
it.

rws writes the result of `wrap` as an ordinary item. It can contain
other objects with wrappers, but it must not lead back to the original
object or itself select the same wrapper. Objects written entirely by
R's own serializer, such as constants inside bytecode, bypass these
methods.

Treat each method's input as read-only. A `wrap` method must leave all
objects being saved unchanged, even those it can reach through another
reference. For example, updating a `data.table` by reference can change
a column that rws has already processed.

Methods must not change shared environments or external pointers in
place, including the environment being saved or loaded into. Other
objects that refer to them may still be loading. A method can build and
modify a new object of its own.

rws saves the class name and the name of the package that registered the
methods. On read, rws loads that namespace if necessary and looks up the
matching registration. Methods registered outside a package need to be
registered again before reading in another session. Missing methods are
an error. Registering a wrapper has no effect on objects written without
one. Older readers reject files containing wrapped objects.

## Built-in wrappers

rws uses terra's `wrap()` and `unwrap()` methods for `SpatRaster`,
`SpatVector`, `SpatExtent`, `SpatRasterDataset` and
`SpatRasterCollection` where available. A packed raster can still depend
on its source files. Depending on the version of terra, packing a
`SpatRaster` can drop the units of all layers if any layer has no unit.
It can also omit custom R attributes. Save any that you need alongside
the raster, for example in a list with `terra::units(x)` and
`attr(x, "provenance")`.

Defaults become available when the corresponding namespace loads. An
explicit registration for the same class takes precedence when writing.
Removing it with `rws_unregister_wrapper()` restores the default. Files
written with a default always use that default on read.

## See also

[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md),
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)

## Examples

``` r
# Save the value and rebuild a derived field on read.
squared <- function(x) structure(list(x = x, square = x^2), class = "squared")
rws_register_wrapper("squared", wrap = function(obj) obj$x, unwrap = squared)
x <- squared(1:10)
identical(rws_unserialize(rws_serialize(x)), x)
#> [1] TRUE
rws_unregister_wrapper("squared")
```
