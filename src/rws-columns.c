/*
 * Optional column transforms. All keys come from literal payloads in
 * original row order. Reordering is local to one block and never changes
 * the order of the objects or the history seen by subsequent blocks.
 */

#include <stdlib.h>

#include "rws-internal.h"

#define SAMPLE 512
#define MAX_ROWS (RWS_BLOCK_SIZE / 4)

typedef struct column {
  int32_t* data;
  size_t rows;
  bool integer;
} column;

struct rws_columns {
  column keys[RWS_COLUMN_KEYS];
  uint32_t order[MAX_ROWS];
  uint32_t temp[MAX_ROWS];
};

static rws_columns* workspace(rws_columns** cache)
{
  if (*cache == NULL) {
    *cache = calloc(1, sizeof(rws_columns));
    if (*cache == NULL)
      Rf_error("rws: cannot allocate column workspace");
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
      Rf_error("rws: cannot allocate column keys");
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
enum { GROUP_RAW, GROUP_DELTA, LINEAR, RADIX, RADIX_DELTA, RADIX_DIFFERENCE };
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
  if (method == RWS_DFOR)
    return RWS_STAT_grouped;
  if (method >= RWS_DERIVED_FIRST)
    return RWS_STAT_derived;
  return method <= GROUP_DELTA ? RWS_STAT_grouped : method == LINEAR ? RWS_STAT_linear : RWS_STAT_radix;
}

/* Stable radix sort with the row number breaking ties. Sorting the
   secondary key first gives the same tuple order on write and read. */
static void sort_key(uint32_t* order, uint32_t* temp, const int32_t* key, size_t n)
{
  /* Count all four digits in one pass. Dictionary ids and packed
     measurements often have two or three constant high bytes. */
  uint32_t counts[4][256] = { 0 };
  for (size_t i = 0; i < n; i++) {
    uint32_t value = (uint32_t) key[order[i]] ^ UINT32_C(0x80000000);
    for (unsigned j = 0; j < 4; j++)
      counts[j][(value >> (8 * j)) & 255]++;
  }
  uint32_t* result = order;
  for (unsigned j = 0; j < 4; j++) {
    uint32_t* offsets = counts[j];
    unsigned shift = j * 8;
    unsigned sign = j == 3 ? 128 : 0;
    if (offsets[(((uint32_t) key[order[0]] >> shift) & 255) ^ sign] == n)
      continue;
    uint32_t sum = 0;
    for (unsigned i = 0; i < 256; i++) {
      uint32_t count = offsets[i];
      offsets[i] = sum;
      sum += count;
    }
    for (size_t i = 0; i < n; i++) {
      unsigned bucket = ((uint32_t) key[order[i]] >> shift) & 255;
      temp[offsets[bucket ^ sign]++] = order[i];
    }
    uint32_t* swap = temp;
    temp = order;
    order = swap;
  }
  if (result != order)
    memcpy(result, order, n * sizeof(*order));
}

static void order_rows(rws_columns* cols, size_t n, const int32_t* first, const int32_t* second)
{
  for (size_t i = 0; i < n; i++)
    cols->order[i] = (uint32_t) i;
  if (second)
    sort_key(cols->order, cols->temp, second, n);
  sort_key(cols->order, cols->temp, first, n);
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

static bool clock_column(const int32_t* data, size_t count)
{
  for (size_t i = 0; i < count; i++)
    if (!clock_code(data[i]))
      return false;
  return true;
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


/* Rank keys by the width of successive differences on a small sample.
   Try the best single key and the best pair on the whole block. Linear
   regression uses the same sample. Only the integer slope goes on disk. */
typedef struct linear_fit {
  double score;
  int32_t slope;
  uint8_t id;
} linear_fit;

typedef struct choices {
  uint8_t single;
  uint8_t first;
  uint8_t second;
  unsigned fits;
  linear_fit linear[RWS_COLUMN_KEYS];
  linear_fit local;
} choices;

static unsigned group_cost(const int32_t* y, const uint32_t* order, size_t n)
{
  unsigned cost = 0;
  for (size_t i = 1; i < n; i++) {
    uint32_t diff = (uint32_t) y[order[i]] - (uint32_t) y[order[i - 1]];
    uint32_t code = zigzag(diff);
    while (code) {
      code >>= 2;
      cost++;
    }
  }
  return cost;
}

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

static choices choose(rws_writer* w, uint8_t* ids, unsigned matches, size_t count, bool numeric)
{
  choices choice = { 0 };
  size_t n = count < SAMPLE ? count : SAMPLE;
  int32_t y[SAMPLE];
  /* The input planes are idle until we have chosen a transform. */
  int32_t (*x)[SAMPLE] = (int32_t (*)[SAMPLE]) w->workspace.wholes;
  const int32_t* values = (const int32_t*) w->workspace.codes;
  unsigned used = 0;
  for (size_t i = 0; i < n; i++)
    y[i] = values[i * count / n];

  /* Compact the matching ids in place as we discard constant samples. */
  for (unsigned j = 0; j < matches; j++) {
    const column* col = &w->histories.columns->keys[ids[j] - 1];
    const int32_t* key = col->data + w->prediction.start;
    if (numeric && w->policy.try_linear) {
      linear_fit local = local_fit(key, values, count, col->integer);
      if (local.score > choice.local.score) {
        local.id = ids[j];
        choice.local = local;
      }
    }
    bool varies = false;
    for (size_t i = 0; i < n; i++) {
      x[used][i] = key[i * count / n];
      if (x[used][i] != key[0])
        varies = true;
    }
    if (varies)
      ids[used++] = ids[j];
  }

  unsigned single = UINT32_MAX;
  unsigned pair = UINT32_MAX;
  for (unsigned a = 0; a < used; a++) {
    rws_writer_poll(w);
    if (numeric && w->policy.try_linear) {
      int32_t slope = 0;
      bool integer_key = w->histories.columns->keys[ids[a] - 1].integer;
      double score = fit_linear(x[a], y, n, integer_key, &slope);
      /* Keep ties newest first. A reserved code outside the sample
         can disqualify an otherwise good predictor. */
      if (score > 0.1) {
        unsigned j = choice.fits++;
        while (j && choice.linear[j - 1].score < score) {
          choice.linear[j] = choice.linear[j - 1];
          j--;
        }
        choice.linear[j] = (linear_fit) { score, slope, ids[a] };
      }
    }
    if (!w->policy.try_group)
      continue;

    uint32_t sorted[SAMPLE];
    uint32_t* order = w->histories.columns->order;
    uint32_t* temp = w->histories.columns->temp;
    for (size_t i = 0; i < n; i++)
      sorted[i] = (uint32_t) i;
    /* Start with the original order. Only a cheaper single key wins. */
    if (a == 0)
      single = group_cost(y, sorted, n);
    sort_key(sorted, temp, x[a], n);
    unsigned cost = group_cost(y, sorted, n);
    if (cost < single) {
      single = cost;
      choice.single = ids[a];
    }
    for (unsigned b = 0; b < used; b++) {
      if (a == b)
        continue;
      memcpy(order, sorted, n * sizeof(*sorted));
      sort_key(order, temp, x[b], n);
      cost = group_cost(y, order, n);
      if (cost < pair) {
        pair = cost;
        choice.first = ids[b];
        choice.second = ids[a];
      }
    }
  }
  /* A pair must improve on both the original order and any single key. */
  if (pair >= single)
    choice.first = choice.second = 0;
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
  size_t size = rws_zstd_compress(t->space->encoder, t->space->wholes, bytes, t->scratch, t->best - HEADER);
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

  if (p.method == GROUP_RAW) {
    order_rows(cols, count, a, b);
    uint8_t* grouped = (uint8_t*) cols->temp;
    rws_gather(grouped, data, cols->order, count, width);
    rws_shuffle(grouped, planes, count * width, width);
    compress_trial(t, &p, count * width);
    return TRIAL_ENCODED;
  }

  uint32_t previous = 0;
  for (size_t j = 0; j < count; j++) {
    size_t i = p.method == GROUP_DELTA ? cols->order[j] : j;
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
        if (p.method != GROUP_DELTA && value != (uint32_t) INT32_MIN) {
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
    for (size_t k = 0; k < 4; k++)
      planes[k * count + j] = (uint8_t) (code >> (8 * k));
  }
  compress_trial(t, &p, count * 4 + p.exceptions * 8);
  return TRIAL_ENCODED;
}

/* The earlier column supplies the mapping. Both sides visit its distinct
   keys in signed order, including NA, so only the minima need storing.
   The header gives the method, key, bit width, NA flag and row offset. */
#define DFOR_HEADER 8

static void encode_dfor(trial* t, const transform* p, size_t count)
{
  const int32_t* key = key_at(t->columns, p->first, p->start);
  const int32_t* values = (const int32_t*) t->space->codes;
  const uint32_t* order = t->columns->order;
  uint32_t* offsets = t->columns->temp;
  size_t bytes = DFOR_HEADER;
  for (size_t begin = 0; begin < count;) {
    if (bytes == DFOR_HEADER + 4 * RWS_DFOR_GROUPS || bytes + 4 >= t->best)
      return;
    size_t end = begin;
    int32_t minimum = INT32_MAX;
    do {
      int32_t value = values[order[end++]];
      if (value != INT32_MIN && value < minimum)
        minimum = value;
    } while (end < count && key[order[end]] == key[order[begin]]);
    memcpy(t->scratch + bytes, &minimum, 4);
    bytes += 4;

    for (; begin < end; begin++) {
      size_t i = order[begin];
      if (values[i] == INT32_MIN) {
        offsets[i] = (uint32_t) INT32_MIN;
        continue;
      }
      int64_t delta = (int64_t) values[i] - minimum;
      if (delta > INT32_MAX)
        return; /* A 32-bit pack cannot beat the input. */
      offsets[i] = (uint32_t) delta;
    }
  }

  /* Every group with a reading contributes a zero. The ordinary integer
     pack therefore has base zero and reserves its top code only for NA. */
  rws_packing plan;
  if (!rws_pack_plan(offsets, count * 4, 4, &plan, NULL))
    return;
  size_t size = bytes + rws_packed_size(count, plan.bits);
  if (size >= t->best)
    return;
  t->dest[0] = RWS_DFOR;
  t->dest[1] = p->first;
  t->dest[2] = (uint8_t) plan.bits;
  t->dest[3] = (uint8_t) plan.n_special;
  memcpy(t->dest + 4, &p->start, 4);
  memcpy(t->dest + DFOR_HEADER, t->scratch + DFOR_HEADER, bytes - DFOR_HEADER);
  rws_pack(offsets, count * 4, 4, &plan, NULL, (uint32_t*) t->space->wholes, t->dest + bytes);
  t->best = size;
}

size_t rws_encode_columns(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  uint8_t* dest,
  uint8_t* scratch
) {
  size_t count = n / width;
  size_t start = w->prediction.start;
  trial t = { &w->workspace, w->histories.columns, dest, scratch, n };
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
      if (w->policy.try_group || w->policy.try_linear)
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

  bool numeric = true;
  if (width == 4) {
    memcpy(w->workspace.codes, data, n);
    if (w->policy.try_radix) {
      transform direct = { 0 };
      direct.method = RADIX;
      if (encode(&t, direct, data, count, width) == TRIAL_ENCODED) {
        direct.method = RADIX_DELTA;
        encode(&t, direct, data, count, width);
      }
    }
  } else {
    int exponent = choose_scale(data, count);
    numeric = exponent >= 0;
    if ((!numeric && !w->policy.try_group) || (!matches && exponent != 0))
      return 0;
    p.exponent = numeric ? (uint8_t) exponent : 0;
    double scale = power10(p.exponent);
    for (size_t i = 0; i < count; i++) {
      if (numeric) {
        w->workspace.codes[i] = (uint32_t) decimal(data + 8 * i, scale);
      } else {
        /* For raw grouping, equal bit patterns should sort together. */
        uint64_t bits;
        memcpy(&bits, data + 8 * i, 8);
        w->workspace.codes[i] = (uint32_t) (bits ^ (bits >> 32));
      }
    }
  }

  if (p.first && numeric && !p.exponent) {
    p.method = RADIX_DIFFERENCE;
    encode(&t, p, data, count, width);
  }

  if (matches) {
    choices c = choose(w, ids, matches, count, numeric);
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
    for (unsigned j = 0; j < 2; j++) {
      p.first = j == 0 ? c.single : c.first;
      p.second = j == 0 ? 0 : c.second;
      if (!p.first)
        continue;
      p.method = GROUP_RAW;
      p.slope = 0;
      transform raw = p;
      raw.exponent = 0;
      encode(&t, raw, data, count, width);
      if (numeric) {
        /* Reuse the stable order from the raw trial. */
        p.method = GROUP_DELTA;
        encode(&t, p, data, count, width);
        if (width == 4 && !p.second && w->policy.try_dfor)
          encode_dfor(&t, &p, count);
      }
    }
  }
  return t.best < n ? t.best : 0;
}

static void validate_keys(const rws_columns* cols, const transform* p, size_t count)
{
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

static void validate(const rws_columns* cols, const transform* p, size_t count, unsigned width)
{
  bool raw = p->method == GROUP_RAW;
  if (p->method > RADIX_DIFFERENCE || p->exponent > RWS_MAX_EXPONENT ||
      p->exceptions > count / 8 || ((width == 4 || raw) && (p->exponent || p->exceptions)) ||
      (p->method == LINEAR) != (p->slope != 0))
    rws_corrupt("invalid column transform");
  if (p->exponent && !rws_exact_division())
    Rf_error("rws: input holds numbers in a form that cannot be read exactly on this platform");

  if (p->method == RADIX || p->method == RADIX_DELTA) {
    if (width != 4 || p->start || p->first || p->second)
      rws_corrupt("invalid mixed-radix block");
    return;
  }
  validate_keys(cols, p, count);
}

static void decode_dfor(rws_reader* r, size_t bytes, size_t count, uint8_t* dest)
{
  if (bytes < DFOR_HEADER || !(r->block_versions & RWS_VERSION_DFOR))
    rws_corrupt("invalid group minima header");
  transform p = { RWS_DFOR, r->work[1], 0, 0, 0, 0, 0 };
  memcpy(&p.start, r->work + 4, 4);
  rws_columns* cols = r->histories.columns;
  validate_keys(cols, &p, count);
  rws_packing plan = { 0 };
  plan.bits = r->work[2];
  plan.n_special = r->work[3];
  size_t packed = rws_packed_size(count, plan.bits);
  if (plan.bits > 31 || plan.n_special > 1 || (plan.n_special && !plan.bits) ||
      bytes < DFOR_HEADER + packed || bytes - packed > DFOR_HEADER + 4 * RWS_DFOR_GROUPS)
    rws_corrupt("invalid group minima packing");

  const int32_t* key = key_at(cols, p.first, p.start);
  order_rows(cols, count, key, NULL);
  memset(r->work + bytes, 0, RWS_PACK_SLACK);
  rws_unpack(r->work + bytes - packed, count * 4, 4, &plan, r->codes, dest);
  size_t at = DFOR_HEADER;
  int32_t minimum = 0;
  for (size_t j = 0; j < count; j++) {
    size_t i = cols->order[j];
    if (!j || key[i] != key[cols->order[j - 1]]) {
      if (at + 4 > bytes - packed)
        rws_corrupt("missing group minimum");
      memcpy(&minimum, r->work + at, 4);
      at += 4;
      if (minimum == INT32_MIN)
        rws_corrupt("invalid group minimum");
    }
    int32_t delta;
    memcpy(&delta, dest + 4 * i, 4);
    if (delta == INT32_MIN)
      continue;
    int64_t value = (int64_t) minimum + delta;
    if (value > INT32_MAX)
      rws_corrupt("group value outside integer range");
    int32_t result = (int32_t) value;
    memcpy(dest + 4 * i, &result, 4);
  }
  if (at != bytes - packed)
    rws_corrupt("unused group minima");
}

typedef struct decoding {
  const uint8_t* codes;
  const uint8_t* exceptions;
  const uint32_t* order;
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
  for (size_t j = 0; j < d->count; j++) {
    size_t i = method == GROUP_DELTA ? d->order[j] : j;
    uint8_t* out = dest + i * width;
    uint32_t code;
    memcpy(&code, d->codes + j * 4, 4);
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
      if (method != GROUP_DELTA && value != (uint32_t) INT32_MIN) {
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
  if (r->work[0] == RWS_DFOR && width == 4) {
    decode_dfor(r, bytes, n / 4, dest);
    return;
  }
  if (bytes <= HEADER)
    rws_corrupt("short column header");
  transform p = { r->work[0], r->work[1], r->work[2], r->work[3], 0, 0, 0 };
  memcpy(&p.start, r->work + 4, 4);
  memcpy(&p.slope, r->work + 8, 4);
  memcpy(&p.exceptions, r->work + 12, 4);
  size_t count = n / width;
  rws_columns* cols = r->histories.columns;
  validate(cols, &p, count, width);

  bool raw = p.method == GROUP_RAW;
  size_t length = raw ? n : count * 4 + p.exceptions * 8;
  if (!rws_zstd_decompress(r->decoder, r->work + HEADER, bytes - HEADER, r->codes, length))
    rws_corrupt("invalid column frame");
  rws_unshuffle((const uint8_t*) r->codes, r->work, raw ? n : count * 4, raw ? width : 4);

  const int32_t* a = key_at(cols, p.first, p.start);
  const int32_t* b = key_at(cols, p.second, p.start);
  bool grouped = raw || p.method == GROUP_DELTA;
  if (grouped)
    order_rows(cols, count, a, b);
  if (raw) {
    rws_scatter(dest, r->work, cols->order, count, width);
    return;
  }

  /* validate() leaves only these combinations: no exponent on four-byte
     blocks or mixed-radix differences, and four-byte blocks only for the
     other mixed-radix methods. */
  decoding d = {
    r->work,
    (const uint8_t*) r->codes + count * 4,
    cols ? cols->order : NULL,
    a,
    b,
    count,
    power10(p.exponent),
    p.slope,
    p.exceptions
  };
  unsigned used = 0;
  if (width == 4) {
    switch (p.method) {
    case GROUP_DELTA:
      used = decode_codes(&d, dest, GROUP_DELTA, 4, false);
      break;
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
    if (p.method == GROUP_DELTA)
      used = decode_codes(&d, dest, GROUP_DELTA, 8, true);
    else
      used = decode_codes(&d, dest, LINEAR, 8, true);
  } else {
    if (p.method == GROUP_DELTA)
      used = decode_codes(&d, dest, GROUP_DELTA, 8, false);
    else if (p.method == LINEAR)
      used = decode_codes(&d, dest, LINEAR, 8, false);
    else
      used = decode_codes(&d, dest, RADIX_DIFFERENCE, 8, false);
  }
  if (used != p.exceptions)
    rws_corrupt("unused column exception");
}
