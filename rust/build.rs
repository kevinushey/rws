// Builds the C library from the sources of the R package. Nothing here
// looks for R: the library is built without R's headers and refers to
// none of its symbols. See src/rws-r.h.

// Not src/init.c, which is the glue of the R package and does need R.
const SOURCES: &[&str] = &[
    "src/rws-api.c",
    "src/rws-columns.c",
    "src/rws-compat.c",
    "src/rws-compress.c",
    "src/rws-contexts.c",
    "src/rws-decompress.c",
    "src/rws-derived.c",
    "src/rws-filter.c",
    "src/rws-format.c",
    "src/rws-history.c",
    "src/rws-io.c",
    "src/rws-masks.c",
    "src/rws-matrix.c",
    "src/rws-policy.c",
    "src/rws-predict.c",
    "src/rws-qr.c",
    "src/rws-read.c",
    "src/rws-rows.c",
    "src/rws-table.c",
    "src/rws-timestamps.c",
    "src/rws-write.c",
    "src/rws-zstd.c",
];

fn main() {
    // the headers, and the sources of Zstandard that src/rws-zstd.c includes
    println!("cargo:rerun-if-changed=src");
    println!("cargo:rerun-if-changed=inst/include/rws.h");

    // cc reads CFLAGS after Build::flag(). Since cc 1.2.15 it combines
    // all CFLAGS variants, with CFLAGS_<target> last. Append only for this
    // build script, before creating the Build that snapshots its environment.
    let compiler = cc::Build::new().get_compiler();
    let key = format!("CFLAGS_{}", std::env::var("TARGET").unwrap());
    let mut flags = std::env::var_os(&key).unwrap_or_default();
    flags.push(if compiler.is_like_msvc() {
        " /fp:precise"
    } else {
        " -fno-fast-math"
    });
    std::env::set_var(key, flags);

    let mut build = cc::Build::new();
    build.include("inst/include");
    build.files(SOURCES);

    if compiler.is_like_msvc() {
        // 'restrict' is not a keyword of the compiler's default language
        build.flag("/std:c11");
        // fopen() and strerror() are used as the C standard has them
        build.define("_CRT_SECURE_NO_WARNINGS", None);
    } else {
        build.flag_if_supported("-std=gnu99");
    }

    // functions that R calls back take parameters that they have no use for
    build.flag_if_supported("-Wno-unused-parameter");

    build.compile("rws");

    // dlsym() and its relatives were in a library of their own before glibc 2.34
    let os = std::env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    if os == "linux" || os == "android" {
        println!("cargo:rustc-link-lib=dl");
    }

    // fma() and its relatives are in a library of their own on most of Unix
    if std::env::var("CARGO_CFG_UNIX").is_ok() {
        println!("cargo:rustc-link-lib=m");
    }
}
