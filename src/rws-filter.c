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
  if (highest > UINT32_MAX)
    return false;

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
 * width, and return the number of codes that took: none at another width.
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
    return 0;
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
    return 0;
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

/*
 * Whether 'x' is exactly 'whole / 10^exponent' as a reader will compute it.
 * This is the only test of what gets packed: however 'whole' was arrived
 * at, a value that passes is read back bit for bit.
 */
static bool as_decimal(double x, unsigned exponent, int64_t* whole)
{
  double scaled = x * powers_of_ten[exponent];
  if (!(fabs(scaled) <= RWS_WHOLE_LIMIT))
    return false; /* too large, infinite, or not a number */

  /* To the nearest whole number. Adding a half to 'scaled' first would
     round the sum, which above 2^52 turns an odd number into an even
     one; the fraction of a number this size is exact. */
  int64_t rounded = (int64_t) scaled;
  double fraction = scaled - (double) rounded;
  rounded += (fraction >= 0.5) - (fraction <= -0.5);

  /* whole numbers are the common case, and need no division */
  double back = exponent == 0 ? (double) rounded : (double) rounded / powers_of_ten[exponent];
  if (memcmp(&back, &x, sizeof(x)) != 0)
    return false;

  *whole = rounded;
  return true;
}

/* The index of the special element with these bits, or 'n_special'. */
static unsigned find_special(const rws_packing* packing, uint64_t bits)
{
  unsigned j = 0;
  while (j < packing->n_special && packing->special[j] != bits)
    j++;

  return j;
}

/* Leaves in 'wholes' the whole number of each regular element. */
static bool plan_doubles(const uint8_t* data, size_t count, rws_packing* packing, int64_t* wholes)
{
  unsigned max_exponent = RWS_EXACT_DIVISION ? RWS_MAX_EXPONENT : 0;
  unsigned exponent = 0;
  int64_t min = 0;
  int64_t max = 0;
  bool any_regular = false;

  packing->n_special = 0;
  for (size_t i = 0; i < count; i++) {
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
      if (packing->n_special == RWS_MAX_SPECIAL)
        return false;

      packing->special[packing->n_special++] = bits;
      continue;
    }

    /* The elements seen so far are the same numbers over a higher power of
       ten. They need no second test: as long as the larger whole number is
       still exact, it is a division of the same two quantities, and so has
       the same result. */
    if (needed > exponent) {
      int64_t factor = (int64_t) powers_of_ten[needed - exponent];
      if (min < -(int64_t) RWS_WHOLE_LIMIT / factor || max > (int64_t) RWS_WHOLE_LIMIT / factor)
        return false;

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

  packing->base = min;
  packing->exponent = (uint8_t) exponent;
  return set_bits(packing, any_regular, (uint64_t) max - (uint64_t) min);
}

static void double_codes(
  const uint8_t* data,
  size_t count,
  const rws_packing* packing,
  const int64_t* wholes,
  uint32_t* codes
) {
  uint64_t base = (uint64_t) packing->base;
  for (size_t i = 0; i < count; i++)
    codes[i] = (uint32_t) ((uint64_t) wholes[i] - base);

  if (packing->n_special == 0)
    return;

  /* The bits decide what is special, and not whether the plan found a
     whole number: an element may have been taken for a regular one before
     the first of its kind was set aside. */
  uint32_t mask = code_mask(packing->bits);
  for (size_t i = 0; i < count; i++) {
    uint64_t bits;
    memcpy(&bits, data + 8 * i, sizeof(bits));

    unsigned j = find_special(packing, bits);
    if (j < packing->n_special)
      codes[i] = mask - j;
  }
}

static void doubles_from_codes(
  const uint32_t* restrict codes,
  size_t count,
  const rws_packing* packing,
  uint8_t* restrict dest
) {
  /* A base is a double exactly, as a code is, and their sum is the whole
     number rounded once, as it would be if it were added up first and then
     converted. Adding doubles is something that vector code can do. */
  double divisor = powers_of_ten[packing->exponent];
  double base = (double) packing->base;

  if (packing->exponent == 0) {
    /* whole numbers are the common case, and need no division */
    for (size_t i = 0; i < count; i++) {
      double x = base + (double) codes[i];
      RWS_STORE(dest + 8 * i, x);
    }
  } else {
    for (size_t i = 0; i < count; i++) {
      double x = (base + (double) codes[i]) / divisor;
      RWS_STORE(dest + 8 * i, x);
    }
  }

  if (packing->n_special == 0)
    return;

  uint32_t mask = code_mask(packing->bits);
  for (size_t i = 0; i < count; i++) {
    uint32_t j = mask - codes[i];
    if (j < packing->n_special)
      memcpy(dest + 8 * i, &packing->special[j], sizeof(uint64_t));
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

  unsigned bits = packing->bits;
  size_t done = pack_bytes(codes, count, bits, dest);
  pack_bits(codes + done, count - done, bits, dest + rws_packed_size(done, bits));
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

  size_t done = unpack_bytes(source, count, bits, codes);
  unpack_bits(source + rws_packed_size(done, bits), count - done, bits, codes + done);

  if (width == 4)
    integers_from_codes(codes, count, packing, dest);
  else
    doubles_from_codes(codes, count, packing, dest);
}
