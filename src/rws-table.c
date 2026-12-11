#include <stdlib.h>

#include "rws-internal.h"

#define RWS_TABLE_INITIAL_BITS 10

static inline size_t table_index(const rws_table* table, SEXP key)
{
  /* Fibonacci hashing: the high bits of the product depend on every bit of
     the address, including the low ones that alignment leaves constant. */
  return (size_t) (((uint64_t) (uintptr_t) key * UINT64_C(0x9E3779B97F4A7C15)) >> table->shift);
}

static rws_slot* table_find(const rws_table* table, SEXP key)
{
  size_t mask = table->capacity - 1;
  size_t index = table_index(table, key);

  for (;;) {
    rws_slot* slot = &table->slots[index];
    if (slot->key == key || slot->key == NULL)
      return slot;

    index = (index + 1) & mask;
  }
}

static void table_grow(rws_table* table)
{
  int bits = table->capacity == 0 ? RWS_TABLE_INITIAL_BITS : (64 - table->shift) + 1;
  size_t capacity = (size_t) 1 << bits;

  rws_slot* slots = calloc(capacity, sizeof(rws_slot));
  if (slots == NULL)
    Rf_error("rws: cannot allocate a table of %.0f entries", (double) capacity);

  rws_table grown = { slots, capacity, table->count, 64 - bits };
  for (size_t i = 0; i < table->capacity; i++) {
    const rws_slot* slot = &table->slots[i];
    if (slot->key != NULL)
      *table_find(&grown, slot->key) = *slot;
  }

  free(table->slots);
  *table = grown;
}

void rws_table_free(rws_table* table)
{
  free(table->slots);
  memset(table, 0, sizeof(*table));
}

bool rws_table_get(const rws_table* table, SEXP key, uint32_t* value)
{
  if (table->capacity == 0)
    return false;

  const rws_slot* slot = table_find(table, key);
  if (slot->key == NULL)
    return false;

  *value = slot->value;
  return true;
}

uint32_t* rws_table_insert(rws_table* table, SEXP key, bool* inserted)
{
  /* Growing before the lookup keeps the table at most 5/8 full, so that
     table_find() always reaches an empty slot. */
  if ((table->count + 1) * 8 > table->capacity * 5)
    table_grow(table);

  rws_slot* slot = table_find(table, key);
  *inserted = slot->key == NULL;
  if (*inserted) {
    slot->key = key;
    table->count++;
  }

  return &slot->value;
}
