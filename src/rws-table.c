#include <stdlib.h>

#include "rws-internal.h"

#define RWS_TABLE_INITIAL_BITS 10

void rws_table_grow(rws_table* table)
{
  int bits = table->capacity == 0 ? RWS_TABLE_INITIAL_BITS : (64 - table->shift) + 1;
  size_t capacity = (size_t) 1 << bits;

  SEXP* keys = calloc(capacity, sizeof(SEXP) + sizeof(uint32_t));
  if (keys == NULL)
    Rf_error("rws: cannot allocate a table of %.0f entries", (double) capacity);

  uint32_t* ids = (uint32_t*) (keys + capacity);
  rws_table grown = { keys, ids, capacity, table->count, 64 - bits };
  for (size_t i = 0; i < table->capacity; i++) {
    SEXP key = table->keys[i];
    if (key != NULL) {
      size_t index = rws_table_find(&grown, key);
      keys[index] = key;
      ids[index] = table->ids[i];
    }
  }

  free(table->keys);
  *table = grown;
}

void rws_table_free(rws_table* table)
{
  free(table->keys);
  memset(table, 0, sizeof(*table));
}

bool rws_table_get(const rws_table* table, SEXP key, uint32_t* value)
{
  if (table->capacity == 0)
    return false;

  size_t index = rws_table_find(table, key);
  if (table->keys[index] == NULL)
    return false;

  *value = table->ids[index];
  return true;
}
