#ifndef RWS_H
#define RWS_H

/*
 * rws: fast, sharing-preserving serialization of R workspaces.
 *
 * The library has to be initialized before any other function here is
 * called: see rws_init(). The two that report the library's version are
 * the exception to this and to the next paragraph: see rws_version().
 *
 * Every function here must be called from the thread running R, and signals
 * failure as an R error (a longjmp), of a class that says what kind of
 * failure it is: see "Errors" below. Resources owned by the library (open
 * files, buffers) are released before the error propagates, and a failed
 * write never leaves a partially written file at the destination path.
 * C++ callers should call these through R_UnwindProtect() or R_ToplevelExec()
 * if they have frames that must be unwound.
 *
 * Paths must be non-NULL. They are in the native encoding and are not
 * tilde-expanded.
 * Readers require exactly one stream per file or memory span, ending
 * with a checksum of its bytes. Memory is checked before it is decoded,
 * and a file at the end, before rws_load() installs any binding, or
 * before the first part of it that R's own serialization wrote is given
 * to R's reader, which can crash on damaged input.
 *
 * External pointers come back as null pointers unless a wrapper rebuilds
 * them, or a reference hook names them in the write and finds them in the
 * read: see "Hooks". For wrappers, the writer checks the object's classes
 * in order. For each class it checks the 'rws' option, then .rws in loaded
 * namespaces, then the built-in wrappers for terra. The reader uses only
 * the source recorded in the file, which can require loading a package and
 * running its code. All three sources work without the rws R package. See
 * "Objects from R packages" in vignettes/embedding.Rmd.
 *
 * The library itself is built without R's headers and refers to none of
 * R's symbols: it finds R's entry points when it is initialized. A program
 * that does not have R's headers either defines RWS_NO_R_HEADERS: see
 * below.
 */

#include <stddef.h>

/*
 * R's headers
 *
 * The functions here take and return SEXP, R's pointer to an object, and
 * this header includes R's <Rinternals.h> for it. A program that is built
 * without R's headers, as one that loads R's library while it runs can
 * be, defines RWS_NO_R_HEADERS before it includes this header:
 *
 *   #define RWS_NO_R_HEADERS
 *   #include <rws.h>
 *
 * The header then includes nothing of R's. It declares SEXP as R does, as
 * a pointer to a structure that is left incomplete, and leaves out
 * rws_init(), which refers to a variable of R's: such a program has
 * rws_init_with() and rws_init_from(). Everything else is the same. The
 * library's own sources are built this way.
 *
 * Leave RWS_NO_R_HEADERS undefined in a file that includes R's headers.
 * With both, SEXP is declared twice, which C11 and C++ allow and C99 does
 * not.
 */
#ifdef RWS_NO_R_HEADERS

typedef struct SEXPREC* SEXP;

#else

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

/* CMake defines rws_EXPORTS while compiling the shared library, which
   exports the functions marked with this and nothing else. */
#if defined(_WIN32) && defined(rws_EXPORTS)
# define RWS_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) && defined(rws_EXPORTS)
# define RWS_EXPORT __attribute__((visibility("default")))
#else
# define RWS_EXPORT
#endif

#define RWS_VERSION_MAJOR 0
#define RWS_VERSION_MINOR 3
#define RWS_VERSION_PATCH 0

/* The three as one number, to compare with rws_version(): 300 for 0.3.0. */
#define RWS_VERSION (RWS_VERSION_MAJOR * 10000 + RWS_VERSION_MINOR * 100 + RWS_VERSION_PATCH)

/* On-disk format read and written by this library. There is no guarantee
   yet that later releases read the files that this one writes. */
#define RWS_FORMAT_VERSION 1

/*
 * The macros above are fixed when a program is compiled: they describe
 * this header. The library that the program runs with can be of another
 * release, if it is a shared library or was built from other sources
 * than this header. These two ask the library itself.
 *
 * Neither needs R. They can be called before the library is initialized
 * and from any thread, and they signal no errors.
 */

/* The version of the library, as RWS_VERSION gives that of this header:
   major * 10000 + minor * 100 + patch. */
RWS_EXPORT int rws_version(void);

/* The newest on-disk format that the library reads and writes. */
RWS_EXPORT int rws_format_version(void);

/*
 * Values of rws_write_options.compress, the modes of the R functions'
 * compress argument. See ?rws_save in R for what each one tries.
 */
#define RWS_COMPRESS_NONE 0
#define RWS_COMPRESS_BALANCED 1
#define RWS_COMPRESS_FAST 2
#define RWS_COMPRESS_COMPACT 3

/*
 * Options
 *
 * Every operation takes a pointer to a structure of options, and NULL for
 * the defaults. Start from the initializer, which records the size of the
 * structure that the caller was compiled with, and set what is wanted:
 *
 *   rws_write_options options = RWS_WRITE_OPTIONS_INIT;
 *   options.compress = RWS_COMPRESS_BALANCED;
 *
 * A later release can add fields at the end of a structure, and only
 * there. In each field, zero asks for the default. That is what lets a
 * caller and a library of different releases work together:
 *
 * - The library reads no further than 'size'. To a caller compiled with
 *   an older, shorter structure, it gives the defaults for the rest.
 * - A caller compiled with a newer, longer structure can use an older
 *   library, as long as the fields that the library does not have are
 *   zero. If one is not, the call is an R error: the caller asked for
 *   something that the library cannot do. The same goes for a flag that
 *   the library does not have. rws_version() tells such a caller which
 *   library it has before it asks.
 * - A 'size' that does not reach the end of 'size' itself is an R error,
 *   as for a structure that was only filled with zeros. So is one that
 *   ends inside a field that the library has.
 *
 * The structures have no padding, so that every byte of one belongs to a
 * field. A field added later has to keep it so.
 */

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
 * Hooks
 *
 * Functions of the caller's that an operation calls as it goes. Each is
 * given the pointer in the field that follows it in the options, which the
 * library does nothing else with. Both are called on the thread running R.
 */

/*
 * How far a write has come: 'written' bytes have gone to the file, or into
 * the result of rws_serialize(). It never goes down in the course of a
 * write, but can be what it was at the call before.
 *
 * The library calls this for about every 16 MiB that it goes through, also
 * in the middle of a long vector, and once more when all is written, before
 * a file is put in place, or before the result is allocated. Go by 'written'
 * and not by the number of calls. The 16 MiB can include what the library
 * makes for itself, such as the indices of a dictionary. It makes no call
 * while it works out how to write a vector or a model, and what it did in
 * that time can bring several calls together afterwards, or a single one,
 * however much it was. A small write makes only the last call, and so does
 * rws_serialize() without compression, which leaves the data where it is
 * until then.
 *
 * Return zero to go on. Any other value stops the write with an error of
 * class "rws_error", and leaves what was at the destination as it was.
 *
 * The writer can be halfway through reading a vector, so this must not use
 * R in any way: it cannot allocate, run R code or signal an error.
 */
typedef int (*rws_progress_fn)(unsigned long long written, void* data);

/*
 * The counterpart of the 'refhook' argument of R's serialize() and
 * unserialize(): refer to an object by a name, rather than write it.
 *
 * In a write, 'x' is an environment, an external pointer or a weak
 * reference. Return R_NilValue to have it written as it would be without
 * the hook, or a character vector of one or more strings, none of them
 * missing, to have that written in its place. Everything that leads to 'x'
 * then refers to the name. The library asks once about each object, before
 * anything of it is written and before looking for a wrapper of its class.
 * It does not ask about the global, base and empty environments, about
 * those of namespaces and attached packages, or in rws_save() about the
 * environment being saved, all of which it writes symbolically.
 *
 * In a read, 'x' is a character vector with the strings that the writer's
 * hook returned, and the value is used wherever the object was. It can be
 * any object, except where R needs one of the type that was named, such as
 * the environment of a function, or where R's own serialization wrote what
 * refers to the object. That goes for compiled code, and for some ALTREP
 * vectors and their attributes, such as as.character(1:10) before anything
 * has read its strings. There, an object of another type is an R error, so a
 * hook does best to give what was named. It must not give an object that is
 * still being read, which other code that ran in the read could have kept:
 * a list could then contain itself. The library asks once about each
 * object that was named, and keeps nothing of the vector. It has not
 * compared a file with its checksum by then, so a damaged one can have a
 * name that no hook gave.
 *
 * The hook can run R code, signal an R error, and call the functions of
 * this library for other objects. Like any code that R runs, it must
 * protect what it allocates, up to the value that it returns. As with the
 * methods of a wrapper, it must not modify an object that is being written,
 * even through another reference. Do not count on a write to use a wrapper
 * that its hook installs, or that comes with a package that its hook loads:
 * have those there before the write.
 */
typedef SEXP (*rws_refhook_fn)(SEXP x, void* data);

/* How to write: for rws_save(), rws_write() and rws_serialize(). */
typedef struct rws_write_options {
  /* sizeof(rws_write_options), which RWS_WRITE_OPTIONS_INIT sets. */
  unsigned size;

  /* Zero, or a combination of RWS_PACKAGE_WRAPPERS_ONLY and RWS_NO_WRAP. */
  unsigned flags;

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
   * In rws_save(), a nonzero value evaluates each promise bound in 'env'
   * before saving it, as R's save() does. Single-object writes ignore
   * this field. Promises that nested environments, closures and '...'
   * hold are left alone. A promise can run any R code, which can change
   * 'env'; what it leaves there is saved, without evaluating promises
   * that it adds under new names. A promise that fails is saved
   * unevaluated, with an R warning that names it once the file is in
   * place. R's rws_save() does this by default.
   */
  int force;

  /*
   * Where rws_save() and rws_write() report whether the destination was
   * replaced, or NULL. It is set to zero once the options are found to
   * have a size, and to one as soon as the new file is in place. It
   * remains one if a subsequent warning (for instance about a promise)
   * becomes an R error. A caller should retry only if it is still zero.
   * rws_serialize() ignores this field.
   */
  int* committed;

  /* Told how far the write has come, or NULL. See "Hooks" above. */
  rws_progress_fn progress;
  void* progress_data;

  /*
   * Names the objects to write a reference to, or NULL to write them all.
   * Input with such a reference can be read only with a hook, and only by
   * a library that has them. See "Hooks" above.
   */
  rws_refhook_fn refhook;
  void* refhook_data;
} rws_write_options;

#define RWS_WRITE_OPTIONS_INIT { sizeof(rws_write_options), 0, 0, 0, NULL, NULL, NULL, NULL, NULL }

/* How to read: for rws_load(), rws_read() and rws_unserialize(). */
typedef struct rws_read_options {
  /* sizeof(rws_read_options), which RWS_READ_OPTIONS_INIT sets. */
  unsigned size;

  /* Zero, or RWS_NO_UNWRAP. */
  unsigned flags;

  /*
   * Finds the objects that the hook of the write named, or NULL. Without
   * one, input that refers to such an object is an R error, before any
   * object is restored. See "Hooks" above.
   */
  rws_refhook_fn refhook;
  void* refhook_data;
} rws_read_options;

#define RWS_READ_OPTIONS_INIT { sizeof(rws_read_options), 0, NULL, NULL }

/*
 * Errors
 *
 * Every error that the library signals is an R condition of class
 * "rws_error". Where a caller is likely to treat a kind of failure in a
 * way of its own, the condition has one more class ahead of that one:
 *
 *   rws_corrupt_error      The input is not a stream that rws wrote, or
 *                          is not all of one: bytes of something else, a
 *                          file cut short, a stream that does not match
 *                          its checksum, contents that do not decode.
 *   rws_unsupported_error  The input or the options ask for something
 *                          that this version of the library, this
 *                          platform or the running R does not have: a
 *                          format version or feature that the library
 *                          does not read, an option, flag or compression
 *                          mode that it does not know, numbers that this
 *                          platform cannot restore exactly, an object
 *                          that needs an internal of R's that the
 *                          running R lacks.
 *   rws_io_error           A file could not be opened, read, written or
 *                          put in place.
 *   rws_memory_error       The library could not allocate memory.
 *
 * Tell failures apart by these classes, with R_tryCatch() or
 * Rf_inherits(), and not by the messages, whose wording can change. A
 * later release can add a class, and can give one to an error that has
 * only "rws_error" now. It will not take a class away from an error that
 * has it.
 *
 * An error that can be of two kinds has only "rws_error". One is that of a
 * QR decomposition that does not come back as it was saved, which the
 * arithmetic of the platform and input that was changed along with its
 * checksum can each be the cause of. Input that does not match its
 * checksum is an "rws_corrupt_error" here too.
 *
 * Three kinds of error are not the library's to give a class, and reach
 * the caller as they were signalled:
 *
 * - Those of R code that the library runs: a wrapper, a promise, an
 *   active binding, a hook, the loading of a package. When rws_save() or
 *   rws_load() goes on without a wrapper that failed, the warning is the
 *   library's; an error that says an object could not be unwrapped is an
 *   "rws_error".
 * - R's own, such as that of an allocation of R's that fails, or of a
 *   warning that options(warn = 2) turns into an error. An interrupt is
 *   not an error.
 * - Those of rws_init_with() and rws_init_from(), and of a function that
 *   is called before the library is initialized: until then, the library
 *   may not have found what it makes a condition with.
 */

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

#ifndef RWS_NO_R_HEADERS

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
RWS_EXPORT void rws_save(SEXP env, const char* path, const rws_write_options* options);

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
RWS_EXPORT SEXP rws_load(const char* path, SEXP env, const rws_read_options* options);

/* Write a single object to the file at 'path'. */
RWS_EXPORT void rws_write(SEXP object, const char* path, const rws_write_options* options);

/* Read an object written by rws_write(). */
RWS_EXPORT SEXP rws_read(const char* path, const rws_read_options* options);

/* Serialize a single object to a raw vector. */
RWS_EXPORT SEXP rws_serialize(SEXP object, const rws_write_options* options);

/* Reconstruct an object from bytes produced by rws_serialize(). */
RWS_EXPORT SEXP rws_unserialize(const void* data, size_t size, const rws_read_options* options);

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
 * did not write is an rws_corrupt_error, and one in a format version
 * whose header the library does not know is an rws_unsupported_error: see
 * "Errors" above.
 */
RWS_EXPORT void rws_info(const char* path, rws_file_info* info);

#undef RWS_EXPORT

#ifdef __cplusplus
}
#endif

#endif /* RWS_H */
