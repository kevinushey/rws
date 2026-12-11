#ifndef RWS_LZ4_H
#define RWS_LZ4_H

/*
 * The only way into the bundled LZ4 library; see rws-lz4.c. Sizes are at
 * most RWS_BLOCK_SIZE, well inside what LZ4 can take in one call.
 */

#include <stdbool.h>
#include <stddef.h>

/* The most bytes that compressing 'n' bytes can produce. */
size_t rws_lz4_bound(size_t n);

/*
 * Compress 'n' bytes into 'dest', which has room for 'capacity'. Returns
 * the compressed size, or zero if it does not fit.
 */
size_t rws_lz4_compress(const void* source, size_t n, void* dest, size_t capacity);

/*
 * Decompress 'source_size' bytes into exactly 'n' bytes at 'dest'. Returns
 * false, having written no further than 'n' bytes, if the input is not a
 * valid compression of that many.
 */
bool rws_lz4_decompress(const void* source, size_t source_size, void* dest, size_t n);

#endif /* RWS_LZ4_H */
