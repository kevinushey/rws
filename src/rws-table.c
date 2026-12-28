#include <stdlib.h>

#include "rws-internal.h"

#define RWS_TABLE_INITIAL_BITS 10

/* The parts that a table of RWS_TABLE_LARGE slots or more is moved in. */
#define RWS_TABLE_PARTS 16

size_t rws_table_cuts = 0;

/* Give back all but the first 'n' bytes of a block. realloc() can move
   the block, and is free not to make it smaller. */
static void* cut_block(void* block, size_t n)
{
  rws_table_cuts++;
  void* cut = realloc(block, n);
  return cut == NULL ? block : cut;
}

static void resize_table(rws_table* table, int bits)
{
  size_t capacity = (size_t) 1 << bits;

  SEXP* keys = calloc(capacity, sizeof(SEXP));
  uint32_t* ids = calloc(capacity, sizeof(uint32_t));
  if (keys == NULL || ids == NULL) {
    free(keys);
    free(ids);
    rws_no_memory("rws: cannot allocate a table of %.0f entries", (double) capacity);
  }

  rws_table grown = { keys, ids, capacity, table->count, 64 - bits };

  /*
   * Both tables are live while the entries move, 36 bytes for each old
   * slot, and that was the most memory that a save without compression
   * took (#728). So the last part of a large table goes first, and the
   * ends of the old blocks are given back a part at a time. A slot is the
   * high bits of a hash, so the new table fills from its end as well, and
   * what comes before that are pages that calloc() has yet to give it. At
   * the most there are then 24 bytes and a part's worth for each old slot.
   *
   * Within a part the entries go first to last, as they do in a table
   * moved whole. Of the keys that share a run of slots, the ones that
   * were there first then stay nearest their own slots, and those are the
   * keys looked up most: the words of a text, say. With a table moved
   * last to first, a save of such a text took a tenth longer.
   *
   * This counts on realloc() releasing the end of a large block that it
   * makes smaller, which glibc and macOS do. Where it does not, nothing
   * is lost but the calls. Only a large table is cut. The system takes
   * the pages back there and then, which free() can leave for later: on
   * macOS a table took a quarter to a half longer to move, which the
   * few MiB of a smaller one are not worth.
   */
  SEXP* old_keys = table->keys;
  uint32_t* old_ids = table->ids;
  size_t old = table->capacity;
  size_t part = old >= RWS_TABLE_LARGE ? old / RWS_TABLE_PARTS : old;
  for (size_t end = old; end > 0; end -= part) {
    size_t begin = end - part;
    for (size_t i = begin; i < end; i++) {
      SEXP key = old_keys[i];
      if (key != NULL) {
        size_t index = rws_table_find(&grown, key);
        keys[index] = key;
        ids[index] = old_ids[i];
      }
    }

    if (begin > 0) {
      old_keys = cut_block(old_keys, begin * sizeof(SEXP));
      old_ids = cut_block(old_ids, begin * sizeof(uint32_t));
    }
  }

  free(old_keys);
  free(old_ids);
  *table = grown;
}

void rws_table_grow(rws_table* table)
{
  int bits = table->capacity == 0 ? RWS_TABLE_INITIAL_BITS : (64 - table->shift) + 1;
  resize_table(table, bits);
}

/* Start with an empty table of at least 2^bits slots. */
void rws_table_reset(rws_table* table, int bits)
{
  if (table->capacity < (size_t) 1 << bits) {
    rws_table_free(table);
    resize_table(table, bits);
  } else {
    memset(table->keys, 0, table->capacity * sizeof(SEXP));
    table->count = 0;
  }
}

void rws_table_free(rws_table* table)
{
  free(table->keys);
  free(table->ids);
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
