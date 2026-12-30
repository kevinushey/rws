# Describe a file without loading it

`rws_info()` reports what the header of a file says about it: what the
file holds and how it was written. The file is one written by
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
or
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md).

## Usage

``` r
rws_info(file = "workspace.rws")
```

## Arguments

- file:

  The path of the file to describe. On Windows, non-ASCII paths require
  R's native encoding to match the code page used by the Windows file
  APIs.

## Value

A list with these elements:

- `content`:

  `"workspace"` for a file written by
  [`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md),
  or `"object"` for one written by
  [`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md).

- `format`:

  The version of the file format, an integer.

- `compressed`:

  Whether the file was written with compression. The file does not
  record which mode.

- `rws_version`:

  The version of rws that wrote the file, of the class that
  [`packageVersion()`](https://rdrr.io/r/utils/packageDescription.html)
  returns.

- `r_version`:

  The version of R that wrote the file, of the class that
  [`getRversion()`](https://rdrr.io/r/base/numeric_version.html)
  returns.

- `encoding`:

  The name of the native encoding of the session that wrote the file, or
  `NA` if the file does not record one.

## Details

Only the start of the file is read. `rws_info()` restores no objects,
loads no packages and runs no code. It also does not check the rest of
the file: a file that was damaged or cut short after its header is
described as if it were whole, and fails when it is loaded.

The result depends on the file alone, not on what this version of rws
can read. A file that requires a feature this version lacks, as one
written by a later version can, is described like any other, and fails
when it is loaded.

A file that rws did not write is an `rws_corrupt_error`. A file in a
format version whose header this version of rws does not know is an
`rws_unsupported_error`, which names the version. See "Errors" in
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).

## See also

"Format compatibility" in
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).

## Examples

``` r
file <- tempfile(fileext = ".rws")
rws_write(mtcars, file)

info <- rws_info(file)
info$content
#> [1] "object"
info$r_version >= "4.0.0"
#> [1] TRUE
unlink(file)
```
