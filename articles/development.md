# Building and testing rws

Run these commands from the root of the [rws
repository](https://github.com/kevinushey/rws).

All three builds compile the bundled Zstandard sources in `src/zstd`.
Keep that directory with the package so the reader and writer use the
same compression APIs on every platform.

## Floating-point compiler options

Compile rws with standard IEEE 754 arithmetic. For example, rws can
store `0.3` as the integer 3 and a divisor of 10. Replacing division
with multiplication by a rounded reciprocal gives the next double above
`0.3`. Fast-math can also make the compiler assume that values such as
`NA_real_`, `NaN` and infinity never occur.

For the R package, remove `-ffast-math`, `-Ofast`, `-ffp-model=fast`,
`-funsafe-math-optimizations`, `-freciprocal-math`, `-fno-signed-zeros`
and `-ffinite-math-only` from your C compiler flags. Check
`~/.R/Makevars` if you see these flags during installation. You can
still use `-O2` or `-O3`.

The CMake and Cargo builds disable fast-math for rws without changing
how the application is compiled. The compiler rejects known incompatible
settings. Since some optimizations have no corresponding compiler macro,
rws also checks the bits produced by its decimal decoder at
initialization. If that check fails, rebuild the library with standard
floating-point options and restart R.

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

The first release designated stable will set the compatibility boundary.
Every subsequent release must still read files and raw vectors produced
by earlier stable releases, including their documented sharing and
binding behavior. At that first release, record the release name here
and in the user documentation and verify the fixture suite with the
release build. The format version and the package version are
independent.

The suite already reads frozen development snapshots for formats 1 and
2. These are regression inputs. Keeping them does not extend the release
guarantee to development builds. The first format 2 snapshot used commit
`395b94a`, R 4.6.1, `aarch64-apple-darwin23` and `C.UTF-8`. The two
snapshots share the object definitions in `tests/fixtures/v1/values.R`.
Each has its own manifest and checksums.

After installing the package under test, run the compatibility and
header tests from the repository root.

``` sh
(cd tests && RWS_TESTS='format-compatibility|header' Rscript run.R)
```

### Changing the writer

A change to compression level, sampling or the choice between existing
encodings can change output bytes. It must preserve the meaning of every
existing encoding. This includes implicit rules such as which payloads
enter a history and when they leave it.

1.  If decoding requires a new rule, allocate an unused feature bit in
    `src/rws-format.h`. Keep existing assignments and decoding rules.
    Mark the feature only when the writer uses it. Validate dependencies
    in `src/rws-format.c` before restoring bindings. A change to the
    header layout itself needs a new format version and a reader for the
    previous layout.

2.  Add a small example to `tools/write-format-fixtures.R`. With the
    intended writer installed, generate candidates in an empty
    directory.

    ``` sh
    out=$(mktemp -d)
    Rscript --vanilla tools/write-format-fixtures.R "$out"
    ```

3.  Check that the new file requires the intended feature. Add only the
    new example to `tests/fixtures/v2/` and record its writer commit,
    compression mode, checksum and coverage in `manifest.tsv`. Never
    regenerate the checked-in files in place. For another format
    version, start a new directory.

4.  Test the restored objects in
    `tests/suite/test-format-compatibility.R` and add rejection cases to
    `tests/suite/test-header.R`. The suite compares the union of the
    frozen version 2 bitmaps with the features recognized by the reader.
    That check catches missing feature examples. The object tests check
    what the reader actually restores.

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
