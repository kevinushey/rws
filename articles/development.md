# Building and testing rws

Run these commands from the root of the [rws
repository](https://github.com/kevinushey/rws).

All three builds use the bundled copy of Zstandard by default. You can
link against an installed `libzstd` instead. The choice is made at build
time and files can be read with either build.

## R package

Install the package from your checkout before running the test suite.

``` sh
R CMD INSTALL .
(cd tests && Rscript run.R)
```

To run a subset of the tests, set `RWS_TESTS` to a regular expression
that matches the test file names. For example, to run the sharing tests,
use `(cd tests && RWS_TESTS=sharing Rscript run.R)`.

To use an installed Zstandard library, set `RWS_USE_SYSTEM_ZSTD=1`. Use
`--preclean` when switching between builds so R recompiles the
compression code.

``` sh
RWS_USE_SYSTEM_ZSTD=1 R CMD INSTALL --preclean .
```

The build uses `pkg-config` when it can find `libzstd` and otherwise
links with `-lzstd`. If you need to set the search paths yourself, use
`RWS_ZSTD_CPPFLAGS` and `RWS_ZSTD_LDFLAGS`. For a shared library, the
loader must also find it when R loads the package. This Linux example
sets both the link-time and runtime search paths.

``` sh
RWS_USE_SYSTEM_ZSTD=1 \
  RWS_ZSTD_CPPFLAGS="-I/opt/zstd/include" \
  RWS_ZSTD_LDFLAGS="-L/opt/zstd/lib -Wl,-rpath,/opt/zstd/lib" \
  R CMD INSTALL --preclean .
```

## C library

Build the standalone library with CMake and run its embedding tests.

``` sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

To test the same build with additional R installations, add their home
directories to the first `cmake` command. For example, use
`"-DRWS_TEST_R_HOMES=/opt/R/3.6.3/lib/R;/opt/R/4.4.3/lib/R"`.

Add `-DRWS_USE_SYSTEM_ZSTD=ON` to the first `cmake` command to use an
external library. CMake looks for the `zstd` package, then tries
`pkg-config` for `libzstd`. A parent project can also supply a
`zstd::libzstd` target before calling `add_subdirectory(rws)`.

## Read files across R versions

To check that files written under one version of R can be read under
another, pass the home directories to the cross-version script. It
installs the working tree for each R in a temporary library, writes a
set of objects under each, and reads every file under every R.

``` sh
Rscript tools/cross-version.R /opt/R/3.6.3/lib/R /opt/R/4.4.3/lib/R
```

## Rust crate

Test the Rust crate through R’s front-end, which sets `R_HOME` and the
library paths that R needs. Without `R_HOME`, the test only checks that
the crate links without R.

``` sh
R CMD cargo test
```

Use `R CMD cargo test --features system-zstd` to test the crate with the
`libzstd` found by `pkg-config`.

## Documentation

To preview the package website, run
[`pkgdown::build_site()`](https://pkgdown.r-lib.org/reference/build_site.html)
in R. The generated site goes in `docs/`.

For a walkthrough of the implementation, see [How rws saves and restores
a
workspace](https://kevinushey.github.io/rws/articles/implementation.html).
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
