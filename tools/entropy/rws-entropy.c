/* Local benchmark only. The other filters keep their original headers.
   Try all splits leaving at most eight coded high bits and select one
   by its histogram, including the low bits, table and initial states. */
#include <limits.h>
#include <math.h>
#include "rws-internal.h"

/* Only residuals lack a second width in the enclosing block header. */
#define RESIDUAL_WIDTH UINT_MAX
#define SCALE 12
#define SLOTS (1u << SCALE)
#define MIN_STATE (1u << 23)

static size_t encode(
  const uint32_t* codes,
  size_t count,
  unsigned bits,
  unsigned lanes,
  uint8_t* dest,
  size_t capacity
) {
  if (bits == 0 || bits > 24 || count < 1024)
    return 0;
  unsigned top = bits < 8 ? bits : 8;
  unsigned hist[256] = { 0 }, chosen[256];
  unsigned low = bits;
  double best = capacity;
  if ((bits - top) * count >= 8 * capacity)
    return 0;
  for (size_t j = 0; j < count; j++)
    hist[codes[j] >> (bits - top)]++;

  for (unsigned k = top; k; k--) {
    unsigned n = 1u << k;
    double cost = 3 + 4 * lanes + 2 * n + (double) rws_packed_size(count, bits - k);
    for (unsigned i = 0; i < n; i++)
      if (hist[i])
        cost += hist[i] * log2((double) count / hist[i]) / 8;
    if (cost < best) {
      low = bits - k;
      best = cost;
      memcpy(chosen, hist, n * sizeof(unsigned));
    }
    for (unsigned i = 0; i < n / 2; i++)
      hist[i] = hist[2 * i] + hist[2 * i + 1];
  }
  if (low == bits)
    return 0;
  unsigned symbols = 1u << (bits - low);
  size_t lows = rws_packed_size(count, low);
  size_t start = 3 + 2 * symbols + 4 * lanes;
  if (capacity < start + lows)
    return 0;

  /* Give every observed symbol one slot, then normalize the rest by
     cumulative frequencies, as in the four-state prototype in #218. */
  unsigned spare = SLOTS;
  for (unsigned i = 0; i < symbols; i++)
    spare -= chosen[i] != 0;
  uint16_t frequency[256], base[256];
  unsigned seen = 0, used = 0, end = 0;
  for (unsigned i = 0; i < symbols; i++) {
    base[i] = (uint16_t) end;
    seen += chosen[i];
    used += chosen[i] != 0;
    end = used + seen * spare / count;
    frequency[i] = (uint16_t) (end - base[i]);
  }

  dest[0] = (uint8_t) lanes;
  dest[1] = (uint8_t) bits;
  dest[2] = (uint8_t) low;
  memcpy(dest + 3, frequency, 2 * symbols);
  if (low) {
    uint8_t* l = dest + start;
    uint32_t mask = (1u << low) - 1;
    unsigned shift = 0;
    uint32_t bits_left = 0;
    for (size_t j = 0; j < count; j++) {
      bits_left |= (codes[j] & mask) << shift;
      shift += low;
      while (shift >= 8) {
        *l++ = (uint8_t) bits_left;
        bits_left >>= 8;
        shift -= 8;
      }
    }
    if (shift)
      *l = (uint8_t) bits_left;
  }

  uint32_t state[4] = { MIN_STATE, MIN_STATE, MIN_STATE, MIN_STATE };
  uint8_t* p = dest + capacity;
  for (size_t j = count; j-- > 0; ) {
    unsigned s = codes[j] >> low;
    unsigned f = frequency[s];
    uint32_t x = state[j & (lanes - 1)];
    while (x >= ((MIN_STATE >> SCALE) << 8) * f) {
      if (p == dest + start + lows)
        return 0;
      *--p = (uint8_t) x;
      x >>= 8;
    }
    state[j & (lanes - 1)] = ((x / f) << SCALE) + base[s] + x % f;
  }
  memcpy(dest + start - 4 * lanes, state, 4 * lanes);
  size_t bytes = dest + capacity - p;
  memmove(dest + start + lows, p, bytes);
  return start + lows + bytes;
}

static void attempt(
  rws_entropy* e,
  unsigned filter,
  const uint32_t* codes,
  size_t count,
  unsigned bits,
  const uint8_t* prefix,
  size_t header,
  const uint8_t* tail,
  size_t extra
) {
  if (e->limit <= header + extra)
    return;
  uint8_t* dest = e->data[e->winner.data == e->data[0]];
  size_t size = encode(codes, count, bits, e->lanes, dest + header, e->limit - header - extra);
  if (!size)
    return;
  rws_encoding candidate = { dest, header + size + extra, RWS_CODEC_ENTROPY, filter };
  uint8_t packet[RWS_BLOCK_HEADER_MAX];
  size_t total = candidate.size + rws_encode_block_header(packet, e->n, &candidate, e->plan);
  if (total >= e->limit)
    return;
  if (header)
    memcpy(dest, prefix, header);
  if (extra)
    memcpy(dest + header + size, tail, extra);
  e->winner = candidate;
  e->limit = total;
}

void rws_entropy_plan(rws_block_workspace* space, size_t n, unsigned width, size_t best,
                      const rws_packing* plan)
{
  rws_entropy* e = space->entropy;
  e->winner.data = NULL;
  e->n = n;
  e->width = width;
  e->limit = best > n ? n : best;
  e->plan = plan;
  if (e->defer) {
    e->frame_size = n;
    e->frame_filter = 0;
    if (plan && plan->bits && plan->bits <= 24)
      memcpy(e->codes, space->codes, 4 * n / width);
  } else if (plan && plan->bits)
    attempt(e, width == 4 ? RWS_FILTER_PACK4 : RWS_FILTER_PACK8,
            space->codes, n / width, plan->bits, NULL, 0, NULL, 0);
}

void rws_entropy_delta(rws_block_workspace* space, const uint8_t* header)
{
  rws_entropy* e = space->entropy;
  if (e->defer)
    return;
  attempt(e, e->width == 4 ? RWS_FILTER_DELTA4 : RWS_FILTER_DELTA8,
          space->codes, e->n / e->width - 1, header[16], header, 19, NULL, 0);
}

/* The arithmetic predictor resets at a block boundary. Store its first
   residual separately and map UINT32_MAX (exception) to zero by adding
   one modulo 2^32. The column transform retains its exception tail. */
static void residual(rws_entropy* e, const uint8_t* planes, const uint8_t* header,
                     size_t extra, unsigned filter)
{
  size_t n = e->n / e->width;
  uint8_t prefix[20];
  memcpy(prefix, header, 16);
  rws_unshuffle(planes, (uint8_t*) e->codes, 4 * n, 4);
  memcpy(prefix + 16, e->codes, 4);
  uint32_t mask = 0;
  for (size_t j = 1; j < n; j++)
    mask |= ++e->codes[j];
  unsigned bits = 0;
  for (; mask; mask >>= 1)
    bits++;
  attempt(e, filter, e->codes + 1, n - 1, bits,
          prefix, sizeof(prefix), planes + 4 * n, extra);
}

void rws_entropy_frame(
  rws_block_workspace* space,
  const uint8_t* header,
  size_t extra,
  bool column,
  size_t bytes
) {
  rws_entropy* e = space->entropy;
  const uint8_t* planes = (const uint8_t*) space->wholes;
  unsigned filter = (column ? RWS_FILTER_COLUMNS4 : RWS_FILTER_PREDICT4) + (e->width == 8);
  if (!e->defer) {
    residual(e, planes, header, extra, filter);
  } else if (bytes < e->frame_size) {
    e->frame_size = bytes;
    e->frame_filter = filter;
    e->extra = extra;
    memcpy(e->frame, header, 16);
    memcpy(e->data[1], planes, 4 * (e->n / e->width) + extra);
  }
}

/* Restrict the search to the code family of the ordinary winner.
   Match the actual frame too, since ordered, raw, lookup and derived
   frames share filter tags with the arithmetic predictors. */
void rws_entropy_finish(rws_entropy* e, const rws_encoding* best, size_t header)
{
  size_t count = e->n / e->width;
  unsigned filter = best->filter;
  e->limit = best->size + header;
  if (e->limit > e->n)
    e->limit = e->n;
  if (rws_is_pack_filter(filter) && e->plan) {
    attempt(e, filter, e->codes, count, e->plan->bits, NULL, 0, NULL, 0);
  } else if (filter == RWS_FILTER_DELTA4 || filter == RWS_FILTER_DELTA8) {
    attempt(e, filter, e->codes, count - 1, best->data[16], best->data, 19, NULL, 0);
  } else if (e->frame_filter && filter == e->frame_filter && best->size == e->frame_size &&
             !memcmp(e->frame, best->data, 16)) {
    residual(e, e->data[1], e->frame, e->extra, filter);
  }
}

typedef struct slot_info {
  uint16_t symbol;
  uint16_t frequency;
  uint16_t offset;
} slot_info;

static inline void decode(
  const uint8_t* p,
  const uint8_t* end,
  unsigned lanes,
  const slot_info* table,
  uint32_t* state,
  uint32_t* codes,
  size_t count
) {
  for (size_t i = 0; i < count; i++) {
    unsigned lane = i & (lanes - 1);
    uint32_t x = state[lane];
    slot_info entry = table[x & (SLOTS - 1)];
    codes[i] = entry.symbol;
    x = entry.frequency * (x >> SCALE) + entry.offset;
    while (x < MIN_STATE) {
      if (p == end)
        rws_corrupt("short entropy stream");
      x = (x << 8) | *p++;
    }
    state[lane] = x;
  }
  if (p != end)
    rws_corrupt("long entropy stream");
  for (unsigned j = 0; j < lanes; j++)
    if (state[j] != MIN_STATE)
      rws_corrupt("invalid final entropy state");
}

void rws_entropy_read(const uint8_t* data, size_t bytes, size_t count, unsigned width, uint32_t* codes)
{
  if (bytes < 3 || count < 1024)
    rws_corrupt("short entropy header");
  unsigned lanes = data[0], bits = data[1], low = data[2];
  if ((lanes != 1 && lanes != 2 && lanes != 4) || bits > 24 || low >= bits ||
      bits - low > 8 || (width != RESIDUAL_WIDTH && width != bits))
    rws_corrupt("invalid entropy parameters");
  unsigned symbols = 1u << (bits - low);
  size_t start = 3 + 2 * symbols + 4 * lanes;
  size_t lows = rws_packed_size(count, low);
  if (bytes < start + lows)
    rws_corrupt("short entropy stream");

  slot_info table[SLOTS];
  unsigned total = 0;
  for (unsigned i = 0; i < symbols; i++) {
    uint16_t f;
    memcpy(&f, data + 3 + i * 2, 2);
    if (f > SLOTS - total)
      rws_corrupt("invalid entropy table");
    for (uint16_t j = 0; j < f; j++)
      table[total++] = (slot_info) { (uint16_t) i, f, j };
  }
  if (total != SLOTS)
    rws_corrupt("incomplete entropy table");
  uint32_t state[4];
  memcpy(state, data + start - 4 * lanes, 4 * lanes);
  for (unsigned j = 0; j < lanes; j++)
    if (state[j] < MIN_STATE || state[j] >= (MIN_STATE << 8))
      rws_corrupt("invalid entropy state");
  const uint8_t* p = data + start + lows;
  if (lanes == 4)
    decode(p, data + bytes, 4, table, state, codes, count);
  else if (lanes == 2)
    decode(p, data + bytes, 2, table, state, codes, count);
  else
    decode(p, data + bytes, 1, table, state, codes, count);

  if (low) {
    uint32_t mask = (1u << low) - 1;
    uint32_t buffer = 0;
    unsigned available = 0;
    const uint8_t* l = data + start;
    for (size_t j = 0; j < count; j++) {
      while (available < low) {
        buffer |= (uint32_t) *l++ << available;
        available += 8;
      }
      codes[j] = (codes[j] << low) | (buffer & mask);
      buffer >>= low;
      available -= low;
    }
  }
}

void rws_entropy_residual(rws_reader* r, size_t bytes, size_t count, size_t extra)
{
  if (bytes <= 20 + extra || !count)
    rws_corrupt("short residual header");
  memcpy(r->codes, r->work + 16, 4);
  rws_entropy_read(r->work + 20, bytes - 20 - extra, count - 1, RESIDUAL_WIDTH, r->codes + 1);
  if (extra)
    memcpy((uint8_t*) r->codes + count * 4, r->work + bytes - extra, extra);
  for (size_t i = 1; i < count; i++)
    r->codes[i]--;
  memcpy(r->work, r->codes, count * 4);
}
