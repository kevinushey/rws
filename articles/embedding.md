# Using rws from C and Rust

If your application embeds R, you can save and restore a workspace with
the same C library that the R package uses. The library looks up R’s
functions when you initialize it, so one build works across supported
versions of R. You’ll need R 3.6 or later on a little-endian platform at
run time.

Initialize rws after starting R, with floating-point rounding set to
nearest. Make all calls on the thread running R. The R package handles
initialization automatically.

Your application can use fast-math in its own sources. The CMake and
Cargo builds disable it for rws. If you build the C sources yourself,
use standard IEEE 754 arithmetic (`-fno-fast-math` with GCC or Clang, or
`/fp:precise` with MSVC). Initialization raises an R error if the
decimal decoder fails its check for exact reconstruction.

## Objects from R packages

Before saving an object that needs a serialization wrapper, load the rws
R package and register the wrapper in the embedded R session. If another
package registers it, load that package too. For example, to use the
built-in wrapper for a terra `SpatRaster`, run these calls in R before
the first save from C or Rust.

``` r

loadNamespace("rws")
loadNamespace("terra")
```

Both interfaces use the wrappers registered in that session. If the rws
namespace is absent, a save can succeed without packing the raster. Its
external pointer then comes back as a null pointer. Loading the package
after saving cannot recover the data.

Reading wrapped objects requires the rws R package and the corresponding
registrations. Only read data you trust. Restoring a wrapped object can
load a package and run its reconstruction method. Test the result in a
fresh session, for example by calling
[`terra::values()`](https://rspatial.github.io/terra/reference/values.html)
on the restored raster. See [Saving objects from other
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

  rws_options options = { 0 };
  options.compress = RWS_COMPRESS_BALANCED;
  options.force = 1;
  rws_save(R_GlobalEnv, "workspace.rws", &options);
  return rws_load("workspace.rws", target);
}
```

Pass `NULL` in place of `&options` for uncompressed output with promises
left unevaluated, the values a zeroed structure holds. The other values
of `compress` are `RWS_COMPRESS_NONE`, `RWS_COMPRESS_FAST` and
`RWS_COMPRESS_COMPACT`, the modes of `compress` in
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).
The library signals failures as R errors. See the [public
header](https://github.com/kevinushey/rws/blob/main/inst/include/rws.h)
for the full C API.

### Retry a failed save

A save writes a new file and then moves it over the old one. A warning
raised after that, for example about a promise, can become an R error
even though the new file is in place. `rws_save_ex()` and
`rws_write_ex()` report which side of that step an error came from.

``` c
int committed = 0;
rws_save_ex(R_GlobalEnv, "workspace.rws", &options, RWS_PACKAGE_WRAPPERS_ONLY, &committed);
```

`committed` is set to 1 as soon as the new file is in place. If the call
fails, retry only while `committed` is still 0. Since the error jumps
out of the function that made the call, keep `committed` where the code
that catches the error can read it.

`RWS_PACKAGE_WRAPPERS_ONLY` rejects an object whose wrapper was
registered outside a package, which another session could not find. Pass
0 to allow it, as
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
and
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
do. Pass `NULL` in place of `&committed` if you don’t need the report.

### Load R at run time

The library itself includes none of R’s headers and links against none
of R’s symbols. If your program loads R’s library at run time, call
`rws_init_with()` and pass a function that looks up a name in that
library. For example, on Unix you can pass the handle returned by
`dlopen()` to this function.

``` c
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
uses the R in the home that the `R_HOME` CMake variable names, and fails
if there is none there. Without that variable, it checks the `R_HOME`
environment variable, then `PATH`. To switch a build directory to
another R, set `R_HOME` or `R_EXECUTABLE` again; R’s headers and library
are then found again for it. A new `R_EXECUTABLE` given together with a
new `R_HOME` wins, and to select that `R_HOME` later, give it again with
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
