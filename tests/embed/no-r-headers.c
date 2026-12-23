/*
 * The part of the embedding test that is built without R's headers, as a
 * program that loads R's library while it runs can be. It takes rws.h
 * with RWS_NO_R_HEADERS, and CMake compiles it where R's headers are not
 * to be found: see CMakeLists.txt.
 *
 * It finds R's entry points by name, for the run of the test that leaves
 * some of them out, and writes and reads an object for every run. It
 * would be apart from embed.c in any case: <windows.h> clashes with the
 * R headers that embed.c includes.
 */

#ifdef _WIN32
# include <windows.h>
#else
# ifndef _GNU_SOURCE
#  define _GNU_SOURCE /* for RTLD_DEFAULT; ahead of every system header */
# endif
# include <dlfcn.h>
#endif

#include <string.h>

#define RWS_NO_R_HEADERS
#include "rws.h"

/* R's own include guard, for a build that has R's headers within reach
   of this file after all. */
#ifdef R_INTERNALS_H_
# error "rws.h included R's headers with RWS_NO_R_HEADERS defined"
#endif

static void* r_symbol(const char* name)
{
#ifdef _WIN32
  return (void*) GetProcAddress(GetModuleHandleA("R.dll"), name);
#else
  return dlsym(RTLD_DEFAULT, name);
#endif
}

/* 'data' names the internal of R's that the lookup acts as if R did not have. */
static void* lookup_without(const char* name, void* data)
{
  const char* hidden = data;
  return strcmp(name, hidden) == 0 ? NULL : r_symbol(name);
}

void embed_init_without(const char* hidden)
{
  rws_init_with(lookup_without, (void*) hidden);
}

/*
 * Write 'object' to the file at 'path' and read it back, with options of
 * both kinds: the library reads them by the layout that rws.h gives them
 * here. 'object' is the caller's to protect.
 */
SEXP embed_write_and_read(SEXP object, const char* path, int* committed)
{
  rws_write_options writing = RWS_WRITE_OPTIONS_INIT;
  writing.compress = RWS_COMPRESS_BALANCED;
  writing.committed = committed;
  rws_write(object, path, &writing);

  rws_read_options reading = RWS_READ_OPTIONS_INIT;
  reading.flags = RWS_NO_UNWRAP;
  return rws_read(path, &reading);
}
