#ifndef RWS_ZSTD_H
#define RWS_ZSTD_H

/*
 * The only way into the Zstandard library. See rws-zstd.c.
 * A block decodes to at most RWS_BLOCK_SIZE bytes. Its prefix
 * can contain up to RWS_PREFIX_SIZE bytes.
 */

#include <stdbool.h>
#include <stddef.h>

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
size_t rws_zstd_compress(rws_zstd_encoder* encoder, const void* source, size_t n, void* dest, size_t capacity);

/* Also try level 5 or 6 for text and metadata. */
size_t rws_zstd_text(rws_zstd_encoder* encoder, const void* source, size_t n, void* dest, size_t capacity, int level);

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
size_t rws_zstd_raw_frame(const void* source, size_t n, void* dest, size_t capacity);

/*
 * Decompress 'source_size' bytes into exactly 'n' bytes at 'dest'. Returns
 * false, having written no further than 'n' bytes, if the input is not a
 * valid compression of that many. The input can be one frame or several,
 * one after another.
 */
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
