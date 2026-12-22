/*
 * A libFuzzer mutator that knows where the blocks of a stream are. It
 * mutates what a block decodes to and compresses the block again, so that
 * the mutation reaches the decoders behind Zstandard; mutated compressed
 * bytes are mostly rejected by Zstandard itself. Blocks are found as
 * rws_read_block_header() in src/rws-format.c finds them, and so are the
 * two blocks inside a DOMINANT, RLE or changes block, whose byte count
 * follows what they become. A stream that does not parse is mutated as
 * plain bytes, as it would be without this. Either way, the stream is
 * then given the digest of what it holds.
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
 * decode_runs() in src/rws-decompress.c. Says where the first of them
 * starts. Such a block is stored, so its byte count is the varint between
 * its packing and its data.
 */
static bool holds_blocks(const uint8_t* data, const block* b, size_t* first)
{
  if (b->codec != RWS_CODEC_STORED)
    return false;

  size_t header;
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

  *first = b->data + header;
  return true;
}

/* A block to rewrite, and the block that holds it if one does. */
typedef struct target {
  block b;
  bool inside;
  block holder;
} target;

/* Each block offered that this can rewrite is equally likely to end up
   in 'chosen'. */
static void offer(const block* b, const block* holder, uint64_t* random, uint64_t* seen, target* chosen)
{
  bool zstd = b->codec == RWS_CODEC_ZSTD && b->layout != SIZED;
  bool plain = b->codec == RWS_CODEC_STORED && b->layout == UNFILTERED;
  if ((zstd || plain) && next_random(random) % ++*seen == 0) {
    chosen->b = *b;
    chosen->inside = holder != NULL;
    if (holder != NULL)
      chosen->holder = *holder;
  }
}

/* The blocks end where the digest starts. */
static bool choose_block(const uint8_t* data, size_t size, uint64_t* random, target* chosen)
{
  if (size < RWS_DIGEST_SIZE)
    return false;

  size_t end = size - RWS_DIGEST_SIZE;
  size_t pos = first_block(data, end);
  if (pos == 0)
    return false;

  uint64_t seen = 0;
  block b;
  while (pos < end && parse_block(data, end, pos, &b)) {
    offer(&b, NULL, random, &seen, chosen);

    size_t inner;
    if (holds_blocks(data, &b, &inner)) {
      block c;
      while (inner < b.end && parse_block(data, b.end, inner, &c)) {
        offer(&c, &b, random, &seen, chosen);
        inner = c.end;
      }
    }
    pos = b.end;
  }
  return seen > 0;
}

static uint8_t decoded[RWS_BLOCK_SIZE];
static uint8_t encoded[RWS_BLOCK_SIZE];
static rws_zstd_decoder* decoder;
static rws_zstd_encoder* encoder;

/* Gives the 'old' bytes at 'at' a length of 'n', moving what follows, and
   returns the stream's new size. */
static size_t resize(uint8_t* data, size_t size, size_t at, size_t old, size_t n)
{
  memmove(data + at + n, data + at + old, size - at - old);
  return size - old + n;
}

/*
 * Decode the block, mutate what it decodes to, and encode it again in
 * its place: compressed if that makes it smaller, and stored otherwise.
 * One time in four, a compressed block is stored as it is instead, after
 * which ordinary mutations reach its contents directly. Returns 0 if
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
    size_t limit = b->layout == UNFILTERED ? sizeof(decoded) : n;
    size_t m = LLVMFuzzerMutate(decoded, n, limit);
    if (m < n && b->layout != UNFILTERED)
      memset(decoded + m, 0, n - m);
    else
      n = m;
  }
  if (n == 0)
    return 0;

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

  uint8_t header[RWS_BLOCK_HEADER_MAX];
  size_t h = put_varint(header, b->layout == UNFILTERED ? n : b->size);
  header[h++] = (uint8_t) ((b->method & ~RWS_CODEC_MASK) | codec);
  memcpy(header + h, data + b->packing, b->packing_end - b->packing);
  h += b->packing_end - b->packing;
  if (codec != RWS_CODEC_STORED)
    h += put_varint(header + h, stored);

  size_t old_size = b->end - b->start;
  size_t new_size = h + stored;

  /* A block inside another changes that block's byte count, which the
     reader refuses once it reaches the size that block decodes to. */
  uint8_t count[RWS_VARINT_MAX];
  size_t old_count = 0;
  size_t new_count = 0;
  if (holder != NULL) {
    size_t held = holder->filtered - old_size + new_size;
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
  memcpy(data + b->start, header, h);
  memcpy(data + b->start + h, payload, stored);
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
  target t;
  size_t mutated = 0;
  if (next_random(&random) % 2 == 0 && choose_block(data, size, &random, &t))
    mutated = rewrite_block(data, size, max_size, &t, &random);
  if (mutated == 0)
    mutated = LLVMFuzzerMutate(data, size, max_size);

  set_digest(data, mutated);
  return mutated;
}
