#include <stdlib.h>

#include "rws-internal.h"

#define RWS_TABLE_INITIAL_BITS 10

RWS_ENSURES(table->capacity > 0) RWS_PRESERVES(table, count)
static void resize_table(rws_table* table, unsigned shift)
{
  size_t capacity = rws_slot_capacity(shift, sizeof(SEXP) + sizeof(uint32_t));

  SEXP* keys = calloc(capacity, sizeof(SEXP) + sizeof(uint32_t));
  if (keys == NULL)
    rws_no_memory("rws: cannot allocate a table of %.0f entries", (double) capacity);

  uint32_t* ids = (uint32_t*) (keys + capacity);
  size_t previous = table->capacity;
  SEXP* old_keys = table->keys;
  uint32_t* old_ids = table->ids;
  table->capacity = capacity;
  table->shift = shift;
  table->keys = keys;
  table->ids = ids;

  for (size_t i = 0; i < previous; i++) {
    SEXP key = old_keys[i];
    if (key != NULL) {
      size_t index = rws_table_find(table, key);
      keys[index] = key;
      ids[index] = old_ids[i];
    }
  }

  free(old_keys);
}

void rws_table_grow(rws_table* table)
{
  unsigned shift = table->capacity == 0 ? 64 - RWS_TABLE_INITIAL_BITS : table->shift - 1;
  resize_table(table, shift);
}

/* Start with an empty table of at least 2^bits slots. */
void rws_table_reset(rws_table* table, int bits)
{
  unsigned shift = 64 - (unsigned) bits;
  if (table->capacity < rws_slot_capacity(shift, sizeof(SEXP) + sizeof(uint32_t))) {
    rws_table_free(table);
    resize_table(table, shift);
  } else {
    memset(table->keys, 0, table->capacity * sizeof(SEXP));
    table->count = 0;
  }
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
