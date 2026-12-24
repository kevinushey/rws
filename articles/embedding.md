# Using rws from C and Rust

If your application embeds R, you can save and restore a workspace with
the same C library that the R package uses. The library looks up R’s
functions when you initialize it, so one build works across supported
versions of R. You’ll need R 3.6 or later on a little-endian platform at
run time.

Initialize rws after starting R, with floating-point rounding set to
nearest. Make all calls on the thread running R. The R package handles
initialization automatically. Only `rws_version()` and
`rws_format_version()` don’t use R, so neither rule applies to them.

Other code in the process can later change the rounding mode, or have
the processor treat subnormal numbers as zero. If a read finds that
doubles would not come back exactly, it switches to the default mode,
and when it ends puts back the mode that it switched from. Wrappers that
run after the switch see the default mode, unless other code changes it
again.

Your application can use fast-math in its own sources. The CMake and
Cargo builds disable it for rws. If you build the C sources yourself,
use standard IEEE 754 arithmetic (`-fno-fast-math` with GCC or Clang, or
`/fp:precise` with MSVC). Initialization raises an R error if the
decimal decoder fails its check for exact reconstruction.

## Objects from R packages

A terra `SpatRaster` stores its data behind an external pointer. Saving
the pointer alone would leave you with a null pointer in the next
session. When the terra namespace is loaded, the C library calls
[`terra::wrap()`](https://rspatial.github.io/terra/reference/wrap.html)
to pack the raster before saving it. On read, the library loads terra if
needed and calls
[`terra::unwrap()`](https://rspatial.github.io/terra/reference/wrap.html).

The C and Rust interfaces find wrappers directly in the embedded R
session. The writer checks the object’s classes in order and uses the
first class with a wrapper. For each class it tries these sources in
order.

1.  The session’s `getOption("rws")$wrappers`.
2.  Each loaded package’s `.rws$wrappers`.
3.  The built-in wrappers for terra.

All three work without the rws R package. On read, the library uses only
the source recorded in the file. For a package wrapper it loads the
namespace if needed. For a session wrapper, set the same option before
reading in a new session.

If `wrap` fails,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
writes the object without its wrapper. If `unwrap` is missing or fails,
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
usually leaves the object wrapped. Both warn after the file or the
bindings are in place, so `options(warn = 2)` can turn a completed save
or load into an error. If R needs the original object, for example as a
function’s enclosing environment, the load stops before assigning any
bindings. Single-object operations always stop on wrapper errors. See
[When a wrapper
fails](https://kevinushey.github.io/rws/articles/implementation.html#when-a-wrapper-fails).

Only read data you trust. Reading can load packages and run code even
with unwrapping disabled. Test the result in a fresh session, for
example by calling
[`terra::values()`](https://rspatial.github.io/terra/reference/values.html)
on a restored raster. See [Saving objects from other
packages](https://kevinushey.github.io/rws/articles/packages.html) for
more examples.

## Use from C

If your program links against R, call `rws_init()` before the first call
to any other rws function. Here we save the global environment with
balanced compression, evaluating its promises first as
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
does in R, and load it into another environment. The return value is a
character vector of the names loaded into `target`.

``` c
#include <rws.h>

SEXP save_and_load(SEXP target)
{
  rws_init();

  rws_write_options options = RWS_WRITE_OPTIONS_INIT;
  options.compress = RWS_COMPRESS_BALANCED;
  options.force = 1;
  rws_save(R_GlobalEnv, "workspace.rws", &options);
  return rws_load("workspace.rws", target, NULL);
}
```

Pass `NULL` in place of `&options` for uncompressed output with promises
left unevaluated. The other values of `compress` are
`RWS_COMPRESS_NONE`, `RWS_COMPRESS_FAST` and `RWS_COMPRESS_COMPACT`,
matching the modes of
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
in R. The library signals failures as R errors, with classes that tell
them apart: see [Tell failures apart](#tell-failures-apart) below. See
the [public
header](https://github.com/kevinushey/rws/blob/main/inst/include/rws.h)
for the full C API.

### Options

The three writers take a pointer to `rws_write_options`, and the three
readers a pointer to `rws_read_options`. Start from
`RWS_WRITE_OPTIONS_INIT` or `RWS_READ_OPTIONS_INIT`. Each sets the
structure’s `size` field and leaves every other field zero, which asks
for the default. Options without a size, such as a structure that was
only zeroed, are an R error.

The size lets later releases add fields without breaking your program. A
newer library gives a program built with an older header the defaults
for the fields it doesn’t have. A program built with a newer header can
use an older library, unless it sets a field or a flag that the library
doesn’t have. The call then fails with an R error rather than ignoring
the request.

To learn which library your program runs with before it makes such a
call, use `rws_version()`. It returns major × 10000 + minor × 100 +
patch, so 300 for rws 0.3.0. `rws_format_version()` returns the newest
file format that the library reads and writes. The `RWS_VERSION` and
`RWS_FORMAT_VERSION` macros give the same two numbers for the header
your program was compiled with, so `rws_version() < RWS_VERSION` means
the library is older than the header. Neither function needs R, so you
can call both before `rws_init()`, from any thread, and without catching
R errors.

### Skip wrappers for one call

To inspect a workspace without looking up or calling `unwrap` methods,
set the `RWS_NO_UNWRAP` flag.

``` c
rws_read_options options = RWS_READ_OPTIONS_INIT;
options.flags = RWS_NO_UNWRAP;
rws_load("workspace.rws", target, &options);
```

[`rws_read()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and
[`rws_unserialize()`](https://kevinushey.github.io/rws/reference/rws_write.md)
accept the same flag. Wrapped objects stay packed without a warning. The
read still fails if R needs the original object, for example as a
function’s enclosing environment.

Set `RWS_NO_WRAP` in the options of
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md),
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
or
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md)
to skip all wrappers, including built-ins. Data behind external pointers
can be lost. This flag takes precedence over
`RWS_PACKAGE_WRAPPERS_ONLY`.

### Retry a failed save

A save writes a new file and then moves it over the old one. A warning
raised after that, for example about a promise, can become an R error
even though the new file is in place.
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
report which side of that step an error came from.

``` c
int committed = 0;
rws_write_options options = RWS_WRITE_OPTIONS_INIT;
options.flags = RWS_PACKAGE_WRAPPERS_ONLY;
options.committed = &committed;
rws_save(R_GlobalEnv, "workspace.rws", &options);
```

`committed` is set to 1 as soon as the new file is in place. If the call
fails, retry only while `committed` is still 0. Since the error jumps
out of the function that made the call, keep `committed` where the code
that catches the error can read it.

Use `RWS_PACKAGE_WRAPPERS_ONLY` to avoid writing files that require a
session option. If the writer selects a session wrapper, it raises an
error before calling it, even if a package supplies a wrapper for the
same class. Leave the flag out to allow session wrappers. Leave
`committed` as `NULL` if you don’t need the report.

### Tell failures apart

Every error that the library signals has the class `rws_error`. Four
kinds of failure have a class of their own as well:

| Class | The failure |
|----|----|
| `rws_corrupt_error` | The input isn’t a stream that rws wrote, or isn’t all of one. |
| `rws_unsupported_error` | The input or the options need something that this version of the library, this platform or the running R doesn’t have. |
| `rws_io_error` | A file couldn’t be opened, read, written or put in place. |
| `rws_memory_error` | The library couldn’t allocate memory. |

Go by the class and not by the message, whose wording can change.

``` c
static SEXP load(void* data)
{
  return rws_load("workspace.rws", data, NULL);
}

static SEXP note_damage(SEXP condition, void* data)
{
  int* damaged = data;
  *damaged = Rf_inherits(condition, "rws_corrupt_error");
  return R_NilValue;
}

int damaged = 0;
SEXP names = R_tryCatchError(load, target, note_damage, &damaged);
```

Errors that the library doesn’t signal keep their own classes. These are
the errors of R code that it runs, such as a wrapper or a promise, and
R’s own, such as when R can’t allocate. Errors from initializing the
library, or from calling it before that, are plain R errors. The [public
header](https://github.com/kevinushey/rws/blob/main/inst/include/rws.h)
has the details under “Errors”.

### Describe a file before loading it

[`rws_info()`](https://kevinushey.github.io/rws/reference/rws_info.md)
reads the header of a file and reports what it says: whether the file
holds a workspace or a single object, whether it is compressed, and
which versions of rws and R wrote it. It restores no objects and runs no
R code.

``` c
rws_file_info info = RWS_FILE_INFO_INIT;
rws_info("workspace.rws", &info);
if (info.content == RWS_INFO_WORKSPACE)
  rws_load("workspace.rws", target, NULL);
```

What
[`rws_info()`](https://kevinushey.github.io/rws/reference/rws_info.md)
reports depends on the file alone, not on what your build of the library
can read. A file written by a later release can require a feature that
your build lacks.
[`rws_info()`](https://kevinushey.github.io/rws/reference/rws_info.md)
describes it like any other file, and loading it fails before any
binding is assigned.
[`rws_info()`](https://kevinushey.github.io/rws/reference/rws_info.md)
also does not check the rest of the file, so a file that it describes
can still fail to load.

Start from `RWS_FILE_INFO_INIT`, which records the size of the
structure. A later release can add fields at its end, and the library
writes no further than the size it is given. In R,
[`rws_info()`](https://kevinushey.github.io/rws/reference/rws_info.md)
returns the same fields as a list.

### Load R at run time

The library itself includes none of R’s headers and links against none
of R’s symbols. If your program loads R’s library at run time, call
`rws_init_with()` and pass a function that looks up a name in that
library. For example, on Unix you can pass the handle returned by
`dlopen()` to this function.

``` c
#define RWS_NO_R_HEADERS
#include <rws.h>
#include <dlfcn.h>

static void* lookup(const char* name, void* data)
{
  return dlsym(data, name);
}

void initialize(void* r_library)
{
  rws_init_with(lookup, r_library);
}
```

Define `RWS_NO_R_HEADERS` before including `rws.h` if you build your
program without R’s headers. The header then includes none of them and
declares `SEXP` itself, as R does. It leaves out `rws_init()`, which
needs one of R’s variables.

Leave the macro out of any file that includes R’s headers. With both,
`SEXP` is declared twice, which C11 and C++ allow and C99 doesn’t.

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
library when available. With `-DBUILD_SHARED_LIBS=ON` it is a shared
library that exports the functions of `rws.h` and nothing else. On Linux
and macOS, the name that your program records for it ends in the part of
the version that an incompatible change to `rws.h` raises:
`librws.so.0.3` for rws 0.3.0, and the major version alone from 1.0 on.
A DLL has the same name in every version. The R package has a copy of
the library of its own, which it keeps to itself, so a session can load
the package next to your program’s copy of any version.
[FindR.cmake](https://github.com/kevinushey/rws/blob/main/cmake/FindR.cmake)
uses the R whose home the `R_HOME` CMake variable names, and fails if it
finds none there. Without that variable, it checks the `R_HOME`
environment variable, then `PATH`. To switch a build directory to
another R, set `R_HOME` or `R_EXECUTABLE` again. R’s headers and library
are then found again for that R. If you set both to new values,
`R_EXECUTABLE` wins. To select that `R_HOME` later, pass it again with
`-UR_EXECUTABLE`. You can also define your own `R::R` target before
adding rws.

The [embedding
test](https://github.com/kevinushey/rws/blob/main/tests/embed/run-embed.cmake)
shows how to select an R installation on Linux, macOS and Windows.

## Use from Rust

The `rws-sys` crate declares the C API and builds the library from
source. Building the crate requires a C compiler. You can build and link
without installing R.

This example uses the development version from GitHub.

``` toml
[dependencies]
rws-sys = { git = "https://github.com/kevinushey/rws" }
libloading = "0.8"

# Optimize the C library even in debug builds.
[profile.dev.package.rws-sys]
opt-level = 3
```

If you opened R’s library with
[libloading](https://docs.rs/libloading/), pass it to `initialize()`
once R is running.

``` rust
use libloading::Library;
use std::ffi::{c_char, c_void, CStr};

unsafe extern "C" fn lookup(name: *const c_char, data: *mut c_void) -> *mut c_void {
    let library = unsafe { &*data.cast::<Library>() };
    let name = unsafe { CStr::from_ptr(name) };
    match unsafe { library.get::<*mut c_void>(name.to_bytes_with_nul()) } {
        Ok(symbol) => *symbol,
        Err(_) => std::ptr::null_mut(),
    }
}

unsafe fn initialize(r: &Library) {
    unsafe { rws_sys::rws_init_with(lookup, (r as *const Library).cast_mut().cast()) }
}
```

Keep R loaded for as long as you use rws. The functions match the C API,
for example `rws_sys::rws_save(env, path, options)`. The [crate
README](https://github.com/kevinushey/rws/blob/main/rust/README.md)
shows how to save a workspace. Cast `rws_sys::SEXP` to and from the
`SEXP` pointer type of your R bindings.

The library signals failures as R errors, which use `longjmp`. Call rws
where your program catches R errors, for example under
`R_ToplevelExec()`. Make sure no Rust frame the jump crosses holds a
value that needs to be dropped.
