#ifndef RWS_ZSTD_H
#define RWS_ZSTD_H

/*
 * The only way into the bundled Zstandard library; see rws-zstd.c. Sizes
 * are at most RWS_BLOCK_SIZE.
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

/*
 * Compress 'n' bytes that are 'planes' parts of equal size, each part by
 * itself, into 'dest' one after another. Returns the size of them all, or
 * zero as rws_zstd_compress() does. rws_zstd_decompress() reads the result
 * as it reads that of rws_zstd_compress().
 */
size_t rws_zstd_compress_planes(
  rws_zstd_encoder* encoder,
  const void* source,
  size_t n,
  unsigned planes,
  void* dest,
  size_t capacity
);

/*
 * Decompress 'source_size' bytes into exactly 'n' bytes at 'dest'. Returns
 * false, having written no further than 'n' bytes, if the input is not a
 * valid compression of that many.
 */
bool rws_zstd_decompress(rws_zstd_decoder* decoder, const void* source, size_t source_size, void* dest, size_t n);

#endif /* RWS_ZSTD_H */
