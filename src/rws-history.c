#include <stdlib.h>

#include "rws-internal.h"

/* ---- copies ---- */

/* Ahead of a copy. Its size leaves the copy aligned as malloc() aligns. */
typedef union copy_header {
  struct {
    size_t holders; /* the histories that have yet to drop the copy */
    size_t bytes;
  } copy;
  uint64_t aligned[2];
} copy_header;

RWS_GHOST(enum { COPY_HEADER_BYTES = sizeof(copy_header) };)
RWS_CONSTANT(COPY_HEADER_BYTES)
#define COPY_HEADER RWS_TRUSTED_PREFIX(copy, RWS_VALUE(COPY_HEADER_BYTES), "rws_own_copy() returns header + 1")

void* rws_own_copy(size_t bytes)
{
  copy_header* header = bytes > SIZE_MAX - sizeof(copy_header) ? NULL : malloc(sizeof(copy_header) + bytes);
  if (header == NULL)
    rws_no_memory("rws: cannot allocate the copy of a vector that later ones are compared with");

  header->copy.holders = 1;
  header->copy.bytes = bytes;
  return header + 1;
}

COPY_HEADER
void* rws_hold_copy(void* copy)
{
  ((copy_header*) copy - 1)->copy.holders++;
  return copy;
}

COPY_HEADER
size_t rws_copy_bytes(const void* copy)
{
  return copy != NULL ? ((const copy_header*) copy - 1)->copy.bytes : 0;
}

COPY_HEADER
void* rws_shrink_copy(void* copy, size_t bytes)
{
  if (copy == NULL)
    return NULL;

  copy_header* header = (copy_header*) copy - 1;
  if (header->copy.holders != 1 || header->copy.bytes <= bytes)
    return copy;

  /* the copy stays as it is where the allocator cannot shorten it */
  copy_header* shorter = realloc(header, sizeof(copy_header) + bytes);
  if (shorter == NULL) {
    RWS_TRUSTED("realloc() freed nothing if it returned NULL");
    return copy;
  }

  shorter->copy.bytes = bytes;
  return shorter + 1;
}

COPY_HEADER
void rws_drop_copy(void* copy)
{
  if (copy == NULL)
    return;

  copy_header* header = (copy_header*) copy - 1;
  if (--header->copy.holders == 0)
    free(header);
}

#undef COPY_HEADER

void rws_share_copies(rws_histories* histories)
{
  if (histories->shared == NULL) {
    histories->shared = malloc(RWS_SHARED_COPIES * sizeof(rws_shared_copy));
    if (histories->shared == NULL)
      rws_no_memory("rws: cannot allocate the list of shared copies");
  }

  histories->n_shared = 0;
  histories->sharing = true;
}

/* From here on a vector can change, and another can take its place. */
void rws_copies_made(rws_histories* histories)
{
  histories->n_shared = 0;
  histories->sharing = false;
}

void* rws_copy_lent(rws_histories* histories, const void* lent, size_t bytes)
{
  for (unsigned i = 0; i < histories->n_shared; i++) {
    rws_shared_copy* shared = &histories->shared[i];
    if (shared->lent == lent && shared->bytes >= bytes)
      return rws_hold_copy(shared->copy);
  }

  void* copy = rws_own_copy(bytes);
  memcpy(copy, lent, bytes);
  histories->copied += bytes;
  if (histories->sharing && histories->n_shared < RWS_SHARED_COPIES)
    histories->shared[histories->n_shared++] = (rws_shared_copy) { lent, bytes, copy };
  return copy;
}

/* ---- payloads ---- */

/* A skipped literal has a size but no bytes to copy. */
static void snapshot_payload(rws_histories* histories, rws_payload* entry)
{
  if (entry->data == NULL || entry->data == entry->snapshot)
    return;

  entry->snapshot = rws_copy_lent(histories, entry->data, entry->size);
  entry->data = entry->snapshot;
  rws_release_lender(histories, &entry->lender);
}

/* A writer borrows the same bytes as rws_put_payload(), whichever search
   it makes. A reader holds the decoded vector until before_handover().
   A skipped literal still takes a slot, but has no bytes to compare. */
RWS_TAKES(data, size) RWS_REQUIRES(size <= RWS_PAYLOAD_BUDGET)
RWS_LENDS_TO(histories) static void remember_payload(
  rws_histories* histories,
  uint8_t kind,
  const void* data,
  size_t size,
  uint64_t hash,
  uint32_t rows,
  SEXP vector
)
{
  rws_payloads* cache = &histories->payloads;
  if (cache->slots == NULL) {
    cache->slots = calloc(RWS_PAYLOAD_SLOTS, sizeof(rws_payload));
    if (cache->slots == NULL)
      rws_no_memory("rws: cannot allocate payload history");
  }

  while (cache->count == RWS_PAYLOAD_SLOTS || cache->used + size > RWS_PAYLOAD_BUDGET) {
    RWS_TRUSTED_BOUND(cache->count > 0, "'used' is the sizes of the 'count' entries, and 'size' alone is within the budget");
    unsigned oldest = (cache->next + RWS_PAYLOAD_SLOTS - cache->count) % RWS_PAYLOAD_SLOTS;
    rws_payload* entry = &cache->slots[oldest];
    cache->used -= entry->size;
    rws_release_lender(histories, &entry->lender);
    rws_drop_copy(entry->snapshot);
    *entry = (rws_payload) { 0 };
    cache->count--;
  }

  rws_payload* entry = &cache->slots[cache->next];
  *entry = (rws_payload) { .data = data, .size = size, .hash = hash, .kind = kind, .rows = rows };
  cache->used += size;
  cache->count++;
  cache->next = (cache->next + 1) % RWS_PAYLOAD_SLOTS;
  if (!histories->borrow && !histories->lenders) {
    snapshot_payload(histories, entry);
  } else {
    if (histories->lenders && data)
      rws_hold_lender(histories, &entry->lender, vector);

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
    rws_error("rws: internal error: more borrowed keys than a reader holds vectors for");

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
   slots on its first piece. See also index_cost() in rws-contexts.c.

   The three histories have the same numbers, so where the context keys keep
   them the others share that copy. A column key is the first RWS_KEY_ROWS
   rows, and of a longer dictionary stays a copy of its own, as that of a
   longer vector does: see shares_copy() in rws-columns.c. */
RWS_TAKES(indices, count * 4) RWS_REQUIRES(start + count <= rows && rows <= R_XLEN_T_MAX)
void rws_remember_dictionary_indices(
  rws_histories* histories,
  const void* indices,
  size_t rows,
  size_t start,
  size_t count
) {
  const uint8_t* data = indices;
  while (count) {
    RWS_BOUND(start + count <= rows);
    RWS_BOUND(RWS_ROOM(data) >= count * 4);
    size_t take = count < RWS_INDEX_PIECE ? count : RWS_INDEX_PIECE;
    void* copy = rws_remember_context_indices(histories, data, rows, start, take);
    if (histories->predict)
      rws_remember_indices(histories, data, copy, rows, start, take);
    if (histories->transform && copy != NULL && rows <= RWS_KEY_ROWS)
      rws_share_column(histories, copy, rows, start, take);
    else if (histories->transform) {
      RWS_TRUSTED("without a vector, or data that stays, it makes a copy");
      rws_cache_column(histories, data, rows, start, take, sizeof(uint32_t), false, NULL);
    }
    data += take * sizeof(uint32_t);
    start += take;
    count -= take;
  }
}

/* Called once per complete literal, before attributes and any callback.
   References never get here. Use the original column order for matrices.
   Ordinary string dictionary indices have separate blockwise updates and
   never enter the payload ring or the derived cache. */
void rws_remember_literal(
  rws_histories* histories,
  uint8_t tag,
  const void* data,
  size_t size,
  uint64_t hash,
  uint32_t matrix_rows,
  uintptr_t name,
  SEXP vector
) {
  uint8_t kind = tag & RWS_KIND_MASK;
  rws_payloads* cache = &histories->payloads;
  if (rws_tracks_payload(cache, size)) {
    /* If the only references are transposes, the reader can reserve a slot
       without holding on to literals that cannot be matrices. */
    bool possible_matrix = (tag & RWS_FLAG_ATTR) && (kind == RWS_INT || kind == RWS_REAL);
    if (cache->transposes_only && !possible_matrix)
      remember_payload(histories, 0, NULL, size, 0, 0, NULL);
    else
      remember_payload(histories, kind, data, size, hash, matrix_rows, vector);
  }

  if (kind != RWS_INT && kind != RWS_REAL)
    return;
  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  RWS_BOUND(rows * width <= size);
  if (histories->predict)
    rws_remember_keys(histories, data, rows, width, vector);
  if (histories->transform)
    rws_cache_column(histories, data, rows, 0, rows, width, true, vector);
  if (histories->derive || histories->extended_keys || histories->row_maps)
    rws_cache_derived(histories, data, rows, width, name, vector);
}

/*
 * Called once per vector written or read as a payload reference, with the
 * bytes of the vector, in place of rws_remember_literal(). The vector is
 * the next key of the column history, which holds the last few columns:
 * the bytes it repeats are often long gone from there, and the columns
 * after the vector as likely to follow from it as those after a literal
 * are (#432).
 *
 * The other histories stay as they are. As a key of the derived history
 * too, which row maps share, the vector made two of the workspaces of
 * tools/workspaces.R larger and none smaller, and as a key of the
 * prediction history it changed none: see tools/payloads.md.
 */
void rws_remember_reference(rws_histories* histories, uint8_t kind, const void* data, size_t size, SEXP vector)
{
  if (!histories->transform || (kind != RWS_INT && kind != RWS_REAL))
    return;

  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t rows = size / width;
  RWS_BOUND(rows * width <= size);
  if (rows >= RWS_KEY_MIN_ROWS)
    rws_cache_column(histories, data, rows, 0, rows, width, false, vector);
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
      rws_drop_copy(cache->slots[i].snapshot);
    free(cache->slots);
  }
  free(histories->shared);
  rws_forget_keys(&histories->lookup);
  for (unsigned i = 0; i < RWS_DICTIONARY_SLOTS; i++)
    free(histories->dictionaries[i].values);
  rws_free_columns(histories->columns);
  rws_free_derived(histories->derived);
  rws_free_masks(histories->masks);
  rws_free_contexts(histories->contexts);
}
