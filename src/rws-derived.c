/*
 * Full-precision prediction from earlier numeric payloads. A writer's keys
 * point into the vectors written until a callback, and are copies from
 * then on. A reader's point into the vectors read until it gives one to
 * other code, and are copies from then on: see rws_histories. This
 * history is independent of the fixed-point keys in rws-columns.c, whose
 * precision, slot numbering and row limit are part of the earlier format.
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
    free(cache->keys[j].copy);
  for (unsigned j = 0; j < cache->mapped_kept; j++)
    free(cache->mapped[j].copy);
  free(cache->map.index);
  free(cache);
}

/* A reader's key keeps the vector it points into alive. Each history has
   no more keys than its array holds, and the list a place for each. */
static void hold(rws_histories* histories, source* key, SEXP vector)
{
  SEXP lenders = histories->lenders;
  R_xlen_t slot = 0;
  while (slot < XLENGTH(lenders) && VECTOR_ELT(lenders, slot) != R_NilValue)
    slot++;
  if (slot == XLENGTH(lenders))
    Rf_error("rws: internal error: more borrowed keys than a reader holds vectors for");

  SET_VECTOR_ELT(lenders, slot, vector);
  key->lender = (unsigned) slot + 1;
}

/* The reference goes with the place: R counts the references to a
   vector, and one left behind would have the vector copied when it is
   first changed. */
static void let_go(rws_histories* histories, source* key)
{
  if (!key->lender)
    return;

  SET_VECTOR_ELT(histories->lenders, key->lender - 1, R_NilValue);
  key->lender = 0;
}

static void own(rws_histories* histories, source* key)
{
  if (key->copy)
    return;

  key->copy = malloc(key->bytes);
  if (!key->copy)
    Rf_error("rws: cannot allocate derived column key");

  memcpy(key->copy, key->data, key->bytes);
  key->data = key->copy;
  histories->copied += key->bytes;
  let_go(histories, key);
}

/* Put a key in front of the others, once its caller has made room. */
static void push(
  rws_histories* histories,
  source* keys,
  unsigned* kept,
  size_t* used,
  const void* data,
  size_t rows,
  size_t bytes,
  unsigned width,
  SEXP vector
) {
  rws_derived* h = histories->derived;
  memmove(keys + 1, keys, *kept * sizeof(source));
  keys[0] = (source) { .data = data, .rows = rows, .bytes = bytes, .width = width, .age = h->stored++ };
  (*kept)++;
  *used += bytes;
  if (histories->lenders)
    hold(histories, &keys[0], vector);
  else if (!histories->borrow)
    own(histories, &keys[0]);
}

void rws_snapshot_derived(rws_histories* histories)
{
  rws_derived* h = histories->derived;
  if (!h)
    return;

  for (unsigned j = 0; j < h->kept; j++)
    own(histories, &h->keys[j]);
  for (unsigned j = 0; j < h->mapped_kept; j++)
    own(histories, &h->mapped[j]);
}

static size_t key_bytes(size_t rows, unsigned width)
{
  return rows > RWS_DERIVED_BUDGET / width ? RWS_DERIVED_BUDGET : rows * width;
}

static bool full(const rws_histories* histories, const rws_derived* h, unsigned kept, size_t used, size_t bytes)
{
  size_t budget = histories->row_maps ? RWS_ROW_BUDGET : RWS_DERIVED_BUDGET;
  unsigned limit = histories->row_maps ? RWS_ROW_KEYS : RWS_DERIVED_KEYS;
  return kept == limit || used + bytes > budget;
}

/* Whether storing a literal would evict, oldest first, a source of the
   current map. Pins are written only then, so other streams keep their
   bytes. */
bool rws_evicts_planned(const rws_histories* histories, size_t rows, unsigned width)
{
  const rws_derived* h = histories->derived;
  if (!h || h->pin_scope || rows < RWS_KEY_MIN_ROWS || !(histories->derive || histories->row_maps))
    return false;

  size_t bytes = key_bytes(rows, width), used = h->used;
  unsigned kept = h->kept;
  while (full(histories, h, kept, used, bytes)) {
    const source* oldest = &h->keys[--kept];
    if (oldest->planned)
      return true;
    used -= oldest->bytes;
  }
  return false;
}

/* Give a long vector the space that several shorter vectors could use.
   Evict the oldest key without a pin, or the oldest key if every key has
   one, and truncate only a key larger than the entire budget. */
void rws_cache_derived(rws_histories* histories, const void* data, size_t rows, unsigned width, SEXP vector)
{
  rws_derived** cache = &histories->derived;
  if (rows < RWS_KEY_MIN_ROWS)
    return;
  if (!*cache) {
    *cache = calloc(1, sizeof(rws_derived));
    if (!*cache)
      Rf_error("rws: cannot allocate derived column history");
  }
  rws_derived* h = *cache;
  size_t bytes = key_bytes(rows, width);
  while (full(histories, h, h->kept, h->used, bytes)) {
    unsigned j = h->kept - 1;
    while (j > 0 && h->keys[j].pinned)
      j--;
    if (h->keys[j].pinned)
      j = h->kept - 1;
    h->used -= h->keys[j].bytes;
    free(h->keys[j].copy);
    let_go(histories, &h->keys[j]);
    memmove(h->keys + j, h->keys + j + 1, (--h->kept - j) * sizeof(source));
  }

  push(histories, h->keys, &h->kept, &h->used, data, rows, bytes, width, vector);

  /* Even when a table needs a longer history, derived blocks must
     refer only to keys retained by readers of the original format. */
  size_t total = 0;
  h->count = 0;
  while (h->count < h->kept && h->count < RWS_DERIVED_KEYS) {
    total += h->keys[h->count].bytes;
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
  while (h->mapped_kept == RWS_MAPPED_KEYS || h->mapped_used + bytes > RWS_MAPPED_BUDGET) {
    source* oldest = &h->mapped[--h->mapped_kept];
    h->mapped_used -= oldest->bytes;
    free(oldest->copy);
    let_go(histories, oldest);
  }

  push(histories, h->mapped, &h->mapped_kept, &h->mapped_used, data, rows, bytes, width, vector);
}

/* Header: method, one-based key, u16 divisor, segment count or second
   one-based key, u32 row offset. Each affine segment adds an exclusive
   u32 end within the block and two binary64 coefficients. One Zstandard
   frame holds all the byte-shuffled XOR corrections, including special
   values and signed zero. A sum adds the two keys, a difference
   subtracts the second from the first. */
enum { AFFINE = RWS_DERIVED_FIRST, QUOTIENT, REMAINDER, SUM = RWS_SUMS_FIRST, DIFFERENCE };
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
  const source* second; /* sums and differences only */
  segment pieces[RWS_DERIVED_SEGMENTS];
} plan;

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
    return 0;
  volatile double product = x * s->slope;
  double y = product + s->offset;
  return isfinite(y) ? y : 0;
}

/* Follow floor division for negative values. Keys outside the whole
   number range predict zero and the corrections carry the original bits. */
static double split_value(double x, unsigned method, int divisor)
{
  if (!(x >= -INT32_MAX && x <= INT32_MAX) || (int32_t) x != x)
    return 0;
  int32_t value = (int32_t) x;
  int32_t r = value % divisor;
  if (method == QUOTIENT)
    return value / divisor - (r < 0);
  return r < 0 ? r + divisor : r;
}

/* A missing term predicts zero, so that no NaN payload depends on how
   the platform propagates one. */
static double combine(double x, double z, unsigned method)
{
  if (!isfinite(x) || !isfinite(z))
    return 0;
  volatile double y = method == SUM ? x + z : x - z;
  return isfinite(y) ? y : 0;
}

static int32_t whole(double y)
{
  return y >= -INT32_MAX && y <= INT32_MAX ? (int32_t) (y + (y < 0 ? -0.5 : 0.5)) : 0;
}

/* Prediction and restoration use the same operation. Both buffers may
   be unaligned. No floating-point operation touches the target bits. */
static void apply(
  const plan* p,
  const source* key,
  const uint8_t* input,
  uint8_t* output,
  size_t count,
  unsigned width
) {
  const segment* s = p->pieces;
  for (size_t i = 0; i < count; i++) {
    double x = number(key->data, key->width, p->start + i);
    double y;
    if (p->method == AFFINE) {
      if (i == s->end)
        s++;
      y = affine(x, s);
    } else if (p->method >= SUM) {
      y = combine(x, number(p->second->data, p->second->width, p->start + i), p->method);
    } else {
      y = split_value(x, p->method, p->parameter);
    }
    if (width == 4) {
      int32_t prediction = whole(y);
      uint32_t bits;
      memcpy(&bits, input + 4 * i, 4);
      bits ^= (uint32_t) prediction;
      memcpy(output + 4 * i, &bits, 4);
    } else {
      uint64_t bits, prediction;
      memcpy(&bits, input + 8 * i, 8);
      memcpy(&prediction, &y, 8);
      bits ^= prediction;
      memcpy(output + 8 * i, &bits, 8);
    }
  }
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
        if (pairs->y[i] != split_value(pairs->x[i], method, divisors[j]) && ++missed > 2)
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
  return isfinite(y) && fabs(affine(x, s) - y) <= 1e-10 * fabs(y) + DBL_MIN;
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

/* Keys may have been truncated to fit the budget. */
static bool covers(const source* key, size_t start, size_t count)
{
  size_t limit = key->bytes / key->width;
  return start < limit && count <= limit - start;
}

/* A one-based reference: the keys that readers without row maps keep,
   then the columns written through a row map. NULL if there is none. */
static const source* resolve(const rws_derived* h, unsigned key)
{
  if (key == 0)
    return NULL;
  if (key <= RWS_DERIVED_KEYS)
    return key <= h->count ? &h->keys[key - 1] : NULL;

  key -= RWS_DERIVED_KEYS;
  return key <= h->mapped_kept ? &h->mapped[key - 1] : NULL;
}

/* The keys with the target's rows that cover the block, newest first
   across both histories, and at most RWS_DERIVED_KEYS of them. */
static unsigned candidates(const rws_derived* h, size_t rows, size_t start, size_t count, unsigned* found)
{
  unsigned k = 0, j = 0, m = 0;
  while (k < RWS_DERIVED_KEYS) {
    while (j < h->count && (h->keys[j].rows != rows || !covers(&h->keys[j], start, count)))
      j++;
    while (m < h->mapped_kept && (h->mapped[m].rows != rows || !covers(&h->mapped[m], start, count)))
      m++;
    if (j == h->count && m == h->mapped_kept)
      break;

    if (m == h->mapped_kept || (j < h->count && h->keys[j].age > h->mapped[m].age))
      found[k++] = ++j;
    else
      found[k++] = RWS_DERIVED_KEYS + ++m;
  }
  return k;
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

  unsigned found[RWS_DERIVED_KEYS];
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
  return HEADER + (p->method == AFFINE ? SEGMENT_SIZE * p->parameter : 0);
}

static size_t encode(rws_writer* w, const plan* p, const uint8_t* data, size_t n, unsigned width, uint8_t* dest)
{
  const source* key = resolve(w->histories.derived, p->key);
  size_t header = header_size(p);
  apply(p, key, data, (uint8_t*) w->workspace.codes, n / width, width);
  rws_shuffle((uint8_t*) w->workspace.codes, (uint8_t*) w->workspace.wholes, n, width);
  size_t bytes = rws_zstd_compress(w->workspace.encoder, w->workspace.wholes, n, dest + header, n - header);
  if (!bytes)
    return 0;

  dest[0] = p->method;
  dest[1] = p->key;
  memcpy(dest + 2, &p->parameter, 2);
  memcpy(dest + 4, &p->start, 4);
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

size_t rws_encode_derived(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest)
{
  const rws_derived* h = w->histories.derived;
  size_t start = w->prediction.start;
  size_t count = n / width;
  if (!h || start >= RWS_DERIVED_BUDGET / 4 || count < SAMPLE)
    return 0;

  plan p;
  p.start = (uint32_t) start;
  p.second = NULL;
  unsigned found[RWS_DERIVED_KEYS];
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
 * of a double. Totals stored next to their parts are similar. Count, for
 * every pair of keys, the sampled rows that their sum or difference
 * comes close to. candidates() gives at most RWS_DERIVED_KEYS keys, so a
 * sampled row compares at most 360 predictions; tools/columns.md has the
 * time this takes. A true identity holds on every row, and the
 * corrections absorb the rows it misses by rounding. Dummy variables can
 * agree by chance, which the comparison of complete blocks in
 * write_block() catches.
 */
size_t rws_encode_sums(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest)
{
  const rws_derived* h = w->histories.derived;
  size_t start = w->prediction.start;
  size_t count = n / width;
  if (!h || count < SAMPLE || !exact_arithmetic())
    return 0;

  unsigned found[RWS_DERIVED_KEYS];
  unsigned k = candidates(h, w->prediction.derived_rows, start, count, found);
  if (k < 2)
    return 0;
  const source* keys[RWS_DERIVED_KEYS];
  for (unsigned a = 0; a < k; a++)
    keys[a] = resolve(h, found[a]);

  /* The first index is the method less SUM. Sums are symmetric, so
     only pairs with a < b count them. */
  uint8_t votes[2][RWS_DERIVED_KEYS][RWS_DERIVED_KEYS] = { { { 0 } } };
  unsigned used = 0;
  for (unsigned s = 0; s < SAMPLE; s++) {
    size_t i = s * count / SAMPLE;
    double y = number(data, width, i);
    if (!isfinite(y))
      continue;
    used++;
    double x[RWS_DERIVED_KEYS];
    for (unsigned a = 0; a < k; a++)
      x[a] = number(keys[a]->data, keys[a]->width, start + i);
    for (unsigned a = 0; a < k; a++) {
      for (unsigned b = 0; b < k; b++) {
        if (a < b)
          votes[0][a][b] += agrees(combine(x[a], x[b], SUM), y, width);
        if (a != b)
          votes[1][a][b] += agrees(combine(x[a], x[b], DIFFERENCE), y, width);
      }
    }
  }

  /* Ties go to the newest keys and to sums. */
  unsigned best = 0, method = 0, first = 0, second = 0;
  for (unsigned m = 0; m < 2; m++) {
    for (unsigned a = 0; a < k; a++) {
      for (unsigned b = 0; b < k; b++) {
        if (votes[m][a][b] > best) {
          best = votes[m][a][b];
          method = SUM + m;
          first = a;
          second = b;
        }
      }
    }
  }
  if (used < SAMPLE / 2 || best < used - used / 8)
    return 0;

  plan p;
  p.method = (uint8_t) method;
  p.key = (uint8_t) found[first];
  p.parameter = (uint16_t) found[second];
  p.start = (uint32_t) start;
  p.second = keys[second];
  return encode(w, &p, data, n, width, dest);
}

void rws_decode_derived(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  if (bytes <= HEADER)
    rws_corrupt("short derived column header");
  plan p;
  p.method = r->work[0];
  p.key = r->work[1];
  memcpy(&p.parameter, r->work + 2, 2);
  memcpy(&p.start, r->work + 4, 4);
  if (p.method > DIFFERENCE || !p.parameter ||
      (p.method == AFFINE && p.parameter > RWS_DERIVED_SEGMENTS) ||
      ((p.method == QUOTIENT || p.method == REMAINDER) && p.parameter < 2))
    rws_corrupt("invalid derived column transform");
  size_t count = n / width;
  const rws_derived* h = r->histories.derived;
  const source* key = h ? resolve(h, p.key) : NULL;
  p.second = h && p.method >= SUM ? resolve(h, p.parameter) : NULL;
  if (!key || (p.method >= SUM && !p.second))
    rws_corrupt("invalid derived column key");
  if (!covers(key, p.start, count) || (p.second && !covers(p.second, p.start, count)))
    rws_corrupt("invalid derived column offset");
  size_t header = header_size(&p);
  if (header >= bytes)
    rws_corrupt("short derived column header");
  if ((p.method == AFFINE || p.method >= SUM) && !exact_arithmetic())
    Rf_error("rws: derived column cannot be read exactly on this platform");
  if (p.method == AFFINE) {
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
  apply(&p, key, r->work, dest, count, width);
}
