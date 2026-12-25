//! Checks that the library works in a program that is not linked against
//! R, and loads R's library while it runs: every function of the library
//! is called, with R's entry points looked up through the handle that the
//! library was opened with.
//!
//! That this program links at all is a check of its own: nothing it is
//! built from may refer to a symbol of R's.
//!
//! The first check runs without R. The remaining checks use the R
//! at `R_HOME`, and are skipped if that is not set.
//! Run it as R's front-end runs a command, which sets `R_HOME` and what
//! else R needs to find its own libraries:
//!
//! ```sh
//! R CMD cargo test
//! ```

fn main() {
    // The CMake test links against R. Here it has not even been loaded.
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--early-read")) {
        unsafe { rws_sys::rws_read(std::ptr::null(), std::ptr::null()) };
        return;
    }

    // The library is built from the sources of this crate. R is not loaded.
    let version = [
        env!("CARGO_PKG_VERSION_MAJOR"),
        env!("CARGO_PKG_VERSION_MINOR"),
        env!("CARGO_PKG_VERSION_PATCH"),
    ]
    .iter()
    .fold(0, |version, part| version * 100 + part.parse::<i32>().unwrap());
    assert_eq!(unsafe { rws_sys::rws_version() }, version);

    let child = std::process::Command::new(std::env::current_exe().unwrap())
        .arg("--early-read")
        .output()
        .unwrap();
    assert_eq!(child.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&child.stderr).contains("rws: R has not been initialized"));

    embed();
}

#[cfg(not(unix))]
fn embed() {
    // Starting R takes more on Windows, where tests/embed has a program that does.
    println!("skipped: R is only loaded by this test on Unix");
}

#[cfg(unix)]
fn embed() {
    let Some(home) = std::env::var_os("R_HOME") else {
        println!("skipped: R_HOME is not set");
        return;
    };

    if let Err(message) = unix::run(std::path::Path::new(&home)) {
        eprintln!("FAILED: {message}");
        std::process::exit(1);
    }

    println!("ok");
}

#[cfg(unix)]
mod unix {
    use std::ffi::{c_char, c_int, c_ulonglong, c_void, CStr, CString, OsStr};
    use std::os::unix::ffi::OsStrExt;
    use std::path::Path;

    use rws_sys::*;

    extern "C" {
        fn dlopen(path: *const c_char, flags: c_int) -> *mut c_void;
        fn dlsym(handle: *mut c_void, name: *const c_char) -> *mut c_void;
        fn dlerror() -> *const c_char;
    }

    const RTLD_NOW: c_int = 2;
    // For all to see, as R's packages expect of the library they are loaded into.
    #[cfg(target_os = "macos")]
    const RTLD_GLOBAL: c_int = 0x8;
    #[cfg(not(target_os = "macos"))]
    const RTLD_GLOBAL: c_int = 0x100;

    #[cfg(target_os = "macos")]
    const LIBRARY: &str = "lib/libR.dylib";
    #[cfg(not(target_os = "macos"))]
    const LIBRARY: &str = "lib/libR.so";

    // the flags of R_compute_identical() that identical() has by default
    const IDENTICAL_FLAGS: c_int = 16;

    /// What the library is handed to find R's entry points with.
    unsafe extern "C" fn lookup(name: *const c_char, data: *mut c_void) -> *mut c_void {
        dlsym(data, name)
    }

    /// The entry points of R that the test itself calls.
    struct R {
        init_embedded: unsafe extern "C" fn(c_int, *mut *mut c_char) -> c_int,
        end_embedded: unsafe extern "C" fn(c_int),
        toplevel_exec: unsafe extern "C-unwind" fn(unsafe extern "C-unwind" fn(*mut c_void), *mut c_void) -> c_int,
        parse_eval: unsafe extern "C-unwind" fn(*const c_char, SEXP) -> SEXP,
        protect: unsafe extern "C-unwind" fn(SEXP) -> SEXP,
        unprotect: unsafe extern "C-unwind" fn(c_int),
        raw: unsafe extern "C-unwind" fn(SEXP) -> *mut u8,
        xlength: unsafe extern "C-unwind" fn(SEXP) -> isize,
        vector_elt: unsafe extern "C-unwind" fn(SEXP, isize) -> SEXP,
        as_logical: unsafe extern "C-unwind" fn(SEXP) -> c_int,
        as_integer: unsafe extern "C-unwind" fn(SEXP) -> c_int,
        identical: unsafe extern "C-unwind" fn(SEXP, SEXP, c_int) -> c_int,
        mk_string: unsafe extern "C-unwind" fn(*const c_char) -> SEXP,
        global_env: *mut SEXP,
        nil_value: *mut SEXP,
    }

    /// What the hooks are handed: the object to give a name, and how often
    /// each was called.
    struct Hooks<'a> {
        r: &'a R,
        object: SEXP,
        named: std::cell::Cell<c_int>,
        found: std::cell::Cell<c_int>,
        written: std::cell::Cell<c_ulonglong>,
    }

    unsafe extern "C-unwind" fn name_object(x: SEXP, data: *mut c_void) -> SEXP {
        let hooks = &*(data as *const Hooks);
        if x != hooks.object {
            return *hooks.r.nil_value;
        }
        hooks.named.set(hooks.named.get() + 1);
        (hooks.r.mk_string)(c"object".as_ptr())
    }

    unsafe extern "C-unwind" fn find_object(_name: SEXP, data: *mut c_void) -> SEXP {
        let hooks = &*(data as *const Hooks);
        hooks.found.set(hooks.found.get() + 1);
        hooks.object
    }

    unsafe extern "C" fn note_progress(written: c_ulonglong, data: *mut c_void) -> c_int {
        let hooks = &*(data as *const Hooks);
        hooks.written.set(written);
        0
    }

    unsafe fn symbol<T: Copy>(library: *mut c_void, name: &CStr) -> Result<T, String> {
        assert_eq!(std::mem::size_of::<T>(), std::mem::size_of::<*mut c_void>());

        let address = dlsym(library, name.as_ptr());
        if address.is_null() {
            return Err(format!("R has no {}", name.to_string_lossy()));
        }

        Ok(std::mem::transmute_copy(&address))
    }

    /// What run_in_r() is handed: nothing in it is dropped, so that an R
    /// error can pass over the frame that uses it.
    struct Call<'a> {
        r: &'a R,
        library: *mut c_void,
        path: *const c_char,
        failed: Option<&'static str>,
    }

    /// The first check that fails, if one does.
    unsafe fn check(call: &Call) -> Option<&'static str> {
        let r = call.r;
        let global = *r.global_env;
        let eval = |code: &'static CStr| (r.parse_eval)(code.as_ptr(), global);
        let holds = |code: &'static CStr| (r.as_logical)(eval(code)) == 1;
        let compressed = rws_write_options { compress: RWS_COMPRESS_BALANCED, ..Default::default() };
        let no_unwrap = rws_read_options { flags: RWS_NO_UNWRAP, ..Default::default() };

        // The objects are bound in the global environment, which keeps
        // them from the garbage collector. R_ParseEvalString() takes one
        // expression.
        eval(
            c"{
                saved <- new.env()
                local({
                  x <- runif(1000)
                  y <- x
                  df <- data.frame(a = 1:3, b = letters[1:3])
                }, saved)
                object <- saved$df
              }",
        );
        let saved = eval(c"saved");
        let object = eval(c"object");
        let workspace_matches = || {
            let loaded = eval(c"loaded <- new.env()");
            rws_load(call.path, loaded, std::ptr::null());
            holds(c"identical(mget(ls(saved), saved), mget(ls(loaded), loaded))")
        };

        rws_save(saved, call.path, &compressed);
        if !workspace_matches() {
            return Some("a workspace is not as it was after rws_save() and rws_load()");
        }

        // The versions of the writer are those of this crate and of the
        // R that is running.
        let crate_version = [
            env!("CARGO_PKG_VERSION_MAJOR"),
            env!("CARGO_PKG_VERSION_MINOR"),
            env!("CARGO_PKG_VERSION_PATCH"),
        ]
        .map(|part| part.parse::<c_int>().ok());
        let r_version = [
            (r.as_integer)(eval(c"unlist(getRversion())[[1L]]")),
            (r.as_integer)(eval(c"unlist(getRversion())[[2L]]")),
            (r.as_integer)(eval(c"unlist(getRversion())[[3L]]")),
        ];
        let mut info = rws_file_info::default();
        rws_info(call.path, &mut info);
        if info.size as usize != std::mem::size_of::<rws_file_info>()
            || info.format != 1
            || info.content != RWS_INFO_WORKSPACE
            || info.compressed != 1
            || info.rws_version.map(Some) != crate_version
            || info.r_version != r_version
            || !info.encoding.contains(&0)
        {
            return Some("rws_info() did not describe the workspace that rws_save() wrote");
        }

        eval(
            c"{
                count <- 0
                pending <- new.env()
                delayedAssign('x', count <<- count + 1, globalenv(), pending)
              }",
        );
        let pending = eval(c"pending");
        rws_save(pending, call.path, &compressed);
        if !holds(c"count == 0") {
            return Some("rws_save() evaluated a promise without being asked to");
        }
        rws_save(pending, call.path, &rws_write_options { force: 1, ..compressed });
        if !holds(c"count == 1") {
            return Some("rws_save() did not evaluate a promise with 'force' set");
        }

        let object_matches = || {
            let read = (r.protect)(rws_read(call.path, std::ptr::null()));
            let same = (r.identical)(object, read, IDENTICAL_FLAGS) != 0;
            (r.unprotect)(1);
            same
        };
        rws_write(object, call.path, std::ptr::null());
        if !object_matches() {
            return Some("an object is not as it was after rws_write() and rws_read()");
        }

        // A caller with a shorter structure gets the fields it has room for.
        let mut info = rws_file_info { compressed: -1, ..Default::default() };
        info.size = std::mem::offset_of!(rws_file_info, compressed) as std::ffi::c_uint;
        rws_info(call.path, &mut info);
        if info.content != RWS_INFO_OBJECT || info.compressed != -1 {
            return Some("rws_info() did not describe the object that rws_write() wrote");
        }

        // Alternate the two kinds of file so an unchanged destination
        // cannot pass either check.
        // a cell, since the library writes to it between the reads here
        let committed = std::cell::Cell::new(-1);
        let reporting = |flags| rws_write_options { flags, committed: committed.as_ptr(), ..compressed };
        rws_save(saved, call.path, &reporting(RWS_PACKAGE_WRAPPERS_ONLY));
        if committed.get() != 1 || !workspace_matches() {
            return Some("rws_save() did not commit the expected workspace");
        }

        committed.set(-1);
        rws_write(object, call.path, &reporting(RWS_PACKAGE_WRAPPERS_ONLY));
        if committed.get() != 1 || !object_matches() {
            return Some("rws_write() did not commit the expected object");
        }

        let bytes = (r.protect)(rws_serialize(object, &compressed));
        let size = (r.xlength)(bytes) as usize;
        // the format is the tenth byte of a stream
        let format = if size > 9 { c_int::from(*(r.raw)(bytes).add(9)) } else { -1 };
        let back = (r.protect)(rws_unserialize((r.raw)(bytes) as *const c_void, size, std::ptr::null()));
        let same = (r.identical)(object, back, IDENTICAL_FLAGS) != 0;
        (r.unprotect)(2);
        if format != rws_format_version() {
            return Some("rws_format_version() is not the format that rws_serialize() wrote");
        }
        if !same {
            return Some("an object is not as it was after rws_serialize() and rws_unserialize()");
        }

        let hooks = Hooks {
            r,
            object: eval(c"named <- new.env()"),
            named: Default::default(),
            found: Default::default(),
            written: Default::default(),
        };
        let data = &hooks as *const Hooks as *mut c_void;
        let naming = rws_write_options {
            progress: Some(note_progress),
            progress_data: data,
            refhook: Some(name_object),
            refhook_data: data,
            ..compressed
        };
        let finding = rws_read_options { refhook: Some(find_object), refhook_data: data, ..Default::default() };
        let holder = eval(c"holder <- list(named, new.env(), named)");
        let bytes = (r.protect)(rws_serialize(holder, &naming));
        let size = (r.xlength)(bytes) as usize;
        let back = (r.protect)(rws_unserialize((r.raw)(bytes) as *const c_void, size, &finding));
        let same = (r.vector_elt)(back, 0) == hooks.object
            && (r.vector_elt)(back, 2) == hooks.object
            && (r.vector_elt)(back, 1) != (r.vector_elt)(holder, 1);
        rws_save(saved, call.path, &naming);
        let file = std::fs::metadata(OsStr::from_bytes(CStr::from_ptr(call.path).to_bytes()));
        (r.unprotect)(2);
        if hooks.named.get() != 1 || hooks.found.get() != 1 {
            return Some("the reference hooks were not called once for an object");
        }
        if !same {
            return Some("an object that was named is not what the hook of the read found, or another is");
        }
        let Ok(file) = file else {
            return Some("the file that rws_save() wrote cannot be looked at");
        };
        if hooks.written.get() != file.len() {
            return Some("the progress hook was not told the size of the file");
        }

        // Make the original, packed and restored values distinguishable.
        eval(
            c"{
                pair <- list(wrap = function(x) unclass(x), unwrap = function(x) x + 1)
                old <- options(rws = list(wrappers = list(measurement = pair)))
                reading <- structure(42, class = 'measurement')
                sample_env <- list2env(list(x = reading))
                packed <- 42
              }",
        );
        let sample = eval(c"sample_env");
        let reading = eval(c"reading");
        let packed = eval(c"packed");
        let target = eval(c"target <- new.env()");
        rws_save(sample, call.path, &compressed);
        rws_load(call.path, target, &no_unwrap);
        if !holds(c"identical(target$x, packed)") {
            return Some("rws_load() did not leave the value packed");
        }
        rws_save(sample, call.path, &reporting(RWS_NO_WRAP));
        rws_load(call.path, target, std::ptr::null());
        if committed.get() != 1 || !holds(c"identical(target$x, reading)") {
            return Some("rws_save() did not skip the wrapper");
        }

        for (flags, expected) in [(0, packed), (RWS_NO_WRAP, reading)] {
            rws_write(reading, call.path, &reporting(flags));
            let value = (r.protect)(rws_read(call.path, &no_unwrap));
            let bytes = (r.protect)(rws_serialize(reading, &reporting(flags)));
            let data = (r.raw)(bytes) as *const c_void;
            let size = (r.xlength)(bytes) as usize;
            let back = (r.protect)(rws_unserialize(data, size, &no_unwrap));
            let same = (r.identical)(value, expected, IDENTICAL_FLAGS) != 0
                && (r.identical)(back, expected, IDENTICAL_FLAGS) != 0;
            (r.unprotect)(3);
            if committed.get() != 1 || !same {
                return Some("the single-object wrapper flags did not select the expected value");
            }
        }
        eval(c"options(old)");

        // The constants are declared apart from the header's, so each is
        // told apart by bit 0 (compression) and bit 5 (payload reuse).
        // Only balanced switches to a full search on the third write.
        // See compression_fails() in tests/embed/embed.c.
        eval(
            c"{
                Sys.unsetenv('RWS_DEDUP_PAYLOADS')
                set.seed(135)
                x <- cumsum(sample.int(8L, 65536L, TRUE))
                adjacent <- list(x, x[])
                scattered <- list(x, replace(x, 100L, -1L), x[])
              }",
        );
        let lists = [eval(c"adjacent"), eval(c"scattered"), eval(c"scattered")];
        let modes = [
            (RWS_COMPRESS_NONE, [0x00, 0x00, 0x00]),
            (RWS_COMPRESS_BALANCED, [0x21, 0x01, 0x21]),
            (RWS_COMPRESS_FAST, [0x21, 0x01, 0x01]),
            (RWS_COMPRESS_COMPACT, [0x21, 0x21, 0x21]),
        ];
        for (compress, expected) in modes {
            let options = rws_write_options { compress, ..Default::default() };
            for (i, (list, flags)) in lists.iter().zip(expected).enumerate() {
                if i == 2 {
                    eval(c"Sys.setenv(RWS_DEDUP_PAYLOADS = '1')");
                }
                let bytes = (r.protect)(rws_serialize(*list, &options));
                let features = if (r.xlength)(bytes) > 11 { *(r.raw)(bytes).add(11) & 0x21 } else { 0xff };
                (r.unprotect)(1);
                if features != flags {
                    return Some("a compression mode did not write as its constant names");
                }
            }
            eval(c"Sys.unsetenv('RWS_DEDUP_PAYLOADS')");
        }

        None
    }

    /// Run under R_ToplevelExec(), which is where an R error from the
    /// library ends up.
    unsafe extern "C-unwind" fn run_in_r(data: *mut c_void) {
        let call = &mut *(data as *mut Call);
        call.failed = Some("an R error");

        // a second call is to change nothing
        rws_init_with(lookup, call.library);
        rws_init_with(lookup, call.library);

        call.failed = check(call);
    }

    pub fn run(home: &Path) -> Result<(), String> {
        let library_path = CString::new(home.join(LIBRARY).as_os_str().as_bytes()).unwrap();
        let file = std::env::temp_dir().join(format!("rws-embed-{}.rws", std::process::id()));
        let path = CString::new(file.as_os_str().as_bytes()).unwrap();

        let result = unsafe {
            let library = dlopen(library_path.as_ptr(), RTLD_NOW | RTLD_GLOBAL);
            if library.is_null() {
                let reason = CStr::from_ptr(dlerror()).to_string_lossy().into_owned();
                return Err(format!("cannot load R: {reason}"));
            }

            let r = R {
                init_embedded: symbol(library, c"Rf_initEmbeddedR")?,
                end_embedded: symbol(library, c"Rf_endEmbeddedR")?,
                toplevel_exec: symbol(library, c"R_ToplevelExec")?,
                parse_eval: symbol(library, c"R_ParseEvalString")?,
                protect: symbol(library, c"Rf_protect")?,
                unprotect: symbol(library, c"Rf_unprotect")?,
                raw: symbol(library, c"RAW")?,
                xlength: symbol(library, c"XLENGTH")?,
                vector_elt: symbol(library, c"VECTOR_ELT")?,
                as_logical: symbol(library, c"Rf_asLogical")?,
                as_integer: symbol(library, c"Rf_asInteger")?,
                identical: symbol(library, c"R_compute_identical")?,
                mk_string: symbol(library, c"Rf_mkString")?,
                global_env: symbol(library, c"R_GlobalEnv")?,
                nil_value: symbol(library, c"R_NilValue")?,
            };

            // "-s" rather than "--no-echo", which R 3.6 does not know
            let mut args = [c"rws-embed", c"--vanilla", c"--quiet", c"-s"].map(|arg| arg.as_ptr() as *mut c_char);
            (r.init_embedded)(args.len() as c_int, args.as_mut_ptr());

            let mut call = Call { r: &r, library, path: path.as_ptr(), failed: None };
            let completed = (r.toplevel_exec)(run_in_r, &mut call as *mut Call as *mut c_void) != 0;
            (r.end_embedded)(0);

            match (completed, call.failed) {
                (true, None) => Ok(()),
                (_, Some(what)) => Err(what.to_string()),
                (false, None) => Err("an R error".to_string()),
            }
        };

        let _ = std::fs::remove_file(&file);
        result
    }
}
