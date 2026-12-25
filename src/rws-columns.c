/*
 * Optional column transforms. All keys come from literal payloads in
 * original row order, and predict the elements of a block one by one.
 */

#include <stdlib.h>

#include "rws-internal.h"

#define SAMPLE 512

typedef struct column {
  int32_t* data;
  size_t rows;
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
  for (unsigned j = 0; j < RWS_COLUMN_KEYS; j++)
    free(columns->keys[j].data);
  free(columns);
}

/* A separate cache from rws-predict.c preserves that format's 16-bit
   hashes. Here doubles contribute a signed fixed-point approximation.
   Scaling by a power of two and truncating is reproducible. Even a poor
   approximation only affects the size of the residuals. */
void rws_cache_column(rws_columns** cache, const void* data, size_t rows, size_t start, size_t count, unsigned width)
{
  if (rows < RWS_KEY_MIN_ROWS || start >= RWS_KEY_ROWS)
    return;
  size_t limit = rows < RWS_KEY_ROWS ? rows : RWS_KEY_ROWS;
  column* keys = workspace(cache)->keys;
  if (start == 0) {
    int32_t* values = realloc(keys[RWS_COLUMN_KEYS - 1].data, limit * sizeof(int32_t));
    if (values == NULL)
      rws_no_memory("rws: cannot allocate column keys");
    memmove(keys + 1, keys, (RWS_COLUMN_KEYS - 1) * sizeof(column));
    keys->data = values;
    keys->integer = width == 4;
    keys->rows = 0;
  }

  if (count > limit - start)
    count = limit - start;
  int32_t* out = keys->data + start;
  if (width == 4) {
    memcpy(out, data, count * 4);
  } else {
    const double bound = -(double) INT32_MIN / RWS_COLUMN_SCALE;
    for (size_t i = 0; i < count; i++) {
      double x;
      memcpy(&x, (const uint8_t*) data + i * 8, 8);
      out[i] = x >= -bound && x < bound ? (int32_t) (x * RWS_COLUMN_SCALE) : 0;
    }
  }
  /* A dictionary arrives in pieces. Never predict from a partial key. */
  if (start + count == limit)
    keys->rows = rows;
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
static linear_fit local_fit(const int32_t* x, const int32_t* y, size_t count, bool integer_key)
{
  int32_t slopes[SAMPLE];
  unsigned used = 0, balance = 0;
  int32_t candidate = 0;
  for (size_t j = 0; j < SAMPLE; j++) {
    size_t i = j * (count - 1) / SAMPLE;
    if (x[i] == x[i + 1] || y[i] == INT32_MIN || y[i + 1] == INT32_MIN ||
        (integer_key && (x[i] == INT32_MIN || x[i + 1] == INT32_MIN)))
      continue;
    double dx = (double) x[i + 1] - x[i];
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
    rws_writer_poll(w);
    const column* col = &w->histories.columns->keys[ids[j] - 1];
    const int32_t* key = col->data + w->prediction.start;
    linear_fit local = local_fit(key, values, count, col->integer);
    if (local.score > choice.local.score) {
      local.id = ids[j];
      choice.local = local;
    }

    for (size_t i = 0; i < n; i++)
      x[i] = key[i * count / n];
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

/* The column indices have already been checked or chosen by the writer. */
static const int32_t* key_at(const rws_columns* cols, unsigned id, size_t start)
{
  return id ? cols->keys[id - 1].data + start : NULL;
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
        if (value != (uint32_t) INT32_MIN) {
          if (value > INT32_MAX || value % 100 >= 60)
            return TRIAL_REJECTED;
          value = minutes((int32_t) value);
        }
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
  if (w->histories.columns && start < RWS_KEY_ROWS && count <= RWS_KEY_ROWS - start) {
    p.start = (uint32_t) start;
    for (unsigned j = 0; j < RWS_COLUMN_KEYS; j++) {
      const column* key = &w->histories.columns->keys[j];
      if (key->rows != w->prediction.column_rows)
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
      if (encode(&t, p, data, count, width) != TRIAL_COLLISION)
        break;
    }
    if (c.local.id && (p.method != LINEAR || p.first != c.local.id || p.slope != c.local.slope)) {
      p.method = LINEAR;
      p.first = c.local.id;
      p.second = 0;
      p.slope = c.local.slope;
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
  if (p->start >= RWS_KEY_ROWS || count > RWS_KEY_ROWS - p->start)
    rws_corrupt("invalid column offset");
  const column* a = &cols->keys[p->first - 1];
  const column* b = p->second ? &cols->keys[p->second - 1] : NULL;
  if (a->rows < p->start + count || (b && a->rows != b->rows) ||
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

void rws_decode_columns(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  if (bytes <= HEADER)
    rws_corrupt("short column header");
  transform p = { r->work[0], r->work[1], r->work[2], r->work[3], 0, 0, 0 };
  memcpy(&p.start, r->work + 4, 4);
  memcpy(&p.slope, r->work + 8, 4);
  memcpy(&p.exceptions, r->work + 12, 4);
  size_t count = n / width;
  rws_columns* cols = r->histories.columns;
  validate(r, cols, &p, count, width);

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
    key_at(cols, p.first, p.start),
    key_at(cols, p.second, p.start),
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
