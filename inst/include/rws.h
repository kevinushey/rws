#ifndef RWS_H
#define RWS_H

/*
 * rws: fast, sharing-preserving serialization of R workspaces.
 *
 * The library has to be initialized before any other function here is
 * called: see rws_init().
 *
 * Every function here must be called from the thread running R, and signals
 * failure as an R error (a longjmp). Resources owned by the library (open
 * files, buffers) are released before the error propagates, and a failed
 * write never leaves a partially written file at the destination path.
 * C++ callers should call these through R_UnwindProtect() or R_ToplevelExec()
 * if they have frames that must be unwound.
 *
 * Paths must be non-NULL. They are in the native encoding and are not
 * tilde-expanded.
 * Readers require exactly one stream per file or memory span, ending
 * with a checksum of its bytes. Memory is checked before it is decoded,
 * and a file at the end, before rws_load() installs any binding.
 *
 * External pointers come back as null pointers unless a wrapper rebuilds
 * them. The writer checks the object's classes in order. For each class
 * it checks the 'rws' option, then .rws in loaded namespaces, then the
 * built-in wrappers for terra. The reader uses only the source recorded
 * in the file, which can require loading a package and running its code.
 * All three sources work without the rws R package. See "Objects from
 * R packages" in vignettes/embedding.Rmd.
 *
 * The library itself is built without R's headers and refers to none of
 * R's symbols: it finds R's entry points when it is initialized. A program
 * that does not have R's headers either can declare the functions here
 * itself, with SEXP as a pointer to an incomplete type.
 */

#include <stddef.h>

/* The library's own sources declare what they use of R: see src/rws-r.h. */
#ifndef RWS_R_H

/*
 * Microsoft's C compiler rejects R's headers in two places: Rcomplex is a
 * union with a C99 complex number in it (R 4.3 and later), and Rboolean is
 * an enumeration with an explicit underlying type (R 4.5 and later). R
 * still offers an older form of each with the same layout: a structure of
 * two doubles, and an enumeration without an explicit type, which is an
 * int. A C++ compiler accepts R's headers as they are.
 *
 * This works only if no header of R's is included before this one.
 */
# if defined(_MSC_VER) && !defined(__clang__) && !defined(__cplusplus)
#  ifndef R_LEGACY_RCOMPLEX
#   define R_LEGACY_RCOMPLEX
#  endif
#  include <Rconfig.h>
#  undef HAVE_ENUM_BASE_TYPE
# endif

# include <Rinternals.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* CMake defines rws_EXPORTS while compiling the shared library.
   MSVC needs to be told which functions to export from its DLL. */
#if defined(_MSC_VER) && defined(rws_EXPORTS)
# define RWS_EXPORT __declspec(dllexport)
#else
# define RWS_EXPORT
#endif

#define RWS_VERSION_MAJOR 0
#define RWS_VERSION_MINOR 3
#define RWS_VERSION_PATCH 0

/* On-disk format read and written by this library. It is stable from
   rws 0.3.0 on: a release reads the files that earlier releases wrote,
   back to 0.3.0. */
#define RWS_FORMAT_VERSION 1

/*
 * Values of rws_options.compress, the modes of the R functions' compress
 * argument. See ?rws_save in R for what each one tries.
 */
#define RWS_COMPRESS_NONE 0
#define RWS_COMPRESS_BALANCED 1
#define RWS_COMPRESS_FAST 2
#define RWS_COMPRESS_COMPACT 3

/*
 * How to write. A function that takes options accepts NULL for the
 * defaults, which are also what a zero-initialized structure holds.
 */
typedef struct rws_options {
  /*
   * One of the RWS_COMPRESS_ values above; any other is an R error.
   * Compression uses Zstandard. How much smaller the output gets depends
   * entirely on the data, and what does not compress comes out a few
   * bytes larger. Writing and reading take longer. Readers detect
   * compression automatically. Older readers may not
   * support the encodings that a mode selects.
   */
  int compress;

  /*
   * In rws_save() and rws_save_ex(), a nonzero value evaluates each
   * promise bound in 'env' before saving it, as R's save() does.
   * Single-object writes ignore this field. Promises that nested
   * environments, closures and '...' hold are left alone. A promise can
   * run any R code, which can change 'env'; what it leaves there is saved,
   * without evaluating promises that it adds under new names. A promise
   * that fails is saved unevaluated, with an R warning that names it once
   * the file is in place. R's rws_save() does this by default.
   */
  int force;
} rws_options;

/*
 * Returns the address of R's entry point or variable of the given name,
 * or NULL if the running R has none. 'data' is what rws_init_with() was
 * given.
 */
typedef void* (*rws_lookup_fn)(const char* name, void* data);

/*
 * Initialize the library: find R's entry points with 'lookup', find out
 * which version of R is running, and choose how to do what differs
 * between versions of R. Call this once R is initialized, with rounding
 * set to nearest. Initialization checks the decimal decoder and signals
 * an R error if it cannot reproduce the expected bits. Calling this again
 * after successful initialization does nothing.
 *
 * This is for a program that loads R's library itself, and has a handle
 * to look names up with: around dlsym() or GetProcAddress(), 'lookup' is
 * one line. 'lookup' is not called after this returns.
 *
 * One build of the library works with every version of R that it
 * supports, R 3.6 and later, and this is where it adapts to the one it
 * finds. If the running R lacks something the library needs, the error
 * names what is missing, and the other functions here then fail with an
 * error of their own. Initialization needs two groups of R's internals:
 * those that every object can need under the running R, and those that
 * rws uses in place of an API function of a newer R. From R 4.6 on, it
 * needs none. An R without one of the other internals makes only the
 * objects that need it fail, with an error that names it: see "Relying
 * on R's internals" in vignettes/implementation.Rmd.
 *
 * A function here that is called before the library is initialized also
 * fails with an R error, as long as R is initialized and a search of the
 * whole process finds it. Before R starts, there is no R to signal an
 * error to, so the program stops with a diagnostic.
 */
RWS_EXPORT void rws_init_with(rws_lookup_fn lookup, void* data);

/*
 * As rws_init_with(), looking names up in the library that 'address' is
 * in: the address of any of R's functions or variables will do.
 */
RWS_EXPORT void rws_init_from(const void* address);

#ifndef RWS_R_H

/*
 * As rws_init_with(), for a program that is linked against R: names are
 * looked up in the R that the program's own references to R lead to.
 */
static inline void rws_init(void)
{
  rws_init_from(&R_NilValue);
}

#endif

/*
 * Save every binding of 'env' (hidden names included) to the file at 'path'.
 *
 * Objects reachable through more than one path are written once, and are
 * shared again after loading, with the exceptions that the R documentation
 * of rws_save() lists. References to 'env' itself are stored symbolically,
 * and resolve to whichever environment the file is later loaded into.
 *
 * rws saves active bindings without calling them, and promises without
 * forcing them unless 'force' is set in the options. When R serializes
 * compiled code or private ALTREP state, its namespace check can call an
 * active binding named '.__NAMESPACE__.' or an active 'spec' binding in
 * the environment it names.
 *
 * If wrap() fails, rws_save() saves the object without its wrapper and
 * warns once the file is in place. Data behind a pointer can be lost.
 * rws_write() and rws_serialize() signal an error on wrapper failure.
 */
RWS_EXPORT void rws_save(SEXP env, const char* path, const rws_options* options);

/*
 * Load the bindings saved by rws_save() into 'env'. Returns a character
 * vector naming the bindings it loaded. The reader checks the whole
 * stream and every binding before assigning anything to 'env'. It cannot
 * undo side effects of loading packages or running wrapper methods.
 * After the checks, two things can still stop the load with some bindings
 * assigned. One is running out of memory. The other, in R 3.6, is R code
 * run by rm() when switching between active and ordinary bindings.
 *
 * If unwrap() is missing or fails, rws_load() keeps the value returned by
 * wrap() and warns after assigning the bindings. If R needs the original
 * object, for example as a function's enclosing environment, rws_load()
 * signals an error before assigning any bindings. See "When a wrapper
 * fails" in vignettes/implementation.Rmd. Both rws_read() and
 * rws_unserialize() signal an error on wrapper failure.
 */
RWS_EXPORT SEXP rws_load(const char* path, SEXP env);

/* Write a single object to the file at 'path'. */
RWS_EXPORT void rws_write(SEXP object, const char* path, const rws_options* options);

/*
 * If the writer selects a wrapper from the 'rws' option, stop with an
 * error before calling it, even if a package also supplies a wrapper for
 * that class. Packages that supply wrappers must still be available on read.
 */
#define RWS_PACKAGE_WRAPPERS_ONLY 1u

/*
 * Write ordinary representations without looking up or calling wrappers.
 * This also skips built-ins and takes precedence over RWS_PACKAGE_WRAPPERS_ONLY.
 * Data behind external pointers can be lost.
 */
#define RWS_NO_WRAP 2u

/*
 * Read the saved representations without looking up or calling unwrap().
 * Skipping a method does not warn. If R needs the original object, the
 * read fails before any workspace bindings are assigned. Other parts of
 * the input can still load packages or run R code.
 */
#define RWS_NO_UNWRAP 4u

/*
 * As rws_save() and rws_write(), with optional reporting of whether the
 * destination was replaced. Set 'flags' to zero or a combination of
 * RWS_PACKAGE_WRAPPERS_ONLY and RWS_NO_WRAP.
 * If 'committed' is not NULL, it is set to zero on entry and to
 * one as soon as the new file is in place. It remains one if a subsequent
 * warning (for instance about a promise) becomes an R error. A caller
 * should retry only if 'committed' is still zero.
 */
RWS_EXPORT void rws_save_ex(SEXP env, const char* path, const rws_options* options, unsigned flags, int* committed);
RWS_EXPORT void rws_write_ex(SEXP object, const char* path, const rws_options* options, unsigned flags, int* committed);

/* Read an object written by rws_write(). */
RWS_EXPORT SEXP rws_read(const char* path);

/* Serialize a single object to a raw vector. */
RWS_EXPORT SEXP rws_serialize(SEXP object, const rws_options* options);

/* Reconstruct an object from bytes produced by rws_serialize(). */
RWS_EXPORT SEXP rws_unserialize(const void* data, size_t size);

/* As rws_serialize(), with the same flags as rws_write_ex(). */
RWS_EXPORT SEXP rws_serialize_ex(SEXP object, const rws_options* options, unsigned flags);

/* As the corresponding readers above, with 'flags' zero or RWS_NO_UNWRAP. */
RWS_EXPORT SEXP rws_load_ex(const char* path, SEXP env, unsigned flags);
RWS_EXPORT SEXP rws_read_ex(const char* path, unsigned flags);
RWS_EXPORT SEXP rws_unserialize_ex(const void* data, size_t size, unsigned flags);

/* Values of rws_file_info.content. */
#define RWS_INFO_WORKSPACE 1 /* the bindings of an environment: rws_save() */
#define RWS_INFO_OBJECT 2    /* a single object: rws_write() */

/*
 * What the header of a file says about it: see rws_info(). Start from the
 * initializer, which records the size of the structure that the caller
 * was compiled with:
 *
 *   rws_file_info info = RWS_FILE_INFO_INIT;
 *   rws_info(path, &info);
 *
 * A later release can add fields at the end of the structure, and only
 * there. The library writes no further than 'size', so a caller compiled
 * with an older, shorter structure gets the fields it has. To a caller
 * compiled with a newer, longer one, an older library gives zeros in the
 * fields that it does not have. The structure has no padding, and a field
 * added later has to keep it so.
 */
typedef struct rws_file_info {
  /* sizeof(rws_file_info), which RWS_FILE_INFO_INIT sets. A size that
     does not reach the end of 'size' itself is an R error. */
  unsigned size;

  /* The version of the format that the file is in: RWS_FORMAT_VERSION,
     as the library reports on no other. */
  int format;

  /* RWS_INFO_WORKSPACE or RWS_INFO_OBJECT. */
  int content;

  /* Nonzero if the file was written with compression. */
  int compressed;

  /* The versions of rws and of R that wrote the file: major, minor and
     patch. */
  int rws_version[3];
  int r_version[3];

  /* The name of the native encoding of the session that wrote the file,
     or an empty string if the file does not record one. */
  char encoding[64];
} rws_file_info;

#define RWS_FILE_INFO_INIT { sizeof(rws_file_info), 0, 0, 0, { 0, 0, 0 }, { 0, 0, 0 }, "" }

/*
 * Describe the file at 'path', which rws_save() or rws_write() wrote, in
 * 'info'. This reads only the start of the file. It restores no object,
 * loads no package and runs no R code, and it does not check that the
 * rest of the file is intact: a file that this describes can still fail
 * to load.
 *
 * What this reports depends on the file alone, and not on what the
 * library can read: a file that requires a feature the library lacks is
 * described like any other, and fails when it is loaded. A file that rws
 * did not write, or one in a format version whose header the library
 * does not know, is an R error.
 */
RWS_EXPORT void rws_info(const char* path, rws_file_info* info);

#undef RWS_EXPORT

#ifdef __cplusplus
}
#endif

#endif /* RWS_H */
