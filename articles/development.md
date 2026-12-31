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
`-funsafe-math-optimizations`, `-fassociative-math`,
`-freciprocal-math`, `-fno-signed-zeros` and `-ffinite-math-only` from
your C compiler flags. Check `~/.R/Makevars` if you see these flags
during installation. You can still use `-O2` or `-O3`.

The CMake and Cargo builds disable fast-math for rws without changing
how the application is compiled. The build stops with an error for the
incompatible settings that the compiler reports through a macro. GCC
reports each of these that takes effect. Clang reports only
`-ffast-math`, `-Ofast` and `-ffinite-math-only`, so check the other
flags yourself. Since some optimizations have no corresponding compiler
macro, rws also checks the bits produced by its decimal decoder at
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
installs the working tree for each R in a temporary library. Under each
R it writes a set of objects and a workspace in every compression mode,
then it reads every file under every R. A failure names the R that wrote
the file, the R that read it and the compression mode. This tests the
same rws source under different versions of R. To test files from older
versions of rws, see [Check format
compatibility](https://kevinushey.github.io/rws/articles/development.html#check-format-compatibility).

``` sh
Rscript tools/cross-version.R /opt/R/3.6.3/lib/R /opt/R/4.4.3/lib/R
```

## Compare two builds

The comparison script requires R 4.1 or later. To measure the effect of
a change on serialized size and save and load times, install the change
and its base commit into separate libraries. Compare them on the
workspaces in `tools/workspaces.R`.

``` sh
git worktree add ../rws-base "$(git merge-base origin/main HEAD)"
mkdir -p ../lib-base ../lib-change
R CMD INSTALL --preclean -l ../lib-base ../rws-base
R CMD INSTALL --preclean -l ../lib-change .
Rscript tools/compare-builds.R ../lib-base ../lib-change
```

The script loads both builds into one R process and alternates between
them. Each build writes a workspace to memory as a named list of its
variables, in the order
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
writes them, and reads it back. The comparison therefore leaves out file
I/O and the few bytes in which saved bindings differ from a list’s
names. For each workspace and compression mode, the script reports the
bytes written, the fastest write and read times, the extra write time
per MiB saved and whether each build’s round trip is identical.

A workspace that does not come back as it was written is saved in the
working directory, with its bytes and what was read from them. The
script then reads the bytes and writes the workspace a second time, and
reports where that points: at the first read, at the first write or at a
failure that repeats (`tools/round-trip.R`).

Some workspaces need packages or downloads, which the script names
before it measures anything. To measure other inputs the same way, pass
a file of the same form with `--definitions`. Add a workspace to
`tools/workspaces.R` because people keep sessions like it, not because a
change does well on it.

## Measure individual encodings

To reproduce the [encodings
table](https://kevinushey.github.io/rws/articles/encodings.html#what-each-encoding-saved),
start from a clean checkout and unset any `RWS_` environment variables.
Run this on an idle machine. The subshell installs the writer in a fresh
directory under `build/` and stops if installation or any of the three
measurements fails.

``` sh
(
  set -e
  writer=$(git rev-parse --short HEAD)
  mkdir -p build
  runs=$(mktemp -d "$PWD/build/encodings.XXXXXX")
  R CMD INSTALL --preclean -l "$runs" .
  for i in 1 2 3; do
    R_LIBS="$runs" Rscript --vanilla tools/encodings.R "$runs/$i.csv"
  done
  Rscript --vanilla tools/encoding-snapshot.R "$writer" \
    "$runs/1.csv" "$runs/2.csv" "$runs/3.csv"
)
```

Each run checks both round trips and records the fastest of seven writes
and reads. The last command checks that the cases and byte counts agree
across runs, then writes the median times, sizes, switches and writer
revision to `vignettes/encodings.csv`. When updating the table, also
check the machine, R version and examples in the article.

### Measure a collection of workspaces

To check what each enabled compression trial adds to its mode, install
the working tree and run these commands on an idle machine with R 4.1 or
later.

``` sh
Rscript --vanilla tools/measure-codecs.R build/scorecard 5
Rscript --vanilla tools/score-codecs.R build/scorecard
```

The first script saves and loads actual workspace files with the
defaults and with one switch at a time set to zero, always as a pair. It
compares the work of the two by a counter of the processor where there
is one, since elapsed times waver by more than most trials take. It
keeps a CSV for each workspace. To repeat only part of the run, append
the workspace names, or supply `--modes=fast,balanced`. Repeating a mode
replaces its previous trials. Use the same number of runs for every
workspace in that mode.

A full run takes hours. To time only what an earlier run left in doubt,
give the folder of that run, and name the codecs whose code has changed:

``` sh
Rscript --vanilla tools/measure-codecs.R build/scorecard 5 --previous=build/earlier --again=RWS_GRID
```

This checks what every codec saves now and reuses the clear passes of
the earlier run whose saving has hardly moved. Time everything before a
release.

The second script checks that every workspace was measured, writes
`by-workspace.csv` and `scorecard.csv`, and says of each encoding
whether the bytes it saves are worth their time in that mode, and where
it slows down saves that it does not help. A result that noise could
reverse is reported as unclear. You can change the limits in
`tools/codec-scorecard.R` and run just the second script again. The
[scorecard
notes](https://github.com/kevinushey/rws/blob/main/tools/codec-scorecard.md)
describe the criteria and a run of the full corpus.
`tools/benchmark.Rmd` includes the same scorecard for the workspaces it
measures, with the repetition count set by its `iterations` parameter.

## Refresh the benchmark article

The website’s
[benchmark](https://kevinushey.github.io/rws/articles/benchmark.html) is
`tools/benchmark.Rmd` with its results already in it, because measuring
every workspace takes too long to do each time the site is built. To
measure again, install the checkout and run this on an idle machine:

``` sh
Rscript --vanilla tools/benchmark-article.R
```

Commit what it writes to `vignettes/articles/`. The article doesn’t
change until you do, and its last sections say which commit and machine
it measured.

## Check format compatibility

We don’t guarantee to users yet that later releases can read files
written by earlier ones. The suite checks it all the same, against files
written by rws 0.3.0 and later, so that the format never changes by
accident. The format version and the package version are independent.

The suite reads format 2 files in `tests/fixtures/v2/` and checks them
against the object definitions in `tests/fixtures/values.R`. The
manifest records each file’s writer commit and checksum. `99b72ef`, the
commit that set the version to 0.3.0, wrote most of them with R 4.6.1,
`aarch64-apple-darwin23` and `en_US.UTF-8`. The manifest names the later
commit that wrote each file added since. Those builds wrote format 1.
Their files became format 2 by a change of the version byte and the
checksum alone, since none of them uses a rule that format 2 dropped, so
the blocks are still what each writer made.

Never regenerate a checked-in file: its blocks are what the writer named
in the manifest wrote, and the tests check that later builds still read
them. A later writer adds files beside these, as described below.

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

1.  If decoding requires a new rule, allocate the next feature bit in
    `src/rws-format.h` and record its position in `feature_bits` in
    `tests/suite/helper.R`. Keep existing assignments and decoding
    rules. The bitmap grows by a byte when a bit needs one, and older
    readers accept a longer bitmap. rws itself has room for 128 bits: to
    go past that, raise `RWS_FEATURE_WORDS`. Mark the feature only when
    the writer uses it. Validate dependencies in `src/rws-format.c`
    before restoring bindings. A change to the header layout itself
    needs a new format version and a reader for the previous layout.

2.  Add a small example to `tools/write-format-fixtures.R`. With the
    intended writer installed, generate candidates in an empty
    directory.

    ``` sh
    out=$(mktemp -d)
    Rscript --vanilla tools/write-format-fixtures.R "$out"
    ```

3.  Check that the new file requires the intended feature. Add only the
    new example to `tests/fixtures/v2/` and record its writer commit,
    compression mode, checksum and coverage in `manifest.tsv`. Leave the
    other files as they are. For another format version, start a new
    directory.

4.  Test the restored objects in
    `tests/suite/test-format-compatibility.R` and add rejection cases to
    `tests/suite/test-header.R`. The suite compares the union of the
    frozen version 2 bitmaps with the features recognized by the reader.
    That check catches missing feature examples. One feature bit can
    cover several prediction or column methods. The suite checks their
    method IDs in the block payloads as well. The object tests check
    what the reader actually restores.

### Adding an item kind

All 32 values of the five-bit kind field are assigned. Format 2 reserves
the exact tag byte `0x3f` for future kinds. No current writer uses this
tag. Compare the whole byte before masking off the flags. Only `0x1f`
ends the stream. Where an attribute name or the end of an attribute list
is expected, `0x3f` is invalid. An attribute *value* is an ordinary item
position.

After `0x3f`, write the kind ID (32 or higher) as an unsigned LEB128
integer, then one flags byte, then the payload. Keep the low five bits
of the flags byte zero. The flag `0x20` puts attributes after the
payload, `0x40` marks an S4 object and `0x80` gives a shared item the
next object ID before any children. If the item can only be constructed
after its children, specify where it uses the existing postorder marker
and takes its ID instead. References use the ordinary `RWS_REF` tag and
object ID.

Allocate a required feature bit for each new kind and set it whenever
that kind occurs. A reader missing any of those bits must stop at the
header, before assigning workspace bindings. A reader that encounters an
unknown kind or a kind without its required bit must reject the item.

For example, suppose kind 32 stored a single byte. Here are two list
bodies in hexadecimal, including the end marker. Both elements refer to
the same one-byte raw vector.

| Encoding             | List    | First element | Second element | End  |
|:---------------------|:--------|:--------------|:---------------|:-----|
| Existing raw vector  | `91 02` | `8f 01 2a`    | `01 01`        | `1f` |
| Hypothetical kind 32 | `91 02` | `3f 20 80 2a` | `01 01`        | `1f` |

The shared list takes ID 0. In the second row, `20` encodes kind 32,
`80` gives the vector ID 1 and `2a` is the value. The second element
still refers to ID 1. Only the second row would require the new bit.

## Fuzz the reader

Workspaces get shared, so the reader has to reject whatever it cannot
read safely. `tests/fuzz/unserialize.c` is a
[libFuzzer](https://llvm.org/docs/LibFuzzer.html) target that passes
each input to
[`rws_unserialize()`](https://kevinushey.github.io/rws/reference/rws_write.md),
or to
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
if its header says that it holds a workspace. A workspace is loaded into
a new environment and then once more into the same one, so that its
variables are also put in place of ones that are already there. When it
starts, the fuzzer saves a workspace of its own and stops unless that
loads both times, since a workspace that is rejected looks like any
other input. An R error is a clean rejection. A crash, a hang, running
out of memory, a leak or a report from AddressSanitizer or
UndefinedBehaviorSanitizer is a failure. So is an object that contains
itself other than through an environment, external pointer or weak
reference. So is an input that takes R past 4 million cons cells
(`CONS_LIMIT` in the fuzzer), as a reader that allocates cells before
reading them does (#340).

Flipped bytes in a Zstandard frame mostly fail in Zstandard, so the
mutator in `tests/fuzz/mutator.c` also changes what a block’s frames
decode to and compresses that again, and mutations reach the decoders
behind them. It does this for every kind of block that a writer makes,
including the blocks inside another block. A block added to the format
needs a way to be rewritten there. The `rws-fuzz-seeds` test of the
CMake build fails if a format fixture has a block that the mutator does
not find or cannot rewrite. It also fails if a file that the fuzzer
starts from is longer than `max_len` in
`tests/fuzz/unserialize.options`: libFuzzer would start from the
beginning of such a file alone.

[ClusterFuzzLite](https://google.github.io/clusterfuzzlite/) runs the
fuzzer under each sanitizer for an hour every day
(`.github/workflows/fuzz.yaml`). A run keeps the inputs that reached new
code, and the next run starts from them as well as from the format
fixtures and the inputs of earlier findings. Pull requests are not
fuzzed, so a bug that one adds shows up in the next daily run. To fuzz a
branch before then, start the workflow on it by hand.

To run the fuzzer locally, build the image that ClusterFuzzLite uses,
compile the fuzzer in it, and run it in OSS-Fuzz’s runner image. The
image holds a copy of the checkout, so build it again after a change;
only the copy is rebuilt. On Apple silicon, add `--platform linux/amd64`
to each `docker` command.

``` sh
docker build -f .clusterfuzzlite/Dockerfile -t rws-fuzz .
mkdir -p build/fuzz
docker run --rm -e FUZZING_LANGUAGE=c -e SANITIZER=address \
  -v "$PWD/build/fuzz:/out" rws-fuzz compile
docker run --rm -v "$PWD/build/fuzz:/out" gcr.io/oss-fuzz-base/base-runner:ubuntu-24-04 \
  run_fuzzer unserialize -max_total_time=600
```

`SANITIZER=undefined` builds the fuzzer with UndefinedBehaviorSanitizer
instead. The fuzzer writes a failing input to `build/fuzz`. The workflow
uploads one as the `address-artifacts` or `undefined-artifacts` artifact
of its run. To reproduce a failure, pass the input as `/testcase`.

``` sh
docker run --rm -v "$PWD/build/fuzz:/out" -v "$PWD/build/fuzz/crash-1234:/testcase" \
  gcr.io/oss-fuzz-base/base-runner:ubuntu-24-04 reproduce unserialize
```

When the fuzzer finds a bug, add the input to `tests/fixtures/fuzz/`
with the fix, named after its issue like the files already there. A
finding on an input that the reader handles correctly is a bug in the
fuzzer: fix the fuzzer, and add the input to
`tests/fixtures/fuzz/accepted/`. The fuzzer starts from the inputs in
both directories before anything else, so the same mistake would fail at
once.

`tests/suite/test-fuzz-findings.R` checks that the reader rejects each
input of the first kind and reads each of the second, loading an input
that holds a workspace as the fuzzer does. An input of the first kind
must end with the digest of its own bytes, or the reader would reject it
before reaching the bug it was made for. These inputs are bytes of the
format as it was when they were added. If the format changes, the test
names the ones to write again, as it did when the digest changed.

rws reads some objects with R’s own serializer, so the fuzzer also
reaches bugs in R. A finding whose stack is in R’s code below
`R_Unserialize()` is one of those. If R has fixed it since the version
in `.clusterfuzzlite/Dockerfile`, add the fix to
`.clusterfuzzlite/r-patches/`, with the input beside it, and drop both
once that version of R has the fix. Otherwise, report it to R.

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
