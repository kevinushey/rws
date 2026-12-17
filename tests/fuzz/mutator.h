#ifndef RWS_FUZZ_MUTATOR_H
#define RWS_FUZZ_MUTATOR_H

#include <stddef.h>
#include <stdint.h>

/* As LLVMFuzzerCustomMutator(): see mutator.c. */
size_t rws_fuzz_mutate(uint8_t* data, size_t size, size_t max_size, unsigned int seed);

#endif
