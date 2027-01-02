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
 * A vector whose model makes more than RWS_CONTEXTS_PER_BYTE for each of
 * its coded bytes is not written, and a reader refuses it: a key of
 * distinct ids makes a context on every row for nothing (#557).
 *
 * The model follows Cleary and Witten (1984), and Moffat (1990) for the
 * escapes and for which counts go up. The range coder is Martin's (1979),
 * over 64 bits and in digits of a byte. The encodings article has the
 * references.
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

#if defined(__aarch64__)
# include <arm_neon.h>
#elif defined(__x86_64__)
# include <emmintrin.h>
#endif

/* Let the checker verify each helper's contract once across modes and levels. */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(RWS_CHECK_BOUNDS)
# define ALWAYS_INLINE inline __attribute__((always_inline))
#else
# define ALWAYS_INLINE inline
#endif

/* ---- the history of keys ---- */

/* While a key can stay in its vector, the elements of an integer or
   logical vector are its ids. A double vector's elements are folded
   only once a column is coded with the key, or the vector could change. */
typedef struct context_key {
  const uint32_t* ids RWS_POINTS_INTO(copy); /* NULL while they are still to be folded from 'lent' */
  uint32_t* copy RWS_OWNED RWS_HAS(rows); /* the ids that the history owns, or NULL */
  const void* lent RWS_HAS(rows * (ids == NULL ? 8 : 4)); /* the vector's elements, or NULL once nothing reads them */
  size_t rows RWS_AT_MOST(RWS_CONTEXT_MAX_ROWS);
  unsigned lender;     /* reader only: as in rws_source */
} context_key;

#define SAMPLE_ROWS RWS_CONTEXT_SAMPLE_ROWS

/* A context searched one entry at a time has at most this many numbers.
   One with more keeps a tree of its counts, so that neither side spends
   more than a logarithm of its numbers on a row. How a number is found
   is not part of the format: the counts are in the same order either way. */
#define SMALL 16

/* A tree can be of the counts of millions of numbers, and each row that they
   code finds one and adds to it. It has this many entries to a node, so that
   it takes few steps that wait for one another. Nodes of 32 loaded at most
   4% faster. */
#define NODE 16
#define NODE_SHIFT 4

typedef struct context {
  uint32_t n;     /* the sum of its counts */
  uint32_t kinds; /* the numbers it has seen */
  uint32_t room;
  uint32_t at;    /* its first entry in 'entries' */
  uint32_t tree;  /* one more than the first node in 'trees', or zero */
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
  slot* slots RWS_OWNED RWS_HAS(capacity);
  size_t capacity; /* a power of two, or zero */
  unsigned shift /* 64 less the bits of the capacity */
    RWS_WHERE(shift < 64 && (capacity == 0 || capacity - 1 == (0xffffffffffffffffULL >> shift)));
  size_t count;
  uint32_t stamp;
} table64;

/* Rows of a vector, with their numbers, renumbered by first use, and the
   ids of each key of as many rows at them. */
typedef struct sample {
  uint32_t* data RWS_OWNED RWS_HAS(room); /* the rows, the numbers, then each key's ids */
  size_t room;
  size_t m RWS_AT_MOST(SAMPLE_ROWS);
  uint32_t alphabet RWS_AT_MOST(SAMPLE_ROWS);
} sample;

/* What a vector is numbered by. */
enum { VALUES, STEPS, DIFFERENCES };

typedef struct plan {
  unsigned levels RWS_AT_MOST(RWS_CONTEXT_LEVELS);
  unsigned picks[RWS_CONTEXT_LEVELS]; /* zero for the row before, or a one-based key */
  unsigned model; /* the model byte, but for the transform */
  size_t rows;
  size_t distinct;
  size_t coded; /* bytes in 'out' */
  unsigned transform;
  unsigned key; /* of DIFFERENCES: the derived key, as a block names it */
  size_t margin; /* what the planned size has on top of the bytes to write */
} plan;

/* How the trials of the vectors of 'rows' elements outside data frames have
   gone. A writer goes from one length to another with the parts of one model
   and the next, and seldom comes back to one from several lengths ago. */
typedef struct loose_trials {
  size_t rows;
  rws_backoff backoff;
} loose_trials;

#define LOOSE_LENGTHS 4

typedef struct tree_space {
  uint32_t* data RWS_OWNED RWS_HAS(room);
  size_t room;
} tree_space;

struct rws_contexts {
  context_key keys[RWS_CONTEXT_KEYS]; /* newest first */
  unsigned kept RWS_AT_MOST(RWS_CONTEXT_KEYS);
  size_t used RWS_WHERE(kept > 0 || used == 0); /* the bytes of ids that they count */

  /* the model, emptied for each vector */
  context* contexts RWS_OWNED RWS_HAS(contexts_room);
  size_t n_contexts RWS_AT_MOST(RWS_CONTEXT_MAX_CONTEXTS);
  size_t contexts_room;
  size_t most_contexts; /* reader only: those the vector may make, or zero */
  table64 lookup;  /* a context's hash to its index */
  table64 members; /* a large context's index and a number to where it has the number */
  entry* entries RWS_OWNED RWS_HAS(entries_room);
  size_t n_entries;
  size_t entries_room;
  tree_space trees;
  size_t n_trees RWS_AT_MOST(SIZE_MAX / sizeof(uint32_t));
  uint32_t* plain RWS_OWNED RWS_HAS(plain_room); /* counts with no context, for each number */
  size_t plain_room;
  tree_space plain_tree;
  uint32_t* after RWS_OWNED RWS_HAS(after_room); /* one more than the first level's context after each number, or zero for none yet */
  size_t after_room;

  /* the coded bytes */
  uint8_t* out RWS_OWNED RWS_HAS(out_room);
  size_t out_size RWS_AT_MOST(out_room);
  size_t out_room;

  /* writer only: the vector being tried, and what the trial chose */
  uint32_t* symbols RWS_OWNED RWS_HAS(symbols_room); /* the numbers of the vector being coded or decoded */
  size_t symbols_room;
  uint8_t* values RWS_OWNED RWS_HAS(values_room); /* reader only: the distinct values */
  size_t values_room;
  uint32_t* firsts RWS_OWNED RWS_HAS(firsts_room); /* the row of each number's first use */
  size_t firsts_room;
  sample sample;
  sample screen;
  plan chosen;
  size_t least; /* no more than what it can code its vector to */

  /* writer only: the steps or differences being tried, and what the
     trial of the values kept while they are */
  uint8_t* transformed RWS_OWNED RWS_HAS(transformed_room);
  size_t transformed_room;
  uint8_t* kept_out RWS_OWNED RWS_HAS(kept_out_room);
  size_t kept_out_room;
  uint32_t* kept_firsts RWS_OWNED RWS_HAS(kept_firsts_room);
  size_t kept_firsts_room;

  /* writer only: see rws_loose_due() */
  loose_trials loose[LOOSE_LENGTHS]; /* the length seen last first */
  bool outside; /* whether the vector being written is one of those */
  bool tried;   /* whether a sample of it was coded */
  bool won;

  struct tally* tally RWS_OWNED; /* writer only: see tally_bits() */
  size_t tallied;      /* the rows of the longest column that it was for */
  size_t released;     /* for tests: the bytes of the arrays that kept_array() freed */
};

static void* grow(void* data, size_t* room, size_t needed, size_t size)
{
  if (needed <= *room)
    return data;

  size_t capacity = *room ? *room : 64;
  while (capacity < needed) {
    if (capacity > SIZE_MAX / 2)
      rws_no_memory("rws: cannot allocate a context model");
    capacity *= 2;
  }
  if (capacity > SIZE_MAX / size)
    rws_no_memory("rws: cannot allocate a context model");
  void* grown = realloc(data, capacity * size);
  if (grown == NULL)
    rws_no_memory("rws: cannot allocate a context model");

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

  for (unsigned j = 0; j < h->kept; j++)
    rws_drop_copy(h->keys[j].copy);
  free(h->contexts);
  free_table(&h->lookup);
  free_table(&h->members);
  free(h->entries);
  free(h->trees.data);
  free(h->plain);
  free(h->plain_tree.data);
  free(h->after);
  free(h->out);
  free(h->symbols);
  free(h->values);
  free(h->firsts);
  free(h->sample.data);
  free(h->screen.data);
  free(h->transformed);
  free(h->kept_out);
  free(h->kept_firsts);
  free(h->tally);
  free(h);
}

/* What is held of the arrays that rws_trim_contexts() frees. */
static size_t work_bytes(const rws_contexts* h)
{
  return h->out_room + h->transformed_room + h->kept_out_room +
         (h->symbols_room + h->firsts_room + h->kept_firsts_room + h->plain_room + h->plain_tree.room +
          h->after_room + h->sample.room + h->screen.room) * sizeof(uint32_t);
}

void rws_context_space(const rws_contexts* h, size_t* released, size_t* held, bool* counts)
{
  *released = h != NULL ? h->released : 0;
  *held = h != NULL ? work_bytes(h) : 0;
  *counts = h != NULL && h->tally != NULL;
}

/* An array of the trials, or NULL once it is freed for being past what
   the writer keeps between two objects. */
static void* kept_array(void* data, size_t* room, size_t size, size_t* released)
{
  if (*room * size <= RWS_WORK_KEEP)
    return data;

  free(data);
  *released += *room * size;
  *room = 0;
  return NULL;
}

/* Only steps and differences need these arrays. A column that tried
   neither gives them back rather than hold them beside what the columns
   after it take. */
static void trim_steps(rws_contexts* h)
{
  h->transformed = kept_array(h->transformed, &h->transformed_room, 1, &h->released);
  h->kept_out = kept_array(h->kept_out, &h->kept_out_room, 1, &h->released);
  h->kept_firsts = kept_array(h->kept_firsts, &h->kept_firsts_room, sizeof(uint32_t), &h->released);
}

void rws_trim_contexts(rws_contexts* h)
{
  if (h == NULL)
    return;

  trim_steps(h);

  /* The counts of a sample take the same megabytes for a table of any
     length. Taking them again for each of hundreds of short tables cost a
     tenth of the save. */
  if (h->tallied > SAMPLE_ROWS) {
    free(h->tally);
    h->tally = NULL;
    h->tallied = 0;
  }
  h->out_size = 0;
  h->out = kept_array(h->out, &h->out_room, 1, &h->released);
  h->symbols = kept_array(h->symbols, &h->symbols_room, sizeof(uint32_t), &h->released);
  h->firsts = kept_array(h->firsts, &h->firsts_room, sizeof(uint32_t), &h->released);
  h->plain = kept_array(h->plain, &h->plain_room, sizeof(uint32_t), &h->released);
  h->plain_tree.data = kept_array(h->plain_tree.data, &h->plain_tree.room, sizeof(uint32_t), &h->released);
  h->after = kept_array(h->after, &h->after_room, sizeof(uint32_t), &h->released);
  h->sample.data = kept_array(h->sample.data, &h->sample.room, sizeof(uint32_t), &h->released);
  h->screen.data = kept_array(h->screen.data, &h->screen.room, sizeof(uint32_t), &h->released);
}

static rws_contexts* contexts_of(rws_histories* histories)
{
  if (histories->contexts == NULL) {
    histories->contexts = calloc(1, sizeof(rws_contexts));
    if (histories->contexts == NULL)
      rws_no_memory("rws: cannot allocate the history of context keys");
  }
  return histories->contexts;
}

RWS_REQUIRES(h->kept > 0)
static void drop_oldest(rws_histories* histories, rws_contexts* h)
{
  unsigned kept = h->kept - 1;
  context_key* oldest = &h->keys[kept];
  h->used = kept ? h->used - oldest->rows * sizeof(uint32_t) : 0;
  h->kept = kept;
  rws_release_lender(histories, &oldest->lender);
  rws_unshare_indices(histories, oldest->copy);
  rws_drop_whole_copy(histories, oldest->copy);
}

/* Make room for a key of 'rows' ids, and make it the newest. What it
   counts is the same whoever holds the ids, as a reader has to push out
   the same keys. */
RWS_REQUIRES(rows <= RWS_CONTEXT_MAX_ROWS) RWS_ENSURES(result->rows == rows)
static context_key* push_key(rws_histories* histories, size_t rows)
{
  rws_contexts* h = contexts_of(histories);
  size_t bytes = rows * sizeof(uint32_t);
  while (h->kept >= RWS_CONTEXT_KEYS || h->used > RWS_CONTEXT_BUDGET - bytes) {
    RWS_BOUND(h->kept > 0 || h->used + bytes <= RWS_CONTEXT_BUDGET);
    drop_oldest(histories, h);
  }

  unsigned kept = h->kept;
  memmove(h->keys + 1, h->keys, kept * sizeof(context_key));
  h->keys[0] = (context_key) { .rows = rows };
  h->kept = kept + 1;
  h->used += bytes;
  return &h->keys[0];
}

/* The ids of a key for the history to own, still to be filled in. */
RWS_RETURNS(key->rows) RWS_PRESERVES(key, rows)
static uint32_t* own_ids(context_key* key)
{
  uint32_t* ids = rws_own_copy(key->rows * sizeof(uint32_t));
  key->copy = ids;
  key->lent = NULL;
  key->ids = ids;
  return ids;
}

RWS_REQUIRES(i < RWS_CONTEXT_MAX_ROWS) RWS_TAKES(doubles, 8 * (i + 1))
static inline uint32_t fold(const void* doubles, size_t i)
{
  uint64_t bits;
  memcpy(&bits, (const uint8_t*) doubles + 8 * i, 8);
  return (uint32_t) bits ^ (uint32_t) (bits >> 32);
}

/* Have the history own the ids of a key that is a vector's elements. */
RWS_PRESERVES(key, rows)
static void keep_ids(rws_histories* histories, context_key* key)
{
  const void* lent = key->lent;
  if (key->ids == NULL) {
    uint32_t* ids = own_ids(key);
    for (size_t i = 0; i < key->rows; i++)
      ids[i] = fold(lent, i);
    histories->copied += key->rows * sizeof(uint32_t);
  } else {
    key->copy = rws_copy_lent(histories, lent, key->rows * sizeof(uint32_t));
    key->lent = NULL;
    key->ids = key->copy;
  }
  rws_release_lender(histories, &key->lender);
}

/* The ids of a key, made now if they were still to be folded. */
static const uint32_t* key_ids(rws_histories* histories, context_key* key)
{
  if (key->ids == NULL)
    keep_ids(histories, key);
  return key->ids;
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
 *
 * 'stays' says that 'data' is as it is until a writer's next callback, as
 * what rws_remember_literal() borrows is: the key is then those elements
 * until rws_snapshot_contexts(). A reader supplies 'vector' to hold
 * while the key points into it.
 */
RWS_CONSTANT(RWS_REAL)
RWS_CONSTANT(RWS_INT)
RWS_CONSTANT(RWS_LGL)
RWS_REQUIRES(n <= R_XLEN_T_MAX)
RWS_TAKES(
  data,
  n * (4 * (kind == RWS_VALUE(RWS_LGL) || kind == RWS_VALUE(RWS_INT)) + 8 * (kind == RWS_VALUE(RWS_REAL)))
)
void rws_remember_context(
  rws_histories* histories,
  uint8_t kind,
  const void* data,
  size_t n,
  bool stays,
  SEXP vector
) {
  if (!histories->context_keys || !key_rows(n) || (kind != RWS_LGL && kind != RWS_INT && kind != RWS_REAL))
    return;

  context_key* key = push_key(histories, n);
  key->ids = kind == RWS_REAL ? NULL : data;
  key->lent = data;
  if (histories->lenders)
    rws_hold_lender(histories, &key->lender, vector);
  else if (!stays || !histories->borrow)
    keep_ids(histories, key);
}

/* Before other code can change the vectors that the keys are still
   made of, or drop them. */
void rws_snapshot_contexts(rws_histories* histories)
{
  rws_contexts* h = histories->contexts;
  if (h == NULL)
    return;

  for (unsigned j = 0; j < h->kept; j++) {
    context_key* key = &h->keys[j];
    if (key->lent != NULL)
      keep_ids(histories, key);
  }
}

/* For the reader's tests of which vectors it holds. */
unsigned rws_context_lender(const rws_contexts* h, unsigned i, const void** data)
{
  if (h == NULL || i >= h->kept)
    return 0;

  const context_key* key = &h->keys[i];
  *data = key->lent;
  return key->lender;
}

/* The indices of an ordinary string dictionary, 'count' from 'start' of
   'n'. The first piece makes the key. */
RWS_TAKES(indices, count * 4) RWS_REQUIRES(start + count <= n)
RWS_REQUIRES(n <= R_XLEN_T_MAX) RWS_RETURNS(n * 4)
void* rws_remember_context_indices(rws_histories* histories, const void* indices, size_t n, size_t start, size_t count)
{
  if (!histories->context_keys || !key_rows(n))
    return NULL;

  RWS_TRUSTED_BOUND(
    start == 0 || histories->contexts->keys[0].rows == n,
    "the newest key is the one that the first piece of these indices made"
  );
  uint32_t* ids = start == 0 ? own_ids(push_key(histories, n)) : histories->contexts->keys[0].copy;
  memcpy(ids + start, indices, count * sizeof(uint32_t));
  return ids;
}

/* ---- tables ---- */

/* fmix64() of Austin Appleby's MurmurHash3, which is in the public domain. */
static uint64_t mix(uint64_t x)
{
  x ^= x >> 33;
  x *= UINT64_C(0xff51afd7ed558ccd);
  x ^= x >> 33;
  x *= UINT64_C(0xc4ceb9fe1a85ec53);
  x ^= x >> 33;
  return x;
}

RWS_PRESERVES(t, capacity)
static void empty_table(table64* t)
{
  t->count = 0;
  if (++t->stamp == 0) {
    for (size_t i = 0; i < t->capacity; i++)
      t->slots[i].stamp = 0;
    t->stamp = 1;
  }
}

RWS_REQUIRES(t->capacity > 0) RWS_RETURNS(1)
static slot* probe(const table64* t, uint64_t key)
{
  size_t mask = t->capacity - 1;
  size_t i = rws_value_slot(key, t->shift);
  RWS_BOUND(i <= mask);
  while (t->slots[i].stamp == t->stamp && t->slots[i].key != key)
    i = (i + 1) & mask;
  return &t->slots[i];
}

RWS_ENSURES(t->capacity > 0)
static void grow_table(table64* t)
{
  /* Ten bits for the first 1024 slots, then one more on each doubling. */
  unsigned shift = t->capacity ? t->shift - 1 : 64 - 10;
  size_t capacity = rws_slot_capacity(shift, sizeof(slot));
  slot* slots = calloc(capacity, sizeof(slot));
  if (slots == NULL)
    rws_no_memory("rws: cannot allocate a context model");

  size_t previous = t->capacity;
  slot* old = t->slots;
  uint32_t stamp = t->stamp;
  t->capacity = capacity;
  t->shift = shift;
  t->slots = slots;
  t->stamp = 1;
  for (size_t i = 0; i < previous; i++) {
    if (old[i].stamp != stamp)
      continue;
    slot* at = probe(t, old[i].key);
    *at = (slot) { old[i].key, old[i].value, 1 };
  }
  free(old);
}

/* Where 'key' is, or NULL; with 'insert', where it goes if it is not. A
   table of 16-byte slots can take more than the rest of a model, so it is
   let fill to three quarters before it doubles (#781). */
RWS_TAKES(inserted, 1) RWS_RETURNS(1)
static uint32_t* find(table64* t, uint64_t key, bool insert, bool* inserted)
{
  if (insert && (t->count + 1) * 4 > t->capacity * 3)
    grow_table(t);
  if (t->capacity == 0)
    return NULL;

  slot* at = probe(t, key);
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

/*
 * A tree sums the counts of up to 'room' numbers, in levels of nodes of NODE
 * entries. An entry of the last level is a number, and one of a level above
 * is a node of the level below it. Each holds the counts of those before it
 * in its node. The levels follow one another from the first, of one node.
 * An entry of a level is 1 << 'shift' numbers.
 *
 * Numbers are in order of first use, so those not used yet come after all
 * that are. A tree starts with each number counted once, which no sum up to
 * a number in use tells from what it was, and the first use of a number
 * leaves the tree as it is.
 */

static ALWAYS_INLINE unsigned top_shift(uint32_t room)
{
  unsigned shift = 0;
#if defined(__GNUC__) || defined(__clang__)
  shift = (31 - (unsigned) __builtin_clz((room - 1) | 1)) / NODE_SHIFT * NODE_SHIFT;
#else
  while ((room - 1) >> shift >= NODE)
    shift += NODE_SHIFT;
#endif
  return shift;
}

/* How many nodes a level takes, including a partial last one. */
static ALWAYS_INLINE size_t level_nodes(uint32_t room, unsigned shift)
{
  return (size_t) ((room - 1) >> shift >> NODE_SHIFT) + 1;
}

/* Count 'index' once more before each later entry of its node. */
RWS_TAKES(node, NODE)
static ALWAYS_INLINE void node_add(uint32_t* node, uint32_t index)
{
  uint32_t at = index % NODE;
  static const uint32_t after[2 * NODE] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
  };
  const uint32_t* mask = after;
  const uint32_t* more = mask + NODE - 1 - at;
#if defined(__aarch64__)
  for (unsigned j = 0; j < NODE; j += 4)
    vst1q_u32(node + j, vaddq_u32(vld1q_u32(node + j), vld1q_u32(more + j)));
#elif defined(__x86_64__)
  for (unsigned j = 0; j < NODE; j += 4) {
    __m128i sums = _mm_loadu_si128((const __m128i*) (node + j));
    __m128i added = _mm_loadu_si128((const __m128i*) (more + j));
    _mm_storeu_si128((__m128i*) (node + j), _mm_add_epi32(sums, added));
  }
#else
  for (unsigned j = 0; j < NODE; j++)
    node[j] += more[j];
#endif
}

/* The last entry with no more than 'q' before it. The first has none. */
RWS_TAKES(node, NODE)
static ALWAYS_INLINE uint32_t node_find(const uint32_t* node, uint32_t q)
{
#if defined(__aarch64__)
  uint32x4_t most = vdupq_n_u32(q);
  uint32x4_t low = vaddq_u32(vcleq_u32(vld1q_u32(node), most), vcleq_u32(vld1q_u32(node + 4), most));
  uint32x4_t high = vaddq_u32(vcleq_u32(vld1q_u32(node + 8), most), vcleq_u32(vld1q_u32(node + 12), most));
  return 0 - vaddvq_u32(vaddq_u32(low, high)) - 1;
#elif defined(__x86_64__)
  /* as signed numbers, which rows are few enough for */
  __m128i most = _mm_set1_epi32((int) q);
  __m128i sum = _mm_setzero_si128();
  for (unsigned j = 0; j < NODE; j += 4)
    sum = _mm_add_epi32(sum, _mm_cmpgt_epi32(_mm_loadu_si128((const __m128i*) (node + j)), most));
  sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, _MM_SHUFFLE(1, 0, 3, 2)));
  sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, _MM_SHUFFLE(2, 3, 0, 1)));
  return (uint32_t) (NODE - 1 + _mm_cvtsi128_si32(sum));
#else
  uint32_t entries = 0;
  for (unsigned j = 0; j < NODE; j++)
    entries += node[j] <= q;
  return entries - 1;
#endif
}

/* Traversals count in whole nodes. Only form a pointer once the full
   node, including the padding at the end of a level, fits. */
RWS_RETURNS(NODE)
static ALWAYS_INLINE uint32_t* tree_node(const tree_space* space, size_t index)
{
  if (RWS_UNLIKELY(index >= space->room / NODE))
    rws_error("rws: internal error: context tree exceeds its allocation");
  return space->data + index * NODE;
}

/* Each number counted once. The sums are added up because MSVC 19.51 and
   19.52 get 'j << shift' and 'j * step' wrong in the last entry of a node,
   which they make 15 << 15 at any shift. The test of a coded column in
   tests/embed fails if they do. */
RWS_TAKES(tree, size) RWS_REQUIRES(size % NODE == 0)
static ALWAYS_INLINE void start_level(uint32_t* tree, size_t size, uint32_t step)
{
  for (size_t i = 0; i < size; i += NODE) {
    uint32_t sum = 0;
    for (uint32_t j = 0; j < NODE; j++) {
      tree[i + j] = sum;
      sum += step;
    }
  }
}

RWS_TAKES(tree, nodes * NODE) RWS_REQUIRES(index / NODE < nodes)
static ALWAYS_INLINE void node_add_many(uint32_t* tree, uint32_t index, uint32_t n RWS_GHOST(, size_t nodes))
{
  uint32_t* node = tree + index / NODE * NODE;
  uint32_t at = index % NODE;
  for (uint32_t j = at + 1; j < NODE; j++)
    node[j] += n;
}

/* Add up the lengths of the levels, at most eight for a uint32_t, and
   allocate all of them at the last one. On the way back set up each
   level, adding the counts of any entries the old tree had. */
RWS_TAKES(e, kinds) RWS_REQUIRES(kinds <= room && shift < 32 && shift % NODE_SHIFT == 0)
RWS_REQUIRES(first <= SIZE_MAX / sizeof(uint32_t))
RWS_ENSURES(result >= first && result <= space->room && result <= SIZE_MAX / sizeof(uint32_t))
static size_t start_tree(
  tree_space* space,
  size_t first,
  uint32_t room,
  unsigned shift,
  const entry* e,
  uint32_t kinds
) {
  size_t size = level_nodes(room, shift) * NODE;
  size_t end = first + size;
  if (end < first || end > SIZE_MAX / sizeof(uint32_t))
    rws_no_memory("rws: cannot allocate a context model");
  if (shift != 0)
    end = start_tree(space, end, room, shift - NODE_SHIFT, e, kinds);
  else
    space->data = grow(space->data, &space->room, end, sizeof(uint32_t));

  RWS_BOUND(space->room >= first + size);
  uint32_t* tree = space->data + first;
  start_level(tree, size, UINT32_C(1) << shift);
  for (uint32_t j = 0; j < kinds; j++)
    node_add_many(tree, j >> shift, e[j].count - 1 RWS_GHOST(, size / NODE));
  return end;
}

/* What the counts of the numbers before 'at' add up to. When encoding
   a number without a context, add to its count on the same pass. */
RWS_REQUIRES(at < room)
static ALWAYS_INLINE uint64_t tree_before(
  const tree_space* space,
  size_t first,
  uint32_t room,
  uint32_t at,
  bool add
) {
  uint64_t sum = 0;
  for (unsigned shift = top_shift(room);; shift -= NODE_SHIFT) {
    uint32_t index = at >> shift;
    uint32_t* node = tree_node(space, first + index / NODE);
    sum += node[index % NODE];
    if (add)
      node_add(node, index);
    if (shift == 0)
      return sum;
    first += level_nodes(room, shift);
  }
}

/* The number whose counts cover 'q', which is below what they add up to,
   and in '*before' what comes before it. */
static ALWAYS_INLINE uint32_t tree_find(const tree_space* space, size_t first, uint32_t room, uint64_t q, uint64_t* before)
{
  uint32_t at = 0;
  uint32_t left = (uint32_t) q;
  for (unsigned shift = top_shift(room);; shift -= NODE_SHIFT) {
    const uint32_t* node = tree_node(space, first + at);
    at = at * NODE + node_find(node, left);
    left -= node[at % NODE];
    if (shift == 0)
      break;
    first += level_nodes(room, shift);
  }
  *before = q - left;
  return at;
}

/* ---- the model ---- */

RWS_ENSURES(h->plain_room > alphabet)
static void empty_model(rws_contexts* h, uint32_t alphabet)
{
  h->n_contexts = 0;
  h->n_entries = 0;
  h->n_trees = 0;
  empty_table(&h->lookup);
  empty_table(&h->members);

  h->plain = grow(h->plain, &h->plain_room, (size_t) alphabet + 1, sizeof(uint32_t));
  memset(h->plain, 0, ((size_t) alphabet + 1) * sizeof(uint32_t));
  start_tree(&h->plain_tree, 0, alphabet, top_shift(alphabet), NULL, 0);
}

/* The index of a new context, or UINT32_MAX if there is no room for it. */
static RWS_NOINLINE uint32_t add_context(rws_contexts* h)
{
  if (h->n_contexts == RWS_CONTEXT_MAX_CONTEXTS)
    return UINT32_MAX;
  if (h->most_contexts != 0 && h->n_contexts == h->most_contexts)
    rws_corrupt("invalid coded column");

  h->contexts = grow(h->contexts, &h->contexts_room, h->n_contexts + 1, sizeof(context));
  h->contexts[h->n_contexts] = (context) { 0 };
  return (uint32_t) h->n_contexts++;
}

/* context_for() of a key the model has no context for yet. */
static RWS_NOINLINE uint32_t new_context(rws_contexts* h, uint64_t key)
{
  uint32_t index = add_context(h);
  if (index != UINT32_MAX) {
    bool inserted;
    *find(&h->lookup, key, true, &inserted) = index;
  }
  return index;
}

/* The index of the context a key names, made if it is new, or UINT32_MAX
   if there is no room for another. */
static ALWAYS_INLINE uint32_t context_for(rws_contexts* h, uint64_t key)
{
  const table64* t = &h->lookup;
  if (t->capacity) {
    const slot* at = probe(t, key);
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
RWS_REQUIRES(c->at + c->kinds <= h->entries_room)
RWS_STEADY(c) RWS_RETURNS_AT_MOST(c->kinds)
RWS_PRESERVES(h, n_entries)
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
  RWS_TRUSTED_BOUND(at == NULL || *at < c->kinds, "members stores the position of an entry of this context");
  return at ? *at : c->kinds;
}

/* What the counts before entry 'j' of 'c' add up to. */
RWS_REQUIRES(c->at + c->kinds <= h->entries_room && j < c->kinds && c->kinds <= c->room)
static uint64_t before(const rws_contexts* h, const context* c, uint32_t j)
{
  if (c->tree)
    return tree_before(&h->trees, c->tree - 1, c->room, j, false);

  const entry* e = h->entries + c->at;
  uint64_t sum = 0;
  for (uint32_t i = 0; i < j; i++)
    sum += e[i].count;
  return sum;
}

/* The entry of 'c' whose counts cover 'q', which is below c->n, and in
   '*start' the sum of those before it. */
RWS_REQUIRES(c->at + c->kinds <= h->entries_room && c->kinds > 0)
RWS_ENSURES(result < c->kinds)
static uint32_t covering(const rws_contexts* h, const context* c, uint64_t q, uint64_t* start)
{
  if (c->tree) {
    uint32_t found = tree_find(&h->trees, c->tree - 1, c->room, q, start);
    RWS_TRUSTED_BOUND(found < c->kinds, "q is below the total over the first c->kinds entries of the tree");
    return found;
  }

  uint64_t sum = 0;
  uint32_t j = 0;
  const entry* e = h->entries + c->at;
  while (j + 1 < c->kinds && sum + e[j].count <= q)
    sum += e[j++].count;
  *start = sum;
  return j;
}

/* Copy the entries at 'at' to a fresh slice at the end. */
RWS_REQUIRES(at + kinds <= h->n_entries && h->n_entries <= h->entries_room)
RWS_REQUIRES(kinds < room && h->n_entries <= UINT32_MAX)
RWS_ENSURES(result + room == h->n_entries && h->n_entries <= h->entries_room)
static uint32_t move_entries(rws_contexts* h, uint32_t at, uint32_t kinds, uint32_t room)
{
  size_t next = h->n_entries;
  h->entries = grow(h->entries, &h->entries_room, next + room, sizeof(entry));
  memcpy(h->entries + next, h->entries + at, kinds * sizeof(entry));
  h->n_entries = next + room;
  return (uint32_t) next;
}

/* The first time a context outgrows a linear search, enter its numbers
   in the table as if each were new. */
RWS_TAKES(e, kinds)
static void add_members(rws_contexts* h, const context* c, const entry* e, uint32_t kinds)
{
  for (uint32_t j = 0; j < kinds; j++) {
    bool inserted;
    *find(&h->members, member_key(h, c, e[j].symbol), true, &inserted) = j;
  }
}

/* Give 'c' room for another entry. Past SMALL, with 'members', it finds
   its numbers by h->members, and with 'trees', sums its counts with a tree. */
RWS_REQUIRES(c->kinds <= c->room && c->room <= UINT32_MAX / 2)
RWS_REQUIRES(c->at + c->room <= h->n_entries && h->n_entries <= h->entries_room)
RWS_REQUIRES(h->n_entries <= UINT32_MAX)
RWS_PRESERVES(c, kinds)
RWS_ENSURES(c->kinds < c->room && c->at + c->room <= h->entries_room)
static RWS_NOINLINE void make_room(rws_contexts* h, context* c, bool members, bool trees)
{
  if (c->kinds < c->room)
    return;

  uint32_t kinds = c->kinds;
  uint32_t room = c->room ? 2 * c->room : 2;
  c->at = move_entries(h, c->at, kinds, room);
  c->room = room;
  if (room <= SMALL)
    return;

  const entry* e = h->entries + c->at;
  if (members && room / 2 <= SMALL)
    add_members(h, c, e, kinds);
  if (!trees)
    return;

  /* a tree over the new room, and the entries it now covers */
  c->tree = (uint32_t) (h->n_trees / NODE) + 1;
  h->n_trees = start_tree(&h->trees, h->n_trees, room, top_shift(room), e, kinds);
}

/* One more of entry 'j' of 'c', which is c->kinds for a number it has not seen. */
RWS_REQUIRES(c->kinds <= c->room && c->room <= UINT32_MAX / 2 && j <= c->kinds)
RWS_REQUIRES(c->at + c->room <= h->n_entries && h->n_entries <= h->entries_room)
RWS_REQUIRES(h->n_entries <= UINT32_MAX)
static ALWAYS_INLINE void count(rws_contexts* h, context* c, uint32_t j, uint32_t symbol, bool members, bool trees)
{
  if (j == c->kinds) {
    make_room(h, c, members, trees);
    h->entries[c->at + j] = (entry) { symbol, 1 };
    c->kinds++;
    c->n++;
    if (members && c->room > SMALL) {
      bool inserted;
      *find(&h->members, member_key(h, c, symbol), true, &inserted) = j;
    }
    return;
  }

  h->entries[c->at + j].count++;
  c->n++;
  if (c->tree)
    tree_before(&h->trees, c->tree - 1, c->room, j, true);
}

/* ---- the range coder ---- */

/* The bytes so far are a number, and 'low' its next eight digits in base
   256. What follows adds less than 'range' to it, so that it can still
   carry into the bytes, which are all in h->out until a column is done.
   The decoder has only the difference between the number it reads and the
   encoder's: 'code', which is below 'range' in the bytes of an encoder,
   and narrow_by() refuses any others. Both add a digit whenever 'range'
   has room for one. */
#define DIGIT_ROOM (UINT64_C(1) << 56)

enum { COUNT, ENCODE, DECODE };

typedef struct coder {
  int mode;
  uint64_t low;
  uint64_t range;
  uint64_t code;
  const uint8_t* in RWS_HAS(in_size);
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

  /* whose column it is, for look(), or neither for a sample */
  rws_writer* writer;
  bool reader;
} coder;

/* A pass over a column looks for an interrupt each time it has gone
   through this many rows: one of RWS_CONTEXT_MAX_ROWS takes seconds. */
#define LOOK_ROWS ((size_t) 1 << 20)

/* A reader's rows count toward its other looks only once they are all
   decoded: see rws_read_context_symbols(). */
static RWS_NOINLINE void look(const coder* c)
{
  if (c->writer != NULL)
    rws_writer_poll(c->writer);
  if (c->reader) {
    RWS_TRUSTED("a reader's column has no writer");
    R_CheckUserInterrupt();
  }
}

static coder counter(double limit)
{
  coder c = { COUNT, 0, ~UINT64_C(0), 0, NULL, 0, 0, 1, 1, 0, limit };
  return c;
}

static coder encoder(rws_writer* w)
{
  coder c = { ENCODE, 0, ~UINT64_C(0), 0, NULL, 0, 0, 1, 1, 0, INFINITY, w };
  return c;
}

static double counted_bits(const coder* c)
{
  return (double) c->scale + log2(c->totals / c->sizes);
}

RWS_REQUIRES(h->out_size <= h->out_room) RWS_ENSURES(h->out_size <= h->out_room)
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

/* One more in the bytes written. The number is below one with as many
   digits, so that a byte with room for the carry is always there. */
RWS_REQUIRES(h->out_size <= h->out_room)
static RWS_NOINLINE void carry(rws_contexts* h)
{
  size_t i = h->out_size;
  while (i > 0) {
    if (++h->out[--i] != 0)
      return;
  }
  rws_error("rws: internal error: carry past the start of a coded column");
}

#if defined(__GNUC__) || defined(__clang__)
# define SHIFTS_AT_ONCE 1
#endif

/* Add digits until 'range' has no room for another. A number can take none
   of them, one or more, whatever those before it took: a loop would have the
   processor guess wrong for many rows. */
RWS_CONSTANT(ENCODE)
RWS_REQUIRES(mode != RWS_VALUE(ENCODE) || h->out_size <= h->out_room)
static ALWAYS_INLINE void add_digits(rws_contexts* h, coder* c, int mode)
{
#ifdef SHIFTS_AT_ONCE
  unsigned digits = (unsigned) __builtin_clzll(c->range | 1) / 8;
  uint64_t next;
  if (mode == ENCODE) {
    if (h->out_room - h->out_size < sizeof(next))
      h->out = grow(h->out, &h->out_room, h->out_size + sizeof(next), 1);
    next = __builtin_bswap64(c->low);
    memcpy(h->out + h->out_size, &next, sizeof(next));
    RWS_BOUND(digits < sizeof(next));
    h->out_size += digits;
    RWS_BOUND(h->out_size <= h->out_room);
    c->low <<= 8 * digits;
    c->range <<= 8 * digits;
    return;
  }
  RWS_TRUSTED_BOUND(
    c->at <= SIZE_MAX - sizeof(next),
    "a row takes fewer than 32 bytes, and a column has at most RWS_CONTEXT_MAX_ROWS"
  );
  if (c->at + sizeof(next) <= c->in_size) {
    memcpy(&next, c->in + c->at, sizeof(next));
    next = __builtin_bswap64(next);
    c->at += digits;
    c->code = (c->code << (8 * digits)) | (next >> 1 >> (63 - 8 * digits));
    c->range <<= 8 * digits;
    return;
  }
#endif
  while (c->range < DIGIT_ROOM) {
    if (mode == ENCODE) {
      put(h, (uint8_t) (c->low >> 56));
      c->low <<= 8;
    } else {
      c->code = (c->code << 8) | take(c);
    }
    c->range <<= 8;
  }
}

/* Narrow to [start, start + size) of a total whose share of the range
   is 'unit'. */
static ALWAYS_INLINE void narrow_by(rws_contexts* h, coder* c, int mode, uint64_t start, uint64_t size, uint64_t unit)
{
  uint64_t below = start * unit;
  c->range = size * unit;
  if (mode == ENCODE) {
    c->low += below;
    if (c->low < below)
      carry(h);
  } else {
    /* What 'code' is over the range by would leave it with the digits
       that follow, and the bytes read as an encoder's of this part. */
    c->code -= below;
    if (c->code >= c->range)
      rws_corrupt("invalid coded column");
  }
  add_digits(h, c, mode);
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

/* Whether the decoder is past the first 'counted' of a total whose share of
   the range is 'unit', and so at an escape. The range can have a little
   left past the total, which no encoder uses: a number there counts as an
   escape or, without one, as in the last part, and narrow_by() refuses it
   as past that. This spares an escape the division that finds a number. */
static ALWAYS_INLINE bool past(const coder* c, uint64_t counted, uint64_t unit)
{
  return c->code >= counted * unit;
}

/* ---- coding a vector ---- */

typedef struct coding {
  const uint32_t* ids[RWS_CONTEXT_LEVELS]; /* NULL for the row before */
  unsigned levels RWS_AT_MOST(RWS_CONTEXT_LEVELS);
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
RWS_REQUIRES(fixed <= RWS_CONTEXT_LEVELS && first <= n)
RWS_TAKES(ahead, AHEAD_ROWS) RWS_TAKES(hashes, AHEAD_ROWS)
static ALWAYS_INLINE void find_ahead(rws_contexts* h, const coding* k, size_t first, size_t n, unsigned fixed,
                                     uint32_t (*ahead)[RWS_CONTEXT_LEVELS], uint64_t* hashes)
{
  size_t rows = n - first < AHEAD_ROWS ? n - first : AHEAD_ROWS;
  for (size_t r = 0; r < rows; r++) {
    RWS_BOUND(RWS_ROOM(ahead[r]) >= sizeof(ahead[r]));
    uint64_t hash = ROOT_HASH;
    for (unsigned j = 0; j < fixed; j++) {
      const uint32_t* ids = k->ids[j];
      RWS_TRUSTED_BOUND(RWS_ROOM(ids) / 4 >= n, "each context key has the column's number of rows");
      hash = extend(hash, UINT64_C(1) << 32 | ids[first + r]);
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
RWS_TAKES(symbols, n) RWS_REQUIRES(levels <= RWS_CONTEXT_LEVELS)
static ALWAYS_INLINE double run_levels(rws_contexts* h, const coding* k, uint32_t* symbols, size_t n, coder* c,
                                       int mode, unsigned levels)
{
  /* Only the decoder sums counts by position, and only the encoder and
     the updates of levels that did not code a number find it by value. */
  bool trees = mode != COUNT;
  bool members = mode != DECODE || k->all_levels;
  uint32_t alphabet = k->alphabet;
  empty_model(h, alphabet);
  uint32_t* plain = h->plain;
  uint64_t weight = k->weight;
  unsigned shift = weight == 1 ? 0 : weight == 2 ? 1 : 2;
  uint64_t plain_n = 0;
  uint32_t plain_kinds = 0;
  struct last_symbols {
    RWS_GHOST(uint32_t limit;)
    uint32_t previous RWS_AT_MOST(limit); /* one more than the number of the row before */
    uint32_t most RWS_WHERE(most == 0 || most < limit); /* DECODE: the most frequent number with no context */
  } last = { RWS_GHOST(alphabet,) 0, 0 };

  /* The contexts of the levels before the first with the row before are
     found AHEAD_ROWS rows at a time, before those of the levels from it,
     out of the order of the rows. That changes which contexts the model
     makes only once it has made as many as it can, which takes more than
     RWS_CONTEXT_MAX_CONTEXTS rows times levels. */
  bool follows = levels > 0 && k->ids[0] == NULL;
  unsigned fixed = 0;

  /* With the row before as the first level, the number in it is all that
     names the context. The decoder cannot look for that any sooner than it
     has the number, so it is kept by number and takes no search. */
  uint32_t* after = NULL;
  if (follows) {
    h->after = grow(h->after, &h->after_room, (size_t) alphabet + 1, sizeof(uint32_t));
    after = h->after;
    memset(after, 0, ((size_t) alphabet + 1) * sizeof(uint32_t));
  } else {
    while (fixed < levels && k->ids[fixed] != NULL)
      fixed++;
    if (fixed < levels && (uint64_t) n * levels > RWS_CONTEXT_MAX_CONTEXTS)
      fixed = 0;
  }

  uint32_t ahead[AHEAD_ROWS][RWS_CONTEXT_LEVELS];
  uint64_t hashes[AHEAD_ROWS];

  for (size_t i = 0; i < n; i++) {
    uint32_t previous = last.previous;
    uint32_t most = last.most;
    size_t r = i % AHEAD_ROWS;
    if (r == 0) {
      if (i % LOOK_ROWS == 0 && i != 0)
        look(c);
      find_ahead(h, k, i, n, fixed, ahead, hashes);
    }

    /* as indices first: making a context can move the others */
    uint32_t* index = ahead[r];
    uint64_t hash = hashes[r];
    unsigned next = fixed;
    if (follows) {
      hash = extend(hash, previous);
      /* one level leaves nothing that would find it in the table */
      if (after[previous] == 0)
        after[previous] = (levels == 1 ? add_context(h) : context_for(h, hash)) + 1;
      index[next++] = after[previous] - 1;
    }
    for (unsigned j = next; j < levels; j++) {
      const uint32_t* ids = k->ids[j];
      RWS_GHOST(if (ids != NULL) {
        RWS_TRUSTED_BOUND(RWS_ROOM(ids) / 4 >= n, "each context key has the column's number of rows");
      })
      uint64_t part = ids ? (UINT64_C(1) << 32 | ids[i]) : previous;
      hash = extend(hash, part);
      index[j] = context_for(h, hash);
    }
    context* chain[RWS_CONTEXT_LEVELS];
    for (unsigned j = 0; j < levels; j++)
      chain[j] = index[j] == UINT32_MAX ? NULL : &h->contexts[index[j]];

    /* Where each context from the one that coded the number up has it.
       Each one that is read below was set in the loop that follows, which
       gcc 10 to 13 do not see: they warn without the zeros. */
    uint32_t found[RWS_CONTEXT_LEVELS] = { 0 };

    /* the level that coded the number, zero for the counts with no
       context, and -1 for a new number */
    int level = -2;
    uint32_t symbol = mode == DECODE ? 0 : symbols[i];
    for (int j = (int) levels - 1; j >= 0 && level == -2; j--) {
      context* x = chain[j];
      if (x == NULL)
        continue;
      RWS_TRUSTED_BOUND(
        x->kinds <= x->room && (size_t) x->at + x->room <= h->entries_room && (x->n == 0 || x->kinds > 0),
        "make_room() reserves each context's slice before count() adds a kind"
      );
      found[j] = x->kinds;
      if (x->n == 0)
        continue;

      uint64_t escape = (uint64_t) x->kinds + 1;
      uint64_t counted = weight * x->n;
      uint64_t total = counted + escape;
      uint32_t at;
      if (mode == DECODE) {
        uint64_t unit = c->range / total;
        if (past(c, counted, unit)) {
          narrow_by(h, c, mode, counted, escape, unit);
          continue;
        }
        uint64_t start;
        at = covering(h, x, (c->code / unit) >> shift, &start);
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

    RWS_TRUSTED_BOUND(
      symbol < alphabet,
      "an encoder's input or the decoder's zero or a symbol previously entered into this column's model"
    );
    if (level == -2 && plain_n == 0) {
      level = -1;
    } else if (level == -2) {
      uint64_t escape = plain_kinds < alphabet ? (uint64_t) plain_kinds + 1 : 0;
      uint64_t counted = weight * plain_n;
      uint64_t total = counted + escape;
      if (mode == DECODE) {
        uint64_t unit = c->range / total;
        bool beyond = past(c, counted, unit);
        if (beyond && escape) {
          symbol = plain_kinds;
          narrow_by(h, c, mode, counted, escape, unit);
          level = -1;
        } else {
          /* The most frequent number can be that of half the rows. Looking
             there first spares those the division and the nodes, each of
             which waits for the one before. */
          uint64_t start = tree_before(&h->plain_tree, 0, alphabet, most, false);
          if (c->code - weight * start * unit < weight * plain[most] * unit)
            symbol = most;
          else
            symbol = tree_find(&h->plain_tree, 0, alphabet, beyond ? plain_n - 1 : (c->code / unit) >> shift, &start);
          RWS_TRUSTED_BOUND(symbol < alphabet, "the count sought is below the sum for the used symbols");
          narrow_by(h, c, mode, weight * start, weight * plain[symbol], unit);
          level = 0;
        }
      } else if (plain[symbol] == 0) {
        narrow(h, c, mode, counted, escape, total);
        level = -1;
      } else {
        uint64_t start = mode == COUNT ? 0 : tree_before(&h->plain_tree, 0, alphabet, symbol, true);
        narrow(h, c, mode, weight * start, weight * plain[symbol], total);
        level = 0;
      }
    }
    if (level == -1 && mode != DECODE && symbol != plain_kinds)
      rws_error("rws: internal error: context symbols are not in order of first use");

    RWS_BOUND(symbol < alphabet);

    /* Levels below the one that coded the number have not looked for it. */
    int lowest = k->all_levels ? -1 : level;
    for (int j = (int) levels - 1; j >= 0 && j + 1 >= lowest; j--) {
      context* x = chain[j];
      if (x == NULL)
        continue;
      RWS_TRUSTED_BOUND(
        x->kinds <= x->room && (size_t) x->at + x->room <= h->n_entries &&
        h->n_entries <= h->entries_room,
        "make_room() reserves each context's slice before count() adds a kind"
      );
      RWS_TRUSTED_BOUND(
        h->n_entries <= UINT32_MAX && x->room <= UINT32_MAX / 2,
        "at most one entry per row and level, and all doublings together take fewer than four per entry"
      );
      uint32_t at = j + 1 < level ? position(h, x, symbol) : found[j];
      RWS_GHOST(if (j + 1 >= level) {
        RWS_TRUSTED_BOUND(at <= x->kinds, "found holds an earlier position or the previous number of kinds");
      })
      count(h, x, at, symbol, members, trees);
    }
    if (lowest <= 0) {
      uint32_t seen = plain[symbol]++;
      plain_n++;
      plain_kinds += seen == 0;
      if (mode == DECODE && plain[symbol] > plain[most])
        last.most = symbol;
      /* The encoder counted a number coded at level zero as it looked it up. */
      if (trees && seen != 0 && !(mode == ENCODE && level == 0))
        tree_before(&h->plain_tree, 0, alphabet, symbol, true);
    }

    if (mode == DECODE)
      symbols[i] = symbol;
    last.previous = symbol + 1;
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
RWS_TAKES(symbols, n)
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

RWS_TAKES(symbols, n)
static RWS_NOINLINE double count_bits(rws_contexts* h, const coding* k, uint32_t* symbols, size_t n, double limit)
{
  coder c = counter(limit);
  return run(h, k, symbols, n, &c, COUNT);
}

/* The bytes go to h->out. 'w' is the writer whose column it is, or NULL. */
RWS_TAKES(symbols, n)
static void encode(rws_writer* w, rws_contexts* h, const coding* k, uint32_t* symbols, size_t n)
{
  coder c = encoder(w);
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
#define SAMPLE_RUNS 8

/* Keep at most PRUNED of the keys that did best alone. When the next
   trial visits over half the column, try only the best SHORT_TRIALS
   remaining keys at each level. */
#define PRUNED 6
#define SHORT_TRIALS 3
#define SCREEN_ROWS 2048

/* A level is added only if it takes this much off the bits of the sample. */
#define GAIN 0.995

/* Numbering a logical, integer or double column stops past this share of
   its rows, which is then left as it is. The indices of a dictionary are
   numbered already, within the dictionary's own limits. */
#define DISTINCT_SHARE 4

/* From this many rows on, the values of a column stop only where they
   leave less than that share of the rows to values seen before: a
   coordinate can have few rows for each value and still follow from
   another column. Past the first limit the contexts are chosen on
   SCREEN_ROWS, since few such columns gain and each new value in the
   sample takes time. A dictionary of as many rows never has that many
   labels. */
#define MANY_MIN_ROWS 16384

/* The coded layout is kept only if it saves this share of the blocks it
   replaces, and a byte for this many rows, which take 15 to 50 ns each to
   decode where the blocks take a few. A byte for 64 rows gave up 0.1% to
   1.3% of what the tables of #476 saved, and 9% of an event log's, for up
   to half of the time their loads gained. */
#define MARGIN 16
#define ROW_MARGIN 64

/* Row 'row' is where number 'number' comes first. Few columns have values
   enough for their first rows to take what the numbers of all rows do. */
static void note_first(rws_contexts* h, size_t number, size_t row)
{
  h->firsts = grow(h->firsts, &h->firsts_room, number + 1, sizeof(uint32_t));
  h->firsts[number] = (uint32_t) row;
}

/* The bits of element 'row' of 'width' bytes, which are 4 or 8. For a
   length that it does not know, the compiler calls memcpy(). */
static ALWAYS_INLINE uint64_t element_bits(const uint8_t* data, unsigned width, size_t row)
{
  if (width == 4) {
    uint32_t bits;
    memcpy(&bits, data + row * 4, 4);
    return bits;
  }
  uint64_t bits;
  memcpy(&bits, data + row * 8, 8);
  return bits;
}

/*
 * Number the 'n' elements of 'width' bytes by first use, into h->symbols,
 * with the row of each number's first use in h->firsts. Doubles are told
 * apart by their bits, so that -0 and each NaN keep their own number.
 * Returns how many there are, or zero past 'limit', with the first row
 * still to be numbered in h->firsts[limit]. 'w' is the writer whose
 * column they are, or NULL for a sample.
 */
RWS_ENSURES(h->symbols_room >= n) RWS_RETURNS_AT_MOST(n)
static size_t number_values(rws_writer* w, rws_contexts* h, const uint8_t* data, size_t n, unsigned width,
                            size_t limit)
{
  h->symbols = grow(h->symbols, &h->symbols_room, n, sizeof(uint32_t));

  table64* seen = &h->lookup;
  if (seen->capacity == 0)
    grow_table(seen);
  empty_table(seen);
  size_t distinct = 0;
  for (size_t i = 0; i < n; i++) {
    if (i % LOOK_ROWS == 0 && i != 0 && w != NULL)
      rws_writer_poll(w);

    /* most values have their number, so find() is left to the new ones */
    uint64_t bits = element_bits(data, width, i);
    const slot* at = probe(seen, bits);
    if (at->stamp == seen->stamp) {
      h->symbols[i] = at->value;
      continue;
    }

    note_first(h, distinct, i);
    if (distinct == limit)
      return 0;
    bool inserted = false;
    *find(seen, bits, true, &inserted) = (uint32_t) distinct;
    h->symbols[i] = (uint32_t) distinct++;
  }
  return distinct;
}

/* The slot of a value, holding one plus the row where it first appeared.
   Its bytes and its number are already there. */
RWS_TAKES(slots, capacity) RWS_REQUIRES(capacity > 0)
RWS_REQUIRES(shift < 64 && (0xffffffffffffffffULL >> shift) < capacity)
RWS_RETURNS_AT_MOST(capacity - 1)
static size_t value_slot(const uint32_t* slots, size_t capacity, unsigned shift,
                         const uint8_t* data, unsigned width, size_t row)
{
  uint64_t bits = element_bits(data, width, row);
  size_t at = rws_value_slot(bits, shift);
  RWS_BOUND(at < capacity);
  while (slots[at] && element_bits(data, width, slots[at] - 1) != bits)
    at = (at + 1) & (capacity - 1);
  return at;
}

/*
 * Start in the model's table as for a sample. For many distinct values,
 * use four bytes a slot in the space that will next hold those values,
 * with room for 'limit' at three quarters full. Wait for 32,767 values at
 * least, and until the table of 16-byte slots, then half full, takes half
 * of what the new table does: doubling it would cost as much.
 */
static size_t number_column(rws_writer* w, rws_contexts* h, const uint8_t* data, size_t n,
                            unsigned width, size_t limit)
{
  unsigned shift = 63;
  size_t capacity = rws_slot_capacity(shift, sizeof(uint32_t));
  while (limit * 4 > capacity * 3)
    capacity = rws_slot_capacity(--shift, sizeof(uint32_t));
  size_t small = (capacity / 16 > 32768 ? capacity / 16 : 32768) - 1;
  if (limit <= small)
    return number_values(w, h, data, n, width, limit);

  size_t distinct = number_values(w, h, data, n, width, small);
  if (distinct)
    return distinct;

  /* Seed the new table from the first uses. Even if the switch came
     late, rows already numbered need no second pass. */
  uint32_t* slots = rws_writer_scratch(w, capacity * sizeof(*slots));
  memset(slots, 0, capacity * sizeof(*slots));
  for (size_t i = 0; i < small; i++) {
    if (i % LOOK_ROWS == 0 && i != 0)
      rws_writer_poll(w);

    uint32_t row = h->firsts[i];
    slots[value_slot(slots, capacity, shift, data, width, row)] = row + 1;
  }
  distinct = small;
  for (size_t i = h->firsts[small]; i < n; i++) {
    if (i % LOOK_ROWS == 0)
      rws_writer_poll(w);

    size_t at = value_slot(slots, capacity, shift, data, width, i);
    if (slots[at]) {
      h->symbols[i] = h->symbols[slots[at] - 1];
    } else {
      if (distinct == limit)
        return 0;
      slots[at] = (uint32_t) i + 1;
      note_first(h, distinct, i);
      h->symbols[i] = (uint32_t) distinct++;
    }
  }
  return distinct;
}

/* 'm' of 'n' rows, at most 'n', in SAMPLE_RUNS runs spread over them. */
RWS_TAKES(rows, m) RWS_REQUIRES(m <= n && m <= SAMPLE_ROWS)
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
RWS_TAKES(keys, n_keys) RWS_REQUIRES(n_keys <= RWS_CONTEXT_KEYS && m <= SAMPLE_ROWS)
RWS_REQUIRES(distinct <= RWS_CONTEXT_MAX_ROWS)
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
    RWS_TRUSTED_BOUND(number < distinct, "number_column() and number_indices() number the rows below 'distinct'");
    if (renumber[number] == UINT32_MAX)
      renumber[number] = next++;
    symbols[i] = renumber[number];
  }
  s->alphabet = next;

  for (unsigned j = 0; j < n_keys; j++) {
    /* a key that no column is coded with never has its ids made */
    const context_key* key = &h->keys[keys[j] - 1];
    const uint32_t* ids = key->ids;
    uint32_t* out = symbols + (1 + (size_t) j) * m;
    if (ids != NULL) {
      for (size_t i = 0; i < m; i++)
        out[i] = ids[rows[i]];
    } else {
      for (size_t i = 0; i < m; i++)
        out[i] = fold(key->lent, rows[i]);
    }
  }
}

/* ---- counting a sample ---- */

/*
 * choose() counts the bits of one sample some twenty times, each time with
 * one more context than, or other settings from, the time before. The rows
 * do not change in between, and neither does what run() would look up for
 * them in the levels that are already chosen. So each level keeps two
 * numbers for each row, the context that the row has there and the pair of
 * that context and the row's symbol, and only the level on trial looks any
 * up. The counts are then read by number.
 *
 * This is run() with COUNT, and has to multiply the same sizes and totals
 * in the same order: a sum of bits that is off by a rounding could choose
 * other contexts.
 */
#define TALLY_ROWS SAMPLE_ROWS
#define TALLY_SLOTS (4 * TALLY_ROWS)
#define TALLY_SHIFT 48 /* 64 less the bits of TALLY_SLOTS */
typedef char tally_shift_fits[TALLY_SLOTS == (size_t) 1 << (64 - TALLY_SHIFT) ? 1 : -1];

typedef struct tally_level {
  uint32_t contexts[TALLY_ROWS] RWS_ELEMENTS_BELOW(TALLY_ROWS + 1); /* for each row */
  uint32_t pairs[TALLY_ROWS] RWS_ELEMENTS_BELOW(TALLY_ROWS);
  uint32_t n_contexts RWS_AT_MOST(TALLY_ROWS + 1);
  uint32_t n_pairs RWS_AT_MOST(TALLY_ROWS);
} tally_level;

/* Numbers pairs in order of first use: by position if few are possible, and
   otherwise by open addressing. An id below 'base' is left from an earlier
   trial. */
typedef struct pairing {
  uint32_t base RWS_AT_MOST(0xffffffffu - TALLY_ROWS);
  uint32_t ids[TALLY_SLOTS] RWS_IDS_BELOW(base, TALLY_ROWS);
  uint64_t keys[TALLY_SLOTS];
} pairing;

struct tally {
  tally_level levels[RWS_CONTEXT_LEVELS + 2]; /* and one on trial, and the best so far */
  unsigned chosen[RWS_CONTEXT_LEVELS] RWS_ELEMENTS_BELOW(RWS_CONTEXT_LEVELS + 2); /* where each chosen level is */
  unsigned trial RWS_AT_MOST(RWS_CONTEXT_LEVELS + 1);
  unsigned best RWS_AT_MOST(RWS_CONTEXT_LEVELS + 1);

  /* the ids of each key of the sample, numbered from zero */
  uint32_t parts[RWS_CONTEXT_KEYS + 1][TALLY_ROWS];
  uint32_t n_parts[RWS_CONTEXT_KEYS + 1] RWS_ELEMENTS_BELOW(TALLY_ROWS + 2); /* zero until they are */

  pairing contexts;
  pairing pairs;

  /* the model of one trial */
  uint32_t n[RWS_CONTEXT_LEVELS][TALLY_ROWS + 1]; /* a row before for each row, and none */
  uint32_t kinds[RWS_CONTEXT_LEVELS][TALLY_ROWS + 1];
  uint32_t counts[RWS_CONTEXT_LEVELS][TALLY_ROWS];
  uint32_t plain[TALLY_ROWS];
};

static void restart(pairing* p)
{
  if (p->base == 0 || p->base > UINT32_MAX - 2 * TALLY_ROWS) {
    memset(p->ids, 0, sizeof(p->ids));
    p->base = 1;
  } else {
    p->base += TALLY_ROWS;
  }
}

/* The number of the pair 'a', 'b', which is '*next' if it is new. With
   'width', the pair is at a * width + b. */
static ALWAYS_INLINE uint32_t pair_number(pairing* p, uint32_t a, uint32_t b, uint32_t width, uint32_t* next)
{
  size_t at;
  if (width != 0) {
    at = (size_t) a * width + b;
  } else {
    uint64_t key = (uint64_t) a << 32 | b;
    at = rws_value_slot(key, TALLY_SHIFT);
    while (p->ids[at] >= p->base && p->keys[at] != key)
      at = (at + 1) & (TALLY_SLOTS - 1);
    p->keys[at] = key;
  }
  RWS_BOUND(*next < TALLY_ROWS);
  if (p->ids[at] < p->base)
    p->ids[at] = p->base + (*next)++;
  return p->ids[at] - p->base;
}

/* What pair_number() takes for 'width' with 'as' and 'bs' to pair. */
static uint32_t pair_width(uint64_t as, uint64_t bs)
{
  return as * bs <= TALLY_SLOTS ? (uint32_t) bs : 0;
}

/* Number the ids of key 'place' of the sample, counting from one, or of
   the row before for zero. 'ids' are the key's. */
RWS_TAKES(symbols, m) RWS_TAKES(ids, m) RWS_RETURNS(m)
RWS_REQUIRES(m <= TALLY_ROWS && place <= RWS_CONTEXT_KEYS && alphabet <= TALLY_ROWS)
static const uint32_t* number_parts(struct tally* t, unsigned place, const uint32_t* ids, const uint32_t* symbols,
                                    size_t m, uint32_t alphabet)
{
  uint32_t* parts = t->parts[place];
  if (t->n_parts[place] != 0)
    return parts;

  if (place == 0) {
    parts[0] = 0;
    for (size_t i = 1; i < m; i++)
      parts[i] = symbols[i - 1] + 1;
    t->n_parts[0] = alphabet + 1;
    return parts;
  }

  restart(&t->contexts);
  uint32_t next = 0;
  for (size_t i = 0; i < m; i++)
    parts[i] = pair_number(&t->contexts, 0, ids[i], 0, &next);
  t->n_parts[place] = next;
  return parts;
}

/* The bits of the 'm' symbols with the 'levels' levels in 'at', the last of
   which is on trial if 'parts' is not NULL, and is then numbered here. */
RWS_TAKES(at, levels) RWS_TAKES(symbols, m) RWS_TAKES(parts, m)
RWS_REQUIRES(levels <= RWS_CONTEXT_LEVELS && (parts == 0 || levels > 0))
RWS_REQUIRES(m <= TALLY_ROWS && alphabet <= TALLY_ROWS && n_parts <= TALLY_ROWS + 1)
static ALWAYS_INLINE double tally_levels(struct tally* t, const uint32_t* symbols, size_t m, uint32_t alphabet,
                                         tally_level* const* at, unsigned levels, const uint32_t* parts,
                                         uint32_t n_parts, unsigned model, double limit)
{
  coder c = counter(limit);
  uint64_t weight = 1u << (model & MODEL_WEIGHT);
  bool all_levels = (model & MODEL_ALL_LEVELS) != 0;
  uint64_t plain_n = 0;
  uint32_t plain_kinds = 0;
  memset(t->plain, 0, alphabet * sizeof(uint32_t));

  unsigned known = parts != NULL ? levels - 1 : levels;
  RWS_BOUND(known <= levels);
  for (unsigned j = 0; j < known; j++) {
    memset(t->n[j], 0, at[j]->n_contexts * sizeof(uint32_t));
    memset(t->kinds[j], 0, at[j]->n_contexts * sizeof(uint32_t));
    memset(t->counts[j], 0, at[j]->n_pairs * sizeof(uint32_t));
  }

  /* A context of the first level is a part. One of a later level is a
     context of the level before it and a part. */
  RWS_BOUND(parts == NULL || known < levels);
  tally_level* tried = parts != NULL ? at[known] : NULL;
  const uint32_t* below = known > 0 ? at[known - 1]->contexts : NULL;
  uint32_t n_contexts = 0, n_pairs = 0;
  uint32_t context_width = 0, symbol_width = 0;
  if (parts != NULL) {
    uint64_t most = below != NULL ? (uint64_t) at[known - 1]->n_contexts * n_parts : n_parts;
    context_width = pair_width(below != NULL ? at[known - 1]->n_contexts : 1, n_parts);
    symbol_width = pair_width(most < m ? most : m, alphabet);
    restart(&t->pairs);
    if (below != NULL) {
      restart(&t->contexts);
    } else {
      n_contexts = n_parts;
      memset(t->n[known], 0, n_parts * sizeof(uint32_t));
      memset(t->kinds[known], 0, n_parts * sizeof(uint32_t));
    }
  }

  for (size_t i = 0; i < m; i++) {
    uint32_t symbol = symbols[i];
    RWS_BOUND(n_pairs <= i);
    RWS_BOUND(below == NULL || n_contexts <= i);
    uint32_t contexts[RWS_CONTEXT_LEVELS];
    uint32_t pairs[RWS_CONTEXT_LEVELS];
    RWS_EACH_BELOW(contexts, TALLY_ROWS + 1);
    RWS_EACH_BELOW(pairs, TALLY_ROWS);
    for (unsigned j = 0; j < known; j++) {
      contexts[j] = at[j]->contexts[i];
      pairs[j] = at[j]->pairs[i];
    }
    if (parts != NULL) {
      RWS_BOUND(known < RWS_CONTEXT_LEVELS);
      uint32_t x = parts[i];
      if (below != NULL) {
        uint32_t seen = n_contexts;
        x = pair_number(&t->contexts, below[i], x, context_width, &n_contexts);
        if (x == seen)
          t->n[known][x] = t->kinds[known][x] = 0;
      }
      uint32_t seen = n_pairs;
      uint32_t y = pair_number(&t->pairs, x, symbol, symbol_width, &n_pairs);
      RWS_BOUND(y < TALLY_ROWS);
      if (y == seen)
        t->counts[known][y] = 0;
      tried->contexts[i] = contexts[known] = x;
      tried->pairs[i] = pairs[known] = y;
    }

    int level = -2;
    for (int j = (int) levels - 1; j >= 0 && level == -2; j--) {
      uint64_t n = t->n[j][contexts[j]];
      if (n == 0)
        continue;
      uint64_t escape = (uint64_t) t->kinds[j][contexts[j]] + 1;
      uint64_t total = weight * n + escape;
      uint64_t count = t->counts[j][pairs[j]];
      narrow(NULL, &c, COUNT, 0, count != 0 ? weight * count : escape, total);
      if (count != 0)
        level = j + 1;
    }

    if (level == -2 && plain_n == 0) {
      level = -1;
    } else if (level == -2) {
      uint64_t escape = plain_kinds < alphabet ? (uint64_t) plain_kinds + 1 : 0;
      uint64_t total = weight * plain_n + escape;
      uint64_t count = t->plain[symbol];
      narrow(NULL, &c, COUNT, 0, count != 0 ? weight * count : escape, total);
      level = count != 0 ? 0 : -1;
    }

    int lowest = all_levels ? -1 : level;
    for (int j = (int) levels - 1; j >= 0 && j + 1 >= lowest; j--) {
      t->n[j][contexts[j]]++;
      t->kinds[j][contexts[j]] += t->counts[j][pairs[j]]++ == 0;
    }
    if (lowest <= 0) {
      plain_kinds += t->plain[symbol]++ == 0;
      plain_n++;
    }

    if ((i & 1023) == 1023 && counted_bits(&c) > c.limit)
      return INFINITY;
  }

  if (tried != NULL) {
    tried->n_contexts = n_contexts;
    tried->n_pairs = n_pairs;
  }
  double bits = counted_bits(&c);
  return bits > c.limit ? INFINITY : bits;
}

/* tally_levels() with the number of levels, and whether the last is on
   trial, as constants. */
RWS_TAKES(at, levels) RWS_TAKES(symbols, m) RWS_TAKES(parts, m)
RWS_REQUIRES(levels <= RWS_CONTEXT_LEVELS && (parts == 0 || levels > 0))
RWS_REQUIRES(m <= TALLY_ROWS && alphabet <= TALLY_ROWS && n_parts <= TALLY_ROWS + 1)
static RWS_NOINLINE double tally_bits(struct tally* t, const uint32_t* symbols, size_t m, uint32_t alphabet,
                                      tally_level* const* at, unsigned levels, const uint32_t* parts,
                                      uint32_t n_parts, unsigned model, double limit)
{
  if (parts == NULL) {
    switch (levels) {
    case 0:
      return tally_levels(t, symbols, m, alphabet, at, 0, NULL, 0, model, limit);
    case 1:
      return tally_levels(t, symbols, m, alphabet, at, 1, NULL, 0, model, limit);
    case 2:
      return tally_levels(t, symbols, m, alphabet, at, 2, NULL, 0, model, limit);
    default:
      return tally_levels(t, symbols, m, alphabet, at, levels, NULL, 0, model, limit);
    }
  }
  switch (levels) {
  case 1:
    return tally_levels(t, symbols, m, alphabet, at, 1, parts, n_parts, model, limit);
  case 2:
    return tally_levels(t, symbols, m, alphabet, at, 2, parts, n_parts, model, limit);
  default:
    return tally_levels(t, symbols, m, alphabet, at, levels, parts, n_parts, model, limit);
  }
}

/* Start on a sample, with no levels chosen. */
static struct tally* start_tally(rws_contexts* h)
{
  if (h->tally == NULL) {
    h->tally = calloc(1, sizeof(*h->tally));
    if (h->tally == NULL)
      rws_no_memory("rws: cannot allocate the counts of a sample");
  }
  struct tally* t = h->tally;
  memset(t->n_parts, 0, sizeof(t->n_parts));
  for (unsigned j = 0; j < RWS_CONTEXT_LEVELS; j++)
    t->chosen[j] = j;
  t->trial = RWS_CONTEXT_LEVELS;
  t->best = RWS_CONTEXT_LEVELS + 1;
  return t;
}

/* The bits of the sample with the levels of 'p' and 'model', and with
   'pick' as one more level if it is not negative. Key k of 'pick' is
   keys[j] for the j that has its ids in the sample. */
RWS_TAKES(keys, n_keys) RWS_REQUIRES(n_keys <= RWS_CONTEXT_KEYS)
static double sample_bits(rws_contexts* h, const sample* s, const plan* p, int pick, unsigned model,
                          const unsigned* keys, unsigned n_keys, double limit)
{
  struct tally* t = h->tally;
  const uint32_t* symbols = s->data + s->m;
  tally_level* at[RWS_CONTEXT_LEVELS] = { NULL }; /* for gcc, as in choose() */
  for (unsigned j = 0; j < p->levels; j++)
    at[j] = &t->levels[t->chosen[j]];
  if (pick < 0)
    return tally_bits(t, symbols, s->m, s->alphabet, at, p->levels, NULL, 0, model, limit);

  unsigned key = 0;
  while (pick != 0 && key < n_keys && keys[key] != (unsigned) pick)
    key++;

  /* A key is numbered among those of the sample: 'pick' counts the keys
     of both histories, more than the tally has room for. */
  unsigned place = pick != 0 ? key + 1 : 0;
  const uint32_t* ids = pick != 0 ? symbols + (size_t) place * s->m : NULL;
  const uint32_t* parts = number_parts(t, place, ids, symbols, s->m, s->alphabet);
  at[p->levels] = &t->levels[t->trial];
  return tally_bits(t, symbols, s->m, s->alphabet, at, p->levels + 1, parts, t->n_parts[place], model, limit);
}

/* Keep the level that was just tried as the best of its trials. */
static void keep_trial(struct tally* t)
{
  unsigned best = t->best;
  t->best = t->trial;
  t->trial = best;
}

/* Take the best level tried as the next of 'p', which has not counted it. */
RWS_REQUIRES(p->levels < RWS_CONTEXT_LEVELS)
static void take_best(struct tally* t, const plan* p)
{
  unsigned spare = t->chosen[p->levels];
  t->chosen[p->levels] = t->best;
  t->best = spare;
}

/* Score each of 'pool' as the next context after p->picks, keeping the
   bits in 'bits'. Returns the winner. A trial stops once it cannot win
   under 'ceiling', or with 'ranked', cannot be among the best PRUNED. */
RWS_TAKES(pool, n_pool) RWS_TAKES(bits, n_pool) RWS_TAKES(keys, n_keys)
RWS_REQUIRES(n_keys <= RWS_CONTEXT_KEYS && n_pool > 0 && n_pool <= RWS_CONTEXT_KEYS + 1)
RWS_RETURNS_AT_MOST(n_pool - 1) RWS_RETURNS_AT_MOST(RWS_CONTEXT_KEYS)
static unsigned score(rws_contexts* h, const sample* s, plan* p, const unsigned* pool, unsigned n_pool, double* bits,
                      bool ranked, double ceiling, unsigned model, const unsigned* keys, unsigned n_keys)
{
  double smallest[PRUNED];
  for (unsigned j = 0; j < PRUNED; j++)
    smallest[j] = INFINITY;

  unsigned winner = 0;
  for (unsigned j = 0; j < n_pool; j++) {
    double limit = ranked ? smallest[PRUNED - 1] : j == 0 ? ceiling : fmin(bits[winner], ceiling);
    bits[j] = sample_bits(h, s, p, (int) pool[j], model, keys, n_keys, limit);
    if (j == 0 || bits[j] < bits[winner]) {
      winner = j;
      keep_trial(h->tally);
    }
    for (unsigned at = PRUNED; at > 0 && bits[j] < smallest[at - 1]; at--) {
      if (at < PRUNED)
        smallest[at] = smallest[at - 1];
      smallest[at - 1] = bits[j];
    }
  }
  return winner;
}

/* Keep the best PRUNED of 'pool' by 'bits', best first. */
RWS_TAKES(pool, n_pool) RWS_TAKES(bits, n_pool)
RWS_REQUIRES(n_pool <= RWS_CONTEXT_KEYS + 1) RWS_RETURNS_AT_MOST(n_pool)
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
RWS_TAKES(sampled, 1) RWS_REQUIRES(p->distinct <= RWS_CONTEXT_MAX_ROWS)
static double choose(rws_contexts* h, plan* p, size_t n, size_t* sampled)
{
  /* GCC takes a pointer to const as a read of what it points at, though
     only the first n_keys are read. */
  unsigned keys[RWS_CONTEXT_KEYS] = { 0 };
  unsigned n_keys = 0;

  for (unsigned j = 0; j < h->kept; j++) {
    if (h->keys[j].rows == n)
      keys[n_keys++] = j + 1;
  }

  if (n > h->tallied)
    h->tallied = n;

  const sample* s = &h->sample;
  bool many = n >= MANY_MIN_ROWS && p->distinct > n / DISTINCT_SHARE;
  take_sample(h, &h->sample, n, many ? SCREEN_ROWS : SAMPLE_ROWS, p->distinct, keys, n_keys);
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
  bool short_screen = false;
  if (n_pool > PRUNED && SCREEN_ROWS < s->m) {
    take_sample(h, &h->screen, n, SCREEN_ROWS, p->distinct, keys, n_keys);
    start_tally(h);
    score(h, &h->screen, p, pool, n_pool, bits, true, INFINITY, model, keys, n_keys);
    n_pool = prune(pool, n_pool, bits);
    short_screen = n < 2 * SAMPLE_ROWS;
  }

  struct tally* t = start_tally(h);
  double best = sample_bits(h, s, p, -1, model, keys, n_keys, INFINITY);
  while (p->levels < RWS_CONTEXT_LEVELS && n_pool > 0) {
    bool ranked = p->levels == 0 && n_pool > PRUNED;
    unsigned trials = short_screen && n_pool > SHORT_TRIALS ? SHORT_TRIALS : n_pool;
    unsigned winner = score(h, s, p, pool, trials, bits, ranked, best * GAIN, model, keys, n_keys);
    double b = bits[winner];
    if (ranked) {
      n_pool = prune(pool, n_pool, bits);
      winner = 0;
    }

    if (!(b < best * GAIN))
      break;
    best = b;
    take_best(t, p);
    p->picks[p->levels++] = pool[winner];
    /* Keep the order when the next key in the screen can join the
       trial. A fourth key can say little alone and much with the first. */
    n_pool--;
    if (short_screen)
      memmove(pool + winner, pool + winner + 1, (n_pool - winner) * sizeof(*pool));
    else
      pool[winner] = pool[n_pool];
  }

  /* the model's settings */
  p->model = model;
  static const unsigned settings[] = { 0, 2, 1 | MODEL_ALL_LEVELS };
  for (unsigned trial = 0; trial < sizeof(settings) / sizeof(settings[0]); trial++) {
    double b = sample_bits(h, s, p, -1, settings[trial], keys, n_keys, best);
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
                 h->trees.room * sizeof(uint32_t) + (h->lookup.capacity + h->members.capacity) * sizeof(slot);
  if (bytes <= KEPT_MODEL)
    return;

  free(h->contexts);
  free(h->entries);
  free(h->trees.data);
  free_table(&h->lookup);
  free_table(&h->members);
  h->contexts = NULL;
  h->entries = NULL;
  h->trees.data = NULL;
  h->contexts_room = h->entries_room = h->trees.room = 0;
  h->lookup = (table64) { 0 };
  h->members = (table64) { 0 };
}

/* Keep the coded bytes while another plan is tried, or take them back. */
RWS_SWAPS(h->out, h->kept_out) static void swap_coded(rws_contexts* h)
{
  uint8_t* out = h->out;
  size_t out_room = h->out_room;
  h->out_size = 0;
  h->out_room = h->kept_out_room;
  h->out = h->kept_out;
  h->kept_out_room = out_room;
  h->kept_out = out;
}

/* Code the numbers into h->out with the contexts that estimate() chose.
   Returns what the header and coded numbers take, or SIZE_MAX if the
   column expands too much for the reader. */
static size_t code_chosen(rws_writer* w, size_t n, unsigned width)
{
  rws_contexts* h = w->histories.contexts;
  plan* p = &h->chosen;
  coding k = coding_of(p, p->model);
  for (unsigned j = 0; j < p->levels; j++)
    k.ids[j] = p->picks[j] ? key_ids(&w->histories, &h->keys[p->picks[j] - 1]) : NULL;
  encode(w, h, &k, h->symbols, n);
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

  /* It refuses a model of more contexts than the coded bytes allow, too. */
  if (h->n_contexts > (uint64_t) p->coded * RWS_CONTEXTS_PER_BYTE)
    return SIZE_MAX;
  return header_size(p) + p->coded;
}

/*
 * No more than what code_chosen() would return, without coding anything.
 *
 * A number is coded in its share of a total. With no context, the shares of a
 * number seen 'c' times are the weight times 1, 2 and so on up to c - 1, and
 * those of the 'distinct' escapes come to the factorial of 'distinct'. The
 * total before row i is the weight times i and, until every number has been
 * seen, one more than those that have. So counting the numbers is enough,
 * but for those escapes, which are taken as what they were up to FLOOR_ROWS
 * rows before. With contexts it would take a count for each number in each
 * context.
 */
#define FLOOR_ROWS 1024

static size_t least_coded(rws_writer* w, size_t n)
{
  rws_contexts* h = w->histories.contexts;
  const plan* p = &h->chosen;
  if (p->levels != 0)
    return 0;

  h->plain = grow(h->plain, &h->plain_room, p->distinct, sizeof(uint32_t));
  uint32_t* counts = h->plain;
  memset(counts, 0, p->distinct * sizeof(uint32_t));

  double weight = (double) (1u << (p->model & MODEL_WEIGHT));
  double nats = (double) (p->distinct - 1) * log(weight);
  nats += lgamma((double) n) - lgamma((double) p->distinct + 1);
  uint32_t seen = 0;
  for (size_t start = 0; start < n;) {
    if (start % LOOK_ROWS == 0 && start != 0)
      rws_writer_poll(w);

    size_t end = n - start < FLOOR_ROWS ? n : start + FLOOR_ROWS;
    uint32_t before = seen;
    size_t escapes = seen < p->distinct ? end - start : 0;
    for (size_t i = start; i < end; i++) {
      uint32_t number = h->symbols[i];
      counts[number]++;
      if (number >= seen) {
        seen = number + 1;
        if (seen == p->distinct)
          escapes = i + 1 - start;
      }
    }
    nats += (double) escapes * log1p(before / (weight * (double) end));
    start = end;
  }

  /* Most numbers of a column of many share their count with others, and
     lgamma() is slow on Windows. */
  size_t alike[256] = { 0 };
  for (size_t j = 0; j < p->distinct; j++) {
    if (counts[j] < 256)
      alike[counts[j]]++;
    else
      nats -= lgamma((double) counts[j]);
  }
  for (unsigned count = 3; count < 256; count++) {
    if (alike[count])
      nats -= (double) alike[count] * lgamma((double) count);
  }
  return nats > 0 ? (size_t) (nats / log(2) / 8) : 0;
}

/* Choose contexts for the numbers in h->symbols, of h->chosen. Returns what
   the sample says the coded numbers take, or h->least if that is more: a
   sample misses many of the values of a column that has thousands. */
static double estimate(rws_writer* w, size_t n)
{
  rws_contexts* h = w->histories.contexts;
  h->tried = true;
  if (w->stats != NULL)
    w->stats->context_samples++;
  size_t sampled;
  double bits = choose(h, &h->chosen, n, &sampled);
  h->least = least_coded(w, n);
  return fmax(bits / 8 * ((double) n / (double) sampled), (double) h->least);
}

/* Whether numbers that the sample says take 'coded' bytes can come under
   'budget'. */
static bool may_fit(rws_writer* w, double coded, size_t budget)
{
  /* With thousands of groups the sample pays for learning each one
     over far fewer rows than the column does. Screen against the blocks
     before sparse blocks (#503, #501) and runs (#505). The final
     comparison has to beat the actual blocks. */
  const rws_sample_savings* savings = w->prediction.sample_savings;
  if (savings) {
    budget += savings->bytes;
    if (w->stats)
      w->stats->context_allowance += savings->bytes;
  }
  return coded < (double) budget;
}

/* Whether the numbers can come under 'budget' bytes with the contexts that
   estimate() chose. Unlike may_fit(), this is never wrong about one that
   could. */
static bool can_fit(rws_writer* w, size_t budget)
{
  if (w->histories.contexts->least < budget)
    return true;

  if (w->stats != NULL)
    w->stats->values[RWS_STAT_context_ruled_out]++;
  return false;
}

/* How far the blocks of a dictionary's indices are measured: rws_measure
   for index_cost(). */
typedef struct index_measure {
  const uint32_t* index;
  size_t n;
  size_t offset; /* the first row that is not measured */
  size_t size;   /* what those before it take */
  rws_prediction state;
} index_measure;

static index_measure measure_index(const rws_writer* w, const uint32_t* index, size_t n)
{
  index_measure m = { index, n, 0, 0, { 0 } };
  if (w->histories.transform)
    m.state.column_rows = n;
  m.state.sample_savings = w->prediction.sample_savings;
  return m;
}

static void measure_piece(rws_writer* w, index_measure* m)
{
  size_t count = m->n - m->offset < RWS_INDEX_PIECE ? m->n - m->offset : RWS_INDEX_PIECE;
  size_t at = m->offset * sizeof(uint32_t);
  m->size += rws_block_cost(w, &m->state, (const uint8_t*) m->index, at, count * sizeof(uint32_t), sizeof(uint32_t));
  m->offset += count;
}

/* What the indices of a dictionary take as write_dictionary() writes them
   when they are not coded, or more than 'limit': a block for each piece,
   with the writer's policy and the predictors it gives them. From the
   second piece on, the indices have pushed the oldest column out of
   the history and are no key themselves until the last piece. Goes on
   from where the call before it stopped. */
static size_t index_cost(rws_writer* w, index_measure* m, size_t limit)
{
  if (m->offset == 0)
    measure_piece(w, m);
  if (m->offset == m->n || m->size > limit)
    return m->size;

  size_t* oldest = m->state.column_rows ? rws_oldest_column_rows(w->histories.columns) : NULL;
  size_t rows = oldest ? *oldest : 0;
  if (oldest)
    *oldest = 0;

  while (m->offset < m->n && m->size <= limit)
    measure_piece(w, m);

  if (oldest)
    *oldest = rows;
  return m->size;
}

/* What a coded vector of 'n' rows must save on blocks of 'literal' bytes. */
static size_t margin_for(size_t literal, size_t n)
{
  return literal / MARGIN + n / ROW_MARGIN;
}

/* The margin over blocks of 'literal' bytes that were measured for this
   column. A float32 lattice makes them smaller than they were, and a
   column that saved the margin on what they were would then be written
   as blocks that take more than its coding: so the margin stays that of
   the blocks without their lattices, and the coding still has to be the
   smaller of the two. */
static size_t margin_over(const rws_writer* w, size_t literal, size_t n)
{
  size_t margin = margin_for(literal, n);
  const rws_sample_savings* savings = w->prediction.sample_savings;
  if (savings == NULL || savings->lattice == 0)
    return margin;

  size_t plain = literal + savings->lattice;
  size_t least = margin_for(plain, n);
  if (least >= plain)
    return margin;
  size_t bar = plain - least;
  return bar < literal ? literal - bar : 0;
}

/* Whether blocks of 'literal' bytes, if they were measured, take no more
   than what coding them has to save. */
static bool no_room(const rws_writer* w, size_t literal, size_t n)
{
  return literal && margin_over(w, literal, n) >= literal;
}

/* The least that blocks can take for 'coded' bytes in their place to save
   the margin, or a little more. */
static size_t literal_for(size_t coded, size_t n)
{
  size_t least = coded + n / ROW_MARGIN;
  return least + least / (MARGIN - 1) + 2;
}

/* What the sample says is seldom off by more. Up to literal_for() this,
   there is no telling whether coding wins. */
static size_t likely(double coded)
{
  return (size_t) (coded + coded / 16) + 32;
}

/*
 * The columns of a data frame often follow from one another. The elements of
 * another list, and the variables of an environment, seldom do, and a trial
 * can take as long as writing the vector does. So a trial is passed over
 * after others on vectors of the same length have lost, as rws_trial_due()
 * passes over the blocks of a vector: only vectors of one length can be the
 * contexts of each other. One that was given up before a sample was coded
 * took little time, and does not count.
 *
 * Returns whether to try the vector of 'n' elements that is written next.
 * rws_loose_tried() then takes how it went.
 */
bool rws_loose_due(rws_writer* w, size_t n)
{
  if (!w->policy.try_contexts || !key_rows(n))
    return false;

  rws_contexts* h = contexts_of(&w->histories);
  unsigned at = 0;
  while (at < LOOSE_LENGTHS - 1 && h->loose[at].rows != n)
    at++;
  loose_trials trials = h->loose[at];
  if (trials.rows != n)
    trials = (loose_trials) { .rows = n };
  memmove(h->loose + 1, h->loose, at * sizeof(*h->loose));
  h->loose[0] = trials;
  h->tried = h->won = false;
  h->outside = rws_trial_due(&h->loose[0].backoff, w->stats, RWS_STAT_context_waited);
  return h->outside;
}

void rws_loose_tried(rws_writer* w)
{
  rws_contexts* h = w->histories.contexts;
  h->outside = false;
  if (h->tried)
    rws_trial_tried(&h->loose[0].backoff, h->won, w->stats, RWS_STAT_context_lost);
}

static bool worth_trying(rws_writer* w, size_t n)
{
  if (!w->policy.try_contexts || !key_rows(n))
    return false;

  contexts_of(&w->histories);
  return true;
}

/* From this many rows on, a sample is looked at before all of them are. */
#define LOOK_FIRST_ROWS (4 * (size_t) SAMPLE_ROWS)

/* The first occurrences use scratch space that can have held row
   numbers of a longer column. Check the prefix in use. */
RWS_TAKES(values, count * width) RWS_TAKES(data, n * width)
RWS_TAKES(rows, count) RWS_CHECKS_RANGE(rows, 0, n)
static void gather_firsts(uint8_t* values, const uint8_t* data, const uint32_t* rows, size_t count,
                          unsigned width, size_t n)
{
  bool valid = true;
  for (size_t i = 0; i < count; i++) {
    valid &= rows[i] < n;
    RWS_CHECKED_AT(rows, i, valid);
  }
  if (RWS_UNLIKELY(!valid))
    rws_error("rws: internal error: context row outside its column");
  rws_gather(values, data, rows, count, width RWS_GHOST(, n));
}

/* Whether a sample has as many rows with a value seen before as to expect
   that number_column() gets to the end. A column that it does leaves a
   quarter of its rows to such values. So there are as many pairs of equal
   rows at least, and a sample of 'm' rows has m * m / 4n of them or more,
   wherever they are. This asks for half of that. */
RWS_TAKES(data, n * width) RWS_REQUIRES(n >= LOOK_FIRST_ROWS)
static bool likely_repeats(rws_writer* w, rws_contexts* h, const uint8_t* data, size_t n, unsigned width)
{
  /* Copy the runs of sample_rows() directly. Only the values are
     needed here. */
  size_t m = SAMPLE_ROWS;
  size_t run = m / SAMPLE_RUNS;
  uint8_t* values = rws_writer_scratch(w, m * width);
  for (size_t r = 0; r < SAMPLE_RUNS; r++) {
    size_t length = r + 1 < SAMPLE_RUNS ? run : m - r * run;
    size_t start = (n - length) * r / (SAMPLE_RUNS - 1);
    memcpy(values + r * run * width, data + start * width, length * width);
  }
  size_t repeats = m - number_values(NULL, h, values, m, width, m);
  return (uint64_t) repeats * 8 * n >= (uint64_t) m * m;
}

/*
 * Plan the column 'data' coded from the numbers of 'numbers', which is
 * 'data' or what 'transform' makes of it. Returns the size, if it is
 * under 'ceiling' with the margin, or SIZE_MAX.
 */
RWS_TAKES(data, n * width) RWS_TAKES(numbers, n * width)
static size_t plan_numbers(rws_writer* w, rws_contexts* h, const uint8_t* data, const uint8_t* numbers, size_t n,
                           unsigned width, size_t* literal, size_t ceiling, unsigned transform, unsigned key)
{
  plan* p = &h->chosen;
  *p = (plan) { 0 };
  p->rows = n;
  p->transform = transform;
  p->key = key;

  rws_measure m;
  bool measuring = false;
  if (transform == VALUES && n >= LOOK_FIRST_ROWS) {
    if (likely_repeats(w, h, data, n, width)) {
      /* Blocks that take less than the margin leave nothing to save, and
         numbering a long column takes longer than measuring that much. */
      if (!*literal) {
        measuring = true;
        rws_start_measure(w, &m, data, n * width, width);
        if (rws_measure_to(w, &m, literal_for(0, n)))
          *literal = m.size;
      }
    } else if (h->outside) {
      return SIZE_MAX;
    }
  }
  if (no_room(w, *literal, n))
    return SIZE_MAX;

  size_t most = n / DISTINCT_SHARE;
  if (transform == VALUES && n >= MANY_MIN_ROWS)
    most = n * (DISTINCT_SHARE - 1) / DISTINCT_SHARE;
  p->distinct = number_column(w, h, numbers, n, width, most);
  if (p->distinct < 2)
    return SIZE_MAX;

  /* the distinct values as they would be written, which can leave no room
     for the coded numbers */
  uint8_t* values = rws_writer_scratch(w, p->distinct * width);
  gather_firsts(values, numbers, h->firsts, p->distinct, width, n);
  rws_prediction saved = rws_suspend_prediction(w);
  size_t dictionary = rws_keep_blocks(w, &w->coded_values[transform != VALUES], values, p->distinct * width, width);
  w->prediction = saved;

  /* Columns that code well take well under what their blocks do. Measure
     the blocks no further than it takes to tell: past the values, to code
     anything, and then past what the sample says the numbers take. If the
     numbers do come under what was measured, '*literal' is that and not all
     that the blocks take. If they do not, the rest is measured too, and what
     was coded is weighed against all of it. */
  double estimated = -1;
  size_t coded = SIZE_MAX;
  bool made = false;
  if (!*literal) {
    if (!measuring)
      rws_start_measure(w, &m, data, n * width, width);
    if (!rws_measure_to(w, &m, literal_for(dictionary, n))) {
      estimated = estimate(w, n);
      if (!rws_measure_to(w, &m, literal_for(dictionary + likely(estimated), n))) {
        made = true;
        coded = code_chosen(w, n, width);
        p->margin = margin_over(w, m.size, n);
        size_t size = coded == SIZE_MAX ? coded : coded + dictionary + p->margin;
        if (size < m.size && size < ceiling) {
          *literal = m.size;
          return size;
        }
        rws_measure_to(w, &m, SIZE_MAX);
      }
    }
    *literal = m.size;
  }
  if (ceiling > *literal)
    ceiling = *literal;
  size_t margin = margin_over(w, *literal, n);
  if (dictionary + margin >= ceiling)
    return SIZE_MAX;

  if (estimated < 0)
    estimated = estimate(w, n);
  if (!may_fit(w, estimated, ceiling - dictionary))
    return SIZE_MAX;
  if (!made && !can_fit(w, ceiling - dictionary - margin))
    return SIZE_MAX;
  if (!made)
    coded = code_chosen(w, n, width);
  if (coded == SIZE_MAX)
    return SIZE_MAX;
  p->margin = margin;
  size_t size = coded + dictionary + margin;
  return size < ceiling ? size : SIZE_MAX;
}

/* Each distinct number of a sample counts this many bits more in the
   screen below, for its value, which is written apart. */
#define SCREEN_VALUE_BITS 16

/* ---- choosing a column order ---- */

/* Estimate the bits for a sample with the same model used to choose
   context keys, given the numbers of its 'count' distinct values. Spread
   the cost of those values over the whole column. A sample made up of new
   symbols would look free. INFINITY if it is more than 'limit'. */
RWS_TAKES(numbers, SAMPLE_ROWS)
static double numbered_bits(rws_contexts* h, uint32_t* numbers, size_t count, const uint32_t* key, size_t n, double limit)
{
  coding k = { { key }, key != NULL, 2, false, (uint32_t) count };
  double values = (double) SCREEN_VALUE_BITS * count * SAMPLE_ROWS / (double) n;
  return count_bits(h, &k, numbers, SAMPLE_ROWS, limit - values) + values;
}

static double order_bits(rws_contexts* h, const uint32_t* data, const uint32_t* key, size_t n, double limit)
{
  size_t count = number_values(NULL, h, (const uint8_t*) data, SAMPLE_ROWS, 4, SAMPLE_ROWS / DISTINCT_SHARE);
  return count ? numbered_bits(h, h->symbols, count, key, n, limit) : INFINITY;
}

/* The cost of x alone, given one of the preceding integer keys, or in
   steps. A cost below 'enough' ends the search, as a lower one would not
   change the answer. The scratch vector is overwritten for each
   alternative. */
RWS_TAKES(items, at) RWS_TAKES(rows, SAMPLE_ROWS)
RWS_TAKES(x, SAMPLE_ROWS) RWS_TAKES(scratch, SAMPLE_ROWS)
static double integer_cost(rws_contexts* h, const SEXP* items, unsigned at, size_t n, const uint32_t* rows,
                           const uint32_t* x, uint32_t* scratch, double enough)
{
  size_t count = number_values(NULL, h, (const uint8_t*) x, SAMPLE_ROWS, 4, SAMPLE_ROWS / DISTINCT_SHARE);
  if (!count)
    return INFINITY;
  double best = numbered_bits(h, h->symbols, count, NULL, n, INFINITY);
  for (unsigned k = 1; k <= at && k <= PRUNED && best >= enough; k++) {
    SEXP column = items[at - k];
    if (TYPEOF(column) != INTSXP)
      continue;
    const int* data = INTEGER(column);
    for (size_t j = 0; j < SAMPLE_ROWS; j++)
      scratch[j] = (uint32_t) data[rows[j]];
    best = fmin(best, numbered_bits(h, h->symbols, count, scratch, n, best));
  }
  if (best < enough)
    return best;

  /* last, as these numbers replace those of x */
  for (size_t j = 0; j < SAMPLE_ROWS; j++)
    scratch[j] = x[j] - (j ? x[j - 1] : 0);
  return fmin(best, order_bits(h, scratch, NULL, n, best));
}

/* For x, y, z where x - y is often z, compare writing y and z first
   and coding x - y given z. Charge nothing for z in the original order,
   where a difference predictor may already get it for free. Account for
   losing x as a predictor of y and for predictors already available.
   'data' has the vectors that hold the elements of 'columns'. */
RWS_TAKES(columns, at + 3) RWS_TAKES(data, at + 3)
RWS_REQUIRES(n >= SAMPLE_ROWS && n <= RWS_ORDER_MAX_ROWS)
static bool difference_order(rws_writer* w, const SEXP* columns, const SEXP* data, unsigned at, size_t n)
{
  const SEXP* items = data + at;
  if (TYPEOF(items[0]) != INTSXP || TYPEOF(items[1]) != INTSXP ||
      (TYPEOF(items[2]) != INTSXP && TYPEOF(items[2]) != REALSXP))
    return false;

  RWS_TRUSTED_BOUND(
    (size_t) XLENGTH(items[0]) == n && (size_t) XLENGTH(items[1]) == n && (size_t) XLENGTH(items[2]) == n,
    "orderable() lets in only columns of as many rows, and these hold their elements"
  );
  const int* x = INTEGER(items[0]);
  const int* y = INTEGER(items[1]);
  const int* z = TYPEOF(items[2]) == INTSXP ? INTEGER(items[2]) : NULL;
  const double* d = z ? NULL : REAL(items[2]);
  unsigned hits = 0;
  for (size_t j = 0; j < 64; j++) {
    size_t i = j * n / 64;
    if (x[i] != NA_INTEGER && y[i] != NA_INTEGER && x[i] != y[i] &&
        (double) x[i] - y[i] == (z ? (double) z[i] : d[i]))
      hits++;
  }
  /* Both y and z would precede x. A hit already requires x != y. */
  if (hits < 32 || items[0] == items[2] || rws_column_is_reference(w, columns, at, columns[at]))
    return false;

  uint32_t* rows = rws_writer_scratch(w, 5 * SAMPLE_ROWS * sizeof(uint32_t));
  uint32_t* values = rows + SAMPLE_ROWS;
  uint32_t* other = values + SAMPLE_ROWS;
  uint32_t* differences = other + SAMPLE_ROWS;
  uint32_t* key = differences + SAMPLE_ROWS;
  sample_rows(rows, n, SAMPLE_ROWS);
  for (size_t j = 0; j < SAMPLE_ROWS; j++) {
    size_t i = rows[j];
    values[j] = (uint32_t) x[i];
    other[j] = (uint32_t) y[i];
    differences[j] = values[j] - other[j];
    if (z)
      key[j] = (uint32_t) z[i];
    else {
      uint64_t bits;
      memcpy(&bits, d + i, 8);
      key[j] = (uint32_t) (bits ^ (bits >> 32));
    }
  }

  rws_contexts* h = contexts_of(&w->histories);
  double after = order_bits(h, key, NULL, n, INFINITY);
  if (!isfinite(after) || after < SAMPLE_ROWS / 2)
    return false;
  after += order_bits(h, differences, key, n, INFINITY) + SAMPLE_ROWS / 2;
  double first = integer_cost(h, data, at, n, rows, values, key, after);
  if (!isfinite(first) || after >= first)
    return false;

  /* What y takes without x can use up what the move saves on x. */
  double given = order_bits(h, other, values, n, INFINITY);
  given = fmin(given, order_bits(h, differences, NULL, n, given));
  double most = given + first - after;
  return integer_cost(h, data, at, n, rows, other, key, most) < most;
}

static unsigned column_width(SEXP x)
{
  return TYPEOF(x) == STRSXP ? sizeof(SEXP) : TYPEOF(x) == REALSXP ? 8 : 4;
}

/* Mark stretches of case-level attributes between event-level columns.
   Only the latter change on an appreciable share of adjacent rows. */
static bool changes_often(SEXP x, size_t n)
{
  const uint8_t* p = DATAPTR_RO(x);
  unsigned width = column_width(x);
  unsigned changes = 0;
  for (size_t j = 0; j < 128; j++) {
    size_t i = j * n / 128;
    if (memcmp(p + i * width, p + (i + 1) * width, width) != 0)
      changes++;
  }
  return changes >= 8;
}

/* The numbers of a sample go to h->symbols, unless too many of its values
   are distinct for the context model. Returns how many are, or zero. */
RWS_TAKES(rows, SAMPLE_ROWS) RWS_TAKES(values, SAMPLE_ROWS)
RWS_ENSURES(h->symbols_room >= SAMPLE_ROWS)
static size_t number_sample(rws_contexts* h, SEXP x, const uint32_t* rows, uint64_t* values)
{
  unsigned width = column_width(x);
  const uint8_t* data = DATAPTR_RO(x);
  for (size_t i = 0; i < SAMPLE_ROWS; i++) {
    values[i] = 0;
    memcpy(values + i, data + rows[i] * width, width);
  }
  return number_values(NULL, h, (const uint8_t*) values, SAMPLE_ROWS, 8, SAMPLE_ROWS / DISTINCT_SHARE);
}

/* A long run pushes the keys before it out of the history. Look for one
   just before the run at 'first' that takes at least one bit per row off
   the active column at 'middle' after it, even compared to the preceding
   row. Returns the order that brings the two together, or none. 'data' has
   the vectors that hold the elements of 'items'. */
RWS_TAKES(items, columns) RWS_TAKES(data, columns)
RWS_REQUIRES(first > 0 && first < middle && middle < columns)
RWS_REQUIRES(n >= SAMPLE_ROWS && n <= RWS_ORDER_MAX_ROWS)
static rws_column_order distant_order(
  rws_writer* w,
  const SEXP* items,
  const SEXP* data,
  unsigned columns,
  size_t n,
  unsigned first,
  unsigned middle
) {
  const rws_column_order none = { 0 };
  rws_contexts* h = contexts_of(&w->histories);
  uint64_t* values = rws_writer_scratch(w, SAMPLE_ROWS * (sizeof(uint64_t) + 3 * sizeof(uint32_t)));
  uint32_t* rows = (uint32_t*) (values + SAMPLE_ROWS);
  uint32_t* target = rows + SAMPLE_ROWS;
  uint32_t* previous = target + SAMPLE_ROWS;
  sample_rows(rows, n, SAMPLE_ROWS);
  size_t count = number_sample(h, data[middle], rows, values);
  if (!count)
    return none;
  memcpy(target, h->symbols, SAMPLE_ROWS * sizeof(uint32_t));
  double before = numbered_bits(h, target, count, NULL, n, INFINITY);
  if (before < SAMPLE_ROWS)
    return none;
  for (size_t j = 0; j < SAMPLE_ROWS; j++)
    previous[j] = j ? target[j - 1] : UINT32_MAX;
  before = fmin(before, numbered_bits(h, target, count, previous, n, before));

  unsigned distance = 1;
  while (number_sample(h, data[first - distance], rows, values) < 2 ||
         numbered_bits(h, target, count, h->symbols, n, before - SAMPLE_ROWS) + SAMPLE_ROWS >= before) {
    if (distance == first || distance == PRUNED)
      return none;
    distance++;
    RWS_BOUND(distance <= first);
  }

  /* Write the end of the run before all the other columns, which stay in
     order. The 13 to 18 columns left of it let PRUNED columns after it have
     the key, and can still have it themselves. The columns that change most
     are then the newest, and a later table's row map can take its rows only
     from the newest number columns (#823). */
  unsigned key = first - distance;
  if (!rws_column_is_reference(w, items, key, items[key]))
    return (rws_column_order) { 0, key + RWS_CONTEXT_KEYS + 1 - PRUNED, middle };

  /* But a reference does not enter the history again, so no order brings
     such a key nearer. Move the active columns to where it is, up to one of
     mostly distinct values, which cannot use the context model. */
  unsigned end = middle + 1;
  while (end < columns && end - middle < PRUNED && number_sample(h, data[end], rows, values))
    end++;
  return (rws_column_order) { first, middle, end };
}

/* For columns that all have plain elements, and no more of them than
   RWS_ORDER_MAX_COLUMNS. */
rws_column_order rws_plan_column_order(rws_writer* w, const SEXP* items, unsigned columns, size_t rows)
{
  /* Asking a wrapper for its data can copy them: see rws_plain_elements(). */
  SEXP data[RWS_ORDER_MAX_COLUMNS];
  for (unsigned i = 0; i < columns; i++)
    data[i] = rws_plain_elements(w, items[i]);
  RWS_TRUSTED_PLAIN(data, "they are what holds the elements, and not ALTREP");

  if (w->policy.try_context_steps && w->histories.derive) {
    for (unsigned i = 0; i + 2 < columns; i++) {
      if (difference_order(w, items, data, i, rows))
        return (rws_column_order) { i, i + 1, i + 3 };
    }
  }
  if (columns > RWS_CONTEXT_KEYS + 1) {
    unsigned first = 0;
    for (unsigned i = 0; i < columns; i++) {
      if (!changes_often(data[i], rows))
        continue;
      if (first && i - first >= RWS_CONTEXT_KEYS && !rws_column_is_reference(w, items, i, items[i])) {
        rws_column_order order = distant_order(w, items, data, columns, rows, first, i);
        if (order.end)
          return order;
      }
      first = i + 1;
    }
  }
  return (rws_column_order) { 0 };
}

/* ---- steps and differences ---- */

/* The differences of a column are tried with at most this many of the
   newest derived keys of its rows that keep them exact. */
#define DIFFERENCE_KEYS 8

/* Coding a row takes as long in a trial that saves a few bytes as in one
   that saves most of a column. So the sample has to put a transform under
   what the column takes by a byte for this many rows, unless the column is
   no longer than the first screen and costs little to try. plan_transform()
   has one more exception. This is for the trial alone: what is then coded
   has to save what margin_over() says. */
#define GAIN_ROWS 96

/* How many times its limit the screen on SCREEN_ROWS rows may put a
   transform at that is still scored on SAMPLE_ROWS rows. Fewer rows make
   more of learning the numbers. */
#define SCREEN_EXCESS 1.5

typedef struct candidate {
  unsigned transform;
  unsigned key;
  const rws_source* source; /* of DIFFERENCES */
  bool ruled_out;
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
   INFINITY if that is 'most' or more, or if plan_numbers() would refuse
   the column: for more distinct numbers than it takes, or for one, when
   the sample is every row. */
static double screen(rws_writer* w, uint8_t kind, const uint8_t* x, const candidate* c, const uint32_t* rows,
                     size_t m, size_t n, double most)
{
  rws_contexts* h = w->histories.contexts;
  if (w->stats != NULL)
    w->stats->transform_rows += m;

  table64* seen = &h->lookup;
  empty_table(seen);
  h->symbols = grow(h->symbols, &h->symbols_room, m, sizeof(uint32_t));
  size_t limit = n / DISTINCT_SHARE;
  uint32_t distinct = 0;
  for (size_t j = 0; j < m; j++) {
    bool inserted = false;
    uint32_t* number = find(seen, transformed(kind, x, c, rows[j]), true, &inserted);
    if (inserted) {
      if (distinct == limit || (double) SCREEN_VALUE_BITS * distinct >= most)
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
  double values = (double) SCREEN_VALUE_BITS * distinct;
  double bits = count_bits(h, &k, h->symbols, m, most - values) + values;
  return bits < most ? bits : INFINITY;
}

/* The candidate that takes the fewest bits for the 'm' rows at 'rows', or
   NULL if plan_numbers() would refuse them all. */
static candidate* best_candidate(rws_writer* w, uint8_t kind, const uint8_t* data, candidate* candidates,
                                 unsigned count, const uint32_t* rows, size_t m, size_t n, double* bits)
{
  candidate* best = NULL;
  *bits = INFINITY;
  for (unsigned j = 0; j < count; j++) {
    if (candidates[j].ruled_out)
      continue;
    double b = screen(w, kind, data, &candidates[j], rows, m, n, *bits);
    if (b < *bits) {
      *bits = b;
      best = &candidates[j];
    }
  }
  return best;
}

/* The steps, then the differences from each derived key of 'n' rows that
   keeps them exact, newest first. Returns how many. */
static unsigned transform_candidates(rws_writer* w, uint8_t kind, size_t n, const uint32_t* rows, size_t m,
                                     candidate* out)
{
  unsigned count = 0;
  out[count++] = (candidate) { STEPS, 0, NULL, false };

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
    out[count++] = (candidate) { DIFFERENCES, found[j], key, false };
  }
  return count;
}

/* Keep what the trial of the values planned while another is tried, or
   take it back. */
RWS_SWAPS(h->out, h->kept_out) RWS_SWAPS(h->firsts, h->kept_firsts) static void swap_kept(rws_contexts* h)
{
  swap_coded(h);
  uint32_t* firsts = h->firsts;
  size_t firsts_room = h->firsts_room;
  h->firsts_room = h->kept_firsts_room;
  h->firsts = h->kept_firsts;
  h->kept_firsts_room = firsts_room;
  h->kept_firsts = firsts;
}

/*
 * Whether the steps of an integer or double column, or its differences
 * from a derived key, code in less than 'best', what h->chosen takes for
 * its values or SIZE_MAX. Only the one that SCREEN_ROWS rows code in the
 * fewest bits with no context is tried in full, and only if the bits of
 * SAMPLE_ROWS rows say that it is worth it. Returns the smaller size, with
 * its plan in h->chosen, and sets '*stepped' if that trial was made: it
 * takes the arrays of trim_steps(), and its plan is written from them.
 */
RWS_TAKES(data, n * (kind == RWS_VALUE(RWS_INT) ? 4 : 8)) RWS_TAKES(stepped, 1)
RWS_REQUIRES(n <= RWS_CONTEXT_MAX_ROWS)
static size_t plan_transform(rws_writer* w, rws_contexts* h, const uint8_t* data, size_t n, uint8_t kind,
                             size_t* literal, size_t best, bool* stepped)
{
  /* What the column takes without a transform, if it was measured. For
     values that are coded that has the margin in it, and the sample's score
     of a transform has not. Contexts will take some off that score. Without
     this lead, flight_tables loses a difference that saves 293 KB. */
  size_t before = best != SIZE_MAX ? best : *literal;
  size_t gain = n > SCREEN_ROWS ? n / GAIN_ROWS : 0;
  if (before && before <= gain)
    return best;

  unsigned width = kind == RWS_INT ? 4 : 8;
  if (kind == RWS_REAL && !whole((const double*) data, NULL, n))
    return best;

  size_t few = n < SCREEN_ROWS ? n : SCREEN_ROWS;
  size_t m = n < SAMPLE_ROWS ? n : SAMPLE_ROWS;
  h->screen.data = grow(h->screen.data, &h->screen.room, m, sizeof(uint32_t));
  uint32_t* rows = h->screen.data;
  sample_rows(rows, n, few);

  candidate candidates[1 + DIFFERENCE_KEYS];
  unsigned count = transform_candidates(w, kind, n, rows, few, candidates);

  /* the best whose key keeps the differences exact on every row, as it
     does on the sample */
  candidate* c;
  double bits;
  for (;;) {
    c = best_candidate(w, kind, data, candidates, count, rows, few, n, &bits);
    if (c == NULL)
      return best;
    if (c->source == NULL || c->source->width != 8 || whole((const double*) c->source->data, NULL, n))
      break;
    c->ruled_out = true;
  }

  if (!*literal)
    *literal = rws_payload_cost(w, data, n * width, width, SIZE_MAX);
  if (best == SIZE_MAX)
    before = *literal;

  /* Contexts did nothing for these values, but can still do much for a
     difference: an arrival less its schedule is the delay, which may be a
     column of its own. The sample is scored without them. */
  if (best == SIZE_MAX && c->transform == DIFFERENCES)
    gain = 0;

  /* A trial costs what the values' did. Contexts seldom take a transform
     that the sample puts at what the values take, or more, below them. */
  if (before <= gain)
    return best;
  double most = (double) (before - gain) * 8 / (double) n;
  if (few < m) {
    if (bits >= SCREEN_EXCESS * most * (double) few)
      return best;
    sample_rows(rows, n, m);
    bits = screen(w, kind, data, c, rows, m, n, most * (double) m);
  }
  if (bits >= most * (double) m)
    return best;

  *stepped = true;
  if (w->stats != NULL)
    w->stats->transform_trials++;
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

/*
 * The size of a logical, integer or double column of a table, coded, if
 * that is smaller by MARGIN than its ordinary blocks, for
 * rws_write_contexts() to write; or SIZE_MAX. '*literal' is the size of
 * the blocks if an earlier trial measured them, or zero, and gets it if
 * this trial measures them. For a column that is smaller coded, it can be
 * that of the first blocks alone, which already take more.
 */
size_t rws_plan_contexts(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t kind, size_t* literal)
{
  if (!worth_trying(w, n))
    return SIZE_MAX;

  rws_contexts* h = w->histories.contexts;
  rws_sample_savings saved = { 0 };
  w->prediction.sample_savings = &saved;
  size_t size = plan_numbers(w, h, data, data, n, width, literal, SIZE_MAX, VALUES, 0);
  bool stepped = false;
  if (w->policy.try_context_steps && (kind == RWS_INT || kind == RWS_REAL) && !no_room(w, *literal, n))
    size = plan_transform(w, h, data, n, kind, literal, size, &stepped);
  w->prediction.sample_savings = NULL;
  release_model(h);
  if (!stepped)
    trim_steps(h);
  h->won = h->won || size != SIZE_MAX;
  return size;
}

static void write_header(rws_writer* w, const plan* p)
{
  rws_add_feature(&w->versions, RWS_VERSION_CONTEXTS);
  if (p->transform != VALUES)
    rws_add_feature(&w->versions, RWS_VERSION_CONTEXT_STEPS);
  if (p->transform == DIFFERENCES) {
    rws_add_feature(&w->versions, RWS_VERSION_DERIVED);
    if (rws_names_mapped(p->key))
      rws_add_feature(&w->versions, RWS_VERSION_MAPPED_KEYS);

    /* every row of the key, which a reader keeps past the first
       RWS_DERIVED_KEY_BYTES only in such a file */
    const rws_source* key = rws_derived_key(&w->histories, p->key, p->rows);
    if (key->bytes > key->plain)
      rws_add_feature(&w->versions, RWS_VERSION_LONG_KEYS);
  }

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
    w->stats->values[RWS_STAT_contexts]++;
}

/* Write the column that rws_plan_contexts() last planned. */
void rws_write_contexts(rws_writer* w, const uint8_t* data, unsigned width)
{
  rws_contexts* h = w->histories.contexts;
  const plan* p = &h->chosen;
  write_header(w, p);
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);

  size_t bytes = p->distinct * width;
  uint8_t* values = rws_writer_scratch(w, bytes);
  gather_firsts(
    values,
    p->transform != VALUES ? h->transformed : data,
    h->firsts,
    p->distinct,
    width,
    p->rows
  );
  rws_prediction saved = rws_suspend_prediction(w);
  rws_write_kept(w, &w->coded_values[p->transform != VALUES], values, bytes, width);
  w->prediction = saved;
  write_coded(w);
  if (w->stats != NULL && p->transform != VALUES)
    w->stats->values[p->transform == STEPS ? RWS_STAT_context_steps : RWS_STAT_context_differences]++;
  rws_writer_progress(w, (p->rows - p->distinct) * width);
}

/* Number the 'n' rows of a column by the dictionary of 'distinct' strings
   in 'table', into h->chosen and h->symbols. */
RWS_TAKES(strings, n) RWS_REQUIRES(n <= RWS_CONTEXT_MAX_ROWS && table->capacity > 0) RWS_STEADY(table)
static void number_indices(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct)
{
  rws_contexts* h = w->histories.contexts;
  plan* p = &h->chosen;
  *p = (plan) { 0 };
  p->rows = n;
  p->distinct = distinct;
  /* strings have no steps */
  trim_steps(h);
  h->symbols = grow(h->symbols, &h->symbols_room, n, sizeof(uint32_t));
  for (size_t i = 0; i < n; i++) {
    if (i % LOOK_ROWS == 0 && i != 0)
      rws_writer_poll(w);
    h->symbols[i] = table->ids[rws_table_find(table, strings[i])];
  }
}

/* The size of the indices of h->symbols coded, if that is smaller than
   'literal' by the margin, or SIZE_MAX. */
static size_t code_indices(rws_writer* w, size_t n, size_t literal)
{
  rws_contexts* h = w->histories.contexts;
  size_t margin = margin_for(literal, n);
  if (margin >= literal)
    return SIZE_MAX;

  size_t size = SIZE_MAX;
  if (may_fit(w, estimate(w, n), literal) && can_fit(w, literal - margin))
    size = code_chosen(w, n, sizeof(uint32_t));
  release_model(h);
  if (size == SIZE_MAX || !rws_context_saves(size, literal, n))
    return SIZE_MAX;
  h->won = true;
  return size;
}

size_t rws_planned_margin(const rws_writer* w)
{
  return w->histories.contexts->chosen.margin;
}

/* Whether 'coded' bytes in place of 'literal' bytes of 'n' rows save the
   margin that a coded layout has to. */
bool rws_context_saves(size_t coded, size_t literal, size_t n)
{
  return coded + margin_for(literal, n) < literal;
}

/* The least that another layout can take for 'coded' bytes to save the
   margin over it, or a little more. */
size_t rws_context_rival(size_t coded, size_t n)
{
  return literal_for(coded, n);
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

  number_indices(w, strings, n, table, distinct);
  rws_sample_savings saved = { 0 };
  w->prediction.sample_savings = &saved;
  rws_contexts* h = w->histories.contexts;
  const plan* p = &h->chosen;
  index_measure m = measure_index(w, h->symbols, n);

  /* Blocks that take next to nothing leave the coded indices nothing to
     save. Many dictionaries of a wide table are like that, and choosing
     contexts for them takes longer than measuring them. */
  size_t literal = index_cost(w, &m, literal_for(0, n));
  if (m.offset == n && !rws_context_saves(0, literal + varint_size(p->rows) + varint_size(p->distinct), n)) {
    w->prediction.sample_savings = NULL;
    return false;
  }

  /* As in plan_numbers(), measure the blocks only as far as they have to go
     for the coded indices to win, if the sample is right. */
  double estimated = estimate(w, n);
  size_t limit = literal_for(likely(estimated), n);
  literal = index_cost(w, &m, limit);
  size_t size = SIZE_MAX;
  bool made = literal > limit;
  if (made)
    size = code_chosen(w, n, sizeof(uint32_t));
  if (size == SIZE_MAX || !rws_context_saves(size, literal, n)) {
    literal = index_cost(w, &m, SIZE_MAX) + varint_size(p->rows) + varint_size(p->distinct);
    size_t margin = margin_for(literal, n);
    if (margin >= literal || !may_fit(w, estimated, literal))
      size = SIZE_MAX;
    else if (!made)
      size = can_fit(w, literal - margin) ? code_chosen(w, n, sizeof(uint32_t)) : SIZE_MAX;
  }
  release_model(h);
  w->prediction.sample_savings = NULL;
  bool won = size != SIZE_MAX && rws_context_saves(size, literal, n);
  h->won = h->won || won;
  return won;
}

/* The most strings that a coded dictionary of a column of 'n' rows can
   have, as many distinct values as a coded vector can, or zero if the
   writer does not try one. Only a coded dictionary can have more strings
   than RWS_DICTIONARY_MAX. A column of more than LABEL_ROWS rows can
   have no more than one of that many, which bounds the writer's table of
   them, which it keeps for the next column, and the passes over them. */
#define LABEL_ROWS ((size_t) 1 << 21)

size_t rws_context_labels(rws_writer* w, size_t n)
{
  if (!w->policy.try_contexts || !key_rows(n))
    return 0;
  return (n < LABEL_ROWS ? n : LABEL_ROWS) / DISTINCT_SHARE;
}

/*
 * For a dictionary of more strings than RWS_DICTIONARY_MAX (#485), whose
 * column's references cost 'references' bytes as write_strings() writes
 * them: the size of its coded indices, header included, if that is smaller
 * than the references by the margin, or SIZE_MAX.
 */
size_t rws_plan_context_labels(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct,
                               size_t references)
{
  if (!worth_trying(w, n) || distinct < 2 || !rws_context_saves(0, references, n))
    return SIZE_MAX;

  number_indices(w, strings, n, table, distinct);
  return code_indices(w, n, references);
}

/* The header of the dictionary that rws_plan_context_indices() planned,
   to be followed by its strings and rws_write_context_indices(). */
void rws_write_context_header(rws_writer* w)
{
  const plan* p = &w->histories.contexts->chosen;
  if (p->distinct > RWS_DICTIONARY_MAX)
    rws_add_feature(&w->versions, RWS_VERSION_LARGE_CONTEXTS);
  write_header(w, p);
}

/* Its coded indices. Returns them, for the writer's histories. */
const uint32_t* rws_write_context_indices(rws_writer* w)
{
  rws_contexts* h = w->histories.contexts;
  write_coded(w);
  rws_writer_progress(w, h->chosen.rows * sizeof(uint32_t));
  return h->symbols;
}

/* ---- the reader ---- */

/* The key that a file names 'pick', or NULL if there is none. */
static context_key* named_key(const rws_contexts* h, uint64_t pick)
{
  if (h == NULL || pick == 0 || pick > h->kept)
    return NULL;
  return (context_key*) &h->keys[pick - 1];
}

/* Read what comes in place of the length, up to the distinct values.
   Returns the rows. */
size_t rws_context_shape(rws_reader* r, rws_context_plan* shape, uint8_t kind)
{
  if (!rws_has_feature(r->block_versions, RWS_VERSION_CONTEXTS))
    rws_corrupt("invalid coded column");

  uint64_t rows = rws_get_varint(r);
  uint64_t distinct = rws_get_varint(r);
  unsigned model = rws_get_u8(r);
  unsigned levels = rws_get_u8(r);
  unsigned transform = (model & MODEL_TRANSFORM) >> TRANSFORM_SHIFT;
  if (!key_rows(rows) || distinct == 0 || distinct > rows ||
      (model & ~(unsigned) (MODEL_WEIGHT | MODEL_ALL_LEVELS | MODEL_TRANSFORM)) ||
      (model & MODEL_WEIGHT) == MODEL_WEIGHT || levels > RWS_CONTEXT_LEVELS)
    rws_corrupt("invalid coded column");
  if (transform != VALUES &&
      (!rws_has_feature(r->block_versions, RWS_VERSION_CONTEXT_STEPS) || transform > DIFFERENCES ||
                              (kind != RWS_INT && kind != RWS_REAL)))
    rws_corrupt("invalid coded column");

  const rws_contexts* h = r->histories.contexts;
  for (unsigned j = 0; j < levels; j++) {
    uint64_t pick = rws_get_varint(r);
    const context_key* key = named_key(h, pick);
    if (pick != 0 && (key == NULL || key->rows != rows))
      rws_corrupt("invalid context key");
    shape->picks[j] = (unsigned) pick;
  }

  /* An integer vector takes the differences of an integer key. */
  shape->key = NULL;
  if (transform == DIFFERENCES) {
    uint64_t key = rws_get_varint(r);
    if (rws_has_feature(r->block_versions, RWS_VERSION_DERIVED))
      shape->key = rws_derived_key(&r->histories, key, (size_t) rows);
    if (shape->key == NULL || (kind == RWS_INT && shape->key->width != 4))
      rws_corrupt("invalid derived key");
  }

  uint64_t coded = rws_get_varint(r);
  if (coded < 8 || coded > r->input_size || rows * sizeof(uint32_t) > coded * (uint64_t) RWS_MAX_EXPANSION)
    rws_corrupt("invalid coded column");

  shape->rows = (size_t) rows;
  shape->distinct = (size_t) distinct;
  shape->model = model;
  shape->levels = levels;
  shape->coded = (size_t) coded;
  return (size_t) rows;
}

/* Decode the numbers of a column into 'symbols', from the coded bytes that
   come next. What they come to counts toward the next look for an
   interrupt as the caller makes it. */
RWS_TAKES(symbols, shape->rows)
static void read_symbols(rws_reader* r, const rws_context_plan* shape, uint32_t* symbols)
{
  rws_contexts* h = contexts_of(&r->histories);
  uint8_t* out = grow(h->out, &h->out_room, shape->coded, 1);
  h->out = out;
  rws_get_bytes(r, out, shape->coded);

  plan p = { shape->levels, { 0 }, shape->model, shape->rows, shape->distinct, shape->coded, VALUES, 0 };
  coding k = coding_of(&p, shape->model);
  for (unsigned j = 0; j < shape->levels; j++) {
    unsigned pick = shape->picks[j];
    k.ids[j] = pick ? key_ids(&r->histories, named_key(h, pick)) : NULL;
  }

  /* A limit of RWS_CONTEXT_MAX_CONTEXTS or more never comes into play. */
  bool limited = shape->coded < RWS_CONTEXT_MAX_CONTEXTS / RWS_CONTEXTS_PER_BYTE;
  h->most_contexts = limited ? shape->coded * RWS_CONTEXTS_PER_BYTE : 0;

  coder c = { DECODE, 0, ~UINT64_C(0), 0, NULL, shape->coded, 0, 1, 1, 0, INFINITY, NULL, true };
  c.in = out;
  for (int i = 0; i < 8; i++)
    c.code = (c.code << 8) | take(&c);
  RWS_TRUSTED("only what encodes adds to 'out'");
  run(h, &k, symbols, shape->rows, &c, DECODE);
  h->most_contexts = 0;
  release_model(h);

  /* encode() ends with all the digits of 'low', which leave nothing over */
  if (c.at != shape->coded || c.code != 0)
    rws_corrupt("invalid coded column");
}

/* The numbers of a dictionary's rows, which are the reader's until the next
   one. The vector of strings they are for has no room for numbers.
   read_coded_dictionary() checks each number as it looks it up. */
const uint32_t* rws_read_context_symbols(rws_reader* r, const rws_context_plan* shape)
{
  rws_contexts* h = contexts_of(&r->histories);
  uint32_t* symbols = grow(h->symbols, &h->symbols_room, shape->rows, sizeof(uint32_t));
  h->symbols = symbols;
  read_symbols(r, shape, symbols);
  return symbols;
}

/* Check each batch before indexing. A writer uses every value in
   the dictionary, so one of the batches must use the last one. */
RWS_TAKES(data, n * width) RWS_TAKES(values, distinct * width)
RWS_TAKES(numbers, n) RWS_CHECKS_RANGE(numbers, 0, distinct)
RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(n <= 256 && distinct <= RWS_CONTEXT_MAX_ROWS)
static bool gather_values(
  uint8_t* data,
  const uint8_t* values,
  const uint32_t* numbers,
  size_t n,
  unsigned width,
  size_t distinct
) {
  bool valid = true, last = false;
  for (size_t i = 0; i < n; i++) {
    valid &= numbers[i] < distinct;
    last |= numbers[i] == distinct - 1;
    RWS_CHECKED_AT(numbers, i, valid);
  }
  if (!valid)
    rws_corrupt("invalid coded column");
  rws_gather(data, values, numbers, n, width RWS_GHOST(, distinct));
  return last;
}

/* Put the 'n' values that 'symbols' numbers into 'data', of which 'symbols'
   can be the last four bytes for each row: a row's value ends no later
   than the number of the row after it starts. */
RWS_TAKES(data, n * width) RWS_TAKES(symbols, n)
RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(n <= LOOK_ROWS)
RWS_TAKES(values, distinct * width) RWS_REQUIRES(distinct <= RWS_CONTEXT_MAX_ROWS)
static bool place_values(
  uint8_t* data,
  const uint8_t* values,
  const uint32_t* symbols,
  size_t n,
  unsigned width,
  size_t distinct
) {
  uint32_t numbers[256];
  const size_t most = sizeof(numbers) / sizeof(numbers[0]);
  bool last = false;
  for (size_t start = 0; start < n; start += most) {
    size_t count = n - start < most ? n - start : most;
    memcpy(numbers, symbols + start, count * sizeof(uint32_t));
    last |= gather_values(data + start * width, values, numbers, count, width, distinct);
  }
  return last;
}

/* The 'n' elements of 'data' from its steps, or its differences from
   'key', which it holds, as the writer took them. The sums of doubles are
   exact, but rounding down makes those that cancel -0, which no column of
   whole numbers here holds. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(n <= RWS_CONTEXT_MAX_ROWS)
static void undo_transform(uint8_t* data, size_t n, unsigned width, unsigned transform, const rws_source* key)
{
  RWS_TRUSTED_BOUND(
    transform == STEPS || key->bytes >= n * key->width,
    "rws_context_shape() takes differences only from a key that rws_derived_key() checked covers the column"
  );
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
   coded numbers. 'data' has room for shape->rows elements, and for their
   numbers until each is replaced by its value. */
void rws_read_contexts(rws_reader* r, const rws_context_plan* shape, uint8_t* data, unsigned width)
{
  rws_contexts* h = contexts_of(&r->histories);
  size_t bytes = shape->distinct * width;
  uint8_t* values = grow(h->values, &h->values_room, bytes, 1);
  h->values = values;
  rws_get_bytes(r, values, bytes);

  uint32_t* symbols = (uint32_t*) data + (width / sizeof(uint32_t) - 1) * shape->rows;
  read_symbols(r, shape, symbols);

  /* The values can be as many as a quarter of the rows, and far apart. */
  bool last = false;
  for (size_t start = 0; start < shape->rows; start += LOOK_ROWS) {
    if (start != 0)
      R_CheckUserInterrupt();

    size_t count = shape->rows - start > LOOK_ROWS ? LOOK_ROWS : shape->rows - start;
    last |= place_values(data + start * width, h->values, symbols + start, count, width, shape->distinct);
  }
  if (!last)
    rws_corrupt("invalid coded column");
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
    rws_no_memory("rws: cannot allocate a context model");

  plan p = { levels, { 0 }, model, n, distinct, 0, VALUES, 0 };
  coding k = coding_of(&p, model);
  for (unsigned j = 0; j < levels; j++)
    k.ids[j] = ids[j];
  encode(NULL, h, &k, (uint32_t*) symbols, n);
  uint8_t* out = h->out;
  *size = h->out_size;
  h->out = NULL;
  rws_free_contexts(h);
  return out;
}

/* For tests: the bits of the same numbers, at most SAMPLE_ROWS of them, or
   INFINITY past 'limit': as run() counts them, as a sample's with the last
   level on trial, and as a sample's with every level chosen. */
void rws_context_bits(const uint32_t* symbols, size_t n, size_t distinct, unsigned model, unsigned levels,
                      const uint32_t* const* ids, double limit, double bits[3])
{
  if (n > SAMPLE_ROWS || distinct > n)
    rws_error("rws: a sample has at most %d rows, and no more numbers than rows", (int) SAMPLE_ROWS);

  rws_contexts* h = calloc(1, sizeof(rws_contexts));
  if (h == NULL)
    rws_no_memory("rws: cannot allocate a context model");

  sample* s = &h->sample;
  s->m = n;
  s->alphabet = (uint32_t) distinct;
  s->data = grow(NULL, &s->room, (2 + (size_t) levels) * n + 1, sizeof(uint32_t));
  memcpy(s->data + n, symbols, n * sizeof(uint32_t));

  plan p = { levels, { 0 }, model, n, distinct, 0, VALUES, 0 };
  coding k = coding_of(&p, model);
  unsigned keys[RWS_CONTEXT_LEVELS] = { 0 };
  for (unsigned j = 0; j < levels; j++) {
    keys[j] = j + 1;
    k.ids[j] = ids[j];
    if (ids[j] != NULL)
      memcpy(s->data + (2 + (size_t) j) * n, ids[j], n * sizeof(uint32_t));
  }
  bits[0] = count_bits(h, &k, s->data + n, n, limit);

  /* A trial that stops at the limit leaves its level unfinished, as those
     that lose do. The next one starts over. */
  struct tally* t = start_tally(h);
  p.levels = 0;
  bits[1] = sample_bits(h, s, &p, -1, model, keys, levels, limit);
  while (p.levels < levels) {
    int pick = ids[p.levels] != NULL ? (int) keys[p.levels] : 0;
    bits[1] = sample_bits(h, s, &p, pick, model, keys, levels, limit);
    sample_bits(h, s, &p, pick, model, keys, levels, INFINITY);
    keep_trial(t);
    take_best(t, &p);
    p.levels++;
  }
  bits[2] = sample_bits(h, s, &p, -1, model, keys, levels, limit);
  rws_free_contexts(h);
}

/* For tests: the first 'count' ids whose contexts, as those of a key at
   the first level, start in the first 1/256 of a table of any size. */
void rws_context_clustered_ids(uint32_t* ids, size_t count)
{
  size_t found = 0;
  for (uint64_t id = 0; found < count && id <= UINT32_MAX; id++) {
    if (rws_value_slot(extend(ROOT_HASH, UINT64_C(1) << 32 | id), 56) == 0)
      ids[found++] = (uint32_t) id;
  }
  if (found < count)
    rws_error("rws: only %d ids have contexts that start in the first 1/256 of a table", (int) found);
}
