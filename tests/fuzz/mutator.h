#ifndef RWS_FUZZ_MUTATOR_H
#define RWS_FUZZ_MUTATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* As LLVMFuzzerCustomMutator(): see mutator.c. */
size_t rws_fuzz_mutate(uint8_t* data, size_t size, size_t max_size, unsigned int seed);

/*
 * For the tests of the mutator. The number of blocks of the stream that
 * hold no others, and in 'all' whether it found the stream's blocks up to
 * the digest: the blocks behind one that it cannot step over are not
 * counted.
 */
size_t rws_fuzz_blocks(const uint8_t* data, size_t size, bool* all);

/* A block of those, as it was before rws_fuzz_rewrite() rewrote it. */
typedef struct rws_fuzz_block {
  uint8_t method;
  size_t data;     /* where what it stores starts in the stream */
  size_t stored;   /* how many bytes that is */
  size_t filtered; /* how many bytes its codec makes of them */
} rws_fuzz_block;

/*
 * Rewrites the block at 'index' of those, as rws_fuzz_mutate() would have
 * if it had chosen that one, and says in 'found' which block that was.
 * Returns the stream's new size, or 0 if the block was not rewritten.
 */
size_t rws_fuzz_rewrite(
  uint8_t* data,
  size_t size,
  size_t max_size,
  size_t index,
  unsigned int seed,
  rws_fuzz_block* found
);

#endif
