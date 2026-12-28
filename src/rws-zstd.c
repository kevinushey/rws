/*
 * The bundled library (src/zstd, version 1.6.0) is compiled as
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
 * The sources are Zstandard's own but for two changes. One is to be made
 * again after an update: zstd.h has no '#pragma clang diagnostic' around
 * ZSTD_defaultCMem, because 'R CMD check' has a NOTE for any file that
 * suppresses diagnostics. The warning it suppressed is only for C++.
 *
 * The other is taken from Zstandard's development branch, and an update to
 * a release that has ZSTD_selectIdx() brings it along. The fast and double
 * fast match finders keep the index of a candidate in range with
 * ZSTD_selectIdx() where 1.6.0 chose between two addresses with
 * ZSTD_selectAddr(), which only x86-64 compiled without a branch: GCC 16 on
 * AArch64 made it one, and level 1 took about 5% longer to write. What that
 * branch lacks, and is to be added again, is ZSTD_ALLOW_POINTER_OVERFLOW_ATTR
 * on ZSTD_match4Found_cmov() and ZSTD_match4Found_branch(): they now add to
 * 'base', which can have wrapped around, where their callers did.
 *
 * R's headers are kept out of this file. It has no use for them, and older
 * versions define short names such as 'length' as macros.
 */

#include "rws-zstd.h"

#include <stdlib.h>
#include <string.h>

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
 * The lowest of Zstandard's regular levels is the default. Offering one was looked at in December 2026
 * and decided against, going by builds at levels -5, 3, 6, 9 and 19 that
 * were timed against this one.
 *
 * The filters of rws-filter.c leave little for the longer search of a
 * higher level to find in numeric data, which then takes its time for
 * almost nothing. Vectors of doubles and integers took 2 to 6 times as
 * long to write at levels 6 and 9 and came out between 0.4% smaller and
 * 0.9% larger, and 40 to 190 times as long at level 19 for 2% at most.
 *
 * What is not filtered is another matter: strings, code and raw bytes.
 * Text and code came out 12 to 20% smaller at level 6, in 1.4 to 4 times
 * the time, and 19 to 31% smaller at level 19, in 23 to 80 times. That was
 * not thought worth an option that has most data written several times
 * slower for nothing. A level below 1 was no better a bargain: 0.6 to 1
 * times the time, for output up to half again as large. Reading took as
 * long at every level.
 *
 * An option can still be added: it needs no change to the format or to a
 * reader. One that only applies to the blocks that are not filtered keeps
 * all that text and code gain, and costs numeric data nothing. It gives
 * up most of the 4% at level 6, or 9% at level 19, that data frames of
 * measurements came out smaller by, which was found in their numbers.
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

size_t rws_zstd_text(rws_zstd_encoder* encoder, const void* source, size_t n, void* dest, size_t capacity)
{
  size_t size = ZSTD_compressCCtx((ZSTD_CCtx*) encoder, dest, capacity, source, n, 6);
  return ZSTD_isError(size) ? 0 : size;
}

/* What a frame of one raw block has ahead of the bytes that it holds: the
   magic number, a byte that says what follows, the size of the content in
   two bytes, and the header of the block in three. */
#define RWS_ZSTD_RAW_FRAME_HEADER_SIZE 10

/*
 * The frame is written here, byte by byte, and not by Zstandard, which
 * has no way of being told to leave bytes alone. That it is the frame
 * Zstandard writes is tested, so that an update of the bundled sources
 * which lays such a frame out differently shows.
 *
 * The sizes are the ones that a frame header gives in two bytes, which it
 * does as the size less 256.
 */
size_t rws_zstd_raw_frame(const void* source, size_t n, void* dest, size_t capacity)
{
  if (n < RWS_ZSTD_RAW_FRAME_MIN_SIZE || n > RWS_ZSTD_RAW_FRAME_MAX_SIZE)
    return 0;

  if (capacity < RWS_ZSTD_RAW_FRAME_HEADER_SIZE + n)
    return 0;

  unsigned char* frame = dest;
  size_t at = 0;
  frame[at++] = 0x28;
  frame[at++] = 0xb5;
  frame[at++] = 0x2f;
  frame[at++] = 0xfd;

  /* one segment, with the size of its content in two bytes */
  size_t content = n - RWS_ZSTD_RAW_FRAME_MIN_SIZE;
  frame[at++] = 0x60;
  frame[at++] = (unsigned char) (content & 0xff);
  frame[at++] = (unsigned char) (content >> 8);

  /* the last block, of the kind that is not compressed, and its size */
  size_t block = n << 3 | 1;
  frame[at++] = (unsigned char) (block & 0xff);
  frame[at++] = (unsigned char) (block >> 8 & 0xff);
  frame[at++] = (unsigned char) (block >> 16);

  memcpy(frame + at, source, n);
  return at + n;
}

/*
 * Whether one of the frames of 'source' adds nothing to the output: one of
 * the kind that a decoder skips, which holds anything, of any size, or one
 * with no data. A stream with such a frame would read as the stream without
 * it. The library writes neither. Frames with data can be several: a
 * block's planes each have their own. What else is wrong with them is the
 * decoder's to find.
 */
static bool has_empty_frame(const void* source, size_t size)
{
  const unsigned char* at = source;
  while (size > 0) {
    /* Zero for a skippable frame too. A frame need not give the size of its
       data, but the library's all do, and one that does not could be empty. */
    unsigned long long content = ZSTD_getFrameContentSize(at, size);
    if (content == 0 || content == ZSTD_CONTENTSIZE_UNKNOWN)
      return true;

    size_t frame = ZSTD_findFrameCompressedSize(at, size);
    if (ZSTD_isError(frame) || frame == 0 || frame > size)
      return false;

    at += frame;
    size -= frame;
  }
  return false;
}

bool rws_zstd_decompress(rws_zstd_decoder* decoder, const void* source, size_t source_size, void* dest, size_t n)
{
  /* an error is a size that no output has */
  return !has_empty_frame(source, source_size) &&
         ZSTD_decompressDCtx((ZSTD_DCtx*) decoder, dest, n, source, source_size) == n;
}

/* The public decoder accepts either a trained dictionary or raw bytes.
   Skip prefixes beginning with dictionary magic so it always interprets
   the bytes in the same way as the encoder. */
static bool raw_prefix(const void* bytes, size_t n)
{
  return n >= 4 && memcmp(bytes, "\x37\xa4\x30\xec", 4) != 0;
}

size_t rws_zstd_prefix(
  rws_zstd_encoder* encoder,
  const void* source,
  size_t n,
  const void* prefix,
  size_t length,
  void* dest,
  size_t capacity
)
{
  if (!raw_prefix(prefix, length))
    return 0;
  /* A larger window alone cannot keep the earliest matches from
     falling out of the level 6 hash table. Give a long prefix one
     more hash bit, and room for both the prefix and the block. */
  ZSTD_CCtx* ctx = (ZSTD_CCtx*) encoder;
  if (ZSTD_isError(ZSTD_CCtx_reset(ctx, ZSTD_reset_session_and_parameters)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_compressionLevel, 6)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_windowLog, 22)) ||
      (length > 1048576 && ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_hashLog, 20))) ||
      ZSTD_isError(ZSTD_CCtx_refPrefix(ctx, prefix, length)))
    return 0;

  size_t size = ZSTD_compress2(ctx, dest, capacity, source, n);
  return ZSTD_isError(size) ? 0 : size;
}

struct rws_zstd_matcher {
  ZSTD_CCtx* ctx;
  bool started;
  bool wide;    /* its tables have room for a long prefix */
  size_t moved; /* how far the text has since it started */
  size_t starts;
};

rws_zstd_matcher* rws_zstd_matcher_create(void)
{
  return calloc(1, sizeof(rws_zstd_matcher));
}

void rws_zstd_matcher_free(rws_zstd_matcher* matcher)
{
  if (matcher != NULL)
    ZSTD_freeCCtx(matcher->ctx);
  free(matcher);
}

size_t rws_zstd_matcher_starts(const rws_zstd_matcher* matcher)
{
  return matcher == NULL ? 0 : matcher->starts;
}

/* Positions are 32 bits wide. Zstandard can renumber them in the middle of
   a frame, but only does so after gigabytes. Start over well before that,
   which indexes the prefix once more. */
#ifndef RWS_MATCHER_MAX_POSITION
# define RWS_MATCHER_MAX_POSITION ((size_t) 1 << 30)
#endif

void rws_zstd_matcher_move(rws_zstd_matcher* matcher, size_t distance)
{
  if (matcher == NULL || !matcher->started)
    return;

  /* Count here and not where a block is matched: any amount of text can go
     by with no match tried on it. */
  matcher->moved += distance;
  if (matcher->moved > RWS_MATCHER_MAX_POSITION) {
    matcher->started = false;
    return;
  }

  /* The tables hold positions relative to 'base', which is not in the
     buffer. 'nextSrc' is set for each block, and there is no dictionary for
     'dictBase' to be that of. */
  ZSTD_window_t* window = &matcher->ctx->blockState.matchState.window;
  window->base = ZSTD_wrappedPtrSub(window->base, (ptrdiff_t) distance);
}

static bool start_matcher(rws_zstd_matcher* matcher, const uint8_t* bytes, size_t length, bool wide)
{
  /* a new context numbers positions from the start */
  ZSTD_freeCCtx(matcher->ctx);
  matcher->started = false;
  matcher->ctx = ZSTD_createCCtx();
  ZSTD_CCtx* ctx = matcher->ctx;

  /* Level 6 looks at eight places for each match, in tables that lose text
     from far back. Now that they are filled once, twice of each is worth
     its time: see tools/text-prefixes.md.

     The size is not that of a block, for which Zstandard would choose a
     window that does not reach past it. The stable buffers are for it not
     to allocate its own. */
  if (ctx == NULL ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_compressionLevel, 6)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_windowLog, 22)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_searchLog, 4)) ||
      (wide && ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_hashLog, 21))) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_stableInBuffer, 1)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_stableOutBuffer, 1)) ||
      ZSTD_isError(ZSTD_CCtx_init_compressStream2(ctx, ZSTD_e_end, (size_t) 1 << 22)) ||
      ctx->appliedParams.useRowMatchFinder != ZSTD_ps_enable)
    return false;

  ZSTD_MatchState_t* ms = &ctx->blockState.matchState;
  ZSTD_window_update(&ms->window, bytes, length, 0);
  ms->nextToUpdate = ms->window.dictLimit;
  matcher->started = true;
  matcher->wide = wide;
  matcher->moved = 0;
  matcher->starts++;
  return true;
}

/*
 * What rws_zstd_prefix() does in one call, by the steps that Zstandard takes
 * in it, but for a deeper search in tables that are those the last block left.
 * Loading the prefix into empty ones took most of the time: a block of
 * 256 KiB came with 2 MiB to load.
 */
size_t rws_zstd_match(
  rws_zstd_matcher* matcher,
  const uint8_t* bytes,
  size_t length,
  size_t n,
  void* dest,
  size_t capacity
)
{
  if (!raw_prefix(bytes, length))
    return 0;

  bool wide = length > 1048576;
  if ((!matcher->started || (wide && !matcher->wide)) &&
      !start_matcher(matcher, bytes, length, wide || matcher->wide))
    return 0;

  /* Take in blocks that were passed over since the last call. */
  ZSTD_CCtx* ctx = matcher->ctx;
  ZSTD_MatchState_t* ms = &ctx->blockState.matchState;
  const BYTE* block = bytes + length;
  ms->window.nextSrc = block;

  /* A reader has no more than the prefix. Nothing before it can match,
     though the tables still name it. */
  U32 lowest = (U32) (bytes - ms->window.base);
  ms->window.lowLimit = lowest;
  ms->window.dictLimit = lowest;
  if (ms->nextToUpdate < lowest)
    ms->nextToUpdate = lowest;
  ZSTD_row_update(ms, block);

  /* The frame starts as any other does. */
  ZSTD_reset_compressedBlockState(ctx->blockState.prevCBlock);
  ctx->stage = ZSTDcs_init;
  ctx->isFirstBlock = 1;
  ctx->pledgedSrcSizePlusOne = n + 1;
  ctx->consumedSrcSize = 0;
  ctx->producedCSize = 0;
  size_t size = ZSTD_compressEnd_public(ctx, dest, capacity, block, n);
  return ZSTD_isError(size) ? 0 : size;
}

bool rws_zstd_unprefix(
  rws_zstd_decoder* decoder,
  const void* source,
  size_t size,
  const void* prefix,
  size_t length,
  void* dest,
  size_t n
)
{
  return raw_prefix(prefix, length) && !has_empty_frame(source, size) &&
         ZSTD_decompress_usingDict((ZSTD_DCtx*) decoder, dest, n, source, size, prefix, length) == n;
}

/*
 * XXH3 was tried in place of XXH64 in December 2026 and was slower here.
 * Files have to be hashed in pieces, as they are written and read, and
 * XXH3's streaming functions took 0.87 to 0.91 ms per 16 MB on an M4 Pro,
 * against 0.66 ms for XXH64, though one call over all of it took 0.34 ms.
 * Whether its streaming loop comes out fast depends on what the compiler
 * inlines, even with xxHash 0.8.4 and with __attribute__((flatten)).
 */
rws_hash* rws_hash_create(void)
{
  XXH64_state_t* state = XXH64_createState();
  if (state != NULL)
    XXH64_reset(state, 0);

  return (rws_hash*) state;
}

void rws_hash_free(rws_hash* hash)
{
  XXH64_freeState((XXH64_state_t*) hash);
}

void rws_hash_update(rws_hash* hash, const void* data, size_t n)
{
  XXH64_update((XXH64_state_t*) hash, data, n);
}

void rws_hash_copy(rws_hash* to, const rws_hash* from)
{
  XXH64_copyState((XXH64_state_t*) to, (const XXH64_state_t*) from);
}

uint64_t rws_hash_digest(const rws_hash* hash)
{
  return XXH64_digest((const XXH64_state_t*) hash);
}

uint64_t rws_hash_stream(const void* data, size_t size, size_t header_size)
{
  XXH64_state_t state;
  XXH64_reset(&state, 0);
  XXH64_update(&state, (const char*) data + header_size, size - header_size);
  XXH64_update(&state, data, header_size);
  return XXH64_digest(&state);
}

uint64_t rws_hash_bytes(const void* data, size_t n)
{
  return XXH64(data, n, 0);
}
