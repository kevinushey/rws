#ifndef RWS_H
#define RWS_H

/*
 * rws: fast, sharing-preserving serialization of R workspaces.
 *
 * Every function here must be called from the thread running R, and signals
 * failure as an R error (a longjmp). Resources owned by the library (open
 * files, buffers) are released before the error propagates, and a failed
 * write never leaves a partially written file at the destination path.
 * C++ callers should call these through R_UnwindProtect() or R_ToplevelExec()
 * if they have frames that must be unwound.
 *
 * Paths are in the native encoding and are not tilde-expanded.
 */

#include <stddef.h>

#include <Rinternals.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RWS_VERSION_MAJOR 0
#define RWS_VERSION_MINOR 1
#define RWS_VERSION_PATCH 0

/* Version of the on-disk format that this library writes and reads. */
#define RWS_FORMAT_VERSION 1

/*
 * How to write. A function that takes options accepts NULL for the
 * defaults, which are also what a zero-initialized structure holds.
 */
typedef struct rws_options {
  /*
   * Nonzero to compress the output with Zstandard. How much smaller the
   * output gets depends entirely on the data, and what does not compress
   * comes out a few bytes larger. Writing and reading take longer.
   * Reading needs no option: compressed input is recognized.
   */
  int compress;
} rws_options;

/*
 * Save every binding of 'env' (hidden names included) to the file at 'path'.
 *
 * Objects reachable through more than one path are written once, and are
 * shared again after loading. Promises are not forced and active bindings
 * are not evaluated. References to 'env' itself are stored symbolically,
 * and resolve to whichever environment the file is later loaded into.
 */
void rws_save(SEXP env, const char* path, const rws_options* options);

/*
 * Load the bindings saved by rws_save() into 'env'. Returns a character
 * vector naming the bindings that were created.
 */
SEXP rws_load(const char* path, SEXP env);

/* Write a single object to the file at 'path'. */
void rws_write(SEXP object, const char* path, const rws_options* options);

/* Read an object written by rws_write(). */
SEXP rws_read(const char* path);

/* Serialize a single object to a raw vector. */
SEXP rws_serialize(SEXP object, const rws_options* options);

/* Reconstruct an object from bytes produced by rws_serialize(). */
SEXP rws_unserialize(const void* data, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* RWS_H */
