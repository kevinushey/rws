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

## Replacing files

[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and `rws_write()` create a temporary file in the destination directory
and rename it into place. The directory must be writable and, on POSIX,
readable for the durability sync. If the file has other hard links,
those names still refer to the old file. A save that fails or is
interrupted before replacement leaves the existing file untouched. While
it writes, a compressed save looks for an interrupt, such as Ctrl-C,
without running R's event handlers, and an uncompressed save does not
look. So an interrupt that a front end notes only through those
handlers, as Rgui does for its Stop button, a limit set with
[`setTimeLimit()`](https://rdrr.io/r/base/setTimeLimit.html), and an
interrupt during an uncompressed save usually take effect only once the
new file is in place. On POSIX, rws syncs the temporary file before
replacement, then syncs the directory. If that last sync fails, it warns
that the new file is in place but its survival after a crash is
uncertain.

On Unix, both functions follow symbolic links, refuse to replace a
read-only file and keep an existing file's read, write and execute
permissions. The new file can have a different owner, group or access
control list. Linux links to open file descriptors, such as
`/proc/self/fd/1`, cannot be replaced this way.

## Format compatibility

The file format is provisional until the first CRAN release of rws. This
build reads and writes only format 1, even with compression off. It
rejects other format versions before restoring any workspace bindings.
It cannot read files or raw vectors saved by earlier builds, and those
that predate format 2 can be rejected only after part of them has been
read. Until the first CRAN release, a later build may not read files and
raw vectors written by this one.

A file or raw vector must contain exactly one stream. Each stream ends
with a 64-bit checksum (XXH64) of all of its bytes. Readers reject
trailing bytes, including a second stream, and a stream whose checksum
does not match. A raw vector is checked before anything in it is
decoded. A file is hashed as it is read and checked at the end, before
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
assigns any bindings. The checksum detects accidental damage, such as an
interrupted copy, not deliberate changes.

Starting with the first CRAN release, files and raw vectors written by a
release in any compression mode will be readable by all subsequent
releases. This covers restored values and documented sharing and binding
behavior on supported platforms. It excludes development builds. Objects
that rely on R's own serialization, packages or registered wrappers
still require compatible versions of those dependencies.

An older reader can reject a newer format or an unknown required
feature. Writers may change compression choices and produce different
bytes for the same object.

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
  factor or dividing by a small integer, and for doubles that are all
  single-precision floats, as read from netCDF files and rasters, which
  it can store as 32-bit floats. For an array of such floats, it samples
  whether a later dimension changes less than the first, and stores the
  differences along it if so. It also tries grouping short numeric
  vectors in lists of records and samples vectors to find repeated data.
  On long columns it samples values to decide when to try predictions
  from nearby values or earlier columns.

- `"compact"` compares encodings on each numeric block and tries
  additional methods, including grouping by earlier columns, larger
  string dictionaries and a more thorough search for repeated data. It
  can take much longer to write and use more memory when writing and
  reading.

Numeric prediction can use up to 4 MiB of column history when writing in
balanced mode and 20 MiB when reading. Compact mode can use up to 112
MiB, and a load of a file that refers to more than the first 24 MiB of a
vector up to 192 MiB. Any save or load can use up to 40 MiB of that. A
save uses the rest only for columns written before it runs other code,
such as a method registered with
[`rws_register_wrapper()`](https://kevinushey.github.io/rws/reference/rws_register_wrapper.md)
or R's own serialization of a compiled function. A load uses the rest
only from where it first gives something it has read to other code: an
unwrap method, or R's own unserialization of an object that refers to
others, as a compiled function can.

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

Readers detect compression automatically. Using `"none"` avoids features
such as packed ratios and matrix row dictionaries. Repeated names,
unnamed cells, attributes on binding cells and interrupted promises can
still require features of a newer reader.

## Examples

``` r
x <- list(a = 1:10, b = letters)
identical(rws_unserialize(rws_serialize(x)), x)
#> [1] TRUE
```
