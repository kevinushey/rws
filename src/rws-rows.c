#include <stdlib.h>

#include "rws-internal.h"

/* The marker in place of a numeric length is followed by a zero-based
   derived key and a mode. A new map carries the target length and a
   selection bitmap or a packed column of zero-based source row numbers.
   Later vectors can use that map with any key of the same length. */
enum { REUSE, BITMAP, INDEX };

typedef struct pair {
  const rws_source* key;
  size_t index;
  const uint8_t* to;
  size_t rows;
} pair;

static void allocate_index(rws_row_map* map, size_t n)
{
  uint32_t* index = realloc(map->index, n * sizeof(uint32_t));
  if (!index)
    Rf_error("rws: cannot allocate row map");
  map->index = index;
}

/* One loop per width, as in rws_gather(). A multiplication carries a
   difference only upwards, so the high half is folded back in at every
   column: otherwise a sign difference stays in bit 63, and rows that
   differ in the signs of an even number of doubles share a hash (#467). */
static inline void combine_width(uint64_t* hashes, const uint8_t* data, size_t n, unsigned width)
{
  for (size_t i = 0; i < n; i++) {
    uint64_t bits = 0;
    memcpy(&bits, data + i * width, width);
    uint64_t h = (hashes[i] ^ bits) * UINT64_C(0x9e3779b97f4a7c15);
    hashes[i] = h ^ (h >> 32);
  }
}

/* Hashes only suggest an order. Each column is verified independently
   when it is actually written, even after a callback or key eviction. */
static void combine(uint64_t* hashes, const uint8_t* data, size_t n, unsigned width)
{
  if (width == 8)
    combine_width(hashes, data, n, 8);
  else if (width == 4)
    combine_width(hashes, data, n, 4);
  else
    combine_width(hashes, data, n, width);
}

static unsigned find_rows(
  rws_row_map* map,
  const uint64_t* from,
  const uint64_t* to,
  uint32_t* table,
  size_t capacity
) {
  size_t rows = map->source_rows, n = map->rows;
  size_t j = 0;
  for (size_t i = 0; i < rows && j < n; i++) {
    if (from[i] == to[j])
      map->index[j++] = (uint32_t) i;
  }
  if (j == n) {
    /* An ordered subset can be so sparse that even uncompressed
       row numbers take less space than one bit per source row. */
    return (rows + 7) / 8 > n * sizeof(uint32_t) ? INDEX : BITMAP;
  }

  /* A permutation or repeated rows. Keep the last representative of
     a duplicate key and stop searching if a chain grows too long. */
  memset(table, 0, capacity * sizeof(uint32_t));
  for (size_t i = 0; i < rows + n; i++) {
    uint64_t key = i < rows ? from[i] : to[i - rows];
    /* The key is folded already. Folding it again would undo that, and
       keys of whole-number doubles would all start in one slot. */
    size_t slot = (key * UINT64_C(0x9e3779b97f4a7c15) >> 32) & (capacity - 1);
    unsigned probes = 0;
    while (table[slot] && from[table[slot] - 1] != key) {
      if (++probes == 64)
        return 0;
      slot = (slot + 1) & (capacity - 1);
    }
    if (i < rows)
      table[slot] = (uint32_t) i + 1;
    else if (table[slot])
      map->index[i - rows] = table[slot] - 1;
    else
      return 0;
  }
  return INDEX;
}

static inline bool selects_width(const rws_row_map* map, const uint8_t* source, const uint8_t* data, unsigned width)
{
  for (size_t i = 0; i < map->rows; i++) {
    if (memcmp(data + i * width, source + map->index[i] * width, width))
      return false;
  }
  return true;
}

/* Whether 'data' holds the rows of 'source' that the map selects. One
   loop per width, as in rws_gather(). */
static bool selects(const rws_row_map* map, const uint8_t* source, const uint8_t* data, unsigned width)
{
  if (width == 8)
    return selects_width(map, source, data, 8);
  if (width == 4)
    return selects_width(map, source, data, 4);
  return selects_width(map, source, data, width);
}

/* Only the most recent key of each shape can supply a given column.
   Keep older tables with the same schema out of the row fingerprints. */
static unsigned newest_key(const rws_derived* h, uintptr_t name, size_t rows, unsigned width)
{
  for (unsigned i = 0; i < h->kept; i++) {
    const rws_source* key = &h->keys[i];
    if (key->name == name && key->rows == rows && key->width == width)
      return i;
  }
  return h->kept;
}

void rws_plan_rows(rws_writer* w, SEXP names, const SEXP* items, size_t n)
{
  rws_derived* h = w->histories.derived;
  if (!h)
    return;
  rws_row_map* map = &h->map;

  /* Match names by interned string address. Reused addresses can
     cause extra trials, never a match without verifying the bytes. */
  pair pairs[RWS_ROW_KEYS];
  unsigned found = 0;
  size_t source_rows = 0, rows = 0;
  unsigned best = 0;
  for (unsigned k = 0; k < h->kept; k++) {
    const rws_source* key = &h->keys[k];
    if (!key->name || key->rows > RWS_ROW_MAX_ROWS || newest_key(h, key->name, key->rows, key->width) != k)
      continue;
    for (size_t i = 0; i < n; i++) {
      if ((uintptr_t) STRING_ELT(names, i) != key->name)
        continue;
      SEXP x = items[i];
      if (!rws_row_column(x) || TYPEOF(x) != (key->width == 4 ? INTSXP : REALSXP))
        continue;
      size_t size = (size_t) XLENGTH(x);
      if (size < RWS_KEY_MIN_ROWS || size > key->rows)
        continue;
      unsigned matches = 1;
      for (unsigned j = 0; j < found; j++)
        if (pairs[j].key->rows == key->rows && pairs[j].rows == size)
          matches++;
      pairs[found++] = (pair) { key, i, DATAPTR_RO(x), size };
      if (matches > best) {
        best = matches;
        rows = size;
        source_rows = key->rows;
      }
      break;
    }
  }
  if (best < 2)
    return;
  unsigned count = 0;
  for (unsigned j = 0; j < found; j++)
    if (pairs[j].key->rows == source_rows && pairs[j].rows == rows)
      pairs[count++] = pairs[j];

  size_t capacity = 1;
  while (capacity < 2 * source_rows)
    capacity *= 2;
  size_t bytes = (source_rows + rows) * sizeof(uint64_t);
  uint64_t* from = rws_writer_scratch(w, bytes + capacity * sizeof(uint32_t));
  uint64_t* to = from + source_rows;
  uint32_t* table = (uint32_t*) (to + rows);
  allocate_index(map, rows);
  map->rows = rows;
  map->source_rows = source_rows;
  map->cost = 0;

  /* An edited field can spoil the combined key. Try alternating
     columns separately so one edit still leaves a usable key. */
  for (unsigned pass = 0; pass < 3; pass++) {
    memset(from, 0, bytes);
    for (unsigned i = pass == 2; i < count; i += pass ? 2 : 1) {
      combine(from, pairs[i].key->data, source_rows, pairs[i].key->width);
      combine(to, pairs[i].to, rows, pairs[i].key->width);
    }
    map->mode = find_rows(map, from, to, table, capacity);
    if (map->mode)
      break;
  }
  if (!map->mode)
    map->rows = 0;
  else {
    map->items = items;
    for (unsigned j = 0; j < count; j++) {
      rws_source* key = &h->keys[pairs[j].key - h->keys];
      key->planned = true;
      key->column = pairs[j].index;
    }
  }
}

/* Whatever it is written as, the column at 'column' no longer needs a
   pin for its source, not even to cover its own literal. A later column
   of another type can have the same name and still need its own. */
void rws_unplan_rows(rws_derived* h, size_t column)
{
  if (!h)
    return;
  for (unsigned j = 0; j < h->kept; j++) {
    if (h->keys[j].planned && h->keys[j].column == column)
      h->keys[j].planned = false;
  }
}

void rws_end_plan(rws_derived* h)
{
  if (!h)
    return;
  h->map.rows = 0;
  for (unsigned j = 0; j < h->kept; j++)
    h->keys[j].planned = false;
}

/* Whether the column planned for 'key' still needs its source: it holds
   the rows that the map selects, and will not be a reference. This is
   decided only with a pin at stake, from what the table has written so
   far and the 'n' elements of 'literal' being written. A payload that a
   later literal evicts leaves a needed source without a pin, and a
   column cheaper as a literal than as a map pins its source for nothing.
   The other sources keep their pins either way. Callbacks can still
   change the column, which is checked as it is written. */
static bool needs_source(rws_writer* w, const rws_source* key, const void* literal, size_t n, unsigned width)
{
  const rws_row_map* map = &w->histories.derived->map;
  SEXP x = map->items[key->column];
  bool shaped = rws_row_column(x) && TYPEOF(x) == (key->width == 4 ? INTSXP : REALSXP) &&
                (size_t) XLENGTH(x) == map->rows;
  if (!shaped)
    return false;

  return selects(map, key->data, DATAPTR_RO(x), key->width) &&
         !rws_written_before(w, map->items, key->column, literal, n, width);
}

/* The oldest keys are the first columns of an earlier table, which its
   subsets use first. Evicting them one at a time would turn each column
   that misses its source into a literal that evicts the next source. */
void rws_pin_rows(rws_writer* w, const void* literal, size_t n, unsigned width)
{
  rws_derived* h = w->histories.derived;
  if (!w->filling || !rws_evicts_planned(&w->histories, n, width))
    return;

  for (unsigned j = 0; j < h->kept; j++) {
    if (h->keys[j].planned && !needs_source(w, &h->keys[j], literal, n, width))
      h->keys[j].planned = false;
  }
  if (!rws_evicts_planned(&w->histories, n, width))
    return;

  uint64_t mask = 0;
  for (unsigned j = 0; j < h->kept; j++) {
    if (h->keys[j].planned) {
      h->keys[j].pinned = true;
      mask |= UINT64_C(1) << j;
    }
  }
  h->pin_scope = w->filling;
  w->versions |= RWS_VERSION_ROW_PINS;
  rws_put_varint(w, RWS_ROW_PIN_MARKER);
  rws_put_varint(w, mask);
}

void rws_read_pins(rws_reader* r)
{
  rws_derived* h = r->histories.derived;
  uint64_t mask = rws_get_varint(r);
  if (!h || h->pin_scope || !r->filling || mask == 0 || mask >> h->kept)
    rws_corrupt("invalid row pin");
  for (unsigned j = 0; j < h->kept; j++)
    h->keys[j].pinned = (mask >> j) & 1;
  h->pin_scope = r->filling;
}

void rws_end_pins(rws_derived* h, const void* scope)
{
  if (!h || h->pin_scope != scope)
    return;
  for (unsigned j = 0; j < h->kept; j++)
    h->keys[j].pinned = false;
  h->pin_scope = NULL;
}

/* One bit per source row, set for each selected row. */
static SEXP selection(const rws_row_map* map)
{
  size_t bytes = (map->source_rows + 7) / 8;
  SEXP mask = PROTECT(Rf_allocVector(RAWSXP, bytes));
  uint8_t* bits = RAW(mask);
  memset(bits, 0, bytes);
  for (size_t i = 0; i < map->rows; i++)
    bits[map->index[i] / 8] |= 1u << (map->index[i] % 8);
  UNPROTECT(1);
  return mask;
}

bool rws_write_rows(rws_writer* w, uintptr_t name, const uint8_t* data, size_t n, unsigned width)
{
  rws_derived* h = w->histories.derived;
  if (!h || !n || n != h->map.rows)
    return false;

  rws_row_map* map = &h->map;
  unsigned slot = newest_key(h, name, map->source_rows, width);
  if (slot == h->kept)
    return false;
  if (!selects(map, h->keys[slot].data, data, width))
    return false;

  /* Four full blocks cost at least sixteen header bytes, more than
     a twelve-byte reference even if every block is constant. */
  size_t literal = map->mode == REUSE && n * width >= 4 * RWS_BLOCK_SIZE
    ? 16 : rws_matrix_cost(w, data, n * width, width);
  rws_prediction saved = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  size_t cost = RWS_VARINT_MAX + 2;
  if (map->mode != REUSE) {
    /* Neither the bitmap nor the index uses column predictors. The cost
       stays fixed even if several columns lose before one can pay for
       the whole map. A contiguous selection compresses to a few bytes. */
    if (!map->cost) {
      if (map->mode == BITMAP) {
        SEXP mask = PROTECT(selection(map));
        map->cost = rws_matrix_cost(w, RAW(mask), (size_t) XLENGTH(mask), 1);
        UNPROTECT(1);
      } else
        map->cost = rws_matrix_cost(w, (const uint8_t*) map->index, n * 4, 4);
    }
    cost += RWS_VARINT_MAX + map->cost;
  }

  if (cost < literal) {
    w->versions |= RWS_VERSION_ROW_MAPS;
    rws_put_varint(w, RWS_ROW_MAP_MARKER);
    rws_put_u8(w, (uint8_t) slot);
    rws_put_u8(w, (uint8_t) map->mode);
    if (map->mode != REUSE) {
      rws_put_varint(w, n);
      rws_category(w, RWS_STAT_numeric);
      if (map->mode == BITMAP) {
        SEXP mask = PROTECT(selection(map));
        rws_put_bytes(w, RAW(mask), (size_t) XLENGTH(mask));
        UNPROTECT(1);
      } else {
        rws_writer_flush(w, 1);
        rws_matrix_blocks(w, (const uint8_t*) map->index, n * 4, 4);
      }
      map->mode = REUSE;
    }
    rws_writer_progress(w, n * width);
  }
  w->prediction = saved;
  return cost < literal;
}

size_t rws_row_shape(rws_reader* r, unsigned width, const uint8_t** source)
{
  rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  unsigned mode = rws_get_u8(r);
  if (!h || slot >= h->kept || h->keys[slot].width != width || h->keys[slot].rows > RWS_ROW_MAX_ROWS)
    rws_corrupt("invalid row map source");
  *source = h->keys[slot].data;
  size_t rows = h->keys[slot].rows;
  rws_row_map* map = &h->map;
  if (mode == REUSE) {
    if (map->source_rows != rows)
      rws_corrupt("invalid row map reuse");
    return map->rows;
  }
  uint64_t n = rws_get_varint(r);
  if (mode > INDEX || n < RWS_KEY_MIN_ROWS || n > rows)
    rws_corrupt("invalid row map dimensions");
  map->rows = (size_t) n;
  map->source_rows = rows;
  allocate_index(map, map->rows);
  if (mode == BITMAP) {
    size_t bytes = (rows + 7) / 8;
    SEXP mask = PROTECT(Rf_allocVector(RAWSXP, bytes));
    uint8_t* bits = RAW(mask);
    rws_get_bytes(r, bits, bytes);
    size_t count = 0;
    for (size_t i = 0; i < bytes * 8; i++) {
      if (bits[i / 8] & (1u << (i % 8))) {
        if (i >= rows || count >= map->rows)
          rws_corrupt("invalid row map bitmap");
        map->index[count++] = (uint32_t) i;
      }
    }
    if (count != map->rows)
      rws_corrupt("invalid row map bitmap");
    UNPROTECT(1);
  } else {
    rws_get_bytes(r, map->index, map->rows * 4);
    for (size_t i = 0; i < map->rows; i++)
      if (map->index[i] >= rows)
        rws_corrupt("invalid row map index");
  }
  return map->rows;
}

void rws_read_rows(rws_reader* r, uint8_t* data, const uint8_t* source, unsigned width)
{
  const rws_row_map* map = &r->histories.derived->map;
  rws_gather(data, source, map->index, map->rows, width);
  r->unpolled += map->rows * width;
  rws_reader_poll(r);
}
