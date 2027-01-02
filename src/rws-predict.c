/*
 * Optional prediction of numeric payloads. This operates on the bytes that
 * were already serialized, never on references to R objects. A key can be
 * lossy: it selects a prediction, and the residual corrects every miss.
 */

#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

/* Integer keys must be reproducible by a reader on a different machine.
   Compare the bytes on conversion back, including for subnormals and -0.
   INT32_MIN is reserved for a single pattern stored verbatim. */
RWS_TAKES(bytes, 8)
static inline int32_t whole_number(const uint8_t* bytes)
{
  double x;
  memcpy(&x, bytes, 8);
  if (!(x >= -INT32_MAX && x <= INT32_MAX))
    return INT32_MIN;

  int32_t value = (int32_t) x;
  double exact = (double) value;
  return memcmp(&exact, bytes, 8) == 0 ? value : INT32_MIN;
}

#define SAMPLE_KEYS 4
#define SAMPLE_ROWS 8192
#define LOOKUP_SAMPLE 256
#define FULL_SAMPLE 1024
#define SCORE_GROUP 64

/* Fractional doubles are expensive to turn into keys. Keep them if a
   small sample shows repeats (useful for lookup), or at least half the
   sample consists of whole numbers (useful for subtraction). */
RWS_TAKES(data, count * 8) RWS_REQUIRES(count > 0 && count <= UINT32_MAX)
static bool useful_key(const uint8_t* data, size_t count)
{
  unsigned whole = 0;
  for (size_t j = 0; j < 64; j++)
    whole += whole_number(data + 8 * (j * count / 64)) != INT32_MIN;
  if (whole >= 32)
    return true;

  uint64_t values[256];
  bool used[256] = { false };
  unsigned repeats = 0;
  for (size_t j = 0; j < LOOKUP_SAMPLE; j++) {
    double x;
    memcpy(&x, data + 8 * (j * count / LOOKUP_SAMPLE), 8);
    if (isnan(x)) /* NA and other NaNs alone do not make a useful key */
      continue;
    uint64_t bits;
    memcpy(&bits, &x, 8);
    size_t slot = ((bits ^ (bits >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) >> 56;
    if (used[slot] && values[slot] == bits && ++repeats == 2)
      return true;
    values[slot] = bits;
    used[slot] = true;
  }
  return false;
}

/* A block's header has the row it starts at in 32 bits. */
typedef char rws_key_rows_fit[RWS_KEY_ROWS + RWS_KEY_EXTRA_BYTES / sizeof(uint16_t) <= UINT32_MAX ? 1 : -1];

/* How many of its rows each key keeps, newest first: see
   RWS_KEY_EXTRA_BYTES. A sampling writer has the newest few of a reader's
   keys, and the rows of those depend on none of the others. A key that no
   longer keeps all its rows gives back the codes it has for the rest. */
static void limit_keys(rws_keys* keys, unsigned slots)
{
  size_t left = RWS_KEY_EXTRA_BYTES / sizeof(uint16_t);
  bool whole = true;
  RWS_GHOST(size_t length = keys[0].length; unsigned width = keys[0].width;)
  for (unsigned i = 0; i < slots; i++) {
    RWS_BOUND(keys[0].length == length && keys[0].width == width);
    rws_keys* key = &keys[i];
    size_t extra = key->length > RWS_KEY_ROWS ? key->length - RWS_KEY_ROWS : 0;
    whole = whole && extra <= left;
    if (whole) {
      left -= extra;
      continue;
    }
    /* nothing of a key that the writer passed over is kept */
    if (key->kept <= RWS_KEY_ROWS)
      continue;

    key->kept = RWS_KEY_ROWS;
    if (key->values) {
      uint16_t* values = realloc(key->values, RWS_KEY_ROWS * sizeof(uint16_t));
      if (values != NULL) {
        RWS_GHOST(key->values_room = RWS_KEY_ROWS;)
        key->values = values;
      }
    }
  }
}

/* Let go of the elements that a key's codes are made from. */
static void drop_source(rws_histories* histories, rws_keys* key)
{
  key->source = NULL;
  rws_drop_copy(key->shared);
  key->shared = NULL;
  rws_release_lender(histories, &key->lender);
}

/* The next key, of a vector of 'length' elements. A skipped column still
   advances the history. Reuse the oldest buffer without retaining its row
   count or a pointer into the original vector, unless it has the codes of
   rows past RWS_KEY_ROWS: a key that is never converted would hold those
   outside what limit_keys() counts. */
RWS_REQUIRES(length <= SIZE_MAX / 16)
RWS_ENSURES(result->length == length && result->width == 0)
static rws_keys* next_key(rws_histories* histories, size_t length)
{
  rws_key_history* history = &histories->lookup;
  unsigned slots = history->sampled ? SAMPLE_KEYS : RWS_KEY_COLUMNS;
  rws_keys* keys = history->keys;
  drop_source(histories, &keys[slots - 1]);
  uint16_t* values = keys[slots - 1].values;
  if (keys[slots - 1].kept > RWS_KEY_ROWS) {
    free(values);
    values = NULL;
  }

  memmove(keys + 1, keys, (slots - 1) * sizeof(*keys));
  keys[0] = (rws_keys) { .values = values, .length = length, .kept = length };
  limit_keys(keys, slots);
  return keys;
}

/* Room for the codes of the rows that a key keeps. */
RWS_PRESERVES(key, source) RWS_PRESERVES(key, width) RWS_PRESERVES(key, length) RWS_PRESERVES(key, kept)
RWS_PRESERVES(key, source_room) RWS_ENSURES(key->values_room == key->kept)
static void reserve_keys(rws_histories* histories, rws_keys* key)
{
  uint16_t* values = realloc(key->values, key->kept * sizeof(uint16_t));
  if (values == NULL)
    rws_no_memory("rws: cannot allocate prediction keys");
  RWS_GHOST(key->values_room = key->kept;)
  key->values = values;
  if (histories->stats)
    histories->stats->values[RWS_STAT_predict_key_rows] += key->kept;
}

/* The sample and the full conversion must use the same 16-bit codes. */
RWS_TAKES(data, 4 * (i + 1)) RWS_REQUIRES(i < SIZE_MAX / 16)
static inline uint16_t integer_key(const uint8_t* data, size_t i)
{
  uint16_t value;
  memcpy(&value, data + 4 * i, 2);
  return value;
}

/* The codes of whole_number(), which are part of the format, without its
   branches, so that clang vectorizes make_codes() and a column that
   mixes whole numbers, fractions and NA has no branch to mispredict.
   Compute both codes, select one, and compare bits as integers: memcmp()
   makes clang store and reload through the stack. */
RWS_TAKES(data, 8 * (i + 1)) RWS_REQUIRES(i < SIZE_MAX / 16)
static inline uint16_t double_key(const uint8_t* data, size_t i)
{
  uint64_t bits;
  memcpy(&bits, data + 8 * i, 8);
  double x;
  memcpy(&x, &bits, 8);
  bool in_range = x >= -INT32_MAX && x <= INT32_MAX;
  int32_t value = (int32_t) (in_range ? x : 0);
  double back = (double) value;
  uint64_t exact;
  memcpy(&exact, &back, 8);

  uint64_t mixed = bits ^ (bits >> 32);
  uint16_t hashed = (uint16_t) ((mixed * UINT64_C(0x9e3779b97f4a7c15)) >> 48);
  return (in_range & (exact == bits)) ? (uint16_t) value : hashed;
}

static inline uint16_t sample_key(const rws_keys* key, size_t i)
{
  if (!key->source)
    return key->values[i];
  return key->width == 4 ? integer_key(key->source, i) : double_key(key->source, i);
}

/* Whether a key is a complete one of 'rows' and blocks can name those
   before 'end'. */
static inline bool keeps(const rws_keys* key, size_t rows, size_t end)
{
  return key->rows == rows && key->kept >= end;
}

/* The compiler turns a loop of this many rows into vector code at -O2,
   and leaves one of any number as it is. */
#define CODE_GROUP 256

/* The codes of 'n' elements of 'width' bytes from row 'start'. */
RWS_TAKES(source, (start + n) * width) RWS_TAKES(codes, n)
RWS_REQUIRES(start + n <= SIZE_MAX / 16 && (width == 4 || width == 8))
static inline void make_codes(const uint8_t* source, unsigned width, size_t start, size_t n, uint16_t* codes)
{
  if (width == 4) {
    for (size_t i = 0; i < n; i++)
      codes[i] = integer_key(source, start + i);
  } else {
    for (size_t i = 0; i < n; i++)
      codes[i] = double_key(source, start + i);
  }
}

RWS_TAKES(codes, n) RWS_REQUIRES(start + n <= key->kept && key->source != 0)
static void make_all_codes(const rws_keys* key, size_t start, size_t n, uint16_t* codes)
{
  RWS_BOUND(key->width == 4 || key->width == 8);
  RWS_BOUND((start + n) * key->width <= key->source_room);
  size_t i = 0;
  for (; i + CODE_GROUP <= n; i += CODE_GROUP)
    make_codes(key->source, key->width, start + i, CODE_GROUP, codes + i);
  make_codes(key->source, key->width, start + i, n - i, codes + i);
}

/* Give a key codes of its own for all the rows it keeps, and let go of
   its elements. */
static void materialize_keys(rws_histories* histories, rws_keys* key)
{
  reserve_keys(histories, key);
  RWS_TRUSTED_BOUND(
    key->source != NULL,
    "only a key with a source, the vector or a shared copy, needs its codes made"
  );
  make_all_codes(key, 0, key->kept, key->values);
  drop_source(histories, key);
}

/* Before other code can change the vectors that keys are still in, or drop
   them. It can do neither to a copy. */
void rws_snapshot_keys(rws_histories* histories)
{
  for (unsigned i = 0; i < RWS_KEY_COLUMNS; i++) {
    rws_keys* key = &histories->lookup.keys[i];
    if (key->source && !key->shared)
      materialize_keys(histories, key);
  }
}

void rws_unshare_indices(rws_histories* histories, const void* copy)
{
  for (unsigned i = 0; copy != NULL && i < RWS_KEY_COLUMNS; i++) {
    rws_keys* key = &histories->lookup.keys[i];
    if (key->shared == copy)
      materialize_keys(histories, key);
  }
}

RWS_REQUIRES(rows <= SIZE_MAX / 16)
void rws_remember_keys(
  rws_histories* histories,
  const void* data,
  size_t rows,
  unsigned width,
  SEXP vector
) {
  if (rows < RWS_KEY_MIN_ROWS)
    return;

  rws_key_history* history = &histories->lookup;
  rws_keys* key = next_key(histories, rows);
  RWS_TRUSTED_BOUND(
    key->kept > 0 && key->kept <= UINT32_MAX,
    "limit_keys() kept all the rows within the extra budget, or the first RWS_KEY_ROWS"
  );
  if (history->sampled && (rows < SAMPLE_ROWS || (width == 8 && !useful_key(data, key->kept)))) {
    key->kept = 0;
    return;
  }
  key->rows = rows;
  RWS_BOUND(key->length == rows);
  RWS_GHOST(key->source_room = rows * width;)
  key->source = data;
  key->width = width;

  if (!histories->lenders && !histories->borrow) {
    materialize_keys(histories, key);
    return;
  }

  /* The key stays in the vector that was written or read: a search
     converts the rows it samples, and a prediction those of its block. */
  free(key->values);
  key->values = NULL;
  if (histories->lenders)
    rws_hold_lender(histories, &key->lender, vector);
}

/* Dictionary ids arrive in a reusable block buffer. Convert each piece
   before the buffer changes or R converts any labels, unless the context
   keys have copied it already. */
RWS_REQUIRES(start + count <= rows && rows <= R_XLEN_T_MAX)
void rws_remember_indices(
  rws_histories* histories,
  const void* data,
  void* copy,
  size_t rows,
  size_t start,
  size_t count
) {
  if (rows < RWS_KEY_MIN_ROWS)
    return;

  rws_key_history* history = &histories->lookup;
  rws_keys* key = start == 0 ? next_key(histories, rows) : history->keys;
  if (start == 0 && history->sampled && rows < SAMPLE_ROWS)
    key->kept = 0;
  RWS_GHOST(unsigned before = key->width;)
  size_t limit = key->kept;
  if (start >= limit)
    return;
  if (start == 0 && copy != NULL) {
    RWS_BOUND(key->length == rows && before == 0);
    free(key->values);
    key->values = NULL;
    void* shared = rws_hold_copy(copy);
    RWS_TRUSTED_BOUND(key->length == rows, "free() and rws_hold_copy() do not change the key just initialized");
    RWS_GHOST(key->source_room = rows * sizeof(uint32_t);)
    key->shared = shared;
    key->source = shared;
    key->width = sizeof(uint32_t);
  } else if (start == 0) {
    RWS_BOUND(key->kept <= rows);
    reserve_keys(histories, key);
  }
  if (count > limit - start)
    count = limit - start;
  if (copy == NULL) {
    RWS_TRUSTED_BOUND(start == 0 || limit <= key->values_room, "the first piece reserved the codes of the whole key");
    make_codes(data, sizeof(uint32_t), 0, count, key->values + start);
  }
  if (start + count == limit)
    key->rows = rows;
}

void rws_forget_keys(rws_key_history* history)
{
  for (unsigned i = 0; i < RWS_KEY_COLUMNS; i++) {
    free(history->keys[i].values);
    rws_drop_copy(history->keys[i].shared);
  }
  free(history->codes);
}

/*
 * Methods 0 through 3 store a 16-byte header followed by Zstandard on
 * shuffled residuals. The header holds the method, three one-based key
 * positions (zero if unused), a 32-bit stride or row offset, and one
 * optional double pattern. Every block resets its predictor.
 */
enum { ADJACENT, STRIDE, DIFFERENCE, LOOKUP };
#define HEADER_SIZE 16
#define SLOTS (1u << RWS_LOOKUP_BITS)
#define KEY_FACTOR UINT32_C(0x85ebca6b)
#define SLOT_FACTOR UINT32_C(0x9e3779b9)

unsigned rws_prediction_stat(unsigned method)
{
  static const unsigned counters[] = {
    [ADJACENT] = RWS_STAT_adjacent,
    [RWS_DECIMAL_PREDICTION] = RWS_STAT_adjacent,
    [STRIDE] = RWS_STAT_stride,
    [DIFFERENCE] = RWS_STAT_difference,
    [LOOKUP] = RWS_STAT_lookup,
    [RWS_ORDERED_FIRST] = RWS_STAT_first_order,
    [RWS_ORDERED_FIRST + 1] = RWS_STAT_second_order
  };
  return counters[method];
}

typedef struct prediction {
  uint8_t method;
  uint8_t keys[3];
  uint32_t parameter;
  uint64_t special;
} prediction;

/* Each key that was present supplies a code for every row of the block. */
typedef struct block_keys {
  RWS_GHOST(size_t count;)
  const uint16_t* first RWS_HAS(count);
  const uint16_t* second RWS_HAS(count);
  const uint16_t* third RWS_HAS(count);
} block_keys;

/* Each slot predicts the last value that used it. Collisions need no
   special treatment: the reader makes exactly the same prediction. */
RWS_REQUIRES(i < keys->count)
static inline uint32_t slot(const block_keys* keys, size_t i)
{
  uint32_t value = keys->first[i];
  if (keys->second != NULL)
    value = value * KEY_FACTOR + keys->second[i];
  if (keys->third != NULL)
    value = value * KEY_FACTOR + keys->third[i];
  return (value * SLOT_FACTOR) >> (32 - RWS_LOOKUP_BITS);
}

RWS_TAKES(data, (i + 1) * width) RWS_REQUIRES(width == 4 || width == 8)
static inline uint64_t word(const uint8_t* data, size_t i, unsigned width)
{
  uint64_t value = 0;
  if (width == 4)
    memcpy(&value, data + i * 4, 4);
  else
    memcpy(&value, data + i * 8, 8);
  return value;
}

/* The search of choose_keys() so far. */
typedef struct key_score {
  const uint32_t* ids RWS_HAS(FULL_SAMPLE); /* the target of each sample, numbered from one */
  const uint32_t* repeats RWS_HAS(FULL_SAMPLE / SCORE_GROUP); /* how many samples up to the end of each group repeat an earlier target */
  size_t samples RWS_AT_MOST(FULL_SAMPLE);
  uint32_t possible;       /* the same up to the last */
  size_t best;             /* hits to beat */
  uint32_t base;
} key_score;

/* Whether the keys whose samples come to 'prefix' * 'scale' + 'key' give
   more hits than any before. */
static bool score_keys(rws_writer* w, key_score* s, const uint32_t* prefix, uint32_t scale, const uint32_t* key,
                       uint32_t* last)
{
  size_t hits = 0;
  for (size_t i = 0; i < s->samples; i += SCORE_GROUP) {
    size_t end = i + SCORE_GROUP < s->samples ? i + SCORE_GROUP : s->samples;
    for (size_t j = i; j < end; j++) {
      uint32_t at = (prefix[j] * scale + key[j]) >> (32 - RWS_LOOKUP_BITS);
      uint32_t token = s->base + s->ids[j];
      hits += last[at] == token;
      last[at] = token;
    }
    /* Only repeats can hit. Ties keep the earlier tuple. */
    if (hits + s->possible - s->repeats[i / SCORE_GROUP] <= s->best) {
      if (w->stats)
        w->stats->values[RWS_STAT_lookup_rows_skipped] += s->samples - end;
      break;
    }
  }
  s->base += (uint32_t) s->samples;
  if (hits <= s->best)
    return false;
  s->best = hits;
  return true;
}

/* Sample the first eligible nonconstant block of a vector. Compare keys
   without building a table proportional to the number of tuples. */
RWS_TAKES(data, count * width) RWS_REQUIRES(count <= RWS_BLOCK_SIZE / 4 && (width == 4 || width == 8))
static void choose_keys(rws_writer* w, const uint8_t* data, size_t count, unsigned width)
{
  bool sampled = w->histories.lookup.sampled;
  unsigned slots = sampled ? SAMPLE_KEYS : RWS_KEY_COLUMNS;
  uint8_t choices[RWS_KEY_COLUMNS + 1] = { 0 };
  unsigned n = 0;
  for (unsigned i = 0; i < slots; i++)
    if (keeps(&w->histories.lookup.keys[i], w->prediction.key_rows, w->prediction.start + count))
      choices[++n] = (uint8_t) (i + 1);

  if (!n)
    return;

  /* Number each distinct target by its first sample row, one-based.
     Resolve collisions here so the scoring loop can compare these ids
     directly, without a second load indexed by the previous row. The
     table has 16,384 slots for at most 1,024 samples. */
  size_t limit = sampled ? LOOKUP_SAMPLE : FULL_SAMPLE;
  size_t samples = count < limit ? count : limit;
  size_t best = samples / (sampled ? 2 : 4);
  uint32_t* last = w->workspace.codes;
  uint32_t* ids = last + SLOTS;
  uint64_t* values = (uint64_t*) w->workspace.wholes;
  uint32_t repeats[FULL_SAMPLE / SCORE_GROUP];
  memset(last, 0, SLOTS * sizeof(*last));
  uint32_t possible = 0;
  for (size_t j = 0; j < samples; j++) {
    RWS_BOUND(j * count / samples < count);
    uint64_t value = word(data, j * count / samples, width);
    size_t at = ((value ^ (value >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) >> (64 - RWS_LOOKUP_BITS);
    while (last[at] && values[last[at] - 1] != value)
      at = (at + 1) & (SLOTS - 1);
    if (last[at]) {
      possible++;
    } else {
      values[j] = value;
      last[at] = (uint32_t) j + 1;
    }
    ids[j] = last[at];
    repeats[j / SCORE_GROUP] = possible;
  }
  if (possible <= best)
    return;

  /* Distribute the final multiplication in slot() over the keys,
     modulo 2^32. Leave the shift until the tuple is complete. Reuse
     the targets' space for 20 columns, a zero column for absent keys
     and a pair of keys combined, at most 88 KiB of 256 KiB. */
  uint32_t* gathered = (uint32_t*) w->workspace.wholes;
  const uint32_t* columns[RWS_KEY_COLUMNS + 1] = { gathered };
  memset(gathered, 0, samples * sizeof(uint32_t));
  gathered += samples;
  for (unsigned a = 1; a <= n; a++) {
    const rws_keys* key = &w->histories.lookup.keys[choices[a] - 1];
    for (size_t j = 0; j < samples; j++)
      gathered[j] = sample_key(key, w->prediction.start + j * count / samples) * SLOT_FACTOR;
    columns[a] = gathered;
    gathered += samples;
  }

  /* Each trial has a disjoint range of ids, even if stopped early. At
     most 230 tuples times 1,024 ids fit in a uint32_t. The best pair is
     looked for whether or not it beats a single key: what a third key
     adds to it can still make it the best. That goes for a pair without
     a hit too, as all are where the sample goes through the combinations
     of three keys in turn, so the first pair is the best until another
     has one. */
  key_score score = { ids, repeats, samples, possible, best, 0 };
  unsigned pair[2] = { 2, 1 };
  RWS_EACH_BELOW(pair, RWS_KEY_COLUMNS + 1);
  size_t paired = 0;
  memset(last, 0, SLOTS * sizeof(*last));
  for (unsigned a = 1; a <= n; a++) {
    for (unsigned b = 0; b < a; b++) {
      score.best = b && !sampled ? paired : best;
      if (!score_keys(w, &score, columns[a], b ? KEY_FACTOR : 1, columns[b], last))
        continue;
      if (b) {
        pair[0] = a;
        pair[1] = b;
        paired = score.best;
      }
      if (score.best <= best)
        continue;
      best = score.best;
      w->prediction.lookup[0] = choices[a];
      w->prediction.lookup[1] = choices[b];
      w->prediction.lookup[2] = 0;
      if (best == possible)
        return;
    }
  }

  /* Trying every triple took most of the time of the search, and with 20
     keys there are 1,140. Add each key to the best pair. The keys go from
     the oldest to the newest, which a reader insists on. Balanced mode
     stops at a pair. */
  if (sampled || n < 3)
    return;
  score.best = best;
  for (unsigned c = 1; c <= n; c++) {
    if (c == pair[0] || c == pair[1])
      continue;
    unsigned first = c > pair[0] ? c : pair[0];
    unsigned third = c < pair[1] ? c : pair[1];
    unsigned second = c + pair[0] + pair[1] - first - third;
    for (size_t j = 0; j < samples; j++)
      gathered[j] = columns[first][j] * KEY_FACTOR + columns[second][j];
    if (!score_keys(w, &score, gathered, KEY_FACTOR, columns[third], last))
      continue;
    w->prediction.lookup[0] = choices[first];
    w->prediction.lookup[1] = choices[second];
    w->prediction.lookup[2] = choices[third];
    if (score.best == possible)
      return;
  }
}

/* The keys that a block names. */
#define BLOCK_KEYS 3

/* The most rows of a block, whose elements take four bytes or eight. */
#define BLOCK_ROWS (RWS_BLOCK_SIZE / 4)

/* The codes of 'count' rows of a key from 'start', for the block that names
   it as its key 'j': its own, or made here from its elements. Few keys
   predict a block, and those seldom all of a column, so nothing keeps
   codes that a later block could use (#781). */
RWS_REQUIRES(start + count <= key->kept && count <= BLOCK_ROWS && j < BLOCK_KEYS)
RWS_RETURNS(count)
static const uint16_t* block_codes(rws_key_history* history, const rws_keys* key, unsigned j, size_t start, size_t count)
{
  if (!key->source) {
    RWS_TRUSTED_BOUND(key->kept <= key->values_room, "the completed key has its own codes once the source is gone");
    return key->values + start;
  }

  if (history->codes == NULL) {
    history->codes = malloc(BLOCK_KEYS * BLOCK_ROWS * sizeof(uint16_t));
    if (history->codes == NULL)
      rws_no_memory("rws: cannot allocate prediction keys");
  }
  uint16_t* codes = history->codes + j * BLOCK_ROWS;
  make_all_codes(key, start, count, codes);
  return codes;
}

RWS_REQUIRES(count <= BLOCK_ROWS && j < BLOCK_KEYS) RWS_RETURNS(count)
static const uint16_t* resolve_key(
  rws_histories* histories,
  const prediction* p,
  size_t count,
  unsigned j,
  size_t* rows
) {
  unsigned id = p->keys[j];
  if (!id)
    return NULL;
  if (id > RWS_KEY_COLUMNS)
    rws_corrupt("invalid prediction key");
  size_t start = p->parameter;
  rws_keys* column = &histories->lookup.keys[id - 1];
  /* the indices of a dictionary are no key before the last of them */
  if (!column->rows || !keeps(column, column->rows, start + count) || (*rows && column->rows != *rows))
    rws_corrupt("unavailable prediction key");
  *rows = column->rows;
  return block_codes(&histories->lookup, column, j, start, count);
}

/* Resolve all indices and bounds before using any column. */
RWS_REQUIRES(count <= BLOCK_ROWS && keys->count == count) RWS_PRESERVES(keys, count)
static void resolve(rws_histories* histories, const prediction* p, size_t count, block_keys* keys)
{
  size_t rows = 0;
  keys->first = resolve_key(histories, p, count, 0, &rows);
  keys->second = resolve_key(histories, p, count, 1, &rows);
  keys->third = resolve_key(histories, p, count, 2, &rows);
}

/* On write, the previous value is in the input. On read it has just
   been restored in the output. XOR preserves every bit, even on misses. */
RWS_TAKES(data, count * width) RWS_TAKES(dest, count * width) RWS_TAKES(last, SLOTS)
RWS_REQUIRES(count == keys->count && count <= BLOCK_ROWS) RWS_REQUIRES(width == 4 || width == 8)
static inline void lookup(
  const block_keys* keys,
  const uint8_t* data,
  size_t count,
  unsigned width,
  uint32_t* last,
  uint8_t* dest,
  bool decode
) {
  RWS_EACH_BELOW(last, count + 1);
  memset(last, 0, SLOTS * sizeof(*last));
  for (size_t i = 0; i < count; i++) {
    uint32_t at = slot(keys, i);
    uint32_t prev = last[at];
    uint64_t value = word(data, i, width);
    if (prev)
      value ^= word(decode ? dest : data, prev - 1, width);
    if (width == 4)
      memcpy(dest + i * 4, &value, 4);
    else
      memcpy(dest + i * 8, &value, 8);
    last[at] = (uint32_t) i + 1;
  }
}

static uint32_t gcd(uint32_t a, uint32_t b)
{
  while (b) {
    uint32_t next = a % b;
    a = b;
    b = next;
  }
  return a;
}

/* For arithmetic use signed 32-bit integers, reserving INT32_MIN for
   integer NA or one exact double pattern, often NA_real_. */
RWS_TAKES(data, count * width) RWS_TAKES(values, count)
RWS_TAKES(stride, 1) RWS_TAKES(special, 1) RWS_TAKES(missing, 1)
RWS_REQUIRES(count <= BLOCK_ROWS && (width == 4 || width == 8))
static bool integers(
  const uint8_t* data,
  size_t count,
  unsigned width,
  uint32_t* values,
  uint32_t* stride,
  uint64_t* special,
  bool* missing
) {
  bool seen = false;
  *stride = 0;
  *missing = false;
  for (size_t i = 0; i < count; i++) {
    int32_t value;
    if (width == 4) {
      memcpy(&value, data + 4 * i, 4);
    } else {
      value = whole_number(data + 8 * i);
      if (value == INT32_MIN) {
        uint64_t bits = word(data, i, 8);
        if (seen && bits != *special)
          return false;
        *special = bits;
        seen = true;
      }
    }
    values[i] = (uint32_t) value;
    *missing |= value == INT32_MIN;
    if (*stride != 1 && value != INT32_MIN)
      *stride = gcd(*stride, (uint32_t) (value < 0 ? -value : value));
  }
  return true;
}

/* Zigzag maps small residuals of either sign to small codes. */
static inline uint32_t zigzag(uint32_t diff)
{
  return (diff << 1) ^ (0u - (diff >> 31));
}

/* The codes of 'n' values less those before them, the first of which is at
   values[-1]. Returns whether one is the code of a missing value. */
static inline uint32_t adjacent_codes(const uint32_t* restrict values, uint8_t* restrict codes, size_t n)
{
  uint32_t taken = 0;
  for (size_t i = 0; i < n; i++) {
    uint32_t code = zigzag(values[i] - values[(ptrdiff_t) i - 1]);
    taken |= code == UINT32_MAX;
    memcpy(codes + 4 * i, &code, 4);
  }
  return taken;
}

/* The same less the difference of two keys, for values that can be missing. */
static inline uint32_t difference_codes(const uint32_t* restrict values, const uint16_t* restrict a,
                                        const uint16_t* restrict b, uint8_t* restrict codes, size_t n)
{
  uint32_t taken = 0;
  for (size_t i = 0; i < n; i++) {
    uint32_t missing = 0u - (values[i] == (uint32_t) INT32_MIN);
    uint32_t code = zigzag(values[i] - a[i] + b[i]);
    taken |= (code == UINT32_MAX) & ~missing;
    code |= missing;
    memcpy(codes + 4 * i, &code, 4);
  }
  return taken;
}

/* 'n' codes of a key from row 'start', in 'made' where the key has its
   elements. */
static inline const uint16_t* key_codes(const rws_keys* key, size_t start, size_t n, uint16_t* made)
{
  if (!key->source)
    return key->values + start;
  make_codes(key->source, key->width, start, n, made);
  return made;
}

/* The codes of 'count' values less the difference of two keys from row
   'start', as arithmetic() makes those of the other methods. The codes of
   a key that has its elements are made a group at a time. */
static bool differences(
  const rws_keys* const* pair,
  size_t start,
  const uint32_t* values,
  size_t count,
  uint8_t* codes,
  uint8_t* planes
) {
  uint16_t a[CODE_GROUP], b[CODE_GROUP];
  uint32_t taken = 0;
  size_t i = 0;
  for (; i + CODE_GROUP <= count; i += CODE_GROUP) {
    const uint16_t* first = key_codes(pair[0], start + i, CODE_GROUP, a);
    const uint16_t* second = key_codes(pair[1], start + i, CODE_GROUP, b);
    taken |= difference_codes(values + i, first, second, codes + 4 * i, CODE_GROUP);
  }
  const uint16_t* first = key_codes(pair[0], start + i, count - i, a);
  const uint16_t* second = key_codes(pair[1], start + i, count - i, b);
  taken |= difference_codes(values + i, first, second, codes + 4 * i, count - i);
  if (taken)
    return false;

  rws_shuffle(codes, planes, count * 4, 4);
  return true;
}

/* All differences are modulo 2^32, including across a change of sign.
   The one residual that would collide with a missing value disqualifies a
   plan. 'codes' has room for four bytes for each value, and need not be
   aligned. */
static bool arithmetic(
  const prediction* p,
  const uint32_t* values,
  bool missing,
  size_t count,
  uint8_t* codes,
  uint8_t* planes
) {
  uint32_t taken = 0;
  size_t i = 0;
  if (p->method == ADJACENT && p->parameter == 1 && !missing && count > 0) {
    uint32_t first = zigzag(values[0]);
    taken = first == UINT32_MAX;
    memcpy(codes, &first, 4);
    for (i = 1; i + CODE_GROUP <= count; i += CODE_GROUP)
      taken |= adjacent_codes(values + i, codes + 4 * i, CODE_GROUP);
    taken |= adjacent_codes(values + i, codes + 4 * i, count - i);
  } else {
    uint32_t previous = 0;
    for (; i < count; i++) {
      uint32_t code = UINT32_MAX;
      if (values[i] != (uint32_t) INT32_MIN) {
        int32_t whole;
        memcpy(&whole, &values[i], 4);
        uint32_t scaled = (uint32_t) (whole / (int32_t) p->parameter);
        code = zigzag(scaled - previous);
        if (p->method == ADJACENT)
          previous = scaled;
        taken |= code == UINT32_MAX;
      }
      memcpy(codes + 4 * i, &code, 4);
    }
  }
  if (taken)
    return false;

  rws_shuffle(codes, planes, count * 4, 4);
  return true;
}

RWS_REQUIRES(best <= RWS_BLOCK_SIZE && bytes <= RWS_BLOCK_SIZE) RWS_RETURNS_AT_MOST(best)
RWS_TAKES(dest, best) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
static size_t compress_prediction(
  rws_writer* w,
  const prediction* p,
  size_t bytes,
  size_t best,
  uint8_t* dest,
  uint8_t* scratch
) {
  if (best <= HEADER_SIZE)
    return best;
  size_t room = rws_frame_room(best, HEADER_SIZE);
  size_t length = rws_zstd_compress(w->workspace.encoder, w->workspace.wholes, bytes, scratch, room);
  if (!length || length + HEADER_SIZE >= best)
    return best;

  dest[0] = p->method;
  memcpy(dest + 1, p->keys, 3);
  memcpy(dest + 4, &p->parameter, 4);
  memcpy(dest + 8, &p->special, 8);
  memcpy(dest + HEADER_SIZE, scratch, length);
  return HEADER_SIZE + length;
}

/* Returns 'best' if the lookup does not take less. */
RWS_TAKES(data, n) RWS_TAKES(indices, 3) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE && best <= n && (width == 4 || width == 8)) RWS_RETURNS_AT_MOST(best)
static size_t encode_lookup(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t best,
  const uint8_t* indices,
  uint8_t* dest
) {
  prediction p = { LOOKUP, { 0 }, (uint32_t) w->prediction.start, 0 };
  memcpy(p.keys, indices, 3);
  block_keys keys = { RWS_GHOST(n / width,) NULL, NULL, NULL };
  resolve(&w->histories, &p, n / width, &keys);
  uint8_t* codes = (uint8_t*) w->workspace.codes;
  lookup(&keys, data, n / width, width, (uint32_t*) w->workspace.wholes, codes, false);
  rws_shuffle(codes, (uint8_t*) w->workspace.wholes, n, width);
  return compress_prediction(w, &p, n, best, dest, codes);
}

typedef struct {
  bool adjacent;
  bool stride;
  bool difference;
} arithmetic_trials;

static inline uint32_t sample_value(const uint8_t* data, size_t i, unsigned width)
{
  if (width == 8)
    return (uint32_t) whole_number(data + i * 8);
  uint32_t value;
  memcpy(&value, data + i * 4, 4);
  return value;
}

/* Match the unsigned wraparound used by arithmetic(). */
static inline uint32_t distance(uint32_t x, uint32_t y)
{
  uint32_t d = x - y;
  return d >> 31 ? 0u - d : d;
}

/* Before converting a whole block, compare prediction errors with gaps
   between distant rows. Subtraction can pay off with fewer hits because
   its residuals are often exactly zero. A large common stride must also
   divide the sample. The full pass checks every value before encoding. */
RWS_TAKES(data, count * width) RWS_TAKES(keys, 2)
RWS_REQUIRES(count >= RWS_FILTER_MIN_SIZE / 8 && count <= BLOCK_ROWS && (width == 4 || width == 8))
static arithmetic_trials sample_arithmetic(
  const uint8_t* data,
  size_t count,
  unsigned width,
  const rws_keys* const* keys,
  size_t start
) {
  unsigned adjacent = 0, difference = 0;
  uint32_t stride = 0;
  for (size_t j = 0; j < 64; j++) {
    size_t i = j * count / 64;
    uint32_t x = sample_value(data, i, width);
    if (x == (uint32_t) INT32_MIN)
      continue;
    if (stride != 1)
      stride = gcd(stride, distance(x, 0));
    uint32_t y = sample_value(data, (i + count / 3) % count, width);
    if (y == (uint32_t) INT32_MIN || x == y)
      continue;
    uint32_t cutoff = distance(x, y) / 8;
    adjacent += distance(x, sample_value(data, i + 1, width)) <= cutoff;
    if (keys[0]) {
      uint32_t a = sample_key(keys[0], start + i);
      uint32_t b = sample_key(keys[1], start + i);
      difference += distance(x, a - b) <= cutoff;
    }
  }
  return (arithmetic_trials) { adjacent >= 48, stride >= 32, difference >= 24 };
}

static inline uint32_t sample_residual(const rws_keys* const* pair, size_t row, uint32_t value)
{
  return value - sample_key(pair[0], row) + sample_key(pair[1], row);
}

/* Compact mode already has the integers. On the same 64 rows as
   sample_arithmetic(), compare gaps between residuals with those between
   values. A common offset in the residuals still compresses well. */
static bool sample_difference(const rws_keys* const* pair, size_t start, const uint32_t* values, size_t count)
{
  unsigned gaps = 0, hits = 0;
  for (size_t j = 0; j < 64; j++) {
    size_t i = j * count / 64;
    size_t other = (i + count / 3) % count;
    uint32_t x = values[i], y = values[other];
    if (x == (uint32_t) INT32_MIN || y == (uint32_t) INT32_MIN || x == y)
      continue;

    /* The keys give only the low 16 bits. Move them to the top
       to compare distances modulo 2^16, even for wide columns. */
    uint32_t a = sample_residual(pair, start + i, x);
    uint32_t b = sample_residual(pair, start + other, y);
    hits += distance(a << 16, b << 16) <= distance(x << 16, y << 16) / 8;
    gaps++;
  }
  /* Even a sparse column can be predicted exactly where it varies.
     With no gaps to judge by, give it the full trial. */
  return 8 * hits >= 3 * gaps;
}

/* Method 6 uses the adjacent predictor at stride one. Its parameter
   is the decimal exponent instead of a stride. Only a single special
   pattern fits the header, and all regular values must fit the signed
   range without using the missing-value code. */
size_t rws_encode_decimal_prediction(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  const rws_packing* plan,
  uint8_t* dest,
  uint8_t* scratch
) {
  size_t count = n / 8;
  /* Compare adjacent and distant steps before converting a whole
     block. Include runs of the special value, common in price series
     that start on different dates. The full pass checks the range. */
  const int64_t* whole = w->workspace.wholes;
  unsigned near = 0;
  for (size_t j = 0; j < 64; j++) {
    size_t i = j * count / 64;
    uint32_t x = (uint32_t) whole[i];
    uint32_t far = distance(x, (uint32_t) whole[(i + count / 3) % count]);
    near += distance(x, (uint32_t) whole[i + 1]) <= far / 8;
  }
  if (near < 24)
    return 0;

  prediction p = { ADJACENT, { 0 }, 1, plan->n_special ? plan->special[0] : 0 };
  uint32_t* values = w->workspace.codes;
  for (size_t i = 0; i < count; i++) {
    int64_t value = w->workspace.wholes[i];
    if (plan->n_special && word(data, i, 8) == p.special)
      values[i] = (uint32_t) INT32_MIN;
    else if (value < -INT32_MAX || value > INT32_MAX)
      return 0;
    else
      values[i] = (uint32_t) value;
  }

  if (!arithmetic(&p, values, plan->n_special != 0, count, scratch, (uint8_t*) w->workspace.wholes))
    return 0;
  p.method = RWS_DECIMAL_PREDICTION;
  p.parameter = plan->exponent;
  size_t size = compress_prediction(w, &p, count * 4, n, dest, scratch);
  return size < n ? size : 0;
}

/* Whether the keys chosen for a vector's lookups keep the rows before
   'end': the search took them from the first block it saw. */
static bool lookup_keeps(const rws_writer* w, size_t end)
{
  if (!w->prediction.lookup[0])
    return false;

  for (unsigned j = 0; j < 3; j++) {
    unsigned id = w->prediction.lookup[j];
    if (id && w->histories.lookup.keys[id - 1].kept < end)
      return false;
  }
  return true;
}

size_t rws_encode_prediction(
  rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t current,
  size_t budget,
  uint8_t* dest,
  uint8_t* scratch,
  bool* tried
) {
  size_t count = n / width;
  bool sampled = w->histories.lookup.sampled;
  *tried = false;
  /* Short blocks and those already below four bits per value leave
     little room to pay for the trial and the reader's key history. */
  if (sampled && (count < SAMPLE_ROWS || 2 * current < count))
    return 0;

  /* A trial that takes 'budget' bytes is no use to the caller. A sampled
     search looks below at whether one took fewer than the input does. */
  size_t start = w->prediction.start;
  size_t most = !sampled && budget < n ? budget : n;
  size_t best = most;
  if (!w->prediction.lookup_tried) {
    choose_keys(w, data, count, width);
    w->prediction.lookup_tried = true;
  }

  if (lookup_keeps(w, start + count)) {
    best = encode_lookup(w, data, n, width, best, w->prediction.lookup, dest);
    *tried = true;
  }

  /* Select the two most recent equal-length keys that keep these rows
     before sampling. */
  prediction diff = { DIFFERENCE, { 0 }, (uint32_t) start, 0 };
  const rws_keys* pair[2] = { NULL };
  unsigned slots = sampled ? SAMPLE_KEYS : RWS_KEY_COLUMNS;
  unsigned found = 0;
  for (unsigned i = 0; i < slots && found < 2; i++) {
    const rws_keys* key = &w->histories.lookup.keys[i];
    if (keeps(key, w->prediction.key_rows, start + count)) {
      pair[1 - found] = key;
      diff.keys[1 - found++] = (uint8_t) (i + 1);
    }
  }

  arithmetic_trials trial = { true, true, true };
  if (sampled) {
    trial = sample_arithmetic(data, count, width, pair, start);
    if (!trial.adjacent && !trial.stride && !trial.difference)
      return best < most ? best : 0;
  }

  uint32_t stride;
  bool missing;
  uint32_t* values = w->workspace.codes;
  uint8_t* planes = (uint8_t*) w->workspace.wholes;
  prediction p = { ADJACENT, { 0 }, 1, 0 };
  if (integers(data, count, width, values, &stride, &p.special, &missing)) {
    /* Adjacent prediction already factors out any common stride. */
    if (stride > 1)
      p.parameter = stride;
    if (trial.adjacent && arithmetic(&p, values, missing, count, scratch, planes)) {
      best = compress_prediction(w, &p, count * 4, best, dest, scratch);
      *tried = true;
    }

    if (stride > 1 && (!sampled || (trial.stride && stride >= 32 && best == n))) {
      p.method = STRIDE;
      if (arithmetic(&p, values, missing, count, scratch, planes)) {
        best = compress_prediction(w, &p, count * 4, best, dest, scratch);
        *tried = true;
      }
    }

    if (trial.difference && pair[0] &&
        (w->policy.mode != RWS_COMPACT || sample_difference(pair, start, values, count))) {
      if (stats)
        stats->difference_trials++;
      diff.special = p.special;
      if (differences(pair, start, values, count, scratch, planes)) {
        best = compress_prediction(w, &diff, count * 4, best, dest, scratch);
        *tried = true;
      }
    }
  }
  return best < most ? best : 0;
}

/* Turn the sign-and-magnitude patterns into unsigned keys in numeric
   order. The keys of -0 and +0 are adjacent. Never load a double. */
#define SIGN64 (UINT64_C(1) << 63)

static uint64_t ordered_key(const uint8_t* bytes)
{
  uint64_t bits;
  memcpy(&bits, bytes, 8);
  return bits ^ (bits & SIGN64 ? UINT64_MAX : SIGN64);
}

static uint64_t distance64(uint64_t a, uint64_t b)
{
  return a < b ? b - a : a - b;
}

/* For independent noise the nearer value is about as likely to be
   halfway to the next sample as it is to be the immediate neighbour. */
static bool ordered_sample(const uint8_t* data, size_t count)
{
  unsigned near = 0;
  for (unsigned k = 0; k < 32; k++) {
    size_t i = k * count / 32;
    uint64_t a = ordered_key(data + 8 * i);
    uint64_t b = ordered_key(data + 8 * (i + 1));
    uint64_t c = ordered_key(data + 8 * (i + count / 64));
    near += distance64(a, b) < distance64(a, c);
  }
  return near >= 24;
}

static inline uint64_t zigzag64(uint64_t diff)
{
  return (diff << 1) ^ (0 - (diff >> 63));
}

#define ORDERED_POINTS 64

/*
 * Whether first or second differences (1 or 2) should take fewer bits, or
 * zero if neither has a chance to make the block smaller than 'most' bytes.
 *
 * What the low planes of a difference hold is mostly noise, so it takes
 * about as many bits as its code has, less the low bits that are zero in
 * all of them, as in numbers from runif(). One that the sample has met
 * before costs next to nothing, as in a sorted column of few values.
 * Differences that won were hardly ever estimated at over a byte a value
 * more than what they beat, and most that lost were: see
 * tools/prediction.md.
 */
static unsigned choose_order(const uint8_t* data, size_t count, size_t most)
{
  size_t bits[2];
  for (unsigned j = 0; j < 2; j++) {
    uint64_t seen[ORDERED_POINTS], any = 0;
    size_t total = 0, distinct = 0;
    for (unsigned k = 0; k < ORDERED_POINTS; k++) {
      size_t i = 1 + k * (count - 2) / ORDERED_POINTS;
      uint64_t key = ordered_key(data + 8 * i);
      uint64_t diff = ordered_key(data + 8 * (i + 1)) - key;
      if (j == 1)
        diff -= key - ordered_key(data + 8 * (i - 1));

      seen[k] = diff;
      unsigned first = 0;
      while (seen[first] != diff)
        first++;
      if (first < k || diff == 0)
        continue;

      any |= diff;
      distinct++;
      for (uint64_t code = zigzag64(diff); code != 0; code >>= 1)
        total++;
    }

    for (; any != 0 && !(any & 1); any >>= 1)
      total -= distinct;
    bits[j] = total;
  }

  /* The sample is off by a bit or so, and where the two are that close
     first differences mostly win. */
  unsigned order = bits[1] + 2 * ORDERED_POINTS < bits[0] ? 2 : 1;
  return bits[order - 1] * count / ORDERED_POINTS > 8 * (most + count) ? 0 : order;
}

/* PREDICT8 methods 4 and 5 store one byte of method followed by eight
   frames of shuffled zigzag residuals. All arithmetic wraps modulo 2^64.
   Both predictors start from zero again at the next block. */
size_t rws_encode_ordered(
  rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t n,
  size_t budget,
  uint8_t* dest
)
{
  size_t count = n / 8;
  if (!ordered_sample(data, count))
    return 0;

  size_t most = budget < n ? budget : n;
  unsigned order = choose_order(data, count, most);
  if (order == 0)
    return 0;

  if (stats)
    stats->ordered_trials++;
  uint8_t* planes = (uint8_t*) w->workspace.wholes;
  uint64_t previous = 0, step = 0;
  for (size_t i = 0; i < n; i += 8) {
    uint64_t key = ordered_key(data + i);
    uint64_t diff = key - previous;
    uint64_t code = zigzag64(order == 1 ? diff : diff - step);
    memcpy((uint8_t*) w->workspace.codes + i, &code, 8);
    previous = key;
    step = diff;
  }
  rws_shuffle((uint8_t*) w->workspace.codes, planes, n, 8);

  dest[0] = RWS_ORDERED_FIRST + order - 1;
  size_t used = 1;
  for (size_t i = 0; i < n && used < most; i += count) {
    size_t size = rws_zstd_compress(w->workspace.encoder, planes + i, count, dest + used, rws_frame_room(most, used));
    used = size ? used + size : most;
  }
  return used < most ? used : 0;
}

RWS_TAKES(dest, n) RWS_REQUIRES(bytes > 0) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= bytes)
static void decode_ordered(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  unsigned method = r->work[0];
  if (width != 8 || n % 8 || !rws_has_feature(r->block_versions, RWS_VERSION_ORDERED) ||
      method > RWS_ORDERED_FIRST + 1)
    rws_corrupt("unknown prediction method");
  if (!rws_zstd_decompress(r->decoder, r->work + 1, bytes - 1, r->codes, n))
    rws_corrupt("invalid prediction frame");

  rws_unshuffle((uint8_t*) r->codes, dest, n, 8);
  uint64_t previous = 0, step = 0;
  for (size_t i = 0; i < n; i += 8) {
    uint64_t code;
    memcpy(&code, dest + i, 8);
    uint64_t error = (code >> 1) ^ (0 - (code & 1));
    step = method == RWS_ORDERED_FIRST ? error : step + error;
    previous += step;
    uint64_t bits = previous ^ (previous & SIGN64 ? SIGN64 : UINT64_MAX);
    memcpy(dest + i, &bits, 8);
  }
}

/* Called only with a literal method and width, so that each call compiles
   to a loop of its own that tests nothing the header decided. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
RWS_REQUIRES(keys->count == count) RWS_TAKES(codes, count * 4) RWS_TAKES(dest, count * width)
RWS_REQUIRES(width == 4 || width == 8)
static inline void decode_codes(
  const prediction* p,
  const block_keys* keys,
  const uint8_t* codes,
  size_t count,
  uint8_t* dest,
  unsigned method,
  unsigned width
) {
  double divisor = 1;
  if (method == RWS_DECIMAL_PREDICTION)
    for (unsigned j = 0; j < p->parameter; j++)
      divisor *= 10;
  uint32_t previous = 0;
  for (size_t i = 0; i < count; i++) {
    uint32_t code;
    memcpy(&code, codes + i * 4, 4);
    int32_t value = INT32_MIN;
    if (code != UINT32_MAX) {
      uint32_t scaled = (code >> 1) ^ (0u - (code & 1));
      if (method == DIFFERENCE) {
        scaled += (uint32_t) keys->first[i] - keys->second[i];
      } else if (method == ADJACENT || method == RWS_DECIMAL_PREDICTION) {
        scaled += previous;
        previous = scaled;
      }

      memcpy(&value, &scaled, 4);
      int64_t whole = (int64_t) value * (method == ADJACENT || method == STRIDE ? p->parameter : 1);
      if (whole < -INT32_MAX || whole > INT32_MAX)
        rws_corrupt("prediction outside numeric range");
      value = (int32_t) whole;
    }
    if (width == 4) {
      memcpy(dest + 4 * i, &value, 4);
    } else if (code == UINT32_MAX) {
      memcpy(dest + 8 * i, &p->special, 8);
    } else {
      double x = (double) value;
      if (method == RWS_DECIMAL_PREDICTION)
        x /= divisor;
      memcpy(dest + 8 * i, &x, 8);
    }
  }
}

void rws_decode_prediction(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  if (bytes == 0)
    rws_corrupt("short prediction header");
  bool decimal = r->work[0] == RWS_DECIMAL_PREDICTION;
  if (decimal && (width != 8 || !rws_has_feature(r->block_versions, RWS_VERSION_DECIMAL_PREDICTION)))
    rws_corrupt("unknown prediction method");
  if (!decimal && r->work[0] >= RWS_ORDERED_FIRST) {
    decode_ordered(r, bytes, n, width, dest);
    return;
  }
  if (!decimal && !rws_has_feature(r->block_versions, RWS_VERSION_PREDICT))
    rws_corrupt("invalid prediction method");
  if (bytes <= HEADER_SIZE)
    rws_corrupt("short prediction header");
  RWS_BOUND(r->work_room >= HEADER_SIZE);

  prediction p;
  p.method = r->work[0];
  memcpy(p.keys, r->work + 1, 3);
  memcpy(&p.parameter, r->work + 4, 4);
  memcpy(&p.special, r->work + 8, 8);

  size_t count = n / width;
  block_keys keys = { RWS_GHOST(count,) NULL, NULL, NULL };
  if ((width == 4 || p.method == LOOKUP) && p.special != 0)
    rws_corrupt("unexpected prediction special");
  if (decimal) {
    if (!p.parameter || p.parameter > RWS_MAX_EXPONENT || p.keys[0] || p.keys[1] || p.keys[2])
      rws_corrupt("invalid decimal prediction");
    RWS_NEED_EXACT(r, rws_exact_division());
  } else if (p.method == ADJACENT || p.method == STRIDE) {
    if (!p.parameter || p.parameter > INT32_MAX || p.keys[0] || p.keys[1] || p.keys[2])
      rws_corrupt("invalid prediction stride");
  } else if (p.method == LOOKUP || p.method == DIFFERENCE) {
    if (!p.keys[0] || p.keys[0] <= p.keys[1] || (p.keys[2] && p.keys[1] <= p.keys[2]) ||
        (p.method == DIFFERENCE && (!p.keys[1] || p.keys[2])))
      rws_corrupt("invalid prediction keys");
    resolve(&r->histories, &p, count, &keys);
  } else {
    rws_corrupt("unknown prediction method");
  }

  unsigned size = p.method == LOOKUP ? width : 4;
  if (!rws_zstd_decompress(r->decoder, r->work + HEADER_SIZE, bytes - HEADER_SIZE, r->codes, count * size))
    rws_corrupt("invalid prediction frame");
  rws_unshuffle((uint8_t*) r->codes, r->work, count * size, size);

  if (p.method == LOOKUP) {
    lookup(&keys, r->work, count, width, r->codes, dest, true);
    return;
  }

  if (width == 4) {
    if (p.method == DIFFERENCE)
      decode_codes(&p, &keys, r->work, count, dest, DIFFERENCE, 4);
    else if (p.method == ADJACENT)
      decode_codes(&p, &keys, r->work, count, dest, ADJACENT, 4);
    else
      decode_codes(&p, &keys, r->work, count, dest, STRIDE, 4);
  } else {
    if (p.method == DIFFERENCE)
      decode_codes(&p, &keys, r->work, count, dest, DIFFERENCE, 8);
    else if (p.method == ADJACENT)
      decode_codes(&p, &keys, r->work, count, dest, ADJACENT, 8);
    else if (decimal)
      decode_codes(&p, &keys, r->work, count, dest, RWS_DECIMAL_PREDICTION, 8);
    else
      decode_codes(&p, &keys, r->work, count, dest, STRIDE, 8);
  }
}
