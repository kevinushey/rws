#include <stdlib.h>

#include "rws-internal.h"

/* A skipped literal has a size but no bytes to copy. */
void rws_snapshot_payload(rws_histories* histories, rws_payload* entry)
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
    rws_snapshot_payload(histories, entry);
  else {
    /* Pending borrows form a suffix. Eviction can remove part of it. */
    cache->pending++;
    if (cache->pending > cache->count)
      cache->pending = cache->count;
  }
}

static void remember_chunk_source(
  rws_histories* histories,
  uint8_t kind,
  const void* data,
  size_t size,
  bool in_data_table
) {
  /* Occupy the same position as on read even when mutation by reference
     rules out using this source. Writers borrow until the next callback. */
  rws_payload* source = &histories->chunk_source;
  source->kind = in_data_table ? 0 : kind;
  source->size = in_data_table ? 0 : size;
  source->data = in_data_table ? NULL : data;
  if (histories->vector_chunks == RWS_CHUNKS_READ)
    rws_snapshot_payload(histories, source);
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
  bool in_data_table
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

  if (histories->vector_chunks && size >= RWS_VECTOR_CHUNKS_MIN && size <= RWS_VECTOR_CHUNKS_MAX)
    remember_chunk_source(histories, kind, data, size, in_data_table);

  if (kind != RWS_INT && kind != RWS_REAL)
    return;
  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  if (histories->predict)
    rws_remember_keys(&histories->lookup, data, rows, width, !in_data_table);
  if (histories->transform)
    rws_cache_column(&histories->columns, data, rows, 0, rows, width);
  if (histories->derive || histories->row_maps)
    rws_cache_derived(histories, data, rows, width);
}

void rws_snapshot_payloads(rws_histories* histories)
{
  rws_payloads* cache = &histories->payloads;
  while (cache->pending) {
    unsigned slot = (cache->next + RWS_PAYLOAD_SLOTS - cache->pending) % RWS_PAYLOAD_SLOTS;
    rws_snapshot_payload(histories, &cache->slots[slot]);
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
  free(histories->chunk_source.snapshot);
  rws_forget_keys(&histories->lookup);
  rws_free_columns(histories->columns);
  rws_free_derived(histories->derived);
  rws_free_masks(histories->masks);
}
