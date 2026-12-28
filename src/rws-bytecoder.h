#ifndef RWS_BYTECODER_H
#define RWS_BYTECODER_H

/*
 * The coder of bytes that are not the elements of a vector, for experimental
 * mode: structure, attributes, code and strings. Its model lasts from one
 * block to the next, on both sides, so that it knows by the later blocks
 * what the earlier ones held.
 *
 * It includes no R headers and calls nothing of R. What a reader computes
 * from the bytes has to come out the same on every platform, so the model
 * uses integers only.
 *
 * The blocks of a stream that take part are RWS_CODEC_MODEL,
 * RWS_CODEC_LEARNED and RWS_CODEC_LEARNED_BLOCK, in the order that they
 * are written in: see rws-format.h. A writer gives every such block to
 * rws_bc_encode(), and writes what that made of it only where nothing
 * else takes less. A reader gives a block of the first codec to
 * rws_bc_decode() and the bytes of one of the others to rws_bc_learn(),
 * and its model is then what the writer's was after the same block.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rws_bc_model rws_bc_model;

/* What a block holds, for a model that tells kinds of bytes apart. */
#define RWS_BC_TEXT 0u

/* NULL if there is no memory for it. */
rws_bc_model* rws_bc_create(void);

/* Add bytes to the match history alone, between blocks. The parsers
   and the probabilities keep learning only from bytes of the stream. */
void rws_bc_seed(rws_bc_model* model, const uint8_t* bytes, size_t n);

/* Accepts NULL. */
void rws_bc_free(rws_bc_model* model);

/*
 * Code 'n' bytes into 'dest', which has room for 'capacity'. Returns the
 * coded size, or zero if they do not fit. Either way the model has taken
 * the block in, as rws_bc_learn() would have.
 */
size_t rws_bc_encode(
  rws_bc_model* model,
  unsigned kind,
  const uint8_t* data,
  size_t n,
  uint8_t* dest,
  size_t capacity
);

/*
 * Decode 'size' bytes into exactly 'n' bytes at 'dest'. Returns false if
 * they are not what rws_bc_encode() makes of that many, having written no
 * further than 'n' bytes. The model is of no more use after that.
 */
bool rws_bc_decode(
  rws_bc_model* model,
  unsigned kind,
  const uint8_t* data,
  size_t size,
  uint8_t* dest,
  size_t n
);

/* Take in 'n' bytes that are stored as they are. */
void rws_bc_learn(rws_bc_model* model, unsigned kind, const uint8_t* data, size_t n);

#endif /* RWS_BYTECODER_H */
