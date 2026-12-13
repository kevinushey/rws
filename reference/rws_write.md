# Write and read a single object

`rws_write()` and `rws_read()` store one object in a file, and
`rws_serialize()` and `rws_unserialize()` convert between an object and
a raw vector. Sharing within the object is preserved, as it is for
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).

## Usage

``` r
rws_write(x, file, compress = FALSE)

rws_read(file)

rws_serialize(x, compress = FALSE)

rws_unserialize(bytes)
```

## Arguments

- x:

  An R object.

- file:

  The path of the file to write or read.

- compress:

  Use `TRUE` for fast compression, `"compact"` to spend more time
  comparing encodings, or `FALSE` for no compression.

- bytes:

  A raw vector produced by `rws_serialize()`.

## Value

`rws_write()` returns `NULL`, invisibly. `rws_serialize()` returns a raw
vector. `rws_read()` and `rws_unserialize()` return the object.

## Class-specific serialization

rws automatically wraps xml2 documents, nodes and node sets, and terra
rasters, vectors, extents, raster datasets and collections. See
[`rws_register_wrapper()`](https://kevinushey.github.io/rws/reference/rws_register_wrapper.md)
for details and how to supply methods for other classes. Reading a
wrapped object can load a package and run its method. Only read files
and raw vectors you trust.

## Compression

With `compress = TRUE` the output is compressed with Zstandard. Numeric
vectors are first packed into as few bits for each element as their
range of values needs, or have their bytes rearranged so that Zstandard
finds more to remove, whichever comes out smaller. A long vector is not
tried both ways all the way through: where one way has come out smaller,
what follows is written that way while it looks to be more of the same,
which saves much of the time and now and then costs a little space. How
much smaller the output gets depends entirely on the data: logical
vectors, factors, small integers, dates and numbers rounded to a few
decimal places shrink several times over, and doubles with no pattern to
them by a tenth or so. Whatever is done to a vector, it is read back bit
for bit. Writing and reading both take longer than without compression,
where vectors move between memory and the file untouched.

For a long character vector with repeated labels, rws can write a
dictionary of labels followed by an integer for each element. Older
versions of rws cannot read files that use these dictionaries. Leave
compression off when writing files for those versions.

With `compress = "compact"` the writer compares shuffled, plain and
packable representations by size including headers on each numeric
block. This can be slower and uses the same file format and Zstandard
level.

There is no level of compression to choose. After what is done to
numeric vectors, a higher level of Zstandard was found to take several
times as long and to leave them no smaller. Only text and code got
smaller, by a tenth to a fifth at a level that took up to four times as
long to write.

Compressed input is recognized when it is read, so
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md),
`rws_read()` and `rws_unserialize()` take no such argument.

## Examples

``` r
x <- list(a = 1:10, b = letters)
identical(rws_unserialize(rws_serialize(x)), x)
#> [1] TRUE
```
