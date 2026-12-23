#ifndef RWS_FUZZ_MUTATOR_H
#define RWS_FUZZ_MUTATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* As LLVMFuzzerCustomMutator(): see mutator.c. */
size_t rws_fuzz_mutate(uint8_t* data, size_t size, size_t max_size, unsigned int seed);

/*
 * For the tests of the mutator. The number of blocks of the stream that
 * it can rewrite, and in 'all' whether it found the stream's blocks up to
 * the digest: the blocks behind one that it cannot step over are not
 * counted.
 */
size_t rws_fuzz_blocks(const uint8_t* data, size_t size, bool* all);

/* Rewrites the block at 'index' of those, as rws_fuzz_mutate() would have
   if it had chosen that one, and says what its method byte was. Returns
   the stream's new size, or 0 if the block was not rewritten. */
size_t rws_fuzz_rewrite(uint8_t* data, size_t size, size_t max_size, size_t index, unsigned int seed, uint8_t* method);

#endif
