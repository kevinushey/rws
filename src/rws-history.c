#include <stdlib.h>

#include "rws-internal.h"

/* A skipped literal has a size but no bytes to copy. */
static void snapshot_payload(rws_histories* histories, rws_payload* entry)
{
  if (entry->data == NULL || entry->data == entry->snapshot)
    return;

  uint8_t* bytes = realloc(entry->snapshot, entry->size);
  if (bytes == NULL)
    rws_no_memory("rws: cannot allocate payload cache");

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
  if (cache->slots == NULL) {
    cache->slots = calloc(RWS_PAYLOAD_SLOTS, sizeof(rws_payload));
    if (cache->slots == NULL)
      rws_no_memory("rws: cannot allocate payload history");
  }

  while (cache->count == RWS_PAYLOAD_SLOTS || cache->used + size > RWS_PAYLOAD_BUDGET) {
    unsigned oldest = (cache->next + RWS_PAYLOAD_SLOTS - cache->count) % RWS_PAYLOAD_SLOTS;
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
  cache->next = (cache->next + 1) % RWS_PAYLOAD_SLOTS;
  if (!histories->borrow)
    snapshot_payload(histories, entry);
  else {
    /* Pending borrows form a suffix. Eviction can remove part of it. */
    cache->pending++;
    if (cache->pending > cache->count)
      cache->pending = cache->count;
  }
}

/* A reader's key keeps the vector it points into alive. Each history has
   no more keys than its array holds, and the list a place for each. */
void rws_hold_lender(rws_histories* histories, unsigned* lender, SEXP vector)
{
  SEXP lenders = histories->lenders;
  R_xlen_t slot = 0;
  while (slot < XLENGTH(lenders) && VECTOR_ELT(lenders, slot) != R_NilValue)
    slot++;
  if (slot == XLENGTH(lenders))
    Rf_error("rws: internal error: more borrowed keys than a reader holds vectors for");

  SET_VECTOR_ELT(lenders, slot, vector);
  *lender = (unsigned) slot + 1;
}

/* The reference goes with the place: R counts the references to a
   vector, and one left behind would have the vector copied when it is
   first changed. */
void rws_release_lender(rws_histories* histories, unsigned* lender)
{
  if (!*lender)
    return;

  SET_VECTOR_ELT(histories->lenders, *lender - 1, R_NilValue);
  *lender = 0;
}

/* An ordinary dictionary publishes one piece after each block. A coded
   dictionary supplies the whole index at once, but must shift the same
   slots on its first piece. See also index_cost() in rws-contexts.c. */
void rws_remember_dictionary_indices(
  rws_histories* histories,
  const void* indices,
  size_t rows,
  size_t start,
  size_t count
) {
  const uint8_t* data = indices;
  while (count) {
    size_t take = count < RWS_INDEX_PIECE ? count : RWS_INDEX_PIECE;
    if (histories->predict)
      rws_remember_indices(histories, data, rows, start, take);
    if (histories->transform)
      rws_cache_column(&histories->columns, data, rows, start, take, sizeof(uint32_t));
    rws_remember_context_indices(histories, data, rows, start, take);
    data += take * sizeof(uint32_t);
    start += take;
    count -= take;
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
    rws_remember_keys(histories, data, rows, width, !in_data_table, vector);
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
  if (!rws_reference_is_key(histories, kind, size))
    return false;

  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  rws_cache_column(&histories->columns, data, rows, 0, rows, width);
  return true;
}

/* Whether rws_remember_reference() would make the vector a key. */
bool rws_reference_is_key(const rws_histories* histories, uint8_t kind, size_t size)
{
  if (!histories->transform || (kind != RWS_INT && kind != RWS_REAL))
    return false;

  return size / (kind == RWS_INT ? 4 : 8) >= RWS_KEY_MIN_ROWS;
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
    for (unsigned i = 0; i < RWS_PAYLOAD_SLOTS; i++)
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
