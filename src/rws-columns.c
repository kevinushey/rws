/*
 * Optional column transforms. All keys come from literal payloads in
 * original row order, and predict the elements of a block one by one.
 */

#include <stdlib.h>

#include "rws-internal.h"

#define SAMPLE 512

/* An integer key can be the elements of the vector it was written from
   or read into. One of doubles is converted once a block is coded with it
   or reads it, or the vector could change: until then a writer converts
   the few elements that it samples. The keys of dictionary indices, and
   of what a writer has only for the moment, are copies from the start. */
typedef struct column {
  const int32_t* data; /* NULL while the key is still to be converted from 'lent' */
  int32_t* copy;       /* owned: reused by the key that pushes this one out, or NULL */
  void* shared;        /* from rws_copy_lent(), in place of 'copy', or NULL */
  const void* lent;    /* the vector's elements, or NULL once nothing reads them */
  size_t made;         /* the first rows that 'copy' has while 'lent' is set */
  size_t rows;
  size_t length;       /* the elements of the vector, also where 'rows' is still zero */
  size_t kept;         /* the first rows that blocks can name: see RWS_COLUMN_EXTRA_BYTES */
  unsigned lender;     /* reader only: as in rws_source */
  bool integer;
} column;

struct rws_columns {
  column keys[RWS_COLUMN_KEYS];
};

static rws_columns* workspace(rws_columns** cache)
{
  if (*cache == NULL) {
    *cache = calloc(1, sizeof(rws_columns));
    if (*cache == NULL)
      rws_no_memory("rws: cannot allocate column workspace");
  }
  return *cache;
}

/* The rows of the column that the next one cached pushes out, or NULL
   while none is cached. */
size_t* rws_oldest_column_rows(rws_columns* columns)
{
  return columns != NULL ? &columns->keys[RWS_COLUMN_KEYS - 1].rows : NULL;
}

void rws_free_columns(rws_columns* columns)
{
  if (columns == NULL)
    return;
  for (unsigned j = 0; j < RWS_COLUMN_KEYS; j++) {
    free(columns->keys[j].copy);
    rws_drop_copy(columns->keys[j].shared);
  }
  free(columns);
}

/* A key that no longer keeps all its rows gives back the numbers it has
   for the rest. One that shared its vector's copy has all of the vector
   there, so it takes a copy of its own. */
static void shorten(rws_histories* histories, column* key)
{
  key->kept = RWS_KEY_ROWS;
  if (key->lent != NULL || key->data == NULL)
    return;

  if (key->shared != NULL) {
    int32_t* copy = malloc(RWS_KEY_ROWS * sizeof(int32_t));
    if (copy == NULL)
      rws_no_memory("rws: cannot allocate column keys");
    memcpy(copy, key->shared, RWS_KEY_ROWS * sizeof(int32_t));
    rws_drop_copy(key->shared);
    key->shared = NULL;
    free(key->copy);
    key->copy = copy;
    histories->copied += RWS_KEY_ROWS * sizeof(int32_t);
  } else {
    int32_t* copy = realloc(key->copy, RWS_KEY_ROWS * sizeof(int32_t));
    if (copy != NULL)
      key->copy = copy;
  }
  key->data = key->copy;
}

/* A block's header has the row it starts at in 32 bits. */
typedef char rws_column_rows_fit[RWS_KEY_ROWS + RWS_COLUMN_EXTRA_BYTES / sizeof(int32_t) <= UINT32_MAX ? 1 : -1];

/* How many of its rows each key keeps, newest first: see
   RWS_COLUMN_EXTRA_BYTES. */
static void limit_keys(rws_histories* histories, column* keys)
{
  size_t left = RWS_COLUMN_EXTRA_BYTES / sizeof(int32_t);
  bool whole = true;
  for (unsigned j = 0; j < RWS_COLUMN_KEYS; j++) {
    column* key = &keys[j];
    size_t extra = key->length > RWS_KEY_ROWS ? key->length - RWS_KEY_ROWS : 0;
    whole = whole && extra <= left;
    if (whole)
      left -= extra;
    else if (key->kept > RWS_KEY_ROWS)
      shorten(histories, key);
  }
}

/* The newest key, of a vector of 'length' elements, which has no rows
   yet. */
static column* push_key(rws_histories* histories, size_t length, unsigned width)
{
  column* keys = workspace(&histories->columns)->keys;
  column* oldest = &keys[RWS_COLUMN_KEYS - 1];
  rws_release_lender(histories, &oldest->lender);
  rws_drop_copy(oldest->shared);
  int32_t* copy = oldest->copy;
  memmove(keys + 1, keys, (RWS_COLUMN_KEYS - 1) * sizeof(column));
  keys[0] = (column) { .copy = copy, .integer = width == 4, .length = length, .kept = length };
  limit_keys(histories, keys);
  return keys;
}

static void count_key_rows(rws_histories* histories, size_t rows)
{
  if (histories->stats)
    histories->stats->values[RWS_STAT_column_key_rows] += rows;
}

static void reserve_key(rws_histories* histories, column* key, size_t limit)
{
  int32_t* values = realloc(key->copy, limit * sizeof(int32_t));
  if (values == NULL)
    rws_no_memory("rws: cannot allocate column keys");
  key->copy = values;
  count_key_rows(histories, limit - key->made);
}

/* A separate cache from rws-predict.c preserves that format's 16-bit
   hashes. Here doubles contribute a signed fixed-point approximation.
   Scaling by a power of two and truncating is reproducible. Even a poor
   approximation only affects the size of the residuals. */
static inline int32_t fixed_point(const void* data, size_t i)
{
  const double bound = -(double) INT32_MIN / RWS_COLUMN_SCALE;
  double x;
  memcpy(&x, (const uint8_t*) data + i * 8, 8);
  return x >= -bound && x < bound ? (int32_t) (x * RWS_COLUMN_SCALE) : 0;
}

/* One number of a key, which can still be the doubles of a vector. */
static inline int32_t key_value(const column* key, size_t i)
{
  return key->data != NULL ? key->data[i] : fixed_point(key->lent, i);
}

static void convert(int32_t* out, const void* data, size_t count, bool integer)
{
  if (integer) {
    memcpy(out, data, count * 4);
    return;
  }

  for (size_t i = 0; i < count; i++)
    out[i] = fixed_point(data, i);
}

/* Whether a key can be the copy of its vector that other histories keep:
   see rws_copy_lent(). Only one that is all of an integer vector is. The
   start of a longer vector would keep all of the copy, which can be many
   times the key, for as long as the key lasts, and the other histories
   let go of such a vector sooner than this one does: tools/columns.md has
   what that cost when it was tried. */
static bool shares_copy(const rws_histories* histories, const column* key)
{
  return histories->sharing && key->integer && key->kept == key->rows;
}

/* Give a key numbers that no vector holds for the rows before 'end', and
   let go of its vector once it has them for all the rows it keeps. A block
   within the first RWS_KEY_ROWS rows converts no more than those: a file
   that names no row past them takes the memory it did when no key kept
   more. */
static void own(rws_histories* histories, column* key, size_t end)
{
  if (key->lent == NULL)
    return;

  size_t limit = key->kept;
  if (shares_copy(histories, key)) {
    key->shared = rws_copy_lent(histories, key->lent, limit * sizeof(int32_t));
    key->data = key->shared;
    count_key_rows(histories, limit);
  } else {
    if (end <= RWS_KEY_ROWS && limit > RWS_KEY_ROWS)
      limit = RWS_KEY_ROWS;
    if (limit > key->made) {
      size_t width = key->integer ? 4 : 8;
      reserve_key(histories, key, limit);
      convert(key->copy + key->made, (const uint8_t*) key->lent + key->made * width, limit - key->made, key->integer);
      histories->copied += (limit - key->made) * sizeof(int32_t);
      key->made = limit;
    }
    if (key->made < key->kept)
      return;
    key->data = key->copy;
  }

  key->lent = NULL;
  rws_release_lender(histories, &key->lender);
}

/* The numbers of a key from row 'start', which own() has made as far as
   the block that reads them goes. */
static inline const int32_t* numbers_at(const column* key, size_t start)
{
  return (key->data != NULL ? key->data : key->copy) + start;
}

/* The next key, from a whole vector: one that a reader has made and
   holds, or one that 'stays' as it is until a writer's next callback. */
static void lend_column(
  rws_histories* histories,
  const void* data,
  size_t rows,
  unsigned width,
  bool stays,
  SEXP vector
) {
  column* key = push_key(histories, rows, width);
  key->lent = data;
  key->rows = rows;
  if (key->integer)
    key->data = data;

  if (!histories->lenders && !stays) {
    own(histories, key, key->kept);
    return;
  }

  free(key->copy);
  key->copy = NULL;
  if (histories->lenders)
    rws_hold_lender(histories, &key->lender, vector);
}

/* 'vector' is what a reader has all of 'data' in, and NULL for a writer
   and for the indices of a dictionary. 'stays' says that a writer's 'data'
   is as it is until its next callback, as what rws_remember_literal()
   borrows is: the key is then those elements until
   rws_snapshot_columns(). */
void rws_cache_column(
  rws_histories* histories,
  const void* data,
  size_t rows,
  size_t start,
  size_t count,
  unsigned width,
  bool stays,
  SEXP vector
) {
  if (rows < RWS_KEY_MIN_ROWS)
    return;
  stays = stays && histories->borrow;
  if (vector != NULL || stays) {
    lend_column(histories, data, rows, width, stays, vector);
    return;
  }

  column* key = start == 0 ? push_key(histories, rows, width) : histories->columns->keys;
  size_t limit = key->kept;
  if (start >= limit)
    return;
  if (start == 0) {
    reserve_key(histories, key, limit);
    key->data = key->copy;
  }

  if (count > limit - start)
    count = limit - start;
  convert(key->copy + start, data, count, key->integer);
  /* A dictionary arrives in pieces. Never predict from a partial key. */
  if (start + count == limit)
    key->rows = rows;
}

/* Before other code can change the vectors that keys are still in, or
   drop them. */
void rws_snapshot_columns(rws_histories* histories)
{
  if (histories->columns == NULL)
    return;

  for (unsigned j = 0; j < RWS_COLUMN_KEYS; j++)
    own(histories, &histories->columns->keys[j], histories->columns->keys[j].kept);
}

/* For the reader's tests of which vectors it holds. */
unsigned rws_column_lender(const rws_columns* columns, unsigned j, const void** data)
{
  if (columns == NULL)
    return 0;

  *data = columns->keys[j].lent;
  return columns->keys[j].lender;
}

/* A 16-byte header followed by one Zstandard frame. The first four
   bytes are the method, two one-based key positions and decimal exponent.
   The other fields are the row offset, signed coefficient in units of
   1/65536 and count of verbatim doubles. Unused fields are zero. */
enum { LINEAR, RADIX, RADIX_DELTA, RADIX_DIFFERENCE };
#define HEADER 16

typedef struct transform {
  uint8_t method;
  uint8_t first;
  uint8_t second;
  uint8_t exponent;
  uint32_t start;
  int32_t slope;
  uint32_t exceptions;
} transform;

unsigned rws_column_stat(unsigned method)
{
  if (method >= RWS_DERIVED_FIRST)
    return RWS_STAT_derived;
  return method == LINEAR ? RWS_STAT_linear : RWS_STAT_radix;
}

static inline uint32_t zigzag(uint32_t value)
{
  return (value << 1) ^ (0u - (value >> 31));
}

static inline uint32_t predict(int32_t key, int32_t slope)
{
  return (uint32_t) (((int64_t) key * slope) / RWS_SLOPE_SCALE);
}

/* Preserve integer NA and treat it as zero in a difference. */
static inline bool clock_code(int32_t x)
{
  return x == INT32_MIN || (x >= 0 && x % 100 < 60);
}

/* Whether the values can be clock times, some of them past the first
   hours. Small counts, codes and flags are all below 100, where a value is
   its own number of minutes, and rws-predict.c tries the differences of two
   such columns. That of one and a column with hours is not tried. */
static bool clock_column(const int32_t* data, size_t count)
{
  bool hours = false;
  for (size_t i = 0; i < count; i++) {
    if (!clock_code(data[i]))
      return false;
    hours |= data[i] >= 100;
  }
  return hours;
}

static inline uint32_t minutes(int32_t x)
{
  return x == INT32_MIN ? 0 : (uint32_t) (x / 100 * 60 + x % 100);
}

/* Work on the decimal integers used by packing. Reserve INT32_MIN for
   a literal exception. Every conversion back must reproduce all bits. */
static int32_t decimal(const uint8_t* bytes, double scale)
{
  double x;
  memcpy(&x, bytes, 8);
  double scaled = x * scale;
  if (!(scaled >= -INT32_MAX && scaled <= INT32_MAX))
    return INT32_MIN;
  int32_t value = (int32_t) (scaled + (scaled < 0 ? -0.5 : 0.5));
  double back = value / scale;
  return memcmp(bytes, &back, 8) == 0 ? value : INT32_MIN;
}

static int choose_scale(const uint8_t* data, size_t count)
{
  double scale = 1;
  for (int exponent = 0; exponent <= (rws_exact_division() ? RWS_MAX_EXPONENT : 0); exponent++) {
    unsigned missed = 0;
    for (size_t i = 0; i < 64; i++)
      if (decimal(data + 8 * (i * count / 64), scale) == INT32_MIN)
        missed++;
    if (missed <= 4)
      return exponent;
    scale *= 10;
  }
  return -1;
}

static double power10(unsigned exponent)
{
  double scale = 1;
  while (exponent--)
    scale *= 10;
  return scale;
}

/* The fits of the sample to each key, best first, and the best slope
   among adjacent pairs. Only the integer slope goes on disk. */
typedef struct linear_fit {
  double score;
  int32_t slope;
  uint8_t id;
} linear_fit;

typedef struct choices {
  unsigned fits;
  linear_fit linear[RWS_COLUMN_KEYS];
  linear_fit local;
} choices;

/* Center the sample before taking products. Subtracting the squares
   of large totals can erase all variation in a key with a large offset.
   Only coefficients that can be stored and used compete on correlation. */
static double fit_linear(const int32_t* x, const int32_t* y, size_t n, bool integer_key, int32_t* slope)
{
  double mx = 0, my = 0;
  size_t used = 0;
  for (size_t i = 0; i < n; i++) {
    /* The double key -2097152 scales to the same bits as integer NA. */
    if ((integer_key && x[i] == INT32_MIN) || y[i] == INT32_MIN)
      continue;
    mx += x[i];
    my += y[i];
    used++;
  }
  if (used < 2)
    return 0;
  mx /= used;
  my /= used;

  double xx = 0, xy = 0, yy = 0;
  for (size_t i = 0; i < n; i++) {
    if ((integer_key && x[i] == INT32_MIN) || y[i] == INT32_MIN)
      continue;
    double u = x[i] - mx;
    double v = y[i] - my;
    xx += u * u;
    xy += u * v;
    yy += v * v;
  }
  if (xx == 0 || yy == 0)
    return 0;
  double scaled = xy / xx * RWS_SLOPE_SCALE;
  if (scaled < INT32_MIN || scaled > INT32_MAX)
    return 0;
  *slope = (int32_t) (scaled + (scaled < 0 ? -0.5 : 0.5));
  return *slope ? xy * xy / (xx * yy) : 0;
}

/* A change of offset between runs can hide a slope within each run.
   Look for a majority among adjacent pairs with distinct keys. Compute
   differences before scaling, in wide enough arithmetic for both signs. */
static linear_fit local_fit(const column* key, size_t start, const int32_t* y, size_t count)
{
  bool integer_key = key->integer;
  int32_t slopes[SAMPLE];
  unsigned used = 0, balance = 0;
  int32_t candidate = 0;
  for (size_t j = 0; j < SAMPLE; j++) {
    size_t i = j * (count - 1) / SAMPLE;
    int32_t x0 = key_value(key, start + i);
    int32_t x1 = key_value(key, start + i + 1);
    if (x0 == x1 || y[i] == INT32_MIN || y[i + 1] == INT32_MIN ||
        (integer_key && (x0 == INT32_MIN || x1 == INT32_MIN)))
      continue;
    double dx = (double) x1 - x0;
    double scaled = ((double) y[i + 1] - y[i]) * RWS_SLOPE_SCALE / dx;
    int32_t slope = 0;
    if (scaled >= INT32_MIN && scaled <= INT32_MAX)
      slope = (int32_t) (scaled + (scaled < 0 ? -0.5 : 0.5));
    slopes[used++] = slope;
    if (!balance)
      candidate = slope;
    if (candidate == slope)
      balance++;
    else
      balance--;
  }
  if (candidate && balance && used >= 8) {
    unsigned votes = 0;
    for (unsigned j = 0; j < used; j++)
      votes += slopes[j] == candidate;
    if (2 * votes > used)
      return (linear_fit) { (double) votes / used, candidate, 0 };
  }
  return (linear_fit) { 0 };
}

static choices choose(rws_writer* w, const uint8_t* ids, unsigned matches, size_t count)
{
  choices choice = { 0 };
  size_t n = count < SAMPLE ? count : SAMPLE;
  int32_t x[SAMPLE], y[SAMPLE];
  const int32_t* values = (const int32_t*) w->workspace.codes;
  for (size_t i = 0; i < n; i++)
    y[i] = values[i * count / n];

  for (unsigned j = 0; j < matches; j++) {
    const column* col = &w->histories.columns->keys[ids[j] - 1];
    linear_fit local = local_fit(col, w->prediction.start, values, count);
    if (local.score > choice.local.score) {
      local.id = ids[j];
      choice.local = local;
    }

    for (size_t i = 0; i < n; i++)
      x[i] = key_value(col, w->prediction.start + i * count / n);
    int32_t slope = 0;
    double score = fit_linear(x, y, n, col->integer, &slope);
    if (score <= 0.1)
      continue;

    /* Keep ties newest first. A reserved code outside the sample
       can disqualify an otherwise good predictor. */
    unsigned at = choice.fits++;
    while (at && choice.linear[at - 1].score < score) {
      choice.linear[at] = choice.linear[at - 1];
      at--;
    }
    choice.linear[at] = (linear_fit) { score, slope, ids[j] };
  }
  return choice;
}

/* Keep the winning bytes separate from the scratch frame and from the
   ordinary block encoding that the caller is comparing against. */
typedef struct trial {
  rws_block_workspace* space;
  rws_columns* columns;
  uint8_t* dest;
  uint8_t* scratch;
  size_t best;
} trial;

static void compress_trial(trial* t, const transform* p, size_t bytes)
{
  if (t->best <= HEADER)
    return;
  size_t room = rws_frame_room(t->best, HEADER);
  size_t size = rws_zstd_compress(t->space->encoder, t->space->wholes, bytes, t->scratch, room);
  if (!size || size + HEADER >= t->best)
    return;
  uint8_t* dest = t->dest;
  dest[0] = p->method;
  dest[1] = p->first;
  dest[2] = p->second;
  dest[3] = p->exponent;
  memcpy(dest + 4, &p->start, 4);
  memcpy(dest + 8, &p->slope, 4);
  memcpy(dest + 12, &p->exceptions, 4);
  memcpy(dest + HEADER, t->scratch, size);
  t->best = size + HEADER;
}

/* A writer's key of doubles is converted once a block is coded with it. */
static void need_key(rws_histories* histories, unsigned id, size_t end)
{
  column* key = &histories->columns->keys[id - 1];
  if (key->data == NULL)
    own(histories, key, end);
}

/* The column indices have already been chosen by the writer. */
static const int32_t* key_at(const rws_columns* cols, unsigned id, size_t start)
{
  return id ? numbers_at(&cols->keys[id - 1], start) : NULL;
}

/* Residuals are modulo 2^32. For doubles, a reserved code consumes the
   next eight bytes from the exception tail in the same compressed frame. */
enum trial_result { TRIAL_REJECTED, TRIAL_COLLISION, TRIAL_ENCODED };

static enum trial_result encode(trial* t, transform p, const uint8_t* data, size_t count, unsigned width)
{
  rws_columns* cols = t->columns;
  const int32_t* a = key_at(cols, p.first, p.start);
  const int32_t* b = key_at(cols, p.second, p.start);
  uint8_t* planes = (uint8_t*) t->space->wholes;
  /* the buffer of the frame is free until there is one */
  uint8_t* codes = t->scratch;

  uint32_t previous = 0;
  for (size_t i = 0; i < count; i++) {
    uint32_t value = t->space->codes[i];
    uint32_t code = UINT32_MAX;
    if (width == 8 && value == (uint32_t) INT32_MIN) {
      if (p.exceptions >= count / 8)
        return TRIAL_REJECTED;
      memcpy(planes + count * 4 + p.exceptions * 8, data + i * 8, 8);
      p.exceptions++;
    } else {
      uint32_t base = 0;
      if (p.method == LINEAR) {
        base = predict(a[i], p.slope);
      } else if (p.method == RADIX_DIFFERENCE) {
        base = minutes(a[i]) - minutes(b[i]);
      } else {
        /* only for a column that clock_column() takes */
        if (value != (uint32_t) INT32_MIN)
          value = minutes((int32_t) value);
        if (p.method != RADIX) {
          base = previous;
          previous = value;
        }
      }
      code = zigzag(value - base);
      if (width == 8 && code == UINT32_MAX)
        return TRIAL_COLLISION;
    }
    memcpy(codes + 4 * i, &code, 4);
  }
  rws_shuffle(codes, planes, count * 4, 4);
  compress_trial(t, &p, count * 4 + p.exceptions * 8);
  return TRIAL_ENCODED;
}

/* Whether the difference of two clock times is often far nearer to a value
   than another row's value is, as rws-predict.c asks of other differences. */
static bool near_difference(const rws_block_workspace* space, const rws_columns* cols, const transform* p, size_t count)
{
  const int32_t* a = key_at(cols, p->first, p->start);
  const int32_t* b = key_at(cols, p->second, p->start);
  unsigned near = 0;
  for (size_t j = 0; j < 128; j++) {
    size_t i = j * count / 128;
    uint32_t x = space->codes[i];
    uint32_t y = space->codes[(i + count / 3) % count];
    if (x == (uint32_t) INT32_MIN || y == (uint32_t) INT32_MIN || x == y)
      continue;
    uint32_t error = x - (minutes(a[i]) - minutes(b[i]));
    uint32_t gap = x - y;
    error = error >> 31 ? 0u - error : error;
    gap = gap >> 31 ? 0u - gap : gap;
    near += error <= gap / 8;
  }
  return near >= 24;
}

/* A trial stops at 'budget' bytes, which are no use to the caller. */
size_t rws_encode_columns(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t budget,
  uint8_t* dest,
  uint8_t* scratch
) {
  size_t count = n / width;
  size_t start = w->prediction.start;
  trial t = { &w->workspace, w->histories.columns, dest, scratch, budget < n ? budget : n };
  transform p = { 0 };

  /* Find usable keys before copying integers or scaling doubles. Only
     the two standalone radix trials can run without a matching key. */
  uint8_t ids[RWS_COLUMN_KEYS];
  unsigned matches = 0;
  if (w->histories.columns) {
    p.start = (uint32_t) start;
    for (unsigned j = 0; j < RWS_COLUMN_KEYS; j++) {
      const column* key = &w->histories.columns->keys[j];
      if (key->rows != w->prediction.column_rows || key->kept < start + count)
        continue;
      uint8_t id = (uint8_t) (j + 1);
      if (w->policy.try_linear)
        ids[matches++] = id;
      if (w->policy.try_radix && !p.first && key->integer && clock_column(key->data + start, count)) {
        if (p.second)
          p.first = id;
        else
          p.second = id;
      }
    }
  }
  if (!matches && !p.first && !(width == 4 && w->policy.try_radix))
    return 0;

  if (width == 4) {
    memcpy(w->workspace.codes, data, n);
    if (w->policy.try_radix && clock_column((const int32_t*) w->workspace.codes, count)) {
      transform direct = { 0 };
      direct.method = RADIX;
      encode(&t, direct, data, count, width);
      direct.method = RADIX_DELTA;
      encode(&t, direct, data, count, width);
    }
  } else {
    int exponent = choose_scale(data, count);
    if (exponent < 0 || (!matches && exponent != 0))
      return 0;
    p.exponent = (uint8_t) exponent;
    double scale = power10(p.exponent);
    for (size_t i = 0; i < count; i++)
      w->workspace.codes[i] = (uint32_t) decimal(data + 8 * i, scale);
  }

  if (p.first && !p.exponent && near_difference(&w->workspace, w->histories.columns, &p, count)) {
    p.method = RADIX_DIFFERENCE;
    encode(&t, p, data, count, width);
  }

  if (matches) {
    choices c = choose(w, ids, matches, count);
    for (unsigned j = 0; j < c.fits; j++) {
      p.method = LINEAR;
      p.first = c.linear[j].id;
      p.second = 0;
      p.slope = c.linear[j].slope;
      need_key(&w->histories, p.first, start + count);
      if (encode(&t, p, data, count, width) != TRIAL_COLLISION)
        break;
    }
    if (c.local.id && (p.method != LINEAR || p.first != c.local.id || p.slope != c.local.slope)) {
      p.method = LINEAR;
      p.first = c.local.id;
      p.second = 0;
      p.slope = c.local.slope;
      need_key(&w->histories, p.first, start + count);
      encode(&t, p, data, count, width);
    }
  }
  return t.best < budget && t.best < n ? t.best : 0;
}

static void validate(rws_reader* r, const rws_columns* cols, const transform* p, size_t count, unsigned width)
{
  if (p->method > RADIX_DIFFERENCE || p->exponent > RWS_MAX_EXPONENT ||
      p->exceptions > count / 8 || (width == 4 && (p->exponent || p->exceptions)) ||
      (p->method == LINEAR) != (p->slope != 0))
    rws_corrupt("invalid column transform");
  if (p->exponent)
    RWS_NEED_EXACT(r, rws_exact_division());

  if (p->method == RADIX || p->method == RADIX_DELTA) {
    if (width != 4 || p->start || p->first || p->second)
      rws_corrupt("invalid mixed-radix block");
    return;
  }
  if (!cols || !p->first || p->first > RWS_COLUMN_KEYS || p->second > RWS_COLUMN_KEYS || p->first == p->second ||
      (p->method == LINEAR && p->second) ||
      (p->method == RADIX_DIFFERENCE && (!p->second || p->exponent)))
    rws_corrupt("invalid column keys");
  const column* a = &cols->keys[p->first - 1];
  const column* b = p->second ? &cols->keys[p->second - 1] : NULL;
  size_t end = (size_t) p->start + count;
  if (a->rows < end || a->kept < end || (b && (a->rows != b->rows || b->kept < end)) ||
      (p->method == RADIX_DIFFERENCE && (!a->integer || !b->integer)))
    rws_corrupt("unavailable column key");
}

typedef struct decoding {
  const uint8_t* codes;
  const uint8_t* exceptions;
  const int32_t* a;
  const int32_t* b;
  size_t count;
  double scale;
  int32_t slope;
  unsigned available;
} decoding;

/* Called only with a literal method, width and divide, so that each call
   compiles to a loop of its own that tests nothing the header decided.
   Without an exponent the division by 1.0 changes no bits and is left
   out. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline unsigned decode_codes(const decoding* d, uint8_t* dest, unsigned method, unsigned width, bool divide)
{
  uint32_t previous = 0;
  unsigned used = 0;
  for (size_t i = 0; i < d->count; i++) {
    uint8_t* out = dest + i * width;
    uint32_t code;
    memcpy(&code, d->codes + i * 4, 4);
    if (width == 8 && code == UINT32_MAX) {
      if (used == d->available)
        rws_corrupt("missing column exception");
      memcpy(out, d->exceptions + used * 8, 8);
      used++;
      continue;
    }
    uint32_t value = (code >> 1) ^ (0u - (code & 1));
    if (method == LINEAR) {
      value += predict(d->a[i], d->slope);
    } else if (method == RADIX_DIFFERENCE) {
      if (!clock_code(d->a[i]) || !clock_code(d->b[i]))
        rws_corrupt("invalid mixed-radix key");
      value += minutes(d->a[i]) - minutes(d->b[i]);
    } else {
      if (method != RADIX) {
        value += previous;
        previous = value;
      }
      if (value != (uint32_t) INT32_MIN) {
        uint64_t full = (uint64_t) (value / 60) * 100 + value % 60;
        if (full > INT32_MAX)
          rws_corrupt("mixed-radix value out of range");
        value = (uint32_t) full;
      }
    }
    if (width == 4) {
      memcpy(out, &value, 4);
    } else {
      int32_t whole;
      memcpy(&whole, &value, 4);
      double x = divide ? whole / d->scale : (double) whole;
      memcpy(out, &x, 8);
    }
  }
  return used;
}

/* The same for a reader, once validate() has checked the index. */
static const int32_t* read_key(rws_histories* histories, unsigned id, size_t start, size_t end)
{
  if (id == 0)
    return NULL;

  column* key = &histories->columns->keys[id - 1];
  if (key->data == NULL)
    own(histories, key, end);
  return numbers_at(key, start);
}

void rws_decode_columns(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  if (bytes <= HEADER)
    rws_corrupt("short column header");
  transform p = { r->work[0], r->work[1], r->work[2], r->work[3], 0, 0, 0 };
  memcpy(&p.start, r->work + 4, 4);
  memcpy(&p.slope, r->work + 8, 4);
  memcpy(&p.exceptions, r->work + 12, 4);
  size_t count = n / width;
  validate(r, r->histories.columns, &p, count, width);

  size_t length = count * 4 + p.exceptions * 8;
  if (!rws_zstd_decompress(r->decoder, r->work + HEADER, bytes - HEADER, r->codes, length))
    rws_corrupt("invalid column frame");
  rws_unshuffle((const uint8_t*) r->codes, r->work, count * 4, 4);

  /* validate() leaves only these combinations: no exponent on four-byte
     blocks or mixed-radix differences, and four-byte blocks only for the
     other mixed-radix methods. */
  decoding d = {
    r->work,
    (const uint8_t*) r->codes + count * 4,
    read_key(&r->histories, p.first, p.start, (size_t) p.start + count),
    read_key(&r->histories, p.second, p.start, (size_t) p.start + count),
    count,
    power10(p.exponent),
    p.slope,
    p.exceptions
  };
  unsigned used = 0;
  if (width == 4) {
    switch (p.method) {
    case LINEAR:
      used = decode_codes(&d, dest, LINEAR, 4, false);
      break;
    case RADIX:
      used = decode_codes(&d, dest, RADIX, 4, false);
      break;
    case RADIX_DELTA:
      used = decode_codes(&d, dest, RADIX_DELTA, 4, false);
      break;
    default:
      used = decode_codes(&d, dest, RADIX_DIFFERENCE, 4, false);
    }
  } else if (p.exponent) {
    used = decode_codes(&d, dest, LINEAR, 8, true);
  } else if (p.method == LINEAR) {
    used = decode_codes(&d, dest, LINEAR, 8, false);
  } else {
    used = decode_codes(&d, dest, RADIX_DIFFERENCE, 8, false);
  }
  if (used != p.exceptions)
    rws_corrupt("unused column exception");
}
