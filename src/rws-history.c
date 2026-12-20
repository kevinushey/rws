#include <stdlib.h>

#include "rws-internal.h"

/* A skipped literal has a size but no bytes to copy. */
static void snapshot_payload(rws_histories* histories, rws_payload* entry)
{
  if (entry->data == NULL || entry->data == entry->snapshot)
    return;

  uint8_t* bytes = realloc(entry->snapshot, entry->size);
  if (bytes == NULL)
    Rf_error("rws: cannot allocate payload cache");

  entry->snapshot = bytes;
  memcpy(bytes, entry->data, entry->size);
  entry->data = bytes;
  histories->copied += entry->size;
}

/* A writer borrows the same bytes as rws_put_payload(), whichever search
   it makes. The reader copies them immediately.
   A skipped literal still takes a slot, but has no bytes to compare. */
static void remember_payload(
  rws_histories* histories,
  uint8_t kind,
  const void* data,
  size_t size,
  uint64_t hash,
  uint32_t rows
)
{
  rws_payloads* cache = &histories->payloads;
  unsigned capacity = cache->budget ? RWS_PAYLOAD_SLOTS : RWS_LEGACY_PAYLOAD_SLOTS;
  if (cache->slots == NULL) {
    cache->slots = calloc(capacity, sizeof(rws_payload));
    if (cache->slots == NULL)
      Rf_error("rws: cannot allocate payload history");
  }

  /* Before either event every slot number agrees with the old ring.
     Earlier references stay valid if a later one sets the feature bit. */
  if (size > RWS_LEGACY_PAYLOAD_MAX || cache->count >= RWS_LEGACY_PAYLOAD_SLOTS)
    cache->extended = true;

  while (cache->count == capacity || (cache->budget && cache->used + size > cache->budget)) {
    unsigned oldest = (cache->next + capacity - cache->count) % capacity;
    rws_payload* entry = &cache->slots[oldest];
    cache->used -= entry->size;
    free(entry->snapshot);
    *entry = (rws_payload) { 0 };
    cache->count--;
  }

  rws_payload* entry = &cache->slots[cache->next];
  *entry = (rws_payload) { data, NULL, size, hash, kind, rows };
  cache->used += size;
  cache->count++;
  cache->next = (cache->next + 1) % capacity;
  if (!histories->borrow)
    snapshot_payload(histories, entry);
  else {
    /* Pending borrows form a suffix. Eviction can remove part of it. */
    cache->pending++;
    if (cache->pending > cache->count)
      cache->pending = cache->count;
  }
}

/* Called once per complete literal, before attributes and any deferred
   callback. References never get here. Use the original column order for
   matrices. Ordinary string dictionary indices have separate blockwise
   updates and never enter the payload ring or the derived cache. */
void rws_remember_literal(
  rws_histories* histories,
  uint8_t tag,
  const void* data,
  size_t size,
  uint64_t hash,
  uint32_t matrix_rows,
  bool in_data_table,
  SEXP vector
) {
  uint8_t kind = tag & RWS_KIND_MASK;
  rws_payloads* cache = &histories->payloads;
  if (rws_tracks_payload(cache, size)) {
    /* A mutable column still reserves a slot on write. If the only
       references are transposes, the reader can also reserve a slot
       without copying bytes for literals that cannot be matrices. */
    bool possible_matrix = (tag & RWS_FLAG_ATTR) && (kind == RWS_INT || kind == RWS_REAL);
    if (in_data_table || (cache->transposes_only && !possible_matrix))
      remember_payload(histories, 0, NULL, size, 0, 0);
    else
      remember_payload(histories, kind, data, size, hash, matrix_rows);
  }

  if (kind != RWS_INT && kind != RWS_REAL)
    return;
  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  if (histories->predict)
    rws_remember_keys(&histories->lookup, data, rows, width, !in_data_table);
  if (histories->transform)
    rws_cache_column(&histories->columns, data, rows, 0, rows, width);
  if (histories->derive || histories->row_maps)
    rws_cache_derived(histories, data, rows, width, vector);
}

/*
 * Called once per vector written or read as a payload reference, with the
 * bytes of the vector, in place of rws_remember_literal(). The vector is
 * the next key of the column history, which holds the last few columns:
 * the bytes it repeats are often long gone from there, and the columns
 * after the vector as likely to follow from it as those after a literal
 * are (#432). Returns whether it is one, for a writer to announce.
 *
 * The other histories stay as they are. As a key of the derived history
 * too, which row maps share, the vector made two of the workspaces of
 * tools/workspaces.R larger and none smaller, and as a key of the
 * prediction history it changed none: see tools/payloads.md.
 */
bool rws_remember_reference(rws_histories* histories, uint8_t kind, const void* data, size_t size)
{
  if (!histories->transform || (kind != RWS_INT && kind != RWS_REAL))
    return false;

  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  if (rows < RWS_KEY_MIN_ROWS)
    return false;

  rws_cache_column(&histories->columns, data, rows, 0, rows, width);
  return true;
}

void rws_snapshot_payloads(rws_histories* histories)
{
  rws_payloads* cache = &histories->payloads;
  while (cache->pending) {
    unsigned slot = (cache->next + RWS_PAYLOAD_SLOTS - cache->pending) % RWS_PAYLOAD_SLOTS;
    snapshot_payload(histories, &cache->slots[slot]);
    cache->pending--;
  }
}

void rws_free_histories(rws_histories* histories)
{
  rws_payloads* cache = &histories->payloads;
  if (cache->slots != NULL) {
    unsigned capacity = cache->budget ? RWS_PAYLOAD_SLOTS : RWS_LEGACY_PAYLOAD_SLOTS;
    for (unsigned i = 0; i < capacity; i++)
      free(cache->slots[i].snapshot);
    free(cache->slots);
  }
  rws_forget_keys(&histories->lookup);
  for (unsigned i = 0; i < RWS_DICTIONARY_SLOTS; i++)
    free(histories->dictionaries[i].values);
  rws_free_columns(histories->columns);
  rws_free_derived(histories->derived);
  rws_free_masks(histories->masks);
  rws_free_contexts(histories->contexts);
}
