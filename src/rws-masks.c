#include <stdlib.h>

#include "rws-internal.h"

/*
 * The first occurrence of a mask costs nothing extra. Both sides derive
 * the same eight slots from ordinary literals, including ones for which
 * the dense layout lost. Hits, object and payload references, and special
 * matrix layouts all leave the slots alone.
 */
#define MASK_SLOTS 8
#define MASK_MIN_ROWS 4096
#define MASK_MAX_ROWS 1048576

struct rws_mask {
  size_t rows;
  size_t dense;
  size_t runs;
  uint32_t hash;
  uint8_t* bits;
};

struct rws_masks {
  rws_mask slots[MASK_SLOTS];
  unsigned next;
  uint8_t* block;
  uint8_t scratch[MASK_MAX_ROWS / 8];
};

void rws_free_masks(rws_masks* masks)
{
  if (masks != NULL) {
    for (unsigned i = 0; i < MASK_SLOTS; i++)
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

static bool missing(const uint8_t* p, unsigned width)
{
  uint64_t na = missing_pattern(width);
  return width == 4 ? memcmp(p, &na, 4) == 0 : memcmp(p, &na, 8) == 0;
}

static int find_mask(rws_masks** cache, const uint8_t* data, size_t n, uint8_t kind)
{
  if (!eligible(kind) || n < MASK_MIN_ROWS || n > MASK_MAX_ROWS)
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
      Rf_error("rws: cannot allocate missingness masks");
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

  for (unsigned j = 0; j < MASK_SLOTS; j++) {
    const rws_mask* m = &masks->slots[j];
    if (m->rows == n && m->hash == hash && memcmp(m->bits, masks->scratch, bytes) == 0)
      return (int) j;
  }

  rws_mask* m = &masks->slots[masks->next];
  uint8_t* bits = realloc(m->bits, bytes);
  if (bits == NULL)
    Rf_error("rws: cannot allocate missingness mask");
  m->bits = bits;
  memcpy(bits, masks->scratch, bytes);
  m->rows = n;
  m->dense = n - count;
  m->runs = runs;
  m->hash = hash;
  masks->next = (masks->next + 1) % MASK_SLOTS;
  return -1;
}

static bool omitted(const rws_mask* m, size_t i)
{
  return (m->bits[i / 8] & (1u << (i % 8))) != 0;
}

/* The temporary dense blocks, like columns of a matrix dictionary, never
   enter the histories and must not be borrowed by a writer to memory.
   Measure up to the given limit, or emit the blocks if it is zero. */
static size_t dense_blocks(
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

bool rws_write_masked(rws_writer* w, const uint8_t* data, size_t n, uint8_t kind, size_t literal)
{
  int slot = find_mask(&w->histories.masks, data, n, kind);
  if (slot < 0)
    return false;

  rws_masks* masks = w->histories.masks;
  const rws_mask* m = &masks->slots[slot];
  /* Sparse or clustered gaps already compress well. Keep this cutoff
     out of the slot rules so it can change without affecting readers. */
  if (m->runs * 128 < n)
    return false;

  if (masks->block == NULL) {
    masks->block = malloc(RWS_BLOCK_SIZE);
    if (masks->block == NULL)
      Rf_error("rws: cannot allocate dense block");
  }
  unsigned width = kind == RWS_REAL ? 8 : 4;
  if (!literal)
    literal = rws_matrix_cost(w, data, n * width, width);
  rws_prediction saved = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  size_t size = dense_blocks(w, m, data, width, masks->block, literal);
  /* Reserve the full length marker and slot, without taking credit for
     the old length. Both block totals include their headers. */
  bool smaller = size + RWS_VARINT_MAX + 1 < literal && n * width <= size * (uint64_t) RWS_MAX_EXPANSION;
  if (smaller) {
    w->versions |= RWS_VERSION_MISSING_MASKS;
    rws_put_varint(w, RWS_MASK_MARKER);
    rws_put_u8(w, (uint8_t) slot);
    rws_category(w, RWS_STAT_numeric);
    rws_writer_flush(w, 1);
    dense_blocks(w, m, data, width, masks->block, 0);
    rws_writer_progress(w, (n - m->dense) * width);
  }
  w->prediction = saved;
  return smaller;
}

void rws_remember_mask(rws_reader* r, const uint8_t* data, size_t n, uint8_t kind)
{
  find_mask(&r->histories.masks, data, n, kind);
}

size_t rws_mask_shape(rws_reader* r, uint8_t kind, const rws_mask** mask)
{
  const rws_masks* masks = r->histories.masks;
  if (!(r->block_versions & RWS_VERSION_MISSING_MASKS) || masks == NULL || !eligible(kind))
    rws_corrupt("invalid missingness mask");
  unsigned slot = rws_get_u8(r);
  if (slot >= MASK_SLOTS || masks->slots[slot].rows == 0)
    rws_corrupt("invalid missingness mask slot");
  *mask = &masks->slots[slot];
  return (*mask)->rows;
}

void rws_read_masked(rws_reader* r, uint8_t* data, const rws_mask* m, unsigned width)
{
  /* Expand backwards in place until the untouched dense prefix remains. */
  rws_get_bytes(r, data, m->dense * width);
  uint64_t na = missing_pattern(width);
  size_t remaining = m->dense;
  for (size_t i = m->rows; i > remaining; i--) {
    uint8_t* p = data + (i - 1) * width;
    if (omitted(m, i - 1))
      memcpy(p, &na, width);
    else
      memcpy(p, data + --remaining * width, width);
  }
  r->unpolled += (m->rows - m->dense) * width;
  rws_reader_poll(r);
}
