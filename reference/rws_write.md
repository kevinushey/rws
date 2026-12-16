# Write and read a single object

`rws_write()` and `rws_read()` store one object in a file, and
`rws_serialize()` and `rws_unserialize()` convert between an object and
a raw vector. Sharing within the object is preserved, as it is for
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).

## Usage

``` r
rws_write(x, file, compress = TRUE)

rws_read(file)

rws_serialize(x, compress = TRUE)

rws_unserialize(bytes)
```

## Arguments

- x:

  An R object.

- file:

  The path of the file to write or read.

- compress:

  One of `"none"` (`FALSE`), `"fast"`, `"balanced"` (`TRUE`) or
  `"compact"`. See Compression for the trade-offs.

- bytes:

  A raw vector produced by `rws_serialize()`.

## Value

`rws_write()` returns `NULL`, invisibly. `rws_serialize()` returns a raw
vector. `rws_read()` and `rws_unserialize()` return the object.

## Class-specific serialization

rws automatically wraps terra rasters, vectors, extents, raster datasets
and collections. Save raster layer units and custom R attributes
separately if you need them, as terra can omit them when packing the
raster. Without a wrapper, external pointers are restored as null
pointers. See
[`rws_register_wrapper()`](https://kevinushey.github.io/rws/reference/rws_register_wrapper.md)
for details and how to supply methods for other classes. Reading a
wrapped object can load a package and run its method. Only read files
and raw vectors you trust.

## Compression

All modes are lossless. Choose how much work to spend reducing the size
of a file or raw vector.

- `"none"` (`FALSE`) writes uncompressed data.

- `"fast"` uses Zstandard, numeric packing and byte shuffling. It reuses
  successful choices on similar blocks and skips extra passes to handle
  outliers or split blocks.

- `"balanced"` (`TRUE`, the default) also checks whether setting aside
  outliers or splitting a block into smaller ranges can save space. It
  samples numeric blocks to decide when to try storing differences
  between successive integers or aligning packed values to whole bytes.
  It looks for doubles produced by multiplying integers by a common
  factor or dividing by a small integer. It also tries grouping short
  numeric vectors in lists of records and samples vectors to find
  repeated data.

- `"compact"` compares encodings on each numeric block and tries
  additional methods, including prediction across columns, larger string
  dictionaries and a more thorough search for repeated data. It can take
  much longer to write and use more memory when writing and reading.

Balanced and compact modes can store the data of two independent vectors
once if their types and bytes match. The vectors remain independent
after loading, each with its own attributes. Both modes skip this search
inside a `data.table`, whose columns can change by reference. Repeated
references to the same object still share it.

For tall integer and double matrices, both modes can store sorted rows
and an index that restores the original order. This can save space in
fitted models. Comparing the two layouts takes extra time even when the
ordinary layout wins. Balanced mode skips sorting if the ordinary blocks
use less than two bits per value.

Savings depend on the data. The modes use Zstandard level 1. For text
and metadata, `"compact"` also tries level 6 and keeps it only if it
saves space.

Readers detect compression automatically. Files that use newer
encodings, including packed ratios, grouped record fields and matrix row
dictionaries, require a reader that supports them. Use `"none"` to avoid
these encodings. Even without compression, repeated names, unnamed
cells, attributes on binding cells and promises whose evaluation was
interrupted or is in progress require a reader that supports those
features.

## Examples

``` r
x <- list(a = 1:10, b = letters)
identical(rws_unserialize(rws_serialize(x)), x)
#> [1] TRUE
```
