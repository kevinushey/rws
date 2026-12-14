# rws

rws saves and restores R workspaces while preserving shared objects. If
two data frames share a column, rws writes that column once. When you
load the workspace, the two data frames still share one copy in memory.
As usual in R, editing a value in one data frame leaves the other
unchanged.

You can use rws as an R package, [from C](#use-from-c), or [from
Rust](#use-from-rust). All require R 3.6 or later on a little-endian
platform.

## Install the R package

To install rws from GitHub, you’ll need a C compiler and the `remotes`
package.

``` r

install.packages("remotes")  # if needed
remotes::install_github("kevinushey/rws")
```

If you already have a local checkout, run `R CMD INSTALL .` from the
repository root.

## Save and load a workspace

By default,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
saves everything in the global environment, including hidden names such
as `.Random.seed`. If the save fails, any existing file at the
destination stays intact.

``` r

library(rws)

sales <- c(12, 18, 20)
total <- function() sum(sales)

rws_save("workspace.rws")
```

`rws_load("workspace.rws")` restores the objects to the global
environment and can overwrite objects with the same names. To inspect a
workspace without replacing anything, load it into a new environment.
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
invisibly returns the names of the restored objects in sorted order.

``` r

restored <- new.env()
loaded <- rws_load("workspace.rws", envir = restored)
restored$total()  # 50
```

`restored$total()` uses `restored$sales`. You can change the figures in
the new environment and recalculate the total independently.

``` r

restored$sales[1] <- 22
restored$total()  # 60
total()           # 50

rws_save("revised.rws", envir = restored)
```

## Save a single object

Use
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
for one object. Like [`readRDS()`](https://rdrr.io/r/base/readRDS.html),
[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
returns the object so you can choose its name.

``` r

rws_write(mtcars, "cars.rws", compress = TRUE)
cars <- rws_read("cars.rws")
```

To keep the data in memory, serialize the object to a raw vector.

``` r

bytes <- rws_serialize(mtcars)
cars <- rws_unserialize(bytes)
```

rws uses its own file format. If someone needs to read your data with
base R, use [`save()`](https://rdrr.io/r/base/save.html) for an `.RData`
file or [`saveRDS()`](https://rdrr.io/r/base/readRDS.html) for an `.rds`
file.

A small model or function can keep a large dataset alive. [Why is my
saved object so
large?](https://github.com/kevinushey/rws/blob/main/vignettes/object-size.Rmd)
shows how to find the data and avoid saving it unnecessarily.

## When to use compression

Choose a `compress` mode for
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md),
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
or
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md).
All four modes are lossless. Readers detect the encoding automatically.

| Mode | When to use it |
|----|----|
| `"none"` or `FALSE` (default) | Leave compression off for quick saves and loads. |
| `"fast"` | Compress quickly by reusing decisions on similar blocks and skipping extra passes for outliers and smaller blocks. |
| `"balanced"` or `TRUE` | Sample numeric data for savings from integer differences, byte alignment, handling outliers or splitting blocks. |
| `"compact"` | Spend more time and memory looking for smaller encodings, including patterns shared across columns and repeated data. |

rws bundles [Zstandard](https://facebook.github.io/zstd/) for lossless
compression. How much space you save depends on the data. In one
benchmark, using `compress = TRUE`, a data frame with ten million rows
and six columns of mixed types took **22% of the uncompressed space**.
Saving took just over three times as long and loading took about 1.5
times as long. Random bytes barely compressed at all.

All compressed modes use Zstandard level 1 for numeric data. Higher
levels took several times longer to save and left numeric data no
smaller in our measurements. Only text and code shrank further, by 12%
to 20% at level 6. For eligible text and metadata blocks, `"compact"`
also tries level 6 and keeps it only when smaller.

Older readers reject files that use encodings they don’t support, such
as integer differences, string dictionaries or prediction across
columns. Leave compression off when writing files for those versions.

You can read files across supported versions of R. If you exchange files
with a build that lacks IEEE 754 double-precision division, leave
compression off. Such builds can’t read some compressed numeric vectors.

## What gets restored

- rws saves promises without forcing them and preserves active and
  locked bindings. Active bindings normally stay unevaluated. When R
  serializes compiled code or private ALTREP state, its namespace check
  can call an active `.__NAMESPACE__.` binding or an active `spec`
  binding in the environment it names.
- Shared vectors stay shared, even across different lists or data
  frames. One exception is compiled code. rws uses R’s own serializer
  for it, so vectors inside compiled code can be duplicated. Another is
  a list that holds, inside an environment, a copy of itself with other
  attributes. Elements that nothing else refers to are written for both.
- rws records package namespaces by name. If R can’t load a namespace,
  it warns and substitutes the global environment.
- By default, external pointers come back as null pointers and weak
  references come back empty. A package can use
  [`rws_register_wrapper()`](https://kevinushey.github.io/rws/reference/rws_register_wrapper.md)
  to save the data it needs to rebuild an object, even when the object
  is nested inside a list or workspace.
- rws includes wrappers for terra rasters, vectors, extents, raster
  datasets and collections. Save these objects directly. Large rasters
  can still depend on external files.
- Reading a wrapped object can load a package and run its reconstruction
  method. Only read data you trust.

Earlier development versions included an xml2 wrapper. To recover files
written with that wrapper, open them with the version that wrote them
and export the XML before upgrading. Without a registered wrapper,
saving an xml2 object loses its live pointers on reload.

See
[`?rws_save`](https://kevinushey.github.io/rws/reference/rws_save.md)
and
[`?rws_write`](https://kevinushey.github.io/rws/reference/rws_write.md)
for details and exceptions. For examples with igraph, terra, lme4 and
ggplot2, see [Saving objects from other
packages](https://github.com/kevinushey/rws/blob/main/vignettes/packages.Rmd).

## Use from C

Call `rws_init()` after initializing R and before the first call to any
other rws function. Make all calls on the thread running R. The R
package handles initialization automatically.

``` c
#include <rws.h>

SEXP save_and_load(SEXP target)
{
  rws_init();

  rws_options options = { 0 };
  options.compress = 1;
  rws_save(R_GlobalEnv, "workspace.rws", &options);
  return rws_load("workspace.rws", target);
}
```

Pass `NULL` in place of `&options` for uncompressed output. The library
signals failures as R errors. See the [public
header](https://github.com/kevinushey/rws/blob/main/inst/include/rws.h)
for the full C API.

The C library uses the wrappers registered in the running R session.
Reading a file with wrapped objects requires the rws R package and the
corresponding registrations.

The library itself includes none of R’s headers and links against none
of R’s symbols. It looks up R’s functions by name when you initialize
it. `rws_init()` looks in the R your program is linked against. If your
program instead loads R’s library at run time, call `rws_init_with()`
and pass a function that looks up a name in that library.

``` c
static void* lookup(const char* name, void* data)
{
  return dlsym(data, name);
}

rws_init_with(lookup, r_library);
```

### Link with CMake

If the rws source is in a subdirectory named `rws`, link your
application to `rws::rws`.

``` cmake
add_subdirectory(rws)
target_link_libraries(app PRIVATE rws::rws)
```

With Microsoft’s compiler, C code must include `rws.h` before any of R’s
own headers, which that compiler does not otherwise accept as C. C++
code can include them in any order.

The target is static by default and supplies R’s headers and shared
library when available.
[FindR.cmake](https://github.com/kevinushey/rws/blob/main/cmake/FindR.cmake)
checks the `R_HOME` CMake variable, then the `R_HOME` environment
variable, then `PATH`. You can also define your own `R::R` target before
adding rws.

One build of rws works across supported R versions. Your application
selects which R library to load, and `rws_init()` adapts to that
version. The [embedding
test](https://github.com/kevinushey/rws/blob/main/tests/embed/run-embed.cmake)
shows how to select an R installation on Linux, macOS, and Windows.

## Use from Rust

The `rws-sys` crate in this repository declares the C API and builds the
library from source. You need a C compiler, but not R: the build looks
for no R installation, and the result links into a program that loads R
at run time.

``` toml
[dependencies]
rws-sys = "0.1"

# Cargo otherwise builds the C code of a debug build without optimization.
[profile.dev.package.rws-sys]
opt-level = 3
```

To use the development version, replace the dependency above with
`rws-sys = { git = "https://github.com/kevinushey/rws" }`. The [crate
README](https://github.com/kevinushey/rws/blob/main/rust/README.md)
shows how to save a workspace.

Initialize the library once R is running, on the thread that runs R.
With R’s library opened by [libloading](https://docs.rs/libloading), the
lookup function is a few lines.

``` rust
use std::ffi::{c_char, c_void, CStr};

unsafe extern "C" fn lookup(name: *const c_char, data: *mut c_void) -> *mut c_void {
    let library = &*(data as *const libloading::Library);
    match library.get::<*mut c_void>(CStr::from_ptr(name).to_bytes_with_nul()) {
        Ok(symbol) => *symbol,
        Err(_) => std::ptr::null_mut(),
    }
}

unsafe fn initialize(r: &libloading::Library) {
    rws_sys::rws_init_with(lookup, r as *const libloading::Library as *mut c_void);
}
```

The functions then match the C API, for example
`rws_sys::rws_save(env, path, options)`. Each one signals failure as an
R error, which is a `longjmp`. Call them where your program already
catches R errors, such as under `R_ToplevelExec()`, and from frames that
hold nothing with a destructor. `rws_sys::SEXP` is a pointer type of its
own, so cast it to and from the `SEXP` of whichever R bindings you use.

## Development

After installing the R package, run its tests from the repository root.

``` sh
(cd tests && Rscript run.R)
```

Build and test the standalone C library from the same directory.

``` sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

To test the same build with additional R installations, add their home
directories to the first `cmake` command. For example, use
`"-DRWS_TEST_R_HOMES=/opt/R/3.6.3/lib/R;/opt/R/4.4.3/lib/R"`.

To check that files written under one version of R can be read under
another, pass the home directories to the cross-version script. It
installs the working tree for each R in a temporary library, writes a
set of objects under each, and reads every file under every R.

``` sh
Rscript tools/cross-version.R /opt/R/3.6.3/lib/R /opt/R/4.4.3/lib/R
```

Test the Rust crate through R’s front-end, which sets `R_HOME` and the
library paths that R needs. Without `R_HOME`, the test only checks that
the crate links without R.

``` sh
R CMD cargo test
```

To preview the package website, run
[`pkgdown::build_site()`](https://pkgdown.r-lib.org/reference/build_site.html)
from the repository root. The generated site goes in `docs/`.

For a walkthrough of the implementation, see [How rws saves and restores
a
workspace](https://github.com/kevinushey/rws/blob/main/vignettes/implementation.Rmd).
If you installed rws with vignettes, you can open it in R with
[`vignette("implementation", package = "rws")`](https://kevinushey.github.io/rws/articles/implementation.md).

The source also describes the [file
format](https://github.com/kevinushey/rws/blob/main/src/rws-internal.h),
[numeric
compression](https://github.com/kevinushey/rws/blob/main/src/rws-filter.c),
[R compatibility
code](https://github.com/kevinushey/rws/blob/main/src/rws-compat.c), and
the [declarations of
R](https://github.com/kevinushey/rws/blob/main/src/rws-r.h) that stand
in for R’s headers.
