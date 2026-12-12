# rws

<!-- badges: start -->
[![R-CMD-check](https://github.com/kevinushey/rws/actions/workflows/R-CMD-check.yaml/badge.svg)](https://github.com/kevinushey/rws/actions/workflows/R-CMD-check.yaml)
<!-- badges: end -->

rws saves and restores R workspaces while preserving shared objects. If
two data frames share a column, rws writes that column once. When you
load the workspace, the two data frames still share one copy in memory.
As usual in R, editing a value in one data frame leaves the other unchanged.

You can use rws as an R package or [from C](#use-from-c). Both require
R 3.6 or later on a little-endian platform.


## Install the R package

To install rws from GitHub, you'll need a C compiler and the `remotes`
package.

```r
install.packages("remotes")  # if needed
remotes::install_github("kevinushey/rws")
```

If you already have a local checkout, run `R CMD INSTALL .` from the
repository root.


## Save and load a workspace

By default, `rws_save()` saves everything in the global environment,
including hidden names such as `.Random.seed`. If the save fails,
any existing file at the destination stays intact.

```r
library(rws)

sales <- c(12, 18, 20)
total <- function() sum(sales)

rws_save("workspace.rws")
```

`rws_load("workspace.rws")` restores the objects to the global environment
and can overwrite objects with the same names. To inspect a workspace
without replacing anything, load it into a new environment. `rws_load()`
invisibly returns the names of the restored objects in sorted order.

```r
restored <- new.env()
loaded <- rws_load("workspace.rws", envir = restored)
restored$total()  # 50
```

`restored$total()` uses `restored$sales`. You can change the figures in
the new environment and recalculate the total independently.

```r
restored$sales[1] <- 22
restored$total()  # 60
total()           # 50

rws_save("revised.rws", envir = restored)
```


## Save a single object

Use `rws_write()` and `rws_read()` for one object. Like `readRDS()`,
`rws_read()` returns the object so you can choose its name.

```r
rws_write(mtcars, "cars.rws", compress = TRUE)
cars <- rws_read("cars.rws")
```

To keep the data in memory, serialize the object to a raw vector.

```r
bytes <- rws_serialize(mtcars)
cars <- rws_unserialize(bytes)
```

rws uses its own file format. If someone needs to read your data with
base R, use `save()` for an `.RData` file or `saveRDS()` for an `.rds` file.


## When to use compression

Leave compression off (the default) for faster saves and loads. To
reduce file size, pass `compress = TRUE` to `rws_save()`, `rws_write()`,
or `rws_serialize()`. The readers detect compression automatically.

rws bundles [Zstandard](https://facebook.github.io/zstd/) for lossless
compression. How much space you save depends on the data. In one benchmark,
a data frame with ten million rows and six columns of mixed types took
**22% of the uncompressed space**. Saving took just over three times as long
and loading took about 1.5 times as long. Random bytes barely compressed at all.

You can read files across supported versions of R. If you exchange files
with a build that lacks IEEE 754 double-precision division, leave
compression off. Such builds can't read some compressed numeric vectors.


## What gets restored

- rws saves promises and active bindings without evaluating them.
  Locked bindings stay locked.
- Shared vectors stay shared, even across different lists or data frames.
  One exception is compiled code. rws uses R's own serializer for it,
  so vectors inside compiled code can be duplicated. Another is a list
  that holds, inside an environment, a copy of itself with other
  attributes. Elements that nothing else refers to are written for both.
- rws records package namespaces by name. If R can't load a namespace,
  it warns and substitutes the global environment.
- External pointers come back as null pointers and weak references
  come back empty. Reopen resources such as database connections after
  loading.

See `?rws_save` and `?rws_write` for details and exceptions.


## Use from C

Call `rws_init()` after initializing R and before the first call to any
other rws function. Make all calls on the thread running R. The R package
handles initialization automatically.

```c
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
signals failures as R errors. See the [public header](inst/include/rws.h)
for the full C API.

### Link with CMake

If the rws source is in a subdirectory named `rws`, link your application
to `rws::rws`.

```cmake
add_subdirectory(rws)
target_link_libraries(app PRIVATE rws::rws)
```

The target is static by default and supplies R's headers and shared
library when available. [FindR.cmake](cmake/FindR.cmake) checks the
`R_HOME` CMake variable, then the `R_HOME` environment variable, then
`PATH`. You can also define your own `R::R` target before adding rws.

One build of rws works across supported R versions. Your application
selects which R library to load, and `rws_init()` adapts to that version.
The [embedding test](tests/embed/run-embed.cmake) shows how to select
an R installation on Linux, macOS, and Windows.


## Development

After installing the R package, run its tests from the repository root.

```sh
(cd tests && Rscript run.R)
```

Build and test the standalone C library from the same directory.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

To test the same build with additional R installations, add their home
directories to the first `cmake` command. For example, use
`"-DRWS_TEST_R_HOMES=/opt/R/3.6.3/lib/R;/opt/R/4.4.3/lib/R"`.

To check that files written under one version of R can be read under
another, pass the home directories to the cross-version script. It
installs the working tree for each R in a temporary library, writes a set
of objects under each, and reads every file under every R.

```sh
Rscript tools/cross-version.R /opt/R/3.6.3/lib/R /opt/R/4.4.3/lib/R
```

For implementation details, see the [file format](src/rws-internal.h),
[numeric compression](src/rws-filter.c), and [R compatibility code](src/rws-compat.c).
