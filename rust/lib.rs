//! Raw bindings to rws, a C library that saves and loads R workspaces
//! quickly and keeps shared objects shared.
//!
//! The functions are those of the library's header, `inst/include/rws.h`,
//! which says what each one does. What a caller in Rust needs to know:
//!
//! - The library is built from source by this crate, without R. It finds
//!   R's entry points when it is initialized, so a program that loads R
//!   while it runs can link it: hand [`rws_init_with`] a function that
//!   looks a name up in R's library, once R is initialized.
//! - Every function must be called on the thread that runs R.
//! - External pointers come back as null pointers unless a wrapper rebuilds
//!   them, or an [`rws_refhook_fn`] names them in the write and finds them in
//!   the read. For wrappers, the writer checks the object's classes in
//!   order. For each class it checks the `rws` option, then `.rws` in loaded
//!   namespaces, then the built-in wrappers for terra. The reader uses only
//!   the source recorded in the file, which can require loading a package
//!   and running its code. All three sources work without the rws R package.
//! - Every function signals failure as an R error, which is a `longjmp`
//!   over the frames of the caller. Call them where R's errors are caught
//!   (under `R_ToplevelExec()`, say), and from frames that have nothing
//!   to drop. The errors are conditions of class `rws_error`, and of
//!   `rws_corrupt_error`, `rws_unsupported_error`, `rws_io_error` or
//!   `rws_memory_error` where one of those says what failed: see "Errors"
//!   in the C header.
//! - [`SEXP`] is a type of this crate. It is a pointer to R's `SEXPREC`
//!   like any other crate's, and can be cast to and from theirs.
//! - [`rws_version`] and [`rws_format_version`] are the exceptions to the
//!   above. They need no R: they can be called before the library is
//!   initialized and from any thread, and they signal no errors.
//!
//! ```no_run
//! # #[cfg(unix)]
//! # mod example {
//! use core::ffi::{c_char, c_void};
//!
//! extern "C" {
//!     fn dlsym(handle: *mut c_void, name: *const c_char) -> *mut c_void;
//! }
//!
//! unsafe extern "C" fn lookup(name: *const c_char, data: *mut c_void) -> *mut c_void {
//!     dlsym(data, name)
//! }
//!
//! /// `r` is the handle that R's library was opened with.
//! unsafe fn initialize(r: *mut c_void) {
//!     rws_sys::rws_init_with(lookup, r);
//! }
//! # }
//! ```

#![no_std]
#![allow(non_camel_case_types)]

use core::ffi::{c_char, c_int, c_uint, c_ulonglong, c_void};
use core::marker::{PhantomData, PhantomPinned};
use core::mem::size_of;

/// What an R object points to. Only R knows what is in one.
#[repr(C)]
pub struct SEXPREC {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// An R object.
pub type SEXP = *mut SEXPREC;

/// No compression: a value of [`rws_write_options::compress`].
pub const RWS_COMPRESS_NONE: c_int = 0;
/// Balanced compression, the default of the R functions.
pub const RWS_COMPRESS_BALANCED: c_int = 1;
/// Fast compression, including a sampled search for repeated data.
pub const RWS_COMPRESS_FAST: c_int = 2;
/// Compact compression tries additional encodings to reduce file size.
pub const RWS_COMPRESS_COMPACT: c_int = 3;

/// If the writer selects a wrapper from the `rws` option, raise an R error
/// before calling it, even if a package supplies a wrapper for the same class.
pub const RWS_PACKAGE_WRAPPERS_ONLY: c_uint = 1;

/// Skip all class wrappers when writing, including built-ins. This takes
/// precedence over [`RWS_PACKAGE_WRAPPERS_ONLY`]. External pointers may lose data.
pub const RWS_NO_WRAP: c_uint = 2;

/// Read packed values without looking up or calling `unwrap`. Skipped methods
/// do not warn. A read that needs the original object, such as a function's
/// enclosing environment, fails before assigning workspace bindings.
pub const RWS_NO_UNWRAP: c_uint = 4;

/// Told how many bytes a write has put out so far, for about every 16 MiB
/// that it goes through, and once more when all is written, before a file
/// is put in place or a result is allocated. A small write makes only the
/// last call, and so does [`rws_serialize`] without compression. Returns
/// zero to go on. Any other value stops the write with an R error, and
/// leaves the destination as it was. See "Hooks" in the header.
///
/// This is called on R's thread, and must not use R in any way or unwind:
/// the writer can be halfway through a vector.
pub type rws_progress_fn = unsafe extern "C" fn(written: c_ulonglong, data: *mut c_void) -> c_int;

/// Refers to an object by a name, as the `refhook` argument of R's
/// `serialize()` and `unserialize()` does.
///
/// In a write, `x` is an environment, an external pointer or a weak
/// reference. Return `R_NilValue` to have it written as usual, or a
/// character vector of one or more strings, none of them missing, to have
/// that written in its place. In a read, `x` is that character vector, and
/// the value is used wherever the object was. It has to be of the type that
/// was named where R needs that, as for the environment of a function, and
/// in compiled code and some ALTREP vectors. The hook is called once for
/// each object, can run R code and signal R errors, and must protect what
/// it allocates. It must not modify an object that is being written. See
/// "Hooks" in the header.
pub type rws_refhook_fn = unsafe extern "C-unwind" fn(x: SEXP, data: *mut c_void) -> SEXP;

/// How to write: for [`rws_save`], [`rws_write`] and [`rws_serialize`].
/// A function that takes options accepts a null pointer for the defaults,
/// which are also what [`Default`] gives.
///
/// Start from [`Default`], which sets `size`. A later release can add
/// fields at the end, where zero asks for the default, and `size` is how
/// the library tells which fields a caller has: see "Options" in the
/// header. Options without a size are an R error.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct rws_write_options {
    /// The size of this structure in bytes.
    pub size: c_uint,
    /// Zero, or a combination of [`RWS_PACKAGE_WRAPPERS_ONLY`] and
    /// [`RWS_NO_WRAP`]. A flag that the library does not have is an R error.
    pub flags: c_uint,
    /// One of the `RWS_COMPRESS_` values; any other is an R error.
    /// Readers detect compression automatically.
    pub compress: c_int,
    /// In [`rws_save`], a nonzero value evaluates each promise bound in
    /// `env` before saving it. One that fails is saved unevaluated, with an
    /// R warning that names it. The R function does this by default.
    /// Single-object writes ignore this field.
    pub force: c_int,
    /// Where [`rws_save`] and [`rws_write`] report whether the file was
    /// replaced, or null. It is set to zero once the options are found to
    /// have a size, and to one once the file is replaced, even if a later
    /// warning becomes an error. [`rws_serialize`] ignores this field.
    pub committed: *mut c_int,
    /// Told how far the write has come.
    pub progress: Option<rws_progress_fn>,
    /// Given to `progress`.
    pub progress_data: *mut c_void,
    /// Names the objects to write a reference to. Input with such a
    /// reference can be read only with [`rws_read_options::refhook`].
    pub refhook: Option<rws_refhook_fn>,
    /// Given to `refhook`.
    pub refhook_data: *mut c_void,
}

impl Default for rws_write_options {
    fn default() -> Self {
        Self {
            size: size_of::<Self>() as c_uint,
            flags: 0,
            compress: RWS_COMPRESS_NONE,
            force: 0,
            committed: core::ptr::null_mut(),
            progress: None,
            progress_data: core::ptr::null_mut(),
            refhook: None,
            refhook_data: core::ptr::null_mut(),
        }
    }
}

/// How to read: for [`rws_load`], [`rws_read`] and [`rws_unserialize`].
/// It is used as [`rws_write_options`] is.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct rws_read_options {
    /// The size of this structure in bytes.
    pub size: c_uint,
    /// Zero, or [`RWS_NO_UNWRAP`]. A flag that the library does not have
    /// is an R error.
    pub flags: c_uint,
    /// Finds the objects that [`rws_write_options::refhook`] named. Without
    /// it, input that refers to one is an R error, before any object is
    /// restored.
    pub refhook: Option<rws_refhook_fn>,
    /// Given to `refhook`.
    pub refhook_data: *mut c_void,
}

impl Default for rws_read_options {
    fn default() -> Self {
        Self {
            size: size_of::<Self>() as c_uint,
            flags: 0,
            refhook: None,
            refhook_data: core::ptr::null_mut(),
        }
    }
}

// As in the header: with padding, a byte of a structure would belong to
// no field, and the library takes every byte for part of a request.
const _: () = assert!(
    size_of::<rws_write_options>()
        == 2 * size_of::<c_uint>()
            + 2 * size_of::<c_int>()
            + size_of::<*mut c_int>()
            + size_of::<Option<rws_progress_fn>>()
            + size_of::<Option<rws_refhook_fn>>()
            + 2 * size_of::<*mut c_void>()
);
const _: () = assert!(
    size_of::<rws_read_options>()
        == 2 * size_of::<c_uint>() + size_of::<Option<rws_refhook_fn>>() + size_of::<*mut c_void>()
);

/// The bindings of an environment, as [`rws_save`] writes them: a value of
/// [`rws_file_info::content`].
pub const RWS_INFO_WORKSPACE: c_int = 1;
/// A single object, as [`rws_write`] writes it.
pub const RWS_INFO_OBJECT: c_int = 2;

/// What the header of a file says about it: see [`rws_info`].
///
/// Start from [`Default`], which sets `size`. A later release can add
/// fields at the end, and `size` is how the library tells which fields a
/// caller has room for: it writes no further. An older library gives zeros
/// in the fields that it does not have.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct rws_file_info {
    /// The size of this structure in bytes. One that does not reach the
    /// end of this field is an R error.
    pub size: c_uint,
    /// The version of the format that the file is in.
    pub format: c_int,
    /// [`RWS_INFO_WORKSPACE`] or [`RWS_INFO_OBJECT`].
    pub content: c_int,
    /// Nonzero if the file was written with compression.
    pub compressed: c_int,
    /// The version of rws that wrote the file: major, minor and patch.
    pub rws_version: [c_int; 3],
    /// The version of R that wrote the file: major, minor and patch.
    pub r_version: [c_int; 3],
    /// The name of the native encoding of the session that wrote the
    /// file, ending with a zero, or empty if the file does not record one.
    pub encoding: [c_char; 64],
}

impl Default for rws_file_info {
    fn default() -> Self {
        Self {
            size: size_of::<Self>() as c_uint,
            format: 0,
            content: 0,
            compressed: 0,
            rws_version: [0; 3],
            r_version: [0; 3],
            encoding: [0; 64],
        }
    }
}

// As in the header: a caller with a shorter structure is given a prefix
// of the library's, byte for byte, so no byte may be padding.
const _: () = assert!(size_of::<rws_file_info>() == size_of::<c_uint>() + 9 * size_of::<c_int>() + 64);

/// Returns the address of R's entry point or variable of the given name,
/// or null if the running R has none. `data` is what [`rws_init_with`]
/// was given.
pub type rws_lookup_fn = unsafe extern "C" fn(name: *const c_char, data: *mut c_void) -> *mut c_void;

extern "C" {
    /// The version of the library: major * 10000 + minor * 100 + patch.
    /// This crate builds the library from its own sources, so it is the
    /// version of the crate unless the program links another build.
    ///
    /// This needs no R: it can be called before the library is
    /// initialized and from any thread, and it signals no errors.
    pub fn rws_version() -> c_int;

    /// The newest on-disk format that the library reads and writes.
    /// As [`rws_version`], this needs no R.
    pub fn rws_format_version() -> c_int;
}

extern "C-unwind" {
    /// Initialize the library, finding R's entry points with `lookup`.
    /// Call this once R is initialized, and before any other function
    /// that uses R.
    /// Calling it again does nothing.
    pub fn rws_init_with(lookup: rws_lookup_fn, data: *mut c_void);

    /// As [`rws_init_with`], looking names up in the library that
    /// `address` is in: the address of any of R's functions or variables.
    pub fn rws_init_from(address: *const c_void);

    /// Save every binding of the environment `env` to the file at `path`.
    /// Promises are saved unevaluated unless [`rws_write_options::force`] is
    /// set. If `wrap` fails, save the object without its wrapper and warn
    /// once the file is in place. [`rws_write`] and [`rws_serialize`] raise
    /// an R error on wrapper failure.
    pub fn rws_save(env: SEXP, path: *const c_char, options: *const rws_write_options);

    /// Load the bindings saved by [`rws_save`] into `env`. Returns a
    /// character vector naming the bindings it loaded. The reader rejects
    /// trailing bytes and checksum mismatches and checks every binding
    /// before assigning anything to `env`. It cannot undo side effects of
    /// loading packages or running wrapper methods.
    ///
    /// After the checks, two things can still stop the load with some
    /// bindings assigned. One is running out of memory. The other, in R 3.6,
    /// is R code run by `rm()` when switching between active and ordinary
    /// bindings.
    ///
    /// If `unwrap` is missing or fails, keep the value returned by `wrap`
    /// and warn after assigning the bindings. If R needs the original object,
    /// for example as a function's enclosing environment, raise an R error
    /// before assigning any bindings. [`rws_read`] and [`rws_unserialize`]
    /// raise an R error on any wrapper failure.
    pub fn rws_load(path: *const c_char, env: SEXP, options: *const rws_read_options) -> SEXP;

    /// Write a single object to the file at `path`.
    pub fn rws_write(object: SEXP, path: *const c_char, options: *const rws_write_options);

    /// Read an object written by [`rws_write`]. Reject trailing bytes and
    /// a checksum mismatch.
    pub fn rws_read(path: *const c_char, options: *const rws_read_options) -> SEXP;

    /// Serialize a single object to a raw vector.
    pub fn rws_serialize(object: SEXP, options: *const rws_write_options) -> SEXP;

    /// Reconstruct an object from exactly the bytes produced by [`rws_serialize`].
    /// Their checksum is verified before anything is decoded.
    pub fn rws_unserialize(data: *const c_void, size: usize, options: *const rws_read_options) -> SEXP;

    /// Describe the file at `path`, which [`rws_save`] or [`rws_write`]
    /// wrote, in `info`. This reads only the start of the file. It restores
    /// no object, loads no package and runs no R code, and it does not
    /// check that the rest of the file is intact.
    ///
    /// What this reports depends on the file alone, and not on what the
    /// library can read: a file that requires a feature the library lacks
    /// is described like any other, and fails when it is loaded. A file
    /// that rws did not write is an `rws_corrupt_error`, and one in a
    /// format version whose header the library does not know is an
    /// `rws_unsupported_error`.
    pub fn rws_info(path: *const c_char, info: *mut rws_file_info);
}
