/*
 * What is done to the elements of a block before it is compressed, so that
 * there is less to compress or more for Zstandard to find. Elements are
 * read and written with memcpy(), because a block is not always decoded to
 * an address that is aligned for them.
 */

#include <math.h>

#include "rws-internal.h"

/*
 * Store an element at an address that need not be aligned for it. memcpy()
 * is the portable way, but where it is a macro for a copy that checks the
 * size of what it writes to, it is still a call when a compiler decides
 * whether the loop around it can become vector code, and so the loop
 * cannot.
 */
#if defined(__GNUC__) || defined(__clang__)
# define RWS_STORE(dest, value) __builtin_memcpy((dest), &(value), sizeof(value))
#else
# define RWS_STORE(dest, value) memcpy((dest), &(value), sizeof(value))
#endif

/* ---- shuffling ---- */

/*
 * Shuffling stores the first byte of every element, then the second byte of
 * every element, and so on. Bytes that vary together, such as the high bytes
 * of small integers or the exponents of doubles, end up side by side, where
 * Zstandard, which looks for runs of bytes that repeat and for bytes that
 * occur more often than others, can make something of them.
 *
 * Sixteen elements at a time are moved with vector instructions, on the
 * platforms where every processor has them, so that nothing has to be
 * detected at run time. They are spelled out because gcc at -O2 leaves
 * most or all of the loops in rws_shuffle() and rws_unshuffle() as they
 * are written, several times slower: it would have to check at run time
 * that the stores do not overlap, which it does not do at that level.
 *
 * Each of the functions below does as many whole groups of sixteen
 * elements as there are, and returns the number of elements it has done.
 */

#if defined(__aarch64__)

# include <arm_neon.h>

static size_t shuffle4_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    uint8x16x4_t bytes = vld4q_u8(source + 4 * i);

    vst1q_u8(dest + i, bytes.val[0]);
    vst1q_u8(dest + count + i, bytes.val[1]);
    vst1q_u8(dest + 2 * count + i, bytes.val[2]);
    vst1q_u8(dest + 3 * count + i, bytes.val[3]);
  }

  return i;
}

static size_t unshuffle4_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    uint8x16x4_t bytes;
    bytes.val[0] = vld1q_u8(source + i);
    bytes.val[1] = vld1q_u8(source + count + i);
    bytes.val[2] = vld1q_u8(source + 2 * count + i);
    bytes.val[3] = vld1q_u8(source + 3 * count + i);

    vst4q_u8(dest + 4 * i, bytes);
  }

  return i;
}

/*
 * There is no instruction that takes every eighth byte. Taking every
 * fourth leaves bytes k and k + 4 of eight elements alternating in one
 * vector, and two such vectors are then taken apart together.
 */
static size_t shuffle8_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    uint8x16x4_t first = vld4q_u8(source + 8 * i);
    uint8x16x4_t second = vld4q_u8(source + 8 * i + 64);

    vst1q_u8(dest + i, vuzp1q_u8(first.val[0], second.val[0]));
    vst1q_u8(dest + count + i, vuzp1q_u8(first.val[1], second.val[1]));
    vst1q_u8(dest + 2 * count + i, vuzp1q_u8(first.val[2], second.val[2]));
    vst1q_u8(dest + 3 * count + i, vuzp1q_u8(first.val[3], second.val[3]));
    vst1q_u8(dest + 4 * count + i, vuzp2q_u8(first.val[0], second.val[0]));
    vst1q_u8(dest + 5 * count + i, vuzp2q_u8(first.val[1], second.val[1]));
    vst1q_u8(dest + 6 * count + i, vuzp2q_u8(first.val[2], second.val[2]));
    vst1q_u8(dest + 7 * count + i, vuzp2q_u8(first.val[3], second.val[3]));
  }

  return i;
}

static size_t unshuffle8_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    uint8x16_t byte0 = vld1q_u8(source + i);
    uint8x16_t byte1 = vld1q_u8(source + count + i);
    uint8x16_t byte2 = vld1q_u8(source + 2 * count + i);
    uint8x16_t byte3 = vld1q_u8(source + 3 * count + i);
    uint8x16_t byte4 = vld1q_u8(source + 4 * count + i);
    uint8x16_t byte5 = vld1q_u8(source + 5 * count + i);
    uint8x16_t byte6 = vld1q_u8(source + 6 * count + i);
    uint8x16_t byte7 = vld1q_u8(source + 7 * count + i);

    uint8x16x4_t first;
    first.val[0] = vzip1q_u8(byte0, byte4);
    first.val[1] = vzip1q_u8(byte1, byte5);
    first.val[2] = vzip1q_u8(byte2, byte6);
    first.val[3] = vzip1q_u8(byte3, byte7);

    uint8x16x4_t second;
    second.val[0] = vzip2q_u8(byte0, byte4);
    second.val[1] = vzip2q_u8(byte1, byte5);
    second.val[2] = vzip2q_u8(byte2, byte6);
    second.val[3] = vzip2q_u8(byte3, byte7);

    vst4q_u8(dest + 8 * i, first);
    vst4q_u8(dest + 8 * i + 64, second);
  }

  return i;
}

#elif defined(__x86_64__)

# include <emmintrin.h>

/*
 * SSE2 has one way to rearrange bytes across vectors, which is to
 * interleave those of two. Doing that to the two halves of a run of
 * vectors is a riffle of the bytes in them, as of a pack of cards, and
 * everything here is some number of riffles.
 *
 * A riffle doubles the number of streams that are interleaved, so two
 * riffles turn four streams of bytes into 4-byte elements, and three turn
 * eight streams into 8-byte elements. There is no riffle backwards for the
 * other direction, but 2^m bytes are back where they started after m
 * riffles, so the rest of the m undo the two or the three: that is four
 * riffles for the 2^6 bytes of sixteen 4-byte elements, and four for the
 * 2^7 bytes of sixteen 8-byte ones.
 *
 * The vectors are loaded and stored with a statement each. Where a loop
 * does that, gcc keeps the array in memory, at less than half the speed.
 */
static inline void riffle4(__m128i v[4])
{
  __m128i v0 = _mm_unpacklo_epi8(v[0], v[2]);
  __m128i v1 = _mm_unpackhi_epi8(v[0], v[2]);
  __m128i v2 = _mm_unpacklo_epi8(v[1], v[3]);
  __m128i v3 = _mm_unpackhi_epi8(v[1], v[3]);

  v[0] = v0;
  v[1] = v1;
  v[2] = v2;
  v[3] = v3;
}

static inline void riffle8(__m128i v[8])
{
  __m128i v0 = _mm_unpacklo_epi8(v[0], v[4]);
  __m128i v1 = _mm_unpackhi_epi8(v[0], v[4]);
  __m128i v2 = _mm_unpacklo_epi8(v[1], v[5]);
  __m128i v3 = _mm_unpackhi_epi8(v[1], v[5]);
  __m128i v4 = _mm_unpacklo_epi8(v[2], v[6]);
  __m128i v5 = _mm_unpackhi_epi8(v[2], v[6]);
  __m128i v6 = _mm_unpacklo_epi8(v[3], v[7]);
  __m128i v7 = _mm_unpackhi_epi8(v[3], v[7]);

  v[0] = v0;
  v[1] = v1;
  v[2] = v2;
  v[3] = v3;
  v[4] = v4;
  v[5] = v5;
  v[6] = v6;
  v[7] = v7;
}

static inline __m128i load(const uint8_t* from)
{
  return _mm_loadu_si128((const __m128i*) from);
}

static inline void store(uint8_t* to, __m128i bytes)
{
  _mm_storeu_si128((__m128i*) to, bytes);
}

static size_t shuffle4_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    __m128i v[4];
    v[0] = load(source + 4 * i);
    v[1] = load(source + 4 * i + 16);
    v[2] = load(source + 4 * i + 32);
    v[3] = load(source + 4 * i + 48);

    riffle4(v);
    riffle4(v);
    riffle4(v);
    riffle4(v);

    store(dest + i, v[0]);
    store(dest + count + i, v[1]);
    store(dest + 2 * count + i, v[2]);
    store(dest + 3 * count + i, v[3]);
  }

  return i;
}

static size_t unshuffle4_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    __m128i v[4];
    v[0] = load(source + i);
    v[1] = load(source + count + i);
    v[2] = load(source + 2 * count + i);
    v[3] = load(source + 3 * count + i);

    riffle4(v);
    riffle4(v);

    store(dest + 4 * i, v[0]);
    store(dest + 4 * i + 16, v[1]);
    store(dest + 4 * i + 32, v[2]);
    store(dest + 4 * i + 48, v[3]);
  }

  return i;
}

static size_t shuffle8_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    __m128i v[8];
    v[0] = load(source + 8 * i);
    v[1] = load(source + 8 * i + 16);
    v[2] = load(source + 8 * i + 32);
    v[3] = load(source + 8 * i + 48);
    v[4] = load(source + 8 * i + 64);
    v[5] = load(source + 8 * i + 80);
    v[6] = load(source + 8 * i + 96);
    v[7] = load(source + 8 * i + 112);

    riffle8(v);
    riffle8(v);
    riffle8(v);
    riffle8(v);

    store(dest + i, v[0]);
    store(dest + count + i, v[1]);
    store(dest + 2 * count + i, v[2]);
    store(dest + 3 * count + i, v[3]);
    store(dest + 4 * count + i, v[4]);
    store(dest + 5 * count + i, v[5]);
    store(dest + 6 * count + i, v[6]);
    store(dest + 7 * count + i, v[7]);
  }

  return i;
}

static size_t unshuffle8_groups(const uint8_t* restrict source, uint8_t* restrict dest, size_t count)
{
  size_t i = 0;
  for (; i + 16 <= count; i += 16) {
    __m128i v[8];
    v[0] = load(source + i);
    v[1] = load(source + count + i);
    v[2] = load(source + 2 * count + i);
    v[3] = load(source + 3 * count + i);
    v[4] = load(source + 4 * count + i);
    v[5] = load(source + 5 * count + i);
    v[6] = load(source + 6 * count + i);
    v[7] = load(source + 7 * count + i);

    riffle8(v);
    riffle8(v);
    riffle8(v);

    store(dest + 8 * i, v[0]);
    store(dest + 8 * i + 16, v[1]);
    store(dest + 8 * i + 32, v[2]);
    store(dest + 8 * i + 48, v[3]);
    store(dest + 8 * i + 64, v[4]);
    store(dest + 8 * i + 80, v[5]);
    store(dest + 8 * i + 96, v[6]);
    store(dest + 8 * i + 112, v[7]);
  }

  return i;
}
#else

/* Elsewhere the loops do everything, as they do the elements left over. */
# define shuffle4_groups(source, dest, count) ((size_t) 0)
# define unshuffle4_groups(source, dest, count) ((size_t) 0)
# define shuffle8_groups(source, dest, count) ((size_t) 0)
# define unshuffle8_groups(source, dest, count) ((size_t) 0)

#endif

/*
 * The loops are written one statement per byte so that the compilers that
 * can turn them into vector code do; a loop over the bytes of an element
 * is several times slower.
 */
void rws_shuffle(const uint8_t* restrict source, uint8_t* restrict dest, size_t n, unsigned width)
{
  /* The second loop takes any other width to be 8. */
  if (!rws_is_element_width(width))
    rws_error("rws: internal error: cannot shuffle elements of %u bytes", width);

  size_t count = n / width;

  if (width == 4) {
    for (size_t i = shuffle4_groups(source, dest, count); i < count; i++) {
      dest[i] = source[4 * i];
      dest[count + i] = source[4 * i + 1];
      dest[2 * count + i] = source[4 * i + 2];
      dest[3 * count + i] = source[4 * i + 3];
    }
  } else {
    for (size_t i = shuffle8_groups(source, dest, count); i < count; i++) {
      dest[i] = source[8 * i];
      dest[count + i] = source[8 * i + 1];
      dest[2 * count + i] = source[8 * i + 2];
      dest[3 * count + i] = source[8 * i + 3];
      dest[4 * count + i] = source[8 * i + 4];
      dest[5 * count + i] = source[8 * i + 5];
      dest[6 * count + i] = source[8 * i + 6];
      dest[7 * count + i] = source[8 * i + 7];
    }
  }
}

void rws_unshuffle(const uint8_t* restrict source, uint8_t* restrict dest, size_t n, unsigned width)
{
  /* The second loop takes any other width to be 8. */
  if (!rws_is_element_width(width))
    rws_error("rws: internal error: cannot unshuffle elements of %u bytes", width);

  size_t count = n / width;

  if (width == 4) {
    for (size_t i = unshuffle4_groups(source, dest, count); i < count; i++) {
      dest[4 * i] = source[i];
      dest[4 * i + 1] = source[count + i];
      dest[4 * i + 2] = source[2 * count + i];
      dest[4 * i + 3] = source[3 * count + i];
    }
  } else {
    for (size_t i = unshuffle8_groups(source, dest, count); i < count; i++) {
      dest[8 * i] = source[i];
      dest[8 * i + 1] = source[count + i];
      dest[8 * i + 2] = source[2 * count + i];
      dest[8 * i + 3] = source[3 * count + i];
      dest[8 * i + 4] = source[4 * count + i];
      dest[8 * i + 5] = source[5 * count + i];
      dest[8 * i + 6] = source[6 * count + i];
      dest[8 * i + 7] = source[7 * count + i];
    }
  }
}

/* ---- packing: codes ---- */

/*
 * Packing turns each element into a code, a whole number of at most 32
 * bits, and stores the codes one after another in as few bits as the
 * largest takes. A regular element's code is its distance from 'base'. The
 * few elements that have no such distance get the highest codes instead:
 * special element j has the code 'mask - j', where 'mask' is the largest
 * code the bits can hold.
 */

static unsigned bits_for(uint64_t value)
{
  unsigned bits = 0;
  for (; value != 0; value >>= 1)
    bits++;

  return bits;
}

static uint32_t code_mask(unsigned bits)
{
  return bits >= 32 ? UINT32_MAX : ((uint32_t) 1 << bits) - 1;
}

/*
 * Choose the bits for a block whose regular elements, if it has any, have
 * codes up to 'range'. Returns false if the codes do not fit in 32 bits.
 */
static bool set_bits(rws_packing* packing, bool any_regular, uint64_t range)
{
  uint64_t highest = packing->n_special == 0 ? 0 : packing->n_special - 1;
  if (any_regular)
    highest = range + packing->n_special;
  if (highest > UINT32_MAX) {
    packing->failure = RWS_STAT_pack_width;
    return false;
  }

  packing->bits = bits_for(highest);
  return true;
}

size_t rws_packed_size(size_t count, unsigned bits)
{
  return (count * bits + 7) / 8;
}

static void pack_bits(const uint32_t* codes, size_t count, unsigned bits, uint8_t* dest)
{
  uint64_t pending = 0;
  unsigned filled = 0;

  for (size_t i = 0; i < count; i++) {
    pending |= (uint64_t) codes[i] << filled;
    filled += bits;
    if (filled >= 32) {
      uint32_t word = (uint32_t) pending;
      memcpy(dest, &word, sizeof(word));
      dest += sizeof(word);
      pending >>= 32;
      filled -= 32;
    }
  }

  for (; filled > 0; filled = filled > 8 ? filled - 8 : 0) {
    *dest++ = (uint8_t) pending;
    pending >>= 8;
  }
}

/* Eight codes of b bits take b bytes, so each group starts on a byte
   and can be packed independently. Join pairs, then put the pairs in
   up to three consecutive words. The shifts depend only on the width.

   The last store of a group can extend into the next group. Leave two
   groups for pack_bits(), which writes exactly the remaining bytes.
   At 3 to 7 bits the overhang is at most 5 bytes and two groups hold
   at least 6. At larger widths one group alone covers the overhang. */
static size_t pack_groups(const uint32_t* restrict codes, size_t count, unsigned bits, uint8_t* restrict dest)
{
  if (bits < 3 || bits == 16 || bits > 24 || count < 24)
    return 0;

  unsigned pair = 2 * bits;
  size_t i = 0;
  for (; i <= count - 24; i += 8, dest += bits) {
    RWS_BOUND((count - i) * bits <= 8 * RWS_ROOM(dest));
    RWS_BOUND(3 * bits <= RWS_ROOM(dest));
    uint64_t a = codes[i]     | (uint64_t) codes[i + 1] << bits;
    uint64_t b = codes[i + 2] | (uint64_t) codes[i + 3] << bits;
    uint64_t c = codes[i + 4] | (uint64_t) codes[i + 5] << bits;
    uint64_t d = codes[i + 6] | (uint64_t) codes[i + 7] << bits;

    uint64_t low = a | b << pair;
    if (bits <= 15) {
      uint64_t rest = c | d << pair;
      low |= rest << (2 * pair);
      RWS_STORE(dest, low);
      if (bits > 8) {
        uint64_t high = rest >> (64 - 2 * pair);
        RWS_STORE(dest + 8, high);
      }
    } else {
      /* The second pair spans the first two words. Either the third
         or the fourth pair spans the next two. */
      uint64_t middle = (b >> (64 - pair)) | (c << (2 * pair - 64));
      uint64_t high;
      if (3 * pair < 128) {
        middle |= d << (3 * pair - 64);
        high = d >> (128 - 3 * pair);
      } else {
        high = (c >> (128 - 2 * pair)) | (d << (3 * pair - 128));
      }
      RWS_STORE(dest, low);
      RWS_STORE(dest + 8, middle);
      RWS_STORE(dest + 16, high);
    }
  }
  return i;
}

#if defined(__aarch64__)

/* A code of at most 25 bits fits in the four bytes starting at its
   first byte, even when it starts seven bits into that byte. Gather
   those bytes into a lane for each code, shift and mask. After eight
   codes the same byte indices and shifts apply again. */
static size_t unpack_groups(const uint8_t* restrict source, size_t count, unsigned bits, uint32_t* restrict codes)
{
  if (bits < 3 || bits > 25 || count < 256)
    return 0;

  uint8_t indices[32];
  int32_t shifts[8];
  for (unsigned i = 0; i < 8; i++) {
    for (unsigned j = 0; j < 4; j++)
      indices[4 * i + j] = (uint8_t) (i * bits / 8 + j);
    shifts[i] = -(int32_t) (i * bits % 8);
  }

  uint8x16_t first = vld1q_u8(indices);
  uint8x16_t second = vld1q_u8(indices + 16);
  int32x4_t left = vld1q_s32(shifts);
  int32x4_t right = vld1q_s32(shifts + 4);
  uint32x4_t mask = vdupq_n_u32(code_mask(bits));

  /* Only load whole vectors within the input. A lookup past the end
     of the table gives zero for bytes the mask discards anyway. */
  size_t available = rws_packed_size(count, bits);
  size_t i = 0;
  if (bits <= 16) {
    for (; available >= 16; available -= bits, source += bits, i += 8) {
      uint8x16_t table = vld1q_u8(source);
      uint32x4_t a = vreinterpretq_u32_u8(vqtbl1q_u8(table, first));
      uint32x4_t b = vreinterpretq_u32_u8(vqtbl1q_u8(table, second));
      vst1q_u32(codes + i, vandq_u32(vshlq_u32(a, left), mask));
      vst1q_u32(codes + i + 4, vandq_u32(vshlq_u32(b, right), mask));
    }
  } else {
    for (; available >= 32; available -= bits, source += bits, i += 8) {
      uint8x16x2_t table;
      table.val[0] = vld1q_u8(source);
      table.val[1] = vld1q_u8(source + 16);
      uint32x4_t a = vreinterpretq_u32_u8(vqtbl2q_u8(table, first));
      uint32x4_t b = vreinterpretq_u32_u8(vqtbl2q_u8(table, second));
      vst1q_u32(codes + i, vandq_u32(vshlq_u32(a, left), mask));
      vst1q_u32(codes + i + 4, vandq_u32(vshlq_u32(b, right), mask));
    }
  }
  return i;
}

#endif

/*
 * At 1, 2 and 4 bits a whole number of codes fills a byte, and at 8, 16 and
 * 32 bits a code fills a whole number of bytes. Logical values, factors
 * with a few levels and integers from a small range are often packed at
 * one of those widths, and there no code has to be put across bytes or
 * found across them, which is all that the loops for any width are busy
 * with. A loop that only moves bytes is also one that a compiler can turn
 * into vector code.
 *
 * pack_bytes() and unpack_bytes() do the bytes that are filled at such a
 * width, and try groups of eight codes at other widths. Both return the
 * number of codes they handled.
 * The codes left over start at a byte, and go through pack_bits() and
 * unpack_bits() from there.
 */
static size_t pack_bytes(const uint32_t* restrict codes, size_t count, unsigned bits, uint8_t* restrict dest)
{
  size_t bytes;

  switch (bits) {
  case 1:
    bytes = count / 8;
    for (size_t i = 0; i < bytes; i++) {
      dest[i] = (uint8_t) (
        codes[8 * i] |
        codes[8 * i + 1] << 1 |
        codes[8 * i + 2] << 2 |
        codes[8 * i + 3] << 3 |
        codes[8 * i + 4] << 4 |
        codes[8 * i + 5] << 5 |
        codes[8 * i + 6] << 6 |
        codes[8 * i + 7] << 7
      );
    }
    return 8 * bytes;

  case 2:
    bytes = count / 4;
    for (size_t i = 0; i < bytes; i++) {
      dest[i] = (uint8_t) (
        codes[4 * i] |
        codes[4 * i + 1] << 2 |
        codes[4 * i + 2] << 4 |
        codes[4 * i + 3] << 6
      );
    }
    return 4 * bytes;

  case 4:
    bytes = count / 2;
    for (size_t i = 0; i < bytes; i++)
      dest[i] = (uint8_t) (codes[2 * i] | codes[2 * i + 1] << 4);
    return 2 * bytes;

  case 8:
    for (size_t i = 0; i < count; i++)
      dest[i] = (uint8_t) codes[i];
    return count;

  case 16:
    for (size_t i = 0; i < count; i++) {
      uint16_t code = (uint16_t) codes[i];
      RWS_STORE(dest + 2 * i, code);
    }
    return count;

  case 32:
    memcpy(dest, codes, count * sizeof(uint32_t));
    return count;

  default:
    return pack_groups(codes, count, bits, dest);
  }
}

static size_t unpack_bytes(const uint8_t* restrict source, size_t count, unsigned bits, uint32_t* restrict codes)
{
  size_t bytes;

  switch (bits) {
  case 1:
    bytes = count / 8;
    for (size_t i = 0; i < bytes; i++) {
      uint32_t byte = source[i];
      codes[8 * i] = byte & 1;
      codes[8 * i + 1] = (byte >> 1) & 1;
      codes[8 * i + 2] = (byte >> 2) & 1;
      codes[8 * i + 3] = (byte >> 3) & 1;
      codes[8 * i + 4] = (byte >> 4) & 1;
      codes[8 * i + 5] = (byte >> 5) & 1;
      codes[8 * i + 6] = (byte >> 6) & 1;
      codes[8 * i + 7] = byte >> 7;
    }
    return 8 * bytes;

  case 2:
    bytes = count / 4;
    for (size_t i = 0; i < bytes; i++) {
      uint32_t byte = source[i];
      codes[4 * i] = byte & 3;
      codes[4 * i + 1] = (byte >> 2) & 3;
      codes[4 * i + 2] = (byte >> 4) & 3;
      codes[4 * i + 3] = byte >> 6;
    }
    return 4 * bytes;

  case 4:
    bytes = count / 2;
    for (size_t i = 0; i < bytes; i++) {
      uint32_t byte = source[i];
      codes[2 * i] = byte & 15;
      codes[2 * i + 1] = byte >> 4;
    }
    return 2 * bytes;

  case 8:
    for (size_t i = 0; i < count; i++)
      codes[i] = source[i];
    return count;

  case 16:
    for (size_t i = 0; i < count; i++) {
      uint16_t code;
      memcpy(&code, source + 2 * i, sizeof(code));
      codes[i] = code;
    }
    return count;

  case 32:
    memcpy(codes, source, count * sizeof(uint32_t));
    return count;

  default:
#if defined(__aarch64__)
    return unpack_groups(source, count, bits, codes);
#else
    return 0;
#endif
  }
}

/* unpack_bits() reads a word from the byte that the last code starts in */
typedef char rws_pack_slack_holds_a_word[RWS_PACK_SLACK >= sizeof(uint64_t) - 1 ? 1 : -1];

/*
 * Reads up to RWS_PACK_SLACK bytes past the packed codes, and ignores them.
 *
 * Each code is found from its position alone, in the eight bytes from the
 * one that its first bit is in: a code is at most 32 bits and starts at
 * most 7 bits into them. Carrying the bits left over from one code to the
 * next would make each wait for the one before it.
 */
static void unpack_bits(const uint8_t* restrict source, size_t count, unsigned bits, uint32_t* restrict codes)
{
  uint64_t mask = code_mask(bits);

  for (size_t i = 0; i < count; i++) {
    size_t position = i * bits;
    uint64_t word;
    memcpy(&word, source + (position >> 3), sizeof(word));
    codes[i] = (uint32_t) ((word >> (position & 7)) & mask);
  }
}

/* The packed stream starts at a byte boundary even when a filter has
   written its own header or dictionary first. Only the remaining codes
   need the scalar loops. As for unpack_bits(), allow RWS_PACK_SLACK
   readable bytes after the stream. */
RWS_TAKES(codes, count) RWS_TAKES(dest, (count * bits + 7) / 8)
RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 4 && bits <= 32)
static void pack_codes(const uint32_t* codes, size_t count, unsigned bits, uint8_t* dest)
{
  if (bits == 0)
    return;

  size_t done = pack_bytes(codes, count, bits, dest);
  pack_bits(codes + done, count - done, bits, dest + rws_packed_size(done, bits));
}

RWS_TAKES(codes, count) RWS_TAKES(source, (count * bits + 7) / 8 + RWS_PACK_SLACK)
RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 4 && bits <= 32)
static void unpack_codes(const uint8_t* source, size_t count, unsigned bits, uint32_t* codes)
{
  if (bits == 0) {
    memset(codes, 0, count * sizeof(*codes));
    return;
  }

  size_t done = unpack_bytes(source, count, bits, codes);
  unpack_bits(source + rws_packed_size(done, bits), count - done, bits, codes + done);
}

/* ---- packing: integers and logical values ---- */

/* NA is the one special element, and is not written out with the block. */

static bool plan_integers(const uint8_t* data, size_t count, rws_packing* packing)
{
  const int32_t na = NA_INTEGER;
  int32_t min = INT32_MAX;
  int32_t max = INT32_MIN;
  bool has_na = false;

  for (size_t i = 0; i < count; i++) {
    int32_t value;
    memcpy(&value, data + 4 * i, sizeof(value));

    /* NA is the smallest integer, so it never raises the maximum */
    int32_t low = value == na ? INT32_MAX : value;
    has_na |= value == na;
    min = low < min ? low : min;
    max = value > max ? value : max;
  }

  bool any_regular = max != na;
  packing->base = any_regular ? min : 0;
  packing->exponent = 0;
  packing->n_special = has_na ? 1 : 0;

  return set_bits(packing, any_regular, any_regular ? (uint64_t) ((int64_t) max - min) : 0);
}

static void integer_codes(const uint8_t* data, size_t count, const rws_packing* packing, uint32_t* codes)
{
  const int32_t na = NA_INTEGER;
  uint32_t base = (uint32_t) packing->base;
  uint32_t mask = code_mask(packing->bits);

  for (size_t i = 0; i < count; i++) {
    int32_t value;
    memcpy(&value, data + 4 * i, sizeof(value));
    codes[i] = value == na ? mask : (uint32_t) value - base;
  }
}

static void integers_from_codes(
  const uint32_t* restrict codes,
  size_t count,
  const rws_packing* packing,
  uint8_t* restrict dest
) {
  const int32_t na = NA_INTEGER;
  uint32_t base = (uint32_t) packing->base;
  uint32_t mask = code_mask(packing->bits);
  uint32_t n_special = packing->n_special;

  for (size_t i = 0; i < count; i++) {
    int32_t value = mask - codes[i] < n_special ? na : (int32_t) (base + codes[i]);
    RWS_STORE(dest + 4 * i, value);
  }
}

/* ---- packing: doubles ---- */

/*
 * A double is regular if it is a whole number divided by a power of ten, as
 * numbers that were entered or rounded to a few decimal places are, and as
 * counts, dates and times held in doubles are with a power of zero. It is
 * packed as that whole number, and read back by doing the division.
 *
 * Whatever else is in the block -- NA, NaN, infinities, negative zero, the
 * odd value with many digits -- is a special element, and its bits are
 * written out with the block. A block may have RWS_MAX_SPECIAL different
 * ones; with more it is not packed.
 */

static const double powers_of_ten[RWS_MAX_EXPONENT + 1] = {
  1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9
};

static inline int64_t nearest_whole(double scaled)
{
  /* To the nearest whole number. Adding a half to 'scaled' first would
     round the sum, which above 2^52 turns an odd number into an even
     one; the fraction of a number this size is exact. */
  int64_t rounded = (int64_t) scaled;
  double fraction = scaled - (double) rounded;
  rounded += (fraction >= 0.5) - (fraction <= -0.5);
  return rounded;
}

/*
 * Whether 'x' is exactly 'whole / 10^exponent' as a reader will compute it.
 * This is the only test of what gets packed: however 'whole' was arrived
 * at, a value that passes is read back bit for bit.
 *
 * It is 'inline' for gcc, which otherwise calls it from each of the two
 * loops that it is in.
 */
static inline bool as_decimal(double x, unsigned exponent, int64_t* whole)
{
  double scaled = x * powers_of_ten[exponent];
  if (!(fabs(scaled) <= RWS_WHOLE_LIMIT))
    return false; /* too large, infinite, or not a number */

  int64_t rounded = nearest_whole(scaled);

  /* whole numbers are the common case, and need no division */
  double back = exponent == 0 ? (double) rounded : (double) rounded / powers_of_ten[exponent];
  if (memcmp(&back, &x, sizeof(x)) != 0)
    return false;

  *whole = rounded;
  return true;
}

/* A reciprocal rounded once before multiplying is not the same as
   dividing the whole number by the power of ten. Repeat the operation
   that produced the input, including that first rounding. */
static double grid_value(double whole, unsigned scale)
{
  if (scale <= 2 * RWS_MAX_EXPONENT)
    return whole * (1.0 / powers_of_ten[scale - RWS_MAX_EXPONENT]);
  return whole / (double) (scale - RWS_GRID_OFFSET);
}

static bool on_grid(double x, unsigned scale, int64_t* whole)
{
  double factor = scale <= 2 * RWS_MAX_EXPONENT
    ? powers_of_ten[scale - RWS_MAX_EXPONENT]
    : (double) (scale - RWS_GRID_OFFSET);
  double scaled = x * factor;
  if (!(fabs(scaled) <= RWS_WHOLE_LIMIT))
    return false;
  *whole = (int64_t) nearest_whole(scaled);
  double back = grid_value((double) *whole, scale);
  return memcmp(&back, &x, sizeof(x)) == 0;
}

/* The index of the special element with these bits, or 'n_special'. */
static unsigned find_special(const rws_packing* packing, uint64_t bits)
{
  unsigned j = 0;
  while (j < packing->n_special && packing->special[j] != bits)
    j++;

  return j;
}

/* Try the coarser grids first. Sampling is only a hint: every value
   must subsequently match bit for bit or be written as an exception. */
static unsigned sample_grid(const uint8_t* data, size_t count)
{
  for (unsigned scale = RWS_MAX_EXPONENT + 1; scale <= RWS_MAX_GRID; scale++) {
    unsigned misses = 0;
    int64_t min = INT64_MAX, max = INT64_MIN;
    for (size_t i = 0; i < 32; i++) {
      double x;
      int64_t whole;
      memcpy(&x, data + 8 * (i * count / 32), 8);
      if (on_grid(x, scale, &whole)) {
        min = whole < min ? whole : min;
        max = whole > max ? whole : max;
      } else if (++misses > RWS_MAX_SPECIAL) {
        break;
      }
    }
    /* A finer multiplier can reproduce all the samples, yet need
       more than 32 bits where a simple quotient would fit. */
    if (misses <= RWS_MAX_SPECIAL && max - min <= UINT32_MAX)
      return scale;
  }
  return 0;
}

bool rws_plan_grid(
  rws_block_workspace* w,
  bool allow_patches,
  const uint8_t* data,
  size_t n,
  rws_packing* plan,
  bool* patch
)
{
  size_t count = n / 8;
  unsigned scale = sample_grid(data, count);
  if (!scale)
    return false;

  *plan = (rws_packing) { .exponent = (uint8_t) scale };
  int64_t min = INT64_MAX, max = INT64_MIN;
  unsigned exceptions = 0;
  bool patches = false;
  for (size_t i = 0; i < count; i++) {
    double x;
    memcpy(&x, data + 8 * i, 8);
    int64_t whole;
    if (on_grid(x, scale, &whole)) {
      min = whole < min ? whole : min;
      max = whole > max ? whole : max;
      w->wholes[i] = whole;
    } else {
      uint64_t bits;
      memcpy(&bits, data + 8 * i, 8);
      w->wholes[i] = 0;
      exceptions++;
      if (find_special(plan, bits) == plan->n_special) {
        if (plan->n_special < RWS_MAX_SPECIAL)
          plan->special[plan->n_special++] = bits;
        else
          patches = true;
      }
      if (patches && (!allow_patches || exceptions > RWS_PATCH_LIMIT))
        return false;
    }
  }

  if (min > max)
    return false;
  plan->base = min;
  if (patches)
    plan->n_special = 0;
  if (!set_bits(plan, true, (uint64_t) (max - min)))
    return false;

  *patch = patches;
  return true;
}

/* What a plan has made of the elements that it has looked at. */
typedef struct double_plan {
  unsigned exponent RWS_AT_MOST(RWS_MAX_EXPONENT);
  int64_t min; /* of the whole numbers, if there is 'any_regular' */
  int64_t max;
  bool any_regular;
} double_plan;

/*
 * Plan the elements from 'from' up to 'to' one after another, where those
 * before them are planned. This is the way that takes whatever an element
 * turns out to be: it finds the power of ten that an element needs, raises
 * the power of those before it, and sets special elements aside.
 */
RWS_TAKES(data, 8 * to) RWS_TAKES(wholes, to)
static bool plan_each(
  const uint8_t* data,
  size_t from,
  size_t to,
  rws_packing* packing,
  double_plan* plan,
  int64_t* wholes
) {
  unsigned max_exponent = rws_exact_division() ? RWS_MAX_EXPONENT : 0;

  /* The plan is worked on in variables of its own, which a compiler can
     keep in registers: it cannot tell that the whole numbers are not
     stored over a plan that it only has a pointer to. */
  unsigned exponent = plan->exponent;
  int64_t min = plan->min;
  int64_t max = plan->max;
  bool any_regular = plan->any_regular;

  for (size_t i = from; i < to; i++) {
    RWS_BOUND(exponent <= RWS_MAX_EXPONENT);
    double x;
    uint64_t bits;
    memcpy(&x, data + 8 * i, sizeof(x));
    memcpy(&bits, data + 8 * i, sizeof(bits));

    wholes[i] = 0;
    if (find_special(packing, bits) < packing->n_special)
      continue;

    int64_t whole = 0;
    unsigned needed = exponent;
    while (needed <= max_exponent && !as_decimal(x, needed, &whole))
      needed++;

    if (needed > max_exponent) {
      /* data with no pattern to it gets this far only RWS_MAX_SPECIAL
         times before the block is given up on */
      if (packing->n_special == RWS_MAX_SPECIAL) {
        packing->failure = RWS_STAT_pack_exceptions;
        return false;
      }

      packing->special[packing->n_special++] = bits;
      continue;
    }

    /* The elements seen so far are the same numbers over a higher power of
       ten. They need no second test: as long as the larger whole number is
       still exact, it is a division of the same two quantities, and so has
       the same result. */
    if (needed > exponent) {
      int64_t factor = (int64_t) powers_of_ten[needed - exponent];
      if (min < -(int64_t) RWS_WHOLE_LIMIT / factor || max > (int64_t) RWS_WHOLE_LIMIT / factor) {
        packing->failure = RWS_STAT_pack_precision;
        return false;
      }

      min *= factor;
      max *= factor;
      for (size_t k = 0; k < i; k++)
        wholes[k] *= factor;

      exponent = needed;
    }

    wholes[i] = whole;
    min = !any_regular || whole < min ? whole : min;
    max = !any_regular || whole > max ? whole : max;
    any_regular = true;
  }

  plan->exponent = exponent;
  plan->min = min;
  plan->max = max;
  plan->any_regular = any_regular;

  return true;
}

/* ---- packing: doubles, a run at a time ---- */

/*
 * plan_each() cannot start on an element before it is done with the one
 * before it, which may have raised the power of ten or been set aside as
 * special. But in a block that packs, nearly every element is a whole
 * number over the power that the plan has already come to, or is one of
 * the special elements already seen, most often NA. So the elements are
 * also taken a run at a time, and held against that power and those bits
 * alone: then nothing goes from one element to the next but the range of
 * the whole numbers, and vector code can do two elements at once.
 *
 * A run in which some element is neither is planned again by plan_each(),
 * which does what that element calls for. What a run finds of an element
 * is what plan_each() would have found, so a block is planned the same
 * whichever way its elements went.
 */

/* The elements that are planned one by one for the power of ten of the rest. */
#define RWS_PLAN_SAMPLE 32

/*
 * The elements of a run. One that fails is planned twice, so a run is
 * short, and still long enough that the vector code is not always
 * starting.
 */
#define RWS_PLAN_RUN 512

/*
 * The vector code takes whole numbers below 2^50. Where one of those over
 * the power of ten is an element, the element times the power is within a
 * quarter of it, each of the two having been rounded once. So the vector
 * code comes to the same whole number as as_decimal() does, though it
 * rounds a product that ends in a half to the even number, and not away
 * from zero: no whole number is near enough to such a product to pass.
 */
#define RWS_PAIR_LIMIT 1125899906842624.0

/*
 * What the elements of a run are held against, and what is found of them:
 * the range of the whole numbers, of which there are none for as long as
 * 'min' is above 'max', and whether every element so far 'fits', as a
 * whole number over the power of ten or as a known special element.
 *
 * Positive zero fills any unused slots. It is regular over any power
 * of ten, so accepting it never changes the plan.
 */
typedef struct run_plan {
  unsigned exponent RWS_AT_MOST(RWS_MAX_EXPONENT);
  uint64_t special[RWS_MAX_SPECIAL];
  int64_t min;
  int64_t max;
  bool fits;
} run_plan;

/*
 * plan_pairs() does as many whole pairs of elements as a run has, and
 * returns the number of elements it has done. It is spelled out for the
 * same reason as the shuffles are: gcc at -O2 leaves such a loop as it is
 * written.
 *
 * plan_pair() does one pair, and is told whether there is a division to
 * do: whole numbers are the common case, and need none. That is not asked
 * inside the loop, where a compiler answers it by dividing by one.
 * For the same reason the extra comparisons for two or three special
 * elements are kept out of the common loops for zero or one.
 */

#if defined(__aarch64__) || defined(__x86_64__)

/* Bring the range of the whole numbers in the two elements of a vector into that of the run. */
static void include_pairs(run_plan* run, double min0, double min1, double max0, double max1)
{
  double min = min0 < min1 ? min0 : min1;
  double max = max0 > max1 ? max0 : max1;
  if (min > max)
    return;

  run->min = (int64_t) min < run->min ? (int64_t) min : run->min;
  run->max = (int64_t) max > run->max ? (int64_t) max : run->max;
}

#endif

#if defined(__aarch64__)

/* What plan_pairs() holds the elements against, and what it has found. */
typedef struct pair_plan {
  float64x2_t power;
  float64x2_t limit;
  uint64x2_t special[RWS_MAX_SPECIAL];
  float64x2_t min;
  float64x2_t max;
  uint64x2_t fits;
} pair_plan;

static inline void plan_pair(
  const uint8_t* restrict data,
  pair_plan* pairs,
  bool divides,
  bool multiple,
  int64_t* restrict wholes
)
{
  uint64x2_t bits = vreinterpretq_u64_u8(vld1q_u8(data));
  float64x2_t scaled = vmulq_f64(vreinterpretq_f64_u64(bits), pairs->power);

  /* By way of the integer, as as_decimal() goes, and not rounded as a
     double: that would leave negative zero as it is, to pass for the
     whole number zero. */
  int64x2_t whole = vcvtnq_s64_f64(scaled);
  float64x2_t rounded = vcvtq_f64_s64(whole);
  float64x2_t back = divides ? vdivq_f64(rounded, pairs->power) : rounded;

  /* no comparison is true of a number that is not one */
  uint64x2_t within = vcaltq_f64(scaled, pairs->limit);
  uint64x2_t regular = vandq_u64(within, vceqq_u64(vreinterpretq_u64_f64(back), bits));
  uint64x2_t known = vceqq_u64(bits, pairs->special[0]);
  if (multiple) {
    uint64x2_t other = vorrq_u64(vceqq_u64(bits, pairs->special[1]), vceqq_u64(bits, pairs->special[2]));
    known = vorrq_u64(known, other);
  }
  pairs->fits = vandq_u64(pairs->fits, vorrq_u64(regular, known));

  /* An element that is not regular has zero for a whole number, and
     leaves the range as it is. It is infinity that stands in for it
     there, and not the range so far, which would be one more thing for
     the next pair to wait for. */
  vst1q_s64(wholes, vandq_s64(whole, vreinterpretq_s64_u64(regular)));
  pairs->min = vminq_f64(pairs->min, vbslq_f64(regular, rounded, vdupq_n_f64(INFINITY)));
  pairs->max = vmaxq_f64(pairs->max, vbslq_f64(regular, rounded, vdupq_n_f64(-INFINITY)));
}

static inline pair_plan start_pairs(const run_plan* run)
{
  pair_plan pairs = {
    vdupq_n_f64(powers_of_ten[run->exponent]),
    vdupq_n_f64(RWS_PAIR_LIMIT),
    {
      vdupq_n_u64(run->special[0]),
      vdupq_n_u64(run->special[1]),
      vdupq_n_u64(run->special[2])
    },
    vdupq_n_f64(INFINITY),
    vdupq_n_f64(-INFINITY),
    vdupq_n_u64(UINT64_MAX)
  };
  return pairs;
}

static inline void finish_pairs(run_plan* run, pair_plan pairs)
{
  run->fits = (vgetq_lane_u64(pairs.fits, 0) & vgetq_lane_u64(pairs.fits, 1)) != 0;
  include_pairs(
    run,
    vgetq_lane_f64(pairs.min, 0),
    vgetq_lane_f64(pairs.min, 1),
    vgetq_lane_f64(pairs.max, 0),
    vgetq_lane_f64(pairs.max, 1)
  );
}

#elif defined(__x86_64__)

/* SSE2 compares 32 bits at a time, and 64 bits are equal if both halves are. */
static inline __m128i equal64(__m128i a, __m128i b)
{
  __m128i halves = _mm_cmpeq_epi32(a, b);
  return _mm_and_si128(halves, _mm_shuffle_epi32(halves, _MM_SHUFFLE(2, 3, 0, 1)));
}

/*
 * SSE2 neither rounds a double to a whole number nor converts two of them
 * to 64-bit integers. Adding 1.5 * 2^52 does the first: the doubles around
 * the sum are whole numbers, so the sum is rounded to one, and taking the
 * same away again is exact. The doubles from 2^52 to 2^53 are also one
 * apart in their bits, so the bits of the sum less those of what was added
 * are the whole number as an integer.
 */
#define RWS_ROUNDER 6755399441055744.0

/* What plan_pairs() holds the elements against, and what it has found. */
typedef struct pair_plan {
  __m128d power;
  __m128d limit;
  __m128i special[RWS_MAX_SPECIAL];
  __m128d min;
  __m128d max;
  __m128i fits;
} pair_plan;

static inline void plan_pair(
  const uint8_t* restrict data,
  pair_plan* pairs,
  bool divides,
  bool multiple,
  int64_t* restrict wholes
)
{
  const __m128d rounder = _mm_set1_pd(RWS_ROUNDER);
  const __m128d sign = _mm_set1_pd(-0.0);

  __m128i bits = load(data);
  __m128d scaled = _mm_mul_pd(_mm_castsi128_pd(bits), pairs->power);
  __m128d sum = _mm_add_pd(scaled, rounder);
  __m128d rounded = _mm_sub_pd(sum, rounder);
  __m128d back = divides ? _mm_div_pd(rounded, pairs->power) : rounded;

  /* no comparison is true of a number that is not one */
  __m128d within = _mm_cmplt_pd(_mm_andnot_pd(sign, scaled), pairs->limit);
  __m128i regular = _mm_and_si128(_mm_castpd_si128(within), equal64(_mm_castpd_si128(back), bits));
  __m128i known = equal64(bits, pairs->special[0]);
  if (multiple) {
    __m128i other = _mm_or_si128(equal64(bits, pairs->special[1]), equal64(bits, pairs->special[2]));
    known = _mm_or_si128(known, other);
  }
  pairs->fits = _mm_and_si128(pairs->fits, _mm_or_si128(regular, known));

  /* An element that is not regular has zero for a whole number, and
     leaves the range as it is. It is infinity that stands in for it
     there, and not the range so far, which would be one more thing for
     the next pair to wait for. */
  __m128i whole = _mm_sub_epi64(_mm_castpd_si128(sum), _mm_castpd_si128(rounder));
  store((uint8_t*) wholes, _mm_and_si128(whole, regular));

  __m128d kept = _mm_castsi128_pd(regular);
  __m128d low = _mm_or_pd(_mm_and_pd(kept, rounded), _mm_andnot_pd(kept, _mm_set1_pd(INFINITY)));
  __m128d high = _mm_or_pd(_mm_and_pd(kept, rounded), _mm_andnot_pd(kept, _mm_set1_pd(-INFINITY)));
  pairs->min = _mm_min_pd(pairs->min, low);
  pairs->max = _mm_max_pd(pairs->max, high);
}

static inline pair_plan start_pairs(const run_plan* run)
{
  pair_plan pairs = {
    _mm_set1_pd(powers_of_ten[run->exponent]),
    _mm_set1_pd(RWS_PAIR_LIMIT),
    {
      _mm_set1_epi64x((int64_t) run->special[0]),
      _mm_set1_epi64x((int64_t) run->special[1]),
      _mm_set1_epi64x((int64_t) run->special[2])
    },
    _mm_set1_pd(INFINITY),
    _mm_set1_pd(-INFINITY),
    _mm_set1_epi32(-1)
  };
  return pairs;
}

static inline void finish_pairs(run_plan* run, pair_plan pairs)
{
  double min[2];
  double max[2];
  _mm_storeu_pd(min, pairs.min);
  _mm_storeu_pd(max, pairs.max);

  run->fits = _mm_movemask_epi8(pairs.fits) == 0xffff;
  include_pairs(run, min[0], min[1], max[0], max[1]);
}

#endif

#if defined(__aarch64__) || defined(__x86_64__)

static size_t plan_pairs(
  const uint8_t* restrict data,
  size_t count,
  run_plan* run,
  bool multiple,
  int64_t* restrict wholes
) {
  pair_plan pairs = start_pairs(run);
  size_t i = 0;
  if (run->exponent == 0) {
    if (multiple) {
      for (; i + 2 <= count; i += 2)
        plan_pair(data + 8 * i, &pairs, false, true, wholes + i);
    } else {
      for (; i + 2 <= count; i += 2)
        plan_pair(data + 8 * i, &pairs, false, false, wholes + i);
    }
  } else {
    if (multiple) {
      for (; i + 2 <= count; i += 2)
        plan_pair(data + 8 * i, &pairs, true, true, wholes + i);
    } else {
      for (; i + 2 <= count; i += 2)
        plan_pair(data + 8 * i, &pairs, true, false, wholes + i);
    }
  }

  finish_pairs(run, pairs);
  return i;
}

#else

/* Elsewhere the loop does everything, as it does the element left over. */
# define plan_pairs(data, count, run, multiple, wholes) ((size_t) 0)

#endif

/*
 * Plan a run of 'count' elements where those before them are planned, if
 * each is a whole number over the power of ten that the plan has come to,
 * or is a known special element. Returns false on failure, with the plan as
 * it was.
 */
RWS_TAKES(data, 8 * count) RWS_TAKES(wholes, count)
static bool plan_run(
  const uint8_t* data,
  size_t count,
  const rws_packing* packing,
  double_plan* plan,
  int64_t* wholes
) {
  run_plan run = { plan->exponent, { 0 }, INT64_MAX, INT64_MIN, true };
  for (unsigned j = 0; j < packing->n_special; j++)
    run.special[j] = packing->special[j];

  size_t i = plan_pairs(data, count, &run, packing->n_special > 1, wholes);
  if (!run.fits)
    return false;

  for (; i < count; i++) {
    double x;
    uint64_t bits;
    memcpy(&x, data + 8 * i, sizeof(x));
    memcpy(&bits, data + 8 * i, sizeof(bits));

    int64_t whole = 0;
    if (as_decimal(x, run.exponent, &whole)) {
      run.min = whole < run.min ? whole : run.min;
      run.max = whole > run.max ? whole : run.max;
    } else if (find_special(packing, bits) == packing->n_special) {
      return false;
    }

    wholes[i] = whole;
  }

  if (run.min <= run.max) {
    plan->min = !plan->any_regular || run.min < plan->min ? run.min : plan->min;
    plan->max = !plan->any_regular || run.max > plan->max ? run.max : plan->max;
    plan->any_regular = true;
  }

  return true;
}

/*
 * Whether the elements that follow are worth planning as a run. They are
 * not once there is a whole number that the vector code does not take,
 * or where it cannot be relied on to round as as_decimal() does.
 *
 * So a block has few runs that fail, however its elements are mixed: each
 * time one does, plan_each() raises the power of ten, sets a special
 * element aside, comes to a whole number past the limit, or gives up on
 * the block. There are at most three special elements and nine raises.
 */
static bool plans_runs(const double_plan* plan)
{
  const int64_t limit = (int64_t) RWS_PAIR_LIMIT;
  return rws_exact_division() && plan->min > -limit && plan->max < limit;
}

/* Leaves in 'wholes' the whole number of each regular element. */
RWS_TAKES(data, count * 8) RWS_TAKES(wholes, count)
RWS_ENSURES_IF_TRUE(packing->exponent <= RWS_MAX_EXPONENT)
static bool plan_doubles(const uint8_t* data, size_t count, rws_packing* packing, int64_t* wholes)
{
  double_plan plan = { 0, 0, 0, false };
  packing->n_special = 0;

  size_t done = 0;
  while (done < count) {
    size_t length = done == 0 ? RWS_PLAN_SAMPLE : RWS_PLAN_RUN;
    if (length > count - done)
      length = count - done;

    bool planned =
      done != 0 &&
      plans_runs(&plan) &&
      plan_run(data + 8 * done, length, packing, &plan, wholes + done);

    if (!planned && !plan_each(data, done, done + length, packing, &plan, wholes))
      return false;

    done += length;
  }

  packing->base = plan.min;
  packing->exponent = (uint8_t) plan.exponent;
  return set_bits(packing, plan.any_regular, (uint64_t) plan.max - (uint64_t) plan.min);
}

/* Four disjoint samples let us miss up to three isolated outliers. Use
   the narrowest plan as a hint, allowing a little room on either side
   for ordinary values that the sample missed. Only the complete scan
   decides which values can use that scale and how many bits they need. */
bool rws_plan_outliers(const uint8_t* data, size_t n, const rws_packing* original,
                       rws_packing* packing, int64_t* wholes)
{
  size_t count = n / 8;
  if (count < 8192)
    return false;

  rws_packing hint = { 0 };
  hint.bits = 33;
  for (size_t i = 0; i < 4; i++) {
    RWS_BOUND(hint.exponent <= RWS_MAX_EXPONENT);
    RWS_BOUND(i * (count - 64) / 3 <= count - 64);
    rws_packing sample = { 0 };
    if (plan_doubles(data + 8 * (i * (count - 64) / 3), 64, &sample, wholes) &&
        sample.bits < hint.bits)
      hint = sample;
  }
  if (hint.bits > 32 || (original != NULL && hint.bits >= original->bits))
    return false;

  int64_t span = (int64_t) 1 << hint.bits;
  int64_t low = hint.base - span / 4;
  int64_t high = hint.base + span + span / 4;
  int64_t min = 0, max = 0;
  bool any = false;
  packing->exponent = hint.exponent;
  packing->n_special = 0;
  for (size_t i = 0; i < count; i++) {
    double x;
    memcpy(&x, data + 8 * i, 8);
    int64_t whole;
    if (as_decimal(x, hint.exponent, &whole) && whole >= low && whole <= high) {
      min = !any || whole < min ? whole : min;
      max = !any || whole > max ? whole : max;
      any = true;
      wholes[i] = whole;
    } else {
      uint64_t bits;
      memcpy(&bits, data + 8 * i, 8);
      wholes[i] = 0;
      if (find_special(packing, bits) == packing->n_special) {
        if (packing->n_special == RWS_MAX_SPECIAL)
          return false;
        packing->special[packing->n_special++] = bits;
      }
    }
  }

  packing->base = min;
  return any && packing->n_special != 0 && set_bits(packing, true, (uint64_t) (max - min));
}

/* The bits decide which elements are special. An element may have
   been regular at an earlier scale. Give the compiler a fixed number
   of comparisons per code, with no search or second pass. */
RWS_TAKES(data, 8 * count) RWS_TAKES(wholes, count) RWS_TAKES(codes, count)
static inline void encode_doubles(
  const uint8_t* restrict data,
  size_t count,
  const rws_packing* packing,
  const int64_t* restrict wholes,
  uint32_t* restrict codes,
  unsigned specials
) {
  uint64_t base = (uint64_t) packing->base;
  uint64_t mask = code_mask(packing->bits);
  for (size_t i = 0; i < count; i++) {
    uint64_t code = (uint64_t) wholes[i] - base;
    if (specials != 0) {
      uint64_t bits;
      memcpy(&bits, data + 8 * i, sizeof(bits));
      code = bits == packing->special[0] ? mask : code;
      if (specials >= 2)
        code = bits == packing->special[1] ? mask - 1 : code;
      if (specials == 3)
        code = bits == packing->special[2] ? mask - 2 : code;
    }
    codes[i] = (uint32_t) code;
  }
}

RWS_TAKES(data, 8 * count) RWS_TAKES(wholes, count) RWS_TAKES(codes, count)
static void double_codes(
  const uint8_t* restrict data,
  size_t count,
  const rws_packing* packing,
  const int64_t* restrict wholes,
  uint32_t* restrict codes
) {
  switch (packing->n_special) {
  case 0: encode_doubles(data, count, packing, wholes, codes, 0); break;
  case 1: encode_doubles(data, count, packing, wholes, codes, 1); break;
  case 2: encode_doubles(data, count, packing, wholes, codes, 2); break;
  case 3: encode_doubles(data, count, packing, wholes, codes, 3); break;
  }
}

typedef enum {
  SCALE_NONE,
  SCALE_DIVIDE,
  SCALE_MULTIPLY
} scale_operation;

/* Add as integers so cancellation gives positive zero even when rounding
   downward. The base is at most 2^53 in magnitude. Select the bits
   after the arithmetic to preserve signed zeros and NaN payloads. */
RWS_TAKES(codes, count) RWS_TAKES(dest, 8 * count)
static inline void decode_doubles(
  const uint32_t* restrict codes,
  size_t count,
  const rws_packing* packing,
  uint8_t* restrict dest,
  unsigned specials,
  scale_operation operation,
  double factor
) {
  int64_t base = packing->base;
  uint32_t mask = code_mask(packing->bits);

  uint64_t first = specials >= 1 ? packing->special[0] : 0;
  uint64_t second = specials >= 2 ? packing->special[1] : 0;
  uint64_t third = specials >= 3 ? packing->special[2] : 0;

  for (size_t i = 0; i < count; i++) {
    double x = (double) (base + codes[i]);
    if (operation == SCALE_DIVIDE)
      x /= factor;
    else if (operation == SCALE_MULTIPLY)
      x *= factor;

    uint64_t bits;
    memcpy(&bits, &x, sizeof(bits));
    if (specials >= 1)
      bits = codes[i] == mask ? first : bits;
    if (specials >= 2)
      bits = codes[i] == mask - 1 ? second : bits;
    if (specials == 3)
      bits = codes[i] == mask - 2 ? third : bits;
    RWS_STORE(dest + 8 * i, bits);
  }
}

/* Keep both the operation and the number of special values constant in
   each loop. Otherwise clang can merge the four special-value cases and
   test for all three patterns even on blocks that have none. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
RWS_TAKES(codes, count) RWS_TAKES(dest, 8 * count)
static inline void decode_at_scale(
  const uint32_t* restrict codes,
  size_t count,
  const rws_packing* packing,
  uint8_t* restrict dest,
  unsigned specials
) {
  unsigned scale = packing->exponent;
  if (scale == 0) {
    decode_doubles(codes, count, packing, dest, specials, SCALE_NONE, 1);
  } else if (scale > RWS_MAX_EXPONENT && scale <= 2 * RWS_MAX_EXPONENT) {
    /* Only a product grid uses a rounded reciprocal. See grid_value(). */
    double multiplier = 1.0 / powers_of_ten[scale - RWS_MAX_EXPONENT];
    decode_doubles(codes, count, packing, dest, specials, SCALE_MULTIPLY, multiplier);
  } else {
    double divisor = scale <= RWS_MAX_EXPONENT ? powers_of_ten[scale] : (double) (scale - RWS_GRID_OFFSET);
    decode_doubles(codes, count, packing, dest, specials, SCALE_DIVIDE, divisor);
  }
}

RWS_TAKES(codes, count) RWS_TAKES(dest, 8 * count)
static void doubles_from_codes(
  const uint32_t* restrict codes,
  size_t count,
  const rws_packing* packing,
  uint8_t* restrict dest
) {
  switch (packing->n_special) {
  case 0: decode_at_scale(codes, count, packing, dest, 0); break;
  case 1: decode_at_scale(codes, count, packing, dest, 1); break;
  case 2: decode_at_scale(codes, count, packing, dest, 2); break;
  case 3: decode_at_scale(codes, count, packing, dest, 3); break;
  }
}

static void lattice_values(
  const uint8_t* restrict k,
  size_t count,
  double offset,
  double scale,
  uint8_t* restrict dest
);

/* Some compilers allow multiplication by a rounded reciprocal without
   defining __FAST_MATH__. For 3 / 10 this gives the next double above
   the correct one. Call the same loop as a reader, through a volatile
   pointer so the compiler cannot specialize it for these constants.
   Include enough elements for vector instructions and a scalar tail. */
void rws_check_decimal_decoder(void)
{
  if (!RWS_EXACT_DIVISION)
    return;
  if (!rws_exact_division())
    rws_init_error("rws: initialize the library with rounding to nearest");

  enum { count = 33 };
  const uint32_t codes[count] = { 0 };
  const rws_packing packing = { .base = 3, .bits = 1, .exponent = 1 };
  uint64_t bits[count];
  void (*volatile decode)(
    const uint32_t* restrict,
    size_t,
    const rws_packing*,
    uint8_t* restrict
  ) = doubles_from_codes;
  decode(codes, count, &packing, (uint8_t*) bits);
  for (size_t i = 0; i < count; i++) {
    if (bits[i] != UINT64_C(0x3fd3333333333333))
      rws_init_error("rws: decimal decoding is inexact. Rebuild rws without fast-math or reciprocal math.");
  }

  /* The loop of a float32 lattice divides too. 150000 less an offset of
     -100000 * 2^-24, over 10^5, is halfway from 1.5 to the next float
     and rounds to 1.5; the product with the rounded reciprocal is above
     halfway. */
  uint32_t numbers[count];
  for (size_t i = 0; i < count; i++)
    numbers[i] = 150000;
  void (*volatile widen)(
    const uint8_t* restrict,
    size_t,
    double,
    double,
    uint8_t* restrict
  ) = lattice_values;
  widen((const uint8_t*) numbers, count, -100000 * 0x1p-24, 1e5, (uint8_t*) bits);
  for (size_t i = 0; i < count; i++) {
    if (bits[i] != UINT64_C(0x3ff8000000000000))
      rws_init_error("rws: decimal decoding is inexact. Rebuild rws without fast-math or reciprocal math.");
  }
}

/* ---- packing ---- */

bool rws_pack_plan(const void* data, size_t n, unsigned width, rws_packing* packing, int64_t* wholes)
{
  if (width == 4)
    return plan_integers(data, n / 4, packing);

  return plan_doubles(data, n / 8, packing, wholes);
}

void rws_pack(
  const void* data,
  size_t n,
  unsigned width,
  const rws_packing* packing,
  const int64_t* wholes,
  uint32_t* codes,
  uint8_t* dest
) {
  size_t count = n / width;
  if (width == 4)
    integer_codes(data, count, packing, codes);
  else
    double_codes(data, count, packing, wholes, codes);

  pack_codes(codes, count, packing->bits, dest);
}

/*
 * A block that was packed with no bits to an element holds one element over
 * and over: the one that a code of zero stands for.
 */
static void fill_constant(size_t count, unsigned width, const rws_packing* packing, uint8_t* restrict dest)
{
  const uint32_t code = 0;

  if (width == 4) {
    uint32_t element;
    integers_from_codes(&code, 1, packing, (uint8_t*) &element);
    for (size_t i = 0; i < count; i++)
      RWS_STORE(dest + 4 * i, element);
  } else {
    uint64_t element;
    doubles_from_codes(&code, 1, packing, (uint8_t*) &element);
    for (size_t i = 0; i < count; i++)
      RWS_STORE(dest + 8 * i, element);
  }
}

void rws_unpack(
  const uint8_t* restrict source,
  size_t n,
  unsigned width,
  const rws_packing* packing,
  uint32_t* restrict codes,
  uint8_t* restrict dest
) {
  size_t count = n / width;
  unsigned bits = packing->bits;
  if (bits == 0) {
    fill_constant(count, width, packing, dest);
    return;
  }

  RWS_TRUSTED_BOUND(
    RWS_ROOM(source) >= (count * bits + 7) / 8 + RWS_PACK_SLACK,
    "this is what the function takes of 'source', with 'count' for n / width"
  );
  unpack_codes(source, count, bits, codes);

  if (width == 4)
    integers_from_codes(codes, count, packing, dest);
  else
    doubles_from_codes(codes, count, packing, dest);
}

/* A 16-bit count, distinct original patterns in first-use order, then
   fixed-width indices. The count determines the width.
   Pass a constant width so the unaligned copies and comparisons become
   single loads and stores. */
static inline uint16_t index_patterns(
  rws_block_workspace* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t rows,
  unsigned width,
  uint8_t* entries,
  unsigned limit
)
{
  /* The packing scratch is idle. Store ids plus one in a table that is at
     most half full. */
  unsigned mask = (2u << bits_for(limit - 1)) - 1;
  unsigned shift = 64 - bits_for(mask);
  int64_t* slots = w->wholes;
  memset(slots, 0, ((size_t) mask + 1) * sizeof(*slots));
  uint16_t count = 0;
  size_t i = 0;
  for (; i < rows; i++) {
    const uint8_t* value = data + i * width;
    uint64_t key = 0;
    memcpy(&key, value, width);
    key ^= key >> 32;
    size_t at = rws_value_slot(key, shift);
    while (slots[at] != 0 && memcmp(entries + (slots[at] - 1) * width, value, width) != 0)
      at = (at + 1) & mask;

    if (slots[at] == 0) {
      if (count == limit)
        break;
      memcpy(entries + count * width, value, width);
      slots[at] = ++count;
    }
    w->codes[i] = (uint32_t) slots[at] - 1;
  }
  if (stats != NULL)
    stats->values[RWS_STAT_palette_rows] += i < rows ? i + 1 : rows;
  return i == rows ? count : 0;
}

static size_t skip_trial(rws_diagnostics* stats, unsigned reason)
{
  if (stats != NULL)
    stats->values[reason]++;
  return 0;
}

static size_t palette_size(size_t rows, unsigned width, unsigned count)
{
  return sizeof(uint16_t) + (size_t) count * width + rws_packed_size(rows, bits_for(count - 1));
}

/* The most entries that a palette of less than 'room' bytes can have. Up to
   there every count fits, so a block is given up at the first value past
   it and not after its last row. */
static unsigned palette_limit(size_t rows, unsigned width, size_t room)
{
  unsigned limit = 0;
  for (unsigned bits = 1; (1u << bits) <= RWS_PALETTE_LIMIT; bits++) {
    size_t indices = sizeof(uint16_t) + rws_packed_size(rows, bits);
    if (indices >= room)
      break;

    size_t entries = (room - 1 - indices) / width;
    if (entries > 1u << bits)
      entries = 1u << bits;
    if (entries > limit)
      limit = (unsigned) entries;
  }
  return limit;
}

size_t rws_encode_palette(rws_block_workspace* w, rws_diagnostics* stats, const uint8_t* data,
                          size_t n, unsigned width, size_t budget, uint8_t* dest)
{
  size_t rows = n / width;
  unsigned limit = palette_limit(rows, width, budget < n ? budget : n);
  if (limit < 2)
    return skip_trial(stats, RWS_STAT_palette_skipped);

  uint8_t* entries = dest + sizeof(uint16_t);
  uint16_t count = width == 4 ? index_patterns(w, stats, data, rows, 4, entries, limit)
                              : index_patterns(w, stats, data, rows, 8, entries, limit);
  if (count < 2)
    return 0;

  memcpy(dest, &count, sizeof(count));
  pack_codes(w->codes, rows, bits_for(count - 1), entries + count * width);
  return palette_size(rows, width, count);
}

static inline void expand_palette(
  const uint8_t* entries,
  uint16_t count,
  const uint32_t* codes,
  size_t rows,
  unsigned width,
  uint8_t* dest
)
{
  for (size_t i = 0; i < rows; i++) {
    uint32_t index = codes[i];
    if (index >= count)
      rws_corrupt("invalid palette index");
    memcpy(dest + i * width, entries + index * width, width);
  }
}

void rws_decode_palette(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  uint16_t count;
  if (bytes < sizeof(count))
    rws_corrupt("invalid palette length");
  memcpy(&count, r->work, sizeof(count));
  if (count < 2 || count > RWS_PALETTE_LIMIT || count > n / width)
    rws_corrupt("invalid palette size");

  unsigned bits = bits_for(count - 1);
  if (bytes != sizeof(count) + count * width + rws_packed_size(n / width, bits))
    rws_corrupt("invalid palette length");
  const uint8_t* entries = r->work + sizeof(count);
  unpack_codes(entries + count * width, n / width, bits, r->codes);
  if (width == 4)
    expand_palette(entries, count, r->codes, n / 4, 4, dest);
  else
    expand_palette(entries, count, r->codes, n / 8, 8, dest);
}

/*
 * Doubles read from float32 arrays, as in netCDF files and rasters. Each
 * becomes the 32-bit pattern of the float equal to it, turned into a key
 * in the order of the values, as for ordered doubles in rws-predict.c.
 * The four bytes of each code are planes, each with its own frame:
 *
 *   method   1 byte: FLOAT32_KEYS, FLOAT32_DIFFERENCES or FLOAT32_STRIDE,
 *            the keys or their zigzag differences from the previous key
 *            or from the key a stride back
 *   special  8 bytes: the double that the code UINT32_MAX stands for
 *   stride   4 bytes, FLOAT32_STRIDE only: from 2 to one less than the
 *            number of elements
 *   frames   one or more, which decode to the four planes in turn
 *
 * One double pattern that is not a float, most often NA, can take the
 * reserved code. Differences count it as the key before it, and count
 * the key of +0 before the first element. An element closer to the
 * start of the block than the stride differs from the previous key, so
 * that differences from the previous key are those with a stride of 1.
 * The float whose key is UINT32_MAX can only be that special pattern,
 * which is that float's double when nothing else needs the code.
 */
enum { FLOAT32_KEYS, FLOAT32_DIFFERENCES, FLOAT32_STRIDE = RWS_FLOAT32_STRIDE, FLOAT32_LATTICE = RWS_FLOAT32_LATTICE };
#define FLOAT32_HEADER 9
#define FLOAT32_STRIDE_HEADER (FLOAT32_HEADER + 4)
#define FLOAT32_SIGN UINT32_C(0x80000000)
#define FLOAT32_LOW_BITS ((UINT64_C(1) << 29) - 1)
#define FLOAT32_RESERVED UINT64_C(0x7fffffffe0000000)
#define FLOAT32_GROUP 32

/* What ZSTD_compressBound() adds for a short input, at most. */
#define FLOAT32_FRAME_ROOM 64

/* No floating-point operation is involved, so that neither the rounding
   mode nor flushing subnormals to zero can change which doubles narrow. */
static inline bool narrow_float(uint64_t bits, uint32_t* pattern)
{
  uint32_t sign = (uint32_t) (bits >> 32) & FLOAT32_SIGN;
  int exponent = (int) ((bits >> 52) & 0x7ff);
  uint64_t fraction = bits & ((UINT64_C(1) << 52) - 1);

  if (exponent == 0x7ff || (exponent >= 1023 - 126 && exponent <= 1023 + 127)) {
    if (fraction & FLOAT32_LOW_BITS)
      return false;
    unsigned biased = exponent == 0x7ff ? 0xff : (unsigned) (exponent - 1023 + 127);
    *pattern = sign | (uint32_t) biased << 23 | (uint32_t) (fraction >> 29);
    return true;
  }
  if (exponent == 0) {
    *pattern = sign;
    return fraction == 0;
  }

  /* A float subnormal keeps the implicit bit and fewer of the others. */
  if (exponent < 1023 - 149 || exponent > 1023 + 127)
    return false;
  unsigned shift = (unsigned) (1023 - 97 - exponent);
  uint64_t significand = fraction | UINT64_C(1) << 52;
  if (significand & ((UINT64_C(1) << shift) - 1))
    return false;
  *pattern = sign | (uint32_t) (significand >> shift);
  return true;
}

/* For normal floats, move the exponent and fraction together and
   adjust the bias. Keep this entirely in integer arithmetic. */
static inline uint64_t widen_normal(uint32_t pattern)
{
  uint64_t sign = (uint64_t) (pattern & FLOAT32_SIGN) << 32;
  uint64_t magnitude = (uint64_t) (pattern & ~FLOAT32_SIGN) << 29;
  return sign | (magnitude + ((uint64_t) (1023 - 127) << 52));
}

static inline uint64_t widen_float(uint32_t pattern)
{
  uint64_t sign = (uint64_t) (pattern & FLOAT32_SIGN) << 32;
  unsigned exponent = (pattern >> 23) & 0xff;
  uint32_t fraction = pattern & 0x7fffff;
  if (exponent == 0xff)
    return sign | UINT64_C(0x7ff) << 52 | (uint64_t) fraction << 29;
  if (exponent != 0)
    return widen_normal(pattern);
  if (fraction == 0)
    return sign;

  unsigned biased = 1023 - 126;
  while (!(fraction & 0x800000)) {
    fraction <<= 1;
    biased--;
  }
  return sign | (uint64_t) biased << 52 | (uint64_t) (fraction & 0x7fffff) << 29;
}

static inline uint32_t float_key(uint32_t pattern)
{
  return pattern ^ (pattern & FLOAT32_SIGN ? UINT32_MAX : FLOAT32_SIGN);
}

static inline uint32_t float_pattern(uint32_t key)
{
  return key ^ (key & FLOAT32_SIGN ? FLOAT32_SIGN : UINT32_MAX);
}

static inline uint32_t zigzag32(uint32_t difference)
{
  return (difference << 1) ^ (0u - (difference >> 31));
}

/* The bits that 'code' takes, counting zero as one bit. */
static inline unsigned code_bits(uint32_t code)
{
#if defined(__GNUC__) || defined(__clang__)
  return 32 - (unsigned) __builtin_clz(code | 1);
#else
  unsigned bits = 1;
  while (code >>= 1)
    bits++;
  return bits;
#endif
}

/*
 * Sampling encodes at most one stride: the one whose differences take
 * the fewest bits against those from the previous key, at every 16th
 * element. A stride whose differences take more bits is not encoded at
 * all, which spares arrays whose first dimension changes least. Zero if
 * none takes fewer.
 */
static uint32_t sample_strides(
  const uint32_t* keys,
  const uint32_t* filled,
  size_t count,
  const rws_float32_strides* strides
) {
  uint32_t chosen = 0;
  uint64_t chosen_bits = 1, chosen_base = 0;
  for (unsigned j = 0; j < strides->count; j++) {
    uint32_t stride = strides->strides[j];
    uint64_t bits = 0, base = 0;
    for (size_t i = stride; i < count; i += 16) {
      if (keys[i] == UINT32_MAX)
        continue;
      bits += code_bits(zigzag32(keys[i] - filled[i - stride]));
      base += code_bits(zigzag32(keys[i] - filled[i - 1]));
    }
    if (bits < base && bits * chosen_base < chosen_bits * base) {
      chosen = stride;
      chosen_bits = bits;
      chosen_base = base;
    }
  }
  return chosen;
}

/* A normal float has 29 trailing zero bits and a biased exponent
   of 1 to 254 after subtracting the difference in biases. Work on the
   two words separately so both the checks and the keys use 32-bit
   lanes. Also accept signed zeros and the block's known exception.
   On failure the scalar loop overwrites the whole group. */
static inline bool narrow_float32_group(
  const uint8_t* restrict data,
  uint32_t* restrict keys,
  uint64_t special,
  bool seen
) {
  uint32_t invalid = 0;
  for (size_t i = 0; i < FLOAT32_GROUP; i++) {
    uint32_t low, high;
    memcpy(&low, data + 8 * i, 4);
    memcpy(&high, data + 8 * i + 4, 4);
    uint32_t magnitude = (high & ~FLOAT32_SIGN) - ((1023u - 127) << 20);
    bool missing = seen & (low == (uint32_t) special) & (high == (uint32_t) (special >> 32));
    bool normal = (magnitude - (1u << 20) < (254u << 20)) & ((low & FLOAT32_LOW_BITS) == 0);
    bool zero = ((high & ~FLOAT32_SIGN) | low) == 0;
    invalid |= !(missing | normal | zero);
    uint32_t pattern = (high & FLOAT32_SIGN) | (zero ? 0 : ((magnitude << 3) | (low >> 29)));
    keys[i] = missing ? UINT32_MAX : float_key(pattern);
  }
  return !invalid;
}

/* Predictors are already filled in, so every difference is independent.
   A missing key takes the reserved code. Only a real difference using
   that code disqualifies this candidate. */
static inline bool float32_differences(
  const uint32_t* keys,
  const uint32_t* bases,
  size_t count,
  uint32_t* restrict codes
) {
  uint32_t reserved = 0;
  for (size_t i = 0; i < count; i++) {
    uint32_t code = zigzag32(keys[i] - bases[i]);
    reserved |= (keys[i] != UINT32_MAX) & (code == UINT32_MAX);
    codes[i] = keys[i] == UINT32_MAX ? UINT32_MAX : code;
  }
  return reserved != 0;
}

/*
 * Floats that are the nearest to decimals, as an array of measurements
 * kept to a decimal place is: element i is the float nearest
 * (k[i] - offset) / 10^places, for a whole number k[i] and an offset
 * that holds over a run of elements. The numbers k differ less between
 * neighbours than the patterns of the floats do. The payload of
 * FLOAT32_LATTICE:
 *
 *   method   1 byte
 *   special  8 bytes: as above
 *   places   1 byte: 1 to LATTICE_MAX_PLACES
 *   strides  1 byte: how many follow, at most LATTICE_MAX_STRIDES
 *            4 bytes each: ascending, from 1 to one less than the number
 *            of elements, and not 1 alone
 *   runs     1 byte: how many follow, at least one
 *            4 and 8 bytes each: the elements of the run, at least one,
 *            and its offset, a double that is zero or from 2^-32 to 1
 *            in size
 *   frames   as above, of the four planes of the codes
 *
 * A code is the zigzag difference of k from its prediction, modulo 2^32.
 * The reserved code repeats the k before it, which is zero ahead of the
 * first element. The prediction is the Lorenzo predictor over the
 * strides: the sum of k a stride back, less k at each sum of two strides,
 * plus k at the sum of three. An element takes as many of the strides,
 * from the first, as have a sum no more than its index, and with none it
 * takes the k before it. So no strides give the differences from the
 * element before, one stride gives those from a stride back, and 1 with
 * the distances between neighbours along the dimensions of an array
 * predicts an element from the other corners of the cell that it closes.
 *
 * The subtraction, the division and the conversion to float are single
 * IEEE operations, so every reader that rws_exact_division() admits
 * computes the same floats. The limits on the places and the offset keep
 * each of them zero or a normal float, which flushing subnormals to zero
 * does not change. The writer checks every element with this arithmetic.
 */
#define LATTICE_MAX_PLACES 9
#define LATTICE_MAX_STRIDES 3
#define LATTICE_MAX_RUNS 255
#define LATTICE_RUN_BYTES 12
#define LATTICE_SAMPLES 32
#define LATTICE_PASSES 2
/* The most that half the distance from a float to the next can be, in
   whole numbers: four floats or more to each. A lattice any finer than
   the floats says nothing about them. As a float has 24 bits, this also
   keeps k under 2^22 in size, so that no difference of two predictions
   takes the reserved code, and it leaves out infinities and NaN. */
#define LATTICE_GAP 0.125
/* How far from a whole number a sampled element may be, past that. */
#define LATTICE_OFFSET 0.0625

typedef struct lattice_run {
  uint32_t length;
  double offset;
} lattice_run;

typedef struct lattice_strides {
  uint32_t strides[LATTICE_MAX_STRIDES];
  unsigned count;
} lattice_strides;

static const double lattice_scales[LATTICE_MAX_PLACES + 1] = {
  1, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9
};

RWS_TAKES(source, 4)
static inline uint32_t load32(const uint8_t* source)
{
  uint32_t value;
  memcpy(&value, source, 4);
  return value;
}

static inline float lattice_float(uint32_t k, double offset, double scale)
{
  return (float) (((double) (int32_t) k - offset) / scale);
}

static inline uint32_t lattice_pattern(uint32_t k, double offset, double scale)
{
  float value = lattice_float(k, offset, scale);
  uint32_t pattern;
  memcpy(&pattern, &value, 4);
  return pattern;
}

/* The first element that takes 'terms' of the strides, or 'count'. */
RWS_RETURNS_AT_MOST(count) RWS_REQUIRES(terms <= LATTICE_MAX_STRIDES)
static inline size_t lattice_reach(const lattice_strides* strides, unsigned terms, size_t count)
{
  uint64_t sum = 0;
  for (unsigned j = 0; j < terms; j++)
    sum += strides->strides[j];
  return sum < count ? (size_t) sum : count;
}

/* 'i' is at least the sum of the first 'terms' strides. */
RWS_TAKES(k, (i + 1) * 4) RWS_TAKES(strides, terms) RWS_REQUIRES(terms <= LATTICE_MAX_STRIDES)
RWS_REQUIRES(i < RWS_BLOCK_SIZE / 8)
static inline uint32_t lattice_prediction(const uint8_t* k, size_t i, const uint32_t* strides, unsigned terms)
{
  const uint8_t* at = k + 4 * i;
  if (terms == 0)
    return i ? load32(at - 4) : 0;

  size_t a = strides[0];
  RWS_TRUSTED_BOUND(a <= i, "lattice_reach() counts the first stride before the prediction takes it");
  if (terms == 1)
    return load32(at - 4 * a);

  size_t b = strides[1];
  RWS_TRUSTED_BOUND(a + b <= i, "lattice_reach() counts both strides before the prediction takes them");
  uint32_t face = load32(at - 4 * a) + load32(at - 4 * b) - load32(at - 4 * (a + b));
  if (terms == 2)
    return face;

  size_t c = strides[2];
  RWS_TRUSTED_BOUND(a + b + c <= i, "lattice_reach() counts all three strides before the prediction takes them");
  return face + load32(at - 4 * c) - load32(at - 4 * (a + c)) - load32(at - 4 * (b + c)) +
         load32(at - 4 * (a + b + c));
}

/* Half the distance from the float with these bits to the next one away
   from zero, which a power of two has twice as far off as the one
   towards zero. */
static inline double lattice_gap(uint64_t bits)
{
  uint64_t exponent = (bits >> 52) & 0x7ff;
  if (exponent < 1023 - 126)
    return 0x1p-150;

  uint64_t half = (exponent - 24) << 52;
  double gap;
  memcpy(&gap, &half, 8);
  return gap;
}

/* The whole number nearest a scaled element. No libm call per element:
   see tools/float32.md. */
static inline int32_t lattice_whole(double scaled)
{
  return (int32_t) (scaled + (scaled < 0 ? -0.5 : 0.5));
}

/* The fewest places, from 'first', at which a sample of the block is
   whole numbers, or zero if there are none. */
static unsigned lattice_places(const uint8_t* data, const uint32_t* keys, size_t count, unsigned first)
{
  size_t step = count / LATTICE_SAMPLES;
  for (unsigned places = first; places <= LATTICE_MAX_PLACES; places++) {
    double scale = lattice_scales[places];
    bool whole = true, any = false;
    for (size_t j = 0; j < LATTICE_SAMPLES && whole; j++) {
      size_t i = j * step + (j * 37) % step;
      if (keys[i] == UINT32_MAX)
        continue;

      uint64_t bits;
      double x;
      memcpy(&bits, data + 8 * i, 8);
      memcpy(&x, data + 8 * i, 8);
      double gap = lattice_gap(bits) * scale;
      if (gap > LATTICE_GAP)
        return 0;

      double scaled = x * scale;
      double rest = (double) lattice_whole(scaled) - scaled;
      whole = rest >= -gap - LATTICE_OFFSET && rest <= gap + LATTICE_OFFSET;
      any = true;
    }
    if (whole && any)
      return places;
  }
  return 0;
}

/* The offset of the fewest binary places strictly between 'low' and
   'high', which are within -1 and 1. */
static bool lattice_offset(double low, double high, double* offset)
{
  *offset = 0;
  if (low < 0 && high > 0)
    return true;

  double scale = 1;
  for (unsigned places = 1; places <= 32; places++) {
    scale *= 2;
    double scaled = low * scale;
    int64_t next = (int64_t) scaled;
    if ((double) next <= scaled)
      next++;
    *offset = (double) next / scale;
    if (*offset < high)
      return true;
  }
  return false;
}

/*
 * Each element allows the offsets that leave its float the nearest one:
 * an interval about the difference of its whole number from its scaled
 * value. A run goes on while the intervals of its elements meet, which
 * makes the fewest runs. Fills 'k', where an element with the reserved
 * key repeats the one before, and returns the number of runs, or zero
 * if the block is not on the lattice. The caller still has to check the
 * elements, as an interval is only as exact as the arithmetic here.
 */
RWS_TAKES(data, 8 * count) RWS_TAKES(keys, count) RWS_TAKES(k, 4 * count)
RWS_TAKES(runs, LATTICE_MAX_RUNS) RWS_RETURNS_AT_MOST(LATTICE_MAX_RUNS)
static unsigned lattice_runs(
  const uint8_t* data,
  const uint32_t* keys,
  size_t count,
  double scale,
  uint8_t* k,
  lattice_run* runs
) {
  unsigned n = 0;
  size_t start = 0;
  double low = -1, high = 1;
  uint32_t last = 0;
  for (size_t i = 0; i < count; i++) {
    if (keys[i] == UINT32_MAX) {
      memcpy(k + 4 * i, &last, 4);
      continue;
    }

    uint64_t bits;
    double x;
    memcpy(&bits, data + 8 * i, 8);
    memcpy(&x, data + 8 * i, 8);
    double gap = lattice_gap(bits) * scale;
    if (gap > LATTICE_GAP)
      return 0;

    double scaled = x * scale;
    int32_t whole = lattice_whole(scaled);
    last = (uint32_t) whole;
    memcpy(k + 4 * i, &last, 4);

    double rest = (double) whole - scaled;
    double inner = (bits << 12) == 0 ? gap / 2 : gap;
    double from = rest - (bits >> 63 ? inner : gap);
    double to = rest + (bits >> 63 ? gap : inner);
    double above = from > low ? from : low;
    double below = to < high ? to : high;
    if (!(above < below)) {
      if (n + 1 == LATTICE_MAX_RUNS || !lattice_offset(low, high, &runs[n].offset))
        return 0;
      runs[n++].length = (uint32_t) (i - start);
      start = i;
      above = from > -1 ? from : -1;
      below = to < 1 ? to : 1;
      if (!(above < below))
        return 0;
    }
    low = above;
    high = below;
  }

  if (!lattice_offset(low, high, &runs[n].offset))
    return 0;
  runs[n++].length = (uint32_t) (count - start);
  return n;
}

/* Whether the reader's arithmetic gives each element of a run. */
static bool lattice_matches(const uint8_t* k, const uint32_t* keys, size_t count, double offset, double scale)
{
  uint32_t wrong = 0;
  for (size_t i = 0; i < count; i++) {
    uint32_t key = float_key(lattice_pattern(load32(k + 4 * i), offset, scale));
    wrong |= (keys[i] != UINT32_MAX) & (key != keys[i]);
  }
  return !wrong;
}

static inline void lattice_sample_bits(
  const uint8_t* k,
  const uint32_t* keys,
  size_t count,
  const lattice_strides* strides,
  lattice_strides* chosen,
  uint64_t* chosen_bits,
  uint64_t* chosen_base
) {
  uint64_t bits = 0, base = 0;
  for (size_t i = lattice_reach(strides, strides->count, count); i < count; i += 16) {
    if (keys[i] == UINT32_MAX)
      continue;
    uint32_t value = load32(k + 4 * i);
    bits += code_bits(zigzag32(value - lattice_prediction(k, i, strides->strides, strides->count)));
    base += code_bits(zigzag32(value - lattice_prediction(k, i, NULL, 0)));
  }
  if (bits * *chosen_base < *chosen_bits * base) {
    *chosen = *strides;
    *chosen_bits = bits;
    *chosen_base = base;
  }
}

/*
 * As sample_strides(), over more predictors: each distance alone, and 1
 * with one or two of them. The one whose codes take the fewest bits
 * against the differences from the element before, at every 16th element
 * that has all its neighbours, or no strides if none takes fewer.
 */
static lattice_strides lattice_sample(
  const uint8_t* k,
  const uint32_t* keys,
  size_t count,
  const rws_float32_strides* distances
) {
  lattice_strides chosen = { { 0 }, 0 };
  uint64_t chosen_bits = 1, chosen_base = 1;
  unsigned usable = distances->count < LATTICE_MAX_STRIDES ? distances->count : LATTICE_MAX_STRIDES;
  for (unsigned a = 0; a < usable; a++) {
    lattice_strides alone = { { distances->strides[a] }, 1 };
    lattice_sample_bits(k, keys, count, &alone, &chosen, &chosen_bits, &chosen_base);

    lattice_strides face = { { 1, distances->strides[a] }, 2 };
    lattice_sample_bits(k, keys, count, &face, &chosen, &chosen_bits, &chosen_base);

    for (unsigned b = a + 1; b < usable; b++) {
      lattice_strides cell = { { 1, distances->strides[a], distances->strides[b] }, 3 };
      lattice_sample_bits(k, keys, count, &cell, &chosen, &chosen_bits, &chosen_base);
    }
  }
  return chosen;
}

/* No difference takes the reserved code: see LATTICE_GAP. */
static void lattice_codes(
  const uint8_t* k,
  const uint32_t* keys,
  size_t count,
  const lattice_strides* strides,
  uint8_t* codes
) {
  size_t i = 0;
  for (unsigned terms = 0; terms <= strides->count; terms++) {
    size_t end = terms < strides->count ? lattice_reach(strides, terms + 1, count) : count;
    for (; i < end; i++) {
      uint32_t code = zigzag32(load32(k + 4 * i) - lattice_prediction(k, i, strides->strides, terms));
      if (keys[i] == UINT32_MAX)
        code = UINT32_MAX;
      memcpy(codes + 4 * i, &code, 4);
    }
  }
}

/* Zero unless the block is on a lattice and takes fewer than 'best'
   bytes that way. 'dest' holds the codes and their planes meanwhile. */
RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 8) RWS_TAKES(data, count * 8) RWS_TAKES(keys, count)
RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(best <= RWS_BLOCK_SIZE) RWS_RETURNS_AT_MOST(best)
static size_t encode_lattice(
  rws_block_workspace* w,
  const uint8_t* data,
  size_t count,
  const uint32_t* keys,
  uint64_t special,
  const rws_float32_strides* distances,
  size_t best,
  uint8_t* dest,
  uint8_t* scratch
) {
  if (count < 2 * LATTICE_SAMPLES || !rws_exact_division())
    return 0;

  /* A sample can pass at fewer places than the block has: tenths with
     the odd hundredth among them. More places are tried then, once, as
     a block that is on no lattice can pass the sample at each. */
  uint8_t* k = (uint8_t*) w->wholes;
  lattice_run runs[LATTICE_MAX_RUNS];
  unsigned places = 0, n_runs = 0;
  for (unsigned pass = 0; !n_runs; pass++) {
    places = pass < LATTICE_PASSES ? lattice_places(data, keys, count, places + 1) : 0;
    if (!places)
      return 0;
    double scale = lattice_scales[places];
    n_runs = lattice_runs(data, keys, count, scale, k, runs);

    size_t start = 0;
    for (unsigned j = 0; j < n_runs; j++) {
      RWS_BOUND(start <= count);
      RWS_TRUSTED_BOUND(start + runs[j].length <= count, "lattice_runs() splits 'count' elements into runs, so their lengths add up to it");
      if (!lattice_matches(k + 4 * start, keys + start, runs[j].length, runs[j].offset, scale))
        n_runs = 0;
      else
        start += runs[j].length;
    }
  }

  lattice_strides strides = lattice_sample(k, keys, count, distances);
  uint8_t* planes = dest + 4 * count;
  lattice_codes(k, keys, count, &strides, dest);
  rws_shuffle(dest, planes, 4 * count, 4);

  size_t header = FLOAT32_HEADER + 3 + 4 * strides.count + LATTICE_RUN_BYTES * n_runs;
  size_t used = header;
  for (unsigned j = 0; j < 4 && used < best; j++) {
    size_t size = rws_zstd_compress(w->encoder, planes + j * count, count, scratch + used, best - used);
    used = size ? used + size : best;
  }
  if (used >= best)
    return 0;

  uint8_t* at = dest;
  *at++ = FLOAT32_LATTICE;
  memcpy(at, &special, 8);
  at += 8;
  *at++ = (uint8_t) places;
  *at++ = (uint8_t) strides.count;
  memcpy(at, strides.strides, 4 * strides.count);
  at += 4 * strides.count;
  *at++ = (uint8_t) n_runs;
  for (unsigned j = 0; j < n_runs; j++) {
    memcpy(at, &runs[j].length, 4);
    memcpy(at + 4, &runs[j].offset, 8);
    at += LATTICE_RUN_BYTES;
  }
  memcpy(dest + header, scratch + header, used - header);
  return used;
}

/* Return zero unless the payload is smaller than both 'n' and 'limit'. */
size_t rws_encode_float32(
  rws_block_workspace* w,
  const uint8_t* data,
  size_t n,
  bool try_keys,
  bool try_lattice,
  const rws_float32_strides* strides,
  rws_search search,
  size_t limit,
  size_t* plain,
  uint8_t* dest,
  uint8_t* scratch
) {
  size_t count = n / 8;
  uint32_t* keys = w->codes;
  uint64_t special = FLOAT32_RESERVED;
  bool seen = false;
  /* Start scalar to reject ordinary doubles early and pick up a
     frequent exception such as NA before trying groups of keys. */
  for (size_t i = 0; i < count;) {
    if (i && count - i >= FLOAT32_GROUP && narrow_float32_group(data + 8 * i, keys + i, special, seen)) {
      i += FLOAT32_GROUP;
      continue;
    }
    size_t end = count - i < FLOAT32_GROUP ? count : i + FLOAT32_GROUP;
    for (; i < end; i++) {
      uint64_t bits;
      memcpy(&bits, data + 8 * i, 8);
      uint32_t pattern;
      if (narrow_float(bits, &pattern) && float_key(pattern) != UINT32_MAX) {
        keys[i] = float_key(pattern);
        continue;
      }
      if (seen && bits != special)
        return 0;
      special = bits;
      seen = true;
      keys[i] = UINT32_MAX;
    }
  }

  /* A reserved key repeats the last real key for prediction. Only
     blocks with such keys need a second copy in the codes buffer. */
  uint32_t* filled = keys;
  if (seen) {
    filled = keys + count;
    uint32_t last = FLOAT32_SIGN;
    for (size_t i = 0; i < count; i++)
      filled[i] = last = keys[i] == UINT32_MAX ? last : keys[i];
  }

  /* Each candidate is a method and a stride. A sampled stride takes the
     place of the differences from the previous key: encoding both came
     to the same sizes on every array in tools/float32.md, and took up
     to 29% longer to write. */
  uint32_t candidates[2 + RWS_FLOAT32_MAX_STRIDES][2];
  unsigned tried = 0;
  if (try_keys) {
    candidates[tried][0] = FLOAT32_KEYS;
    candidates[tried++][1] = 0;
  }
  bool stridden = search != RWS_SKIP && strides->count > 0;
  uint32_t sampled = stridden && search == RWS_SAMPLE ? sample_strides(keys, filled, count, strides) : 0;
  candidates[tried][0] = sampled ? FLOAT32_STRIDE : FLOAT32_DIFFERENCES;
  candidates[tried++][1] = sampled ? sampled : 1;
  for (unsigned j = 0; stridden && search == RWS_FULL && j < strides->count; j++) {
    if (strides->strides[j] >= count)
      continue;
    candidates[tried][0] = FLOAT32_STRIDE;
    candidates[tried++][1] = strides->strides[j];
  }

  /* The lattice goes first: where it holds, a frame of what follows
     seldom fits in what is left, and stops early. Its numbers are
     where the differences below go, and the keys stay as they are. */
  size_t best = n < limit ? n : limit;
  /* Zstandard can fail to end a frame in a buffer that the frame just
     fits. After a lattice, which is small where the differences are,
     that would keep a lattice a few bytes larger than them, so a frame
     gets room past the size to beat. Without a lattice there is none,
     and the sizes are those of earlier builds. */
  size_t room = 0;
  /* A caller that asks what the block takes without a lattice has the
     others encoded as if there were none: 'other' is their best, and
     what each of them has to come under. */
  size_t other = best;
  bool apart = false;
  if (try_lattice) {
    size_t size = encode_lattice(w, data, count, keys, special, strides, best, dest, scratch);
    if (size) {
      best = size;
      apart = plain != NULL;
      room = n - best < FLOAT32_FRAME_ROOM ? n - best : FLOAT32_FRAME_ROOM;
    }
  }

  /* Differences and their four byte planes each take half a block. */
  uint32_t* differences = (uint32_t*) w->wholes;
  uint8_t* planes = (uint8_t*) (differences + count);
  for (unsigned c = 0; c < tried; c++) {
    uint32_t method = candidates[c][0], stride = candidates[c][1];
    bool reserved = false;
    if (method != FLOAT32_KEYS) {
      /* Start at +0, then predict from the previous element until
         there is a key a whole stride back. */
      uint32_t zero = FLOAT32_SIGN;
      reserved = float32_differences(keys, &zero, 1, differences);
      reserved |= float32_differences(keys + 1, filled, stride - 1, differences + 1);
      reserved |= float32_differences(keys + stride, filled, count - stride, differences + stride);
    }
    if (reserved) {
      /* Only a difference of 2^31 takes the reserved code, so the
         differences that the sampled stride displaced may still fit. */
      if (method == FLOAT32_STRIDE && stride == sampled) {
        candidates[tried][0] = FLOAT32_DIFFERENCES;
        candidates[tried++][1] = 1;
      }
      continue;
    }

    const uint32_t* codes = method == FLOAT32_KEYS ? keys : differences;
    rws_shuffle((const uint8_t*) codes, planes, 4 * count, 4);
    size_t header = method == FLOAT32_STRIDE ? FLOAT32_STRIDE_HEADER : FLOAT32_HEADER;
    size_t used = header;
    size_t budget = apart ? other : best;
    size_t capacity = apart ? other : best + room;
    for (unsigned j = 0; j < 4 && used < budget; j++) {
      size_t size = rws_zstd_compress(w->encoder, planes + j * count, count, scratch + used, capacity - used);
      used = size ? used + size : budget;
    }
    if (apart && used < other)
      other = used;
    if (used < best) {
      dest[0] = (uint8_t) method;
      memcpy(dest + 1, &special, 8);
      if (method == FLOAT32_STRIDE)
        memcpy(dest + FLOAT32_HEADER, &stride, 4);
      memcpy(dest + header, scratch + header, used - header);
      best = used;
    }
  }
  if (plain != NULL)
    *plain = apart && other < n && other < limit ? other : 0;
  return best < n && best < limit ? best : 0;
}

RWS_TAKES(planes, 4 * count) RWS_REQUIRES(i < count)
static inline uint32_t plane_code(const uint8_t* planes, size_t count, size_t i)
{
  return (uint32_t) planes[i] | (uint32_t) planes[count + i] << 8 |
         (uint32_t) planes[2 * count + i] << 16 | (uint32_t) planes[3 * count + i] << 24;
}

/* With at least a group between the keys and their predictors, all
   lanes are independent unless a reserved code repeats the previous
   key. Check once per group so the loop can vectorize. On failure the
   caller overwrites the entire group before using any of its keys. */
static inline bool decode_float32_group(
  const uint8_t* restrict codes,
  const uint8_t* restrict predictors,
  uint8_t* restrict keys,
  uint8_t* restrict dest
) {
  uint32_t exceptional = 0;
  for (size_t i = 0; i < FLOAT32_GROUP; i++) {
    uint32_t code, base;
    memcpy(&code, codes + 4 * i, 4);
    memcpy(&base, predictors + 4 * i, 4);
    uint32_t key = base + ((code >> 1) ^ (0u - (code & 1)));
    uint32_t pattern = float_pattern(key);
    unsigned exponent = (pattern >> 23) & 0xff;
    exceptional |= (code == UINT32_MAX) | (exponent - 1 >= 254);
    uint64_t bits = widen_normal(pattern);
    RWS_STORE(keys + 4 * i, key);
    RWS_STORE(dest + 8 * i, bits);
  }
  return !exceptional;
}

/* Whether a run's offset is zero or from 2^-32 to 1 in size. Its bits
   say so wherever it is read: a comparison takes a subnormal for zero
   where those are flushed. */
static inline bool lattice_offset_allowed(const uint8_t* at)
{
  uint64_t bits;
  memcpy(&bits, at, 8);
  uint64_t size = bits & (UINT64_MAX >> 1);
  return size == 0 || (size >= UINT64_C(0x3df0000000000000) && size <= UINT64_C(0x3ff0000000000000));
}

/* The doubles of a run. Each float is zero or normal, so the processor
   widens it to what widen_float() gives, whether or not it flushes
   subnormals to zero, and a group of them at once. */
RWS_TAKES(k, 4 * count) RWS_TAKES(dest, 8 * count)
static void lattice_values(
  const uint8_t* restrict k,
  size_t count,
  double offset,
  double scale,
  uint8_t* restrict dest
) {
  size_t i = 0;
  for (; count - i >= FLOAT32_GROUP; i += FLOAT32_GROUP) {
    RWS_BOUND(8 * i + 8 * FLOAT32_GROUP <= 8 * count);
    for (size_t j = i; j < i + FLOAT32_GROUP; j++) {
      double value = (double) lattice_float(load32(k + 4 * j), offset, scale);
      RWS_STORE(dest + 8 * j, value);
    }
  }
  for (; i < count; i++) {
    double value = (double) lattice_float(load32(k + 4 * i), offset, scale);
    memcpy(dest + 8 * i, &value, 8);
  }
}

static inline uint32_t lattice_difference(uint32_t code)
{
  return (code >> 1) ^ (0u - (code & 1));
}

/*
 * The numbers of a block whose strides start with 1, or that has none.
 * An element is then the one before plus a step, and the step depends
 * only on steps a stride or more back: the one a stride back, plus the
 * one two strides back less the one at their sum. Finding the steps
 * first and adding them up after leaves one addition between an element
 * and the next, where the prediction itself has seven loads. A reserved
 * code is a step of zero. Returns whether there is one.
 */
RWS_TAKES(codes, 4 * count) RWS_TAKES(k, 4 * count)
RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 8)
static bool lattice_steps(const uint8_t* codes, size_t count, const lattice_strides* strides, uint8_t* k)
{
  size_t a = strides->count > 1 ? strides->strides[1] : 0;
  size_t b = strides->count > 2 ? strides->strides[2] : 0;
  size_t face = strides->count > 1 ? lattice_reach(strides, 2, count) : count;
  size_t cell = strides->count > 2 ? lattice_reach(strides, 3, count) : count;
  RWS_TRUSTED_BOUND(face == count || face >= a, "lattice_reach() includes the second stride in a face");
  RWS_TRUSTED_BOUND(cell == count || cell >= a + b, "lattice_reach() includes the second and third strides in a cell");

  uint32_t reserved = 0;
  size_t i = 0;
  for (; i < face; i++) {
    uint32_t code = load32(codes + 4 * i);
    uint32_t step = code == UINT32_MAX ? 0 : lattice_difference(code);
    reserved |= code == UINT32_MAX;
    memcpy(k + 4 * i, &step, 4);
  }
  for (; i < cell; i++) {
    uint32_t code = load32(codes + 4 * i);
    uint32_t step = code == UINT32_MAX ? 0 : load32(k + 4 * (i - a)) + lattice_difference(code);
    reserved |= code == UINT32_MAX;
    memcpy(k + 4 * i, &step, 4);
  }
  for (; i < count; i++) {
    RWS_BOUND(a + b <= i);
    uint32_t code = load32(codes + 4 * i);
    uint32_t before = load32(k + 4 * (i - a)) + load32(k + 4 * (i - b)) - load32(k + 4 * (i - a - b));
    uint32_t step = code == UINT32_MAX ? 0 : before + lattice_difference(code);
    reserved |= code == UINT32_MAX;
    memcpy(k + 4 * i, &step, 4);
  }

  uint32_t value = 0;
  for (i = 0; i < count; i++) {
    RWS_BOUND(4 * i + 4 <= count * 4);
    value += load32(k + 4 * i);
    memcpy(k + 4 * i, &value, 4);
  }
  return reserved != 0;
}

/* The numbers of a block with any other strides. */
RWS_TAKES(codes, 4 * count) RWS_TAKES(k, 4 * count) RWS_REQUIRES(strides->count <= LATTICE_MAX_STRIDES)
RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 8)
static bool lattice_replay(const uint8_t* codes, size_t count, const lattice_strides* strides, uint8_t* k)
{
  bool reserved = false;
  size_t i = 0;
  for (unsigned terms = 0; terms <= strides->count; terms++) {
    size_t end = terms < strides->count ? lattice_reach(strides, terms + 1, count) : count;
    for (; i < end; i++) {
      uint32_t code = load32(codes + 4 * i);
      uint32_t value;
      if (code == UINT32_MAX) {
        reserved = true;
        value = i ? load32(k + 4 * (i - 1)) : 0;
      } else {
        value = lattice_prediction(k, i, strides->strides, terms) + lattice_difference(code);
      }
      memcpy(k + 4 * i, &value, 4);
    }
  }
  return reserved;
}

RWS_TAKES(dest, 8 * count) RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 8)
RWS_REQUIRES(bytes >= FLOAT32_HEADER && bytes <= RWS_BLOCK_SIZE && bytes <= r->work_room)
RWS_REQUIRES(r->work_room >= 8 * count && r->work_room >= FLOAT32_HEADER + 2)
static void decode_lattice(rws_reader* r, size_t bytes, size_t count, uint64_t special, uint8_t* dest)
{
  RWS_BOUND(r->work_room >= bytes);
  if (!rws_has_feature(r->block_versions, RWS_VERSION_FLOAT32_LATTICE))
    rws_corrupt("invalid float32 block");
  RWS_NEED_EXACT(r, rws_exact_division());

  const uint8_t* at = r->work + FLOAT32_HEADER;
  size_t left = bytes - FLOAT32_HEADER;
  if (left < 2)
    rws_corrupt("invalid float32 lattice");
  RWS_TRUSTED_BOUND(bytes >= FLOAT32_HEADER + 2, "the function requires FLOAT32_HEADER of them, and 'left' is what is past those");
  unsigned places = at[0];
  lattice_strides strides = { { 0 }, at[1] };
  at += 2;
  left -= 2;
  if (places < 1 || places > LATTICE_MAX_PLACES || strides.count > LATTICE_MAX_STRIDES ||
      left < 4 * (size_t) strides.count + 1)
    rws_corrupt("invalid float32 lattice");

  RWS_GHOST(unsigned n_strides = strides.count;)
  for (unsigned j = 0; j < strides.count; j++) {
    uint32_t stride = load32(at + 4 * j);
    if (stride < 1 || stride >= count || (j && stride <= strides.strides[j - 1]))
      rws_corrupt("invalid float32 lattice");
    strides.strides[j] = stride;
    RWS_TRUSTED_BOUND(strides.count == n_strides, "a stride is stored in its own place, which is before the count");
  }
  /* Those are the differences that no strides give. */
  if (strides.count == 1 && strides.strides[0] == 1)
    rws_corrupt("invalid float32 lattice");
  at += 4 * strides.count;
  left -= 4 * strides.count;
  RWS_BOUND(RWS_ROOM(at) >= left);

  unsigned n_runs = *at++;
  left--;
  if (n_runs < 1 || left <= LATTICE_RUN_BYTES * (size_t) n_runs)
    rws_corrupt("invalid float32 lattice");

  /* The frames go where these are, so keep the runs elsewhere. */
  lattice_run runs[LATTICE_MAX_RUNS];
  size_t covered = 0;
  for (unsigned j = 0; j < n_runs; j++) {
    RWS_BOUND(left > LATTICE_RUN_BYTES * (size_t) (n_runs - j));
    RWS_BOUND(RWS_ROOM(at) >= left);
    runs[j].length = load32(at);
    memcpy(&runs[j].offset, at + 4, 8);
    if (runs[j].length < 1 || runs[j].length > count - covered || !lattice_offset_allowed(at + 4))
      rws_corrupt("invalid float32 lattice");
    covered += runs[j].length;
    at += LATTICE_RUN_BYTES;
    left -= LATTICE_RUN_BYTES;
  }
  if (covered != count)
    rws_corrupt("invalid float32 lattice");

  uint8_t* planes = (uint8_t*) r->codes;
  if (!rws_zstd_decompress(r->decoder, at, left, planes, 4 * count))
    rws_corrupt("invalid float32 frame");

  /* As in rws_decode_float32(), the numbers and the codes take the
     place of the frames, four bytes each for an element. */
  uint8_t* k = r->work;
  uint8_t* codes = k + 4 * count;
  rws_unshuffle(planes, codes, 4 * count, 4);

  bool reserved = strides.count == 0 || strides.strides[0] == 1 ?
    lattice_steps(codes, count, &strides, k) :
    lattice_replay(codes, count, &strides, k);

  double scale = lattice_scales[places];
  size_t start = 0;
  for (unsigned j = 0; j < n_runs; j++) {
    RWS_BOUND(start <= count);
    RWS_TRUSTED_BOUND(start + runs[j].length <= count, "the loop over the runs above stops unless their lengths add up to 'count'");
    lattice_values(k + 4 * start, runs[j].length, runs[j].offset, scale, dest + 8 * start);
    start += runs[j].length;
  }

  for (size_t i = 0; reserved && i < count; i++) {
    if (load32(codes + 4 * i) == UINT32_MAX)
      memcpy(dest + 8 * i, &special, 8);
  }
}

void rws_decode_float32(rws_reader* r, size_t bytes, size_t n, uint8_t* dest)
{
  size_t count = n / 8;
  unsigned method = r->work[0];
  size_t header = method == FLOAT32_STRIDE ? FLOAT32_STRIDE_HEADER : FLOAT32_HEADER;
  if (bytes <= header || method > FLOAT32_LATTICE ||
      (method == FLOAT32_STRIDE && !rws_has_feature(r->block_versions, RWS_VERSION_FLOAT32_STRIDES)))
    rws_corrupt("invalid float32 block");

  /* Only one double can stand for the reserved code. */
  uint64_t special;
  memcpy(&special, r->work + 1, 8);
  uint32_t pattern;
  if (narrow_float(special, &pattern) && float_key(pattern) != UINT32_MAX)
    rws_corrupt("invalid float32 block");
  if (method == FLOAT32_LATTICE) {
    decode_lattice(r, bytes, count, special, dest);
    return;
  }

  /* A stride of 1 is that of the previous key's differences. */
  uint32_t stride = 1;
  if (method == FLOAT32_STRIDE) {
    memcpy(&stride, r->work + FLOAT32_HEADER, 4);
    if (stride < 2 || stride >= count)
      rws_corrupt("invalid float32 block");
  }

  uint8_t* planes = (uint8_t*) r->codes;
  if (!rws_zstd_decompress(r->decoder, r->work + header, bytes - header, planes, 4 * count))
    rws_corrupt("invalid float32 frame");

  /* The frames are no longer needed. Keys and unshuffled codes take
     four bytes each per element, together exactly the output size.
     Only unshuffle when a whole group can use independent predictors.
     Then the scalar prefix, replay and tail can use those codes too. */
  uint8_t* keys = r->work;
  uint8_t* codes = NULL;
  if (stride >= FLOAT32_GROUP && count - stride >= FLOAT32_GROUP) {
    codes = keys + 4 * count;
    rws_unshuffle(planes, codes, 4 * count, 4);
  }

  /* The first stride uses the previous key. For short strides and
     the other methods the scalar loop handles the entire block. */
  uint32_t previous = FLOAT32_SIGN;
  size_t i = 0;
  size_t end = codes ? stride : count;
  for (;;) {
    RWS_BOUND(end <= count);
    for (; i < end; i++) {
      RWS_BOUND(8 * end <= n);
      RWS_BOUND(8 * i + 8 <= 8 * end);
      uint32_t code;
      if (codes)
        memcpy(&code, codes + 4 * i, 4);
      else
        code = plane_code(planes, count, i);
      uint64_t bits = special;
      if (code != UINT32_MAX) {
        uint32_t key = code;
        if (method != FLOAT32_KEYS) {
          uint32_t base = previous;
          if (method == FLOAT32_STRIDE && i >= stride)
            memcpy(&base, keys + 4 * (i - stride), 4);
          key = base + ((code >> 1) ^ (0u - (code & 1)));
          previous = key;
        }
        bits = widen_float(float_pattern(key));
      }
      if (method == FLOAT32_STRIDE)
        memcpy(keys + 4 * i, &previous, 4);
      memcpy(dest + 8 * i, &bits, 8);
    }
    if (i == count)
      return;

    for (; count - i >= FLOAT32_GROUP; i += FLOAT32_GROUP) {
      RWS_BOUND(i >= stride);
      RWS_BOUND(8 * i + 8 * FLOAT32_GROUP <= n);
      if (!decode_float32_group(codes + 4 * i, keys + 4 * (i - stride), keys + 4 * i, dest + 8 * i))
        break;
    }
    memcpy(&previous, keys + 4 * (i - 1), 4);
    end = count;
  }
}

/* The first whole number, the minimum adjacent difference, bits per
   difference, exponent, and whether the top code is reserved for NA. */
#define DELTA_HEADER 19

/* How many differences to look at between two checks of their range. A
   constant that is a multiple of four lets GCC vectorize the reductions
   at -O2. */
#define DELTA_GROUP 256

/* The range of any subset of differences is a lower bound on the
   range we must encode. The block header will add to this cost. */
static bool delta_fits(size_t count, uint64_t range, size_t budget)
{
  return range <= UINT32_MAX && DELTA_HEADER + rws_packed_size(count - 1, bits_for(range)) < budget;
}

/* Checks the range of the differences so far, after each group of them. */
static bool group_fits(rws_diagnostics* stats, size_t count, uint64_t range, size_t budget)
{
  if (stats != NULL)
    stats->values[RWS_STAT_delta_groups]++;
  return delta_fits(count, range, budget);
}

/* Only the balanced sample requires a minimum number of pairs and
   a minimum saving. Missing values can hide differences in either mode. */
static bool promising_deltas(const uint8_t* data, size_t count, size_t best, bool full)
{
  const size_t samples = 24;
  /* Require enough pairs. At a bit per value or less there is little left to save. */
  if (!full && (count < 2 * samples || best <= count / 8))
    return false;

  size_t used = 0;
  int64_t low = INT64_MAX, high = INT64_MIN;
  for (size_t i = 0; i < samples; i++) {
    int32_t pair[2];
    memcpy(pair, data + 4 * (i * count / samples), sizeof(pair));
    if (pair[0] == NA_INTEGER || pair[1] == NA_INTEGER)
      continue;
    int64_t diff = (int64_t) pair[1] - pair[0];
    low = diff < low ? diff : low;
    high = diff > high ? diff : high;
    used++;
  }
  if (full)
    return used < 2 || delta_fits(count, (uint64_t) (high - low), best);
  if (used < samples / 2)
    return false;

  /* Require an estimated saving of at least one eighth. */
  unsigned bits = bits_for((uint64_t) (high - low));
  return DELTA_HEADER + rws_packed_size(count - 1, bits) <= best * 7 / 8;
}

/* Load each integer separately. An eight-byte load at a four-byte
   stride prevents GCC from vectorizing the adjacent differences. */
static inline int32_t delta_integer(const uint8_t* data, size_t i)
{
  int32_t value;
  memcpy(&value, data + 4 * i, sizeof(value));
  return value;
}

#if defined(__x86_64__) && !defined(__SSE4_2__)

/* SSE2 cannot compare packed signed 64-bit integers. Two doubles hold
   both the 32-bit inputs and their 33-bit differences exactly. */
static inline __m128d delta_pair(const uint8_t* data)
{
  __m128i pair = _mm_setzero_si128();
  memcpy(&pair, data, 8);
  return _mm_cvtepi32_pd(pair);
}

/* Keep two independent reductions over four differences at a time.
   Each step reads five integers and shares the last with the next. */
static void wide_delta_range(const uint8_t* data, int64_t* low, int64_t* high)
{
  __m128d lo0 = _mm_set1_pd(INFINITY), lo1 = lo0;
  __m128d hi0 = _mm_set1_pd(-INFINITY), hi1 = hi0;
  for (size_t i = 0; i < DELTA_GROUP; i += 4) {
    const uint8_t* p = data + 4 * i;
    __m128d a = _mm_sub_pd(delta_pair(p + 4), delta_pair(p));
    __m128d b = _mm_sub_pd(delta_pair(p + 12), delta_pair(p + 8));
    lo0 = _mm_min_pd(lo0, a);
    hi0 = _mm_max_pd(hi0, a);
    lo1 = _mm_min_pd(lo1, b);
    hi1 = _mm_max_pd(hi1, b);
  }

  double min[2], max[2];
  _mm_storeu_pd(min, _mm_min_pd(lo0, lo1));
  _mm_storeu_pd(max, _mm_max_pd(hi0, hi1));
  int64_t least = (int64_t) (min[0] < min[1] ? min[0] : min[1]);
  int64_t most = (int64_t) (max[0] > max[1] ? max[0] : max[1]);
  *low = least < *low ? least : *low;
  *high = most > *high ? most : *high;
}

#endif

/* Without NAs, a plan of at most 31 bits bounds the span by INT32_MAX,
   so every difference fits in a signed 32-bit lane. Otherwise widen
   before subtracting. */
static inline void delta_range(
  const uint8_t* data,
  size_t pairs,
  bool narrow,
  int64_t* low,
  int64_t* high
) {
  if (narrow) {
    int32_t min = INT32_MAX, max = INT32_MIN;
    for (size_t i = 0; i < pairs; i++) {
      int32_t diff = delta_integer(data, i + 1) - delta_integer(data, i);
      min = diff < min ? diff : min;
      max = diff > max ? diff : max;
    }
    *low = min < *low ? min : *low;
    *high = max > *high ? max : *high;
  } else {
    int64_t min = *low, max = *high;
    for (size_t i = 0; i < pairs; i++) {
      int64_t diff = (int64_t) delta_integer(data, i + 1) - delta_integer(data, i);
      min = diff < min ? diff : min;
      max = diff > max ? diff : max;
    }
    *low = min;
    *high = max;
  }
}

/* The range of the differences of integers without NAs. The range so far
   can only grow, so it often shows early on that the block cannot win:
   returns false without reading the rest of it. */
static bool integer_deltas(
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t count,
  const rws_packing* plan,
  size_t budget,
  int64_t* low,
  int64_t* high
) {
  *low = INT64_MAX;
  *high = INT64_MIN;

  /* Consecutive groups share the integer at their boundary. */
  size_t pairs = count - 1;
  size_t i = 0;
  for (; i + DELTA_GROUP <= pairs; i += DELTA_GROUP) {
#if defined(__x86_64__) && !defined(__SSE4_2__)
    if (plan->bits == 32)
      wide_delta_range(data + 4 * i, low, high);
    else
#endif
      delta_range(data + 4 * i, DELTA_GROUP, plan->bits < 32, low, high);
    if (!group_fits(stats, count, (uint64_t) (*high - *low), budget))
      return false;
  }

  if (i == pairs)
    return true;
  delta_range(data + 4 * i, pairs - i, false, low, high);
  return group_fits(stats, count, (uint64_t) (*high - *low), budget);
}

/* Each offset fits in 32 bits, so unsigned subtraction gives its exact bits. */
static inline void delta_codes(
  const uint8_t* restrict data,
  size_t pairs,
  uint32_t low,
  uint32_t* restrict codes
) {
  for (size_t i = 0; i < pairs; i++)
    codes[i] = (uint32_t) delta_integer(data, i + 1) - (uint32_t) delta_integer(data, i) - low;
}

/* Rule out a double block only if no exact scale could win. The full
   scan still chooses the first scale that represents every value. */
static bool possible_decimal_deltas(const uint8_t* data, size_t count, size_t budget)
{
  const size_t samples = 16;
  unsigned max = rws_exact_division() ? RWS_MAX_EXPONENT : 0;
  for (unsigned exponent = 0; exponent <= max; exponent++) {
    int64_t low = INT64_MAX, high = INT64_MIN;
    size_t i = 0;
    for (; i < samples; i++) {
      double pair[2];
      memcpy(pair, data + 8 * (i * count / samples), sizeof(pair));
      int64_t x, y;
      if (!as_decimal(pair[0], exponent, &x) || !as_decimal(pair[1], exponent, &y))
        break;
      int64_t diff = y - x;
      low = diff < low ? diff : low;
      high = diff > high ? diff : high;
      if (high - low > UINT32_MAX)
        break;
    }
    if (i == samples && delta_fits(count, (uint64_t) (high - low), budget))
      return true;
  }
  return false;
}

/* Leaves in 'wholes' the values at the first decimal scale that holds all
   of them, and finds the range of their differences. Returns false once a
   value has no scale, or the differences so far are too wide to win. */
static bool decimal_deltas(
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t count,
  size_t budget,
  int64_t* restrict wholes,
  unsigned* exponent,
  int64_t* low,
  int64_t* high
) {
  unsigned max = rws_exact_division() ? RWS_MAX_EXPONENT : 0;
  *exponent = 0;
  *low = INT64_MAX;
  *high = INT64_MIN;

  size_t done = 0;
  while (done < count) {
    RWS_BOUND(*exponent <= RWS_MAX_EXPONENT);
    /* The first group of differences needs one more value. */
    size_t end = done == 0 ? DELTA_GROUP + 1 : done + DELTA_GROUP;
    end = end < count ? end : count;
    size_t i = done;
    double x = 0;
    for (; i < end; i++) {
      memcpy(&x, data + 8 * i, 8);
      if (!as_decimal(x, *exponent, &wholes[i]))
        break;
    }

    /* Start again at the first larger scale that holds this value. NA,
       a negative zero and other special doubles have none, and send the
       block back to the ordinary encodings. */
    if (i < end) {
      int64_t whole;
      do {
        if (++*exponent > max)
          return false;
      } while (!as_decimal(x, *exponent, &whole));
      *low = INT64_MAX;
      *high = INT64_MIN;
      done = 0;
      continue;
    }

    /* A larger scale multiplies all of these differences, so what is too
       wide at this one is too wide at every later one. Both operands lie
       in [-2^53, 2^53]. */
    for (i = done == 0 ? 1 : done; i < end; i++) {
      RWS_BOUND(i >= 1 && i < count);
      int64_t diff = wholes[i] - wholes[i - 1];
      *low = diff < *low ? diff : *low;
      *high = diff > *high ? diff : *high;
    }
    if (!group_fits(stats, count, (uint64_t) (*high - *low), budget))
      return false;
    done = end;
  }
  return true;
}

size_t rws_encode_delta(
  rws_block_workspace* w,
  rws_diagnostics* stats,
  rws_search search,
  const uint8_t* data,
  size_t n,
  unsigned width,
  const rws_packing* plan,
  size_t best,
  uint8_t* dest
)
{
  size_t count = n / width;
  /* Only a full search skips work on the strength of the size bound.
     The balanced sample uses 'best' for its savings target instead. */
  size_t budget = search == RWS_FULL ? best : n;
  if (search != RWS_FULL)
    stats = NULL;
  if (width == 4 && !promising_deltas(data, count, best, search == RWS_FULL))
    return skip_trial(stats, RWS_STAT_delta_scan_skipped);

  unsigned exponent = 0;
  int64_t first = 0, low = 0, high = 0;
  bool missing = false;
  if (width == 8) {
    if (search == RWS_SAMPLE || !possible_decimal_deltas(data, count, budget))
      return skip_trial(stats, RWS_STAT_delta_scan_skipped);

    /* Subtraction is on exact integers only. */
    if (!decimal_deltas(stats, data, count, budget, w->wholes, &exponent, &low, &high))
      return skip_trial(stats, RWS_STAT_delta_codes_skipped);

    first = w->wholes[0];
    for (size_t i = 1; i < count; i++)
      w->codes[i - 1] = (uint32_t) (w->wholes[i] - w->wholes[i - 1] - low);
  } else if (plan && plan->n_special == 0 && count > 1) {
    if (!integer_deltas(stats, data, count, plan, budget, &low, &high))
      return skip_trial(stats, RWS_STAT_delta_codes_skipped);

    first = delta_integer(data, 0);
    delta_codes(data, count - 1, (uint32_t) low, w->codes);
  } else {
    for (int pass = 0; pass < 2; pass++) {
      int64_t previous = 0;
      bool any = false;
      for (size_t i = 0; i < count; i++) {
        if (!pass && i % DELTA_GROUP == 1 && i != 1 &&
            !group_fits(stats, count, (uint64_t) (high - low) + missing, budget))
          return skip_trial(stats, RWS_STAT_delta_codes_skipped);

        int32_t value = delta_integer(data, i);
        if (value == NA_INTEGER) {
          if (i == 0)
            return 0;
          missing = true;
          if (pass)
            w->codes[i - 1] = code_mask(bits_for((uint64_t) (high - low) + 1));
          continue;
        }
        if (i == 0) {
          first = previous = value;
          continue;
        }
        int64_t diff = value - previous;
        previous = value;
        if (pass) {
          w->codes[i - 1] = (uint32_t) (diff - low);
        } else {
          low = !any || diff < low ? diff : low;
          high = !any || diff > high ? diff : high;
          any = true;
        }
      }
      if (!pass && !group_fits(stats, count, (uint64_t) (high - low) + missing, budget))
        return skip_trial(stats, RWS_STAT_delta_codes_skipped);
    }
  }

  unsigned bits = bits_for((uint64_t) (high - low) + missing);
  size_t bytes = DELTA_HEADER + rws_packed_size(count - 1, bits);
  if (bytes >= n)
    return 0;
  memcpy(dest, &first, 8);
  memcpy(dest + 8, &low, 8);
  dest[16] = (uint8_t) bits;
  dest[17] = (uint8_t) exponent;
  dest[18] = (uint8_t) missing;
  pack_codes(w->codes, count - 1, bits, dest + DELTA_HEADER);
  return bytes;
}

void rws_decode_delta(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  size_t count = n / width;
  if (bytes < DELTA_HEADER)
    rws_corrupt("invalid delta header");
  unsigned bits = r->work[16], exponent = r->work[17], missing = r->work[18];
  if (bits > 32 || bytes != DELTA_HEADER + rws_packed_size(count - 1, bits) ||
      exponent > RWS_MAX_EXPONENT || (exponent && width == 4) ||
      missing > 1 || (missing && (width == 8 || bits == 0)))
    rws_corrupt("invalid delta packing");
  if (exponent)
    RWS_NEED_EXACT(r, rws_exact_division());

  int64_t value, low;
  RWS_BOUND(r->work_room >= DELTA_HEADER);
  memcpy(&value, r->work, 8);
  memcpy(&low, r->work + 8, 8);
  int64_t limit = width == 4 ? INT32_MAX : (int64_t) RWS_WHOLE_LIMIT;
  if (low < -2 * limit || low > 2 * limit)
    rws_corrupt("invalid delta minimum");

  unpack_codes(r->work + DELTA_HEADER, count - 1, bits, r->codes);
  for (size_t i = 0; i < count; i++) {
    if (i != 0) {
      uint32_t code = r->codes[i - 1];
      if (missing && code == code_mask(bits)) {
        int32_t na = NA_INTEGER;
        memcpy(dest + i * width, &na, 4);
        continue;
      }
      value += low + code;
    }
    if (value < -limit || value > limit)
      rws_corrupt("delta outside numeric range");
    if (width == 4) {
      int32_t x = (int32_t) value;
      memcpy(dest + 4 * i, &x, 4);
    } else {
      double x = (double) value / powers_of_ten[exponent];
      memcpy(dest + 8 * i, &x, 8);
    }
  }
}

/* A fixed base, scale and bit width, followed by a 16-bit count,
   (16-bit position, original bytes) pairs, and one code per element.
   A patched element has a placeholder code of zero. */
#define PATCH_HEADER 12

RWS_RETURNS_ZERO_OR_AT_LEAST(PATCH_HEADER)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_RETURNS_AT_MOST(n)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
static size_t try_patches(rws_block_workspace* w, rws_diagnostics* stats, const uint8_t* data,
                          size_t n, unsigned width, const rws_packing* plan, size_t budget, uint8_t* dest)
{
  int64_t base = plan->base;
  unsigned exponent = plan->exponent, bits = plan->bits;
  size_t count = n / width;
  size_t packed = rws_packed_size(count, bits);
  uint16_t exceptions = 0;
  /* At least one position and its original value must follow. */
  if (PATCH_HEADER + packed + 2 + width >= budget)
    return skip_trial(stats, RWS_STAT_patch_width_skipped);
  uint8_t* next = dest + PATCH_HEADER;
  /* Past this many the exceptions alone take what is left of the budget.
     Most blocks have far more, and are given up on early. */
  size_t limit = (budget - PATCH_HEADER - packed - 1) / (2 + width);
  if (limit > RWS_PATCH_LIMIT)
    limit = RWS_PATCH_LIMIT;

  for (size_t i = 0; i < count; i++) {
    RWS_BOUND(exceptions <= limit);
    RWS_BOUND(RWS_ROOM(next) + exceptions * (2 + width) >= RWS_BLOCK_SIZE - PATCH_HEADER);
    const uint8_t* from = data + i * width;
    int64_t whole = 0;
    bool regular;
    if (width == 4) {
      int32_t value;
      memcpy(&value, from, 4);
      regular = value != NA_INTEGER;
      whole = value;
    } else {
      double value;
      memcpy(&value, from, 8);
      regular = exponent <= RWS_MAX_EXPONENT ? as_decimal(value, exponent, &whole)
                                             : on_grid(value, exponent, &whole);
    }
    uint64_t code = (uint64_t) whole - (uint64_t) base;
    if (regular && code <= code_mask(bits)) {
      w->codes[i] = (uint32_t) code;
    } else {
      if (exceptions == limit)
        return 0;
      uint16_t position = (uint16_t) i;
      memcpy(next, &position, 2);
      memcpy(next + 2, from, width);
      next += 2 + width;
      exceptions++;
      w->codes[i] = 0;
    }
  }
  size_t size = PATCH_HEADER + (size_t) exceptions * (2 + width) + packed;
  if (!exceptions || size >= n || size >= budget)
    return 0;
  memcpy(dest, &base, 8);
  dest[8] = (uint8_t) exponent;
  dest[9] = (uint8_t) bits;
  memcpy(dest + 10, &exceptions, 2);
  pack_codes(w->codes, count, bits, next);
  return size;
}

size_t rws_encode_patches(rws_block_workspace* w, rws_diagnostics* stats, const uint8_t* data,
                          size_t n, unsigned width, const rws_packing* grid, size_t budget, uint8_t* dest)
{
  /* Use several disjoint hints, then compare a narrow range and one
     with extra space on either side. Cost includes every exception. */
  rws_packing hint = { 0 };
  hint.bits = 33;
  for (size_t k = 0; k < 8; k++) {
    rws_packing sample = { 0 };
    const uint8_t* from = data + k * (n / width / 8) * width;
    if (rws_pack_plan(from, 64 * width, width, &sample, w->wholes) && sample.bits < hint.bits)
      hint = sample;
  }
  if (hint.bits >= 32)
    return grid ? try_patches(w, stats, data, n, width, grid, budget, dest) : 0;

  size_t narrow = try_patches(w, stats, data, n, width, &hint, budget, dest);
  int64_t limit = width == 4 ? INT32_MAX : (int64_t) RWS_WHOLE_LIMIT;
  hint.base -= ((int64_t) 1 << hint.bits) / 2;
  if (hint.base < -limit)
    hint.base = -limit;
  hint.bits++;
  uint8_t* wider = (uint8_t*) w->wholes;
  size_t wide = try_patches(w, stats, data, n, width, &hint, narrow ? narrow : budget, wider);
  if (wide) {
    memcpy(dest, wider, wide);
    narrow = wide;
  }
  if (grid) {
    size_t size = try_patches(w, stats, data, n, width, grid, narrow ? narrow : budget, wider);
    if (size) {
      memcpy(dest, wider, size);
      return size;
    }
  }
  return narrow;
}

void rws_decode_patches(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  if (bytes < PATCH_HEADER)
    rws_corrupt("invalid patch header");
  int64_t base;
  uint16_t exceptions;
  RWS_BOUND(r->work_room >= PATCH_HEADER);
  memcpy(&base, r->work, 8);
  unsigned exponent = r->work[8], bits = r->work[9];
  memcpy(&exceptions, r->work + 10, 2);
  size_t count = n / width;
  size_t offset = PATCH_HEADER + exceptions * (2 + width);
  int64_t limit = width == 4 ? INT32_MAX : (int64_t) RWS_WHOLE_LIMIT;
  if (base < -limit || base > limit || bits > 32 || exponent > RWS_MAX_GRID ||
      (exponent > RWS_MAX_EXPONENT && !rws_has_feature(r->block_versions, RWS_VERSION_GRID)) ||
      (exponent && width == 4) ||
      !exceptions || exceptions > RWS_PATCH_LIMIT || exceptions > count ||
      bytes != offset + rws_packed_size(count, bits))
    rws_corrupt("invalid patch parameters");
  if (exponent)
    RWS_NEED_EXACT(r, rws_exact_division());

  unpack_codes(r->work + offset, count, bits, r->codes);
  for (size_t i = 0; i < count; i++) {
    int64_t whole = base + r->codes[i];
    if (whole > limit)
      rws_corrupt("invalid patched value");
    if (width == 4) {
      int32_t value = (int32_t) whole;
      RWS_STORE(dest + i * sizeof(value), value);
    } else {
      double value = exponent <= RWS_MAX_EXPONENT ? (double) whole / powers_of_ten[exponent]
                                                  : grid_value((double) whole, exponent);
      RWS_STORE(dest + i * sizeof(value), value);
    }
  }
  size_t previous = 0;
  const uint8_t* next = r->work + PATCH_HEADER;
  for (size_t i = 0; i < exceptions; i++, next += 2 + width) {
    uint16_t position;
    memcpy(&position, next, 2);
    if (position >= count || (i && position <= previous) || r->codes[position] != 0)
      rws_corrupt("invalid patch position");
    memcpy(dest + position * width, next + 2, width);
    previous = position;
  }
}

/* ---- packing: a decimal scale per double ---- */

/* Every power up to 10^22 is an exact binary64 integer. A negative
   exponent divides by the corresponding integer, a positive one
   multiplies. The next code introduces an exceptional bit pattern. */
#define SCALES_HEADER 7

/* The writer goes through a block in passes, each over every 37th value: a
   prime that data are seldom arranged by, as they are by the 31 days of a
   month. After any of them, a block with RWS_PATCH_LIMIT exceptions in random
   places has shown its share of those, with a standard deviation of at most
   16. The slack is three times that. */
#define SCALE_PASSES 37
#define SCALE_SLACK 48

static const double scale_powers[RWS_SCALE_LIMIT + 1] = {
  1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
  1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

/* In an unsigned note, the powers from -RWS_SCALE_LIMIT to -1 are the largest integers. */
RWS_REQUIRES(power <= RWS_SCALE_LIMIT || power >= 0 - RWS_SCALE_LIMIT)
static double at_scale(int32_t digits, int power)
{
  return power < 0 ? digits / scale_powers[-power] : digits * scale_powers[power];
}

/* Look for the coarsest exact scale. A match stays exact at a finer
   scale until the digits overflow: the exact real quantity rounded by
   the reader is unchanged. At this precision the nearest candidate
   integer is unambiguous. Only a bitwise match is ever accepted. */
static bool short_decimal(const uint8_t* from, int32_t* digits, uint8_t* scale)
{
  double x;
  memcpy(&x, from, 8);
  int low = -RWS_SCALE_LIMIT, high = RWS_SCALE_LIMIT;
  bool found = false;
  while (low <= high) {
    int power = low + (high - low) / 2;
    double shifted = power < 0 ? x * scale_powers[-power] : x / scale_powers[power];
    if (!(fabs(shifted) <= RWS_WHOLE_LIMIT)) {
      low = power + 1;
      continue;
    }
    int64_t rounded = nearest_whole(shifted);
    if (rounded < INT32_MIN || rounded > INT32_MAX) {
      low = power + 1;
      continue;
    }
    int32_t whole = (int32_t) rounded;
    double back = at_scale(whole, power);
    if (memcmp(&back, from, 8) != 0) {
      high = power - 1;
      continue;
    }
    *digits = whole;
    *scale = (uint8_t) (power + RWS_SCALE_LIMIT);
    found = true;
    low = power + 1;
  }
  return found;
}

static inline bool decimal_digits(const rws_decimals* cache, const uint8_t* from, int32_t* digits, uint8_t* scale)
{
  if (!cache->values)
    return short_decimal(from, digits, scale);

  rws_decimal* value = cache->values + cache->index[(from - cache->data) / 8];
  if (!value->scale) {
    if (cache->stats)
      cache->stats->decimal_conversions++;
    uint8_t code;
    value->scale = short_decimal(from, &value->digits, &code) ? code + 1 : RWS_SCALE_EXCEPTION + 1;
  }
  *scale = value->scale - 1;
  *digits = value->digits;
  return *scale != RWS_SCALE_EXCEPTION;
}

/* Signed 32-bit minimum, one byte for the bit width, 16-bit count
   and the original bytes of exceptions in encounter order. Separate
   Zstandard frames hold packed digit offsets (if any) and a byte per
   scale. A sentinel scale consumes an exception and has offset zero. */
size_t rws_encode_scales(rws_block_workspace* w, const uint8_t* data, size_t n, uint8_t* dest)
{
  size_t count = n / 8;
  if (!rws_exact_division())
    return 0;
  unsigned misses = 0;
  for (size_t i = 0; i < 32; i++) {
    RWS_BOUND(i * count <= 31 * count);
    RWS_BOUND(32 * (i * count / 32) <= 31 * count);
    int32_t digits;
    uint8_t scale;
    if (!decimal_digits(&w->decimals, data + 8 * (i * count / 32), &digits, &scale) && ++misses > 3)
      return 0;
  }

  /* Reserve up to four bytes per packed offset before the scales. The
     passes make what was seen so far a sample of the whole block, which
     gives one with too many exceptions away after a few hundred values. */
  uint8_t* scales = (uint8_t*) w->wholes + 4 * count;
  uint16_t exceptions = 0;
  int32_t min = INT32_MAX, max = INT32_MIN;
  for (size_t pass = 0; pass < SCALE_PASSES; pass++) {
    size_t allowed = (pass + 1) * RWS_PATCH_LIMIT / SCALE_PASSES + SCALE_SLACK;
    if (allowed > RWS_PATCH_LIMIT)
      allowed = RWS_PATCH_LIMIT;

    for (size_t i = pass; i < count; i += SCALE_PASSES) {
      int32_t digits;
      if (decimal_digits(&w->decimals, data + 8 * i, &digits, &scales[i])) {
        min = digits < min ? digits : min;
        max = digits > max ? digits : max;
        w->codes[i] = (uint32_t) digits;
      } else {
        if (exceptions == allowed)
          return 0;
        exceptions++;
        scales[i] = RWS_SCALE_EXCEPTION;
      }
    }
  }

  size_t header = SCALES_HEADER + 8 * exceptions;
  if (min > max || header >= n)
    return 0;
  uint8_t* exception = dest + SCALES_HEADER;
  RWS_GHOST(size_t copied = 0;)
  for (size_t i = 0; i < count; i++) {
    RWS_BOUND(RWS_ROOM(exception) + 8 * copied >= RWS_BLOCK_SIZE - SCALES_HEADER);
    if (scales[i] == RWS_SCALE_EXCEPTION) {
      RWS_TRUSTED_BOUND(copied < exceptions, "the passes above counted each RWS_SCALE_EXCEPTION that they left in 'scales'");
      memcpy(exception, data + 8 * i, 8);
      exception += 8;
      RWS_GHOST(copied++;)
      w->codes[i] = 0;
    } else {
      w->codes[i] -= (uint32_t) min;
    }
  }
  unsigned bits = bits_for((uint64_t) ((int64_t) max - min));
  size_t packed = rws_packed_size(count, bits);
  pack_codes(w->codes, count, bits, scales - packed);
  size_t bytes = 0;
  if (packed) {
    bytes = rws_zstd_compress(w->encoder, scales - packed, packed, dest + header, n - header);
    if (!bytes)
      return 0;
  }
  size_t offset = header + bytes;
  size_t last = rws_zstd_compress(w->encoder, scales, count, dest + offset, n - offset);
  if (!last)
    return 0;

  memcpy(dest, &min, 4);
  dest[4] = (uint8_t) bits;
  memcpy(dest + 5, &exceptions, 2);
  return offset + last;
}

void rws_decode_scales(rws_reader* r, size_t bytes, size_t n, uint8_t* dest)
{
  RWS_BOUND(r->work_room >= RWS_PACK_SLACK);
  RWS_NEED_EXACT(r, rws_exact_division());
  if (bytes < SCALES_HEADER)
    rws_corrupt("invalid scale header");
  int32_t min;
  uint16_t exceptions;
  memcpy(&min, r->work, 4);
  unsigned bits = r->work[4];
  memcpy(&exceptions, r->work + 5, 2);
  size_t header = SCALES_HEADER + 8 * exceptions;
  size_t count = n / 8;
  if (bits > 32 || exceptions > RWS_PATCH_LIMIT || exceptions > count || header >= bytes ||
      count < RWS_PACK_SLACK)
    rws_corrupt("invalid scale parameters");

  /* Offsets and scales fit in five bytes per element. Decode them
     into the output buffer and retain both in the codes buffer while
     rebuilding the doubles. The scales supply unpack_bits()'s slack. */
  size_t packed = rws_packed_size(count, bits);
  if (!rws_zstd_decompress(r->decoder, r->work + header, bytes - header, dest, packed + count))
    rws_corrupt("invalid scale stream");
  unpack_codes(dest, count, bits, r->codes);
  uint8_t* scales = (uint8_t*) (r->codes + count);
  memcpy(scales, dest + packed, count);

  size_t used = 0;
  for (size_t i = 0; i < count; i++) {
    RWS_BOUND(used <= exceptions);
    RWS_TRUSTED_BOUND(r->work_room >= bytes, "the function requires it, and the bytes stored in 'dest' are none of the reader's");
    if (scales[i] == RWS_SCALE_EXCEPTION) {
      if (used == exceptions || r->codes[i] != 0)
        rws_corrupt("invalid scale exception");
      memcpy(dest + 8 * i, r->work + SCALES_HEADER + 8 * used++, 8);
    } else {
      int64_t digits = (int64_t) min + r->codes[i];
      if (scales[i] >= RWS_SCALE_EXCEPTION || digits > INT32_MAX)
        rws_corrupt("invalid scaled decimal");
      double value = at_scale((int32_t) digits, (int) scales[i] - RWS_SCALE_LIMIT);
      memcpy(dest + 8 * i, &value, 8);
    }
  }
  if (used != exceptions)
    rws_corrupt("invalid scale exception count");
}
