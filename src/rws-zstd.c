/*
 * The bundled Zstandard library (src/zstd, version 1.6.0) is compiled as
 * part of this file, and none of its symbols leave it under their own
 * names. R can be built with Zstandard, and a program that links rws may
 * have a copy too. In a static link, a second set of ZSTD_* symbols would
 * collide with the first; in a shared library, calls from one function of
 * the bundled copy to another could be bound to whichever copy the process
 * loaded first, which need not be the same version.
 *
 * Zstandard has functions that its source files call in one another, so
 * they cannot all be given internal linkage the way a library of a single
 * file can. Its external symbols are renamed instead, by the macros of
 * rws-zstd-symbols.h. The 'rws-symbols' test of the CMake build fails if a
 * symbol gets out under a name that is not one of rws's, as one would after
 * an update of the bundled sources that adds a function.
 *
 * R's headers are kept out of this file. It has no use for them, and older
 * versions define short names such as 'length' as macros.
 */

#include "rws-zstd.h"

#include "rws-zstd-symbols.h"

#if defined(__GNUC__) || defined(__clang__)
# define RWS_ZSTD_INTERNAL static __attribute__((unused))
#else
# define RWS_ZSTD_INTERNAL static
#endif

/*
 * Zstandard defines these three names as macros as well, so a macro cannot
 * rename them. A function keeps the linkage of its first declaration, so
 * each is declared here ahead of Zstandard's own declaration.
 */
RWS_ZSTD_INTERNAL unsigned ZSTD_isError(size_t code);
RWS_ZSTD_INTERNAL unsigned FSE_isError(size_t code);
RWS_ZSTD_INTERNAL unsigned HUF_isError(size_t code);

/* Zstandard would otherwise mark its interface as exported from a shared
   library, whatever rws itself is built to export. */
#define ZSTDLIB_VISIBLE
#define ZSTDERRORLIB_VISIBLE

/*
 * From here to the last of the source files, this is Zstandard's own
 * single-file build (build/single_file_libs/zstd-in.c in its repository)
 * without multithreading and without the dictionary builder.
 */
#define DEBUGLEVEL 0
#define MEM_MODULE
#define XXH_NAMESPACE ZSTD_
#define XXH_PRIVATE_API
#define XXH_INLINE_ALL
#define ZSTD_LEGACY_SUPPORT 0
#define ZSTD_TRACE 0
#define ZSTD_DISABLE_ASM 1

#define ZSTD_DEPS_NEED_MALLOC
#define ZSTD_DEPS_NEED_MATH64
#include "zstd/common/zstd_deps.h"

#include "zstd/common/debug.c"
#include "zstd/common/entropy_common.c"
#include "zstd/common/error_private.c"
#include "zstd/common/fse_decompress.c"
#include "zstd/common/threading.c"
#include "zstd/common/pool.c"
#include "zstd/common/zstd_common.c"

#include "zstd/compress/fse_compress.c"
#include "zstd/compress/hist.c"
#include "zstd/compress/huf_compress.c"
#include "zstd/compress/zstd_compress_literals.c"
#include "zstd/compress/zstd_compress_sequences.c"
#include "zstd/compress/zstd_compress_superblock.c"
#include "zstd/compress/zstd_preSplit.c"
#include "zstd/compress/zstd_compress.c"
#include "zstd/compress/zstd_double_fast.c"
#include "zstd/compress/zstd_fast.c"
#include "zstd/compress/zstd_lazy.c"
#include "zstd/compress/zstd_ldm.c"
#include "zstd/compress/zstd_opt.c"

#include "zstd/decompress/huf_decompress.c"
#include "zstd/decompress/zstd_ddict.c"
#include "zstd/decompress/zstd_decompress.c"
#include "zstd/decompress/zstd_decompress_block.c"

/*
 * The lowest of Zstandard's regular levels. The filters of rws-filter.c
 * leave little for the longer search of a higher level to find, which then
 * takes its time for almost nothing.
 */
#define RWS_ZSTD_LEVEL 1

rws_zstd_encoder* rws_zstd_encoder_create(void)
{
  return (rws_zstd_encoder*) ZSTD_createCCtx();
}

rws_zstd_decoder* rws_zstd_decoder_create(void)
{
  return (rws_zstd_decoder*) ZSTD_createDCtx();
}

void rws_zstd_encoder_free(rws_zstd_encoder* encoder)
{
  ZSTD_freeCCtx((ZSTD_CCtx*) encoder);
}

void rws_zstd_decoder_free(rws_zstd_decoder* decoder)
{
  ZSTD_freeDCtx((ZSTD_DCtx*) decoder);
}

size_t rws_zstd_bound(size_t n)
{
  return ZSTD_compressBound(n);
}

size_t rws_zstd_compress(rws_zstd_encoder* encoder, const void* source, size_t n, void* dest, size_t capacity)
{
  size_t size = ZSTD_compressCCtx((ZSTD_CCtx*) encoder, dest, capacity, source, n, RWS_ZSTD_LEVEL);
  return ZSTD_isError(size) ? 0 : size;
}

size_t rws_zstd_compress_planes(
  rws_zstd_encoder* encoder,
  const void* source,
  size_t n,
  unsigned planes,
  void* dest,
  size_t capacity
) {
  size_t plane = n / planes;
  size_t total = 0;

  for (unsigned k = 0; k < planes; k++) {
    size_t size = ZSTD_compressCCtx(
      (ZSTD_CCtx*) encoder,
      (char*) dest + total,
      capacity - total,
      (const char*) source + k * plane,
      plane,
      RWS_ZSTD_LEVEL
    );
    if (ZSTD_isError(size))
      return 0;

    total += size;
  }

  return total;
}

bool rws_zstd_decompress(rws_zstd_decoder* decoder, const void* source, size_t source_size, void* dest, size_t n)
{
  /* an error is a size that no output has */
  return ZSTD_decompressDCtx((ZSTD_DCtx*) decoder, dest, n, source, source_size) == n;
}
