#include <stdlib.h>

#include "rws-internal.h"

/* Copy a candidate at most once, even across several callbacks. An
   empty slot can still have storage left over from an earlier literal. */
void rws_snapshot_payload(rws_payload* entry)
{
  if (entry->size == 0 || entry->data == entry->snapshot)
    return;

  uint8_t* bytes = realloc(entry->snapshot, entry->size);
  if (bytes == NULL)
    Rf_error("rws: cannot allocate payload cache");

  entry->snapshot = bytes;
  memcpy(bytes, entry->data, entry->size);
  entry->data = bytes;
}

/* A sampled writer can borrow the same bytes as rws_put_payload().
   The reader and the full search copy them immediately.
   A skipped literal still takes a slot, but has no bytes to compare. */
static void remember_payload(rws_payloads* cache, uint8_t kind, const void* data, size_t size, uint64_t hash)
{
  rws_payload* entry = &cache->slots[cache->next];
  entry->data = data;
  entry->size = size;
  entry->hash = hash;
  entry->kind = kind;
  if (!cache->sampled)
    rws_snapshot_payload(entry);
  cache->next = (cache->next + 1) % RWS_PAYLOAD_SLOTS;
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
    rws_snapshot_payload(source);
}

/* Called once per complete literal, before attributes and any deferred
   callback. References never get here. Use the original column order for
   matrices. Ordinary string dictionary indices have separate blockwise
   updates and never enter the payload ring or the derived cache. */
void rws_remember_literal(
  rws_histories* histories,
  uint8_t kind,
  const void* data,
  size_t size,
  uint64_t hash,
  bool in_data_table
) {
  rws_payloads* cache = &histories->payloads;
  if (rws_tracks_payload(cache, size)) {
    /* A mutable column reserves the reader's slot without lending bytes. */
    if (in_data_table)
      remember_payload(cache, 0, NULL, 0, 0);
    else
      remember_payload(cache, kind, data, size, hash);
  }

  if (histories->vector_chunks && size >= RWS_VECTOR_CHUNKS_MIN && size <= RWS_VECTOR_CHUNKS_MAX)
    remember_chunk_source(histories, kind, data, size, in_data_table);

  if (kind != RWS_INT && kind != RWS_REAL)
    return;
  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  if (histories->predict)
    rws_remember_keys(&histories->lookup, data, rows, 0, rows, width);
  if (histories->transform)
    rws_cache_column(&histories->columns, data, rows, 0, rows, width);
  if (histories->derive)
    rws_cache_derived(&histories->derived, data, rows, width);
}

void rws_snapshot_payloads(rws_payloads* cache)
{
  if (cache->sampled) {
    for (unsigned i = 0; i < RWS_PAYLOAD_SLOTS; i++)
      rws_snapshot_payload(&cache->slots[i]);
  }
}

void rws_free_histories(rws_histories* histories)
{
  free(histories->chunk_source.snapshot);
  for (size_t i = 0; i < RWS_PAYLOAD_SLOTS; i++)
    free(histories->payloads.slots[i].snapshot);
  rws_forget_keys(&histories->lookup);
  rws_free_columns(histories->columns);
  rws_free_derived(histories->derived);
}
