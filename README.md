
# rws

<!-- badges: start -->
[![R-CMD-check](https://github.com/kevinushey/rws/actions/workflows/R-CMD-check.yaml/badge.svg)](https://github.com/kevinushey/rws/actions/workflows/R-CMD-check.yaml)
<!-- badges: end -->

Tools for saving and loading R workspaces.


## Use from R

```r
rws_save("workspace.rws")              # the global environment
rws_load("workspace.rws")

rws_save("project.rws", envir = env)   # any environment
rws_load("project.rws", envir = other)

rws_write(x, "object.rws")             # a single object
x <- rws_read("object.rws")

bytes <- rws_serialize(x)              # to and from a raw vector
x <- rws_unserialize(bytes)

rws_save("workspace.rws", compress = TRUE)   # smaller, and slower
rws_load("workspace.rws")                    # reads either kind
```


## Use from C

```c
#include <rws.h>

rws_init();   /* once, after R is initialized */

rws_save(R_GlobalEnv, "workspace.rws", NULL);
SEXP names = rws_load("workspace.rws", R_GlobalEnv);

rws_options options = { 0 };
options.compress = 1;
rws_save(R_GlobalEnv, "workspace.rws", &options);
```

`inst/include/rws.h` documents the whole interface. Every function signals
failure as an R error, after releasing the files and buffers it owns, and a
failed save leaves any existing file at the destination untouched.

`rws_init()` comes before any other call. It finds out which version of R
is running and what that R has, and sets the library up for it: one build
of the library works with every version of R that it supports, whichever
of them it was built with. See Compatibility.


## Use from CMake

```cmake
add_subdirectory(rws)        # or FetchContent
target_link_libraries(app PRIVATE rws::rws)
```

`rws::rws` is a static library by default and carries R's include directory,
and R's shared library when there is one. R is located with
`cmake/FindR.cmake`, which looks at the `R_HOME` CMake variable, then the
`R_HOME` environment variable, then the `PATH`. A project that locates R its
own way can define an `R::R` target before adding this directory, and that
target is used instead.

To build the library on its own and run the test that embeds R:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

The test can also be run under other installations of R than the one the
library was built with, without building it again. `RWS_TEST_R_HOMES` is a
list of their home directories:

```sh
cmake -S . -B build "-DRWS_TEST_R_HOMES=/opt/R/3.6.3/lib/R;/opt/R/4.4.3/lib/R"
```


## What is saved

An object that has been written and read back is the object that R's own
`serialize()` and `unserialize()` would have given, with one difference:
what was one object reachable in several ways is one object still. In
particular:

- Strings keep their bytes and their encoding marks. A string with no mark
  is in the encoding of the session that wrote it; a session with another
  encoding converts it when reading, as R does.

- Attributes keep their order.

- Compiled code is kept, for functions and for the promises of a call's
  arguments, and so is what R's JIT compiler has decided about a function.

- Promises in an environment are kept as they are, including one whose
  code is another promise and one that was given its value without being
  forced, which still has its environment. A forced promise without an
  environment stays without one, where R's `unserialize()` gives it the
  base environment. The promises of a `...` list are kept too, and one
  that was passed on to another function is still the same promise
  there.

- Environments keep their layout: whether they have a hash table, how large
  it is, and the order of their bindings, which is the order that `names()`
  and `as.list()` give them in.

- In the saved frame of a function call, `missing()` still says which
  arguments were not given.

- A vector that R knows to be sorted, or to have no missing values, is
  still known to be.

- A copy of a vector with other attributes, which R keeps as an attribute
  wrapper around the vector, still shares its data with it. A wrapper that
  knows nothing about the vector is written as the vector it stands for,
  as R writes it, which leaves out the attributes it hides; if the vector
  inside is written too, whichever of the two comes second refers to the
  data of the other, and comes back as a wrapper around it. Lists and
  the wrappers around them do the same. The exceptions are a vector that
  is reached from inside its own wrapper, which is written in full and
  comes back with data of its own, and a list and its wrapper where one
  is reached from inside the other, which come back as two lists of the
  same elements.

- Namespaces, attached packages and the global, base and empty environments
  are saved by name. A namespace that cannot be loaded when reading is
  replaced by the global environment, with R's warning.

- External pointers come back as null pointers and weak references come
  back empty.

R's API does not reach all of this, so some of it is done through R's
internals; see Compatibility.


## How it differs from save() and load()

- All bindings are saved, including those whose names start with a dot.

- Promises are not forced and active bindings are not evaluated; both are
  saved as they are. Locked bindings and locked environments stay locked.

- References to the saved environment itself -- such as the environments of
  functions defined in it -- are stored symbolically, and refer to the
  environment that is loaded into. A workspace saved from the global
  environment and loaded into another environment is self-contained there.

- `rws_load()` returns the names of what it loaded in the order `load()`
  does for a workspace saved whole: sorted.


## Compression

Output is not compressed unless asked for, with `compress = TRUE` from R or
`rws_options` from C. Reading needs no option.

Compression is done by [Zstandard](https://facebook.github.io/zstd/), whose
sources are bundled in `src/zstd`, so nothing has to be installed for it.
The bundled copy is built with all of its symbols renamed, and a program
that links its own copy of Zstandard, as R itself may, can link rws as
well.

Zstandard works on bytes: it finds runs of them that repeat, and spends
fewer bits on the bytes that occur most. The bytes of numbers seldom oblige,
so a numeric vector gets some help before Zstandard sees it. Each 256 KiB
of one is written in whichever of these ways comes out smallest, of those
that are tried:

- Packed. Integers, logical values and factor codes are stored as their
  distance from the smallest of them, in as many bits as the largest
  distance takes, with one value set aside for `NA`. That is one bit for
  each element of a logical vector with no missing values, and four for a
  factor with 12 levels. Doubles are packed in the same way when they are
  whole numbers, or whole numbers divided by a power of ten: dates, times,
  counts, and numbers rounded to a few decimal places. The packed bits are
  then compressed too, if that helps.

- Shuffled. The first byte of every element, then the second byte of every
  element, and so on, and then compressed. This does best on sorted values
  and on long runs.

- As it is, if neither makes it smaller.

Packing is not tried where compressing the shuffled bytes has already
done twice as well as packing would. A vector of less than 4 KiB gets
none of this, and is compressed along with whatever is written around it.

A vector is read back bit for bit however it was written. Doubles are only
packed where dividing by the power of ten gives the very same number, and a
block's negative zeros, infinities and `NaN`s, missing values among them,
are kept on the side.

How much is saved depends entirely on the data. As a guide, on one machine
and with vectors of ten million elements:

| Data | Size, compared to uncompressed |
|---|---|
| Doubles that are all zero | under 0.1% |
| Logical values | 3%, or 5% with missing values |
| Sorted integer keys | 5% |
| Factor codes with 12 levels | 11% |
| Doubles holding whole numbers below 1000 | 16% |
| Doubles rounded to two decimal places | 22% |
| A data frame of six mixed columns | 22% |
| Doubles from `runif()` | 56% |
| Strings, one million distinct among ten million | 76% |
| Random bytes | 100% |

At worst, compressing adds a few bytes for each vector and for every
256 KiB.

Without compression, the data of a vector goes from memory to the file, and
back, untouched. With it, each vector is compressed as it is written and
decoded straight into the new vector as it is read. Saving the data frame
above took a little over three times as long compressed, and loading it
nearly half as long again; `saveRDS()` with its default gzip compression
took 39 times longer to save it and 15 times longer to load it, for a file
two fifths larger.


## Compatibility

R 3.6 or later, and one build of the library for all of them. It does not
matter which version of R the library was built with: `rws_init()` asks the
running R for its version and looks up by name the entry points that not
every version has, and then chooses how to do each thing that differs
between versions. Where the running R has the documented entry point for
something, as R 4.5 and 4.6 do for what older versions leave to accessors
that newer ones no longer export, that is used. Where it does not, the
accessors are, or a stand-in for an entry point that versions before R 4.2
lack. The R package calls `rws_init()` when it is loaded.

Entry points that are in R's API and that every version from R 3.6 to 4.6
exports are called directly. The others are in `src/rws-compat.c`, and
none of them is linked against, so a program that uses the library starts
under a version of R that lacks one. The file format does not depend on the
version of R either, so a file written under one version can be read under
another.

Which R a program runs under is for the program to arrange, as it is for
any program that embeds R: `rws_init()` goes by the R that has been loaded.
On Linux and Windows that is the `libR.so` or `R.dll` that the loader finds
first, through `LD_LIBRARY_PATH`, which `R CMD` sets, or the `PATH`. On
macOS a program names R's library by the full path of the one it was
linked against, and so does `librws` when it is built as a shared library,
so each has to be pointed at the `libR.dylib` of another installation to
run under it, with `install_name_tool -change`. The test does all of these
in `tests/embed/run-embed.cmake`.

Before R 4.0 there are no reference counts to show that an object has a
single owner, so every object is looked up among those already written.
Sharing is preserved all the same, but saving many small objects is slower
than it is under later versions. One thing is not shared there: R 3.6
passes a promise on through `...` as it is, where later versions wrap it in
a new one, and the frame it is bound in then writes it again, as R's
serialization does. After loading it is evaluated once for that frame and
once for the `...` list.

Doubles that were packed as whole numbers divided by a power of ten are
read back by dividing again, which gives the same number only where the
division is done in double precision by the rules of IEEE 754. A build
whose compiler does not promise that, such as one for 32-bit x86 without
SSE2 or one made with `-ffast-math`, writes no such blocks, and stops
with an error at one in a compressed file from another build. Files
written without compression have none.

Some of what R's serialization keeps is out of reach of R's API: the flag
behind `missing()`, the flags of the JIT compiler, promises as they are,
and the size and count of an environment's hash table. For those, entry
points that R exports but does not document are used: `LEVELS`,
`SETLEVELS`, `HASHTAB`, `PRCODE`, `PRENV`, `PRVALUE`, `SET_PRCODE`,
`SET_PRENV`, `SET_PRVALUE`, `Rf_allocSExp` and `R_findVarLocInFrame`, along
with the base function `..getNamespace()`. Like the entry points that
differ between versions, the entry points are looked up by name in
`src/rws-compat.c`, so a version of R that takes one away makes
`rws_init()` fail with an error that says which. `..getNamespace()` is
called in `src/rws-read.c`, and without it reading a namespace would be an
R error. `R CMD check` goes by what a package is linked against, and so
does not report any of these as non-API calls: the names that
`src/rws-compat.c` looks up are the record of them.

Under R 3.6, `SYMVALUE` is used as well, for the function of an active
binding in the base environment, which nothing in that version's API gives
without calling it.


## Limitations

- Little-endian platforms only.

- Compression is single-threaded, and Zstandard at its level 1 is the only
  method.

- Compiled code, builtins and ALTREP vectors other than R's attribute
  wrappers are written with R's own serialization, embedded in the file;
  R has no other way to compiled code. Environments inside such an
  object are still shared with the rest of the file, but vectors inside
  it are not: the expression that a function was compiled from is one
  object in R's memory with the body of an uncompiled copy of the
  function, and two after reading. Nor are they shared with each other:
  a vector that compiled code has in it in many places is written for
  each of them, as `serialize()` writes it. A compact sequence such as
  `1:n` stays compact.

- R's serialization writes the global environment by name. Where that is
  the environment being saved, compiled code that has a function of the
  global environment in it, rather than the name of one, still refers
  to the global environment after loading into another one. Where such
  code is the body of a function or the code of a promise, it is
  written as the expression it was compiled from, which R compiles
  again.

- An environment whose hash table has a single chain, or is larger than
  both a million chains and the file, is given a table of the size R
  would choose for its bindings.

- Malformed input in rws's own format is reported as an error. Embedded R
  serialization is only as robust against corrupt input as R's
  `unserialize()`.


## Format

A file is a 14-byte header, the name of the writing session's native
encoding, a stream of items, and an end marker. In a
compressed file, the stream and the end marker are cut into blocks of at
most 256 KiB, each of which says how it was packed and compressed, if it
was. Each item starts with a tag byte holding its kind and three flags (has
attributes, is S4, is shared). A shared item takes the next object id, and
later occurrences are references to that id. A few fixed objects, such as
`NULL` and the global environment, are a bare tag and never shared items.
Objects with identity, such as symbols and other environments, always are.
The rest are shared items only if they may be reachable more than once.
Under R 4.0 and later those are the objects that R's reference counts show
to be, and the elements of a list that is one of them, which a wrapper
around the list can lead to a second time; other data costs neither a table
entry nor an id. Earlier versions keep no such counts, so there all of
them are shared items. Strings have their own id space.
`src/rws-internal.h` has the details.


## Development

```r
devtools::test()
```
