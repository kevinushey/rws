# rws

A C library for saving and loading R workspaces with two goals:

- **Speed.** Vector data moves between memory and the file without
  conversion or intermediate copies, and each distinct string is written and
  re-created once.

- **Sharing.** An object reachable in more than one way -- a vector bound to
  two names, a column common to several data frames, a function body used by
  many closures -- is written once, and is one object again after loading.
  R's own serialization writes, and then allocates, a copy per reference.

The library can be pulled into a CMake project, and is also an R package so
that it can be loaded and tested from an R session.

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
```

## Use from C

```c
#include <rws.h>

rws_save(R_GlobalEnv, "workspace.rws");
SEXP names = rws_load("workspace.rws", R_GlobalEnv);
```

`inst/include/rws.h` documents the whole interface. Every function signals
failure as an R error, after releasing the files and buffers it owns, and a
failed save leaves any existing file at the destination untouched.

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

## What is saved, and how it differs from save() and load()

- All bindings are saved, including those whose names start with a dot.

- Promises are not forced and active bindings are not evaluated; both are
  saved as they are. Locked bindings and locked environments stay locked.

- References to the saved environment itself -- such as the environments of
  functions defined in it -- are stored symbolically, and refer to the
  environment that is loaded into. A workspace saved from the global
  environment and loaded into another environment is self-contained there.

- Namespaces, attached packages and the global, base and empty environments
  are saved by name, as R does.

- Compiled code is not saved. A function comes back uncompiled, and R's JIT
  compiles it again when it is used.

- External pointers come back as null pointers and weak references come
  back empty, as with R's serialization.

## Compatibility

R 3.6 or later. Entry points that are stable across R 3.6 to 4.6 are called
directly. The few that are not live in `src/rws-compat.h`: R 4.5 and 4.6 get
the documented replacements for the accessors that older versions rely on
and newer versions no longer declare, and versions before R 4.2 get
stand-ins for the entry points they lack. The file format does not depend on
the version of R, so a file written under one version can be read under
another.

Before R 4.0 there are no reference counts to show that an object has a
single owner, so every object is looked up among those already written.
Sharing is preserved all the same, but saving many small objects is slower
than it is under later versions.

## Limitations

- Little-endian platforms only.

- No compression.

- Promises that are not bound to a variable, `...` lists, builtins and
  ALTREP vectors other than R's attribute wrappers have no faithful
  representation in terms of R's API, so R's own serialization is embedded
  for them. Environments inside such an object are still shared with the
  rest of the file, but vectors inside it are not. A compact sequence such
  as `1:n` stays compact.

- A sorted vector keeps its data but not the note that it is sorted.

- Malformed input in rws's own format is reported as an error. Embedded R
  serialization is only as robust against corrupt input as R's
  `unserialize()`.

## Format

A file is a 13-byte header, a stream of items, and an end marker. Each
item starts with a tag byte holding its kind and three flags (has
attributes, is S4, is shared). A shared item takes the next object id, and
later occurrences are references to that id. A few fixed objects, such as
`NULL` and the global environment, are a bare tag and never shared items.
Objects with identity, such as symbols and other environments, always are.
The rest are shared items only if they may be reachable more than once:
under R 4.0 and later, R's reference counts say which those are, so
unshared data costs neither a table entry nor an id; earlier versions keep
no such counts, so there all of them are. Strings have their own id space.
`src/rws-internal.h` has the details.

## Development

```r
devtools::test()
```
