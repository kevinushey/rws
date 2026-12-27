/*
 * A libFuzzer mutator that knows where the blocks of a stream are. It
 * mutates what a block decodes to and compresses the block again, so that
 * the mutation reaches the decoders behind Zstandard; mutated compressed
 * bytes are mostly rejected by Zstandard itself. Blocks are found as
 * rws_read_block_header() in src/rws-format.c finds them, and so are the
 * blocks inside a DOMINANT, RLE, changes or record block, whose byte count
 * follows what they become.
 *
 * What a filter or a codec stores of its own is not taken apart here. Its
 * layouts are the decoders' to know, and those that have Zstandard frames
 * all end with them. So the frames are looked for at the end of such a
 * block, and what they decode to is mutated at the length it has. Bytes
 * that are not compressed are mutated where they are, at the length they
 * have, which their filter fixes.
 *
 * A stream that does not parse is mutated as plain bytes, as it would be
 * without this. Either way, the stream is then given the digest of what
 * it holds.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "rws-format.h"
#include "rws-zstd.h"

#include "mutator.h"

size_t LLVMFuzzerMutate(uint8_t* data, size_t size, size_t max_size);

/* As filters[] in src/rws-format.c. */
enum { UNFILTERED, ZSTD_ONLY, PACKED, SIZED, UNKNOWN };

typedef struct block {
  size_t start;
  size_t packing;     /* where the packing starts in the header */
  size_t packing_end;
  size_t data;
  size_t end;
  size_t size;        /* decoded */
  size_t filtered;    /* what the codec was given */
  unsigned codec;
  unsigned filter;
  unsigned layout;
  unsigned width;
  uint8_t method;
} block;

static unsigned filter_layout(unsigned filter, unsigned* width)
{
  switch (filter) {
  case RWS_FILTER_NONE:
    *width = 1;
    return UNFILTERED;
  case RWS_FILTER_SHUFFLE4:
    *width = 4;
    return ZSTD_ONLY;
  case RWS_FILTER_SHUFFLE8:
    *width = 8;
    return ZSTD_ONLY;
  case RWS_FILTER_PACK4:
    *width = 4;
    return PACKED;
  case RWS_FILTER_PACK8:
    *width = 8;
    return PACKED;
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PALETTE4:
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_COLUMNS4:
  case RWS_FILTER_DOMINANT4:
  case RWS_FILTER_RLE4:
    *width = 4;
    return SIZED;
  case RWS_FILTER_PATCHES8:
  case RWS_FILTER_PALETTE8:
  case RWS_FILTER_DELTA8:
  case RWS_FILTER_FLOAT32:
  case RWS_FILTER_PREDICT8:
  case RWS_FILTER_COLUMNS8:
  case RWS_FILTER_SCALES8:
  case RWS_FILTER_DOMINANT8:
  case RWS_FILTER_RLE8:
    *width = 8;
    return SIZED;
  default:
    return UNKNOWN;
  }
}

/* As the entries of filters[] in src/rws-format.c that have a method byte
   of their own. */
static bool extension_filter(uint8_t method, unsigned* filter)
{
  switch (method) {
  case RWS_METHOD_SCALES8:
    *filter = RWS_FILTER_SCALES8;
    return true;
  case RWS_METHOD_DOMINANT4:
    *filter = RWS_FILTER_DOMINANT4;
    return true;
  case RWS_METHOD_DOMINANT8:
    *filter = RWS_FILTER_DOMINANT8;
    return true;
  case RWS_METHOD_RLE4:
    *filter = RWS_FILTER_RLE4;
    return true;
  case RWS_METHOD_RLE8:
    *filter = RWS_FILTER_RLE8;
    return true;
  default:
    return false;
  }
}

static bool get_varint(const uint8_t* data, size_t size, size_t* pos, uint64_t* value)
{
  *value = 0;
  for (int shift = 0; shift < 64; shift += 7) {
    if (*pos >= size)
      return false;

    uint8_t byte = data[(*pos)++];
    *value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return shift < 63 || byte <= 1;
  }
  return false;
}

static size_t put_varint(uint8_t* out, uint64_t value)
{
  size_t n = 0;
  while (value >= 0x80) {
    out[n++] = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  out[n++] = (uint8_t) value;
  return n;
}

/* Where the first block starts, or 0 if the stream has no blocks. */
static size_t first_block(const uint8_t* data, size_t size)
{
  if (size <= RWS_BITMAP_OFFSET || memcmp(data, RWS_MAGIC, RWS_MAGIC_SIZE) != 0)
    return 0;

  size_t bitmap = data[RWS_LENGTH_OFFSET];
  size_t pos = RWS_BITMAP_OFFSET + bitmap;
  if (bitmap == 0 || pos >= size)
    return 0;

  uint8_t flags = data[RWS_BITMAP_OFFSET];
  if (!(flags & RWS_HEADER_BLOCKS))
    return 0;

  pos += 1 + (size_t) data[pos]; /* the versions of the writer */
  if ((flags & RWS_HEADER_ENCODING) && pos < size)
    pos += 1 + (size_t) data[pos];
  return pos < size ? pos : 0;
}

static bool parse_block(const uint8_t* data, size_t size, size_t pos, block* b)
{
  uint64_t value;
  b->start = pos;
  if (!get_varint(data, size, &pos, &value) || value == 0 || value > RWS_BLOCK_SIZE || pos >= size)
    return false;

  b->size = (size_t) value;
  b->method = data[pos++];
  b->codec = b->method & RWS_CODEC_MASK;
  unsigned filter = b->method >> 4;
  if (b->codec == RWS_CODEC_EXTENSION) {
    if (!extension_filter(b->method, &filter))
      return false;
    b->codec = RWS_CODEC_STORED;
  }

  unsigned width;
  b->filter = filter;
  b->layout = filter_layout(filter, &width);
  if (b->layout == UNKNOWN || b->size % width != 0)
    return false;
  b->width = width;

  b->filtered = b->size;
  b->packing = b->packing_end = pos;
  if (b->layout == PACKED) {
    if (pos >= size)
      return false;

    uint8_t byte = data[pos++];
    unsigned bits = byte & RWS_PACK_BITS_MASK;
    unsigned special = byte >> RWS_PACK_SPECIAL_SHIFT;
    if (bits > 32)
      return false;

    if (filter == RWS_FILTER_PACK8)
      pos++;
    if (!get_varint(data, size, &pos, &value))
      return false;
    if (filter == RWS_FILTER_PACK8)
      pos += 8 * (size_t) special;
    b->packing_end = pos;
    b->filtered = (b->size / width * bits + 7) / 8;
  } else if (b->layout == SIZED) {
    if (!get_varint(data, size, &pos, &value) || value == 0 || value >= b->size)
      return false;
    b->filtered = (size_t) value;
  }

  size_t stored = b->filtered;
  switch (b->codec) {
  case RWS_CODEC_STORED:
    if (b->layout == ZSTD_ONLY)
      return false;
    break;
  case RWS_CODEC_BINS:
    if (b->layout != PACKED)
      return false;
    /* fall through */
  case RWS_CODEC_ZSTD:
  case RWS_CODEC_RECORDS:
  case RWS_CODEC_HEX:
  case RWS_CODEC_STRING_PLANES:
  case RWS_CODEC_PREFIX:
    if (!get_varint(data, size, &pos, &value) || value == 0 || value >= b->filtered)
      return false;
    stored = (size_t) value;
    break;
  default:
    return false;
  }

  if (pos > size || stored > size - pos)
    return false;
  b->data = pos;
  b->end = pos + stored;
  return true;
}

/* splitmix64, from the seed that libFuzzer passes */
static uint64_t next_random(uint64_t* state)
{
  *state += UINT64_C(0x9e3779b97f4a7c15);
  uint64_t z = *state;
  z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
  return z ^ (z >> 31);
}

/*
 * DOMINANT and RLE blocks hold two blocks after a header of their own, as
 * do COLUMNS blocks of changes to a key: see rws_decode_exceptions() and
 * decode_runs() in src/rws-decompress.c. A record block holds one block
 * for each stream that its first byte names: see read_records() there.
 * Says where the first of the blocks starts. The byte count of such a
 * block is the varint between its packing and its data.
 */
static bool holds_blocks(const uint8_t* data, const block* b, size_t* first)
{
  size_t header;
  if (b->codec == RWS_CODEC_RECORDS) {
    header = 1;
  } else if (b->codec != RWS_CODEC_STORED) {
    return false;
  } else {
    switch (b->filter) {
    case RWS_FILTER_RLE4:
    case RWS_FILTER_RLE8:
      header = 0;
      break;
    case RWS_FILTER_DOMINANT4:
    case RWS_FILTER_DOMINANT8:
      header = b->width + 2; /* the dominant element and the exception count */
      break;
    case RWS_FILTER_COLUMNS4:
    case RWS_FILTER_COLUMNS8:
      if (data[b->data] != RWS_CHANGES_FIRST)
        return false;
      header = 8;
      break;
    default:
      return false;
    }
  }

  *first = b->data + header;
  return true;
}

/* Whether rewrite_block() has a way to rewrite the block, which is not
   one that holds others. No reader takes a compressed block of a sized
   filter, and elements packed in no bits store nothing to mutate. Bins
   are bytes of their own, as rws_decode_bins() in src/rws-bins.c reads
   them. */
static bool can_rewrite(const block* b)
{
  switch (b->codec) {
  case RWS_CODEC_ZSTD:
    return b->layout != SIZED;
  case RWS_CODEC_STORED:
    return b->end > b->data;
  case RWS_CODEC_HEX:
  case RWS_CODEC_STRING_PLANES:
  case RWS_CODEC_PREFIX:
  case RWS_CODEC_BINS:
    return true;
  default:
    return false;
  }
}

/* A block to rewrite, and the block that holds it if one does. */
typedef struct target {
  block b;
  bool inside;
  block holder;
  size_t first; /* where the stream's first block starts */
} target;

/* Which block to take: one of those that can be rewritten at random, each
   as likely as another, or with no 'random' the one at 'index' of those
   that hold no others, whether it can be rewritten or not. */
typedef struct choice {
  uint64_t* random;
  size_t index;
  size_t found; /* blocks that hold no others */
  size_t seen;  /* those of them that can be rewritten */
  target chosen;
} choice;

static void offer(const block* b, const block* holder, choice* c)
{
  bool take = c->found++ == c->index;
  if (c->random != NULL) {
    if (!can_rewrite(b))
      return;
    take = next_random(c->random) % (c->seen + 1) == 0;
    c->seen++;
  }

  if (take) {
    c->chosen.b = *b;
    c->chosen.inside = holder != NULL;
    if (holder != NULL)
      c->chosen.holder = *holder;
  }
}

/* Offers each block of the stream that holds no others, and returns
   whether the blocks were found up to the digest, where they end. */
static bool find_blocks(const uint8_t* data, size_t size, choice* c)
{
  c->found = 0;
  c->seen = 0;
  if (size < RWS_DIGEST_SIZE)
    return false;

  size_t end = size - RWS_DIGEST_SIZE;
  size_t pos = first_block(data, end);
  if (pos == 0)
    return false;

  c->chosen.first = pos;
  bool all = true;
  block b;
  while (pos < end && parse_block(data, end, pos, &b)) {
    size_t inner;
    if (holds_blocks(data, &b, &inner)) {
      block held;
      while (inner < b.end && parse_block(data, b.end, inner, &held)) {
        offer(&held, &b, c);
        inner = held.end;
      }
      all = all && inner == b.end;
    } else {
      offer(&b, NULL, c);
    }
    pos = b.end;
  }
  return all && pos == end;
}

/* The most that Zstandard makes of a block's bytes, with room to spare. */
#define FRAME_MAX (RWS_BLOCK_SIZE + RWS_BLOCK_SIZE / 128 + 1024)

static uint8_t decoded[RWS_BLOCK_SIZE];
static uint8_t encoded[FRAME_MAX];
static uint8_t rewritten[RWS_BLOCK_HEADER_MAX + RWS_BLOCK_SIZE];
static rws_zstd_decoder* decoder;
static rws_zstd_encoder* encoder;

/*
 * Where the Zstandard frame at 'data' ends, and how many bytes its header
 * says that it decodes to; 0 if it is not a frame that says. This reads
 * only as much of the frame as RFC 8878 needs to step over its blocks:
 * whether it is one that decodes is for Zstandard to say.
 */
static size_t frame_end(const uint8_t* data, size_t size, uint64_t* content)
{
  if (size < 5 || memcmp(data, "\x28\xb5\x2f\xfd", 4) != 0)
    return 0;

  uint8_t descriptor = data[4];
  unsigned size_flag = descriptor >> 6;
  bool one_segment = (descriptor & 0x20) != 0;
  bool checksum = (descriptor & 0x04) != 0;
  unsigned dictionary = descriptor & 0x03;

  size_t field = size_flag == 0 ? (one_segment ? 1 : 0) : (size_t) 1 << size_flag;
  size_t pos = 5 + (one_segment ? 0 : 1) + (dictionary == 3 ? 4 : dictionary);
  if (field == 0 || pos > size || size - pos < field)
    return 0;

  *content = 0;
  for (size_t i = 0; i < field; i++)
    *content |= (uint64_t) data[pos + i] << (8 * i);
  if (field == 2)
    *content += 256;
  pos += field;

  bool last = false;
  while (!last) {
    if (size - pos < 3)
      return 0;

    uint32_t header = data[pos] | (uint32_t) data[pos + 1] << 8 | (uint32_t) data[pos + 2] << 16;
    pos += 3;
    last = (header & 1) != 0;
    unsigned type = (header >> 1) & 3;
    size_t length = type == 1 ? 1 : header >> 3; /* a repeated byte is there once */
    if (type == 3 || size - pos < length)
      return 0;
    pos += length;
  }

  if (checksum) {
    if (size - pos < 4)
      return 0;
    pos += 4;
  }
  return pos;
}

/*
 * Looks for the frames that the 'size' bytes at 'data' end with, and
 * decodes them into 'decoded'. Says where the first of them starts and
 * how many bytes they decode to together.
 */
static bool find_frames(const uint8_t* data, size_t size, size_t* at, size_t* n)
{
  for (size_t start = 0; start + 4 < size; start++) {
    size_t pos = start;
    uint64_t total = 0;
    while (pos < size) {
      uint64_t content;
      size_t length = frame_end(data + pos, size - pos, &content);
      if (length == 0 || content > sizeof(decoded) - total)
        break;
      total += content;
      pos += length;
    }

    if (pos == size && total > 0 && total <= sizeof(decoded) &&
        rws_zstd_decompress(decoder, data + start, size - start, decoded, (size_t) total)) {
      *at = start;
      *n = (size_t) total;
      return true;
    }
  }
  return false;
}

/*
 * Whether what the block stores ends with Zstandard frames, as its decoder
 * reads it: rws_decode_float32(), rws_decode_prediction(),
 * rws_decode_columns() and rws_decode_scales(), and read_hex() and the
 * string planes in src/rws-decompress.c. The other filters store bytes at
 * lengths that their own headers or their packing fix, and bytes that
 * happen to end like a frame could not be given another length.
 */
static bool stores_frames(const block* b)
{
  if (b->codec == RWS_CODEC_HEX || b->codec == RWS_CODEC_STRING_PLANES)
    return true;

  switch (b->filter) {
  case RWS_FILTER_FLOAT32:
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_PREDICT8:
  case RWS_FILTER_COLUMNS4:
  case RWS_FILTER_COLUMNS8:
  case RWS_FILTER_SCALES8:
    return b->codec == RWS_CODEC_STORED;
  default:
    return false;
  }
}

/* The block's header: 'size' bytes decoded, its method byte, its packing
   as it was, and a byte count if it has one. */
static size_t put_header(uint8_t* out, const uint8_t* data, const block* b, size_t size, uint8_t method, size_t count)
{
  size_t h = put_varint(out, size);
  out[h++] = method;
  memcpy(out + h, data + b->packing, b->packing_end - b->packing);
  h += b->packing_end - b->packing;
  if (count != 0)
    h += put_varint(out + h, count);
  return h;
}

/* Mutates 'n' bytes that have to stay as many. */
static void mutate_fixed(uint8_t* bytes, size_t n)
{
  size_t m = LLVMFuzzerMutate(bytes, n, n);
  if (m < n)
    memset(bytes + m, 0, n - m);
}

/* Writes the block again around the 'n' bytes in 'decoded', which its
   codec is given: compressed if that makes them fewer and 'store' does
   not say otherwise, and stored if not. Returns its length. */
static size_t encode_block(const uint8_t* data, const block* b, size_t n, bool store)
{
  unsigned codec = RWS_CODEC_STORED;
  const uint8_t* payload = decoded;
  size_t stored = n;
  if (!store) {
    size_t compressed = rws_zstd_compress(encoder, decoded, n, encoded, n - 1);
    if (compressed != 0) {
      codec = RWS_CODEC_ZSTD;
      payload = encoded;
      stored = compressed;
    }
  }
  if (codec == RWS_CODEC_STORED && b->layout == ZSTD_ONLY)
    return 0;

  uint8_t method = (uint8_t) ((b->method & ~RWS_CODEC_MASK) | codec);
  size_t h = put_header(
    rewritten,
    data,
    b,
    b->layout == UNFILTERED ? n : b->size,
    method,
    codec == RWS_CODEC_STORED ? 0 : stored
  );
  memcpy(rewritten + h, payload, stored);
  return h + stored;
}

/*
 * A compressed block, or a stored one without a filter: decode it, mutate
 * what it decodes to, and encode it again. One time in four, a compressed
 * block is stored as it is instead, after which ordinary mutations reach
 * its contents directly.
 */
static size_t rewrite_whole(const uint8_t* data, const block* b, uint64_t* random)
{
  size_t n = b->filtered;
  if (b->codec == RWS_CODEC_ZSTD) {
    if (!rws_zstd_decompress(decoder, data + b->data, b->end - b->data, decoded, n))
      return 0;
  } else {
    memcpy(decoded, data + b->data, n);
  }

  bool store = b->codec == RWS_CODEC_ZSTD && b->layout != ZSTD_ONLY && next_random(random) % 4 == 0;
  if (!store) {
    /* A filter fixes the size of what the codec is given. */
    if (b->layout == UNFILTERED)
      n = LLVMFuzzerMutate(decoded, n, sizeof(decoded));
    else
      mutate_fixed(decoded, n);
  }
  if (n == 0)
    return 0;

  return encode_block(data, b, n, store);
}

/*
 * What a filter stored, or a hex, string-planes or bins codec: if it ends
 * with frames, mutate what they decode to and put one frame in their place.
 * One time in four, and whenever there are no frames, mutate the bytes
 * that are not compressed instead. Neither changes a length that the
 * block's own header gives.
 */
static size_t rewrite_stored(const uint8_t* data, const block* b, uint64_t* random)
{
  const uint8_t* stored = data + b->data;
  size_t length = b->end - b->data;
  size_t at = 0;
  size_t n = 0;
  bool framed = stores_frames(b) && find_frames(stored, length, &at, &n);

  bool whole = b->codec == RWS_CODEC_STORED || b->codec == RWS_CODEC_BINS;
  size_t plain = framed ? at : whole ? length : 0;
  if (plain != 0 && (!framed || next_random(random) % 4 == 0)) {
    size_t h = b->data - b->start;
    memcpy(rewritten, data + b->start, h + length);
    mutate_fixed(rewritten + h, plain);
    return h + length;
  }
  if (!framed)
    return 0;

  mutate_fixed(decoded, n);
  size_t frame = rws_zstd_compress(encoder, decoded, n, encoded, sizeof(encoded));
  if (frame == 0 || at + frame >= b->size)
    return 0;

  size_t h = put_header(rewritten, data, b, b->size, b->method, at + frame);
  memcpy(rewritten + h, stored, at);
  memcpy(rewritten + h + at, encoded, frame);
  return h + at + frame;
}

/* What a run of unfiltered blocks has decoded to, of which a prefix block
   names the end. */
static uint8_t window[RWS_PREFIX_SIZE + RWS_BLOCK_SIZE];

/*
 * The 'length' bytes that a prefix block at 'limit' refers to, as
 * rws_read_block_data() in src/rws-decompress.c keeps them: the end of
 * what the unfiltered blocks before it decode to, back to the last one
 * shorter than RWS_PREFIX_MIN_SIZE. NULL if they are not all known. A
 * block of a codec that this does not decode leaves nothing known, and
 * the blocks after it are known again.
 */
static const uint8_t* prefix_before(const uint8_t* data, size_t pos, size_t limit, size_t length)
{
  size_t kept = 0;
  block b;
  while (pos < limit && parse_block(data, limit, pos, &b)) {
    pos = b.end;
    if (b.filter != RWS_FILTER_NONE)
      continue;

    if (b.size < RWS_PREFIX_MIN_SIZE) {
      kept = 0;
      continue;
    }

    uint8_t* dest = window + kept;
    const uint8_t* stored = data + b.data;
    size_t stored_size = b.end - b.data;
    uint32_t back;
    bool known = false;
    switch (b.codec) {
    case RWS_CODEC_STORED:
      memcpy(dest, stored, b.size);
      known = true;
      break;
    case RWS_CODEC_ZSTD:
      known = rws_zstd_decompress(decoder, stored, stored_size, dest, b.size);
      break;
    case RWS_CODEC_PREFIX:
      if (stored_size > sizeof(back)) {
        memcpy(&back, stored, sizeof(back));
        known = back <= kept &&
                rws_zstd_unprefix(
                  decoder,
                  stored + sizeof(back),
                  stored_size - sizeof(back),
                  dest - back,
                  back,
                  dest,
                  b.size
                );
      }
      break;
    default:
      break;
    }
    if (!known) {
      kept = 0;
      continue;
    }

    kept += b.size;
    if (kept > RWS_PREFIX_SIZE) {
      memmove(window, window + kept - RWS_PREFIX_SIZE, RWS_PREFIX_SIZE);
      kept = RWS_PREFIX_SIZE;
    }
  }

  return pos == limit && length <= kept ? window + kept - length : NULL;
}

/*
 * A prefix block: decode it with the bytes that it refers to, mutate what
 * it decodes to, and compress it again with the same bytes. It becomes an
 * ordinary block if that does not make it smaller.
 */
static size_t rewrite_prefixed(const uint8_t* data, const target* t)
{
  const block* b = &t->b;
  const uint8_t* stored = data + b->data;
  size_t stored_size = b->end - b->data;
  uint32_t back;
  if (stored_size <= sizeof(back))
    return 0;
  memcpy(&back, stored, sizeof(back));

  const uint8_t* prefix = prefix_before(data, t->first, b->start, back);
  if (prefix == NULL ||
      !rws_zstd_unprefix(decoder, stored + sizeof(back), stored_size - sizeof(back), prefix, back, decoded, b->size))
    return 0;

  size_t n = LLVMFuzzerMutate(decoded, b->size, sizeof(decoded));
  if (n == 0)
    return 0;

  /* stored in fewer bytes than it decodes to, with its prefix length */
  size_t room = n > sizeof(back) + 1 ? n - sizeof(back) - 1 : 0;
  size_t frame = rws_zstd_prefix(encoder, decoded, n, prefix, back, encoded, room);
  if (frame == 0)
    return encode_block(data, b, n, false);

  size_t h = put_header(rewritten, data, b, n, b->method, sizeof(back) + frame);
  memcpy(rewritten + h, &back, sizeof(back));
  memcpy(rewritten + h + sizeof(back), encoded, frame);
  return h + sizeof(back) + frame;
}

/* Gives the 'old' bytes at 'at' a length of 'n', moving what follows, and
   returns the stream's new size. */
static size_t resize(uint8_t* data, size_t size, size_t at, size_t old, size_t n)
{
  memmove(data + at + n, data + at + old, size - at - old);
  return size - old + n;
}

/*
 * Rewrite the block in its place, in the way there is for its kind: see
 * rewrite_whole(), rewrite_stored() and rewrite_prefixed(). Returns 0 if
 * the block cannot be rewritten so.
 */
static size_t rewrite_block(uint8_t* data, size_t size, size_t max_size, const target* t, uint64_t* random)
{
  const block* b = &t->b;
  const block* holder = t->inside ? &t->holder : NULL;
  if (decoder == NULL)
    decoder = rws_zstd_decoder_create();
  if (encoder == NULL)
    encoder = rws_zstd_encoder_create();
  if (decoder == NULL || encoder == NULL)
    return 0;

  size_t new_size;
  if (b->codec == RWS_CODEC_PREFIX)
    new_size = rewrite_prefixed(data, t);
  else if (b->codec == RWS_CODEC_ZSTD || (b->codec == RWS_CODEC_STORED && b->layout == UNFILTERED))
    new_size = rewrite_whole(data, b, random);
  else
    new_size = rewrite_stored(data, b, random);
  if (new_size == 0)
    return 0;

  size_t old_size = b->end - b->start;

  /* A block inside another changes that block's byte count, which the
     reader refuses once it reaches the size that block decodes to. */
  uint8_t count[RWS_VARINT_MAX];
  size_t old_count = 0;
  size_t new_count = 0;
  if (holder != NULL) {
    size_t held = holder->end - holder->data - old_size + new_size;
    if (held >= holder->size)
      return 0;
    old_count = holder->data - holder->packing_end;
    new_count = put_varint(count, held);
  }

  /* The stream has to fit after each of the two resizes below: a count
     written in more bytes than it needs can get shorter as the block
     grows. */
  size_t kept = size - old_size;
  if (kept > max_size || new_size > max_size - kept || kept + new_size - old_count + new_count > max_size)
    return 0;

  /* The count comes before the block, so the block goes in first, where
     it was found. */
  size = resize(data, size, b->start, old_size, new_size);
  memcpy(data + b->start, rewritten, new_size);
  if (holder != NULL) {
    size = resize(data, size, holder->packing_end, old_count, new_count);
    memcpy(data + holder->packing_end, count, new_count);
  }
  return size;
}

/*
 * The reader checks a stream's digest before anything after the header
 * (rws_reader_check_memory() in src/rws-io.c), so a mutation that left
 * it would reach nothing else. The header that it hashes last ends with
 * the bitmap, as rws_decode_header() reads it.
 */
static void set_digest(uint8_t* data, size_t size)
{
  if (size <= RWS_LENGTH_OFFSET)
    return;

  size_t header = RWS_BITMAP_OFFSET + data[RWS_LENGTH_OFFSET];
  if (size < header || size - header < RWS_DIGEST_SIZE)
    return;

  uint64_t digest = rws_hash_stream(data, size - RWS_DIGEST_SIZE, header);
  memcpy(data + size - RWS_DIGEST_SIZE, &digest, sizeof(digest));
}

size_t rws_fuzz_mutate(uint8_t* data, size_t size, size_t max_size, unsigned int seed)
{
  uint64_t random = seed;
  size_t mutated = 0;
  if (next_random(&random) % 2 == 0) {
    choice c = { .random = &random };
    find_blocks(data, size, &c);
    if (c.seen > 0)
      mutated = rewrite_block(data, size, max_size, &c.chosen, &random);
  }
  if (mutated == 0)
    mutated = LLVMFuzzerMutate(data, size, max_size);

  set_digest(data, mutated);
  return mutated;
}

size_t rws_fuzz_blocks(const uint8_t* data, size_t size, bool* all)
{
  choice c = { .index = SIZE_MAX };
  *all = find_blocks(data, size, &c);
  return c.found;
}

size_t rws_fuzz_rewrite(
  uint8_t* data,
  size_t size,
  size_t max_size,
  size_t index,
  unsigned int seed,
  rws_fuzz_block* found
) {
  uint64_t random = seed;
  choice c = { .index = index };
  find_blocks(data, size, &c);
  if (index >= c.found)
    return 0;

  const block* b = &c.chosen.b;
  *found = (rws_fuzz_block) { b->method, b->data, b->end - b->data, b->filtered };
  if (!can_rewrite(b))
    return 0;

  size_t rewritten_size = rewrite_block(data, size, max_size, &c.chosen, &random);
  if (rewritten_size != 0)
    set_digest(data, rewritten_size);
  return rewritten_size;
}
