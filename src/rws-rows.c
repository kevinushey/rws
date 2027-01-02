#include <stdlib.h>

#include "rws-internal.h"

/* The marker in place of a numeric length is followed by a zero-based
   source slot and a mode. A new map carries the target length and a
   selection bitmap or a packed column of zero-based source row numbers.
   Later vectors can use that map with any key of the same length, and
   character vectors with any earlier character vector of that length,
   which have a history and slots of their own (#688). */
enum { REUSE = RWS_MAP_REUSE, BITMAP, INDEX };

/* What rws_map_is_paid() found of the number columns still to come. */
enum { UNKNOWN, LOSES, PAYS };

typedef struct pair {
  const rws_source* key;
  size_t index;
  const uint8_t* to;
  size_t rows RWS_AT_MOST(R_XLEN_T_MAX);
} pair;

/* Do not keep any old row numbers when the new source is shorter. */
RWS_REQUIRES(n <= R_XLEN_T_MAX)
RWS_ENSURES(map->rows == n && map->source_rows == rows)
static void allocate_index(rws_row_map* map, size_t n, size_t rows)
{
  if (rows < map->source_rows) {
    free(map->index);
    map->index = NULL;
  }
  map->source_rows = rows;
  uint32_t* index = realloc(map->index, n * sizeof(uint32_t));
  if (!index)
    rws_no_memory("rws: cannot allocate row map");
  map->rows = n;
  map->index = index;
}

/* One loop per width, as in rws_gather(). A multiplication carries a
   difference only upwards, so the high half is folded back in at every
   column: otherwise a sign difference stays in bit 63, and rows that
   differ in the signs of an even number of doubles share a hash (#467). */
RWS_TAKES(hashes, n) RWS_TAKES(data, n * width)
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
RWS_TAKES(hashes, n) RWS_TAKES(data, n * width)
static void combine(uint64_t* hashes, const uint8_t* data, size_t n, unsigned width)
{
  if (width == 8)
    combine_width(hashes, data, n, 8);
  else if (width == 4)
    combine_width(hashes, data, n, 4);
  else
    combine_width(hashes, data, n, width);
}

/* A sparse subset can need fewer bytes as row numbers than as a bitmap. */
static unsigned ordered_mode(size_t rows, size_t n)
{
  return (rows + 7) / 8 > n * sizeof(uint32_t) ? INDEX : BITMAP;
}

RWS_TAKES(from, rows) RWS_TAKES(to, n) RWS_TAKES(table, capacity)
RWS_TAKES(index, n) RWS_TAKES_BELOW(index, rows)
RWS_REQUIRES(capacity > 0)
static unsigned find_rows(
  uint32_t* index,
  size_t rows,
  size_t n,
  const uint64_t* from,
  const uint64_t* to,
  uint32_t* table,
  size_t capacity
) {
  size_t j = 0;
  for (size_t i = 0; i < rows && j < n; i++) {
    if (from[i] == to[j])
      index[j++] = (uint32_t) i;
  }
  if (j == n)
    return ordered_mode(rows, n);

  /* The first row is nowhere in the source, as for most unrelated data:
     no need for a table to find that out again. */
  if (j == 0)
    return 0;

  /* A permutation or repeated rows. Keep the last representative of
     a duplicate key and stop searching if a chain grows too long. */
  RWS_EACH_BELOW(table, rows + 1);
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
      index[i - rows] = table[slot] - 1;
    else
      return 0;
  }
  return INDEX;
}

RWS_TAKES(index, n)
static inline bool selects_width(
  const uint32_t* index,
  size_t n,
  const uint8_t* source,
  const uint8_t* data,
  unsigned width
) {
  for (size_t i = 0; i < n; i++) {
    if (memcmp(data + i * width, source + index[i] * width, width))
      return false;
  }
  return true;
}

/* Whether 'data' holds the rows of 'source' that the map selects. One
   loop per width, as in rws_gather(). */
RWS_TAKES(index, n)
static bool selects(const uint32_t* index, size_t n, const uint8_t* source, const uint8_t* data, unsigned width)
{
  if (width == 8)
    return selects_width(index, n, source, data, 8);
  if (width == 4)
    return selects_width(index, n, source, data, 4);
  return selects_width(index, n, source, data, width);
}

/* Only the most recent of 'kept' keys of each shape can supply a given
   column. Keep older tables with the same schema out of the row
   fingerprints. */
RWS_TAKES(keys, kept)
static unsigned newest_of(const rws_source* keys, unsigned kept, uintptr_t name, size_t rows, unsigned width)
{
  for (unsigned i = 0; i < kept; i++) {
    if (keys[i].name == name && keys[i].rows == rows && keys[i].width == width)
      return i;
  }
  return kept;
}

static unsigned newest_key(const rws_derived* h, uintptr_t name, size_t rows, unsigned width)
{
  return newest_of(h->sources, h->sources_kept, name, rows, width);
}

/* The entries of a lookup table that 'lines' fill at most half of. */
RWS_ENSURES(lines > RWS_SELECTION_MAX_LINES || (result >= 2 * lines && result <= 4 * RWS_SELECTION_MAX_LINES))
static size_t table_capacity(size_t lines)
{
  size_t capacity = 1;
  while (capacity < 2 * lines) {
    capacity *= 2;
    RWS_BOUND(lines > RWS_SELECTION_MAX_LINES || capacity <= 4 * RWS_SELECTION_MAX_LINES);
  }
  return capacity;
}

/* Check a single row before building fingerprints for every row, or
   scanning for the rows in order. If neither set of alternate columns
   can supply the first row, neither can the full set. Equality here
   only invites a search. The columns are every 'step'-th from 'start'. */
static bool first_row(rws_writer* w, const pair* pairs, unsigned count, unsigned start, unsigned step)
{
  for (size_t i = 0; i < pairs[0].key->rows; i++) {
    if (i % 65536 == 0)
      rws_writer_poll(w);
    unsigned k = start;
    for (; k < count; k += step) {
      const rws_source* key = pairs[k].key;
      if (key->width == 8 ? memcmp(key->data + i * 8, pairs[k].to, 8) :
                            memcmp(key->data + i * 4, pairs[k].to, 4))
        break;
    }
    if (k >= count)
      return true;
  }
  return false;
}

/* A filter preserves order. When a permutation search would take too
   much space, compare the columns directly and keep just the index.
   A failed search leaves the ordinary column encodings available. */
RWS_TAKES(pairs, count)
static unsigned ordered_rows(rws_writer* w, rws_row_map* map, const pair* pairs, unsigned count)
{
  size_t j = 0;
  for (size_t i = 0; j < map->rows && map->source_rows - i >= map->rows - j; i++) {
    RWS_BOUND(i < map->source_rows);
    if (i % 65536 == 0)
      rws_writer_poll(w);
    unsigned k = 0;
    for (; k < count; k++) {
      unsigned width = pairs[k].key->width;
      if (memcmp(pairs[k].key->data + i * width, pairs[k].to + j * width, width))
        break;
    }
    if (k == count)
      map->index[j++] = (uint32_t) i;
  }
  return j == map->rows ? ordered_mode(map->source_rows, map->rows) : 0;
}

/* A writer policy. A reader has no search table. */
#define ROW_SEARCH_BUDGET (96u * 1024 * 1024)

/* The columns of a table that have the names of the columns of an
   earlier one, for one pair of lengths. */
typedef struct row_pairs {
  pair entries[RWS_ROW_KEYS];
  unsigned count RWS_AT_MOST(RWS_ROW_KEYS);
} row_pairs;

typedef struct candidate {
  row_pairs matches;
  size_t source_rows;
  size_t rows RWS_AT_MOST(R_XLEN_T_MAX);
  bool absent; /* first_row() found the first row in no set of columns to go by */
} candidate;

/* The fingerprints and the lookup table of a search. */
static size_t search_space(const candidate* c)
{
  return (c->source_rows + c->rows) * sizeof(uint64_t) + table_capacity(c->source_rows) * sizeof(uint32_t);
}

/* Look for the rows by all the columns together. An edited field can
   spoil that key, so a 'partial' search then tries alternating columns
   separately: one edit still leaves a usable key. */
static unsigned plan_map(rws_writer* w, rws_row_map* map, const candidate* c, bool partial)
{
  const pair* pairs = c->matches.entries;
  unsigned count = c->matches.count;
  size_t source_rows = c->source_rows, rows = c->rows;
  size_t capacity = table_capacity(source_rows);
  size_t bytes = (source_rows + rows) * sizeof(uint64_t);
  size_t scratch = search_space(c);
  if (c->absent)
    return 0;
  if (scratch > ROW_SEARCH_BUDGET) {
    if (partial)
      return 0;
    allocate_index(map, rows, source_rows);
    return ordered_rows(w, map, pairs, count);
  }

  allocate_index(map, rows, source_rows);
  uint64_t* from = rws_writer_scratch(w, scratch);
  uint64_t* to = from + source_rows;
  uint32_t* table = (uint32_t*) (to + rows);
  for (unsigned pass = partial; pass < (partial ? 3u : 1u); pass++) {
    memset(from, 0, bytes);
    for (unsigned i = pass == 2; i < count; i += pass ? 2 : 1) {
      rws_writer_poll(w);
      combine(from, pairs[i].key->data, source_rows, pairs[i].key->width);
      combine(to, pairs[i].to, rows, pairs[i].key->width);
    }
    rws_writer_poll(w);
    unsigned mode = find_rows(map->index, source_rows, rows, from, to, table, capacity);
    if (mode)
      return mode;
  }
  return 0;
}

/* A join can leave the rows in place but change several columns, so
   neither alternating set matches. Two unchanged columns suffice to
   try the identity after the usual search fails. */
static unsigned unchanged_rows(rws_row_map* map, const candidate* c)
{
  if (c->rows != c->source_rows)
    return 0;
  const pair* pairs = c->matches.entries;
  unsigned unchanged = 0;
  for (unsigned j = 0; j < c->matches.count; j++) {
    const rws_source* key = pairs[j].key;
    if (memcmp(key->data, pairs[j].to, c->rows * key->width))
      continue;
    if (++unchanged < 2)
      continue;
    allocate_index(map, c->rows, c->rows);
    for (size_t i = 0; i < map->rows; i++)
      map->index[i] = (uint32_t) i;
    return BITMAP;
  }
  return 0;
}

/* Take from 'pairs' those of the pair of lengths that the most of them
   have, breaking ties as before, and leave the others. An unrelated
   table can match more names than the actual source, so a caller can
   ask again. Each pass takes at least two of the pairs. */
static bool next_candidate(rws_writer* w, row_pairs* remaining, candidate* c)
{
  pair* pairs = remaining->entries;
  while (remaining->count >= 2) {
    unsigned found = remaining->count;
    unsigned best = 1;
    for (unsigned i = 0; i < found; i++) {
      unsigned matches = 1;
      for (unsigned j = 0; j < i; j++)
        if (pairs[j].key->rows == pairs[i].key->rows && pairs[j].rows == pairs[i].rows)
          matches++;
      if (matches > best) {
        best = matches;
        c->source_rows = pairs[i].key->rows;
        c->rows = pairs[i].rows;
      }
    }
    if (best < 2)
      return false;

    unsigned other = 0;
    c->matches.count = 0;
    for (unsigned j = 0; j < found; j++) {
      if (pairs[j].key->rows == c->source_rows && pairs[j].rows == c->rows)
        c->matches.entries[c->matches.count++] = pairs[j];
      else
        pairs[other++] = pairs[j];
    }
    remaining->count = other;

    /* A scan in order goes by all the columns at once. A search can
       also go by alternate ones, and a small one costs less than this. */
    size_t space = search_space(c);
    const pair* matched = c->matches.entries;
    unsigned count = c->matches.count;
    if (space > ROW_SEARCH_BUDGET)
      c->absent = !first_row(w, matched, count, 0, 1);
    else
      c->absent = space > 8 * RWS_BLOCK_SIZE &&
        !first_row(w, matched, count, 0, 2) && !first_row(w, matched, count, 1, 2);

    /* A table without the first row can still have left its rows where
       they were. One of another length has no map to give, and leaves
       its place to the next. */
    if (!c->absent || c->source_rows == c->rows)
      return true;
  }
  return false;
}

/* Whether 'c' gives the map of the table whose columns are 'items'. */
static bool map_from(rws_writer* w, const candidate* c, const SEXP* items, bool partial)
{
  rws_derived* h = w->histories.derived;
  rws_row_map* map = &h->map;
  map->mode = plan_map(w, map, c, partial);
  if (!map->mode && partial)
    map->mode = unchanged_rows(map, c);
  if (!map->mode) {
    map->rows = 0;
    return false;
  }

  map->cost = 0;
  map->later = UNKNOWN;
  map->items = items;
  for (unsigned j = 0; j < c->matches.count; j++) {
    rws_source* key = &h->sources[c->matches.entries[j].key - h->sources];
    key->planned = true;
    key->column = c->matches.entries[j].index;
  }
  return true;
}

void rws_plan_rows(rws_writer* w, SEXP names, const SEXP* items, size_t n)
{
  rws_derived* h = w->histories.derived;
  if (!h)
    return;

  /* Match names by interned string address. Reused addresses can
     cause extra trials, never a match without verifying the bytes. */
  row_pairs remaining;
  remaining.count = 0;
  for (unsigned k = 0; k < h->sources_kept; k++) {
    const rws_source* key = &h->sources[k];
    if (!key->name || newest_key(h, key->name, key->rows, key->width) != k)
      continue;
    for (size_t i = 0; i < n; i++) {
      if ((uintptr_t) STRING_ELT(names, i) != key->name)
        continue;
      SEXP x = rws_row_column(w, items[i]);
      if (x == NULL || TYPEOF(x) != (key->width == 4 ? INTSXP : REALSXP))
        continue;
      size_t size = (size_t) XLENGTH(x);
      if (size < RWS_KEY_MIN_ROWS || size > key->rows || size > RWS_ROW_INDEX_BUDGET / sizeof(uint32_t))
        continue;
      remaining.entries[remaining.count++] = (pair) { key, i, DATAPTR_RO(x), size };
      break;
    }
  }

  /* One column that an unrelated table shares can give a map which no
     column then uses: a constant, or a vector written already. So all
     the columns of either of two tables come before some columns of the
     first. The second is not looked at where the first has the rows. */
  candidate candidates[2];
  unsigned tried = 0;
  while (tried < 2 && next_candidate(w, &remaining, &candidates[tried])) {
    if (map_from(w, &candidates[tried], items, false))
      return;
    tried++;
  }
  for (unsigned i = 0; i < tried; i++) {
    if (map_from(w, &candidates[i], items, true))
      return;
  }
  h->map.rows = 0;
}

/* Whatever it is written as, the column at 'column' no longer needs a
   pin for its source, not even to cover its own literal. A later column
   of another type can have the same name and still need its own. */
void rws_unplan_rows(rws_derived* h, size_t column)
{
  if (!h)
    return;
  for (unsigned j = 0; j < h->sources_kept; j++) {
    if (h->sources[j].planned && h->sources[j].column == column)
      h->sources[j].planned = false;
  }
}

void rws_end_plan(rws_derived* h)
{
  if (!h)
    return;
  h->map.rows = 0;
  for (unsigned j = 0; j < h->sources_kept; j++)
    h->sources[j].planned = false;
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
  SEXP x = rws_row_column(w, map->items[key->column]);
  bool shaped = x != NULL && TYPEOF(x) == (key->width == 4 ? INTSXP : REALSXP) &&
                (size_t) XLENGTH(x) == map->rows;
  if (!shaped)
    return false;

  return selects(map->index, map->rows, key->data, DATAPTR_RO(x), key->width) &&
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

  for (unsigned j = 0; j < h->sources_kept; j++) {
    if (h->sources[j].planned && !needs_source(w, &h->sources[j], literal, n, width))
      h->sources[j].planned = false;
  }
  if (!rws_evicts_planned(&w->histories, n, width))
    return;

  uint64_t mask = 0;
  for (unsigned j = 0; j < h->sources_kept; j++) {
    if (h->sources[j].planned) {
      h->sources[j].pinned = true;
      mask |= UINT64_C(1) << j;
    }
  }
  h->pin_scope = w->filling;
  rws_add_feature(&w->versions, RWS_VERSION_ROW_PINS);
  rws_put_varint(w, RWS_ROW_PIN_MARKER);
  rws_put_varint(w, mask);
}

void rws_read_pins(rws_reader* r)
{
  rws_derived* h = r->histories.derived;
  uint64_t mask = rws_get_varint(r);
  if (!h || h->pin_scope || !r->filling)
    rws_corrupt("invalid row pin");
  if (mask == 0 || mask >> h->sources_kept)
    rws_corrupt("invalid row pin");
  for (unsigned j = 0; j < h->sources_kept; j++)
    h->sources[j].pinned = (mask >> j) & 1;
  h->pin_scope = r->filling;
}

void rws_end_pins(rws_derived* h, const void* scope)
{
  if (!h || h->pin_scope != scope)
    return;
  for (unsigned j = 0; j < h->sources_kept; j++)
    h->sources[j].pinned = false;
  h->pin_scope = NULL;
}

/* One bit per source row, set for each selected row. */
static SEXP selection(const rws_row_map* map)
{
  size_t bytes = (map->source_rows + 7) / 8;
  SEXP mask = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) bytes));
  uint8_t* bits = RAW(mask);
  memset(bits, 0, bytes);
  for (size_t i = 0; i < map->rows; i++)
    bits[map->index[i] / 8] |= 1u << (map->index[i] % 8);
  UNPROTECT(1);
  return mask;
}

/* At most what the next column that uses the current map takes: a
   reference, and the map itself if no column has written it yet. */
size_t rws_map_cost(rws_writer* w)
{
  rws_row_map* map = &w->histories.derived->map;
  size_t cost = RWS_VARINT_MAX + 2;
  if (map->mode == REUSE)
    return cost;

  /* Neither the bitmap nor the index uses column predictors. The cost
     stays fixed even if several columns lose before one can pay for
     the whole map. A contiguous selection compresses to a few bytes. */
  if (!map->cost) {
    rws_prediction saved = rws_suspend_prediction(w);
    if (map->mode == BITMAP) {
      SEXP mask = PROTECT(selection(map));
      map->cost = rws_matrix_cost(w, RAW(mask), (size_t) XLENGTH(mask), 1);
      UNPROTECT(1);
    } else
      map->cost = rws_matrix_cost(w, (const uint8_t*) map->index, map->rows * 4, 4);
    w->prediction = saved;
  }
  return cost + RWS_VARINT_MAX + map->cost;
}

/* What stands in place of the length of a column: a source, and the map
   if this is the first column to use it. */
static void put_map(rws_writer* w, unsigned slot)
{
  rws_row_map* map = &w->histories.derived->map;
  rws_prediction saved = rws_suspend_prediction(w);
  rws_put_varint(w, RWS_ROW_MAP_MARKER);
  rws_put_u8(w, (uint8_t) slot);
  rws_put_u8(w, (uint8_t) map->mode);
  if (map->mode != REUSE) {
    rws_put_varint(w, map->rows);
    rws_category(w, RWS_STAT_numeric);
    if (map->mode == BITMAP) {
      SEXP mask = PROTECT(selection(map));
      rws_put_bytes(w, RAW(mask), (size_t) XLENGTH(mask));
      UNPROTECT(1);
    } else {
      rws_writer_flush(w, 1);
      rws_matrix_blocks(w, (const uint8_t*) map->index, map->rows * 4, 4);
    }
    map->mode = REUSE;
  }
  w->prediction = saved;
}

bool rws_write_rows(rws_writer* w, uintptr_t name, const uint8_t* data, size_t n, unsigned width)
{
  rws_derived* h = w->histories.derived;
  if (!h || !n || n != h->map.rows)
    return false;

  rws_row_map* map = &h->map;
  unsigned slot = newest_key(h, name, map->source_rows, width);
  if (slot == h->sources_kept)
    return false;
  if (!selects(map->index, n, h->sources[slot].data, data, width))
    return false;

  /* Four full blocks cost at least sixteen header bytes, more than
     a twelve-byte reference even if every block is constant. */
  size_t literal = map->mode == REUSE && n * width >= 4 * RWS_BLOCK_SIZE
    ? 16 : rws_matrix_cost(w, data, n * width, width);
  if (rws_map_cost(w) >= literal)
    return false;

  rws_add_feature(&w->versions, RWS_VERSION_ROW_MAPS);
  put_map(w, slot);
  rws_writer_progress(w, n * width);
  return true;
}

/* Whether the current map selects 'strings' from the newest character
   vector of that name, whose slot is then '*slot'. R has one string of
   each spelling and encoding, so pointers are compared. */
bool rws_find_string_rows(const rws_writer* w, uintptr_t name, const SEXP* strings, size_t n, unsigned* slot)
{
  const rws_derived* h = w->histories.derived;
  if (!h || !n || n != h->map.rows)
    return false;

  unsigned width = sizeof(SEXP);
  *slot = newest_of(h->strings, h->strings_kept, name, h->map.source_rows, width);
  return *slot < h->strings_kept &&
    selects(h->map.index, h->map.rows, h->strings[*slot].data, (const uint8_t*) strings, width);
}

/* Whether a character column can have the current map at the price of a
   reference: a column has written it already, or a number column still to
   come would, whose blocks take more than the map does. That is an estimate:
   it does not see that columns in between can leave less for that one to
   take, as a copy of it under another name does. */
bool rws_map_is_paid(rws_writer* w)
{
  rws_derived* h = w->histories.derived;
  rws_row_map* map = &h->map;
  if (map->mode == REUSE)
    return true;
  if (map->later != UNKNOWN)
    return map->later == PAYS;

  size_t cost = rws_map_cost(w);
  rws_prediction saved = w->prediction;
  rws_predict_literal(w, map->rows);
  map->later = LOSES;
  for (unsigned j = 0; j < h->sources_kept && map->later == LOSES; j++) {
    const rws_source* key = &h->sources[j];
    if (!key->planned || !needs_source(w, key, NULL, 0, 0))
      continue;

    const void* data = DATAPTR_RO(rws_row_column(w, map->items[key->column]));
    if (rws_payload_cost(w, data, map->rows * key->width, key->width, cost) > cost)
      map->later = PAYS;
  }

  /* what was measured has other blocks once the columns before it are out */
  rws_forget_measured(w);
  w->prediction = saved;
  return map->later == PAYS;
}

void rws_write_string_rows(rws_writer* w, unsigned slot, size_t n)
{
  rws_add_feature(&w->versions, RWS_VERSION_STRING_ROWS);
  put_map(w, slot);
  rws_writer_progress(w, n * sizeof(SEXP));
}

/* Only checked row numbers go into the map. Read a packed index a
   block at a time, as for the indices of a string dictionary. */
static void read_index(rws_reader* r, unsigned mode, const rws_row_map* map)
{
  size_t n = map->rows, rows = map->source_rows;
  uint32_t* index = map->index;
  if (mode == BITMAP) {
    size_t bytes = (rows + 7) / 8;
    SEXP mask = PROTECT(Rf_allocVector(RAWSXP, bytes));
    uint8_t* bits = RAW(mask);
    rws_get_bytes(r, bits, bytes);
    size_t count = 0;
    for (size_t i = 0; i < bytes * 8; i++) {
      if (bits[i / 8] & (1u << (i % 8))) {
        if (i >= rows || count >= n)
          rws_corrupt("invalid row map bitmap");
        index[count++] = (uint32_t) i;
      }
    }
    if (count != n)
      rws_corrupt("invalid row map bitmap");
    UNPROTECT(1);
  } else {
    for (size_t i = 0; i < n;) {
      size_t take = n - i < RWS_INDEX_PIECE ? n - i : RWS_INDEX_PIECE;
      const uint8_t* data = rws_get_span(r, take * sizeof(uint32_t));
      for (size_t j = 0; j < take; j++) {
        uint32_t row;
        memcpy(&row, data + j * sizeof(row), sizeof(row));
        if (row >= rows)
          rws_corrupt("invalid row map index");
        index[i + j] = row;
      }
      i += take;
    }
  }
}

/* The length of a column that takes its elements from 'key', once the
   index that it uses is in the reader's map. */
static size_t read_map(rws_reader* r, const rws_source* key, unsigned mode)
{
  size_t rows = key->rows;
  rws_row_map* map = &r->histories.derived->map;
  if (mode == REUSE) {
    if (map->source_rows != rows)
      rws_corrupt("invalid row map reuse");
    return map->rows;
  }
  uint64_t length = rws_get_varint(r);
  if (mode > INDEX || length < RWS_KEY_MIN_ROWS || length > rows || length > RWS_ROW_INDEX_BUDGET / sizeof(uint32_t))
    rws_corrupt("invalid row map dimensions");
  size_t n = (size_t) length;
  allocate_index(map, n, rows);
  read_index(r, mode, map);
  return n;
}

size_t rws_row_shape(rws_reader* r, unsigned width, const rws_source** source)
{
  const rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  unsigned mode = rws_get_u8(r);
  if (!h || slot >= h->sources_kept)
    rws_corrupt("invalid row map source");
  const rws_source* key = &h->sources[slot];
  if (key->width != width)
    rws_corrupt("invalid row map source");

  *source = key;
  return read_map(r, key, mode);
}

const rws_source* rws_string_row_shape(rws_reader* r)
{
  const rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  unsigned mode = rws_get_u8(r);
  if (!h || slot >= h->strings_kept)
    rws_corrupt("invalid row map source");

  const rws_source* key = &h->strings[slot];
  read_map(r, key, mode);
  return key;
}

void rws_read_rows(rws_reader* r, uint8_t* data, const rws_source* key, size_t n, unsigned width)
{
  const rws_row_map* map = &r->histories.derived->map;
  if (map->rows != n || map->source_rows > key->bytes / width)
    rws_corrupt("invalid row map dimensions");
  rws_gather(data, key->data, map->index, n, width RWS_GHOST(, map->source_rows));
  r->unpolled += n * width;
  rws_reader_poll(r);
}

/* ---- matrix selections ----
 *
 * A matrix whose rows, or whose columns, are those of an earlier matrix,
 * as a training or a test set is of the data it was split from (#460).
 * RWS_SELECTION_MARKER in place of the length is followed by the slot of
 * the source in the extended key history, a mode, and as varints the
 * number of lines selected and the extent that both matrices share: the
 * columns when the lines are rows, the rows when they are columns. Then
 * comes a bitmap of the source's lines, or the zero-based number of each
 * line as blocks of 32-bit integers, as for a row map. The source has
 * as many lines as its length divided by the shared extent gives.
 *
 * The result is a literal to every history but that of missing masks,
 * as a matrix written through a row dictionary is: a later copy or
 * transpose of it is still a reference, and it can be the source of
 * another selection.
 */
#define BY_COLUMNS 4u

/* Candidates that pass the first look before one of them is found to
   match. */
#define SELECTION_TRIES 4

/* The columns that a second look at rows takes. */
#define SECOND_LOOK 16

/* How many times the size of a matrix its source can be in fast mode. A
   smaller part of its source saves little next to what the source takes,
   and a look through the source can cost more than writing the matrix. */
#define FAST_SOURCE_RATIO 32

/* A hash of 'depth' elements of each of the 'lines' of a matrix, which
   are 'across' elements long: of the first of each column, or of those of
   each row in columns spread over all of them, reading one column at a
   time. */
RWS_TAKES(hashes, lines) RWS_TAKES(data, lines * across * width)
static void fingerprint(
  uint64_t* hashes,
  const uint8_t* data,
  size_t lines,
  size_t across,
  unsigned width,
  bool by_columns,
  size_t depth
) {
  if (by_columns) {
    for (size_t j = 0; j < lines; j++)
      hashes[j] = rws_hash_bytes(data + j * across * width, depth * width);
    return;
  }

  memset(hashes, 0, lines * sizeof(uint64_t));
  for (size_t j = 0; j < depth; j++)
    combine(hashes, data + j * across / depth * lines * width, lines, width);
}

/* Whether 'data' holds the lines of 'source' that the map names, each
   'across' elements long. */
RWS_TAKES(index, lines)
static bool selected(
  const uint32_t* index,
  size_t source_lines,
  size_t lines,
  const uint8_t* source,
  const uint8_t* data,
  size_t across,
  unsigned width,
  bool by_columns
) {
  if (by_columns) {
    size_t bytes = across * width;
    for (size_t j = 0; j < lines; j++) {
      if (memcmp(data + j * bytes, source + index[j] * bytes, bytes))
        return false;
    }
    return true;
  }

  for (size_t j = 0; j < across; j++) {
    if (!selects(index, lines, source + j * source_lines * width, data + j * lines * width, width))
      return false;
  }
  return true;
}

/* How many lines 'key' has for a matrix of 'rows' by 'columns' to be
   a selection of: its rows, or its columns. Zero unless it is a whole
   matrix of the same type that agrees in the other extent, has at least
   as many lines, at most 'limit' lines and no more than 'largest' elements. */
RWS_ENSURES(result <= limit && (result == 0 || result >= (by_columns ? columns : rows)))
static size_t lines_of(
  const rws_source* key,
  unsigned width,
  size_t rows,
  size_t columns,
  bool by_columns,
  size_t largest,
  size_t limit
) {
  if (!key->matrix_rows || key->width != width || key->bytes != key->rows * width || key->rows > largest)
    return 0;

  size_t key_rows = key->matrix_rows, key_columns = key->rows / key_rows;
  if (by_columns)
    return key_rows == rows && key_columns >= columns && key_columns <= limit ? key_columns : 0;
  return key_columns == columns && key_rows >= rows && key_rows <= limit ? key_rows : 0;
}

/* Look for the lines of the matrix among those of 'key', each 'across'
   elements long. A first look takes one element of each row, or eight
   of each column, and costs next to nothing for a matrix that has
   nothing to do with the key. '*tries' counts the keys that pass it, as
   any matrix of zeros and ones does. A second look, at rows of many
   elements, takes a few of them, which tells most of those apart, and the
   last takes whole lines. Returns the mode of the map, or zero. 'from' has
   room for a hash of each line of the key, followed by one for each line
   of the matrix and a table of table_capacity() entries. */
RWS_TAKES(index, lines) RWS_REQUIRES(source_lines > 0 && source_lines <= RWS_SELECTION_MAX_LINES)
static unsigned find_lines(
  uint32_t* index,
  size_t source_lines,
  size_t lines,
  const rws_source* key,
  const uint8_t* data,
  size_t across,
  bool by_columns,
  uint64_t* from,
  unsigned* tries
) {
  unsigned width = key->width;
  RWS_EACH_BELOW(index, source_lines);
  uint64_t* to = from + source_lines;
  uint32_t* table = (uint32_t*) (to + lines);
  /* this key's own, as a failed lookup clears the whole table */
  size_t capacity = table_capacity(source_lines);

  unsigned looks = 0;
  size_t depths[3];
  depths[looks++] = !by_columns ? 1 : across < 8 ? across : 8;
  if (!by_columns && across >= 4 * SECOND_LOOK)
    depths[looks++] = SECOND_LOOK;
  if (depths[0] < across)
    depths[looks++] = across;

  unsigned mode = 0;
  for (unsigned i = 0; i < looks; i++) {
    fingerprint(from, key->data, source_lines, across, width, by_columns, depths[i]);
    fingerprint(to, data, lines, across, width, by_columns, depths[i]);
    mode = find_rows(index, source_lines, lines, from, to, table, capacity);
    if (!mode)
      return 0;
    if (i == 0)
      (*tries)++;
  }

  return selected(index, source_lines, lines, key->data, data, across, width, by_columns) ? mode : 0;
}

bool rws_plan_selection(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  rws_selection_plan* plan
) {
  rws_derived* h = w->histories.derived;
  if (!h)
    return false;

  size_t columns = n / rows;
  size_t largest = w->policy.mode == RWS_FAST ? FAST_SOURCE_RATIO * n : SIZE_MAX;
  size_t most = 0;
  for (unsigned k = 0; k < h->kept; k++) {
    for (unsigned by_columns = 0; by_columns < 2; by_columns++) {
      size_t lines = lines_of(&h->keys[k], width, rows, columns, by_columns, largest, RWS_SELECTION_MAX_LINES);
      most = lines > most ? lines : most;
    }
  }
  if (!most)
    return false;

  /* One allocation for the candidate with the most lines: the hashes of
     its lines and of the matrix's, a table at most half full, and the
     number of each line of the matrix, which has no more lines than its
     source. */
  size_t longest = rows > columns ? rows : columns;
  if (longest > most)
    longest = most;
  size_t capacity = table_capacity(most);
  size_t hashes = (most + longest) * sizeof(uint64_t);
  uint64_t* from = rws_writer_scratch(w, hashes + (capacity + longest) * sizeof(uint32_t));
  size_t lines = 0, source_lines = 0;
  uint32_t* index = (uint32_t*) from + hashes / sizeof(uint32_t) + capacity;

  /* The newest matrix that every row comes from, or else every column. */
  unsigned slot = 0, mode = 0, tries = 0;
  bool by_columns = false;
  for (unsigned k = 0; k < 2 * h->kept && !mode && tries < SELECTION_TRIES; k++) {
    slot = k / 2;
    by_columns = k % 2;
    const rws_source* key = &h->keys[slot];
    source_lines = lines_of(key, width, rows, columns, by_columns, largest, most);
    if (!source_lines)
      continue;
    lines = by_columns ? columns : rows;
    mode = find_lines(index, source_lines, lines, key, data, n / lines, by_columns, from, &tries);
  }
  if (!mode)
    return false;

  /* The hashes are done with, and a bitmap takes less room than they
     did. Neither it nor the line numbers use column predictors. */
  uint8_t* bits = (uint8_t*) from;
  size_t bytes = (source_lines + 7) / 8;
  rws_prediction saved = rws_suspend_prediction(w);
  size_t cost = 3 * RWS_VARINT_MAX + 2;
  if (mode == BITMAP) {
    memset(bits, 0, bytes);
    for (size_t i = 0; i < lines; i++)
      bits[index[i] / 8] |= (uint8_t) (1u << (index[i] % 8));
    cost += rws_matrix_cost(w, bits, bytes, 1);
  } else {
    cost += rws_matrix_cost(w, (const uint8_t*) index, lines * 4, 4);
  }
  w->prediction = saved;

  /* The ordinary blocks, with the predictors they would be written
     with, and only until they are the larger. */
  if (rws_payload_cost(w, data, n * width, width, cost) <= cost)
    return false;

  plan->slot = slot;
  plan->mode = mode | (by_columns ? BY_COLUMNS : 0);
  plan->lines = lines;
  plan->data = mode == BITMAP ? bits : (const uint8_t*) index;
  plan->size = mode == BITMAP ? bytes : lines * 4;
  return true;
}

void rws_write_selection(rws_writer* w, const rws_selection_plan* plan, size_t n, unsigned width)
{
  rws_prediction saved = rws_suspend_prediction(w);
  const rws_source* key = &w->histories.derived->keys[plan->slot];
  rws_add_feature(&w->versions, RWS_VERSION_MATRIX_SELECTIONS);
  if (key->bytes > key->plain)
    rws_add_feature(&w->versions, RWS_VERSION_LONG_KEYS);
  rws_put_varint(w, RWS_SELECTION_MARKER);
  rws_put_u8(w, (uint8_t) plan->slot);
  rws_put_u8(w, (uint8_t) plan->mode);
  rws_put_varint(w, plan->lines);
  rws_put_varint(w, n / plan->lines);
  rws_category(w, RWS_STAT_numeric);
  if ((plan->mode & ~BY_COLUMNS) == BITMAP) {
    rws_put_bytes(w, plan->data, plan->size);
  } else {
    rws_writer_flush(w, 1);
    rws_matrix_blocks(w, plan->data, plan->size, 4);
  }
  rws_writer_progress(w, n * width);
  w->prediction = saved;
}

size_t rws_selection_shape(rws_reader* r, unsigned width, rws_selection* selection)
{
  rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  unsigned mode = rws_get_u8(r);
  uint64_t lines = rws_get_varint(r);
  uint64_t across = rws_get_varint(r);
  if (!h || slot >= h->kept || h->keys[slot].width != width ||
      h->keys[slot].bytes != h->keys[slot].rows * width)
    rws_corrupt("invalid matrix selection source");

  const rws_source* key = &h->keys[slot];
  unsigned kind = mode & ~BY_COLUMNS;
  if ((kind != BITMAP && kind != INDEX) || across == 0 || across > RWS_DERIVED_BUDGET / 4 || key->rows % across != 0)
    rws_corrupt("invalid matrix selection dimensions");

  uint64_t source_lines = key->rows / across;
  if (lines == 0 || lines > source_lines || source_lines > RWS_SELECTION_MAX_LINES)
    rws_corrupt("invalid matrix selection dimensions");

  RWS_BOUND(source_lines * across == key->rows);
  RWS_BOUND(source_lines * across * width == key->bytes);
  RWS_GHOST(selection->width = width;)
  selection->lines = (size_t) lines;
  selection->source_lines = (size_t) source_lines;
  selection->across = (size_t) across;
  selection->mode = mode;
  selection->source = key->data;
  return (size_t) (lines * across);
}

RWS_TAKES(data, lines * across * width) RWS_TAKES(source, source_lines * across * width)
RWS_TAKES(index, lines) RWS_TAKES_RANGE(index, 0, source_lines)
RWS_REQUIRES(lines <= source_lines && source_lines <= RWS_SELECTION_MAX_LINES)
RWS_REQUIRES(across <= RWS_DERIVED_BUDGET / 4 && (width == 4 || width == 8))
static void gather_rows(
  uint8_t* data,
  const uint8_t* source,
  const uint32_t* index,
  size_t lines,
  size_t source_lines,
  size_t across,
  unsigned width
) {
  for (size_t j = 0; j < across; j++) {
    rws_gather(data + j * lines * width, source + j * source_lines * width, index, lines, width RWS_GHOST(, source_lines));
  }
}

/* A selected column goes straight to its place as its index is
   checked. A row needs the index again for each column. */
RWS_TAKES(data, lines * across * width) RWS_TAKES(source, source_lines * across * width)
RWS_TAKES(index, lines) RWS_CHECKS_RANGE(index, 0, source_lines)
RWS_REQUIRES(lines <= source_lines && source_lines <= RWS_SELECTION_MAX_LINES)
RWS_REQUIRES(across <= RWS_DERIVED_BUDGET / 4 && (width == 4 || width == 8))
static void select_lines(
  uint8_t* data,
  const uint8_t* source,
  const uint32_t* index,
  size_t lines,
  size_t source_lines,
  size_t across,
  unsigned width,
  bool columns
) {
  size_t bytes = across * width;
  for (size_t i = 0; i < lines; i++) {
    size_t line = index[i];
    if (line >= source_lines)
      rws_corrupt("invalid matrix selection index");
    RWS_CHECKED_AT(index, i, true);
    if (columns)
      memcpy(data + i * bytes, source + line * bytes, bytes);
  }
  if (!columns)
    gather_rows(data, source, index, lines, source_lines, across, width);
}

RWS_TAKES(data, lines * across * width) RWS_TAKES(source, source_lines * across * width)
RWS_TAKES(index, lines) RWS_TAKES_BELOW(index, source_lines)
RWS_REQUIRES(lines <= source_lines && source_lines <= RWS_SELECTION_MAX_LINES)
RWS_REQUIRES(across <= RWS_DERIVED_BUDGET / 4 && (width == 4 || width == 8))
static void select_bitmap(
  rws_reader* r,
  uint8_t* data,
  const uint8_t* source,
  uint32_t* index,
  size_t lines,
  size_t source_lines,
  size_t across,
  unsigned width,
  bool columns
) {
  size_t bytes = across * width;
  size_t size = (source_lines + 7) / 8;
  SEXP mask = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) size));
  const uint8_t* bits = RAW(mask);
  RWS_BOUND(size <= (RWS_SELECTION_MAX_LINES + 7) / 8);
  rws_get_bytes(r, RAW(mask), size);
  size_t count = 0;
  for (size_t i = 0; i < size * 8; i++) {
    if (bits[i / 8] & (1u << (i % 8))) {
      if (i >= source_lines || count >= lines)
        rws_corrupt("invalid matrix selection bitmap");
      if (!columns)
        index[count] = (uint32_t) i;
      else
        memcpy(data + count * bytes, source + i * bytes, bytes);
      count++;
    }
  }
  if (count != lines)
    rws_corrupt("invalid matrix selection bitmap");
  if (!columns)
    gather_rows(data, source, index, lines, source_lines, across, width);
  UNPROTECT(1);
}

void rws_read_selection(rws_reader* r, uint8_t* data, const rws_selection* selection, unsigned width)
{
  size_t lines = selection->lines, source_lines = selection->source_lines, across = selection->across;
  const uint8_t* source = selection->source;

  bool columns = selection->mode & BY_COLUMNS;
  bool bitmap = (selection->mode & ~BY_COLUMNS) == BITMAP;
  SEXP numbers = PROTECT(Rf_allocVector(INTSXP, (R_xlen_t) lines));
  if (bitmap) {
    uint32_t* index = (uint32_t*) INTEGER(numbers);
    RWS_EACH_BELOW(index, source_lines);
    select_bitmap(r, data, source, index, lines, source_lines, across, width, columns);
  } else {
    uint32_t* index = (uint32_t*) INTEGER(numbers);
    rws_get_bytes(r, index, lines * 4);
    select_lines(data, source, index, lines, source_lines, across, width, columns);
  }
  UNPROTECT(1);

  r->unpolled += lines * across * width;
  rws_reader_poll(r);
}
