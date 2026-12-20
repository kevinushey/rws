/*
 * Columns of a table coded from counts that other columns give the
 * context for (#476). A unit that usually follows from the test, or a flag
 * that usually follows from the visit, is written today from its own
 * values, and costs about what it would cost with no test or visit
 * beside it. Here it is coded given them.
 *
 * The values of a vector are numbered in order of first use, so that one
 * not seen before is always the next number. The distinct values are
 * written as an ordinary payload, or as the strings of a dictionary, and
 * the numbers are range-coded, row by row, from counts the model keeps as
 * it goes, which the reader keeps the same way: nothing of the model is
 * written but its settings.
 *
 * The model is a PPM: up to RWS_CONTEXT_LEVELS contexts, each the one
 * before it with another key added, the most specific last. A key is an
 * earlier vector of as many rows, from the history below, or the number
 * of the row before. The most specific context that has counts codes the
 * number, or an escape to the next one down. Below them all are counts
 * with no context, which code a number or the escape to a new one. Each
 * context keeps its numbers in the order it first saw them, and codes
 * a number with its count times the weight, and an escape with one more
 * than the numbers it has seen, out of their sum. Then the counts of the
 * number go up by one, in every context that the row reached, or only in
 * those from where it was coded up.
 *
 * Everything is integer arithmetic. A context is found by a 64-bit hash
 * of what it is made of, and two contexts whose hashes are equal are one,
 * the same on both sides. A model has at most RWS_CONTEXT_MAX_CONTEXTS
 * contexts: past that, a row has none at a level whose context is new.
 *
 * The range coder is Subbotin's, without carries, over 64 bits.
 *
 * A column of whole numbers can be numbered by its steps instead, each
 * element less the one before, or by its differences from a key of the
 * derived history, each element less the key's (#486): the times of a
 * sorted event log, or the ends of spans of their starts. Integers are
 * taken modulo 2^32, so that any of them, NA too, comes back. Doubles are
 * taken only if each is a whole number of at most 2^52 in magnitude, and
 * not -0: two of those differ by a double, and add back to it, exactly.
 */

#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

#if defined(__GNUC__) || defined(__clang__)
# define ALWAYS_INLINE inline __attribute__((always_inline))
#else
# define ALWAYS_INLINE inline
#endif

/* ---- the history of keys ---- */

typedef struct context_key {
  uint32_t* ids;
  size_t rows;
  uint32_t* screened; /* writer: the ids at the rows of a screen, numbered by first use there, or NULL */
  uint32_t screened_ids; /* how many there are */
} context_key;

/* A context searched one entry at a time has at most this many numbers.
   One with more keeps a tree of its counts, so that neither side spends
   more than a logarithm of its numbers on a row. How a number is found
   is not part of the format: the counts are in the same order either way. */
#define SMALL 16

typedef struct context {
  uint32_t n;     /* the sum of its counts */
  uint32_t kinds; /* the numbers it has seen */
  uint32_t room;
  uint32_t at;    /* its first entry in 'entries' */
  uint32_t tree;  /* one more than where its tree starts in 'trees', or zero */
} context;

typedef struct entry {
  uint32_t symbol;
  uint32_t count;
} entry;

/* Open addressing on 64-bit keys. A slot is empty unless its stamp is
   the table's, so that emptying the table is a new stamp. */
typedef struct slot {
  uint64_t key;
  uint32_t value;
  uint32_t stamp;
} slot;

typedef struct table64 {
  slot* slots;
  size_t capacity; /* a power of two, or zero */
  unsigned shift; /* 64 less the bits of the capacity */
  size_t count;
  uint32_t stamp;
} table64;

/* Rows of a vector, with their numbers, renumbered by first use, and the
   ids of each key of as many rows at them. */
typedef struct sample {
  uint32_t* data; /* the rows, the numbers, then each key's ids */
  size_t room;
  size_t m;
  uint32_t alphabet;
} sample;

/* What a vector is numbered by. */
enum { VALUES, STEPS, DIFFERENCES };

typedef struct plan {
  unsigned levels;
  unsigned picks[RWS_CONTEXT_LEVELS]; /* zero for the row before, or a one-based key */
  unsigned model; /* the model byte, but for the transform */
  size_t rows;
  size_t distinct;
  size_t coded; /* bytes in 'out' */
  unsigned transform;
  unsigned key; /* of DIFFERENCES: the derived key, as a block names it */
} plan;

typedef struct tally {
  uint32_t count;
  uint32_t stamp;
} tally;

struct rws_contexts {
  context_key keys[RWS_CONTEXT_KEYS]; /* newest first */
  unsigned kept;
  size_t used; /* bytes of ids */

  /* the model, emptied for each vector */
  context* contexts;
  size_t n_contexts;
  size_t contexts_room;
  table64 lookup;  /* a context's hash to its index */
  table64 members; /* a large context's index and a number to where it has the number */
  entry* entries;
  size_t n_entries;
  size_t entries_room;
  uint32_t* trees;
  size_t n_trees;
  size_t trees_room;
  uint32_t* plain; /* counts with no context, for each number */
  size_t plain_room;
  uint32_t* plain_tree;
  size_t plain_tree_room;

  /* the coded bytes */
  uint8_t* out;
  size_t out_size;
  size_t out_room;

  /* writer only: the vector being tried, and what the trial chose */
  uint32_t* symbols; /* the numbers of the vector being coded or decoded */
  size_t symbols_room;
  uint8_t* values; /* reader only: the distinct values */
  size_t values_room;
  uint32_t* firsts; /* the row of each number's first use */
  size_t firsts_room;
  sample sample;
  sample screen;
  plan chosen;

  /* writer only: the steps or differences being tried, and what the
     trial of the values kept while they are */
  uint8_t* transformed;
  size_t transformed_room;
  uint8_t* kept_out;
  size_t kept_out_room;
  uint32_t* kept_firsts;
  size_t kept_firsts_room;

  /* a key's own dictionaries: the number of each row's id, then the
     writer's pair of it, and the writer's rows by id; the pairs, or the
     reader's dictionaries; ids numbered from a table of all of them, then
     where each id's rows or pairs start; the writer's pairs in order of
     their dictionaries, and its logarithms */
  uint32_t* rows;
  size_t rows_room;
  uint32_t* pairs;
  size_t pairs_room;
  uint32_t* direct;
  size_t direct_room;
  uint32_t* order;
  size_t order_room;
  double* log2s;
  /* writer: the rows of each id of a screen, and the count of each id
     and number of a screen that has few enough of both, with the stamp
     of its screen */
  uint32_t* id_rows;
  tally* tallies;
  uint32_t tally_stamp;
};

static void* grow(void* data, size_t* room, size_t needed, size_t size)
{
  if (needed <= *room)
    return data;

  size_t capacity = *room ? *room : 64;
  while (capacity < needed)
    capacity *= 2;
  void* grown = realloc(data, capacity * size);
  if (grown == NULL)
    Rf_error("rws: cannot allocate a context model");

  *room = capacity;
  return grown;
}

static void free_table(table64* t)
{
  free(t->slots);
}

void rws_free_contexts(rws_contexts* h)
{
  if (h == NULL)
    return;

  for (unsigned j = 0; j < h->kept; j++) {
    free(h->keys[j].ids);
    free(h->keys[j].screened);
  }
  free(h->contexts);
  free_table(&h->lookup);
  free_table(&h->members);
  free(h->entries);
  free(h->trees);
  free(h->plain);
  free(h->plain_tree);
  free(h->out);
  free(h->symbols);
  free(h->values);
  free(h->firsts);
  free(h->sample.data);
  free(h->screen.data);
  free(h->transformed);
  free(h->kept_out);
  free(h->kept_firsts);
  free(h->rows);
  free(h->pairs);
  free(h->direct);
  free(h->order);
  free(h->log2s);
  free(h->id_rows);
  free(h->tallies);
  free(h);
}

static rws_contexts* contexts_of(rws_histories* histories)
{
  if (histories->contexts == NULL) {
    histories->contexts = calloc(1, sizeof(rws_contexts));
    if (histories->contexts == NULL)
      Rf_error("rws: cannot allocate the history of context keys");
  }
  return histories->contexts;
}

/* Make the newest key, of 'rows' ids still to be filled in. */
static uint32_t* push_key(rws_histories* histories, size_t rows)
{
  rws_contexts* h = contexts_of(histories);
  size_t bytes = rows * sizeof(uint32_t);
  while (h->kept == RWS_CONTEXT_KEYS || (h->kept && h->used + bytes > RWS_CONTEXT_BUDGET)) {
    context_key* oldest = &h->keys[--h->kept];
    h->used -= oldest->rows * sizeof(uint32_t);
    free(oldest->ids);
    free(oldest->screened);
  }

  uint32_t* ids = malloc(bytes);
  if (ids == NULL)
    Rf_error("rws: cannot allocate a context key");

  memmove(h->keys + 1, h->keys, h->kept * sizeof(context_key));
  h->keys[0] = (context_key) { ids, rows, NULL, 0 };
  h->kept++;
  h->used += bytes;
  return ids;
}

static bool key_rows(size_t n)
{
  return n >= RWS_CONTEXT_MIN_ROWS && n <= RWS_CONTEXT_MAX_ROWS;
}

/*
 * Called with every logical, integer or double vector of key_rows() that
 * is written or read, however its elements are, before its attributes. An
 * id is the element itself, and for a double the two halves of its bits
 * one over the other: equal ids make one context, and a context need only
 * be the same on both sides.
 */
void rws_remember_context(rws_histories* histories, uint8_t kind, const void* data, size_t n)
{
  if (!histories->context_keys || !key_rows(n) || (kind != RWS_LGL && kind != RWS_INT && kind != RWS_REAL))
    return;

  uint32_t* ids = push_key(histories, n);
  if (kind != RWS_REAL) {
    memcpy(ids, data, n * sizeof(uint32_t));
    return;
  }

  const uint8_t* bytes = data;
  for (size_t i = 0; i < n; i++) {
    uint64_t bits;
    memcpy(&bits, bytes + 8 * i, 8);
    ids[i] = (uint32_t) bits ^ (uint32_t) (bits >> 32);
  }
}

/* The indices of an ordinary string dictionary, 'count' from 'start' of
   'n'. The first piece makes the key. */
void rws_remember_context_indices(rws_histories* histories, const void* indices, size_t n, size_t start, size_t count)
{
  if (!histories->context_keys || !key_rows(n))
    return;

  uint32_t* ids = start == 0 ? push_key(histories, n) : histories->contexts->keys[0].ids;
  memcpy(ids + start, indices, count * sizeof(uint32_t));
}

/* ---- tables ---- */

static uint64_t mix(uint64_t x)
{
  x ^= x >> 33;
  x *= UINT64_C(0xff51afd7ed558ccd);
  x ^= x >> 33;
  x *= UINT64_C(0xc4ceb9fe1a85ec53);
  x ^= x >> 33;
  return x;
}

static void empty_table(table64* t)
{
  t->count = 0;
  if (++t->stamp == 0) {
    for (size_t i = 0; i < t->capacity; i++)
      t->slots[i].stamp = 0;
    t->stamp = 1;
  }
}

static size_t probe(const table64* t, uint64_t key)
{
  size_t mask = t->capacity - 1;
  size_t i = (size_t) ((key * UINT64_C(0x9e3779b97f4a7c15)) >> t->shift);
  while (t->slots[i].stamp == t->stamp && t->slots[i].key != key)
    i = (i + 1) & mask;
  return i;
}

static void grow_table(table64* t)
{
  size_t capacity = t->capacity ? 2 * t->capacity : 1024;
  table64 grown = { 0 };
  grown.slots = calloc(capacity, sizeof(slot));
  if (grown.slots == NULL)
    Rf_error("rws: cannot allocate a context model");
  grown.capacity = capacity;
  grown.shift = 64;
  for (size_t c = capacity; c > 1; c >>= 1)
    grown.shift--;
  grown.stamp = 1;

  for (size_t i = 0; i < t->capacity; i++) {
    if (t->slots[i].stamp != t->stamp)
      continue;
    size_t j = probe(&grown, t->slots[i].key);
    grown.slots[j] = (slot) { t->slots[i].key, t->slots[i].value, 1 };
  }
  grown.count = t->count;

  free_table(t);
  *t = grown;
}

/* Where 'key' is, or NULL; with 'insert', where it goes if it is not. */
static uint32_t* find(table64* t, uint64_t key, bool insert, bool* inserted)
{
  if (insert && (t->count + 1) * 2 > t->capacity)
    grow_table(t);
  if (t->capacity == 0)
    return NULL;

  slot* at = &t->slots[probe(t, key)];
  if (at->stamp == t->stamp)
    return &at->value;
  if (!insert)
    return NULL;

  *at = (slot) { key, 0, t->stamp };
  t->count++;
  *inserted = true;
  return &at->value;
}

/* ---- trees of counts ---- */

static void tree_add(uint32_t* tree, uint32_t size, uint32_t at)
{
  for (uint32_t i = at + 1; i <= size; i += i & (0 - i))
    tree[i]++;
}

static uint64_t tree_before(const uint32_t* tree, uint32_t at)
{
  uint64_t sum = 0;
  for (uint32_t i = at; i > 0; i -= i & (0 - i))
    sum += tree[i];
  return sum;
}

/* The highest power of two no greater than 'size', or 0 for 0. */
static uint32_t highest_power(uint32_t size)
{
  if (size == 0)
    return 0;
#if defined(__GNUC__) || defined(__clang__)
  return UINT32_C(1) << (31 - __builtin_clz(size));
#else
  uint32_t power = 1;
  while (power <= size / 2)
    power *= 2;
  return power;
#endif
}

/* The entry whose counts cover 'q', and in '*before' what comes before it. */
static uint32_t tree_find(const uint32_t* tree, uint32_t size, uint64_t q, uint64_t* before)
{
  uint32_t at = 0;
  uint64_t sum = 0;
  for (uint32_t step = highest_power(size); step > 0; step >>= 1) {
    if (at + step <= size && sum + tree[at + step] <= q) {
      at += step;
      sum += tree[at];
    }
  }
  *before = sum;
  return at;
}

/* ---- the model ---- */

static void empty_model(rws_contexts* h, uint32_t alphabet)
{
  h->n_contexts = 0;
  h->n_entries = 0;
  h->n_trees = 0;
  empty_table(&h->lookup);
  empty_table(&h->members);

  h->plain = grow(h->plain, &h->plain_room, (size_t) alphabet + 1, sizeof(uint32_t));
  h->plain_tree = grow(h->plain_tree, &h->plain_tree_room, (size_t) alphabet + 1, sizeof(uint32_t));
  memset(h->plain, 0, ((size_t) alphabet + 1) * sizeof(uint32_t));
  memset(h->plain_tree, 0, ((size_t) alphabet + 1) * sizeof(uint32_t));
}

/* context_for() of a key the model has no context for yet. */
static RWS_NOINLINE uint32_t new_context(rws_contexts* h, uint64_t key)
{
  if (h->n_contexts == RWS_CONTEXT_MAX_CONTEXTS)
    return UINT32_MAX;

  bool inserted = false;
  uint32_t* at = find(&h->lookup, key, true, &inserted);
  if (inserted) {
    h->contexts = grow(h->contexts, &h->contexts_room, h->n_contexts + 1, sizeof(context));
    *at = (uint32_t) h->n_contexts;
    h->contexts[h->n_contexts++] = (context) { 0 };
  }
  return *at;
}

/* The index of the context a key names, made if it is new, or UINT32_MAX
   if there is no room for another. */
static ALWAYS_INLINE uint32_t context_for(rws_contexts* h, uint64_t key)
{
  const table64* t = &h->lookup;
  if (t->capacity) {
    const slot* at = &t->slots[probe(t, key)];
    if (at->stamp == t->stamp)
      return at->value;
  }
  return new_context(h, key);
}

static uint64_t member_key(const rws_contexts* h, const context* c, uint32_t symbol)
{
  return (uint64_t) (c - h->contexts) << 32 | symbol;
}

/* Where 'c' has 'symbol', or c->kinds if it has not seen it. */
static uint32_t position(rws_contexts* h, const context* c, uint32_t symbol)
{
  const entry* e = h->entries + c->at;
  if (c->kinds <= SMALL) {
    uint32_t j = 0;
    while (j < c->kinds && e[j].symbol != symbol)
      j++;
    return j;
  }

  uint32_t* at = find(&h->members, member_key(h, c, symbol), false, NULL);
  return at ? *at : c->kinds;
}

/* What the counts before entry 'j' of 'c' add up to. */
static uint64_t before(const rws_contexts* h, const context* c, uint32_t j)
{
  if (c->tree)
    return tree_before(h->trees + c->tree - 1, j);

  const entry* e = h->entries + c->at;
  uint64_t sum = 0;
  for (uint32_t i = 0; i < j; i++)
    sum += e[i].count;
  return sum;
}

/* The entry of 'c' whose counts cover 'q', which is below c->n, and in
   '*start' the sum of those before it. */
static uint32_t covering(const rws_contexts* h, const context* c, uint64_t q, uint64_t* start)
{
  uint64_t sum = 0;
  uint32_t j = 0;
  if (c->tree) {
    /* tree_find() for a room that is a power of two: the last node, all
       the counts, is past 'q', so the search starts below it */
    const uint32_t* tree = h->trees + c->tree - 1;
    for (uint32_t step = c->room / 2; step > 0; step >>= 1) {
      if (sum + tree[j + step] <= q) {
        j += step;
        sum += tree[j];
      }
    }
    *start = sum;
    return j;
  }

  const entry* e = h->entries + c->at;
  while (j + 1 < c->kinds && sum + e[j].count <= q)
    sum += e[j++].count;
  *start = sum;
  return j;
}

/* Give 'c' room for another entry. Past SMALL, with 'members', it finds
   its numbers by h->members, and with 'trees', sums its counts with a tree. */
static RWS_NOINLINE void make_room(rws_contexts* h, context* c, bool members, bool trees)
{
  if (c->kinds < c->room)
    return;

  uint32_t room = c->room ? 2 * c->room : 2;
  h->entries = grow(h->entries, &h->entries_room, h->n_entries + room, sizeof(entry));
  memcpy(h->entries + h->n_entries, h->entries + c->at, c->kinds * sizeof(entry));
  c->at = (uint32_t) h->n_entries;
  c->room = room;
  h->n_entries += room;
  if (room <= SMALL)
    return;

  const entry* e = h->entries + c->at;
  if (members && room / 2 <= SMALL) {
    for (uint32_t j = 0; j < c->kinds; j++) {
      bool inserted;
      *find(&h->members, member_key(h, c, e[j].symbol), true, &inserted) = j;
    }
  }
  if (!trees)
    return;

  /* a tree over the new room, and the entries it now covers */
  h->trees = grow(h->trees, &h->trees_room, h->n_trees + room + 1, sizeof(uint32_t));
  uint32_t* tree = h->trees + h->n_trees;
  c->tree = (uint32_t) h->n_trees + 1;
  h->n_trees += room + 1;
  tree[0] = 0;
  for (uint32_t i = 1; i <= room; i++)
    tree[i] = i <= c->kinds ? e[i - 1].count : 0;
  for (uint32_t i = 1; i <= room; i++) {
    uint32_t parent = i + (i & (0 - i));
    if (parent <= room)
      tree[parent] += tree[i];
  }
}

/* One more of entry 'j' of 'c', which is c->kinds for a number it has not seen. */
static ALWAYS_INLINE void count(rws_contexts* h, context* c, uint32_t j, uint32_t symbol, bool members, bool trees)
{
  if (j == c->kinds) {
    make_room(h, c, members, trees);
    h->entries[c->at + j] = (entry) { symbol, 0 };
    c->kinds++;
    if (members && c->room > SMALL) {
      bool inserted;
      *find(&h->members, member_key(h, c, symbol), true, &inserted) = j;
    }
  }

  h->entries[c->at + j].count++;
  c->n++;
  if (c->tree)
    tree_add(h->trees + c->tree - 1, c->room, j);
}

/* ---- the range coder ---- */


#define TOP (UINT64_C(1) << 56)
#define BOTTOM (UINT64_C(1) << 48)

enum { COUNT, ENCODE, DECODE };

typedef struct coder {
  int mode;
  uint64_t low;
  uint64_t range;
  uint64_t code;
  const uint8_t* in;
  size_t in_size;
  size_t at;

  /* COUNT: the products of the sizes and of the totals, each scaled
     down by a power of two, and 'scale', the bits that scaling took out
     of the second less those it took out of the first. Past 'limit'
     bits, counting stops. */
  double sizes;
  double totals;
  int64_t scale;
  double limit;
} coder;

static coder counter(double limit)
{
  coder c = { COUNT, 0, ~UINT64_C(0), 0, NULL, 0, 0, 1, 1, 0, limit };
  return c;
}

static coder encoder(void)
{
  coder c = { ENCODE, 0, ~UINT64_C(0), 0, NULL, 0, 0, 1, 1, 0, INFINITY };
  return c;
}

static double counted_bits(const coder* c)
{
  return (double) c->scale + log2(c->totals / c->sizes);
}

static void put(rws_contexts* h, uint8_t byte)
{
  if (h->out_size == h->out_room)
    h->out = grow(h->out, &h->out_room, h->out_size + 1, 1);
  h->out[h->out_size++] = byte;
}

/* A stream that ends early reads as zeros, and fails the reader's check
   that it was all read, and no more. */
static uint8_t take(coder* c)
{
  uint8_t byte = c->at < c->in_size ? c->in[c->at] : 0;
  c->at++;
  return byte;
}

static ALWAYS_INLINE void settle(rws_contexts* h, coder* c, int mode)
{
  while ((c->low ^ (c->low + c->range)) < TOP ||
         (c->range < BOTTOM && ((c->range = (0 - c->low) & (BOTTOM - 1)), true))) {
    if (mode == ENCODE)
      put(h, (uint8_t) (c->low >> 56));
    else
      c->code = (c->code << 8) | take(c);
    c->low <<= 8;
    c->range <<= 8;
  }
}

/* Narrow to [start, start + size) of a total whose share of the range
   is 'unit'. */
static ALWAYS_INLINE void narrow_by(rws_contexts* h, coder* c, int mode, uint64_t start, uint64_t size, uint64_t unit)
{
  c->low += start * unit;
  c->range = size * unit;
  settle(h, c, mode);
}

/* Narrow to [start, start + size) of 'total'. */
static ALWAYS_INLINE void narrow(rws_contexts* h, coder* c, int mode, uint64_t start, uint64_t size, uint64_t total)
{
  if (mode == COUNT) {
    /* each factor is below 2^32, so neither product passes 2^544 */
    c->sizes *= (double) size;
    c->totals *= (double) total;
    if (c->sizes > 0x1p512) {
      c->sizes *= 0x1p-512;
      c->scale -= 512;
    }
    if (c->totals > 0x1p512) {
      c->totals *= 0x1p-512;
      c->scale += 512;
    }
    return;
  }

  narrow_by(h, c, mode, start, size, c->range / total);
}

/* Where the decoder is in a total whose share of the range is 'unit'. */
static ALWAYS_INLINE uint64_t target(const coder* c, uint64_t total, uint64_t unit)
{
  uint64_t t = (c->code - c->low) / unit;
  return t < total ? t : total - 1;
}

/* ---- coding a vector ---- */

typedef struct coding {
  const uint32_t* ids[RWS_CONTEXT_LEVELS]; /* NULL for the row before */
  unsigned levels;
  unsigned weight;
  bool all_levels;
  uint32_t alphabet;
} coding;

#define MODEL_WEIGHT 0x03
#define MODEL_ALL_LEVELS 0x04
#define MODEL_TRANSFORM 0x18 /* VALUES, STEPS or DIFFERENCES */
#define TRANSFORM_SHIFT 3

static coding coding_of(const plan* p, unsigned model)
{
  coding k = { { NULL }, p->levels, 1u << (model & MODEL_WEIGHT), (model & MODEL_ALL_LEVELS) != 0,
               (uint32_t) p->distinct };
  return k;
}

/* The hash below every level, and that of a context made from the one
   below it and 'part'. */
#define ROOT_HASH UINT64_C(0x243f6a8885a308d3)

static ALWAYS_INLINE uint64_t extend(uint64_t hash, uint64_t part)
{
  return mix(hash + part * UINT64_C(0x9e3779b97f4a7c15));
}

/* Rows whose contexts run() finds before it codes them. */
#define AHEAD_ROWS 256

/* The contexts of the levels below 'fixed', which have keys, of up to
   AHEAD_ROWS rows from 'first', into 'ahead', and the hash of each row's
   last of them into 'hashes'. No lookup waits for a number, so they
   overlap. */
static ALWAYS_INLINE void find_ahead(rws_contexts* h, const coding* k, size_t first, size_t n, unsigned fixed,
                                     uint32_t (*ahead)[RWS_CONTEXT_LEVELS], uint64_t* hashes)
{
  size_t rows = n - first < AHEAD_ROWS ? n - first : AHEAD_ROWS;
  for (size_t r = 0; r < rows; r++) {
    uint64_t hash = ROOT_HASH;
    for (unsigned j = 0; j < fixed; j++) {
      hash = extend(hash, UINT64_C(1) << 32 | k->ids[j][first + r]);
      ahead[r][j] = context_for(h, hash);
    }
    hashes[r] = hash;
  }
}

/*
 * Count the bits of, code or decode the 'n' numbers in 'symbols'. Each is
 * below k->alphabet, and in order of first use. Returns what COUNT counts,
 * or INFINITY if that passes c->limit. 'mode' is c->mode, and 'levels'
 * k->levels, as constants for each caller of run() below.
 */
static ALWAYS_INLINE double run_levels(rws_contexts* h, const coding* k, uint32_t* symbols, size_t n, coder* c,
                                       int mode, unsigned levels)
{
  /* Only the decoder sums counts by position, and only the encoder and
     the updates of levels that did not code a number find it by value. */
  bool trees = mode != COUNT;
  bool members = mode != DECODE || k->all_levels;
  empty_model(h, k->alphabet);
  uint64_t weight = k->weight;
  unsigned shift = weight == 1 ? 0 : weight == 2 ? 1 : 2;
  uint64_t plain_n = 0;
  uint32_t plain_kinds = 0;
  uint32_t previous = 0; /* one more than the number of the row before */

  /* The contexts of the levels before the first with the row before are
     found AHEAD_ROWS rows at a time, before those of the levels from it,
     out of the order of the rows. That changes which contexts the model
     makes only once it has made as many as it can, which takes more than
     RWS_CONTEXT_MAX_CONTEXTS rows times levels. */
  unsigned fixed = 0;
  while (fixed < levels && k->ids[fixed] != NULL)
    fixed++;
  if (fixed < levels && (uint64_t) n * levels > RWS_CONTEXT_MAX_CONTEXTS)
    fixed = 0;
  uint32_t ahead[AHEAD_ROWS][RWS_CONTEXT_LEVELS];
  uint64_t hashes[AHEAD_ROWS];

  for (size_t i = 0; i < n; i++) {
    size_t r = i % AHEAD_ROWS;
    if (r == 0)
      find_ahead(h, k, i, n, fixed, ahead, hashes);

    /* as indices first: making a context can move the others */
    uint32_t* index = ahead[r];
    uint64_t hash = hashes[r];
    for (unsigned j = fixed; j < levels; j++) {
      uint64_t part = k->ids[j] ? (UINT64_C(1) << 32 | k->ids[j][i]) : previous;
      hash = extend(hash, part);
      index[j] = context_for(h, hash);
    }
    context* chain[RWS_CONTEXT_LEVELS];
    for (unsigned j = 0; j < levels; j++)
      chain[j] = index[j] == UINT32_MAX ? NULL : &h->contexts[index[j]];

    /* where each context from the one that coded the number up has it */
    uint32_t found[RWS_CONTEXT_LEVELS];

    /* the level that coded the number, zero for the counts with no
       context, and -1 for a new number */
    int level = -2;
    uint32_t symbol = mode == DECODE ? 0 : symbols[i];
    for (int j = (int) levels - 1; j >= 0 && level == -2; j--) {
      context* x = chain[j];
      if (x == NULL)
        continue;
      found[j] = x->kinds;
      if (x->n == 0)
        continue;

      uint64_t escape = (uint64_t) x->kinds + 1;
      uint64_t counted = weight * x->n;
      uint64_t total = counted + escape;
      uint32_t at;
      if (mode == DECODE) {
        uint64_t unit = c->range / total;
        uint64_t t = target(c, total, unit);
        if (t >= counted) {
          narrow_by(h, c, mode, counted, escape, unit);
          continue;
        }
        uint64_t start;
        at = covering(h, x, t >> shift, &start);
        symbol = h->entries[x->at + at].symbol;
        narrow_by(h, c, mode, weight * start, weight * h->entries[x->at + at].count, unit);
      } else {
        at = position(h, x, symbol);
        if (at == x->kinds) {
          narrow(h, c, mode, counted, escape, total);
          continue;
        }
        uint64_t start = mode == COUNT ? 0 : before(h, x, at);
        narrow(h, c, mode, weight * start, weight * h->entries[x->at + at].count, total);
      }
      found[j] = at;
      level = j + 1;
    }

    if (level == -2 && plain_n == 0) {
      level = -1;
    } else if (level == -2) {
      uint64_t escape = plain_kinds < k->alphabet ? (uint64_t) plain_kinds + 1 : 0;
      uint64_t counted = weight * plain_n;
      uint64_t total = counted + escape;
      if (mode == DECODE) {
        uint64_t unit = c->range / total;
        uint64_t t = target(c, total, unit);
        if (t >= counted) {
          narrow_by(h, c, mode, counted, escape, unit);
          level = -1;
        } else {
          uint64_t start;
          symbol = tree_find(h->plain_tree, k->alphabet, t >> shift, &start);
          narrow_by(h, c, mode, weight * start, weight * h->plain[symbol], unit);
          level = 0;
        }
      } else if (h->plain[symbol] == 0) {
        narrow(h, c, mode, counted, escape, total);
        level = -1;
      } else {
        uint64_t start = mode == COUNT ? 0 : tree_before(h->plain_tree, symbol);
        narrow(h, c, mode, weight * start, weight * h->plain[symbol], total);
        level = 0;
      }
    }
    if (level == -1) {
      if (mode != DECODE && symbol != plain_kinds)
        Rf_error("rws: internal error: context symbols are not in order of first use");
      symbol = plain_kinds;
    }

    /* Levels below the one that coded the number have not looked for it. */
    int lowest = k->all_levels ? -1 : level;
    for (int j = (int) levels - 1; j >= 0 && j + 1 >= lowest; j--) {
      context* x = chain[j];
      if (x == NULL)
        continue;
      uint32_t at = j + 1 < level ? position(h, x, symbol) : found[j];
      count(h, x, at, symbol, members, trees);
    }
    if (lowest <= 0) {
      if (h->plain[symbol] == 0)
        plain_kinds++;
      h->plain[symbol]++;
      plain_n++;
      if (trees)
        tree_add(h->plain_tree, k->alphabet, symbol);
    }

    if (mode == DECODE)
      symbols[i] = symbol;
    previous = symbol + 1;
    if (mode == COUNT && (i & 1023) == 1023 && counted_bits(c) > c->limit)
      return INFINITY;
  }
  if (mode != COUNT)
    return 0;

  double bits = counted_bits(c);
  return bits > c->limit ? INFINITY : bits;
}

/* run_levels() with the levels of most columns as a constant, so that its
   loops over levels unroll. */
static ALWAYS_INLINE double run(rws_contexts* h, const coding* k, uint32_t* symbols, size_t n, coder* c, int mode)
{
  switch (k->levels) {
  case 0:
    return run_levels(h, k, symbols, n, c, mode, 0);
  case 1:
    return run_levels(h, k, symbols, n, c, mode, 1);
  case 2:
    return run_levels(h, k, symbols, n, c, mode, 2);
  default:
    return run_levels(h, k, symbols, n, c, mode, k->levels);
  }
}

static RWS_NOINLINE double count_bits(rws_contexts* h, const coding* k, uint32_t* symbols, size_t n, double limit)
{
  coder c = counter(limit);
  return run(h, k, symbols, n, &c, COUNT);
}

/* The bytes go to h->out. */
static void encode(rws_contexts* h, const coding* k, uint32_t* symbols, size_t n)
{
  coder c = encoder();
  h->out_size = 0;
  run(h, k, symbols, n, &c, ENCODE);
  for (int i = 0; i < 8; i++) {
    put(h, (uint8_t) (c.low >> 56));
    c.low <<= 8;
  }
}

/* ---- the writer's trial ---- */

/* Rows looked at in choosing the contexts, in runs of consecutive rows
   spread over the vector, so that the row before is usually the one
   before it. Fewer rows choose worse contexts: with 8,192, the flights
   workspace came out 3.8% larger. */
#define SAMPLE_ROWS 16384
#define SAMPLE_RUNS 8

/* After the first level, only this many of the keys that did best alone
   are tried. Which they are is found on fewer rows. */
#define PRUNED 6
#define SCREEN_ROWS 2048

/* A level is added only if it takes this much off the bits of the sample. */
#define GAIN 0.995

/* Numbering a logical, integer or double column stops past this share of
   its rows, which is then left as it is. The indices of a dictionary are
   numbered already, within the dictionary's own limits. */
#define DISTINCT_SHARE 4

/* The coded layout is kept only if it saves this share of the blocks it
   replaces, and a byte for this many rows, which take 15 to 50 ns each to
   decode where the blocks take a few. A byte for 64 rows gave up 0.1% to
   1.3% of what the tables of #476 saved, and 9% of an event log's, for up
   to half of the time their loads gained. */
#define MARGIN 16
#define ROW_MARGIN 64

/* 4-byte values that span no more than this past twice the rows are
   numbered from a table of their span, others from a hash. Which one is
   not part of the format. */
#define DIRECT_SPAN 65536

/* The span of the 'n' values of 'x' as signed integers, all but INT_MIN,
   which NA is, with the least of them in '*least'; or zero if it is too
   wide for a table. */
static size_t span_of(const uint32_t* x, size_t n, int32_t* least)
{
  int32_t lo = INT32_MAX, hi = INT32_MIN;
  for (size_t i = 0; i < n; i++) {
    int32_t v = (int32_t) x[i];
    lo = v != INT32_MIN && v < lo ? v : lo;
    hi = v > hi ? v : hi;
  }
  *least = lo;
  if (hi == INT32_MIN)
    return 1;

  uint64_t span = (uint64_t) ((int64_t) hi - lo) + 1;
  return span <= 2 * (uint64_t) n + DIRECT_SPAN ? (size_t) span : 0;
}

/* A table of one more than the number of each value of a span, or zero,
   with INT_MIN last. */
static uint32_t* span_table(rws_contexts* h, size_t span)
{
  h->direct = grow(h->direct, &h->direct_room, span + 1, sizeof(uint32_t));
  memset(h->direct, 0, (span + 1) * sizeof(uint32_t));
  return h->direct;
}

static ALWAYS_INLINE uint32_t* spanned(uint32_t* table, int32_t least, size_t span, uint32_t x)
{
  int32_t v = (int32_t) x;
  return &table[v == INT32_MIN ? span : (size_t) ((int64_t) v - least)];
}

/* number_values() of 4-byte values from a table of their span, or
   SIZE_MAX if it is too wide. */
static size_t number_spanned(rws_contexts* h, const uint32_t* x, size_t n, size_t limit)
{
  int32_t least;
  size_t span = span_of(x, n, &least);
  if (span == 0)
    return SIZE_MAX;

  uint32_t* table = span_table(h, span);
  size_t distinct = 0;
  for (size_t i = 0; i < n; i++) {
    uint32_t* number = spanned(table, least, span, x[i]);
    if (*number == 0) {
      if (distinct == limit)
        return 0;
      h->firsts[distinct] = (uint32_t) i;
      *number = (uint32_t) ++distinct;
    }
    h->symbols[i] = *number - 1;
  }
  return distinct;
}

/*
 * Number the 'n' elements of 'width' bytes by first use, into h->symbols,
 * with the row of each number's first use in h->firsts. Doubles are told
 * apart by their bits, so that -0 and each NaN keep their own number.
 * Returns how many there are, or zero past 'limit'.
 */
static size_t number_values(rws_contexts* h, const uint8_t* data, size_t n, unsigned width, size_t limit)
{
  h->symbols = grow(h->symbols, &h->symbols_room, n, sizeof(uint32_t));
  h->firsts = grow(h->firsts, &h->firsts_room, n, sizeof(uint32_t));
  if (width == 4) {
    size_t distinct = number_spanned(h, (const uint32_t*) data, n, limit);
    if (distinct != SIZE_MAX)
      return distinct;
  }

  table64* seen = &h->lookup;
  empty_table(seen);
  size_t distinct = 0;
  for (size_t i = 0; i < n; i++) {
    uint64_t bits = 0;
    memcpy(&bits, data + i * width, width);
    bool inserted = false;
    uint32_t* number = find(seen, bits, true, &inserted);
    if (inserted) {
      if (distinct == limit)
        return 0;
      h->firsts[distinct] = (uint32_t) i;
      *number = (uint32_t) distinct++;
    }
    h->symbols[i] = *number;
  }
  return distinct;
}

/* 'm' of 'n' rows, at most 'n', in SAMPLE_RUNS runs spread over them. */
static void sample_rows(uint32_t* rows, size_t n, size_t m)
{
  size_t run = m / SAMPLE_RUNS;
  for (size_t r = 0, i = 0; r < SAMPLE_RUNS; r++) {
    size_t length = r + 1 < SAMPLE_RUNS ? run : m - i;
    size_t start = m == n ? i : (n - length) * r / (SAMPLE_RUNS - 1);
    for (size_t j = 0; j < length; j++)
      rows[i++] = (uint32_t) (start + j);
  }
}

/* Take 'm' rows of the 'n' of h->symbols into 's', in SAMPLE_RUNS runs,
   with the ids of each of 'keys' at them. */
static void take_sample(rws_contexts* h, sample* s, size_t n, size_t m, size_t distinct, const unsigned* keys,
                        unsigned n_keys)
{
  if (m > n)
    m = n;
  s->data = grow(s->data, &s->room, (2 + (size_t) n_keys) * m + distinct, sizeof(uint32_t));
  s->m = m;
  uint32_t* rows = s->data;
  uint32_t* symbols = rows + m;
  uint32_t* renumber = s->data + (2 + (size_t) n_keys) * m;
  sample_rows(rows, n, m);

  memset(renumber, 0xff, distinct * sizeof(uint32_t));
  uint32_t next = 0;
  for (size_t i = 0; i < m; i++) {
    uint32_t number = h->symbols[rows[i]];
    if (renumber[number] == UINT32_MAX)
      renumber[number] = next++;
    symbols[i] = renumber[number];
  }
  s->alphabet = next;

  for (unsigned j = 0; j < n_keys; j++) {
    const uint32_t* ids = h->keys[keys[j] - 1].ids;
    uint32_t* out = symbols + (1 + (size_t) j) * m;
    for (size_t i = 0; i < m; i++)
      out[i] = ids[rows[i]];
  }
}

/* The bits of the sample with 'levels' of 'picks' and 'model'. Key k of
   'picks' is keys[j] for the j that has its ids in the sample. */
static double sample_bits(rws_contexts* h, const sample* s, const unsigned* picks, unsigned levels, unsigned model,
                          const unsigned* keys, unsigned n_keys, double limit)
{
  uint32_t* symbols = s->data + s->m;
  coding k = { { NULL }, levels, 1u << (model & MODEL_WEIGHT), (model & MODEL_ALL_LEVELS) != 0, s->alphabet };
  for (unsigned j = 0; j < levels; j++) {
    if (picks[j] == 0)
      continue;
    unsigned slot = 0;
    while (slot < n_keys && keys[slot] != picks[j])
      slot++;
    k.ids[j] = symbols + (1 + (size_t) slot) * s->m;
  }
  return count_bits(h, &k, symbols, s->m, limit);
}

/* Score each of 'pool' as the next context after p->picks, keeping the
   bits in 'bits'. Returns the winner. A trial stops once it cannot win
   under 'ceiling', or with 'ranked', cannot be among the best PRUNED. */
static unsigned score(rws_contexts* h, const sample* s, plan* p, const unsigned* pool, unsigned n_pool, double* bits,
                      bool ranked, double ceiling, unsigned model, const unsigned* keys, unsigned n_keys)
{
  double smallest[PRUNED];
  for (unsigned j = 0; j < PRUNED; j++)
    smallest[j] = INFINITY;

  unsigned winner = 0;
  for (unsigned j = 0; j < n_pool; j++) {
    double limit = ranked ? smallest[PRUNED - 1] : j == 0 ? ceiling : fmin(bits[winner], ceiling);
    p->picks[p->levels] = pool[j];
    bits[j] = sample_bits(h, s, p->picks, p->levels + 1, model, keys, n_keys, limit);
    if (bits[j] < bits[winner])
      winner = j;
    for (unsigned at = PRUNED; at > 0 && bits[j] < smallest[at - 1]; at--) {
      if (at < PRUNED)
        smallest[at] = smallest[at - 1];
      smallest[at - 1] = bits[j];
    }
  }
  return winner;
}

/* Keep the best PRUNED of 'pool' by 'bits', best first. */
static unsigned prune(unsigned* pool, unsigned n_pool, const double* bits)
{
  if (n_pool <= PRUNED)
    return n_pool;

  bool taken[RWS_CONTEXT_KEYS + 1] = { false };
  unsigned order[PRUNED];
  for (unsigned kept = 0; kept < PRUNED; kept++) {
    unsigned b = n_pool;
    for (unsigned j = 0; j < n_pool; j++) {
      if (!taken[j] && (b == n_pool || bits[j] < bits[b]))
        b = j;
    }
    taken[b] = true;
    order[kept] = pool[b];
  }
  memcpy(pool, order, sizeof(order));
  return PRUNED;
}

/*
 * Choose the contexts and the model on a sample, greedily: the key, or the
 * row before, that takes most off the bits of the sample, then the next,
 * up to RWS_CONTEXT_LEVELS. Returns the bits of the sample with them.
 */
static double choose(rws_contexts* h, plan* p, size_t n, size_t* sampled)
{
  unsigned keys[RWS_CONTEXT_KEYS];
  unsigned n_keys = 0;
  for (unsigned j = 0; j < h->kept; j++) {
    if (h->keys[j].rows == n)
      keys[n_keys++] = j + 1;
  }

  const sample* s = &h->sample;
  take_sample(h, &h->sample, n, SAMPLE_ROWS, p->distinct, keys, n_keys);
  *sampled = s->m;

  unsigned model = 1; /* a weight of two, updating from where a number is coded up */
  unsigned pool[RWS_CONTEXT_KEYS + 1];
  double bits[RWS_CONTEXT_KEYS + 1];
  unsigned n_pool = 0;
  pool[n_pool++] = 0;
  for (unsigned j = 0; j < n_keys; j++)
    pool[n_pool++] = keys[j];
  p->levels = 0;

  /* the first level on fewer rows, for the best few to go on with */
  if (n_pool > PRUNED && SCREEN_ROWS < s->m) {
    take_sample(h, &h->screen, n, SCREEN_ROWS, p->distinct, keys, n_keys);
    score(h, &h->screen, p, pool, n_pool, bits, true, INFINITY, model, keys, n_keys);
    n_pool = prune(pool, n_pool, bits);
  }

  double best = sample_bits(h, s, NULL, 0, model, keys, n_keys, INFINITY);
  while (p->levels < RWS_CONTEXT_LEVELS && n_pool > 0) {
    bool ranked = p->levels == 0 && n_pool > PRUNED;
    unsigned winner = score(h, s, p, pool, n_pool, bits, ranked, best * GAIN, model, keys, n_keys);
    double b = bits[winner];
    if (ranked) {
      n_pool = prune(pool, n_pool, bits);
      winner = 0;
    }

    if (!(b < best * GAIN))
      break;
    best = b;
    p->picks[p->levels++] = pool[winner];
    pool[winner] = pool[--n_pool];
  }

  /* the model's settings */
  p->model = model;
  static const unsigned settings[] = { 0, 2, 1 | MODEL_ALL_LEVELS };
  for (unsigned trial = 0; trial < sizeof(settings) / sizeof(settings[0]); trial++) {
    double b = sample_bits(h, s, p->picks, p->levels, settings[trial], keys, n_keys, best);
    if (b < best) {
      best = b;
      p->model = settings[trial];
    }
  }
  return best;
}

static size_t varint_size(uint64_t value)
{
  size_t size = 1;
  while (value >= 0x80) {
    value >>= 7;
    size++;
  }
  return size;
}

static size_t header_size(const plan* p)
{
  size_t size = varint_size(RWS_CONTEXT_MARKER) + varint_size(p->rows) + varint_size(p->distinct) + 2 +
                varint_size(p->coded);
  for (unsigned j = 0; j < p->levels; j++)
    size += varint_size(p->picks[j]);
  if (p->transform == DIFFERENCES)
    size += varint_size(p->key);
  return size;
}

/* A model of a long vector with many contexts can take hundreds of MiB.
   What one took is kept for the next only up to this. */
#define KEPT_MODEL (16u << 20)

static void release_model(rws_contexts* h)
{
  size_t bytes = h->contexts_room * sizeof(context) + h->entries_room * sizeof(entry) +
                 h->trees_room * sizeof(uint32_t) + (h->lookup.capacity + h->members.capacity) * sizeof(slot) +
                 (h->rows_room + h->pairs_room + h->direct_room + h->order_room) * sizeof(uint32_t);
  if (bytes <= KEPT_MODEL)
    return;

  free(h->contexts);
  free(h->entries);
  free(h->trees);
  free_table(&h->lookup);
  free_table(&h->members);
  free(h->rows);
  free(h->pairs);
  free(h->direct);
  free(h->order);
  h->contexts = NULL;
  h->entries = NULL;
  h->trees = NULL;
  h->rows = h->pairs = h->direct = h->order = NULL;
  h->contexts_room = h->entries_room = h->trees_room = 0;
  h->rows_room = h->pairs_room = h->direct_room = h->order_room = 0;
  h->lookup = (table64) { 0 };
  h->members = (table64) { 0 };
}

/* Keep the coded bytes while another plan is tried, or take them back. */
static void swap_coded(rws_contexts* h)
{
  uint8_t* out = h->out;
  size_t out_room = h->out_room;
  h->out = h->kept_out;
  h->out_room = h->kept_out_room;
  h->kept_out = out;
  h->kept_out_room = out_room;
}

/* What the header and coded numbers of 'p' take, or SIZE_MAX if the
   column expands too much for the reader. */
static size_t code_plan(rws_writer* w, plan* p, size_t n, unsigned width)
{
  rws_contexts* h = w->histories.contexts;
  coding k = coding_of(p, p->model);
  for (unsigned j = 0; j < p->levels; j++)
    k.ids[j] = p->picks[j] ? h->keys[p->picks[j] - 1].ids : NULL;
  encode(h, &k, h->symbols, n);
  p->coded = h->out_size;

  /* A reader refuses a layout that expands more than any other may, which
     a column the model all but knows does past about a million rows. It
     also refuses a vector of more bytes than its stream expands to, which
     the coded bytes of doubles alone may not be, nor their blocks: the
     coder writes zeros for a long run of a number that starts its counts,
     and zstd takes most of them out. 'width' is the vector's, or four for
     the indices of a dictionary. */
  uint64_t expanded = (uint64_t) n * width;
  if (expanded > (uint64_t) p->coded * RWS_MAX_EXPANSION)
    return SIZE_MAX;
  size_t least = (size_t) (expanded / RWS_MAX_EXPANSION);
  if (expanded > (uint64_t) rws_binary_cost(w, h->out, p->coded, least) * RWS_MAX_EXPANSION)
    return SIZE_MAX;
  return header_size(p) + p->coded;
}

/*
 * Choose contexts for the numbers in h->symbols, of h->chosen, and code
 * them into h->out, if the sample says they can come under 'budget'
 * bytes. Returns what the header and the coded numbers take, or SIZE_MAX.
 */
static size_t code_under(rws_writer* w, size_t n, size_t budget, unsigned width)
{
  rws_contexts* h = w->histories.contexts;
  plan* p = &h->chosen;
  size_t sampled;
  double bits = choose(h, p, n, &sampled);
  /* With thousands of groups the sample pays for learning each one
     over far fewer rows than the column does. Screen against the blocks
     before group lookup (#494), sparse blocks (#503, #501) and runs
     (#505). The final comparison has to beat the actual blocks. */
  const rws_sample_savings* savings = w->prediction.sample_savings;
  if (savings) {
    budget += savings->bytes;
    if (w->stats)
      w->stats->context_allowance += savings->bytes;
  }
  if (bits / 8 * ((double) n / (double) sampled) >= (double) budget)
    return SIZE_MAX;

  size_t size = code_plan(w, p, n, width);
  /* A lookup that won a block suggests that a key alone predicts the
     values. The sample may have picked the preceding row first, splitting
     the same key over many contexts. Try the key on its own, with the
     largest weight for repeats. A transform can already have bytes kept
     for the values, and the lookup was for the values in any case. */
  if (savings && savings->group_lookup && p->transform == VALUES && p->levels == 2 && p->picks[0] == 0) {
    if (w->stats)
      w->stats->single_key_trials++;
    plan single = *p;
    single.picks[0] = p->picks[1];
    single.levels = 1;
    single.model = 2;
    swap_coded(h);
    size_t one = code_plan(w, &single, n, width);
    if (one < size) {
      *p = single;
      return one;
    }
    swap_coded(h);
  }
  return size;
}

/* What the indices of a dictionary take as write_dictionary() writes them
   when they are not coded: a block for each piece, with the writer's
   policy and the predictors it gives them. From the second piece on, the
   column has pushed the oldest key out of each history that remembers it,
   and is no key itself until its last piece. */
static size_t index_cost(rws_writer* w, const uint32_t* index, size_t n)
{
  rws_prediction state = { 0 };
  if (w->histories.transform)
    state.column_rows = n;
  if (w->policy.try_group_lookup)
    state.group_rows = n;
  state.sample_savings = w->prediction.sample_savings;

  const uint8_t* bytes = (const uint8_t*) index;
  size_t piece = RWS_BLOCK_SIZE / sizeof(uint32_t);
  size_t first = n < piece ? n : piece;
  size_t size = rws_block_cost(w, &state, bytes, 0, first * sizeof(uint32_t), sizeof(uint32_t));
  if (n == first)
    return size;

  size_t* oldest[2] = {
    w->histories.predict ? &rws_oldest_key(&w->histories.lookup)->rows : NULL,
    state.column_rows ? rws_oldest_column_rows(w->histories.columns) : NULL
  };
  size_t rows[2] = { 0, 0 };
  for (int j = 0; j < 2; j++) {
    if (oldest[j] != NULL) {
      rows[j] = *oldest[j];
      *oldest[j] = 0;
    }
  }

  for (size_t i = piece; i < n; i += piece) {
    size_t count = n - i < piece ? n - i : piece;
    size += rws_block_cost(w, &state, bytes, i * sizeof(uint32_t), count * sizeof(uint32_t), sizeof(uint32_t));
  }

  for (int j = 0; j < 2; j++) {
    if (oldest[j] != NULL)
      *oldest[j] = rows[j];
  }
  return size;
}

/* What a coded vector of 'n' rows must save on blocks of 'literal' bytes. */
static size_t margin_for(size_t literal, size_t n)
{
  return literal / MARGIN + n / ROW_MARGIN;
}

static bool worth_trying(rws_writer* w, size_t n)
{
  if (!(w->policy.try_contexts || w->policy.try_static_dictionaries) || !key_rows(n))
    return false;

  contexts_of(&w->histories);
  return true;
}

/* What the distinct values of h->chosen take as written, the first use
   of each in 'numbers' as h->firsts has it. */
static size_t distinct_cost(rws_writer* w, const uint8_t* numbers, unsigned width)
{
  rws_contexts* h = w->histories.contexts;
  size_t distinct = h->chosen.distinct;
  uint8_t* values = rws_writer_scratch(w, distinct * width);
  rws_gather(values, numbers, h->firsts, distinct, width);
  rws_prediction saved = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  size_t size = rws_matrix_cost(w, values, distinct * width, width);
  w->prediction = saved;
  return size;
}

/*
 * Plan the column 'data' coded from the numbers of 'numbers', which is
 * 'data' or what 'transform' makes of it. Returns the size, if it is
 * under 'ceiling' with the margin, or SIZE_MAX.
 */
static size_t plan_numbers(rws_writer* w, rws_contexts* h, const uint8_t* data, const uint8_t* numbers, size_t n,
                           unsigned width, size_t* literal, size_t ceiling, unsigned transform, unsigned key)
{
  plan* p = &h->chosen;
  *p = (plan) { 0 };
  p->rows = n;
  p->transform = transform;
  p->key = key;
  p->distinct = number_values(h, numbers, n, width, n / DISTINCT_SHARE);
  if (p->distinct < 2)
    return SIZE_MAX;

  /* the blocks, and the distinct values as they would be written, which
     can leave no room for the coded numbers */
  if (!*literal)
    *literal = rws_payload_cost(w, data, n * width, width, SIZE_MAX);
  if (ceiling > *literal)
    ceiling = *literal;
  size_t dictionary = distinct_cost(w, numbers, width);
  if (dictionary + margin_for(*literal, n) >= ceiling)
    return SIZE_MAX;

  size_t coded = code_under(w, n, ceiling - dictionary, width);
  if (coded == SIZE_MAX)
    return SIZE_MAX;
  size_t size = coded + dictionary + margin_for(*literal, n);
  return size < ceiling ? size : SIZE_MAX;
}

/* ---- steps and differences ---- */

/* The differences of a column are tried with at most this many of the
   newest derived keys of its rows that keep them exact. */
#define DIFFERENCE_KEYS 8

/* Each distinct number of a sample counts this many bits more in the
   screen below, for its value, which is written apart. */
#define SCREEN_VALUE_BITS 16

typedef struct candidate {
  unsigned transform;
  unsigned key;
  const rws_source* source; /* of DIFFERENCES */
  double bits; /* in the screen, or INFINITY once ruled out */
} candidate;

/* Whether each of 'n' doubles, or of those at 'rows' if that is not
   NULL, is a whole number of at most 2^52 in magnitude, and not -0. The
   bits are compared, as whole_number() in rws-predict.c does, since a
   caller that treats subnormals as zero would see one as 0 in any
   comparison and in arithmetic. */
static bool whole(const double* x, const uint32_t* rows, size_t n)
{
  for (size_t j = 0; j < n; j++) {
    double v = x[rows != NULL ? rows[j] : j];
    if (!(v >= -0x1p52 && v <= 0x1p52))
      return false;
    double back = (double) (int64_t) v;
    if (memcmp(&back, &v, sizeof(v)) != 0)
      return false;
  }
  return true;
}

/* The bits of element 'i' of what 'c' makes of the column 'x'. The first
   element less nothing is itself. */
static ALWAYS_INLINE uint64_t transformed(uint8_t kind, const uint8_t* x, const candidate* c, size_t i)
{
  const rws_source* key = c->source;
  if (kind == RWS_INT) {
    const uint32_t* v = (const uint32_t*) x;
    uint32_t less = key != NULL ? ((const uint32_t*) key->data)[i] : i ? v[i - 1] : 0;
    return (uint32_t) (v[i] - less);
  }

  const double* v = (const double*) x;
  double less = key == NULL ? (i ? v[i - 1] : 0) :
                key->width == 4 ? (double) ((const int32_t*) key->data)[i] : ((const double*) key->data)[i];
  double t = v[i] - less;
  if (t == 0) /* -0 when rounding down */
    t = 0;
  uint64_t bits;
  memcpy(&bits, &t, sizeof(bits));
  return bits;
}

static void transform_all(uint8_t* out, uint8_t kind, const uint8_t* x, const candidate* c, size_t n)
{
  for (size_t i = 0; i < n; i++) {
    uint64_t bits = transformed(kind, x, c, i);
    if (kind == RWS_INT) {
      uint32_t t = (uint32_t) bits;
      memcpy(out + 4 * i, &t, 4);
    } else {
      memcpy(out + 8 * i, &bits, 8);
    }
  }
}

/* The bits of what 'c' makes of the 'm' rows of 'x' at 'rows', of 'n',
   coded with no context, and SCREEN_VALUE_BITS for each distinct number.
   INFINITY if plan_numbers() would refuse the column: for more distinct
   numbers than it takes, or for one, when the sample is every row. */
static double screen(rws_contexts* h, uint8_t kind, const uint8_t* x, const candidate* c, const uint32_t* rows,
                     size_t m, size_t n)
{
  table64* seen = &h->lookup;
  empty_table(seen);
  h->symbols = grow(h->symbols, &h->symbols_room, m, sizeof(uint32_t));
  size_t limit = n / DISTINCT_SHARE;
  uint32_t distinct = 0;
  for (size_t j = 0; j < m; j++) {
    bool inserted = false;
    uint32_t* number = find(seen, transformed(kind, x, c, rows[j]), true, &inserted);
    if (inserted) {
      if (distinct == limit)
        return INFINITY;
      *number = distinct++;
    }
    h->symbols[j] = *number;
  }
  if (m == n && distinct < 2)
    return INFINITY;

  plan p = { 0 };
  p.distinct = distinct;
  coding k = coding_of(&p, 1);
  return count_bits(h, &k, h->symbols, m, INFINITY) + (double) SCREEN_VALUE_BITS * distinct;
}

/* The steps, then the differences from each derived key of 'n' rows that
   keeps them exact, newest first. Returns how many. */
static unsigned transform_candidates(rws_writer* w, uint8_t kind, size_t n, const uint32_t* rows, size_t m,
                                     candidate* out)
{
  unsigned count = 0;
  out[count++] = (candidate) { STEPS, 0, NULL, 0 };

  /* A difference needs the derived history on both sides. Setting
     RWS_VERSION_DERIVED here when the writer keeps no derived keys would
     give the reader different near keys for a QR matrix. */
  if (!w->histories.derive)
    return count;

  unsigned found[RWS_DERIVED_CANDIDATES];
  unsigned k = rws_derived_keys(&w->histories, n, found);
  for (unsigned j = 0; j < k && count < 1 + DIFFERENCE_KEYS; j++) {
    const rws_source* key = rws_derived_key(&w->histories, found[j], n);
    if (key == NULL || (key->width == 8 && (kind == RWS_INT || !whole((const double*) key->data, rows, m))))
      continue;
    out[count++] = (candidate) { DIFFERENCES, found[j], key, 0 };
  }
  return count;
}

/* Keep what the trial of the values planned while another is tried, or
   take it back. */
static void swap_kept(rws_contexts* h)
{
  swap_coded(h);
  uint32_t* firsts = h->firsts;
  size_t firsts_room = h->firsts_room;
  h->firsts = h->kept_firsts;
  h->firsts_room = h->kept_firsts_room;
  h->kept_firsts = firsts;
  h->kept_firsts_room = firsts_room;
}

/*
 * Whether the steps of an integer or double column, or its differences
 * from a derived key, code in less than 'best', what h->chosen takes for
 * its values or SIZE_MAX. Only the one that a sample codes in the fewest
 * bits with no context is tried in full, and only if those bits put the
 * column under what the values take. Returns the smaller size, with its
 * plan in h->chosen.
 */
static size_t plan_transform(rws_writer* w, rws_contexts* h, const uint8_t* data, size_t n, uint8_t kind,
                             size_t* literal, size_t best)
{
  unsigned width = kind == RWS_INT ? 4 : 8;
  if (kind == RWS_REAL && !whole((const double*) data, NULL, n))
    return best;

  size_t m = n < SAMPLE_ROWS ? n : SAMPLE_ROWS;
  h->screen.data = grow(h->screen.data, &h->screen.room, m, sizeof(uint32_t));
  uint32_t* rows = h->screen.data;
  sample_rows(rows, n, m);

  candidate candidates[1 + DIFFERENCE_KEYS];
  unsigned count = transform_candidates(w, kind, n, rows, m, candidates);
  for (unsigned j = 0; j < count; j++)
    candidates[j].bits = screen(h, kind, data, &candidates[j], rows, m, n);

  /* the best of the screen whose key keeps the differences exact on every
     row, as it does on the sample */
  const candidate* c = NULL;
  while (c == NULL) {
    unsigned b = 0;
    for (unsigned j = 1; j < count; j++) {
      if (candidates[j].bits < candidates[b].bits)
        b = j;
    }
    if (candidates[b].bits == INFINITY)
      return best;

    const rws_source* key = candidates[b].source;
    if (key != NULL && key->width == 8 && !whole((const double*) key->data, NULL, n))
      candidates[b].bits = INFINITY;
    else
      c = &candidates[b];
  }

  /* A trial costs what the values' did. Contexts seldom take a transform
     that the sample puts at what the values take, or more, below them. */
  if (!*literal)
    *literal = rws_payload_cost(w, data, n * width, width, SIZE_MAX);
  if (c->bits / 8 * (double) n / (double) m >= (double) (best != SIZE_MAX ? best : *literal))
    return best;

  plan kept = h->chosen;
  if (best != SIZE_MAX)
    swap_kept(h);

  h->transformed = grow(h->transformed, &h->transformed_room, n * width, 1);
  transform_all(h->transformed, kind, data, c, n);
  size_t size = plan_numbers(w, h, data, h->transformed, n, width, literal, best, c->transform, c->key);
  if (size != SIZE_MAX)
    return size;

  if (best != SIZE_MAX) {
    h->chosen = kept;
    swap_kept(h);
  }
  return best;
}

/* ---- a key's own dictionaries (#534) ---- */

/*
 * A column that a key all but gives can be written as a dictionary of
 * its numbers for each id of the key, and each row as the position of
 * its number in the dictionary of its id. The reader looks each row up
 * where the model above would code it, in a few ns a row against 15 to
 * 50, for more bytes: see tools/static-dictionaries.md.
 *
 * The coded bytes are the count of the key's ids in the column, which
 * are numbered by first use; for each id, a varint of how many numbers
 * its dictionary has; the numbers of each dictionary in turn, each in as
 * many bytes as the largest of the column takes, least significant
 * first; then the position of each row's number in its id's dictionary,
 * in row order, in as few bits as that dictionary needs, none for one
 * of a single number, filling each byte from its lowest bit, the last
 * byte with zeros. The writer puts the numbers of a dictionary most
 * frequent first, which the reader does not depend on.
 */
#define MODEL_STATIC 0x20

static unsigned number_bytes(size_t distinct)
{
  unsigned bytes = 1;
  while (bytes < 4 && ((uint64_t) distinct - 1) >> (8 * bytes) != 0)
    bytes++;
  return bytes;
}

static unsigned position_bits(uint64_t count)
{
  unsigned bits = 0;
  while (((uint64_t) 1 << bits) < count)
    bits++;
  return bits;
}

/* Number the 'n' ids of 'ids' by first use, into 'numbers'. Returns how
   many there are. */
static size_t number_keys(rws_contexts* h, const uint32_t* ids, size_t n, uint32_t* numbers)
{
  uint32_t next = 0;
  int32_t least;
  size_t span = span_of(ids, n, &least);
  if (span != 0) {
    uint32_t* table = span_table(h, span);
    for (size_t i = 0; i < n; i++) {
      uint32_t* number = spanned(table, least, span, ids[i]);
      if (*number == 0)
        *number = ++next;
      numbers[i] = *number - 1;
    }
    return next;
  }

  table64* seen = &h->lookup;
  empty_table(seen);
  for (size_t i = 0; i < n; i++) {
    bool inserted = false;
    uint32_t* number = find(seen, ids[i], true, &inserted);
    if (inserted)
      *number = next++;
    numbers[i] = *number;
  }
  return next;
}

/* Rows that keys are screened on, in SAMPLE_RUNS runs, and at most this
   share of a column's. Fewer rows of a long column, or all keys screened
   on a part of each run and the best few on all of it, miss keys of many
   ids that repeat only across longer runs. */
#define STATIC_SAMPLE 4096
#define STATIC_SHARE 4

/* The key that codes them in the fewest bits is tried on every row only
   if those bits, for as many rows as the column has, come to under this
   many times its blocks. Scaling the sample's bits to the column scales
   what learning each dictionary costs, which the column pays once, and
   blocks find repeats that no run of the sample has. */
#define STATIC_REACH 1.5

/* A screen counts each id and number in a table of them all if there are
   no more pairs of them than this, and in a hash otherwise. */
#define STATIC_DIRECT (1u << 16)

/*
 * Take the rows of a screen of the 'n' into 's', and the keys of as many
 * rows, one-based, into 'keys'. The caller puts the number of each row,
 * by first use in the sample, after the rows. Returns how many keys
 * there are.
 */
static unsigned static_sample(rws_contexts* h, sample* s, size_t n, unsigned* keys)
{
  unsigned n_keys = 0;
  for (unsigned j = 0; j < h->kept; j++) {
    if (h->keys[j].rows == n)
      keys[n_keys++] = j + 1;
  }
  if (n_keys == 0)
    return 0;

  size_t m = n / STATIC_SHARE < STATIC_SAMPLE ? n / STATIC_SHARE : STATIC_SAMPLE;
  s->data = grow(s->data, &s->room, 2 * m, sizeof(uint32_t));
  s->m = m;
  sample_rows(s->data, n, m);
  return n_keys;
}

/* Number the values of the rows of 's' by first use: each 'width' bytes
   of 'data', or where 'data' is NULL, the id in 'table' of each string of
   'strings'. */
static void number_sample(rws_contexts* h, sample* s, const uint8_t* data, unsigned width, const SEXP* strings,
                          const rws_table* table)
{
  const uint32_t* rows = s->data;
  uint32_t* numbers = s->data + s->m;
  table64* seen = &h->lookup;
  empty_table(seen);
  uint32_t next = 0;
  for (size_t i = 0; i < s->m; i++) {
    uint64_t value = 0;
    if (data != NULL)
      memcpy(&value, data + (size_t) rows[i] * width, width);
    else
      value = table->ids[rws_table_find(table, strings[rows[i]])];
    bool inserted = false;
    uint32_t* number = find(seen, value, true, &inserted);
    if (inserted)
      *number = next++;
    numbers[i] = *number;
  }
  s->alphabet = next;
}

/* The ids of 'key' at the rows of 's', numbered by first use there. Every
   vector of as many rows samples the same rows, so a key keeps these. */
static const uint32_t* screened_ids(rws_contexts* h, context_key* key, const sample* s)
{
  if (key->screened != NULL)
    return key->screened;

  uint32_t* numbers = malloc(s->m * sizeof(uint32_t));
  if (numbers == NULL)
    Rf_error("rws: cannot allocate a context key");
  table64* seen = &h->lookup;
  empty_table(seen);
  uint32_t next = 0;
  for (size_t i = 0; i < s->m; i++) {
    bool inserted = false;
    uint32_t* number = find(seen, key->ids[s->data[i]], true, &inserted);
    if (inserted)
      *number = next++;
    numbers[i] = *number;
  }
  key->screened = numbers;
  key->screened_ids = next;
  return numbers;
}

/*
 * The bits of the numbers of the sample 's' coded one by one from the
 * counts so far with the id that 'ids' has at each row, of 'n_ids'
 * numbered by first use, or with none where 'ids' is NULL: a number seen
 * with the id before from its share of the id's rows, and one not from
 * them and then from 'alphabet' bits. A dictionary costs about what such
 * a model learns, once for the column, where scaling the sample's bits
 * scales that as well; but the sample orders keys as the dictionaries do.
 * Stops past 'limit', with INFINITY.
 */
static double screen_bits(rws_contexts* h, const sample* s, const uint32_t* ids, uint32_t n_ids, double alphabet,
                          double limit)
{
  const uint32_t* numbers = s->data + s->m;
  uint32_t* rows = h->id_rows;
  memset(rows, 0, (ids != NULL ? n_ids : 1) * sizeof(uint32_t));
  bool direct = (uint64_t) n_ids * s->alphabet <= STATIC_DIRECT;
  if (direct && ++h->tally_stamp == 0) {
    for (size_t i = 0; i < STATIC_DIRECT; i++)
      h->tallies[i].stamp = 0;
    h->tally_stamp = 1;
  }
  if (!direct)
    empty_table(&h->members);

  const double* lg = h->log2s;
  uint32_t stamp = h->tally_stamp;
  double bits = 0;
  for (size_t i = 0; i < s->m; i++) {
    uint32_t id = ids != NULL ? ids[i] : 0;
    uint32_t seen = rows[id]++;
    uint32_t count;
    if (direct) {
      tally* t = &h->tallies[(size_t) id * s->alphabet + numbers[i]];
      if (t->stamp != stamp)
        *t = (tally) { 0, stamp };
      count = t->count++;
    } else {
      bool inserted = false;
      count = (*find(&h->members, (uint64_t) id << 32 | numbers[i], true, &inserted))++;
    }
    bits += count ? lg[seen + 1] - lg[count] : lg[seen + 1] + alphabet;
    if (i % 256 == 255 && bits >= limit)
      return INFINITY;
  }
  return bits;
}

/*
 * Choose the key of the sample 's', numbered, to try on every row: the
 * one of 'keys' that it takes the fewest bits with, if fewer than with no
 * key. Returns it, with the bits in '*bits', or zero.
 */
static unsigned choose_static(rws_contexts* h, const sample* s, const unsigned* keys, unsigned n_keys, double* bits)
{
  if (h->log2s == NULL) {
    h->log2s = malloc((STATIC_SAMPLE + 2) * sizeof(double));
    h->id_rows = malloc(STATIC_SAMPLE * sizeof(uint32_t));
    h->tallies = calloc(STATIC_DIRECT, sizeof(tally));
    if (h->log2s == NULL || h->id_rows == NULL || h->tallies == NULL)
      Rf_error("rws: cannot allocate a context model");
    h->log2s[0] = 0;
    for (size_t i = 1; i < STATIC_SAMPLE + 2; i++)
      h->log2s[i] = log2((double) i);
  }

  double alphabet = h->log2s[s->alphabet];
  double best = screen_bits(h, s, NULL, 1, alphabet, INFINITY);
  unsigned chosen = 0;
  for (unsigned j = 0; j < n_keys; j++) {
    context_key* key = &h->keys[keys[j] - 1];
    const uint32_t* ids = screened_ids(h, key, s);
    double with = screen_bits(h, s, ids, key->screened_ids, alphabet, best);
    if (with < best) {
      best = with;
      chosen = keys[j];
    }
  }
  *bits = best;
  return chosen;
}

/* Whether 'bits' of the sample 's' of 'n' rows are in reach of 'literal'
   bytes of blocks. */
static bool within_reach(const sample* s, double bits, size_t n, size_t literal)
{
  return bits / 8 * ((double) n / (double) s->m) < STATIC_REACH * (double) literal;
}

/* Sort the 'n' pairs of 'group' by count, most first, then by first
   use, the order they come in. 'pairs' has the number and count of each,
   and 'spare' room for 'n'. */
static void sort_pairs(uint32_t* group, size_t n, const uint32_t* pairs, uint32_t* spare)
{
  if (n <= 16) {
    for (size_t i = 1; i < n; i++) {
      uint32_t p = group[i];
      size_t j = i;
      for (; j > 0 && pairs[2 * group[j - 1] + 1] < pairs[2 * p + 1]; j--)
        group[j] = group[j - 1];
      group[j] = p;
    }
    return;
  }

  /* a stable radix sort of what each count falls short of the most, a
     byte at a time */
  uint32_t most = 0, least = UINT32_MAX;
  for (size_t i = 0; i < n; i++) {
    uint32_t count = pairs[2 * group[i] + 1];
    most = count > most ? count : most;
    least = count < least ? count : least;
  }
  for (unsigned shift = 0; shift < 32 && (most - least) >> shift != 0; shift += 8) {
    size_t starts[257] = { 0 };
    for (size_t i = 0; i < n; i++)
      starts[((most - pairs[2 * group[i] + 1]) >> shift & 0xff) + 1]++;
    for (unsigned b = 0; b < 256; b++)
      starts[b + 1] += starts[b];
    for (size_t i = 0; i < n; i++)
      spare[starts[(most - pairs[2 * group[i] + 1]) >> shift & 0xff]++] = group[i];
    memcpy(group, spare, n * sizeof(uint32_t));
  }
}

/*
 * Write into h->out the dictionaries of the 'n' numbers of h->symbols,
 * of 'distinct', for the ids of 'ids'. Returns their bytes.
 */
static size_t encode_static(rws_contexts* h, const uint32_t* ids, size_t n, size_t distinct)
{
  h->rows = grow(h->rows, &h->rows_room, 2 * n, sizeof(uint32_t));
  uint32_t* rows = h->rows;
  uint32_t* by_id = rows + n;
  size_t n_keys = number_keys(h, ids, n, rows);

  /* the rows of each id in turn, and where each id's start */
  h->direct = grow(h->direct, &h->direct_room, n_keys + 1 + distinct, sizeof(uint32_t));
  uint32_t* starts = h->direct;
  uint32_t* slots = starts + n_keys + 1;
  memset(starts, 0, (n_keys + 1) * sizeof(uint32_t));
  for (size_t i = 0; i < n; i++)
    starts[rows[i] + 1]++;
  for (size_t k = 0; k < n_keys; k++)
    starts[k + 1] += starts[k];
  for (size_t i = 0; i < n; i++)
    by_id[starts[rows[i]]++] = (uint32_t) i;
  for (size_t k = n_keys; k > 0; k--)
    starts[k] = starts[k - 1];
  starts[0] = 0;

  /* each id's pairs of it and a number, by first use, with the number and
     count of each, and each row's pair in place of its id. 'starts' gets
     where each id's pairs start. */
  memset(slots, 0, distinct * sizeof(uint32_t));
  size_t n_pairs = 0;
  for (size_t k = 0; k < n_keys; k++) {
    size_t from = starts[k], to = starts[k + 1];
    starts[k] = (uint32_t) n_pairs;
    size_t first = n_pairs;
    for (size_t j = from; j < to; j++) {
      uint32_t i = by_id[j];
      uint32_t number = h->symbols[i];
      if (slots[number] == 0) {
        h->pairs = grow(h->pairs, &h->pairs_room, 2 * (n_pairs + 1), sizeof(uint32_t));
        h->pairs[2 * n_pairs] = number;
        h->pairs[2 * n_pairs + 1] = 0;
        slots[number] = (uint32_t) ++n_pairs;
      }
      h->pairs[2 * (slots[number] - 1) + 1]++;
      rows[i] = slots[number] - 1;
    }
    for (size_t p = first; p < n_pairs; p++)
      slots[h->pairs[2 * p]] = 0;
  }
  starts[n_keys] = (uint32_t) n_pairs;

  /* each id's pairs in the order of its dictionary, and each pair's
     position in it and the bits of its positions, one in the bits above
     the other, in place of its count */
  uint32_t* pairs = h->pairs;
  h->order = grow(h->order, &h->order_room, 2 * n_pairs, sizeof(uint32_t));
  uint32_t* order = h->order;
  for (size_t p = 0; p < n_pairs; p++)
    order[p] = (uint32_t) p;
  uint64_t bits = 0;
  size_t size = varint_size(n_keys);
  for (size_t k = 0; k < n_keys; k++) {
    uint32_t* group = order + starts[k];
    size_t count = starts[k + 1] - starts[k];
    sort_pairs(group, count, pairs, order + n_pairs);
    unsigned width = position_bits(count);
    for (size_t j = 0; j < count; j++) {
      bits += (uint64_t) pairs[2 * group[j] + 1] * width;
      pairs[2 * group[j] + 1] = (uint32_t) j << 5 | width;
    }
    size += varint_size(count);
  }
  unsigned bytes = number_bytes(distinct);
  size += n_pairs * bytes + (size_t) ((bits + 7) / 8);

  h->out = grow(h->out, &h->out_room, size, 1);
  uint8_t* at = rws_encode_varint(h->out, n_keys);
  for (size_t k = 0; k < n_keys; k++)
    at = rws_encode_varint(at, starts[k + 1] - starts[k]);
  for (size_t j = 0; j < n_pairs; j++) {
    uint32_t number = pairs[2 * order[j]];
    for (unsigned b = 0; b < bytes; b++)
      *at++ = (uint8_t) (number >> (8 * b));
  }

  uint64_t held = 0;
  unsigned have = 0;
  for (size_t i = 0; i < n; i++) {
    uint32_t code = pairs[2 * rows[i] + 1];
    held |= (uint64_t) (code >> 5) << have;
    have += code & 31;
    while (have >= 8) {
      *at++ = (uint8_t) held;
      held >>= 8;
      have -= 8;
    }
  }
  if (have > 0)
    *at++ = (uint8_t) held;
  return size;
}

/*
 * Code h->symbols, the numbers of h->chosen, with the dictionaries of the
 * key 'key', and leave them in h->out, with their plan in h->chosen, if
 * they come to under 'budget' bytes with their header. 'width' is as
 * code_plan() takes it. Returns the bytes, or SIZE_MAX with h->out spent
 * and h->chosen as it was.
 */
static size_t code_static(rws_writer* w, size_t n, unsigned width, unsigned key, size_t budget)
{
  rws_contexts* h = w->histories.contexts;
  plan p = { 0 };
  p.rows = n;
  p.distinct = h->chosen.distinct;
  p.levels = 1;
  p.model = MODEL_STATIC;
  p.picks[0] = key;
  p.coded = encode_static(h, h->keys[key - 1].ids, n, p.distinct);

  size_t header = header_size(&p);
  uint64_t expanded = (uint64_t) n * width;
  if (expanded > (uint64_t) p.coded * RWS_MAX_EXPANSION || header >= budget)
    return SIZE_MAX;
  size_t blocks = rws_binary_cost(w, h->out, p.coded, budget - header);
  if (header + blocks >= budget || expanded > (uint64_t) blocks * RWS_MAX_EXPANSION)
    return SIZE_MAX;

  h->chosen = p;
  return header + blocks;
}

/*
 * Whether the logical, integer or double column 'data' written with a
 * key's own dictionaries, and its distinct values, comes under 'best',
 * what h->chosen takes or SIZE_MAX, and its blocks, by the margin.
 * Returns the smaller size, with its plan in h->chosen. '*literal' is as
 * rws_plan_contexts() takes it.
 */
static size_t plan_static(rws_writer* w, rws_contexts* h, const uint8_t* data, size_t n, unsigned width,
                          size_t* literal, size_t best)
{
  unsigned keys[RWS_CONTEXT_KEYS];
  unsigned n_keys = static_sample(h, &h->screen, n, keys);
  if (n_keys == 0)
    return best;
  number_sample(h, &h->screen, data, width, NULL, NULL);
  double bits;
  unsigned key = choose_static(h, &h->screen, keys, n_keys, &bits);
  if (key == 0)
    return best;

  if (!*literal)
    *literal = rws_payload_cost(w, data, n * width, width, SIZE_MAX);
  if (!within_reach(&h->screen, bits, n, *literal))
    return best;

  plan kept = h->chosen;
  if (best != SIZE_MAX)
    swap_kept(h);

  plan* p = &h->chosen;
  *p = (plan) { 0 };
  p->rows = n;
  p->distinct = number_values(h, data, n, width, n / DISTINCT_SHARE);
  size_t size = SIZE_MAX;
  if (p->distinct >= 2) {
    size_t ceiling = best < *literal ? best : *literal;
    size_t least = distinct_cost(w, data, width) + margin_for(*literal, n);
    size_t coded = least < ceiling ? code_static(w, n, width, key, ceiling - least) : SIZE_MAX;
    if (coded != SIZE_MAX)
      size = coded + least;
  }
  if (size != SIZE_MAX)
    return size;

  if (best != SIZE_MAX) {
    h->chosen = kept;
    swap_kept(h);
  }
  return best;
}

/*
 * The size of a logical, integer or double column of a table, coded, if
 * that is smaller by MARGIN than its ordinary blocks, for
 * rws_write_contexts() to write; or SIZE_MAX. '*literal' is the size of
 * the blocks if an earlier trial measured them, or zero, and gets it if
 * this trial measures them.
 */
size_t rws_plan_contexts(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t kind, size_t* literal)
{
  if (!worth_trying(w, n))
    return SIZE_MAX;

  rws_contexts* h = w->histories.contexts;
  size_t size = SIZE_MAX;
  if (w->policy.try_contexts) {
    rws_sample_savings saved = { 0 };
    w->prediction.sample_savings = &saved;
    size = plan_numbers(w, h, data, data, n, width, literal, SIZE_MAX, VALUES, 0);
    if (w->policy.try_context_steps && (kind == RWS_INT || kind == RWS_REAL))
      size = plan_transform(w, h, data, n, kind, literal, size);
    w->prediction.sample_savings = NULL;
  }
  if (w->policy.try_static_dictionaries)
    size = plan_static(w, h, data, n, width, literal, size);
  release_model(h);
  return size;
}

static void write_header(rws_writer* w, const plan* p)
{
  w->versions |= RWS_VERSION_CONTEXTS;
  if (p->transform != VALUES)
    w->versions |= RWS_VERSION_CONTEXT_STEPS;
  if (p->transform == DIFFERENCES)
    w->versions |= RWS_VERSION_DERIVED | (p->key > RWS_DERIVED_KEYS ? RWS_VERSION_MAPPED_KEYS : 0);
  if (p->model & MODEL_STATIC)
    w->versions |= RWS_VERSION_STATIC_DICTIONARIES;

  rws_put_varint(w, RWS_CONTEXT_MARKER);
  rws_put_varint(w, p->rows);
  rws_put_varint(w, p->distinct);
  rws_put_u8(w, (uint8_t) (p->model | p->transform << TRANSFORM_SHIFT));
  rws_put_u8(w, (uint8_t) p->levels);
  for (unsigned j = 0; j < p->levels; j++)
    rws_put_varint(w, p->picks[j]);
  if (p->transform == DIFFERENCES)
    rws_put_varint(w, p->key);
  rws_put_varint(w, p->coded);
}

/* The coded bytes, after whatever comes between them and the header. */
static void write_coded(rws_writer* w)
{
  rws_contexts* h = w->histories.contexts;
  rws_writer_flush(w, 1);
  rws_binary_blocks(w, h->out, h->chosen.coded);
  if (w->stats != NULL)
    w->stats->values[h->chosen.model & MODEL_STATIC ? RWS_STAT_static_dictionaries : RWS_STAT_contexts]++;
}

/* Write the column that rws_plan_contexts() last planned. */
void rws_write_contexts(rws_writer* w, const uint8_t* data, unsigned width)
{
  rws_contexts* h = w->histories.contexts;
  const plan* p = &h->chosen;
  write_header(w, p);
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);

  uint8_t* values = rws_writer_scratch(w, p->distinct * width);
  rws_gather(values, p->transform != VALUES ? h->transformed : data, h->firsts, p->distinct, width);
  rws_prediction saved = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  rws_matrix_blocks(w, values, p->distinct * width, width);
  w->prediction = saved;
  write_coded(w);
  if (w->stats != NULL && p->transform != VALUES)
    w->stats->values[p->transform == STEPS ? RWS_STAT_context_steps : RWS_STAT_context_differences]++;
  rws_writer_progress(w, (p->rows - p->distinct) * width);
}

/* Number the 'n' rows of a column by the dictionary of 'distinct' strings
   in 'table', into h->chosen and h->symbols. */
static void number_indices(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct)
{
  rws_contexts* h = w->histories.contexts;
  plan* p = &h->chosen;
  *p = (plan) { 0 };
  p->rows = n;
  p->distinct = distinct;
  h->symbols = grow(h->symbols, &h->symbols_room, n, sizeof(uint32_t));
  for (size_t i = 0; i < n; i++)
    h->symbols[i] = table->ids[rws_table_find(table, strings[i])];
}

/* What the dictionary that number_indices() numbered takes as written
   today, in place of the rows and the strings' count, and as blocks of
   indices. The strings cost the same either way. */
size_t rws_planned_index_blocks(rws_writer* w)
{
  rws_contexts* h = w->histories.contexts;
  const plan* p = &h->chosen;
  return varint_size(p->rows) + varint_size(p->distinct) + index_cost(w, h->symbols, p->rows);
}

/* The size of the indices of h->symbols coded, if that is smaller than
   'literal' by the margin, or SIZE_MAX. */
static size_t code_indices(rws_writer* w, size_t n, size_t literal, unsigned key)
{
  rws_contexts* h = w->histories.contexts;
  size_t size = SIZE_MAX;
  if (w->policy.try_contexts) {
    size = code_under(w, n, literal, sizeof(uint32_t));
    if (size != SIZE_MAX && !rws_context_saves(size, literal, n))
      size = SIZE_MAX;
  }

  /* a key's own dictionaries, against the contexts if they won */
  size_t margin = margin_for(literal, n);
  if (key != 0 && margin < literal) {
    plan kept = h->chosen;
    if (size != SIZE_MAX)
      swap_coded(h);
    size_t coded = code_static(w, n, sizeof(uint32_t), key, size < literal - margin ? size : literal - margin);
    if (coded != SIZE_MAX) {
      size = coded;
    } else if (size != SIZE_MAX) {
      h->chosen = kept;
      swap_coded(h);
    }
  }
  release_model(h);
  return size;
}

/* The key to try a column of strings with, as choose_static() gives it,
   from the ids that 'table' gives its strings. */
static unsigned screen_indices(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, double* bits)
{
  rws_contexts* h = w->histories.contexts;
  unsigned keys[RWS_CONTEXT_KEYS];
  unsigned n_keys = static_sample(h, &h->screen, n, keys);
  if (n_keys == 0)
    return 0;
  number_sample(h, &h->screen, NULL, 0, strings, table);
  return choose_static(h, &h->screen, keys, n_keys, bits);
}

/* Whether 'coded' bytes in place of 'literal' bytes of 'n' rows save the
   margin that a coded layout has to. */
bool rws_context_saves(size_t coded, size_t literal, size_t n)
{
  return coded + margin_for(literal, n) < literal;
}

/*
 * The same for the 'n' indices of a string dictionary of 'distinct'
 * strings, which are numbers by first use already: whether coding them
 * is smaller by MARGIN than their blocks.
 */
bool rws_plan_context_indices(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct)
{
  if (!worth_trying(w, n) || distinct < 2)
    return false;

  /* Without contexts, only a key that the screen chooses makes the
     blocks of the indices worth measuring. */
  double bits = 0;
  unsigned key = w->policy.try_static_dictionaries ? screen_indices(w, strings, n, table, &bits) : 0;
  if (key == 0 && !w->policy.try_contexts)
    return false;

  number_indices(w, strings, n, table, distinct);
  rws_sample_savings saved = { 0 };
  w->prediction.sample_savings = &saved;
  size_t literal = rws_planned_index_blocks(w);
  if (key != 0 && !within_reach(&w->histories.contexts->screen, bits, n, literal))
    key = 0;
  size_t size = code_indices(w, n, literal, key);
  w->prediction.sample_savings = NULL;
  return size != SIZE_MAX;
}

/* The most strings that a coded dictionary of a column of 'n' rows can
   have, as many distinct values as a coded vector can, or zero if the
   writer does not try one. Only a coded dictionary can have more strings
   than RWS_DICTIONARY_MAX. */
size_t rws_context_labels(rws_writer* w, size_t n)
{
  return w->policy.try_contexts && key_rows(n) ? n / DISTINCT_SHARE : 0;
}

/*
 * For a dictionary of more strings than RWS_DICTIONARY_MAX (#485), whose
 * column's references cost 'references' bytes as write_strings() writes
 * them: the size of its coded indices, header included, if that is smaller
 * than the references by the margin, or SIZE_MAX. rws_planned_index_blocks()
 * then gives what its indices would take as blocks, if a dictionary could
 * have that many strings.
 */
size_t rws_plan_context_labels(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct,
                               size_t references)
{
  if (!worth_trying(w, n) || distinct < 2 || !rws_context_saves(0, references, n))
    return SIZE_MAX;

  number_indices(w, strings, n, table, distinct);
  return code_indices(w, n, references, 0);
}

/* The header of the dictionary that rws_plan_context_indices() planned,
   to be followed by its strings and rws_write_context_indices(). */
void rws_write_context_header(rws_writer* w)
{
  const plan* p = &w->histories.contexts->chosen;
  if (p->distinct > RWS_DICTIONARY_MAX)
    w->versions |= RWS_VERSION_LARGE_CONTEXTS;
  write_header(w, p);
}

/* Its coded indices. Returns them, for the writer's histories. They count
   toward the next look for an interrupt as the ordinary ones would. */
const uint32_t* rws_write_context_indices(rws_writer* w)
{
  rws_contexts* h = w->histories.contexts;
  write_coded(w);
  rws_writer_progress(w, h->chosen.rows * sizeof(uint32_t));
  return h->symbols;
}

/* ---- the reader ---- */

/* Read what comes in place of the length, up to the distinct values.
   Returns the rows. */
size_t rws_context_shape(rws_reader* r, rws_context_plan* shape, uint8_t kind)
{
  if (!(r->block_versions & RWS_VERSION_CONTEXTS))
    rws_corrupt("invalid coded column");

  uint64_t rows = rws_get_varint(r);
  uint64_t distinct = rws_get_varint(r);
  unsigned model = rws_get_u8(r);
  unsigned levels = rws_get_u8(r);
  unsigned transform = (model & MODEL_TRANSFORM) >> TRANSFORM_SHIFT;
  if (!key_rows(rows) || distinct == 0 || distinct > rows ||
      (model & ~(unsigned) (MODEL_WEIGHT | MODEL_ALL_LEVELS | MODEL_TRANSFORM | MODEL_STATIC)) ||
      (model & MODEL_WEIGHT) == MODEL_WEIGHT || levels > RWS_CONTEXT_LEVELS)
    rws_corrupt("invalid coded column");
  /* a key's own dictionaries have the one key, and nothing else of a model */
  bool dictionaries = (model & MODEL_STATIC) != 0;
  if (dictionaries && (!(r->block_versions & RWS_VERSION_STATIC_DICTIONARIES) || model != MODEL_STATIC || levels != 1))
    rws_corrupt("invalid coded column");
  if (transform != VALUES && (!(r->block_versions & RWS_VERSION_CONTEXT_STEPS) || transform > DIFFERENCES ||
                              (kind != RWS_INT && kind != RWS_REAL)))
    rws_corrupt("invalid coded column");

  const rws_contexts* h = r->histories.contexts;
  for (unsigned j = 0; j < levels; j++) {
    uint64_t pick = rws_get_varint(r);
    if ((pick != 0 || dictionaries) && (h == NULL || pick == 0 || pick > h->kept || h->keys[pick - 1].rows != rows))
      rws_corrupt("invalid context key");
    shape->picks[j] = (unsigned) pick;
  }

  /* An integer vector takes the differences of an integer key. */
  shape->key = NULL;
  if (transform == DIFFERENCES) {
    uint64_t key = rws_get_varint(r);
    if (r->block_versions & RWS_VERSION_DERIVED)
      shape->key = rws_derived_key(&r->histories, key, (size_t) rows);
    if (shape->key == NULL || (kind == RWS_INT && shape->key->width != 4))
      rws_corrupt("invalid derived key");
  }

  /* The range coder starts with eight bytes. Dictionaries take a count
     of ids and one of numbers at the least. */
  uint64_t coded = rws_get_varint(r);
  if (coded < (dictionaries ? 2 : 8) || coded > r->input_size ||
      rows * sizeof(uint32_t) > coded * (uint64_t) RWS_MAX_EXPANSION)
    rws_corrupt("invalid coded column");

  shape->rows = (size_t) rows;
  shape->distinct = (size_t) distinct;
  shape->model = model;
  shape->levels = levels;
  shape->coded = (size_t) coded;
  return (size_t) rows;
}

static uint64_t take_varint(const uint8_t** at, const uint8_t* end)
{
  uint64_t value = 0;
  for (int shift = 0; shift < 35; shift += 7) {
    if (*at == end)
      break;
    uint8_t byte = *(*at)++;
    value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return value;
  }
  rws_corrupt("invalid coded column");
}

/* Decode into h->symbols the numbers of a column of a key's own
   dictionaries, from the coded bytes in h->out. */
static void decode_static(rws_contexts* h, const rws_context_plan* shape)
{
  size_t n = shape->rows;
  const uint8_t* at = h->out;
  const uint8_t* end = at + shape->coded;
  uint64_t n_keys = take_varint(&at, end);
  if (n_keys == 0 || n_keys > n)
    rws_corrupt("invalid coded column");

  /* where each id's numbers start, and how many it has with the bits of
     a position among them, one above the other; then the numbers */
  h->pairs = grow(h->pairs, &h->pairs_room, 2 * n_keys, sizeof(uint32_t));
  uint64_t total = 0;
  for (size_t k = 0; k < n_keys; k++) {
    uint64_t count = take_varint(&at, end);
    if (count == 0 || count > shape->distinct)
      rws_corrupt("invalid coded column");
    h->pairs[2 * k] = (uint32_t) total;
    h->pairs[2 * k + 1] = (uint32_t) count << 5 | position_bits(count);
    total += count;
    if (total > n)
      rws_corrupt("invalid coded column");
  }

  unsigned bytes = number_bytes(shape->distinct);
  if ((uint64_t) (end - at) < total * bytes)
    rws_corrupt("invalid coded column");
  h->pairs = grow(h->pairs, &h->pairs_room, 2 * n_keys + total, sizeof(uint32_t));
  const uint32_t* dictionaries = h->pairs;
  uint32_t* numbers = h->pairs + 2 * n_keys;
  for (size_t j = 0; j < total; j++) {
    uint32_t number = 0;
    for (unsigned b = 0; b < bytes; b++)
      number |= (uint32_t) *at++ << (8 * b);
    if (number >= shape->distinct)
      rws_corrupt("invalid coded column");
    numbers[j] = number;
  }

  h->rows = grow(h->rows, &h->rows_room, n, sizeof(uint32_t));
  const uint32_t* rows = h->rows;
  if (number_keys(h, h->keys[shape->picks[0] - 1].ids, n, h->rows) != n_keys)
    rws_corrupt("invalid coded column");

  /* The writer numbers values by first use, as contexts can only. */
  uint32_t* symbols = h->symbols;
  uint32_t next = 0;
  uint64_t held = 0;
  unsigned have = 0;
  for (size_t i = 0; i < n; i++) {
    const uint32_t* dictionary = dictionaries + 2 * (size_t) rows[i];
    unsigned width = dictionary[1] & 31;
    while (have < width) {
      if (at == end)
        rws_corrupt("invalid coded column");
      held |= (uint64_t) *at++ << have;
      have += 8;
    }
    uint32_t position = (uint32_t) held & (((uint32_t) 1 << width) - 1);
    held >>= width;
    have -= width;
    if (position >= dictionary[1] >> 5)
      rws_corrupt("invalid coded column");
    uint32_t symbol = numbers[dictionary[0] + position];
    if (symbol >= next) {
      if (symbol != next)
        rws_corrupt("invalid coded column");
      next++;
    }
    symbols[i] = symbol;
  }
  if (at != end || held != 0)
    rws_corrupt("invalid coded column");
}

/* Decode the numbers of a column, from the coded bytes that come next.
   They stay the reader's until the next column. What they come to counts
   toward the next look for an interrupt as the caller makes it. */
const uint32_t* rws_read_context_symbols(rws_reader* r, const rws_context_plan* shape)
{
  rws_contexts* h = contexts_of(&r->histories);
  h->out = grow(h->out, &h->out_room, shape->coded, 1);
  rws_get_bytes(r, h->out, shape->coded);
  h->symbols = grow(h->symbols, &h->symbols_room, shape->rows, sizeof(uint32_t));

  if (shape->model & MODEL_STATIC) {
    decode_static(h, shape);
  } else {
    plan p = { shape->levels, { 0 }, shape->model, shape->rows, shape->distinct, shape->coded, VALUES, 0 };
    coding k = coding_of(&p, shape->model);
    for (unsigned j = 0; j < shape->levels; j++)
      k.ids[j] = shape->picks[j] ? h->keys[shape->picks[j] - 1].ids : NULL;

    coder c = { DECODE, 0, ~UINT64_C(0), 0, h->out, shape->coded, 0, 1, 1, 0, INFINITY };
    for (int i = 0; i < 8; i++)
      c.code = (c.code << 8) | take(&c);
    run(h, &k, h->symbols, shape->rows, &c, DECODE);
    if (c.at != shape->coded)
      rws_corrupt("invalid coded column");
  }
  release_model(h);

  /* a writer uses every distinct value */
  uint32_t highest = 0;
  for (size_t i = 0; i < shape->rows; i++) {
    if (h->symbols[i] > highest)
      highest = h->symbols[i];
  }
  if (highest + 1 != shape->distinct)
    rws_corrupt("invalid coded column");
  return h->symbols;
}

/* The 'n' elements of 'data' from its steps, or its differences from
   'key', which it holds, as the writer took them. The sums of doubles are
   exact, but rounding down makes those that cancel -0, which no column of
   whole numbers here holds. */
static void undo_transform(uint8_t* data, size_t n, unsigned width, unsigned transform, const rws_source* key)
{
  if (width == 4) {
    uint32_t* x = (uint32_t*) data;
    if (transform == STEPS) {
      uint32_t sum = 0;
      for (size_t i = 0; i < n; i++)
        x[i] = sum += x[i];
    } else {
      const uint32_t* less = (const uint32_t*) key->data;
      for (size_t i = 0; i < n; i++)
        x[i] += less[i];
    }
    return;
  }

  double* x = (double*) data;
  if (transform == STEPS) {
    double sum = 0;
    for (size_t i = 0; i < n; i++) {
      sum += x[i];
      x[i] = sum = sum == 0 ? 0 : sum;
    }
  } else if (key->width == 4) {
    const int32_t* less = (const int32_t*) key->data;
    for (size_t i = 0; i < n; i++) {
      double y = x[i] + (double) less[i];
      x[i] = y == 0 ? 0 : y;
    }
  } else {
    const double* less = (const double*) key->data;
    for (size_t i = 0; i < n; i++) {
      double y = x[i] + less[i];
      x[i] = y == 0 ? 0 : y;
    }
  }
}

/* A logical, integer or double vector: the distinct values, then the
   coded numbers. 'data' has room for shape->rows elements. */
void rws_read_contexts(rws_reader* r, const rws_context_plan* shape, uint8_t* data, unsigned width)
{
  rws_contexts* h = contexts_of(&r->histories);
  h->values = grow(h->values, &h->values_room, shape->distinct * width, 1);
  rws_get_bytes(r, h->values, shape->distinct * width);

  const uint32_t* symbols = rws_read_context_symbols(r, shape);
  rws_gather(data, h->values, symbols, shape->rows, width);
  unsigned transform = (shape->model & MODEL_TRANSFORM) >> TRANSFORM_SHIFT;
  if (transform != VALUES)
    undo_transform(data, shape->rows, width, transform, shape->key);
  r->unpolled += (shape->rows - shape->distinct) * width;
  rws_reader_poll(r);
}

/* For tests: what the 'n' numbers in 'symbols' come to, coded with
   'levels' contexts and 'model'. Each context has the 'n' ids of 'ids',
   or the row before where that is NULL. The numbers are below 'distinct',
   in order of first use. Returns the bytes in a buffer for the caller to
   free, and their size in '*size'. */
uint8_t* rws_context_bytes(const uint32_t* symbols, size_t n, size_t distinct, unsigned model, unsigned levels,
                           const uint32_t* const* ids, size_t* size)
{
  rws_contexts* h = calloc(1, sizeof(rws_contexts));
  if (h == NULL)
    Rf_error("rws: cannot allocate a context model");

  plan p = { levels, { 0 }, model, n, distinct, 0, VALUES, 0 };
  coding k = coding_of(&p, model);
  for (unsigned j = 0; j < levels; j++)
    k.ids[j] = ids[j];
  encode(h, &k, (uint32_t*) symbols, n);
  uint8_t* out = h->out;
  *size = h->out_size;
  h->out = NULL;
  rws_free_contexts(h);
  return out;
}
