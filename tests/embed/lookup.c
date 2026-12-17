/*
 * Finding R's entry points by name, for the run of the embedding test that
 * leaves some of them out. Apart from embed.c, whose R headers <windows.h>
 * clashes with.
 */

#ifdef _WIN32
# include <windows.h>
#else
# ifndef _GNU_SOURCE
#  define _GNU_SOURCE /* for RTLD_DEFAULT */
# endif
# include <dlfcn.h>
#endif

void* embed_r_symbol(const char* name)
{
#ifdef _WIN32
  return (void*) GetProcAddress(GetModuleHandleA("R.dll"), name);
#else
  return dlsym(RTLD_DEFAULT, name);
#endif
}
