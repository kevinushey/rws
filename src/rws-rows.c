#include <stdlib.h>

#include "rws-internal.h"

/* The marker in place of a numeric length is followed by a zero-based
   derived key and a mode. A new map carries the target length and a
   selection bitmap or a packed column of zero-based source row numbers.
   Later vectors can use that map with any key of the same length, and
   character vectors with any earlier character vector of that length,
   which have a history and slots of their own (#688).

   Under RWS_VERSION_TABLES the selection can be coded instead. Then come
   a byte of how, a varint with a bit for the slot of each number column
   whose missing values tell rows apart, the slot of a column of the
   source if the first byte names one, and the size of the coded bytes as
   a varint. The coded bytes are a bit for each row of the source,
   range-coded given what both sides know of the row by then: which of
   those number columns are missing there, which of the last
   RWS_ROW_SELECTIONS maps of as long a source had the row, and its value
   in the column named, a number column or a character column in its own
   history. See row_patterns(). So the rows that drop_na() or
   complete.cases() leave take a few bytes, and so do those of a training
   set within them that a column tells from the rest, and the test set
   that is the rest. A sample of the rows takes what its share of them
   makes it, as it has to. */
enum { REUSE = RWS_MAP_REUSE, BITMAP, INDEX, CODED };

/* The byte of how a selection is coded: which limit its counts have, of
   those of run_selection() in rws-contexts.c, and what the column is
   whose values tell rows apart. */
#define CODED_LIMIT 0x03u
#define CODED_VALUE_SHIFT 2
enum { NO_VALUE, NUMBER_VALUE, STRING_VALUE, VALUE_KINDS };

/* The most numbers that the rows of a source get for what is known of
   them, and the most values of a column that can be part of that: a
   column with more is as good as a number for each row. */
#define CONTEXTS 4096
#define VALUES 256
/* The most columns of so few values that a writer counts the bits with. */
#define VALUE_TRIES 48
#define TABLE_BITS 13
#define TABLE_SLOTS ((size_t) 1 << TABLE_BITS)

/* What a bitmap's cost is found to overstate, in bytes: the bitmap of
   the 8,601 of 12,810 rows of a panel that a model kept took about 110
   bytes in the text of its file, and 175 as a block. */
#define BITMAP_MARGIN 64

/* Where a pattern has the number of the row's value, above a bit for
   each key and each selection. */
#define VALUE_SHIFT 48
#if RWS_ROW_KEYS + RWS_ROW_SELECTIONS > VALUE_SHIFT
# error "a pattern has no room for every key and selection"
#endif

/* What rws_map_is_paid() found of the number columns still to come. */
enum { UNKNOWN, LOSES, PAYS };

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
    rws_no_memory("rws: cannot allocate row map");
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
  map->ordered = j == n;
  if (j == n) {
    /* An ordered subset can be so sparse that even uncompressed
       row numbers take less space than one bit per source row. */
    return (rows + 7) / 8 > n * sizeof(uint32_t) ? INDEX : BITMAP;
  }

  /* The first row is nowhere in the source, as for most unrelated data:
     no need for a table to find that out again. */
  if (j == 0)
    return 0;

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

/* Only the most recent of 'kept' keys of each shape can supply a given
   column. Keep older tables with the same schema out of the row
   fingerprints. */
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
  return newest_of(h->keys, h->kept, name, rows, width);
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
      SEXP x = rws_row_column(w, items[i]);
      if (x == NULL || TYPEOF(x) != (key->width == 4 ? INTSXP : REALSXP))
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
  map->later = UNKNOWN;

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
  SEXP x = rws_row_column(w, map->items[key->column]);
  bool shaped = x != NULL && TYPEOF(x) == (key->width == 4 ? INTSXP : REALSXP) &&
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
static void set_bits(const rws_row_map* map, uint8_t* bits)
{
  memset(bits, 0, (map->source_rows + 7) / 8);
  for (size_t i = 0; i < map->rows; i++)
    bits[map->index[i] / 8] |= 1u << (map->index[i] % 8);
}

static SEXP selection(const rws_row_map* map)
{
  SEXP mask = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) ((map->source_rows + 7) / 8)));
  set_bits(map, RAW(mask));
  UNPROTECT(1);
  return mask;
}

/* ---- coded selections ---- */

/* The newest of the selections is the map's from now on. A map that no
   column uses is never written, and never gets here on either side. */
static void remember_selection(rws_derived* h)
{
  const rws_row_map* map = &h->map;
  rws_row_selection* oldest = &h->selections[RWS_ROW_SELECTIONS - 1];
  uint8_t* bits = realloc(oldest->bits, (map->source_rows + 7) / 8);
  if (!bits)
    rws_no_memory("rws: cannot allocate row map");

  memmove(h->selections + 1, h->selections, (RWS_ROW_SELECTIONS - 1) * sizeof(rws_row_selection));
  h->selections[0] = (rws_row_selection) { bits, map->source_rows };
  set_bits(map, bits);
}

static inline bool missing_at(const uint8_t* data, size_t i, unsigned width)
{
  if (width == 4) {
    uint32_t bits;
    memcpy(&bits, data + i * 4, 4);
    return bits == UINT32_C(0x80000000);
  }
  uint64_t bits;
  memcpy(&bits, data + i * 8, 8);
  return (bits & (UINT64_MAX >> 1)) > UINT64_C(0x7ff0000000000000);
}

/* What coding a selection of the rows of a source works in. For each
   row: what is known of it, the number that stands for that, the number
   of its value in a column, and whether the selection has it. And a
   table to number them with. */
typedef struct coding_room {
  uint64_t* patterns;
  uint64_t* slots;
  uint16_t* contexts;
  uint16_t* values;
  uint16_t* numbers; /* one more than the number of the key in the slot, or zero */
  uint8_t* selected;
} coding_room;

/* The caller protects it. */
static SEXP allocate_room(size_t rows, coding_room* room)
{
  SEXP memory = Rf_allocVector(RAWSXP, (R_xlen_t) (rows * 13 + TABLE_SLOTS * 10));
  /* a raw vector's bytes are aligned as doubles are */
  room->patterns = (uint64_t*) (void*) RAW(memory);
  room->slots = room->patterns + rows;
  room->contexts = (uint16_t*) (void*) (room->slots + TABLE_SLOTS);
  room->values = room->contexts + rows;
  room->numbers = room->values + rows;
  room->selected = (uint8_t*) (room->numbers + TABLE_SLOTS);
  return memory;
}

/* Number the 'rows' keys of 'width' bytes at 'keys' in order of first
   use, into 'out'. Returns how many numbers that took. Past 'limit' of
   them, the keys not seen before share the last if 'share', and the
   answer is zero otherwise. Neither depends on where the table has a
   key, which differs from one process to the next. */
static unsigned number_keys(
  coding_room* room,
  const uint8_t* keys,
  unsigned width,
  size_t rows,
  unsigned limit,
  bool share,
  uint16_t* out
) {
  memset(room->numbers, 0, TABLE_SLOTS * sizeof(uint16_t));
  unsigned distinct = 0;
  uint64_t last = 0;
  uint16_t number = 0;
  for (size_t i = 0; i < rows; i++) {
    uint64_t key = 0;
    memcpy(&key, keys + i * width, width);
    if (i == 0 || key != last) {
      size_t slot = rws_value_slot(key, 64 - TABLE_BITS);
      while (room->numbers[slot] && room->slots[slot] != key)
        slot = (slot + 1) % TABLE_SLOTS;
      if (!room->numbers[slot] && distinct < limit) {
        room->slots[slot] = key;
        room->numbers[slot] = (uint16_t) ++distinct;
      }
      if (!room->numbers[slot] && !share)
        return 0;
      last = key;
      number = room->numbers[slot] ? (uint16_t) (room->numbers[slot] - 1) : (uint16_t) (limit - 1);
    }
    out[i] = number;
  }
  return distinct;
}

/* Whether 'key' has an element for each of 'rows' rows. One of no more
   than RWS_ROW_MAX_ROWS keeps them all, on both sides. A writer can have
   left out the strings of a character vector. */
static bool has_rows(const rws_source* key, size_t rows)
{
  return key->rows == rows && (key->width == 4 || key->width == 8) && key->data != NULL &&
         key->bytes >= rows * key->width;
}

/* The keys that a selection can follow from the values of: the number
   columns, or the character columns. Strings are told apart as pointers,
   as R has one of each spelling and encoding on both sides: see
   strings_stay_apart() for the ones that it has not. */
static const rws_source* value_keys(const rws_derived* h, unsigned kind, unsigned* kept)
{
  *kept = kind == NUMBER_VALUE ? h->kept : h->strings_kept;
  return kind == NUMBER_VALUE ? h->keys : h->strings;
}

/* Whether a reader in a session with another encoding has as many
   different strings in the character column 'key' as there are here. It
   translates a string that has no encoding, and can get one that the
   column has too: the rows of the two then count as one value there, and
   as two here. */
static bool strings_stay_apart(coding_room* room, const rws_source* key, size_t rows)
{
  if (!number_keys(room, key->data, key->width, rows, VALUES, false, room->values))
    return false;

  for (size_t slot = 0; slot < TABLE_SLOTS; slot++) {
    if (!room->numbers[slot])
      continue;

    SEXP string;
    memcpy(&string, &room->slots[slot], sizeof(string));
    if (rws_string_may_change(string))
      return false;
  }
  return true;
}

/* The number columns of 'rows' rows in which something is missing, an NA
   or a NaN, as a bit for the slot of each. A writer names them, and does
   not leave it to the reader to find them: a reader can have keys of as
   many rows that the writer no longer has, from before the writer kept
   the longer history that row maps need. */
static uint64_t missing_keys(const rws_derived* h, size_t rows)
{
  uint64_t mask = 0;
  for (unsigned j = 0; j < h->kept; j++) {
    const rws_source* key = &h->keys[j];
    if (!has_rows(key, rows))
      continue;
    for (size_t i = 0; i < rows; i++) {
      if (missing_at(key->data, i, key->width)) {
        mask |= UINT64_C(1) << j;
        break;
      }
    }
  }
  return mask;
}

/* What a reader knows of each of the 'rows' rows of a source before it
   has the selection: which of the number columns in 'mask' are missing
   there, and which of the remembered selections of as long a source have
   the row. Such columns are the source's own, as a rule, and such
   selections earlier subsets of it, but nothing depends on that: both
   sides have those keys and have remembered the same selections,
   whatever they are. */
static void row_patterns(const rws_derived* h, size_t rows, uint64_t mask, uint64_t* patterns)
{
  memset(patterns, 0, rows * sizeof(uint64_t));

  unsigned bit = 0;
  for (unsigned j = 0; j < h->kept; j++) {
    if (!(mask >> j & 1))
      continue;

    const rws_source* key = &h->keys[j];
    if (key->width == 4) {
      for (size_t i = 0; i < rows; i++)
        patterns[i] |= (uint64_t) missing_at(key->data, i, 4) << bit;
    } else {
      for (size_t i = 0; i < rows; i++)
        patterns[i] |= (uint64_t) missing_at(key->data, i, 8) << bit;
    }
    bit++;
  }

  for (unsigned j = 0; j < RWS_ROW_SELECTIONS; j++) {
    const rws_row_selection* s = &h->selections[j];
    if (s->bits == NULL || s->source_rows != rows)
      continue;
    for (size_t i = 0; i < rows; i++)
      patterns[i] |= (uint64_t) ((s->bits[i / 8] >> (i % 8)) & 1) << bit;
    bit++;
  }
}

/* The number of each row in room->contexts: equal for rows with one
   pattern and, if there is a 'value', one value in that column. Returns
   how many numbers there are, or zero for a column of more than VALUES
   values. The patterns stay as they were. */
static unsigned row_contexts(coding_room* room, size_t rows, const rws_source* value)
{
  uint64_t* patterns = room->patterns;
  if (value != NULL) {
    unsigned values = number_keys(room, value->data, value->width, rows, VALUES, false, room->values);
    if (values < 2)
      return 0;
    for (size_t i = 0; i < rows; i++)
      patterns[i] |= (uint64_t) room->values[i] << VALUE_SHIFT;
  }

  unsigned distinct = number_keys(room, (const uint8_t*) patterns, 8, rows, CONTEXTS, true, room->contexts);
  if (value != NULL) {
    for (size_t i = 0; i < rows; i++)
      patterns[i] &= (UINT64_C(1) << VALUE_SHIFT) - 1;
  }
  return distinct;
}

static void set_selected(const rws_row_map* map, uint8_t* selected)
{
  memset(selected, 0, map->source_rows);
  for (size_t i = 0; i < map->rows; i++)
    selected[map->index[i]] = 1;
}

/* The column that the map's selection was found to follow from, where
   it is in the history now, or NULL. */
static const rws_source* value_key(const rws_derived* h)
{
  const rws_row_map* map = &h->map;
  if (map->value == NO_VALUE)
    return NULL;

  unsigned kept;
  const rws_source* keys = value_keys(h, map->value, &kept);
  for (unsigned j = 0; j < kept; j++) {
    if (keys[j].age == map->value_age)
      return has_rows(&keys[j], map->source_rows) ? &keys[j] : NULL;
  }
  return NULL;
}

/* What put_coded() would write of the map, having chosen how: the number
   column whose values leave the least to say, if any does better than
   none, and then how fast the counts forget. */
static size_t coded_cost(rws_writer* w)
{
  rws_derived* h = w->histories.derived;
  rws_row_map* map = &h->map;
  size_t rows = map->source_rows;
  coding_room room;
  PROTECT(allocate_room(rows, &room));
  row_patterns(h, rows, missing_keys(h, rows), room.patterns);
  set_selected(map, room.selected);

  map->limit = 1;
  map->value = NO_VALUE;
  unsigned distinct = row_contexts(&room, rows, NULL);
  size_t best = rws_row_bits_cost(w, room.selected, room.contexts, rows, distinct, map->limit);
  unsigned tries = 0;
  for (unsigned kind = NUMBER_VALUE; kind < VALUE_KINDS; kind++) {
    unsigned kept;
    const rws_source* keys = value_keys(h, kind, &kept);
    for (unsigned j = 0; j < kept && tries < VALUE_TRIES; j++) {
      if (!has_rows(&keys[j], rows) || !(distinct = row_contexts(&room, rows, &keys[j])))
        continue;
      tries++;
      size_t cost = 1 + rws_row_bits_cost(w, room.selected, room.contexts, rows, distinct, map->limit);
      if (cost < best && (kind != STRING_VALUE || strings_stay_apart(&room, &keys[j], rows))) {
        best = cost;
        map->value = kind;
        map->value_age = keys[j].age;
      }
    }
  }

  distinct = row_contexts(&room, rows, value_key(h));
  for (unsigned limit = 0; limit < RWS_ROW_BIT_LIMITS; limit++) {
    if (limit == 1)
      continue;
    size_t cost = (map->value != NO_VALUE) + rws_row_bits_cost(w, room.selected, room.contexts, rows, distinct, limit);
    if (cost < best) {
      best = cost;
      map->limit = limit;
    }
  }
  UNPROTECT(1);
  return 1 + RWS_VARINT_MAX / 2 + best;
}

/* The numbers are those of the history as it is now, which is what the
   reader has when it gets here: columns can have gone in and out of it
   since the cost was taken. */
static void put_coded(rws_writer* w)
{
  const rws_derived* h = w->histories.derived;
  const rws_row_map* map = &h->map;
  size_t rows = map->source_rows;
  coding_room room;
  PROTECT(allocate_room(rows, &room));
  uint64_t mask = missing_keys(h, rows);
  row_patterns(h, rows, mask, room.patterns);
  set_selected(map, room.selected);
  const rws_source* value = value_key(h);
  unsigned distinct = row_contexts(&room, rows, value);

  size_t size;
  const uint8_t* coded = rws_code_row_bits(w, room.selected, room.contexts, rows, distinct, map->limit, &size);
  unsigned kind = value != NULL ? map->value : NO_VALUE;

  /* A reader keeps the keys that it is told it needs: those of number
     columns for row maps, which this can be the first of where its own
     source is a character column, and the character vectors for theirs. */
  w->versions |= RWS_VERSION_TABLES;
  if (mask != 0 || kind == NUMBER_VALUE)
    w->versions |= RWS_VERSION_ROW_MAPS;
  if (kind == STRING_VALUE)
    w->versions |= RWS_VERSION_STRING_ROWS;

  rws_put_u8(w, (uint8_t) (map->limit | kind << CODED_VALUE_SHIFT));
  rws_put_varint(w, mask);
  if (value != NULL) {
    unsigned kept;
    rws_put_u8(w, (uint8_t) (value - value_keys(h, kind, &kept)));
  }
  rws_put_varint(w, size);
  rws_put_bytes(w, coded, size);
  UNPROTECT(1);
}

/* The selection of a coded map, into its index. */
static void read_coded(rws_reader* r, size_t rows)
{
  const rws_derived* h = r->histories.derived;
  rws_row_map* map = &r->histories.derived->map;
  unsigned how = rws_get_u8(r);
  unsigned limit = how & CODED_LIMIT, kind = how >> CODED_VALUE_SHIFT;
  if (limit >= RWS_ROW_BIT_LIMITS || kind >= VALUE_KINDS)
    rws_corrupt("invalid coded row map");

  uint64_t mask = rws_get_varint(r);
  if (mask >> RWS_ROW_KEYS)
    rws_corrupt("invalid coded row map");
  for (unsigned j = 0; j < RWS_ROW_KEYS; j++) {
    if ((mask >> j & 1) && (j >= h->kept || !has_rows(&h->keys[j], rows)))
      rws_corrupt("invalid coded row map");
  }

  const rws_source* value = NULL;
  if (kind != NO_VALUE) {
    unsigned kept;
    const rws_source* keys = value_keys(h, kind, &kept);
    unsigned slot = rws_get_u8(r);
    if (slot >= kept || !has_rows(&keys[slot], rows))
      rws_corrupt("invalid coded row map");
    value = &keys[slot];
  }
  uint64_t coded = rws_get_varint(r);

  coding_room room;
  PROTECT(allocate_room(rows, &room));
  row_patterns(h, rows, mask, room.patterns);
  unsigned distinct = row_contexts(&room, rows, value);
  if (!distinct)
    rws_corrupt("invalid coded row map");

  rws_read_row_bits(r, room.selected, room.contexts, rows, distinct, limit, coded);
  size_t count = 0;
  for (size_t i = 0; i < rows; i++) {
    if (room.selected[i]) {
      if (count >= map->rows)
        rws_corrupt("invalid coded row map");
      map->index[count++] = (uint32_t) i;
    }
  }
  if (count != map->rows)
    rws_corrupt("invalid coded row map");
  UNPROTECT(1);

  r->unpolled += rows;
  rws_reader_poll(r);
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

    /* Rows that are repeated or out of order have no bit to code. A
       bitmap goes into the text, where it takes less than the block of
       its own that its cost is of. */
    if (w->policy.try_coded_rows && map->ordered) {
      size_t coded = RWS_VARINT_MAX + coded_cost(w);
      if (coded + (map->mode == BITMAP ? BITMAP_MARGIN : 0) < map->cost) {
        map->cost = coded;
        map->mode = CODED;
      }
    }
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
    } else if (map->mode == CODED) {
      put_coded(w);
    } else {
      rws_writer_flush(w, 1);
      rws_matrix_blocks(w, (const uint8_t*) map->index, map->rows * 4, 4);
    }
    if (w->policy.try_coded_rows)
      remember_selection(w->histories.derived);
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
  if (slot == h->kept)
    return false;
  if (!selects(map, h->keys[slot].data, data, width))
    return false;

  /* Four full blocks cost at least sixteen header bytes, more than
     a twelve-byte reference even if every block is constant. */
  size_t literal = map->mode == REUSE && n * width >= 4 * RWS_BLOCK_SIZE
    ? 16 : rws_matrix_cost(w, data, n * width, width);
  if (rws_map_cost(w) >= literal)
    return false;

  w->versions |= RWS_VERSION_ROW_MAPS;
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
  return *slot < h->strings_kept && selects(&h->map, h->strings[*slot].data, (const uint8_t*) strings, width);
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
  for (unsigned j = 0; j < h->kept && map->later == LOSES; j++) {
    const rws_source* key = &h->keys[j];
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
  w->versions |= RWS_VERSION_STRING_ROWS;
  put_map(w, slot);
  rws_writer_progress(w, n * sizeof(SEXP));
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
  uint64_t n = rws_get_varint(r);
  bool tables = (r->block_versions & RWS_VERSION_TABLES) != 0;
  if (mode > CODED || (mode == CODED && !tables) || n < RWS_KEY_MIN_ROWS || n > rows)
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
  } else if (mode == CODED) {
    read_coded(r, rows);
  } else {
    rws_get_bytes(r, map->index, map->rows * 4);
    for (size_t i = 0; i < map->rows; i++)
      if (map->index[i] >= rows)
        rws_corrupt("invalid row map index");
  }
  /* what a writer that codes selections remembered, whichever way it
     wrote this one */
  if (tables)
    remember_selection(r->histories.derived);
  return map->rows;
}

size_t rws_row_shape(rws_reader* r, unsigned width, const uint8_t** source)
{
  const rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  unsigned mode = rws_get_u8(r);
  if (!h || slot >= h->kept || h->keys[slot].width != width || h->keys[slot].rows > RWS_ROW_MAX_ROWS)
    rws_corrupt("invalid row map source");

  *source = h->keys[slot].data;
  return read_map(r, &h->keys[slot], mode);
}

size_t rws_string_row_shape(rws_reader* r, const SEXP** source)
{
  const rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  unsigned mode = rws_get_u8(r);
  if (!h || slot >= h->strings_kept)
    rws_corrupt("invalid row map source");

  *source = (const SEXP*) h->strings[slot].data;
  return read_map(r, &h->strings[slot], mode);
}

void rws_read_rows(rws_reader* r, uint8_t* data, const uint8_t* source, unsigned width)
{
  const rws_row_map* map = &r->histories.derived->map;
  rws_gather(data, source, map->index, map->rows, width);
  r->unpolled += map->rows * width;
  rws_reader_poll(r);
}

/* ---- matrix selections ----
 *
 * A matrix whose rows, or whose columns, are those of an earlier matrix,
 * as a training or a test set is of the data it was split from (#460).
 * RWS_SELECTION_MARKER in place of the length is followed by the slot of
 * the source in the history of row maps, a mode, and as varints the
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
static bool selected(
  const rws_row_map* map,
  const uint8_t* source,
  const uint8_t* data,
  size_t across,
  unsigned width,
  bool by_columns
) {
  if (by_columns) {
    size_t bytes = across * width;
    for (size_t j = 0; j < map->rows; j++) {
      if (memcmp(data + j * bytes, source + map->index[j] * bytes, bytes))
        return false;
    }
    return true;
  }

  for (size_t j = 0; j < across; j++) {
    if (!selects(map, source + j * map->source_rows * width, data + j * map->rows * width, width))
      return false;
  }
  return true;
}

/* How many lines 'key' has for a matrix of 'rows' by 'columns' to be
   a selection of: its rows, or its columns. Zero unless it is a whole
   matrix of the same type that agrees in the other extent, has at least
   as many lines and no more than 'largest' elements. */
static size_t lines_of(
  const rws_source* key,
  unsigned width,
  size_t rows,
  size_t columns,
  bool by_columns,
  size_t largest
) {
  if (!key->matrix_rows || key->width != width || key->bytes != key->rows * width || key->rows > largest)
    return 0;

  size_t key_rows = key->matrix_rows, key_columns = key->rows / key_rows;
  size_t lines = by_columns ? key_columns : key_rows;
  bool fits = by_columns ? key_rows == rows && key_columns >= columns :
                           key_columns == columns && key_rows >= rows;
  return fits && lines <= RWS_SELECTION_MAX_LINES ? lines : 0;
}

/* The entries of a lookup table that 'lines' fill at most half of. */
static size_t table_capacity(size_t lines)
{
  size_t capacity = 1;
  while (capacity < 2 * lines)
    capacity *= 2;
  return capacity;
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
static unsigned find_lines(
  rws_row_map* map,
  const rws_source* key,
  const uint8_t* data,
  size_t across,
  bool by_columns,
  uint64_t* from,
  unsigned* tries
) {
  unsigned width = key->width;
  size_t lines = map->rows, source_lines = map->source_rows;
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
    mode = find_rows(map, from, to, table, capacity);
    if (!mode)
      return 0;
    if (i == 0)
      (*tries)++;
  }

  return selected(map, key->data, data, across, width, by_columns) ? mode : 0;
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
      size_t lines = lines_of(&h->keys[k], width, rows, columns, by_columns, largest);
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
  rws_row_map map = { 0 };
  map.index = (uint32_t*) from + hashes / sizeof(uint32_t) + capacity;

  /* The newest matrix that every row comes from, or else every column. */
  unsigned slot = 0, mode = 0, tries = 0;
  bool by_columns = false;
  for (unsigned k = 0; k < 2 * h->kept && !mode && tries < SELECTION_TRIES; k++) {
    slot = k / 2;
    by_columns = k % 2;
    const rws_source* key = &h->keys[slot];
    map.rows = by_columns ? columns : rows;
    map.source_rows = lines_of(key, width, rows, columns, by_columns, largest);
    if (map.source_rows)
      mode = find_lines(&map, key, data, n / map.rows, by_columns, from, &tries);
  }
  if (!mode)
    return false;

  /* The hashes are done with, and a bitmap takes less room than they
     did. Neither it nor the line numbers use column predictors. */
  size_t lines = map.rows;
  uint8_t* bits = (uint8_t*) from;
  size_t bytes = (map.source_rows + 7) / 8;
  rws_prediction saved = rws_suspend_prediction(w);
  size_t cost = 3 * RWS_VARINT_MAX + 2;
  if (mode == BITMAP) {
    memset(bits, 0, bytes);
    for (size_t i = 0; i < lines; i++)
      bits[map.index[i] / 8] |= (uint8_t) (1u << (map.index[i] % 8));
    cost += rws_matrix_cost(w, bits, bytes, 1);
  } else {
    cost += rws_matrix_cost(w, (const uint8_t*) map.index, lines * 4, 4);
  }
  w->prediction = saved;

  /* The ordinary blocks, with the predictors they would be written
     with, and only until they are the larger. */
  if (rws_payload_cost(w, data, n * width, width, cost) <= cost)
    return false;

  plan->slot = slot;
  plan->mode = mode | (by_columns ? BY_COLUMNS : 0);
  plan->lines = lines;
  plan->data = mode == BITMAP ? bits : (const uint8_t*) map.index;
  plan->size = mode == BITMAP ? bytes : lines * 4;
  return true;
}

void rws_write_selection(rws_writer* w, const rws_selection_plan* plan, size_t n, unsigned width)
{
  rws_prediction saved = rws_suspend_prediction(w);
  const rws_source* key = &w->histories.derived->keys[plan->slot];
  w->versions |= RWS_VERSION_MATRIX_SELECTIONS;
  if (key->bytes > key->charge)
    w->versions |= RWS_VERSION_LONG_KEYS;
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
  if ((kind != BITMAP && kind != INDEX) || across == 0 || key->rows % across != 0)
    rws_corrupt("invalid matrix selection dimensions");

  uint64_t source_lines = key->rows / across;
  if (lines == 0 || lines > source_lines || source_lines > RWS_SELECTION_MAX_LINES)
    rws_corrupt("invalid matrix selection dimensions");

  *selection = (rws_selection) { key->data, (size_t) lines, (size_t) source_lines, (size_t) across, mode };
  return (size_t) (lines * across);
}

void rws_read_selection(rws_reader* r, uint8_t* data, const rws_selection* selection, unsigned width)
{
  size_t lines = selection->lines, source_lines = selection->source_lines, across = selection->across;
  SEXP numbers = PROTECT(Rf_allocVector(INTSXP, (R_xlen_t) lines));
  uint32_t* index = (uint32_t*) INTEGER(numbers);
  if ((selection->mode & ~BY_COLUMNS) == BITMAP) {
    size_t bytes = (source_lines + 7) / 8;
    SEXP mask = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) bytes));
    const uint8_t* bits = RAW(mask);
    rws_get_bytes(r, RAW(mask), bytes);
    size_t count = 0;
    for (size_t i = 0; i < bytes * 8; i++) {
      if (bits[i / 8] & (1u << (i % 8))) {
        if (i >= source_lines || count >= lines)
          rws_corrupt("invalid matrix selection bitmap");
        index[count++] = (uint32_t) i;
      }
    }
    if (count != lines)
      rws_corrupt("invalid matrix selection bitmap");
    UNPROTECT(1);
  } else {
    rws_get_bytes(r, index, lines * 4);
    for (size_t i = 0; i < lines; i++) {
      if (index[i] >= source_lines)
        rws_corrupt("invalid matrix selection index");
    }
  }

  const uint8_t* source = selection->source;
  if (selection->mode & BY_COLUMNS) {
    size_t bytes = across * width;
    for (size_t j = 0; j < lines; j++)
      memcpy(data + j * bytes, source + index[j] * bytes, bytes);
  } else {
    for (size_t j = 0; j < across; j++)
      rws_gather(data + j * lines * width, source + j * source_lines * width, index, lines, width);
  }
  UNPROTECT(1);

  r->unpolled += lines * across * width;
  rws_reader_poll(r);
}
