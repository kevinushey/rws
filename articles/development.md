# Building and testing rws

Run these commands from the root of the [rws
repository](https://github.com/kevinushey/rws).

All three builds compile the bundled Zstandard sources in `src/zstd`.
Keep that directory with the package so the reader and writer use the
same compression APIs on every platform.

## R package

Install the package from your checkout before running the test suite.

``` sh
R CMD INSTALL .
(cd tests && Rscript run.R)
```

To run a subset of the tests, set `RWS_TESTS` to a regular expression
that matches the test file names. For example, to run the sharing tests,
use `(cd tests && RWS_TESTS=sharing Rscript run.R)`.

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

## Read files across R versions

To check that files written under one version of R can be read under
another, pass the home directories to the cross-version script. It
installs the working tree for each R in a temporary library, writes a
set of objects under each, and reads every file under every R.

``` sh
Rscript tools/cross-version.R /opt/R/3.6.3/lib/R /opt/R/4.4.3/lib/R
```

## Check format compatibility

The test suite reads a fixed set of files and raw vectors captured
starting at commit `afe854b`. This gives us a baseline for future
changes to rws. The tests check the restored values, sharing and binding
behavior. The writer can change how it compresses the same data.

``` sh
(cd tests && RWS_TESTS=format-compatibility Rscript run.R)
```

When adding an encoding, add a small example to
`tools/write-format-fixtures.R` and run it in an empty output directory
with the intended writer installed. Check that the example actually uses
the encoding. Keep the existing files and copy the new example into the
directory for the writer’s format under `tests/fixtures/`. Record the
writer commit, compression mode, checksum and coverage in `manifest.tsv`
and add a reader test in `tests/suite/test-format-compatibility.R`. For
a new format version, start a separate fixture directory.

## Rust crate

Test the Rust crate through R’s front-end, which sets `R_HOME` and the
library paths that R needs. Without `R_HOME`, the test only checks that
the crate links without R.

``` sh
R CMD cargo test
```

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
format](https://github.com/kevinushey/rws/blob/main/src/rws-format.h),
[numeric
compression](https://github.com/kevinushey/rws/blob/main/src/rws-filter.c),
[R compatibility
code](https://github.com/kevinushey/rws/blob/main/src/rws-compat.c), and
the [declarations of
R](https://github.com/kevinushey/rws/blob/main/src/rws-r.h) that stand
in for R’s headers.
