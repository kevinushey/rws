/*
 * Full-precision prediction from earlier numeric payloads. A writer's keys
 * point into the vectors written until a callback, and are copies from
 * then on. A reader's point into the vectors read until it gives one to
 * other code, and are copies from then on: see rws_histories. This
 * history is independent of the fixed-point keys in rws-columns.c, which
 * have a precision, slot numbering and row limit of their own.
 */

#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

#define SAMPLE 64

typedef rws_source source;

void rws_free_derived(rws_derived* cache)
{
  if (!cache)
    return;
  for (unsigned j = 0; j < cache->kept; j++)
    rws_drop_copy(cache->keys[j].copy);
  for (unsigned j = 0; j < cache->mapped_kept; j++)
    rws_drop_copy(cache->mapped[j].copy);
  for (unsigned j = 0; j < cache->strings_kept; j++)
    rws_drop_copy(cache->strings[j].copy);
  for (unsigned j = 0; j < cache->sources_kept; j++)
    rws_drop_copy(cache->sources[j].copy);
  free(cache->map.index);
  free(cache);
}

/* A writer gives up the part of a long key past its first
   RWS_DERIVED_KEY_BYTES, rather than copy it, and refers to no more of it
   from then on. A reader keeps what the file can still refer to. */
static void own(rws_histories* histories, source* key)
{
  if (key->copy || key->data == NULL)
    return;

  if (histories->borrow)
    key->bytes = key->plain;
  key->copy = rws_copy_lent(histories, key->data, key->bytes);
  key->data = key->copy;
  rws_release_lender(histories, &key->lender);
}

/* Put a key in front of the others, once its caller has made room. Each
   history has an array and a count of its own, so check this where it is
   called. */
RWS_GHOST(__attribute__((always_inline)))
RWS_LENDS_TO(histories) static void push(
  rws_histories* histories,
  source* keys,
  unsigned* kept,
  size_t* used,
  const void* data,
  size_t rows,
  size_t bytes,
  size_t plain,
  size_t charge,
  unsigned width,
  SEXP vector
) {
  rws_derived* h = histories->derived;
  memmove(keys + 1, keys, *kept * sizeof(source));
  keys[0] = (source) {
    .rows = rows, .bytes = bytes, .plain = plain, .charge = charge, .width = width,
    .age = h->stored++
  };
  keys[0].data = data;
  (*kept)++;
  *used += charge;
  if (histories->lenders)
    rws_hold_lender(histories, &keys[0].lender, vector);
  else if (!histories->borrow)
    own(histories, &keys[0]);
}

void rws_snapshot_derived(rws_histories* histories)
{
  rws_derived* h = histories->derived;
  if (!h)
    return;

  /* Copy whole sources before keys that may keep only a prefix, so
     the latter can share the copy. */
  for (unsigned j = 0; j < h->sources_kept; j++)
    own(histories, &h->sources[j]);
  for (unsigned j = 0; j < h->kept; j++)
    own(histories, &h->keys[j]);
  for (unsigned j = 0; j < h->mapped_kept; j++)
    own(histories, &h->mapped[j]);
  /* both sides hold every string of the stream to its end, so a copy of
     the pointers is enough */
  for (unsigned j = 0; j < h->strings_kept; j++)
    own(histories, &h->strings[j]);
}

static size_t key_charge(size_t rows, unsigned width)
{
  return rows > RWS_DERIVED_BUDGET / width ? RWS_DERIVED_BUDGET : rows * width;
}

/* What a key keeps of itself in any file. A long key keeps all that it
   counts: a writer's until a callback, and a reader's in a file that sets
   RWS_VERSION_LONG_KEYS, which a writer sets only where it takes some of
   that: see rws_derived_reaches_past() and rws_write_selection(). */
static size_t plain_bytes(size_t rows, unsigned width)
{
  return rows > RWS_DERIVED_KEY_BYTES / width ? RWS_DERIVED_KEY_BYTES : rows * width;
}

static bool fits_source(size_t rows, unsigned width)
{
  return rows >= RWS_KEY_MIN_ROWS && rows <= RWS_ROW_BUDGET / width;
}

static bool full(unsigned kept, size_t used, size_t bytes)
{
  return kept == RWS_ROW_KEYS || used + bytes > RWS_ROW_BUDGET;
}

/* Whether storing a literal would evict, oldest first, a source of the
   current map. Pins are written only then, so other streams keep their
   bytes. */
bool rws_evicts_planned(const rws_histories* histories, size_t rows, unsigned width)
{
  const rws_derived* h = histories->derived;
  if (!h || h->pin_scope || !fits_source(rows, width))
    return false;

  size_t used = h->sources_used;
  unsigned kept = h->sources_kept;
  while (full(kept, used, rows * width)) {
    const source* oldest = &h->sources[--kept];
    if (oldest->planned)
      return true;
    used -= oldest->charge;
  }
  return false;
}

/*
 * The bytes of the columns of the current map that storing a literal would
 * cost them, where pins cannot help: every source it could take the place
 * of is one that the map still selects from, so the oldest of those goes,
 * and the column that selects from it is written in full. For a trial that
 * can do without the literal.
 */
size_t rws_evicted_columns(const rws_histories* histories, size_t rows, unsigned width)
{
  const rws_derived* h = histories->derived;
  if (!h || !fits_source(rows, width))
    return 0;

  size_t bytes = rows * width;
  size_t used = h->sources_used;
  unsigned kept = h->sources_kept;
  for (unsigned j = h->sources_kept; j-- > 0 && full(kept, used, bytes);) {
    if (h->sources[j].planned || h->sources[j].pinned)
      continue;
    used -= h->sources[j].charge;
    kept--;
  }

  size_t lost = 0;
  for (unsigned j = h->sources_kept; j-- > 0 && full(kept, used, bytes);) {
    if (!h->sources[j].planned && !h->sources[j].pinned)
      continue;
    used -= h->sources[j].charge;
    kept--;
    lost += h->map.rows * h->sources[j].width;
  }
  return lost;
}

static rws_derived* derived_of(rws_histories* histories)
{
  if (!histories->derived) {
    histories->derived = calloc(1, sizeof(rws_derived));
    if (!histories->derived)
      rws_no_memory("rws: cannot allocate derived column history");
  }
  return histories->derived;
}

void rws_drop_whole_copy(rws_histories* histories, void* copy)
{
  rws_derived* h = histories->derived;
  source* sharer = NULL;
  for (unsigned j = 0; copy != NULL && h != NULL && j < h->kept; j++) {
    if (h->keys[j].copy == copy)
      sharer = &h->keys[j];
  }

  rws_drop_copy(copy);

  if (sharer != NULL) {
    sharer->copy = rws_shrink_copy(sharer->copy, sharer->bytes);
    sharer->data = sharer->copy;
  }
}

/* Let go of the bytes of a key that leaves its history. */
static void release(rws_histories* histories, source* key)
{
  void* copy = key->copy;
  key->copy = NULL;
  rws_drop_whole_copy(histories, copy);
  rws_release_lender(histories, &key->lender);
}

/* Drop the oldest key of a history that evicts in that order alone. */
RWS_GHOST(__attribute__((always_inline)))
static void drop_oldest(rws_histories* histories, source* keys, unsigned* kept, size_t* used)
{
  RWS_TRUSTED_BOUND(*kept > 0, "a history with no key has used nothing, and a new key is within the budget by itself");
  source* oldest = &keys[--*kept];
  *used -= oldest->charge;
  release(histories, oldest);
}

/* Only a row source is ever pinned. */
RWS_GHOST(__attribute__((always_inline)))
static void drop_unpinned(rws_histories* histories, source* keys, unsigned* kept, size_t* used)
{
  RWS_TRUSTED_BOUND(*kept > 0, "a history with no key has used nothing, and a new key is within the budget by itself");
  RWS_GHOST(unsigned before = *kept;)
  unsigned j = *kept - 1;
  while (j > 0 && keys[j].pinned)
    j--;
  if (keys[j].pinned)
    j = *kept - 1;
  *used -= keys[j].charge;
  release(histories, &keys[j]);
  RWS_TRUSTED_BOUND(*kept == before, "release() leaves the count as it was");
  memmove(keys + j, keys + j + 1, (--*kept - j) * sizeof(source));
}

/* Reserve a slot for every eligible literal on both sides. A writer
   needs the bytes only of named columns. Pinned columns leave last. */
RWS_TAKES(data, rows * width) RWS_REQUIRES(width == 4 || width == 8)
static void cache_source(
  rws_histories* histories, const void* data, size_t rows, unsigned width, uintptr_t name, SEXP vector
)
{
  rws_derived* h = histories->derived;
  size_t bytes = rows * width;
  while (full(h->sources_kept, h->sources_used, bytes))
    drop_unpinned(histories, h->sources, &h->sources_kept, &h->sources_used);
  push(histories, h->sources, &h->sources_kept, &h->sources_used,
       vector || name ? data : NULL, rows, bytes, bytes, bytes, width, vector);
  h->sources[0].name = name;
}

void rws_cache_derived(
  rws_histories* histories, const void* data, size_t rows, unsigned width, uintptr_t name, SEXP vector
)
{
  if (rows < RWS_KEY_MIN_ROWS)
    return;
  rws_derived* h = derived_of(histories);
  bool source_fits = histories->row_maps && fits_source(rows, width);
  bool keep_key = histories->derive || histories->extended_keys;
  /* After a handover a reader takes copies even of new literals.
     The row source and the predictor still share one copy. */
  bool share = vector && !histories->lenders && source_fits && keep_key;
  if (share)
    rws_share_copies(histories);
  if (source_fits)
    cache_source(histories, data, rows, width, name, vector);
  if (!keep_key)
    return;

  size_t charge = key_charge(rows, width);
  size_t budget = histories->extended_keys ? RWS_EXTENDED_BUDGET : RWS_DERIVED_BUDGET;
  unsigned limit = histories->extended_keys ? RWS_EXTENDED_KEYS : RWS_DERIVED_KEYS;
  while (h->kept == limit || h->used + charge > budget)
    drop_oldest(histories, h->keys, &h->kept, &h->used);

  RWS_TRUSTED_BOUND(h->kept < RWS_EXTENDED_KEYS, "the loop leaves fewer than the limit, and the longer limit is not given up once keys are kept");
  size_t plain = plain_bytes(rows, width);
  size_t bytes = histories->long_keys ? charge : plain;
  push(histories, h->keys, &h->kept, &h->used, data, rows, bytes, plain, charge, width, vector);
  h->keys[0].name = name;
  if (share)
    rws_copies_made(histories);

  /* Even in a file that needs the longer history, derived blocks refer
     only to the keys that the shorter one would have. */
  size_t total = 0;
  h->count = 0;
  while (h->count < h->kept && h->count < RWS_DERIVED_KEYS) {
    total += h->keys[h->count].charge;
    if (total > RWS_DERIVED_BUDGET)
      break;
    h->count++;
  }
}

/* A row map needs the history above, so it already exists. */
void rws_cache_mapped(rws_histories* histories, const void* data, size_t rows, unsigned width, SEXP vector)
{
  rws_derived* h = histories->derived;
  size_t bytes = rows > RWS_MAPPED_BUDGET / width ? RWS_MAPPED_BUDGET : rows * width;
  while (h->mapped_kept == RWS_MAPPED_KEYS || h->mapped_used + bytes > RWS_MAPPED_BUDGET)
    drop_oldest(histories, h->mapped, &h->mapped_kept, &h->mapped_used);

  push(histories, h->mapped, &h->mapped_kept, &h->mapped_used, data, rows, bytes, bytes, bytes, width, vector);
}

/* A writer can omit the strings of a vector it will not use. It
   still takes a slot, as it does for the reader. */
void rws_cache_strings(rws_histories* histories, const SEXP* strings, size_t rows, uintptr_t name, SEXP vector)
{
  if (!histories->string_rows || rows < RWS_KEY_MIN_ROWS || rows > RWS_STRING_KEY_ROWS)
    return;

  rws_derived* h = derived_of(histories);
  size_t bytes = rows * sizeof(SEXP), budget = RWS_STRING_KEY_ROWS * sizeof(SEXP);
  while (h->strings_kept == RWS_STRING_KEYS || h->strings_used + bytes > budget)
    drop_oldest(histories, h->strings, &h->strings_kept, &h->strings_used);

  push(histories, h->strings, &h->strings_kept, &h->strings_used, strings, rows, bytes, bytes, bytes, sizeof(SEXP), vector);
  h->strings[0].name = name;
}

/* Header: method, one-based key, u16 divisor, segment count or second
   one-based key, u32 row offset. The high nibble of the method is the
   block's fill: see "Missing values" below. Each affine segment adds an exclusive
   u32 end within the block and two binary64 coefficients. One Zstandard
   frame holds all the byte-shuffled XOR corrections, including special
   values and signed zero. A sum adds the two keys, a difference
   subtracts the second from the first, and a ratio divides the first by
   the second. A recycled block has a divisor of one, and takes its tables
   from the vector it is a block of. For scattered changes the u16
   counts exceptions and two blocks of gaps and values replace the XOR.

   Logarithms have the function, RWS_LOG_*, in place of the divisor. Their
   differences have the lag there, in rows, and a u32 after the header: zero
   for a vector as long as the key, whose first 'lag' rows have no
   prediction, or the rows of each column of one that lacks those rows, as
   diff() leaves it. A column of the key is 'lag' rows longer. */
enum {
  AFFINE = RWS_DERIVED_FIRST,
  QUOTIENT,
  REMAINDER,
  SUM = RWS_SUMS_FIRST,
  DIFFERENCE,
  RECYCLED = RWS_RECYCLED_FIRST,
  RATIO = RWS_RATIO_FIRST,
  CHANGES = RWS_CHANGES_FIRST,
  LOGARITHM = RWS_LOGARITHMS_FIRST,
  LOG_DIFFERENCE
};
#define HEADER 8
#define SEGMENT_SIZE 20

typedef struct segment {
  uint32_t end;
  double slope;
  double offset;
} segment;

typedef struct plan {
  uint8_t method;
  uint8_t key;
  uint16_t parameter;
  uint32_t start;
  const source* second; /* paired() methods only */
  const rws_recycled* tables; /* recycled blocks only */
  uint32_t rows; /* differences of logarithms only */
  segment pieces[RWS_DERIVED_SEGMENTS];
} plan;

RWS_TAKES(data, (i + 1) * width) RWS_REQUIRES(width == 4 || width == 8)
static double number(const uint8_t* data, unsigned width, size_t i)
{
  if (width == 4) {
    int32_t x;
    memcpy(&x, data + 4 * i, 4);
    return x == INT32_MIN ? NAN : (double) x;
  }
  double x;
  memcpy(&x, data + 8 * i, 8);
  return x;
}

/* The coefficients on disk are final. Both operations must round to
   binary64, including where the compiler normally contracts a multiply
   and add. Check rounding to nearest (including ties) and subnormals
   without changing the caller's floating-point environment. */
static bool exact_arithmetic(void)
{
  volatile double tiny = DBL_MIN;
  return rws_exact_division() && tiny * 0.5 > 0;
}

static double affine(double x, const segment* s)
{
  if (!isfinite(x))
    return NAN;
  volatile double product = x * s->slope;
  return product + s->offset;
}

/* Follow floor division for negative values. Keys outside the whole
   number range predict nothing. A subnormal is one of them even in a
   program where it compares equal to zero, so compare bits, apart from
   the sign of a zero. With "(int32_t) x == x" a compiler may take the
   bits for known. */
static double split_value(double x, unsigned method, int divisor)
{
  if (!(x >= -INT32_MAX && x <= INT32_MAX))
    return NAN;
  int32_t value = (int32_t) x;
  double exact = value;
  uint64_t bits, whole_bits;
  memcpy(&bits, &x, 8);
  memcpy(&whole_bits, &exact, 8);
  if ((bits ^ whole_bits) << 1)
    return NAN;
  int32_t r = value % divisor;
  if (method == QUOTIENT)
    return value / divisor - (r < 0);
  return r < 0 ? r + divisor : r;
}

/* The methods that take a second key. */
static bool paired(unsigned method)
{
  return method == SUM || method == DIFFERENCE || method == RATIO;
}

/* MinGW's isfinite() does a full fpclassify(). In the prediction loops
   we only need to know whether a term or result is finite. */
static bool finite_value(double x)
{
#if defined(__MINGW32__) && (defined(__GNUC__) || defined(__clang__))
  return __builtin_isfinite(x);
#else
  return isfinite(x);
#endif
}

static double combine(double x, double z, unsigned method)
{
  if (!finite_value(x) || !finite_value(z))
    return NAN;
  volatile double y = method == SUM ? x + z : method == DIFFERENCE ? x - z : x / z;
  return y;
}

/* The key less its entry of one table, over its entry of the other, each
   rounded to binary64 as sweep() leaves it. A table that is absent is all
   zeros, or all ones, which change nothing. */
static double recycle(double x, double less, double over)
{
  if (!isfinite(x))
    return NAN;
  volatile double y = x - less;
  y = y / over;
  return y;
}

/* What a block without a fill predicts, which the trials below compare. */
static double or_zero(double y)
{
  return isfinite(y) ? y : 0;
}

static int32_t whole(double y)
{
  return y >= -INT32_MAX && y <= INT32_MAX ? (int32_t) (y + (y < 0 ? -0.5 : 0.5)) : 0;
}

/*
 * Missing values
 * --------------
 * A missing term, a zero divisor or an overflow gives no finite prediction.
 * What the block predicts there is its fill, never what the processor made
 * of the operands: which NaN that is depends on the platform and on their
 * order. Blocks predicted zero before RWS_VERSION_MISSING_TERMS, and still
 * do where no value is missing.
 *
 * With a fill, a target of NA has a correction of its own wherever the
 * prediction is something else: a marker of 1 in the highest byte, which
 * hardly any correction of a close prediction has. It trades places with
 * the correction that would have given NA, so every pattern still has one.
 */
enum { NO_FILL = 0, FILL_ZERO = 1, FILL_NA = 2, FILL_QUIET = 3 }; /* as stored */
#define FILL_SHIFT 4

/* R's NA, and as arithmetic leaves it on most platforms. */
#define NA_BITS UINT64_C(0x7ff00000000007a2)
#define QUIET_NA_BITS UINT64_C(0x7ff80000000007a2)
#define NA_INT_BITS UINT64_C(0x80000000)

/* Rows predicted at a time. */
#define RUN 256

RWS_TAKES(x, n) RWS_REQUIRES(at <= key->bytes / key->width && n <= key->bytes / key->width - at)
static void load(const source* key, size_t at, size_t n, double* x)
{
  if (key->width == 8) {
    memcpy(x, key->data + 8 * at, 8 * n);
    return;
  }
  for (size_t i = 0; i < n; i++)
    x[i] = number(key->data, 4, at + i);
}

/* The row of the key that the later term of a difference is in, for the
   i-th of a vector. */
static uint64_t later_row(const plan* p, uint64_t i)
{
  return p->rows ? i + (i / p->rows + 1) * p->parameter : i;
}

/* The differences of the logarithms of a key, at most RUN of them. A run
   shares the logarithms that two of its rows take. */
RWS_TAKES(y, n) RWS_REQUIRES(n <= RUN)
RWS_REQUIRES(at <= key->bytes / key->width && n <= key->bytes / key->width - at)
static void difference(const plan* p, const source* key, size_t at, size_t n, double* y)
{
  double before[RUN];
  size_t lag = p->parameter;
  while (n) {
    RWS_BOUND(n <= RUN);
    RWS_BOUND(RWS_ROOM(y) >= n * sizeof(double));
    size_t take = n;
    if (p->rows && take > p->rows - at % p->rows)
      take = p->rows - at % p->rows;
    size_t row = (size_t) later_row(p, at);
    RWS_TRUSTED_BOUND(
      row <= key->bytes / key->width && take <= key->bytes / key->width - row,
      "every caller asks later_row() of the last row of the block, and later_row() only grows"
    );

    load(key, row, take, y);
    rws_logarithms(RWS_LOG_NATURAL, y, y, take);

    /* the earlier terms: rows that the key does not have, then those
       before this run, then those in it */
    size_t apart = take < lag ? take : lag;
    size_t absent = row < lag ? lag - row : 0;
    if (absent > apart)
      absent = apart;
    for (size_t i = 0; i < absent; i++)
      before[i] = NAN;
    if (absent < apart) {
      RWS_BOUND(row + absent >= lag && apart <= take);
      load(key, row + absent - lag, apart - absent, before + absent);
      rws_logarithms(RWS_LOG_NATURAL, before + absent, before + absent, apart - absent);
    }
    memcpy(before + apart, y, (take - apart) * sizeof(double));
    for (size_t i = 0; i < take; i++)
      y[i] = combine(y[i], before[i], DIFFERENCE);

    at += take;
    y += take;
    n -= take;
  }
}

/* The predictions for 'n' rows from 'from' on, counted within the block,
   which are not finite where the plan has none. Prediction and restoration
   use the same operation. */
RWS_TAKES(y, n) RWS_REQUIRES(n <= RUN)
RWS_REQUIRES(p->start + from <= key->bytes / key->width && n <= key->bytes / key->width - (p->start + from))
static void predict(const plan* p, const source* key, size_t from, size_t n, double* y)
{
  size_t at = p->start + from;
  if (p->method == LOG_DIFFERENCE) {
    difference(p, key, at, n, y);
    return;
  }
  load(key, at, n, y);

  if (p->method == AFFINE) {
    const segment* s = p->pieces;
    while (from >= s->end) {
      RWS_TRUSTED_BOUND(s + 1 < p->pieces + RWS_DERIVED_SEGMENTS, "the last segment ends after 'from'");
      s++;
    }
    for (size_t i = 0; i < n; i++) {
      RWS_TRUSTED_BOUND(RWS_ROOM(s) >= sizeof(segment), "the last segment ends at the count, past this row");
      if (from + i == s->end) {
        RWS_TRUSTED_BOUND(s + 1 < p->pieces + RWS_DERIVED_SEGMENTS, "the final segment ends after this row");
        s++;
      }
      y[i] = affine(y[i], s);
    }
  } else if (paired(p->method)) {
    double z[RUN];
    RWS_TRUSTED_BOUND(
      at <= p->second->bytes / p->second->width && n <= p->second->bytes / p->second->width - at,
      "a block that takes two keys is written and read only once covers() holds of the second for its rows"
    );
    load(p->second, at, n, z);
    for (size_t i = 0; i < n; i++)
      y[i] = combine(y[i], z[i], p->method);
  } else if (p->method == RECYCLED) {
    const rws_recycled* t = p->tables;
    RWS_GHOST(size_t entries = t->entries;)
    RWS_TRUSTED_BOUND(entries > 0, "a recycled block must have a nonempty table");
    size_t entry = at / t->step % t->entries;
    size_t run = at % t->step;
    for (size_t i = 0; i < n; i++) {
      RWS_TRUSTED_BOUND(t->entries == entries, "the predictions go to a separate output, leaving the table alone");
      RWS_BOUND(entry < entries);
      y[i] = recycle(y[i], t->subtract ? t->subtract[entry] : 0, t->divide ? t->divide[entry] : 1);
      if (++run == t->step) {
        run = 0;
        RWS_TRUSTED_BOUND(t->entries == entries, "the output just written is separate from the table");
        if (++entry == t->entries)
          entry = 0;
        RWS_BOUND(entry < entries);
      }
    }
  } else if (p->method == LOGARITHM) {
    rws_logarithms(p->parameter, y, y, n);
  } else {
    for (size_t i = 0; i < n; i++)
      y[i] = split_value(y[i], p->method, p->parameter);
  }
}

static uint64_t get_bits(const uint8_t* data, unsigned width, size_t i)
{
  if (width == 4) {
    uint32_t narrow;
    memcpy(&narrow, data + 4 * i, 4);
    return narrow;
  }
  uint64_t bits;
  memcpy(&bits, data + 8 * i, 8);
  return bits;
}

static void put_bits(uint8_t* data, unsigned width, size_t i, uint64_t bits)
{
  if (width == 4) {
    uint32_t narrow = (uint32_t) bits;
    memcpy(data + 4 * i, &narrow, 4);
  } else {
    memcpy(data + 8 * i, &bits, 8);
  }
}

static uint64_t prediction_bits(double y, unsigned width, uint64_t fill)
{
  if (!finite_value(y))
    return fill;
  if (width == 4)
    return (uint32_t) whole(y);
  uint64_t bits;
  memcpy(&bits, &y, 8);
  return bits;
}

/* Between targets and corrections, which without a fill is the same
   operation both ways. Both buffers may be unaligned. No floating-point
   operation touches the target bits. */
RWS_TAKES(input, count * width) RWS_TAKES(output, count * width)
RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(p->start <= key->bytes / key->width && count <= key->bytes / key->width - p->start)
static void apply(
  const plan* p,
  const source* key,
  const uint8_t* input,
  uint8_t* output,
  size_t count,
  unsigned width,
  unsigned fill,
  bool restore
) {
  const uint64_t na = width == 4 ? NA_INT_BITS : NA_BITS;
  const uint64_t filled = fill == FILL_NA ? na : fill == FILL_QUIET ? QUIET_NA_BITS : 0;
  const uint64_t marker = UINT64_C(1) << (8 * (width - 1));
  double y[RUN];
  for (size_t from = 0; from < count; from += RUN) {
    size_t n = count - from < RUN ? count - from : RUN;
    const uint8_t* in = input + from * width;
    uint8_t* out = output + from * width;
    predict(p, key, from, n, y);

    if (fill == NO_FILL && width == 8) {
      for (size_t i = 0; i < n; i++)
        put_bits(out, 8, i, get_bits(in, 8, i) ^ prediction_bits(y[i], 8, 0));
      continue;
    }
    if (fill == NO_FILL) {
      for (size_t i = 0; i < n; i++)
        put_bits(out, 4, i, get_bits(in, 4, i) ^ prediction_bits(y[i], 4, 0));
      continue;
    }

    for (size_t i = 0; i < n; i++) {
      uint64_t bits = get_bits(in, width, i);
      uint64_t prediction = prediction_bits(y[i], width, filled);
      uint64_t x = restore ? bits : bits ^ prediction;
      uint64_t missing = prediction ^ na;
      if (missing && (x == missing || x == marker))
        x ^= missing ^ marker;
      put_bits(out, width, i, restore ? x ^ prediction : x);
    }
  }
}

/* The commonest target where there is no prediction. A block that would
   gain nothing by a fill has none, so that earlier readers take it. */
RWS_TAKES(data, count * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(p->start <= key->bytes / key->width && count <= key->bytes / key->width - p->start)
static unsigned choose_fill(const plan* p, const source* key, const uint8_t* data, size_t count, unsigned width)
{
  const uint64_t na = width == 4 ? NA_INT_BITS : NA_BITS;
  size_t missing = 0, quiet = 0;
  for (size_t i = 0; i < count; i++) {
    uint64_t bits = get_bits(data, width, i);
    missing += bits == na;
    quiet += bits == QUIET_NA_BITS;
  }
  if (!missing && !quiet)
    return NO_FILL;

  /* targets without a prediction, by what they are */
  size_t zeros = 0, nas = 0, quieted = 0;
  double y[RUN];
  for (size_t from = 0; from < count; from += RUN) {
    size_t n = count - from < RUN ? count - from : RUN;
    predict(p, key, from, n, y);
    for (size_t i = 0; i < n; i++) {
      if (isfinite(y[i]))
        continue;
      uint64_t bits = get_bits(data, width, from + i);
      zeros += bits == 0;
      nas += bits == na;
      quieted += bits == QUIET_NA_BITS;
    }
  }
  if (zeros >= nas && zeros >= quieted)
    return missing ? FILL_ZERO : NO_FILL;
  return quieted > nas ? FILL_QUIET : FILL_NA;
}

typedef struct sample {
  double x[SAMPLE];
  double y[SAMPLE];
} sample;

typedef struct block {
  const source* key;
  const uint8_t* data;
  unsigned width;
  size_t start;
  size_t count;
} block;

static void collect(sample* pairs, const block* b, size_t from, size_t n)
{
  for (size_t j = 0; j < SAMPLE; j++) {
    size_t i = from + j * n / SAMPLE;
    pairs->x[j] = number(b->key->data, b->key->width, b->start + i);
    pairs->y[j] = number(b->data, b->width, i);
  }
}

/* Reject a poor divisor quickly. Demand near-exact hits across the
   block, but never rely on the sample for restoration. */
static bool split_plan(plan* p, const sample* pairs)
{
  static const unsigned divisors[] = { 10, 60, 100, 1000 };
  for (unsigned j = 0; j < sizeof(divisors) / sizeof(*divisors); j++) {
    for (unsigned method = QUOTIENT; method <= REMAINDER; method++) {
      unsigned missed = 0;
      for (unsigned i = 0; i < SAMPLE; i++) {
        if (pairs->y[i] != or_zero(split_value(pairs->x[i], method, divisors[j])) && ++missed > 2)
          break;
      }
      if (missed <= 2) {
        p->method = (uint8_t) method;
        p->parameter = (uint16_t) divisors[j];
        return true;
      }
    }
  }
  return false;
}

/* Rounding noise in the fitted coefficients often hides a short decimal
   like 1.8. This affects only the size of the corrections. */
static double simplify(double x)
{
  if (fabs(x) > 1e6)
    return x;
  double rounded = (int64_t) (x * 1e9 + (x < 0 ? -0.5 : 0.5)) / 1e9;
  return fabs(x - rounded) <= 32 * DBL_EPSILON * fabs(x) ? rounded : x;
}

static bool matches(const segment* s, double x, double y)
{
  return isfinite(y) && fabs(or_zero(affine(x, s)) - y) <= 1e-10 * fabs(y) + DBL_MIN;
}

static bool fit(const sample* pairs, segment* s)
{
  double low = DBL_MAX, high = -DBL_MAX, first = 0, last = 0;
  unsigned used = 0;
  for (unsigned i = 0; i < SAMPLE; i++) {
    double x = pairs->x[i], y = pairs->y[i];
    if (!isfinite(x) || !isfinite(y))
      continue;
    used++;
    if (x < low) {
      low = x;
      first = y;
    }
    if (x > high) {
      high = x;
      last = y;
    }
  }
  if (used < SAMPLE / 2 || low >= high)
    return false;
  double slope = (last - first) / (high - low);
  if (!isfinite(slope) || slope == 0)
    return false;
  s->slope = simplify(slope);
  double offset = first - low * s->slope;
  if (!isfinite(offset) || !s->slope)
    return false;
  s->offset = fabs(offset) <= 32 * DBL_EPSILON * fabs(first) ? 0 : simplify(offset);
  unsigned missed = 0;
  for (unsigned i = 0; i < SAMPLE; i++) {
    double x = pairs->x[i], y = pairs->y[i];
    if (isfinite(x) && isfinite(y) && !matches(s, x, y) && ++missed > used / 8)
      return false;
  }
  return true;
}

/* A single fit is usually enough. Otherwise try long runs, fitting a
   new line only after eight consecutive misses. Segment boundaries are
   stored explicitly, so reading never needs a grouping column or a fit. */
static bool affine_plan(plan* p, const block* b, sample* pairs)
{
  p->method = AFFINE;
  p->parameter = 1;
  if (fit(pairs, p->pieces)) {
    p->pieces[0].end = (uint32_t) b->count;
    return true;
  }
  size_t from = 0;
  for (unsigned j = 0; j < RWS_DERIVED_SEGMENTS; j++) {
    segment* s = &p->pieces[j];
    collect(pairs, b, from, SAMPLE);
    if (!fit(pairs, s))
      return false;
    unsigned missed = 0;
    size_t end = b->count;
    for (size_t i = from + SAMPLE; i < b->count; i++) {
      double x = number(b->key->data, b->key->width, b->start + i);
      double y = number(b->data, b->width, i);
      if (matches(s, x, y)) {
        missed = 0;
      } else if (++missed == 8) {
        if (i + 1 - missed + SAMPLE <= b->count)
          end = i + 1 - missed;
        break;
      }
    }
    s->end = (uint32_t) end;
    p->parameter = (uint16_t) (j + 1);
    if (end == b->count)
      return true;
    from = end;
  }
  return false;
}

/* A key keeps only so much of itself. */
static bool covers(const source* key, size_t start, size_t count)
{
  size_t limit = key->bytes / key->width;
  return start < limit && count <= limit - start;
}

/* The number that names the j-th newest derived key, from zero, which goes
   around those of the columns written through a row map. */
static unsigned key_number(unsigned j)
{
  return j + 1 < RWS_MAPPED_FIRST ? j + 1 : j + 1 + RWS_MAPPED_KEYS;
}

/* The key of a number, or NULL if there is none. */
static const source* resolve(const rws_derived* h, unsigned key)
{
  if (key == 0)
    return NULL;
  if (rws_names_mapped(key)) {
    unsigned m = key - RWS_MAPPED_FIRST;
    return m < h->mapped_kept ? &h->mapped[m] : NULL;
  }

  unsigned j = key < RWS_MAPPED_FIRST ? key - 1 : key - 1 - RWS_MAPPED_KEYS;
  return j < h->count ? &h->keys[j] : NULL;
}

/* Whether a winning derived block of 'count' elements takes some of a
   key past what a reader keeps in a file that does not set
   RWS_VERSION_LONG_KEYS. */
bool rws_derived_reaches_past(const rws_histories* histories, const uint8_t* coded, size_t count)
{
  uint16_t second;
  uint32_t start;
  memcpy(&second, coded + 2, 2);
  memcpy(&start, coded + 4, 4);

  const rws_derived* h = histories->derived;
  if ((coded[0] & RWS_DERIVED_METHOD) == LOG_DIFFERENCE) {
    plan p = { .parameter = second };
    memcpy(&p.rows, coded + HEADER, 4);
    const source* key = resolve(h, coded[1]);
    return later_row(&p, (uint64_t) start + count - 1) >= key->plain / key->width;
  }
  const source* keys[] = { resolve(h, coded[1]), NULL };
  if (paired(coded[0] & RWS_DERIVED_METHOD))
    keys[1] = resolve(h, second);
  for (unsigned i = 0; i < 2 && keys[i]; i++) {
    if (start + count > keys[i]->plain / keys[i]->width)
      return true;
  }
  return false;
}

/* Every key that a block can name: see resolve(). */
#define CANDIDATES RWS_DERIVED_CANDIDATES

/* The keys with the target's rows that cover the block, newest first
   across both histories. A model's own vectors are newer than the
   response it was fit to, and as keys could hide it from the trials (#456). */
RWS_TAKES(found, CANDIDATES) RWS_RETURNS_AT_MOST(CANDIDATES)
static unsigned candidates(const rws_derived* h, size_t rows, size_t start, size_t count, unsigned* found)
{
  unsigned k = 0, j = 0, m = 0;
  while (k < CANDIDATES) {
    while (j < h->count && (h->keys[j].rows != rows || !covers(&h->keys[j], start, count)))
      j++;
    while (m < h->mapped_kept && (h->mapped[m].rows != rows || !covers(&h->mapped[m], start, count)))
      m++;
    if (j == h->count && m == h->mapped_kept)
      break;

    if (m == h->mapped_kept || (j < h->count && h->keys[j].age > h->mapped[m].age))
      found[k++] = key_number(j++);
    else
      found[k++] = RWS_MAPPED_FIRST + m++;
  }
  return k;
}

unsigned rws_derived_keys(const rws_histories* histories, size_t rows, unsigned* found)
{
  const rws_derived* h = histories->derived;
  return h != NULL ? candidates(h, rows, 0, rows, found) : 0;
}

const rws_source* rws_derived_key(const rws_histories* histories, uint64_t key, size_t rows)
{
  const rws_derived* h = histories->derived;
  if (h == NULL || key == 0 || key > CANDIDATES)
    return NULL;

  const source* found = resolve(h, (unsigned) key);
  return found != NULL && found->rows == rows && covers(found, 0, rows) ? found : NULL;
}

/* The newest key of 'rows' elements that every element of 'x' from 'from'
   on is within a millionth of, as doubles in 'out', which may be 'x'.
   Returns false if there is none, as when the writer makes no derived
   blocks. */
bool rws_derived_near(const rws_histories* histories, size_t rows, size_t from, const double* x, double* out)
{
  const rws_derived* h = histories->derived;
  if (!h || !histories->derive)
    return false;

  /* Near is a millionth of an element, and for the small ones of 1, or
     of the largest if that is less: a vector of zeros is not near a
     column of small values. */
  double least = 0;
  for (size_t i = from; i < rows && least < 1; i++) {
    if (fabs(x[i]) > least)
      least = fabs(x[i]);
  }
  if (least > 1)
    least = 1;

  unsigned found[CANDIDATES];
  unsigned k = candidates(h, rows, 0, rows, found);
  for (unsigned j = 0; j < k; j++) {
    const source* key = resolve(h, found[j]);
    size_t i = from;
    for (; i < rows; i++) {
      /* an infinite element would be within an infinite distance of any */
      double value = number(key->data, key->width, i);
      if (!isfinite(value) || !(fabs(value - x[i]) <= 1e-6 * (fabs(value) > least ? fabs(value) : least)))
        break;
    }
    if (i < rows)
      continue;

    for (i = 0; i < rows; i++)
      out[i] = number(key->data, key->width, i);
    return true;
  }
  return false;
}

static size_t header_size(const plan* p)
{
  return HEADER + (p->method == AFFINE ? (size_t) SEGMENT_SIZE * p->parameter : p->method == LOG_DIFFERENCE ? 4 : 0);
}

RWS_RETURNS_ZERO_OR_AT_LEAST(HEADER)
RWS_TAKES(data, n) RWS_TAKES(dest, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(width == 4 || width == 8)
static size_t encode(rws_writer* w, const plan* p, const uint8_t* data, size_t n, unsigned width, uint8_t* dest)
{
  const source* key = resolve(w->histories.derived, p->key);
  size_t header = header_size(p);
  if (header >= n)
    return 0;
  unsigned fill = w->policy.try_missing_terms ? choose_fill(p, key, data, n / width, width) : NO_FILL;
  apply(p, key, data, (uint8_t*) w->workspace.codes, n / width, width, fill, false);
  rws_shuffle((uint8_t*) w->workspace.codes, (uint8_t*) w->workspace.wholes, n, width);
  size_t bytes = rws_zstd_compress(w->workspace.encoder, w->workspace.wholes, n, dest + header, n - header);
  if (!bytes)
    return 0;

  dest[0] = (uint8_t) (p->method | fill << FILL_SHIFT);
  dest[1] = p->key;
  memcpy(dest + 2, &p->parameter, 2);
  memcpy(dest + 4, &p->start, 4);
  if (p->method == LOG_DIFFERENCE)
    memcpy(dest + HEADER, &p->rows, 4);
  if (p->method == AFFINE) {
    for (unsigned i = 0; i < p->parameter; i++) {
      uint8_t* at = dest + HEADER + i * SEGMENT_SIZE;
      memcpy(at, &p->pieces[i].end, 4);
      memcpy(at + 4, &p->pieces[i].slope, 8);
      memcpy(at + 12, &p->pieces[i].offset, 8);
    }
  }
  return header + bytes;
}

size_t rws_encode_derived(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest, bool* tried)
{
  const rws_derived* h = w->histories.derived;
  size_t start = w->prediction.start;
  size_t count = n / width;
  *tried = false;
  if (!h || start >= RWS_DERIVED_BUDGET / 4 || count < SAMPLE)
    return 0;

  plan p;
  p.start = (uint32_t) start;
  p.second = NULL;
  p.tables = NULL;
  unsigned found[CANDIDATES];
  unsigned k = candidates(h, w->prediction.derived_rows, start, count, found);
  for (unsigned j = 0; j < k; j++) {
    block b = { resolve(h, found[j]), data, width, start, count };
    sample pairs;
    collect(&pairs, &b, 0, count);
    if (!split_plan(&p, &pairs) && (!exact_arithmetic() || !affine_plan(&p, &b, &pairs)))
      continue;

    /* Try just the first convincing source. Compare the complete result
       against the other filters and any proposed split in write_block(). */
    p.key = (uint8_t) found[j];
    *tried = true;
    return encode(w, &p, data, n, width, dest);
  }
  return 0;
}

/* A double is close when the two agree to about ten significant digits,
   as an affine fit must. An integer must round to the same value. */
static bool agrees(double prediction, double y, unsigned width)
{
  if (width == 4)
    return whole(prediction) == (int32_t) y;
  return fabs(prediction - y) <= 1e-10 * fabs(y) + DBL_MIN;
}

/*
 * In a linear model without an offset, lm.fit() computes the fitted values
 * as y - residuals, so any one of the response, the residuals and the
 * fitted values follows from the other two, give or take the last bits
 * of a double. Totals stored next to their parts are similar, and so are
 * rates stored next to what they are a rate of. Count, for every pair of
 * keys, the sampled rows that their sum, difference or, for doubles,
 * quotient comes close to. R gives a double for every quotient.
 * candidates() gives at most CANDIDATES keys, or 6,048 sums and
 * differences and 4,032 quotients, and most of those miss on the first
 * rows they are compared on; tools/columns.md has the time this takes. A
 * true identity holds on every row, and the corrections absorb the rows
 * it misses by rounding. Dummy variables can agree by chance, which the
 * comparison of complete blocks in write_block() catches.
 */
size_t rws_encode_sums(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest, bool* tried)
{
  const rws_derived* h = w->histories.derived;
  size_t start = w->prediction.start;
  size_t count = n / width;
  *tried = false;
  if (!h || count < SAMPLE || !exact_arithmetic())
    return 0;

  unsigned found[CANDIDATES];
  unsigned k = candidates(h, w->prediction.derived_rows, start, count, found);
  if (k < 2)
    return 0;
  const source* keys[CANDIDATES];
  for (unsigned a = 0; a < k; a++)
    keys[a] = resolve(h, found[a]);

  /* The rows a pair is compared on: those of the sample with a finite
     target. */
  double y[SAMPLE];
  double x[CANDIDATES][SAMPLE];
  unsigned used = 0;
  for (unsigned s = 0; s < SAMPLE; s++) {
    size_t i = s * count / SAMPLE;
    y[used] = number(data, width, i);
    if (!isfinite(y[used]))
      continue;
    for (unsigned a = 0; a < k; a++)
      x[a][used] = number(keys[a]->data, keys[a]->width, start + i);
    used++;
  }
  if (used < SAMPLE / 2)
    return 0;

  /* A pair wins with at most 'allowed' misses, so it is dropped at one
     more: most pairs of unrelated keys miss on the first rows. The pair
     with the fewest misses wins, and ties go to sums, then differences,
     then quotients, and then to the newest keys. Sums are symmetric, so
     only pairs with a < b count them. */
  static const uint8_t methods[] = { SUM, DIFFERENCE, RATIO };
  unsigned trials = width == 8 ? 3 : 2;
  unsigned allowed = used / 8, fewest = allowed + 1, method = 0, first = 0, second = 0;
  for (unsigned m = 0; m < trials; m++) {
    for (unsigned a = 0; a < k; a++) {
      for (unsigned b = m ? 0 : a + 1; b < k; b++) {
        if (a == b)
          continue;
        unsigned missed = 0;
        for (unsigned i = 0; i < used && missed < fewest; i++)
          missed += !agrees(or_zero(combine(x[a][i], x[b][i], methods[m])), y[i], width);
        if (missed < fewest) {
          fewest = missed;
          method = methods[m];
          first = a;
          second = b;
        }
      }
    }
  }
  if (fewest > allowed)
    return 0;

  plan p;
  p.method = (uint8_t) method;
  p.key = (uint8_t) found[first];
  p.parameter = (uint16_t) found[second];
  p.start = (uint32_t) start;
  p.second = keys[second];
  p.tables = NULL;
  *tried = true;
  return encode(w, &p, data, n, width, dest);
}

/* The 'index'-th of a sequence of positions below 'size' that no shape of
   array lines up with. Evenly spaced positions can all be one row of a
   grid, such as the pole of a map, or a row that is missing; so can the
   low bits of a product, when 'size' is a power of two as the extents of
   arrays often are. The second multiplier is from a hash by degski:
   https://gist.github.com/degski/6e2069d6035ae04d5d6f64981c995ec2 */
static size_t scatter(uint64_t index, size_t size)
{
  uint64_t x = (index + 1) * UINT64_C(0x9E3779B97F4A7C15);
  x ^= x >> 32;
  x *= UINT64_C(0xD6E8FEB86659FD93);
  x ^= x >> 32;
  return (size_t) (x % size);
}

/* Compare the same scattered rows of each key, newest first for ties.
   Stop once a key cannot win. Only the winner gets a full comparison,
   with the same one-third limit as for a dominant value. Allow a few
   extra misses on the sample so a scattered quarter usually gets tried. */
const uint8_t* rws_change_key(
  const rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t budget,
  uint8_t* id
) {
  const rws_derived* h = w->histories.derived;
  if (!h)
    return NULL;

  size_t start = w->prediction.start;
  size_t count = n / width;
  unsigned found[CANDIDATES];
  unsigned k = candidates(h, w->prediction.derived_rows, start, count, found);
  const uint8_t* best = NULL;
  unsigned fewest = 27; /* at least 38 of 64 rows agree, as for dominant values */

  /* Unrelated sparse columns can agree on most rows. In balanced
     mode, allow a byte per sampled change for its gap. Compact tries
     compressing the gaps even when that estimate would lose. */
  if (w->policy.mode == RWS_BALANCED && budget * SAMPLE < fewest * count)
    fewest = (unsigned) (budget * SAMPLE / count) + 1;

  for (unsigned j = 0; j < k && fewest; j++) {
    const source* key = resolve(h, found[j]);
    if (key->width != width)
      continue;
    const uint8_t* base = key->data + start * width;
    unsigned missed = 0;
    for (unsigned s = 0; s < SAMPLE && missed < fewest; s++) {
      size_t at = scatter(s, count) * width;
      missed += memcmp(data + at, base + at, width) != 0;
    }
    if (missed < fewest) {
      fewest = missed;
      best = base;
      *id = (uint8_t) found[j];
    }
  }
  return best;
}

/*
 * Recycled tables
 * ---------------
 * sweep() subtracts from an array, or divides it by, a table that has an
 * entry for each cell of some of its dimensions, and scale() does one and
 * then the other with an entry for each column. The result is a key that
 * the stream already holds and a table recycled along it: element i takes
 * entry (i / step) % entries, where 'step' is the product of the extents
 * ahead of the table's dimensions. No block could hold the table, which
 * every block of the array needs, so the array does, ahead of its blocks:
 * see RWS_VERSION_RECYCLED.
 *
 * The table need not be in the stream, or come before the array where it
 * is: the variables of a workspace are written by name. The writer makes
 * it from the key and the array, whose members for an entry all give the
 * same one, give or take a rounding. scale() leaves its two tables in the
 * attributes of its result, where nothing else tells them apart. An entry
 * that misses costs the bits of its corrections, as in any derived block.
 */

/* Entries that a table is tried on, and members that an entry is made
   from. */
#define ENTRIES 16
#define MEMBERS 8

/* How many of the first 'limit' elements take an entry. */
static size_t members(const rws_recycled* t, size_t entry, size_t limit)
{
  size_t period = t->step * t->entries;
  size_t first = entry * t->step, rest = limit % period;
  size_t partial = rest > first ? rest - first : 0;
  return limit / period * t->step + (partial < t->step ? partial : t->step);
}

/* The index of an entry's k-th member. */
static size_t member(const rws_recycled* t, size_t entry, size_t k)
{
  return k / t->step * t->step * t->entries + entry * t->step + k % t->step;
}

/* What the entry of the one table has to be for 'x' to give 'y', as near
   as an operation that has been rounded tells, and how far from it
   another member of the same entry can be. */
static bool guess(unsigned table, double x, double y, double* entry, double* slack)
{
  if (!isfinite(x) || !isfinite(y))
    return false;

  if (table == RWS_RECYCLED_SUBTRACT) {
    *entry = x - y;
    *slack = 4 * DBL_EPSILON * (fabs(x) + fabs(y));
    return true;
  }

  /* nothing divides zero into anything else */
  if (y == 0)
    return false;
  *entry = x / y;
  *slack = 4 * DBL_EPSILON * fabs(*entry);
  return isfinite(*entry) && *entry != 0;
}

/* Whether the members of an entry agree on it, for most of a sample of
   the entries, and the entries are not all the same: an affine block
   covers a constant. */
static bool recycles(const rws_recycled* t, unsigned table, const source* key, const double* data, size_t limit)
{
  size_t sampled = t->entries < ENTRIES ? t->entries : ENTRIES;

  unsigned tried = 0, agreed = 0;
  bool varied = false;
  double first = 0, first_slack = 0;
  for (size_t s = 0; s < sampled; s++) {
    size_t entry = t->entries <= ENTRIES ? s : scatter(s, t->entries);
    size_t size = members(t, entry, limit);
    if (size < 2)
      continue;

    /* Three members, differently for each entry. Members a fixed step
       apart can share an entry of the table that the array really has,
       which a smaller one is tried ahead of. */
    size_t picks[3];
    double value = 0, value_slack = 0;
    unsigned valid = 0;
    bool same = true;
    for (unsigned j = 0; j < 3; j++) {
      picks[j] = scatter(3 * s + j, size);
      if ((j > 0 && picks[j] == picks[0]) || (j > 1 && picks[j] == picks[1]))
        continue;

      size_t i = member(t, entry, picks[j]);
      double candidate, slack;
      if (!guess(table, number(key->data, key->width, i), data[i], &candidate, &slack))
        continue;

      if (!valid++) {
        value = candidate;
        value_slack = slack;
      } else if (fabs(candidate - value) > slack + value_slack) {
        same = false;
      }
    }
    if (valid < 2)
      continue;

    if (!tried++) {
      first = value;
      first_slack = value_slack;
    } else if (fabs(value - first) > value_slack + first_slack) {
      varied = true;
    }
    agreed += same;
  }
  return varied && tried >= (sampled + 1) / 2 && agreed >= tried - tried / 8;
}

static bool hits(unsigned table, double x, double y, double entry)
{
  double prediction = or_zero(table == RWS_RECYCLED_SUBTRACT ? recycle(x, entry, 1) : recycle(x, 0, entry));
  return memcmp(&prediction, &y, 8) == 0;
}

/* The double next to a finite one that is not zero, away from zero or
   towards it. Not nextafter(): nothing else here needs libm, which a C
   program that links the static library would then have to name. */
static double neighbour(double value, bool away)
{
  uint64_t bits;
  memcpy(&bits, &value, 8);
  bits = away ? bits + 1 : bits - 1;
  memcpy(&value, &bits, 8);
  return value;
}

/* The entry that gives the most of its members to the bit. The first few
   of them each propose what guess() makes of them, and for a division its
   two neighbours: the quotient of two rounded numbers can be one off. */
static double settle(unsigned table, const double* x, const double* y, size_t n)
{
  double best = table == RWS_RECYCLED_SUBTRACT ? 0 : 1;
  size_t most = 0;
  unsigned proposals = 0;
  for (size_t k = 0; k < n && proposals < 3 && most < n; k++) {
    double value, slack;
    if (!guess(table, x[k], y[k], &value, &slack))
      continue;

    proposals++;
    double candidates[] = { value, neighbour(value, true), neighbour(value, false) };
    unsigned count = table == RWS_RECYCLED_SUBTRACT ? 1 : 3;
    for (unsigned c = 0; c < count && most < n; c++) {
      size_t hit = 0;
      for (size_t j = 0; j < n; j++)
        hit += hits(table, x[j], y[j], candidates[c]);
      if (hit > most) {
        most = hit;
        best = candidates[c];
      }
    }
  }
  return best;
}

static void recover(
  const rws_recycled* t,
  unsigned table,
  const source* key,
  const double* data,
  size_t limit,
  double* entries
) {
  for (size_t entry = 0; entry < t->entries; entry++) {
    size_t size = members(t, entry, limit);
    size_t n = size < MEMBERS ? size : MEMBERS;
    double x[MEMBERS], y[MEMBERS];
    for (size_t k = 0; k < n; k++) {
      size_t pick = size <= MEMBERS ? k : scatter(entry * MEMBERS + k, size);
      size_t i = member(t, entry, pick);
      x[k] = number(key->data, key->width, i);
      y[k] = data[i];
    }
    entries[entry] = settle(table, x, y, n);
  }
}

/* Whether both of scale()'s tables give a sample of the array, as nearly
   as an affine fit has to. */
static bool follows(const rws_recycled* t, const source* key, const double* data, size_t limit)
{
  unsigned used = 0, close = 0;
  for (unsigned s = 0; s < SAMPLE; s++) {
    size_t i = scatter(s, limit);
    size_t entry = i / t->step % t->entries;
    double x = number(key->data, key->width, i), y = data[i];
    if (!isfinite(x) || !isfinite(y))
      continue;

    used++;
    close += agrees(or_zero(recycle(x, t->subtract[entry], t->divide[entry])), y, 8);
  }
  return used >= SAMPLE / 2 && close >= used - used / 8;
}

/* What the tables take, if the blocks that the key covers save more than
   that with them, and zero otherwise. The blocks are measured in order,
   each with the tables and without, until they have saved it: a block
   takes no more with tables than without, as process_block() tries them.
   Few blocks are measured when the tables pay, and no sample stands for
   the others when they may not: blocks that need no help can sit between
   the ones that do, and a block is predicted from keys that the blocks
   before it chose. */
static size_t pays(
  rws_writer* w,
  const double* data,
  size_t n,
  size_t limit,
  const rws_recycled* t,
  const double* entries,
  size_t count
) {
  /* The marker, the byte, two varints and the entries, as
     rws_write_recycled() writes them: in blocks of their own, or too few
     for that and as they are, with what else is buffered. */
  size_t cost = 3 * RWS_VARINT_MAX + 1 + count * 8;
  if (count * 8 >= RWS_FILTER_MIN_SIZE) {
    rws_prediction saved = rws_suspend_prediction(w);
    cost = 3 * RWS_VARINT_MAX + 1 + rws_matrix_cost(w, (const uint8_t*) entries, count * 8, 8);
    w->prediction = saved;
  }

  const size_t rows = RWS_BLOCK_SIZE / 8;
  size_t blocks = limit < n ? limit / rows : (n + rows - 1) / rows;
  rws_prediction tabled = w->prediction, plain = w->prediction;
  tabled.recycled = *t;
  size_t with = 0, without = 0;
  for (size_t b = 0; b < blocks && without <= with + cost; b++) {
    size_t offset = b * RWS_BLOCK_SIZE;
    size_t size = n * 8 - offset < RWS_BLOCK_SIZE ? n * 8 - offset : RWS_BLOCK_SIZE;
    with += rws_block_cost(w, &tabled, (const uint8_t*) data, offset, size, 8);
    without += rws_block_cost(w, &plain, (const uint8_t*) data, offset, size, 8);
  }
  return without > with + cost ? cost : 0;
}

typedef struct layout {
  size_t step;
  size_t entries;
} layout;

/* Every run of consecutive dimensions but all of them, smallest table
   first: a table over the first dimension also passes as a larger one
   over the first two. Each entry has at least four members. */
RWS_TAKES(found, RWS_RECYCLED_EXTENTS * (RWS_RECYCLED_EXTENTS + 1) / 2)
RWS_REQUIRES(shape->n_extents <= RWS_RECYCLED_EXTENTS)
static unsigned layouts(const rws_array* shape, size_t n, layout* found)
{
  unsigned count = 0;
  size_t step = 1;
  for (unsigned from = 0; from < shape->n_extents; from++) {
    size_t entries = 1;
    for (unsigned to = from; to < shape->n_extents; to++) {
      entries *= shape->extents[to];
      if (entries < 2 || entries > n / 4)
        continue;

      unsigned at = count++;
      while (at > 0 && found[at - 1].entries > entries) {
        found[at] = found[at - 1];
        at--;
      }
      found[at] = (layout) { step, entries };
    }
    step *= shape->extents[from];
  }
  return count;
}

/* How many of a table's entries the first 'limit' elements take. */
static size_t reached(size_t step, size_t entries, size_t limit)
{
  size_t reach = (limit + step - 1) / step;
  return reach < entries ? reach : entries;
}

/*
 * Look for tables that give the array from one of the keys of its length,
 * newest first, and keep them if its blocks gain by them. Returns the
 * vector that holds them, for the caller to protect until the array is
 * written, or R_NilValue. The blocks then try the tables against the key
 * they were found for, each with the other trials: rws_encode_recycled().
 * Nothing is written here: a layout that suspends the predictors may yet
 * take the array, and has no use for tables.
 *
 * A key is known only as far as it keeps itself. The tables are made from,
 * and paid for by, the elements it covers, and have only the entries
 * that those take.
 */
SEXP rws_find_recycled(rws_writer* w, const double* data, size_t n, const rws_array* shape)
{
  const rws_derived* h = w->histories.derived;
  const size_t rows = RWS_BLOCK_SIZE / 8;
  if (!h || !w->prediction.derived_rows || n < RWS_KEY_MIN_ROWS || !exact_arithmetic())
    return R_NilValue;

  layout tried[RWS_RECYCLED_EXTENTS * (RWS_RECYCLED_EXTENTS + 1) / 2];
  RWS_BOUND(shape->n_extents <= RWS_RECYCLED_EXTENTS);
  unsigned shapes = layouts(shape, n, tried);
  if (!shapes)
    return R_NilValue;

  unsigned found[CANDIDATES];
  unsigned k = candidates(h, n, 0, n < rows ? n : rows, found);
  rws_recycled t = { 0 };
  unsigned tables = 0;
  size_t limit = 0;
  bool scaled = false;
  for (unsigned j = 0; j < k && !tables; j++) {
    const source* key = resolve(h, found[j]);
    limit = key->bytes / key->width;

    /* one entry for each column of a matrix */
    if (shape->center && shape->scale && shape->n_extents == 2) {
      size_t step = shape->extents[0];
      t = (rws_recycled) { shape->center, shape->scale, step, reached(step, shape->extents[1], limit), found[j], 0 };
      if (t.entries >= 2 && follows(&t, key, data, limit)) {
        tables = RWS_RECYCLED_SUBTRACT | RWS_RECYCLED_DIVIDE;
        scaled = true;
        break;
      }
    }

    for (unsigned s = 0; s < shapes && !tables; s++) {
      t = (rws_recycled) { NULL, NULL, tried[s].step, reached(tried[s].step, tried[s].entries, limit), found[j], 0 };
      if (t.entries < 2)
        continue;

      if (recycles(&t, RWS_RECYCLED_SUBTRACT, key, data, limit))
        tables = RWS_RECYCLED_SUBTRACT;
      else if (recycles(&t, RWS_RECYCLED_DIVIDE, key, data, limit))
        tables = RWS_RECYCLED_DIVIDE;
    }
  }
  if (!tables)
    return R_NilValue;

  size_t count = scaled ? 2 * t.entries : t.entries;
  SEXP space = PROTECT(Rf_allocVector(REALSXP, (R_xlen_t) count));
  double* entries = REAL(space);
  if (scaled) {
    memcpy(entries, shape->center, t.entries * 8);
    memcpy(entries + t.entries, shape->scale, t.entries * 8);
    t.subtract = entries;
    t.divide = entries + t.entries;
  } else {
    recover(&t, tables, resolve(h, t.key), data, limit, entries);
    if (tables == RWS_RECYCLED_SUBTRACT)
      t.subtract = entries;
    else
      t.divide = entries;
  }

  t.cost = pays(w, data, n, limit, &t, entries, count);
  UNPROTECT(1);
  if (!t.cost)
    return R_NilValue;

  w->prediction.recycled = t;
  return space;
}

/* Write the length of an array of 'n' doubles, which its blocks follow.
   With tables that rws_find_recycled() returned for it, that is the
   marker, which tables they are, their step and number of entries, the
   length, and the entries.

   A block without a filter that is short ends the run of text that a
   later string may take a prefix from. So the length comes ahead of the
   entries, where it is buffered with the marker, and entries too few to
   filter are buffered with it. */
void rws_write_recycled(rws_writer* w, SEXP tables, size_t n)
{
  if (tables == R_NilValue) {
    rws_put_varint(w, n);
    return;
  }

  /* a reader has to know the marker whether or not a block uses the tables */
  const rws_recycled* t = &w->prediction.recycled;
  rws_add_feature(&w->versions, RWS_VERSION_DERIVED);
  rws_add_feature(&w->versions, RWS_VERSION_RECYCLED);
  rws_put_varint(w, RWS_RECYCLED_MARKER);
  rws_put_u8(w, (uint8_t) ((t->subtract ? RWS_RECYCLED_SUBTRACT : 0) | (t->divide ? RWS_RECYCLED_DIVIDE : 0)));
  rws_put_varint(w, t->step);
  rws_put_varint(w, t->entries);
  rws_put_varint(w, n);

  size_t bytes = (size_t) XLENGTH(tables) * 8;
  if (bytes < RWS_FILTER_MIN_SIZE) {
    rws_put_bytes(w, REAL(tables), bytes);
    return;
  }

  /* Tables are no vector of the stream, and enter no history. */
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  rws_prediction saved = rws_suspend_prediction(w);
  rws_matrix_blocks(w, (const uint8_t*) REAL(tables), bytes, 8);
  w->prediction = saved;
}

size_t rws_encode_recycled(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest)
{
  const rws_recycled* t = &w->prediction.recycled;
  size_t start = w->prediction.start;
  size_t count = n / width;
  if (!t->key || width != 8 || !covers(resolve(w->histories.derived, t->key), start, count))
    return 0;

  plan p;
  p.method = RECYCLED;
  p.key = (uint8_t) t->key;
  p.parameter = 1;
  p.start = (uint32_t) start;
  p.second = NULL;
  p.tables = t;
  return encode(w, &p, data, n, width, dest);
}

/*
 * Logarithms
 * ----------
 * A model of prices keeps log(price), and returns are the differences of
 * the logarithms of one row and the last. Neither compresses, and both
 * follow from the prices. diff() leaves out the first rows of each column,
 * and so does a caller who drops the row of NA that xts puts there. The key
 * is then longer than the vector by as many rows for each column, which
 * says what the lag was.
 */

/* Elements of a vector that could be logarithms: finite, and not zero, as
   an unchanged price or a count of one would leave whatever the key. */
typedef struct logarithms {
  size_t at[SAMPLE];
  double y[SAMPLE];
  unsigned count RWS_AT_MOST(SAMPLE);
} logarithms;

/* Logarithms are hardly ever whole numbers or short decimals, which nearly
   all the columns of a wide table are. Those are turned away here, before
   any key is looked at. */
RWS_TAKES(data, n) RWS_REQUIRES(n > 0)
static bool sample_logarithms(logarithms* s, const double* data, size_t n)
{
  unsigned decimals = 0;
  s->count = 0;
  for (unsigned k = 0; k < 2 * SAMPLE && s->count < SAMPLE; k++) {
    size_t i = scatter(k, n);
    double y = data[i];
    if (!isfinite(y) || y == 0 || !(fabs(y) < 1e6))
      continue;

    volatile double scaled = y * 1e6;
    volatile double back = (double) (int64_t) (scaled + (y < 0 ? -0.5 : 0.5)) / 1e6;
    decimals += back == y;
    if (decimals > SAMPLE / 4)
      return false;
    s->at[s->count] = i;
    s->y[s->count++] = y;
  }
  return s->count >= SAMPLE / 2;
}

/* Keep the plan if it gives nearly all of the sample that its key covers,
   and more of it to the bit than the one kept before, or some of it if
   there is none: a key that nothing varies with is within the tolerance of
   every small difference. A finite target without a prediction is a miss: a
   logarithm that is finite has an argument. The two logarithms of a
   difference can leave more rounding than a small one has digits. Most keys
   are unrelated, and miss at once. */
static void try_logarithms(rws_writer* w, plan* p, const source* key, const logarithms* s, unsigned* most)
{
  unsigned used = 0, missed = 0, exact = 0;
  for (unsigned k = 0; k < s->count; k++) {
    if (later_row(p, s->at[k]) >= key->bytes / key->width)
      continue;

    double y, slack = p->method == LOGARITHM ? 4 * DBL_EPSILON * fabs(s->y[k]) : 1e-13;
    p->start = (uint32_t) s->at[k];
    predict(p, key, 0, 1, &y);
    used++;
    exact += y == s->y[k];
    if (!(fabs(y - s->y[k]) <= slack) && ++missed > 2 + used / 16)
      return;
  }
  if (used < SAMPLE / 2 || exact <= *most)
    return;

  *most = exact;
  bool plain = p->method == LOGARITHM;
  w->prediction.logarithms = (rws_log_plan) { p->key, plain ? p->parameter : 0, plain ? 0 : p->parameter, p->rows };
}

/* Look for an earlier vector that this one has the logarithms of, newest
   first, for its blocks to try. */
void rws_find_logarithms(rws_writer* w, const double* data, size_t n, size_t columns)
{
  const rws_derived* h = w->histories.derived;
  logarithms s;
  if (!h || !w->prediction.derived_rows || n < RWS_KEY_MIN_ROWS || n > UINT32_MAX ||
      !sample_logarithms(&s, data, n) || !rws_logarithms_exact())
    return;

  plan p;
  unsigned j = 0, m = 0;
  while (j < h->count || m < h->mapped_kept) {
    /* by age, as candidates() goes through the two */
    bool own = m == h->mapped_kept || (j < h->count && h->keys[j].age > h->mapped[m].age);
    const source* key = own ? &h->keys[j++] : &h->mapped[m++];
    if (key->rows < n)
      continue;

    unsigned most = 0;
    p.key = (uint8_t) (own ? key_number(j - 1) : RWS_MAPPED_FIRST + m - 1);
    p.rows = 0;
    if (key->rows == n) {
      p.method = LOGARITHM;
      for (unsigned f = RWS_LOG_NATURAL; f <= RWS_LOG_10; f++) {
        p.parameter = (uint16_t) f;
        try_logarithms(w, &p, key, &s, &most);
      }
      p.method = LOG_DIFFERENCE;
      p.parameter = 1;
      try_logarithms(w, &p, key, &s, &most);
    } else if ((key->rows - n) % columns == 0 && (key->rows - n) / columns <= UINT16_MAX) {
      p.method = LOG_DIFFERENCE;
      p.parameter = (uint16_t) ((key->rows - n) / columns);
      p.rows = (uint32_t) (n / columns);
      try_logarithms(w, &p, key, &s, &most);
    }
    if (most)
      return;
  }
}

size_t rws_encode_logarithms(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest)
{
  const rws_log_plan* l = &w->prediction.logarithms;
  size_t start = w->prediction.start, count = n / width;
  if (width != 8 || !count)
    return 0;

  plan p = {
    .method = l->function ? LOGARITHM : LOG_DIFFERENCE,
    .key = (uint8_t) l->key,
    .parameter = l->function ? (uint16_t) l->function : l->lag,
    .start = (uint32_t) start,
    .rows = l->rows
  };
  const source* key = resolve(w->histories.derived, l->key);
  if (later_row(&p, (uint64_t) start + count - 1) >= key->bytes / key->width)
    return 0;
  return encode(w, &p, data, n, width, dest);
}

/* What follows RWS_RECYCLED_MARKER. Returns the vector that holds the
   tables, for the caller to protect until the vector they are for is
   read, and gives what the stream has for that vector's length. */
SEXP rws_read_recycled(rws_reader* r, uint64_t* length)
{
  uint8_t tables = rws_get_u8(r);
  uint64_t step = rws_get_varint(r);
  uint64_t entries = rws_get_varint(r);
  unsigned count = (tables & RWS_RECYCLED_SUBTRACT ? 1 : 0) + (tables & RWS_RECYCLED_DIVIDE ? 1 : 0);
  if (!count || (tables & ~(RWS_RECYCLED_SUBTRACT | RWS_RECYCLED_DIVIDE)) || !step || (size_t) step != step ||
      entries < 2 || entries > r->input_size / 8 / count || entries > (uint64_t) R_XLEN_T_MAX / count)
    rws_corrupt("invalid recycled table");

  /* a length, where a marker would leave the tables unused (#556) */
  *length = rws_get_varint(r);
  if (*length > r->input_size / 8)
    rws_corrupt("invalid recycled table");
  SEXP space = PROTECT(Rf_allocVector(REALSXP, (R_xlen_t) (entries * count)));
  double* values = REAL(space);
  rws_get_bytes(r, values, (size_t) (entries * count) * 8);

  RWS_BOUND(!(tables & RWS_RECYCLED_SUBTRACT) || !(tables & RWS_RECYCLED_DIVIDE) || count == 2);
  rws_recycled* t = &r->recycled;
  *t = (rws_recycled) { NULL, NULL, (size_t) step, (size_t) entries, 0, 0 };
  if (tables & RWS_RECYCLED_SUBTRACT) {
    t->subtract = values;
    values += entries;
    RWS_GHOST(if (tables & RWS_RECYCLED_DIVIDE) { RWS_BOUND(RWS_ROOM(values) >= entries * sizeof(double)); })
  }
  if (tables & RWS_RECYCLED_DIVIDE)
    t->divide = values;

  UNPROTECT(1);
  return space;
}

void rws_decode_derived(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  if (bytes <= HEADER)
    rws_corrupt("short derived column header");
  RWS_BOUND(r->work_room > HEADER);
  plan p;
  p.method = r->work[0] & RWS_DERIVED_METHOD;
  unsigned fill = r->work[0] >> FILL_SHIFT;
  p.key = r->work[1];
  memcpy(&p.parameter, r->work + 2, 2);
  memcpy(&p.start, r->work + 4, 4);
  if (p.method > LOG_DIFFERENCE || !p.parameter || fill > FILL_QUIET ||
      (fill && p.method == CHANGES) || (fill == FILL_QUIET && width != 8) ||
      (p.method == AFFINE && p.parameter > RWS_DERIVED_SEGMENTS) ||
      ((p.method == QUOTIENT || p.method == REMAINDER) && p.parameter < 2) ||
      (p.method == RECYCLED && (p.parameter != 1 || width != 8 || !r->recycled.entries)) ||
      (p.method == LOGARITHM && p.parameter > RWS_LOG_10) ||
      ((p.method == RATIO || p.method >= LOGARITHM) && width != 8))
    rws_corrupt("invalid derived column transform");
  p.rows = 0;
  if (p.method == LOG_DIFFERENCE) {
    if (bytes <= HEADER + 4)
      rws_corrupt("short derived column header");
    RWS_BOUND(r->work_room > HEADER + 4);
    memcpy(&p.rows, r->work + HEADER, 4);
  }
  size_t count = n / width;
  const rws_derived* h = r->histories.derived;
  const source* key = h ? resolve(h, p.key) : NULL;
  bool pair = paired(p.method);
  p.second = h && pair ? resolve(h, p.parameter) : NULL;
  if (!key || (pair && !p.second))
    rws_corrupt("invalid derived column key");
  if (p.method == LOG_DIFFERENCE) {
    if (later_row(&p, (uint64_t) p.start + count - 1) >= key->bytes / key->width)
      rws_corrupt("invalid derived column offset");
  } else if (!covers(key, p.start, count) || (p.second && !covers(p.second, p.start, count)))
    rws_corrupt("invalid derived column offset");
  if (p.method == CHANGES) {
    if (key->width != width)
      rws_corrupt("invalid change key width");
    RWS_TRUSTED_BOUND(n == count * width, "the block header required a whole number of elements");
    RWS_TRUSTED_BOUND(
      (uint64_t) p.start + count <= key->bytes / width,
      "covers() checked this range of the key and the widths agree"
    );
    const uint8_t* base = key->data + (size_t) p.start * width;
    rws_decode_exceptions(r, bytes, n, width, dest, base);
    return;
  }
  size_t header = header_size(&p);
  if (header >= bytes)
    rws_corrupt("short derived column header");
  if (p.method >= LOGARITHM)
    RWS_NEED_EXACT(r, rws_logarithms_exact());
  else if (p.method != QUOTIENT && p.method != REMAINDER)
    RWS_NEED_EXACT(r, exact_arithmetic());
  if (p.method == AFFINE) {
    RWS_BOUND(header == HEADER + (size_t) SEGMENT_SIZE * p.parameter);
    uint32_t previous = 0;
    for (unsigned j = 0; j < p.parameter; j++) {
      const uint8_t* at = r->work + HEADER + j * SEGMENT_SIZE;
      segment* s = &p.pieces[j];
      memcpy(&s->end, at, 4);
      memcpy(&s->slope, at + 4, 8);
      memcpy(&s->offset, at + 12, 8);
      if (s->end <= previous || s->end > count || !isfinite(s->slope) || !s->slope || !isfinite(s->offset))
        rws_corrupt("invalid derived column segment");
      previous = s->end;
    }
    if (previous != count)
      rws_corrupt("incomplete derived column segments");
  }
  if (!rws_zstd_decompress(r->decoder, r->work + header, bytes - header, r->codes, n))
    rws_corrupt("invalid derived column frame");
  rws_unshuffle((const uint8_t*) r->codes, r->work, n, width);
  p.tables = &r->recycled;
  RWS_TRUSTED_BOUND(
    p.start <= key->bytes / key->width && count <= key->bytes / key->width - p.start,
    "checked above, and neither the segments nor the decoder write the key or the start"
  );
  apply(&p, key, r->work, dest, count, width, fill, true);
}
