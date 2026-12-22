/*
 * Checks that the mutator in mutator.c rewrites one block of a stream so
 * that the block decodes to what LLVMFuzzerMutate() made of it, leaves the
 * other blocks as they were, stays within the room it is given, and ends
 * the stream with the digest of what it then holds. Some blocks hold two
 * blocks of their own. Those are rewritten too, and the block that holds
 * one is given the byte count of what it then holds, which stays under its
 * size. The stream is made here, so where its blocks are is known without
 * parsing them as the mutator does.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rws-format.h"
#include "rws-zstd.h"

#include "mutator.h"

/* Flips the first byte, and notes where. */
static const uint8_t* mutated;

size_t LLVMFuzzerMutate(uint8_t* data, size_t size, size_t max_size)
{
  (void) max_size;
  mutated = data;
  data[0] ^= 0xff;
  return size;
}

static int failures;

static void check(bool ok, const char* what, unsigned seed)
{
  if (!ok) {
    fprintf(stderr, "seed %u: %s\n", seed, what);
    failures++;
  }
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

/* Writes 'value' in 'length' bytes, more than it needs. */
static size_t put_long_varint(uint8_t* out, uint64_t value, size_t length)
{
  for (size_t i = 0; i + 1 < length; i++) {
    out[i] = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  out[length - 1] = (uint8_t) value;
  return length;
}

static uint64_t get_varint(const uint8_t* data, size_t* pos)
{
  uint64_t value = 0;
  for (int shift = 0;; shift += 7) {
    uint8_t byte = data[(*pos)++];
    value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return value;
  }
}

#define METHOD(filter, codec) ((uint8_t) ((filter) << 4 | (codec)))

enum { OUTSIDE = -1, LEAF = -1, SHORTEST = 0 };

/*
 * The blocks of the stream, in order. A block that holds others starts
 * what it holds with a header of its own, as rws_decode_exceptions() and
 * decode_runs() in src/rws-decompress.c read it, and the blocks it holds
 * come next in this list.
 */
typedef struct spec {
  uint8_t method;
  size_t size;  /* decoded */
  int inside;   /* the holder of this block, or OUTSIDE */
  int header;   /* for a holder, the bytes before its blocks; else LEAF */
  size_t count; /* for a holder, the bytes of its byte count, or SHORTEST */
} spec;

static const spec specs[] = {
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 4096, OUTSIDE, LEAF, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 64, OUTSIDE, LEAF, 0 },
  /* Holds less than 128 bytes, until its first block is stored as it is. */
  { RWS_METHOD_DOMINANT8, 65536, OUTSIDE, 8 + 2, SHORTEST },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 1024, 2, LEAF, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, 2, LEAF, 0 },
  /* Would hold its header, 3 + 1024 bytes and 2 + 61 bytes with its first
     block stored as it is, as many as it decodes to. */
  { RWS_METHOD_DOMINANT4, 6 + 1027 + 63, OUTSIDE, 4 + 2, SHORTEST },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 1024, 5, LEAF, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 61, 5, LEAF, 0 },
  /* Holds 128 bytes or more, until its first block is compressed. */
  { RWS_METHOD_RLE8, 65536, OUTSIDE, 0, SHORTEST },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 512, 8, LEAF, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, 8, LEAF, 0 },
  /* Decodes to a multiple of 4 bytes that is not one of 8. */
  { RWS_METHOD_RLE4, 65540, OUTSIDE, 0, SHORTEST },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 256, 11, LEAF, 0 },
  { METHOD(RWS_FILTER_SHUFFLE4, RWS_CODEC_ZSTD), 1024, 11, LEAF, 0 },
  /* Changes to a key: its header starts with RWS_CHANGES_FIRST. Its byte
     count takes more bytes than it needs, as a reader allows. */
  { METHOD(RWS_FILTER_COLUMNS4, RWS_CODEC_STORED), 65540, OUTSIDE, 8, RWS_VARINT_MAX },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 64, 14, LEAF, 0 },
  { METHOD(RWS_FILTER_SHUFFLE4, RWS_CODEC_ZSTD), 1024, 14, LEAF, 0 },
  { METHOD(RWS_FILTER_COLUMNS8, RWS_CODEC_STORED), 65536, OUTSIDE, 8, SHORTEST },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 256, 17, LEAF, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, 17, LEAF, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, OUTSIDE, LEAF, 0 },
};

enum { BLOCKS = sizeof(specs) / sizeof(specs[0]) };

/* What each leaf decodes to. */
static uint8_t payloads[BLOCKS][4096];

static uint8_t stream[16384];
static size_t stream_size;
static size_t block_start[BLOCKS];
static size_t block_end[BLOCKS];

/* For a holder, where what it holds starts and how long the varint of its
   byte count is. */
static size_t held_start[BLOCKS];
static size_t count_length[BLOCKS];

/* The header up to the end of its bitmap, which the digest hashes last. */
enum { HEADER = RWS_BITMAP_OFFSET + 8 };

static rws_zstd_encoder* encoder;
static rws_zstd_decoder* decoder;

/* Writes the leaf b at 'out', and returns its length. */
static size_t write_leaf(uint8_t* out, int b)
{
  for (size_t i = 0; i < specs[b].size; i++)
    payloads[b][i] = (uint8_t) ((i * (b + 3)) % 11);

  size_t n = put_varint(out, specs[b].size);
  out[n++] = specs[b].method;
  if ((specs[b].method & RWS_CODEC_MASK) == RWS_CODEC_STORED) {
    memcpy(out + n, payloads[b], specs[b].size);
    return n + specs[b].size;
  }

  uint8_t encoded[4096];
  size_t m = rws_zstd_compress(encoder, payloads[b], specs[b].size, encoded, sizeof(encoded));
  if (m == 0) {
    fprintf(stderr, "cannot compress block %d\n", b);
    exit(1);
  }
  n += put_varint(out + n, m);
  memcpy(out + n, encoded, m);
  return n + m;
}

/* Writes the holder h and the blocks it holds at 'out', and returns its
   length. What it holds is written first, to learn its byte count. */
static size_t write_holder(uint8_t* out, int h)
{
  uint8_t held[4096];
  size_t c = 0;
  for (int i = 0; i < specs[h].header; i++)
    held[c++] = (uint8_t) (0xa0 + i);
  unsigned filter = specs[h].method >> 4;
  if (filter == RWS_FILTER_COLUMNS4 || filter == RWS_FILTER_COLUMNS8)
    held[0] = RWS_CHANGES_FIRST;

  for (int b = h + 1; b < BLOCKS && specs[b].inside == h; b++) {
    block_start[b] = c;
    c += write_leaf(held + c, b);
    block_end[b] = c;
  }
  if (c >= specs[h].size) {
    fprintf(stderr, "block %d holds as many bytes as it decodes to\n", h);
    exit(1);
  }

  size_t n = put_varint(out, specs[h].size);
  out[n++] = specs[h].method;
  count_length[h] = specs[h].count == SHORTEST ? put_varint(out + n, c) : put_long_varint(out + n, c, specs[h].count);
  n += count_length[h];

  held_start[h] = (size_t) (out - stream) + n;
  memcpy(out + n, held, c);
  for (int b = h + 1; b < BLOCKS && specs[b].inside == h; b++) {
    block_start[b] += held_start[h];
    block_end[b] += held_start[h];
  }
  return n + c;
}

static void make_stream(void)
{
  size_t n = 0;
  memcpy(stream, RWS_MAGIC, RWS_MAGIC_SIZE);
  n = RWS_MAGIC_SIZE;
  stream[n++] = RWS_CONTENT_OBJECT;
  stream[n++] = 1; /* the mutator reads the header's flags, not its version */
  stream[n++] = 8;
  stream[n++] = RWS_HEADER_BLOCKS | RWS_HEADER_ENCODING;
  memset(stream + n, 0, 7);
  n += 7;
  stream[n++] = RWS_WRITER_BYTES;
  memset(stream + n, 1, RWS_WRITER_BYTES);
  n += RWS_WRITER_BYTES;
  memcpy(stream + n, "\x05UTF-8", 6);
  n += 6;

  for (int b = 0; b < BLOCKS; b++) {
    if (specs[b].inside != OUTSIDE)
      continue;

    block_start[b] = n;
    n += specs[b].header == LEAF ? write_leaf(stream + n, b) : write_holder(stream + n, b);
    block_end[b] = n;
  }

  uint64_t digest = rws_hash_stream(stream, n, HEADER);
  memcpy(stream + n, &digest, sizeof(digest));
  stream_size = n + RWS_DIGEST_SIZE;
}

static bool has_digest(const uint8_t* out, size_t n)
{
  uint64_t digest;
  memcpy(&digest, out + n - RWS_DIGEST_SIZE, sizeof(digest));
  return digest == rws_hash_stream(out, n - RWS_DIGEST_SIZE, HEADER);
}

/* What one mutation did. */
typedef struct outcome {
  int changed;       /* the block it rewrote, BLOCKS if none, or -1 if it
                        mutated the bytes of the stream instead */
  bool stored_as_is;
  int count_growth;  /* how many bytes longer a byte count's varint got */
  size_t size;       /* of the mutated stream */
} outcome;

/* Decodes the leaf of 'out' at 'pos' and returns where it ends, or 0 if
   it is not one the stream could have. */
static size_t decode_block(const uint8_t* out, size_t pos, int b, uint8_t* decoded, uint8_t* method)
{
  size_t size = (size_t) get_varint(out, &pos);
  *method = out[pos++];
  unsigned filter = specs[b].method >> 4;
  if (*method >> 4 != filter)
    return 0;

  if ((*method & RWS_CODEC_MASK) == RWS_CODEC_STORED) {
    if (size > sizeof(payloads[b]))
      return 0;
    memcpy(decoded, out + pos, size);
    return size == specs[b].size || filter == RWS_FILTER_NONE ? pos + size : 0;
  }

  size_t stored = (size_t) get_varint(out, &pos);
  if (size != specs[b].size || !rws_zstd_decompress(decoder, out + pos, stored, decoded, size))
    return 0;
  return pos + stored;
}

/* Checks the leaf b of 'out' at 'pos', which ends by 'limit', and returns
   where it ends, or 0 if it does not decode. */
static size_t check_leaf(const uint8_t* out, size_t pos, size_t limit, int b, unsigned seed, outcome* o)
{
  uint8_t decoded[4096];
  uint8_t method;
  size_t end = decode_block(out, pos, b, decoded, &method);
  if (end == 0 || end > limit)
    return 0;

  size_t length = end - pos;
  if (length == block_end[b] - block_start[b] && memcmp(out + pos, stream + block_start[b], length) == 0)
    return end;

  check(o->changed == BLOCKS, "more than one block changed", seed);
  o->changed = b;

  o->stored_as_is = mutated == NULL;
  if (o->stored_as_is) {
    check(specs[b].method == METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD) &&
            (method & RWS_CODEC_MASK) == RWS_CODEC_STORED && memcmp(decoded, payloads[b], specs[b].size) == 0,
          "a block stored as it was does not decode to what it did", seed);
  } else {
    uint8_t expected[4096];
    memcpy(expected, payloads[b], specs[b].size);
    expected[0] ^= 0xff;
    check(memcmp(decoded, expected, specs[b].size) == 0, "a block does not decode to its mutation", seed);
  }
  return end;
}

/* Checks the holder h of 'out' at 'pos' and the blocks it holds, and
   returns where it ends, or 0 if it does not decode. */
static size_t check_holder(const uint8_t* out, size_t pos, size_t limit, int h, unsigned seed, outcome* o)
{
  size_t size = (size_t) get_varint(out, &pos);
  uint8_t method = out[pos++];
  size_t count_start = pos;
  size_t count = (size_t) get_varint(out, &pos);
  if (size != specs[h].size || method != specs[h].method || pos > limit || count > limit - pos)
    return 0;

  check(count < size, "a block holds as many bytes as it decodes to", seed);
  o->count_growth += (int) (pos - count_start) - (int) count_length[h];
  check(memcmp(out + pos, stream + held_start[h], (size_t) specs[h].header) == 0,
        "the header of what a block holds changed", seed);

  size_t end = pos + count;
  size_t at = pos + (size_t) specs[h].header;
  for (int b = h + 1; b < BLOCKS && specs[b].inside == h; b++) {
    at = check_leaf(out, at, end, b, seed, o);
    if (at == 0)
      return 0;
  }
  check(at == end, "a block's byte count is not that of what it holds", seed);
  return end;
}

/* Bytes past the room, which the mutator must leave alone. */
enum { GUARD = 16, GUARD_BYTE = 0x5a };

/* Checks one mutation of the stream, and says what it did. */
static outcome check_mutation(unsigned seed, size_t room)
{
  static uint8_t out[sizeof(stream) + 65536 + GUARD];
  memcpy(out, stream, stream_size);
  memset(out + stream_size + room, GUARD_BYTE, GUARD);
  mutated = NULL;
  size_t n = rws_fuzz_mutate(out, stream_size, stream_size + room, seed);
  check(n <= stream_size + room, "the stream outgrew its room", seed);
  for (size_t i = 0; i < GUARD; i++) {
    if (out[stream_size + room + i] != GUARD_BYTE) {
      check(false, "the mutator wrote past its room", seed);
      break;
    }
  }

  check(has_digest(out, n), "the digest is not that of the mutated stream", seed);

  outcome o = { BLOCKS, false, 0, n };
  if (mutated == out) {
    check(n == stream_size && out[0] == (uint8_t) (stream[0] ^ 0xff) &&
            memcmp(out + 1, stream + 1, stream_size - RWS_DIGEST_SIZE - 1) == 0,
          "a mutation of the stream's bytes changed more than they were", seed);
    o.changed = -1;
    return o;
  }
  check(memcmp(out, stream, block_start[0]) == 0, "the header changed", seed);

  size_t end = n - RWS_DIGEST_SIZE;
  size_t pos = block_start[0];
  for (int b = 0; b < BLOCKS; b++) {
    if (specs[b].inside != OUTSIDE)
      continue;

    pos = specs[b].header == LEAF ? check_leaf(out, pos, end, b, seed, &o) : check_holder(out, pos, end, b, seed, &o);
    if (pos == 0) {
      check(false, "a block does not decode", seed);
      return o;
    }
  }
  check(pos == end, "the digest does not follow the blocks", seed);
  return o;
}

int main(void)
{
  encoder = rws_zstd_encoder_create();
  decoder = rws_zstd_decoder_create();
  if (encoder == NULL || decoder == NULL) {
    fprintf(stderr, "cannot make a Zstandard context\n");
    return 1;
  }
  make_stream();

  int fallbacks = 0;
  int stores = 0;
  int longer = 0;
  int shorter = 0;
  int rewrites[BLOCKS] = { 0 };
  for (unsigned seed = 0; seed < 1000; seed++) {
    outcome o = check_mutation(seed, 65536);
    if (o.changed < 0)
      fallbacks++;
    else if (o.changed < BLOCKS && o.stored_as_is)
      stores++;
    else if (o.changed < BLOCKS)
      rewrites[o.changed]++;
    else
      check(false, "the mutator changed nothing", seed);

    longer += o.count_growth > 0;
    shorter += o.count_growth < 0;

    /* With a byte less room than a rewrite took, it gives way to a
       mutation of the stream's bytes. With just that room, it is made
       again, unless a byte count got shorter: its block then grew by
       more than the stream did. */
    if (o.changed >= 0 && o.changed < BLOCKS && o.size > stream_size) {
      size_t growth = o.size - stream_size;
      check(check_mutation(seed, growth - 1).changed < 0, "a rewrite was made without room for it", seed);
      if (o.count_growth >= 0)
        check(check_mutation(seed, growth).changed == o.changed, "a rewrite with room for it was not made", seed);
    }
  }

  check(fallbacks > 0, "the stream's bytes were never mutated", 0);
  check(stores > 0, "no compressed block was stored as it was", 0);
  for (int b = 0; b < BLOCKS; b++) {
    if (specs[b].header == LEAF)
      check(rewrites[b] > 0, "a block was never rewritten", (unsigned) b);
  }
  check(longer > 0, "no byte count got a longer varint", 0);
  check(shorter > 0, "no byte count got a shorter varint", 0);

  /* Without room to grow, a rewrite that would grow gives way to a
     mutation of the stream's bytes. */
  for (unsigned seed = 0; seed < 1000; seed++)
    check_mutation(seed, 0);

  rws_zstd_encoder_free(encoder);
  rws_zstd_decoder_free(decoder);
  if (failures > 0)
    return 1;

  printf("%d mutations of the stream's bytes, %d blocks stored as they were, %d byte counts longer and %d shorter, "
         "rewrites of each block:",
         fallbacks, stores, longer, shorter);
  for (int b = 0; b < BLOCKS; b++) {
    if (specs[b].header == LEAF)
      printf(" %d", rewrites[b]);
  }
  printf("\n");
  return 0;
}
