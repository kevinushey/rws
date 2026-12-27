/*
 * Checks that the mutator in mutator.c rewrites one block of a stream so
 * that the block decodes to what LLVMFuzzerMutate() made of it, leaves the
 * other blocks as they were, stays within the room it is given, and ends
 * the stream with the digest of what it then holds. Some blocks hold
 * blocks of their own. Those are rewritten too, and the block that holds
 * one is given the byte count of what it then holds, which stays under its
 * size. The stream is made here, so where its blocks are is known without
 * parsing them as the mutator does.
 *
 * Given the fuzzer's options and the files that it starts from, this
 * checks those instead: that none is longer than the longest input the
 * fuzzer makes, which would have it start from the beginning of the file
 * alone, and that the mutator finds every block of each format fixture and
 * has a way to rewrite it. See check_seeds().
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rws-format.h"
#include "rws-zstd.h"

#include "mutator.h"

/* Flips the first byte, and notes where and what it was given. For the
   fuzzer's own files, it changes nothing: what a rewrite makes of a block
   is then the block. */
static const uint8_t* mutated;
static uint8_t given[4096];
static size_t given_size;
static bool flips = true;

size_t LLVMFuzzerMutate(uint8_t* data, size_t size, size_t max_size)
{
  (void) max_size;
  mutated = data;
  given_size = size;
  memcpy(given, data, size < sizeof(given) ? size : sizeof(given));
  if (flips)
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
 * what it holds with a header of its own, as rws_decode_exceptions(),
 * decode_runs() and read_records() in src/rws-decompress.c read it, and
 * the blocks it holds come next in this list.
 *
 * A leaf with a 'head' stores bytes of its own, as a sized filter and the
 * hex and string-planes codecs do: that many bytes as they are, and then
 * 'frames' Zstandard frames, which together decode to 'size' bytes of its
 * own. What the block itself would decode to is 'decoded', which nothing
 * here decodes it to. Packed elements and a delta filter's bytes end with
 * no frames, so a frame at the end of those is not one to rewrite; packed
 * elements are stored without a byte count, in 'head' bytes in all, and
 * their codes in bins with one.
 */
typedef struct spec {
  uint8_t method;
  size_t size;    /* of what a leaf's bytes or frames decode to */
  int inside;     /* the holder of this block, or OUTSIDE */
  int header;     /* for a holder, the bytes before its blocks; else LEAF */
  size_t count;   /* for a holder, the bytes of its byte count, or SHORTEST */
  size_t head;
  int frames;
  size_t decoded;
} spec;

/* How many bytes of the block before it a prefix block names. */
#define PREFIX_LENGTH 4096

/* The bits that each element of the packed block is stored in. */
#define PACKED_BITS 8

static const spec specs[] = {
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 4096, OUTSIDE, LEAF, 0, 0, 0, 0 },
  /* Compressed with the end of the block before it, which is as long as
     keeps it for that. */
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_PREFIX), 4096, OUTSIDE, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 64, OUTSIDE, LEAF, 0, 0, 0, 0 },
  /* Holds less than 128 bytes, until its first block is stored as it is. */
  { RWS_METHOD_DOMINANT8, 65536, OUTSIDE, 8 + 2, SHORTEST, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 1024, 3, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, 3, LEAF, 0, 0, 0, 0 },
  /* Would hold its header, 3 + 1024 bytes and 2 + 61 bytes with its first
     block stored as it is, as many as it decodes to. */
  { RWS_METHOD_DOMINANT4, 6 + 1027 + 63, OUTSIDE, 4 + 2, SHORTEST, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 1024, 6, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 61, 6, LEAF, 0, 0, 0, 0 },
  /* Holds 128 bytes or more, until its first block is compressed. */
  { RWS_METHOD_RLE8, 65536, OUTSIDE, 0, SHORTEST, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 512, 9, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, 9, LEAF, 0, 0, 0, 0 },
  /* Decodes to a multiple of 4 bytes that is not one of 8. */
  { RWS_METHOD_RLE4, 65540, OUTSIDE, 0, SHORTEST, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 256, 12, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_SHUFFLE4, RWS_CODEC_ZSTD), 1024, 12, LEAF, 0, 0, 0, 0 },
  /* Changes to a key: its header starts with RWS_CHANGES_FIRST. Its byte
     count takes more bytes than it needs, as a reader allows. */
  { METHOD(RWS_FILTER_COLUMNS4, RWS_CODEC_STORED), 65540, OUTSIDE, 8, RWS_VARINT_MAX, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 64, 15, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_SHUFFLE4, RWS_CODEC_ZSTD), 1024, 15, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_COLUMNS8, RWS_CODEC_STORED), 65536, OUTSIDE, 8, SHORTEST, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 256, 18, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, 18, LEAF, 0, 0, 0, 0 },
  /* The streams of a record block, after the byte that says which. */
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_RECORDS), 65536, OUTSIDE, 1, SHORTEST, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 512, 21, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STORED), 96, 21, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_SHUFFLE4, RWS_CODEC_ZSTD), 1024, 21, LEAF, 0, 0, 0, 0 },
  /* What a filter stores without compressing any of it. */
  { METHOD(RWS_FILTER_PALETTE4, RWS_CODEC_STORED), 0, OUTSIDE, LEAF, 0, 200, 0, 4096 },
  /* A filter's header and one frame, and one with a frame for each of
     four planes. */
  { METHOD(RWS_FILTER_PREDICT8, RWS_CODEC_STORED), 2048, OUTSIDE, LEAF, 0, 24, 1, 8192 },
  { METHOD(RWS_FILTER_FLOAT32, RWS_CODEC_STORED), 2048, OUTSIDE, LEAF, 0, 9, 4, 4096 },
  { RWS_METHOD_SCALES8, 1024, OUTSIDE, LEAF, 0, 3, 1, 8192 },
  /* Two lengths and a key before the commands of a hex block, and the
     stride before the planes of a string-planes block. */
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_HEX), 512, OUTSIDE, LEAF, 0, 8 + 16, 1, 4096 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_STRING_PLANES), 4096, OUTSIDE, LEAF, 0, 1, 1, 4096 },
  { METHOD(RWS_FILTER_SHUFFLE8, RWS_CODEC_ZSTD), 1024, OUTSIDE, LEAF, 0, 0, 0, 0 },
  /* A prefix block that names the block before it alone. What the hex
     and string-planes blocks further back decode to is not known to the
     mutator, and it does not need it. */
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD), 4096, OUTSIDE, LEAF, 0, 0, 0, 0 },
  { METHOD(RWS_FILTER_NONE, RWS_CODEC_PREFIX), 4096, OUTSIDE, LEAF, 0, 0, 0, 0 },
  /* 1024 elements packed in a byte each, whose bytes end like a frame,
     and what a delta filter stored, which does too. */
  { METHOD(RWS_FILTER_PACK4, RWS_CODEC_STORED), 512, OUTSIDE, LEAF, 0, 4096 / 4 * PACKED_BITS / 8, 1, 4096 },
  { METHOD(RWS_FILTER_DELTA4, RWS_CODEC_STORED), 512, OUTSIDE, LEAF, 0, 40, 1, 4096 },
  /* The codes of as many elements in bins, in fewer bytes than they pack
     into, which end like a frame as well. */
  { METHOD(RWS_FILTER_PACK4, RWS_CODEC_BINS), 512, OUTSIDE, LEAF, 0, 300, 1, 4096 },
};

enum { BLOCKS = sizeof(specs) / sizeof(specs[0]) };

/* What each leaf decodes to, or what its frames do. */
static uint8_t payloads[BLOCKS][4096];

static uint8_t stream[32768];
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

static bool is_prefixed(int b)
{
  return (specs[b].method & RWS_CODEC_MASK) == RWS_CODEC_PREFIX;
}

static bool is_packed(int b)
{
  return specs[b].method >> 4 == RWS_FILTER_PACK4;
}

static bool is_binned(int b)
{
  return is_packed(b) && (specs[b].method & RWS_CODEC_MASK) == RWS_CODEC_BINS;
}

/* Whether the block's bytes are all mutated where they are. */
static bool has_no_frames(int b)
{
  return is_packed(b) || specs[b].method >> 4 == RWS_FILTER_DELTA4;
}

static uint8_t head_byte(size_t i)
{
  return (uint8_t) (0xb0 + i % 16);
}

static void cannot_write(int b)
{
  fprintf(stderr, "cannot write block %d\n", b);
  exit(1);
}

/*
 * What the leaf b decodes to. The block before a prefix block is noise
 * that comes twice, so that it compresses, and the prefix block is the
 * same noise from another place in it: next to nothing with its prefix,
 * and something else with any other.
 */
static void make_payload(int b)
{
  const spec* s = &specs[b];
  if (is_prefixed(b)) {
    for (size_t i = 0; i < s->size; i++)
      payloads[b][i] = payloads[b - 1][(i + 1000) % specs[b - 1].size];
  } else if (b + 1 < BLOCKS && is_prefixed(b + 1)) {
    uint32_t state = (uint32_t) b + 1;
    size_t half = s->size / 2;
    for (size_t i = 0; i < half; i++) {
      state = state * 1664525u + 1013904223u;
      payloads[b][i] = payloads[b][i + half] = (uint8_t) (state >> 24);
    }
  } else {
    for (size_t i = 0; i < s->size; i++)
      payloads[b][i] = (uint8_t) ((i * (size_t) (b + 3)) % 11);
  }
}

/* Writes the leaf b at 'out', and returns its length. */
static size_t write_leaf(uint8_t* out, int b)
{
  const spec* s = &specs[b];
  make_payload(b);

  uint8_t encoded[4096 + 64];
  size_t m = 0;
  if (s->head != 0) {
    uint8_t frames[4096 + 64];
    size_t framed = 0;
    for (int k = 0; k < s->frames; k++) {
      size_t part = s->size / (size_t) s->frames;
      const uint8_t* from = payloads[b] + (size_t) k * part;
      size_t frame = rws_zstd_compress(encoder, from, part, frames + framed, sizeof(frames) - framed);
      if (frame == 0)
        cannot_write(b);
      framed += frame;
    }

    /* bytes of its own, and then its frames */
    size_t own = is_packed(b) ? s->head - framed : s->head;
    for (size_t i = 0; i < own; i++)
      encoded[m++] = head_byte(i);
    memcpy(encoded + m, frames, framed);
    m += framed;
    if (m >= s->decoded)
      cannot_write(b);

    size_t n = put_varint(out, s->decoded);
    out[n++] = s->method;
    if (is_packed(b)) {
      out[n++] = PACKED_BITS;
      n += put_varint(out + n, 0);
    }
    if (!is_packed(b) || is_binned(b))
      n += put_varint(out + n, m);
    memcpy(out + n, encoded, m);
    return n + m;
  }

  size_t n = put_varint(out, s->size);
  out[n++] = s->method;
  if ((s->method & RWS_CODEC_MASK) == RWS_CODEC_STORED) {
    memcpy(out + n, payloads[b], s->size);
    return n + s->size;
  }

  if (is_prefixed(b)) {
    uint32_t back = PREFIX_LENGTH;
    memcpy(encoded, &back, sizeof(back));
    m = rws_zstd_prefix(
      encoder,
      payloads[b],
      s->size,
      payloads[b - 1] + specs[b - 1].size - back,
      back,
      encoded + sizeof(back),
      sizeof(encoded) - sizeof(back)
    );

    /* the test is of the prefix that the mutator finds, so the block has
       to need the one it was given */
    static const uint8_t other[PREFIX_LENGTH];
    uint8_t without[4096];
    if (m != 0 && rws_zstd_unprefix(decoder, encoded + sizeof(back), m, other, back, without, s->size) &&
        memcmp(without, payloads[b], s->size) == 0)
      cannot_write(b);

    if (m != 0)
      m += sizeof(back);
  } else {
    m = rws_zstd_compress(encoder, payloads[b], s->size, encoded, sizeof(encoded));
  }
  if (m == 0 || m >= s->size)
    cannot_write(b);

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

static bool has_digest(const uint8_t* out, size_t n, size_t header)
{
  uint64_t digest;
  memcpy(&digest, out + n - RWS_DIGEST_SIZE, sizeof(digest));
  return digest == rws_hash_stream(out, n - RWS_DIGEST_SIZE, header);
}

/* What one mutation did. */
typedef struct outcome {
  int changed;       /* the block it rewrote, BLOCKS if none, or -1 if it
                        mutated the bytes of the stream instead */
  bool stored_as_is;
  bool head;         /* whether it mutated bytes that are not compressed */
  int count_growth;  /* how many bytes longer a byte count's varint got */
  size_t size;       /* of the mutated stream */
} outcome;

/*
 * Decodes the leaf of 'out' at 'pos' and returns where it ends, or 0 if
 * it is not one the stream could have. For a leaf with bytes of its own,
 * 'own' is where they are, and 'decoded' is what its frames decode to.
 */
static size_t decode_block(
  const uint8_t* out,
  size_t pos,
  int b,
  uint8_t* decoded,
  uint8_t* method,
  const uint8_t** own
) {
  const spec* s = &specs[b];
  size_t size = (size_t) get_varint(out, &pos);
  *method = out[pos++];
  if (is_packed(b)) {
    if (size != s->decoded || *method != s->method || out[pos] != PACKED_BITS || out[pos + 1] != 0)
      return 0;

    pos += 2;
    if (is_binned(b) && get_varint(out, &pos) != s->head)
      return 0;
    *own = out + pos;
    return pos + s->head;
  }

  if (s->head != 0) {
    size_t stored = (size_t) get_varint(out, &pos);
    if (size != s->decoded || *method != s->method || stored < s->head || stored >= size)
      return 0;

    *own = out + pos;
    if (has_no_frames(b))
      return pos + stored;
    if (s->frames != 0 && !rws_zstd_decompress(decoder, out + pos + s->head, stored - s->head, decoded, s->size))
      return 0;
    return s->frames != 0 || stored == s->head ? pos + stored : 0;
  }

  unsigned filter = s->method >> 4;
  if (*method >> 4 != filter)
    return 0;

  if ((*method & RWS_CODEC_MASK) == RWS_CODEC_STORED) {
    if (size > sizeof(payloads[b]))
      return 0;
    memcpy(decoded, out + pos, size);
    return size == s->size || filter == RWS_FILTER_NONE ? pos + size : 0;
  }

  size_t stored = (size_t) get_varint(out, &pos);
  if (size != s->size)
    return 0;

  if ((*method & RWS_CODEC_MASK) == RWS_CODEC_PREFIX) {
    uint32_t back;
    memcpy(&back, out + pos, sizeof(back));
    if (!is_prefixed(b) || back != PREFIX_LENGTH ||
        !rws_zstd_unprefix(
          decoder,
          out + pos + sizeof(back),
          stored - sizeof(back),
          payloads[b - 1] + specs[b - 1].size - back,
          back,
          decoded,
          size
        ))
      return 0;
  } else if (!rws_zstd_decompress(decoder, out + pos, stored, decoded, size)) {
    return 0;
  }
  return pos + stored;
}

/* Checks the leaf b of 'out' at 'pos', which ends by 'limit', and returns
   where it ends, or 0 if it does not decode. */
static size_t check_leaf(const uint8_t* out, size_t pos, size_t limit, int b, unsigned seed, outcome* o)
{
  const spec* s = &specs[b];
  uint8_t decoded[4096];
  uint8_t method;
  const uint8_t* own = NULL;
  size_t end = decode_block(out, pos, b, decoded, &method, &own);
  if (end == 0 || end > limit)
    return 0;

  size_t length = end - pos;
  if (length == block_end[b] - block_start[b] && memcmp(out + pos, stream + block_start[b], length) == 0)
    return end;

  check(o->changed == BLOCKS, "more than one block changed", seed);
  o->changed = b;

  uint8_t expected[4096];
  memcpy(expected, payloads[b], s->size);

  if (has_no_frames(b)) {
    size_t stored = (size_t) (out + end - own);
    const uint8_t* was = stream + block_end[b] - stored;
    o->head = true;
    check(length == block_end[b] - block_start[b] && own[0] == (uint8_t) (was[0] ^ 0xff) &&
            memcmp(own + 1, was + 1, stored - 1) == 0,
          "bytes that end with no frames are not their mutation", seed);
    return end;
  }

  if (s->head != 0) {
    /* either the first of the bytes that are not compressed, or what the
       frames decode to, and not both */
    bool rest = true;
    for (size_t i = 1; i < s->head; i++)
      rest = rest && own[i] == head_byte(i);
    check(rest, "a block's own bytes changed past the first", seed);

    o->head = own[0] != head_byte(0);
    if (o->head)
      check(own[0] == (uint8_t) (head_byte(0) ^ 0xff), "a block's own bytes are not their mutation", seed);
    else
      expected[0] ^= 0xff;
    check(s->frames != 0 || o->head, "a block without frames changed other than in its own bytes", seed);
    if (!o->head)
      check(given_size == s->size && memcmp(given, payloads[b], s->size) == 0,
            "a block's frames were not decoded to what they hold", seed);
    check(memcmp(decoded, expected, s->frames != 0 ? s->size : 0) == 0,
          "a block's frames do not decode to what they did, or to their mutation", seed);
    return end;
  }

  o->stored_as_is = mutated == NULL;
  if (o->stored_as_is) {
    check(s->method == METHOD(RWS_FILTER_NONE, RWS_CODEC_ZSTD) && (method & RWS_CODEC_MASK) == RWS_CODEC_STORED &&
            memcmp(decoded, payloads[b], s->size) == 0,
          "a block stored as it was does not decode to what it did", seed);
  } else {
    /* A wrong prefix would go unnoticed in what the block decodes to: put
       back, it restores what compressing with the wrong one took out. */
    check(given_size == s->size && memcmp(given, payloads[b], s->size) == 0,
          "a block was not decoded to what it holds", seed);
    expected[0] ^= 0xff;
    check(memcmp(decoded, expected, s->size) == 0, "a block does not decode to its mutation", seed);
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

  check(has_digest(out, n, HEADER), "the digest is not that of the mutated stream", seed);

  outcome o = { BLOCKS, false, false, 0, n };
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

static int check_stream(void)
{
  encoder = rws_zstd_encoder_create();
  decoder = rws_zstd_decoder_create();
  if (encoder == NULL || decoder == NULL) {
    fprintf(stderr, "cannot make a Zstandard context\n");
    return 1;
  }
  make_stream();

  bool all;
  int leaves = 0;
  for (int b = 0; b < BLOCKS; b++)
    leaves += specs[b].header == LEAF;
  size_t found = rws_fuzz_blocks(stream, stream_size, &all);
  check(found == (size_t) leaves && all, "the mutator does not find every block", 0);

  /* With a codec that there is not, the second block inside the first
     holder ends the blocks that are found there. */
  static uint8_t broken[sizeof(stream)];
  memcpy(broken, stream, stream_size);
  size_t at = block_start[5];
  get_varint(broken, &at);
  broken[at] |= RWS_CODEC_MASK;
  found = rws_fuzz_blocks(broken, stream_size, &all);
  check(found == (size_t) leaves - 1 && !all, "a block that is not found inside another goes unnoticed", 0);

  int fallbacks = 0;
  int stores = 0;
  int longer = 0;
  int shorter = 0;
  int rewrites[BLOCKS] = { 0 };
  int heads[BLOCKS] = { 0 };
  for (unsigned seed = 0; seed < 2000; seed++) {
    outcome o = check_mutation(seed, 65536);
    if (o.changed < 0)
      fallbacks++;
    else if (o.changed < BLOCKS && o.stored_as_is)
      stores++;
    else if (o.changed < BLOCKS && o.head)
      heads[o.changed]++;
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
    if (specs[b].header != LEAF)
      continue;
    if (has_no_frames(b))
      check(rewrites[b] == 0, "bytes that end with no frames were taken for a frame", (unsigned) b);
    else if (specs[b].frames != 0 || specs[b].head == 0)
      check(rewrites[b] > 0, "what a block decodes to was never mutated", (unsigned) b);
    if (specs[b].head != 0)
      check(heads[b] > 0, "a block's own bytes were never mutated", (unsigned) b);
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
         "rewrites of each block and of its own bytes:",
         fallbacks, stores, longer, shorter);
  for (int b = 0; b < BLOCKS; b++) {
    if (specs[b].header == LEAF)
      printf(" %d+%d", rewrites[b], heads[b]);
  }
  printf("\n");
  return 0;
}

/* ---- the files that the fuzzer starts from ---- */

/* The longest input that libFuzzer makes: 'max_len' in the fuzzer's
   options. It starts from no more than that much of a longer file. */
static size_t longest_input(const char* path)
{
  FILE* file = fopen(path, "r");
  if (file == NULL) {
    fprintf(stderr, "cannot open '%s'\n", path);
    exit(1);
  }

  unsigned long length = 0;
  char line[256];
  while (length == 0 && fgets(line, sizeof(line), file) != NULL)
    sscanf(line, " max_len = %lu", &length);
  fclose(file);

  if (length == 0) {
    fprintf(stderr, "'%s' sets no max_len\n", path);
    exit(1);
  }
  return (size_t) length;
}

/* More than a seed can be and still be read whole: see longest_input(). */
static uint8_t seed_bytes[1 << 20];
static uint8_t rewritten[sizeof(seed_bytes)];

static void wrong(const char* path, const char* what)
{
  fprintf(stderr, "%s: %s\n", path, what);
  failures++;
}

/*
 * Whether a rewrite of the block may fail. A block that stores nothing,
 * as elements packed in no bits do, has nothing to mutate. One frame is
 * put in place of the frames a compressed block had, and shuffled elements
 * cannot be stored as they are when that frame is not smaller than they
 * are; the writer may have made one frame of each byte plane.
 */
static bool may_refuse(const rws_fuzz_block* b)
{
  if (b->stored == 0)
    return true;

  unsigned filter = b->method >> 4;
  bool shuffled = filter == RWS_FILTER_SHUFFLE4 || filter == RWS_FILTER_SHUFFLE8;
  if (!shuffled || (b->method & RWS_CODEC_MASK) != RWS_CODEC_ZSTD || b->filtered > RWS_BLOCK_SIZE)
    return false;

  static uint8_t elements[RWS_BLOCK_SIZE];
  static uint8_t frame[RWS_BLOCK_SIZE];
  return rws_zstd_decompress(decoder, seed_bytes + b->data, b->stored, elements, b->filtered) &&
         rws_zstd_compress(encoder, elements, b->filtered, frame, b->filtered - 1) == 0;
}

/*
 * A file that the fuzzer starts from is no longer than its longest input.
 * In a format fixture, which a writer made, the mutator finds every block
 * and rewrites each one that stores anything, within the fuzzer's longest
 * input and however its random numbers fall. With a mutation that changes
 * nothing, the stream then has as many blocks as before, and the digest
 * of what it holds; that it reads as before takes a reader, which this
 * does not have.
 */
static void check_seed(const char* path, bool fixture, size_t longest, size_t* blocks, size_t* empty, size_t* refused)
{
  FILE* file = fopen(path, "rb");
  if (file == NULL) {
    wrong(path, "cannot be opened");
    return;
  }
  size_t size = fread(seed_bytes, 1, sizeof(seed_bytes), file);
  bool read = !ferror(file);
  fclose(file);

  if (!read) {
    wrong(path, "cannot be read");
    return;
  }
  if (size > longest) {
    wrong(path, "is longer than max_len in the fuzzer's options, so the fuzzer would start from a part of it");
    return;
  }
  if (!fixture || size <= RWS_BITMAP_OFFSET + (size_t) RWS_DIGEST_SIZE)
    return;

  bool all;
  size_t n = rws_fuzz_blocks(seed_bytes, size, &all);
  if (!(seed_bytes[RWS_BITMAP_OFFSET] & RWS_HEADER_BLOCKS)) {
    if (n != 0)
      wrong(path, "has blocks without saying so");
    return;
  }
  if (!all || n == 0) {
    wrong(path, "has blocks that the mutator does not find");
    return;
  }

  size_t header = RWS_BITMAP_OFFSET + (size_t) seed_bytes[RWS_LENGTH_OFFSET];
  size_t room = longest < sizeof(rewritten) ? longest : sizeof(rewritten);
  for (size_t i = 0; i < n; i++) {
    bool done = false;
    rws_fuzz_block found = { 0, 0, 0, 0 };
    for (unsigned seed = 0; seed < 8; seed++) {
      memcpy(rewritten, seed_bytes, size);
      size_t m = rws_fuzz_rewrite(rewritten, size, room, i, seed, &found);
      if (m == 0)
        continue;

      done = true;
      bool still_all;
      if (rws_fuzz_blocks(rewritten, m, &still_all) != n || !still_all || !has_digest(rewritten, m, header)) {
        fprintf(stderr, "%s: block %lu, seed %u: the rewritten stream is not one of as many blocks\n", path,
                (unsigned long) i, seed);
        failures++;
      }
    }

    *empty += found.stored == 0;
    *refused += !done && found.stored != 0;
    if (!done && !may_refuse(&found)) {
      fprintf(stderr, "%s: block %lu, of method 0x%02x, is never rewritten\n", path, (unsigned long) i, found.method);
      failures++;
    }
  }
  *blocks += n;
}

static int check_seeds(int argc, char** argv)
{
  size_t longest = longest_input(argv[1]);
  flips = false;

  encoder = rws_zstd_encoder_create();
  decoder = rws_zstd_decoder_create();
  if (encoder == NULL || decoder == NULL) {
    fprintf(stderr, "cannot make a Zstandard context\n");
    return 1;
  }

  bool fixture = false;
  size_t files = 0;
  size_t fixtures = 0;
  size_t blocks = 0;
  size_t empty = 0;
  size_t refused = 0;
  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--fixtures") == 0) {
      fixture = true;
    } else if (strcmp(argv[i], "--seeds") == 0) {
      fixture = false;
    } else {
      check_seed(argv[i], fixture, longest, &blocks, &empty, &refused);
      files++;
      fixtures += fixture;
    }
  }

  if (fixtures == 0 || blocks == 0) {
    fprintf(stderr, "no format fixtures with blocks were given\n");
    return 1;
  }
  if (failures > 0)
    return 1;

  printf(
    "%lu files of at most %lu bytes; %lu blocks of %lu fixtures: %lu store nothing, %lu not rewritten\n",
    (unsigned long) files,
    (unsigned long) longest,
    (unsigned long) blocks,
    (unsigned long) fixtures,
    (unsigned long) empty,
    (unsigned long) refused
  );
  return 0;
}

/* With no arguments, checks the mutator on a stream made here. With the
   fuzzer's options, "--fixtures" and the format fixtures, and "--seeds"
   and the other files the fuzzer starts from, checks those. */
int main(int argc, char** argv)
{
  return argc > 1 ? check_seeds(argc, argv) : check_stream();
}
