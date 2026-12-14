// Builds the C library from the sources of the R package. Nothing here
// looks for R: the library is built without R's headers and refers to
// none of its symbols. See src/rws-r.h.

// Not src/init.c, which is the glue of the R package and does need R.
const SOURCES: [&str; 11] = [
    "src/rws-api.c",
    "src/rws-columns.c",
    "src/rws-compat.c",
    "src/rws-derived.c",
    "src/rws-filter.c",
    "src/rws-io.c",
    "src/rws-predict.c",
    "src/rws-read.c",
    "src/rws-table.c",
    "src/rws-write.c",
    "src/rws-zstd.c",
];

fn main() {
    // the headers, and the sources of Zstandard that src/rws-zstd.c includes
    println!("cargo:rerun-if-changed=src");
    println!("cargo:rerun-if-changed=inst/include/rws.h");

    let mut build = cc::Build::new();
    build.include("inst/include");
    build.files(SOURCES);

    #[cfg(feature = "system-zstd")]
    {
        if let Ok(zstd) = pkg_config::Config::new()
            .atleast_version("1.4.0")
            .probe("libzstd")
        {
            build.define("RWS_USE_SYSTEM_ZSTD", None);
            build.includes(zstd.include_paths);
        } else {
            // Distinguish an old library from a missing one without linking it.
            pkg_config::Config::new()
                .cargo_metadata(false)
                .probe("libzstd")
                .expect("system-zstd requires libzstd");
            println!("cargo:warning=libzstd is older than 1.4.0, using bundled Zstandard");
        }
    }

    if build.get_compiler().is_like_msvc() {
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
}
