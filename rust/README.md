# rws-sys

Raw Rust bindings to [rws](https://kevinushey.github.io/rws/), a C library
for saving and restoring R workspaces. If two data frames share a column,
rws writes it once and restores it as a single shared column.

By default the crate builds rws and its bundled copy of Zstandard with a C compiler.
You can build and link your program without installing R. At run time,
your program must initialize R 3.6 or later on a little-endian platform.

## Add the dependency

```toml
[dependencies]
rws-sys = "0.1"

# Optional. Optimize the C library even in debug builds.
[profile.dev.package.rws-sys]
opt-level = 3
```

To link against an installed Zstandard library, enable the `system-zstd`
feature on `rws-sys`. The build uses `pkg-config` to find `libzstd` and
its headers. Set `PKG_CONFIG_PATH` if `libzstd.pc` is outside the usual
search path. This sets the build-time search path. For a shared library,
the runtime loader also needs to find it when your program starts.
For example, on Linux you can run your program with
`LD_LIBRARY_PATH="/opt/zstd/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ./app`.

For uncompressed data only, use
`rws-sys = { version = "0.1", default-features = false }`.
Pass a null options pointer or set `compress` to zero. Compressed input,
nonzero compression options and the compact entry points raise an R error.
Enabling `system-zstd` also enables the `zstd` feature.

## Save a workspace

Call `rws_init_from` with the address of any function or variable in the
running R library. If your program loads R itself, you can instead pass
a symbol lookup function to `rws_init_with`.

This example uses [libloading](https://docs.rs/libloading/) to look up
symbols in a library your program has already loaded. Add
`libloading = "0.8"` to your dependencies to use it.

```rust
use libloading::Library;
use rws_sys::{rws_init_with, rws_options, rws_save, SEXP};
use std::ffi::{c_char, c_void, CStr};

unsafe extern "C" fn lookup(name: *const c_char, data: *mut c_void) -> *mut c_void {
    let library = unsafe { &*data.cast::<Library>() };
    let name = unsafe { CStr::from_ptr(name) };
    match unsafe { library.get::<*mut c_void>(name.to_bytes_with_nul()) } {
        Ok(symbol) => *symbol,
        Err(_) => std::ptr::null_mut(),
    }
}

/// # Safety
/// Call on R's thread under an R error handler. The library must be the
/// running instance of R and `env` must be a protected environment in it.
pub unsafe fn save_workspace(r: &Library, env: SEXP, path: &CStr) {
    let options = rws_options { compress: 1 };
    unsafe {
        rws_init_with(lookup, (r as *const Library).cast_mut().cast());
        rws_save(env, path.as_ptr(), &options);
    }
}
```

Initialization looks up R's symbols once. Keep R loaded for as long as
you use rws. Pass a null options pointer for uncompressed output.
`rws_load` detects compression automatically.

## Calling from Rust

- Make every call on the thread running R.
- R errors use `longjmp`. Catch them in R, for example with
  `R_ToplevelExec`, and ensure that no Rust frame the jump crosses
  has a value that needs to be dropped.
- `rws_sys::SEXP` points to an opaque R object. Cast it to or from the
  pointer type used by your R bindings. Follow R's usual rules for
  protecting objects from garbage collection.

Use `rws_write` and `rws_read` for single objects, or `rws_serialize`
and `rws_unserialize` to work in memory. See the
[public header](https://github.com/kevinushey/rws/blob/main/inst/include/rws.h)
for the full API and the
[embedding test](https://github.com/kevinushey/rws/blob/main/rust/tests/embed.rs)
for a complete program.
