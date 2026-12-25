# rws-sys

Raw Rust bindings to [rws](https://kevinushey.github.io/rws/), a C library
for saving and restoring R workspaces. If two data frames share a column,
rws writes it once and restores it as a single shared column.

The crate builds rws and its bundled copy of Zstandard with a C compiler.
You can build and link your program without installing R. At run time,
your program must initialize R 3.6 or later on a little-endian platform.
The crate disables fast-math for the C library so it can restore packed
decimals exactly. Initialize rws with floating-point rounding set to nearest.

## Add the dependency

This example uses the development version from GitHub.

```toml
[dependencies]
rws-sys = { git = "https://github.com/kevinushey/rws" }

# Optional. Optimize the C library even in debug builds.
[profile.dev.package.rws-sys]
opt-level = 3
```

## Save a workspace

Call `rws_init_from` with the address of any function or variable in the
running R library. If your program loads R itself, you can instead pass
a symbol lookup function to `rws_init_with`.

The library finds serialization wrappers without the rws R package.
For each class, the writer checks the `rws` option, then loaded packages'
`.rws` lists, then the built-in wrappers for terra. For example, when
terra is loaded, its built-in wrapper packs a `SpatRaster` so the next
session can recover the data behind the external pointer.

The reader uses only the source recorded in the file. It loads a
package if needed. For a session wrapper, set the `rws` option again
before reading in the new session.

Each operation takes a pointer to its options, or null for the defaults.
Set the `RWS_NO_UNWRAP` flag in `rws_read_options` to inspect packed
values without looking up methods. The read still fails if R needs the
original object, such as a function's enclosing environment. Set
`RWS_NO_WRAP` in `rws_write_options` to skip all wrappers, including
built-ins. This can lose data behind external pointers. See
[Objects from R packages](https://kevinushey.github.io/rws/articles/embedding.html#objects-from-r-packages).

This example uses [libloading](https://docs.rs/libloading/) to look up
symbols in a library your program has already loaded. Add
`libloading = "0.8"` to your dependencies to use it.

```rust
use libloading::Library;
use rws_sys::{rws_init_with, rws_save, rws_write_options, RWS_COMPRESS_BALANCED, SEXP};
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
    let options = rws_write_options { compress: RWS_COMPRESS_BALANCED, force: 1, ..Default::default() };
    unsafe {
        rws_init_with(lookup, (r as *const Library).cast_mut().cast());
        rws_save(env, path.as_ptr(), &options);
    }
}
```

Initialization looks up R's symbols once. Keep R loaded for as long as
you use rws. Pass a null options pointer for uncompressed output, or
set `compress` to `RWS_COMPRESS_NONE`, `RWS_COMPRESS_FAST`,
`RWS_COMPRESS_BALANCED` or `RWS_COMPRESS_COMPACT`, the modes of the R
functions. `rws_load` detects compression automatically.

With `force` set to 1, `rws_save` evaluates the promises bound in `env`
first, as the R function does by default. Set it to 0 to save them
unevaluated.

Build options from `Default::default()`, which records the size of the
structure. Later releases can then add fields without breaking your
program. Options without a size are an R error. So is setting a flag,
or giving a nonzero value to a field, that the library you run with
doesn't have. A field left at zero is always accepted.

## Calling from Rust

- Make every call on the thread running R.
- R errors use `longjmp`. Catch them in R, for example with
  `R_ToplevelExec`, and ensure that no Rust frame the jump crosses
  has a value that needs to be dropped.
- `rws_sys::SEXP` points to an opaque R object. Cast it to or from the
  pointer type used by your R bindings. Follow R's usual rules for
  protecting objects from garbage collection.
- `rws_version` and `rws_format_version` report the library's version
  and its newest file format. They don't use R, so you can call them
  before initialization, from any thread, and without catching R errors.

`rws_info` describes a file from its header without loading it: what it
holds, whether it is compressed and which versions of rws and R wrote it.
Start from `rws_file_info::default()`, which records the size of the
structure.

The `progress` hook of `rws_write_options` is told how far a write has
come and can stop it. The `refhook` hooks of a write and of a read refer
to environments, external pointers and weak references by names of your
own, as the `refhook` argument of R's `serialize()` does, so that objects
in different files can share them. See
[Write objects to files of their own](https://kevinushey.github.io/rws/articles/embedding.html#write-objects-to-files-of-their-own).

Use `rws_write` and `rws_read` for single objects, or `rws_serialize` and
`rws_unserialize` to work in memory. Set `committed` in the options of
`rws_save` or `rws_write` to learn whether the file was replaced before
an error, so that you know
[when to retry](https://kevinushey.github.io/rws/articles/embedding.html#retry-a-failed-save).
See the
[public header](https://github.com/kevinushey/rws/blob/main/inst/include/rws.h)
for the full API and the
[embedding test](https://github.com/kevinushey/rws/blob/main/rust/tests/embed.rs)
for a complete program.
