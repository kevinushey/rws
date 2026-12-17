/*
 * Checks that the mutator in mutator.c rewrites one block of a stream so
 * that the block decodes to what LLVMFuzzerMutate() made of it, leaves the
 * other blocks as they were, stays within the room it is given, and ends
 * the stream with the digest of what it then holds. The stream is made
 * here, so where its blocks are is known without parsing them as the
 * mutator does.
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

/* The blocks of the stream, and what each decodes to. */
enum { BLOCKS = 3, ZSTD = 0, STORED = 1, SHUFFLED = 2 };

static const size_t sizes[BLOCKS] = { 4096, 64, 1024 };
static const uint8_t filters[BLOCKS] = { RWS_FILTER_NONE, RWS_FILTER_NONE, RWS_FILTER_SHUFFLE8 };
static uint8_t payloads[BLOCKS][4096];

static uint8_t stream[16384];
static size_t stream_size;
static size_t block_start[BLOCKS + 1];

/* The header up to the end of its bitmap, which the digest hashes last. */
enum { HEADER = RWS_BITMAP_OFFSET + 8 };

static rws_zstd_encoder* encoder;
static rws_zstd_decoder* decoder;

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
  memcpy(stream + n, "\x05UTF-8", 6);
  n += 6;

  for (int b = 0; b < BLOCKS; b++) {
    for (size_t i = 0; i < sizes[b]; i++)
      payloads[b][i] = (uint8_t) ((i * (b + 3)) % 11);

    block_start[b] = n;
    n += put_varint(stream + n, sizes[b]);
    if (b == STORED) {
      stream[n++] = (uint8_t) (filters[b] << 4 | RWS_CODEC_STORED);
      memcpy(stream + n, payloads[b], sizes[b]);
      n += sizes[b];
      continue;
    }

    uint8_t encoded[4096];
    size_t m = rws_zstd_compress(encoder, payloads[b], sizes[b], encoded, sizeof(encoded));
    if (m == 0) {
      fprintf(stderr, "cannot compress block %d\n", b);
      exit(1);
    }
    stream[n++] = (uint8_t) (filters[b] << 4 | RWS_CODEC_ZSTD);
    n += put_varint(stream + n, m);
    memcpy(stream + n, encoded, m);
    n += m;
  }
  block_start[BLOCKS] = n;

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

/* Decodes the block of 'out' at 'pos' and returns where it ends, or 0 if
   it is not one the stream could have. */
static size_t decode_block(const uint8_t* out, size_t pos, int b, uint8_t* decoded, uint8_t* method)
{
  size_t size = (size_t) get_varint(out, &pos);
  *method = out[pos++];
  if (*method >> 4 != filters[b])
    return 0;

  if ((*method & RWS_CODEC_MASK) == RWS_CODEC_STORED) {
    if (size > sizeof(payloads[b]))
      return 0;
    memcpy(decoded, out + pos, size);
    return size == sizes[b] || filters[b] == RWS_FILTER_NONE ? pos + size : 0;
  }

  size_t stored = (size_t) get_varint(out, &pos);
  if (size != sizes[b] || !rws_zstd_decompress(decoder, out + pos, stored, decoded, size))
    return 0;
  return pos + stored;
}

/* Checks one mutation of the stream, and says which block it changed:
   BLOCKS if none, -1 if it mutated the bytes of the stream instead. */
static int check_mutation(unsigned seed, size_t room, bool* stored_as_is)
{
  static uint8_t out[sizeof(stream) + 65536];
  memcpy(out, stream, stream_size);
  mutated = NULL;
  size_t n = rws_fuzz_mutate(out, stream_size, stream_size + room, seed);
  check(n <= stream_size + room, "the stream outgrew its room", seed);

  check(has_digest(out, n), "the digest is not that of the mutated stream", seed);

  if (mutated == out) {
    check(n == stream_size && out[0] == (uint8_t) (stream[0] ^ 0xff) &&
            memcmp(out + 1, stream + 1, block_start[BLOCKS] - 1) == 0,
          "a mutation of the stream's bytes changed more than they were", seed);
    return -1;
  }
  check(memcmp(out, stream, block_start[0]) == 0, "the header changed", seed);

  int changed = BLOCKS;
  size_t pos = block_start[0];
  for (int b = 0; b < BLOCKS; b++) {
    uint8_t decoded[4096];
    uint8_t method;
    size_t end = decode_block(out, pos, b, decoded, &method);
    if (end == 0 || end > n - RWS_DIGEST_SIZE) {
      check(false, "a block does not decode", seed);
      return BLOCKS;
    }

    size_t length = end - pos;
    bool same = length == block_start[b + 1] - block_start[b] && memcmp(out + pos, stream + block_start[b], length) == 0;
    if (!same) {
      check(changed == BLOCKS, "more than one block changed", seed);
      changed = b;

      *stored_as_is = mutated == NULL;
      if (*stored_as_is) {
        check(b == ZSTD && (method & RWS_CODEC_MASK) == RWS_CODEC_STORED &&
                memcmp(decoded, payloads[b], sizes[b]) == 0,
              "a block stored as it was does not decode to what it did", seed);
      } else {
        uint8_t expected[4096];
        memcpy(expected, payloads[b], sizes[b]);
        expected[0] ^= 0xff;
        check(memcmp(decoded, expected, sizes[b]) == 0, "a block does not decode to its mutation", seed);
      }
    }
    pos = end;
  }
  check(pos == n - RWS_DIGEST_SIZE, "the digest does not follow the blocks", seed);
  return changed;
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
  int rewrites[BLOCKS] = { 0 };
  for (unsigned seed = 0; seed < 1000; seed++) {
    bool stored_as_is = false;
    int changed = check_mutation(seed, 65536, &stored_as_is);
    if (changed < 0)
      fallbacks++;
    else if (changed < BLOCKS && stored_as_is)
      stores++;
    else if (changed < BLOCKS)
      rewrites[changed]++;
    else
      check(false, "the mutator changed nothing", seed);
  }

  check(fallbacks > 0, "the stream's bytes were never mutated", 0);
  check(stores > 0, "no compressed block was stored as it was", 0);
  for (int b = 0; b < BLOCKS; b++)
    check(rewrites[b] > 0, "a block was never rewritten", (unsigned) b);

  /* Without room to grow, a rewrite that would grow gives way to a
     mutation of the stream's bytes. */
  for (unsigned seed = 0; seed < 1000; seed++) {
    bool stored_as_is = false;
    check_mutation(seed, 0, &stored_as_is);
  }

  rws_zstd_encoder_free(encoder);
  rws_zstd_decoder_free(decoder);
  if (failures > 0)
    return 1;

  printf("%d mutations of the stream's bytes, %d blocks stored as they were, rewrites of each block: %d %d %d\n",
         fallbacks, stores, rewrites[0], rewrites[1], rewrites[2]);
  return 0;
}
