#include <stdlib.h>

#include "rws-internal.h"

#define RWS_TABLE_INITIAL_BITS 10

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
      *rws_table_find(&grown, slot->key) = *slot;
  }

  free(table->slots);
  *table = grown;
}

void rws_table_free(rws_table* table)
{
  free(table->slots);
  memset(table, 0, sizeof(*table));
}

uint32_t* rws_table_insert(rws_table* table, SEXP key, bool* inserted)
{
  /* Growing before the lookup keeps the table at most 5/8 full, so that
     rws_table_find() always reaches an empty slot. */
  if ((table->count + 1) * 8 > table->capacity * 5)
    table_grow(table);

  rws_slot* slot = rws_table_find(table, key);
  *inserted = slot->key == NULL;
  if (*inserted) {
    slot->key = key;
    table->count++;
  }

  return &slot->value;
}
