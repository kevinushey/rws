#ifndef RWS_ZSTD_H
#define RWS_ZSTD_H

/*
 * The only way into the Zstandard library. See rws-zstd.c.
 * A block decodes to at most RWS_BLOCK_SIZE bytes. Its prefix
 * can contain up to RWS_PREFIX_SIZE bytes.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rws-bounds.h"

/*
 * XXH64 with seed 0, from the copy of xxHash that Zstandard bundles. A
 * stream's digest covers what follows its header before the header
 * itself: see RWS_DIGEST_SIZE.
 */
typedef struct rws_hash rws_hash;

/* NULL if there is no memory for it. */
rws_hash* rws_hash_create(void);

/* Accepts NULL. */
void rws_hash_free(rws_hash* hash);

void rws_hash_update(rws_hash* hash, const void* data, size_t n);

/* Make 'to' the hash of what 'from' has been given so far. */
void rws_hash_copy(rws_hash* to, const rws_hash* from);

uint64_t rws_hash_digest(const rws_hash* hash);

/* The digest of a stream of 'size' bytes in memory, without its digest. */
uint64_t rws_hash_stream(const void* data, size_t size, size_t header_size);

/* The same hash of 'n' bytes in one call, for bytes that are all at hand. */
uint64_t rws_hash_bytes(const void* data, size_t n);

/* What Zstandard keeps from one block to the next, to save setting it up for each. */
typedef struct rws_zstd_encoder rws_zstd_encoder;
typedef struct rws_zstd_decoder rws_zstd_decoder;

/* Each returns NULL if there is no memory for it. */
rws_zstd_encoder* rws_zstd_encoder_create(void);
rws_zstd_decoder* rws_zstd_decoder_create(void);

/* Each accepts NULL. */
void rws_zstd_encoder_free(rws_zstd_encoder* encoder);
void rws_zstd_decoder_free(rws_zstd_decoder* decoder);

/* The most bytes that compressing 'n' bytes can produce. */
size_t rws_zstd_bound(size_t n);

/*
 * Compress 'n' bytes into 'dest', which has room for 'capacity'. Returns
 * the compressed size, or zero if that cannot be done: the output does not
 * fit, or there is no memory to compress with.
 */
RWS_RETURNS_AT_MOST(capacity)
size_t rws_zstd_compress(rws_zstd_encoder* encoder, const void* source, size_t n, void* dest, size_t capacity);

/* Also try level 6 for text and metadata. */
RWS_RETURNS_AT_MOST(capacity)
size_t rws_zstd_text(rws_zstd_encoder* encoder, const void* source, size_t n, void* dest, size_t capacity);

/* The fewest and the most bytes that rws_zstd_raw_frame() writes a frame for. */
#define RWS_ZSTD_RAW_FRAME_MIN_SIZE ((size_t) 256)
#define RWS_ZSTD_RAW_FRAME_MAX_SIZE ((size_t) 65791)

/*
 * Write 'n' bytes into 'dest', which has room for 'capacity', as the frame
 * that rws_zstd_compress() makes of bytes that it cannot make smaller:
 * one that holds them as they are. Nothing is looked for in the bytes,
 * which is the point of it. Returns the size of the frame, or zero if it
 * does not fit, or if 'n' is not a size that such a frame is written for.
 */
RWS_RETURNS_AT_MOST(capacity)
size_t rws_zstd_raw_frame(const void* source, size_t n, void* dest, size_t capacity);

/*
 * Decompress 'source_size' bytes into exactly 'n' bytes at 'dest'. Returns
 * false, having written no further than 'n' bytes, if the input is not a
 * valid compression of that many. The input can be one frame or several,
 * one after another. Each has to have data, and to give the size of it.
 */
RWS_TAKES(source, source_size) RWS_TAKES(dest, n)
bool rws_zstd_decompress(rws_zstd_decoder* decoder, const void* source, size_t source_size, void* dest, size_t n);

/* As above, using the preceding bytes as a raw dictionary. */
size_t rws_zstd_prefix(
  rws_zstd_encoder* encoder,
  const void* source,
  size_t n,
  const void* prefix,
  size_t length,
  void* dest,
  size_t capacity
);

/*
 * The same for one block after another of a text that is all in one buffer,
 * without going over the prefix again for each. A matcher keeps the tables
 * of what it has seen.
 */
typedef struct rws_zstd_matcher rws_zstd_matcher;

/* NULL if there is no memory for it. */
rws_zstd_matcher* rws_zstd_matcher_create(void);

/* Accepts NULL. */
void rws_zstd_matcher_free(rws_zstd_matcher* matcher);

/* How many times it has had to fill its tables anew. Accepts NULL. */
size_t rws_zstd_matcher_starts(const rws_zstd_matcher* matcher);

/* The bytes that the matcher has seen are now 'distance' bytes ahead of
   where they were. Accepts NULL. */
void rws_zstd_matcher_move(rws_zstd_matcher* matcher, size_t distance);

/*
 * Compress the 'n' bytes that follow the 'length' bytes at 'bytes', and give
 * a frame for rws_zstd_unprefix() with those as its prefix. The block has to
 * come after that of the last call in the same buffer. Blocks between the
 * two are taken in as part of the prefix.
 */
RWS_RETURNS_AT_MOST(capacity)
size_t rws_zstd_match(
  rws_zstd_matcher* matcher,
  const uint8_t* bytes,
  size_t length,
  size_t n,
  void* dest,
  size_t capacity
);

RWS_TAKES(source, size) RWS_TAKES(prefix, length) RWS_TAKES(dest, n)
bool rws_zstd_unprefix(
  rws_zstd_decoder* decoder,
  const void* source,
  size_t size,
  const void* prefix,
  size_t length,
  void* dest,
  size_t n
);

#endif /* RWS_ZSTD_H */
