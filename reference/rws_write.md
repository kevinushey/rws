# Write and read a single object

`rws_write()` and `rws_read()` store one object in a file, and
`rws_serialize()` and `rws_unserialize()` convert between an object and
a raw vector. Sharing within the object is preserved, as it is for
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).

## Usage

``` r
rws_write(x, file, compress = TRUE, wrap = TRUE)

rws_read(file, unwrap = TRUE)

rws_serialize(x, compress = TRUE, wrap = TRUE)

rws_unserialize(bytes, unwrap = TRUE)
```

## Arguments

- x:

  An R object.

- file:

  The path of the file to write or read.

- compress:

  One of `"none"` (`FALSE`), `"fast"`, `"balanced"` (`TRUE`) or
  `"compact"`. See Compression for the trade-offs.

- wrap:

  Whether to call class-specific `wrap` methods when writing. See
  Class-specific serialization.

- unwrap:

  Whether to call `unwrap` methods when reading. Set to `FALSE` to leave
  wrapped objects in their packed form.

- bytes:

  A raw vector produced by `rws_serialize()`.

## Value

`rws_write()` returns `NULL`, invisibly. `rws_serialize()` returns a raw
vector. `rws_read()` and `rws_unserialize()` return the object.

## Details

By default, all four stop with an error if a wrapper fails or a required
method is missing, even for an object nested inside a list. See
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
for how workspace saves and loads handle wrapper failures.

## Class-specific serialization

A wrapper has two methods. `wrap` converts an object to data that rws
can save. `unwrap` rebuilds the object on read. Without a wrapper,
external pointers come back as null pointers. Packages can declare
wrappers for their classes. See
[rws_wrappers](https://kevinushey.github.io/rws/reference/rws_wrappers.md)
to supply your own.

By default, rws wraps terra rasters, vectors, extents, raster datasets
and collections when the terra namespace is loaded. Save raster layer
units and custom R attributes separately if you need them, as terra can
omit them when packing the raster.

Set `wrap = FALSE` to skip all wrappers for one write, including
built-in wrappers. This can lose data behind external pointers. Objects
written this way are read back without calling `unwrap`.

Set `unwrap = FALSE` to inspect the values returned by `wrap`, including
nested values. rws skips method lookup without warning. If R needs the
original object, for example as a function's enclosing environment, the
read stops before assigning any workspace bindings.

Even with `unwrap = FALSE`, reading other parts of the data can load
packages and run code. Only read files and raw vectors you trust.

## Errors

Every error that rws signals has the class `rws_error`, so
`tryCatch(rws_load(file), rws_error = ...)` handles a load that rws
could not complete. Four kinds of failure have a class of their own
ahead of that one:

- `rws_corrupt_error`: the input is not a file or raw vector that rws
  wrote, or is not all of one. This covers a file that was cut short, a
  file that does not match its checksum and contents that do not decode.

- `rws_unsupported_error`: the input needs something that this version
  of rws, this platform or the running version of R does not have, such
  as a newer format.

- `rws_io_error`: a file could not be opened, read, written or put in
  place.

- `rws_memory_error`: rws could not allocate memory. See "Running out of
  memory" below.

Tell failures apart by these classes rather than by the messages, whose
wording can change. A later release can add classes, and can give one to
an error that has only `rws_error` now.

Errors that rws does not signal itself keep their own classes. These are
the errors of R code that rws runs, such as a wrapper or a promise, and
R's own, such as when R cannot allocate memory. An argument that is not
what the function takes, such as a `file` that is not a string or a
`compress` that names no mode, is an ordinary error and need not be an
`rws_error`.

## Replacing files

[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and `rws_write()` create a temporary file in the destination directory
and rename it into place. The directory must be writable and, on POSIX,
readable for the durability sync. If the file has other hard links,
those names still refer to the old file. A save that fails or is
interrupted before replacement leaves the existing file untouched.

While it writes, a compressed save checks for an interrupt, such as
Ctrl-C, without running R's event handlers. An uncompressed save does
not check. Three kinds of interrupt therefore usually take effect only
once the new file is in place: one that a front end records only through
those handlers, as Rgui does for its Stop button; a limit set with
[`setTimeLimit()`](https://rdrr.io/r/base/setTimeLimit.html); and any
interrupt during an uncompressed save. A save that finds an interrupt
cannot be resumed: a handler that invokes the `resume` restart gets an
error. One that comes while a wrapper method or other R code runs is
that code's to resume.

On POSIX, rws syncs the temporary file before replacement, then syncs
the directory. If that last sync fails, it warns that the new file is in
place but its survival after a crash is uncertain.

On Unix, both functions follow symbolic links, refuse to replace a
read-only file and keep an existing file's read, write and execute
permissions. The new file can have a different owner, group or access
control list. Linux links to open file descriptors, such as
`/proc/self/fd/1`, cannot be replaced this way.

## Running out of memory

Compression needs some memory of its own. If rws fails to allocate it,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and `rws_write()` start again without compression, with the same file as
their destination, and warn once the file is in place. A wrapper's
`wrap` method can then run twice. `rws_serialize()` does not start
again. Zstandard can also lack memory for a block, which is then stored
as it is, without a warning.

An error from R's own allocations, such as reaching
[`mem.maxVSize()`](https://rdrr.io/r/base/memlimits.html), ends the
save. All modes need memory for each distinct string and shared object,
so a workspace with millions of them can still fail to save. The
existing file is then left untouched.

## Format compatibility

There is no guarantee yet that later releases of rws can read files and
raw vectors written by this one. Objects that rely on R's own
serialization, packages or wrappers also require compatible versions of
those dependencies.

A build older than 0.3.0 wrote a format that this one may not read:
files and raw vectors from those builds are not supported, even if their
version is 1.

This build reads and writes only format 1, even with compression off,
and rejects other format versions. The reader checks the header before
restoring any workspace bindings. An older reader can reject a newer
format or an unknown required feature. Writers may change compression
choices and produce different bytes for the same object.

A file or raw vector must contain exactly one stream. Each stream ends
with a 64-bit checksum (XXH64) of all of its bytes. Readers reject
trailing bytes, including a second stream, and a stream whose checksum
does not match. A raw vector is checked before anything in it is
decoded. A file is hashed as it is read and checked at the end, before
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
assigns any bindings, so a damaged file can fail to decode first. It is
checked earlier, by reading the rest of it twice, before other code gets
to work on what it holds: before an `unwrap` method runs, before a
package is loaded or attached, and before R's own reader is given
compiled code or anything else that R's serialization wrote. The
checksum detects accidental damage, such as an interrupted copy, not
deliberate changes.

rws runs only on little-endian platforms. Some compressed numeric
vectors require IEEE 754 double-precision arithmetic with rounding to
nearest: a build that evaluates expressions in extended precision does
not write them and cannot read them. Use `compress = FALSE` to exchange
files with such a build.

## Compression

All modes are lossless. Choose how much work to spend reducing the size
of a file or raw vector.

- `"none"` (`FALSE`) writes uncompressed data.

- `"fast"` uses Zstandard, numeric packing and byte shuffling. It reuses
  successful choices on similar blocks and samples vectors to find
  repeated data and transposed matrices. It looks for selections of rows
  or columns from an earlier matrix. It skips extra passes to handle
  outliers or split blocks.

- `"balanced"` (`TRUE`, the default) also checks whether setting aside
  outliers or splitting a block into smaller ranges can save space. It
  samples numeric blocks to decide when to try storing differences
  between successive integers or aligning packed values to whole bytes.
  It looks for doubles produced by multiplying integers by a common
  factor or dividing by a small integer. It also looks for doubles that
  are all single-precision floats, as read from netCDF files and
  rasters, which it can store as 32-bit floats. For an array of such
  floats, it samples whether a later dimension changes less than the
  first, and stores the differences along it if so. It tries grouping
  short numeric vectors in lists of records. It looks for columns
  derived from earlier columns, rows shared by data frames and vectors
  of a linear model that a reader can compute from the rest of it. On
  long columns it samples values to decide when to try predictions from
  nearby values or earlier columns.

- `"compact"` compares encodings on each numeric block and tries
  additional methods, including linear prediction from earlier columns,
  larger string dictionaries and a more thorough search for repeated
  data. It can take much longer to write and use more memory when
  writing and reading.

The extra searches can cost time even when they save no space. Savings
depend on the data. The modes use Zstandard level 1. For eligible text
and metadata, `"compact"` can also try level 6 with or without a text
prefix. It keeps the smaller result.

All three compressed modes can store the data of two independent vectors
once if their types and bytes match. The vectors remain independent
after loading, each with its own attributes. This search and the
transpose search share up to 16 MiB of history. Repeated references to
the same object still share it.

For tall integer and double matrices, balanced and compact modes can
store sorted rows and an index that restores the original order. This
can save space in fitted models. Comparing the two layouts takes extra
time even when the ordinary layout wins. Balanced mode skips sorting if
the ordinary blocks use less than two bits per value. For the QR matrix
of a linear model, both modes can instead store the predictors it was
computed from and repeat the computation when reading. Finding the steps
of the computation can take many times as long as the computation did,
which is seconds for a large weighted fit or
[`glm()`](https://rdrr.io/r/stats/glm.html) fit with many columns.
Interrupting the save ends the search.

Some searches keep a history of earlier columns, which takes memory.
With the balanced defaults, numeric prediction can use up to 4 MiB of
column history when writing and 20 MiB when reading. In compact mode,
the limit of 40 MiB for writing or reading already includes this
history. In both modes, numeric prediction can use up to 64 MiB more for
columns of more than 524,288 rows, and derived columns and selections
can use another 72 MiB, or up to 152 MiB when loading a file that refers
beyond the first 24 MiB of a vector. In fast mode, selections can use up
to 48 MiB, or 128 MiB when loading such a file. Selections of the rows
of an earlier data frame have a history of their own in balanced and
compact modes: up to 256 MiB of whole numeric columns, and the addresses
of up to 16,777,216 strings, which take 128 MiB. A column in both
histories is copied once. rws copies this extra history and the history
of repeated and transposed vectors only when other code could change
them. A save copies them before it runs other code, such as a
[wrapper](https://kevinushey.github.io/rws/reference/rws_wrappers.md) or
a method of a package's ALTREP class. A load copies them from where it
first gives something it has read to other code, such as an `unwrap`
method or R's own unserialization of an object that refers to others, as
a compiled function can.

Compact mode can also code a column of a data frame from the columns
before it. The history of these columns has a budget of 48 MiB for
context IDs, counting four bytes per row. A load can keep up to 96 MiB
of double vectors alive because each double takes eight bytes. These can
include temporary vectors used to reconstruct strings of digits. Columns
of more than 524,288 rows have a second history of 256 MiB, counted the
same way, which can keep up to 512 MiB of double vectors alive: 608 MiB
with the first, as a column of up to 2,097,152 rows that is in both is
held once.

Both saving and loading copy these columns as above. Both also copy the
numbers that stand for the strings of a column and make a key from a
double vector once a later column is coded from it. A save also copies
the key of a vector stored as a repeat of an earlier one.

Readers detect compression automatically. Using `"none"` avoids features
such as packed ratios and matrix row dictionaries. Repeated names,
unnamed cells, attributes on binding cells and interrupted promises can
still require features that an older reader lacks.

## Examples

``` r
x <- list(a = 1:10, b = letters)
file <- tempfile(fileext = ".rws")
rws_write(x, file)
identical(rws_read(file), x)
#> [1] TRUE
unlink(file)

identical(rws_unserialize(rws_serialize(x)), x)
#> [1] TRUE
```
