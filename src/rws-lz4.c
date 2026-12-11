/*
 * The bundled LZ4 library (src/lz4, version 1.11.1) is compiled as part of
 * this file, with every one of its functions given internal linkage. A
 * program that links rws statically may link its own copy of LZ4, and a
 * second set of LZ4_* symbols would collide with it; in a shared library
 * they could be bound to whichever copy the process loaded first.
 *
 * The 'rws-symbols' test of the CMake build fails if an LZ4 symbol gets out,
 * as one could after an update of the bundled sources.
 *
 * R's headers are kept out of this file: older versions define macros such
 * as 'length' that LZ4 uses as ordinary names.
 */

#include "rws-lz4.h"

#if defined(__GNUC__) || defined(__clang__)
/* most of LZ4's interface goes unused here */
# define RWS_LZ4_INTERNAL static __attribute__((unused))
#else
# define RWS_LZ4_INTERNAL static
#endif

#define LZ4LIB_VISIBILITY RWS_LZ4_INTERNAL

/* gives LZ4LIB_VISIBILITY to the functions lz4.h declares for static linking only */
#define LZ4_STATIC_LINKING_ONLY
#define LZ4_PUBLISH_STATIC_FUNCTIONS

/* lz4.c sets this for its own use of functions it deprecates, but only
   takes effect if it is set before lz4.h is first included */
#define LZ4_DISABLE_DEPRECATE_WARNINGS

/*
 * LZ4 declares these four without LZ4LIB_VISIBILITY. A function keeps the
 * linkage of its first declaration, so each is declared here ahead of LZ4's
 * own declaration: the first in lz4.h, the others in lz4.c.
 */
RWS_LZ4_INTERNAL int LZ4_compress_destSize_extState(
  void* state,
  const char* src,
  char* dst,
  int* srcSizePtr,
  int targetDstSize,
  int acceleration
);

#include "lz4/lz4.h"

RWS_LZ4_INTERNAL int LZ4_compress_forceExtDict(
  LZ4_stream_t* LZ4_dict,
  const char* source,
  char* dest,
  int srcSize
);

RWS_LZ4_INTERNAL int LZ4_decompress_safe_forceExtDict(
  const char* source,
  char* dest,
  int compressedSize,
  int maxOutputSize,
  const void* dictStart,
  size_t dictSize
);

RWS_LZ4_INTERNAL int LZ4_decompress_safe_partial_forceExtDict(
  const char* source,
  char* dest,
  int compressedSize,
  int targetOutputSize,
  int dstCapacity,
  const void* dictStart,
  size_t dictSize
);

#include "lz4/lz4.c"

size_t rws_lz4_bound(size_t n)
{
  return (size_t) LZ4_compressBound((int) n);
}

size_t rws_lz4_compress(const void* source, size_t n, void* dest, size_t capacity)
{
  int size = LZ4_compress_default(source, dest, (int) n, (int) capacity);
  return size > 0 ? (size_t) size : 0;
}

bool rws_lz4_decompress(const void* source, size_t source_size, void* dest, size_t n)
{
  return LZ4_decompress_safe(source, dest, (int) source_size, (int) n) == (int) n;
}
