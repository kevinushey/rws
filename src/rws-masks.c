#include <stdlib.h>

#include "rws-internal.h"

/*
 * The first occurrence of a mask costs nothing extra. Both sides derive
 * the same eight slots from ordinary literals, including ones for which
 * the dense layout lost. Hits, object and payload references, and special
 * matrix layouts all leave the slots alone.
 */
struct rws_mask {
  size_t rows;
  size_t dense;
  size_t runs;
  uint32_t hash;
  uint8_t* bits;
};

struct rws_masks {
  rws_mask slots[RWS_MASK_SLOTS];
  unsigned next;
  rws_mask found; /* what find_mask() did not have: its bits are in 'scratch' */
  size_t planned; /* what the mask that rws_plan_mask() last chose takes */
  uint8_t* block;
  uint8_t scratch[RWS_MASK_MAX_ROWS / 8];
};

void rws_free_masks(rws_masks* masks)
{
  if (masks != NULL) {
    for (unsigned i = 0; i < RWS_MASK_SLOTS; i++)
      free(masks->slots[i].bits);
    free(masks->block);
    free(masks);
  }
}

static bool eligible(uint8_t kind)
{
  return kind == RWS_LGL || kind == RWS_INT || kind == RWS_REAL;
}

/* Only these exact patterns can be omitted. In particular, keep quieted
   NA values and every other NaN in the dense stream, unchanged. */
static uint64_t missing_pattern(unsigned width)
{
  return width == 4 ? UINT32_C(0x80000000) : UINT64_C(0x7ff00000000007a2);
}

/* Compare as integers: clang has folded a test of the width around two
   calls of memcmp() into one call for each element (#408). */
static bool missing(const uint8_t* p, unsigned width)
{
  if (width == 4) {
    uint32_t bits;
    memcpy(&bits, p, 4);
    return bits == (uint32_t) missing_pattern(4);
  }
  uint64_t bits;
  memcpy(&bits, p, 8);
  return bits == missing_pattern(8);
}

/* The slot of the mask of 'data', or -1. A mask without one is left in
   'found' for keep_mask(). */
static int find_mask(rws_masks** cache, const uint8_t* data, size_t n, uint8_t kind)
{
  if (*cache != NULL)
    (*cache)->found.rows = 0;
  if (!eligible(kind) || n < RWS_MASK_MIN_ROWS || n > RWS_MASK_MAX_ROWS)
    return -1;

  unsigned width = kind == RWS_REAL ? 8 : 4;
  size_t i = 0;
  while (i < n && !missing(data + i * width, width))
    i++;
  if (i == n)
    return -1;

  rws_masks* masks = *cache;
  if (masks == NULL) {
    masks = calloc(1, sizeof(*masks));
    if (masks == NULL)
      rws_no_memory("rws: cannot allocate missingness masks");
    *cache = masks;
  }

  size_t bytes = (n + 7) / 8;
  memset(masks->scratch, 0, bytes);
  size_t count = 0, runs = 0, previous = n;
  uint32_t hash = 0;
  for (; i < n; i++) {
    if (missing(data + i * width, width)) {
      masks->scratch[i / 8] |= 1u << (i % 8);
      hash = hash * 31u + (uint32_t) i;
      runs += i != previous + 1;
      previous = i;
      count++;
    }
  }
  if (count == n)
    return -1;

  for (unsigned j = 0; j < RWS_MASK_SLOTS; j++) {
    const rws_mask* m = &masks->slots[j];
    if (m->rows == n && m->hash == hash && memcmp(m->bits, masks->scratch, bytes) == 0)
      return (int) j;
  }

  masks->found = (rws_mask) { n, n - count, runs, hash, NULL };
  return -1;
}

static void keep_mask(rws_masks* masks)
{
  if (masks == NULL || masks->found.rows == 0)
    return;

  rws_mask* m = &masks->slots[masks->next];
  size_t bytes = (masks->found.rows + 7) / 8;
  uint8_t* bits = realloc(m->bits, bytes);
  if (bits == NULL)
    rws_no_memory("rws: cannot allocate missingness mask");

  memcpy(bits, masks->scratch, bytes);
  *m = masks->found;
  m->bits = bits;
  masks->found.rows = 0;
  masks->next = (masks->next + 1) % RWS_MASK_SLOTS;
}

static bool omitted(const rws_mask* m, size_t i)
{
  return (m->bits[i / 8] & (1u << (i % 8))) != 0;
}

static inline size_t dense_width(
  rws_writer* w,
  const rws_mask* m,
  const uint8_t* data,
  unsigned width,
  uint8_t* block,
  size_t limit
) {
  size_t size = 0, used = 0;
  for (size_t i = 0; i < m->rows; i++) {
    if (!omitted(m, i)) {
      memcpy(block + used, data + i * width, width);
      used += width;
    }
    if (used == RWS_BLOCK_SIZE || (used && i + 1 == m->rows)) {
      if (limit) {
        size += rws_matrix_cost(w, block, used, width);
        if (size >= limit)
          return size;
      } else {
        rws_matrix_blocks(w, block, used, width);
      }
      used = 0;
    }
  }
  return size;
}

/* The temporary dense blocks, like columns of a matrix dictionary, never
   enter the histories and must not be borrowed by a writer to memory.
   Measure up to the given limit, or emit the blocks if it is zero. Each
   width has a loop of its own, as in rws_gather(). */
static size_t dense_blocks(
  rws_writer* w,
  const rws_mask* m,
  const uint8_t* data,
  unsigned width,
  uint8_t* block,
  size_t limit
) {
  if (width == 4)
    return dense_width(w, m, data, 4, block, limit);
  return dense_width(w, m, data, 8, block, limit);
}

int rws_plan_mask(rws_writer* w, const uint8_t* data, size_t n, uint8_t kind, size_t literal)
{
  int slot = find_mask(&w->histories.masks, data, n, kind);
  if (slot < 0)
    return -1;

  rws_masks* masks = w->histories.masks;
  const rws_mask* m = &masks->slots[slot];
  /* Sparse or clustered gaps already compress well. Keep this cutoff
     out of the slot rules so it can change without affecting readers. */
  if (m->runs * 128 < n)
    return -1;

  if (masks->block == NULL) {
    masks->block = malloc(RWS_BLOCK_SIZE);
    if (masks->block == NULL)
      rws_no_memory("rws: cannot allocate dense block");
  }
  unsigned width = kind == RWS_REAL ? 8 : 4;
  if (!literal)
    literal = rws_matrix_cost(w, data, n * width, width);
  rws_prediction saved = rws_suspend_prediction(w);
  size_t size = dense_blocks(w, m, data, width, masks->block, literal);
  /* Reserve the full length marker and slot, without taking credit for
     the old length. Both block totals include their headers. */
  bool smaller = size + RWS_VARINT_MAX + 1 < literal && n * width <= size * (uint64_t) RWS_MAX_EXPANSION;
  w->prediction = saved;
  masks->planned = size + RWS_VARINT_MAX + 1;
  return smaller ? slot : -1;
}

size_t rws_planned_mask_cost(const rws_writer* w)
{
  return w->histories.masks->planned;
}

void rws_keep_planned_mask(rws_writer* w)
{
  keep_mask(w->histories.masks);
}

void rws_write_masked(rws_writer* w, const uint8_t* data, unsigned width, int slot)
{
  rws_masks* masks = w->histories.masks;
  const rws_mask* m = &masks->slots[slot];
  rws_prediction saved = rws_suspend_prediction(w);
  w->versions |= RWS_VERSION_MISSING_MASKS;
  rws_put_varint(w, RWS_MASK_MARKER);
  rws_put_u8(w, (uint8_t) slot);
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  dense_blocks(w, m, data, width, masks->block, 0);
  rws_writer_progress(w, (m->rows - m->dense) * width);
  w->prediction = saved;
}

void rws_remember_mask(rws_reader* r, const uint8_t* data, size_t n, uint8_t kind)
{
  find_mask(&r->histories.masks, data, n, kind);
  keep_mask(r->histories.masks);
}

size_t rws_mask_shape(rws_reader* r, uint8_t kind, const rws_mask** mask)
{
  const rws_masks* masks = r->histories.masks;
  if (!(r->block_versions & RWS_VERSION_MISSING_MASKS) || masks == NULL || !eligible(kind))
    rws_corrupt("invalid missingness mask");
  unsigned slot = rws_get_u8(r);
  if (slot >= RWS_MASK_SLOTS || masks->slots[slot].rows == 0)
    rws_corrupt("invalid missingness mask slot");
  *mask = &masks->slots[slot];
  return (*mask)->rows;
}

/* Expand backwards in place until the untouched dense prefix remains. */
static inline void expand_width(uint8_t* data, const rws_mask* m, unsigned width)
{
  uint64_t na = missing_pattern(width);
  size_t remaining = m->dense;
  for (size_t i = m->rows; i > remaining; i--) {
    uint8_t* p = data + (i - 1) * width;
    if (omitted(m, i - 1))
      memcpy(p, &na, width);
    else
      memcpy(p, data + --remaining * width, width);
  }
}

void rws_read_masked(rws_reader* r, uint8_t* data, const rws_mask* m, unsigned width)
{
  rws_get_bytes(r, data, m->dense * width);
  if (width == 4)
    expand_width(data, m, 4);
  else
    expand_width(data, m, 8);
  r->unpolled += (m->rows - m->dense) * width;
  rws_reader_poll(r);
}
