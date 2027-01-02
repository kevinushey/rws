#include <stdlib.h>

#include "rws-internal.h"

/*
 * The first occurrence of a mask costs nothing extra. Both sides derive
 * the same eight slots from ordinary literals, including ones for which
 * the dense layout lost. Hits, object and payload references, and special
 * matrix layouts all leave the slots alone.
 */
struct rws_mask {
  size_t rows RWS_AT_MOST(RWS_MASK_MAX_ROWS);
  size_t dense;
  size_t runs;
  uint64_t* bits RWS_OWNED RWS_HAS((rows + 63) / 64); /* the first of 64 rows is the lowest bit of a word */
};

struct rws_masks {
  rws_mask slots[RWS_MASK_SLOTS];
  unsigned next RWS_AT_MOST(RWS_MASK_SLOTS - 1);
  rws_mask found; /* what find_mask() did not have: its bits are in 'scratch' */
  uint8_t* block RWS_OWNED RWS_HAS(RWS_BLOCK_SIZE);
  uint64_t scratch[RWS_MASK_MAX_ROWS / 64];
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

RWS_CONSTANT(RWS_LGL)
RWS_CONSTANT(RWS_INT)
RWS_CONSTANT(RWS_REAL)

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
static inline bool missing(const uint8_t* p, unsigned width)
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

/* Which of up to 64 elements are missing. Few columns have any. Compilers
   make vector code of both loops, and neither branches on an element, as
   scattered gaps would have every other branch predicted wrong. */
RWS_TAKES(data, n * width) RWS_REQUIRES(n <= 64) RWS_REQUIRES(width == 4 || width == 8)
static inline uint64_t missing_word(const uint8_t* data, size_t n, unsigned width)
{
  unsigned any = 0;
  for (size_t i = 0; i < n; i++)
    any |= missing(data + i * width, width);
  if (!any)
    return 0;

  uint8_t flags[64] = { 0 };
  for (size_t i = 0; i < n; i++)
    flags[i] = missing(data + i * width, width);

  /* The product has the lowest bit of byte j in bit 56 + j. */
  uint64_t word = 0;
  for (unsigned i = 0; i < 64; i += 8) {
    uint64_t eight;
    memcpy(&eight, flags + i, sizeof(eight));
    word |= (eight * UINT64_C(0x0102040810204080) >> 56) << i;
  }
  return word;
}

/* Each width has a loop of its own, as in rws_gather(). A full word has a
   constant length, for the vector code. */
RWS_TAKES(data, n * width) RWS_REQUIRES(i < n) RWS_REQUIRES(width == 4 || width == 8)
static inline uint64_t word_at(const uint8_t* data, size_t i, size_t n, unsigned width)
{
  if (n - i < 64)
    return width == 4 ? missing_word(data + i * 4, n - i, 4) : missing_word(data + i * 8, n - i, 8);
  return width == 4 ? missing_word(data + i * 4, 64, 4) : missing_word(data + i * 8, 64, 8);
}

static unsigned count_bits(uint64_t x)
{
  x -= (x >> 1) & UINT64_C(0x5555555555555555);
  x = (x & UINT64_C(0x3333333333333333)) + ((x >> 2) & UINT64_C(0x3333333333333333));
  x = (x + (x >> 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
  return (unsigned) ((x * UINT64_C(0x0101010101010101)) >> 56);
}

/* The slot of the mask of 'data', or -1. A mask without one is left in
   'found' for keep_mask(). */
RWS_TAKES(
  data,
  (kind == RWS_VALUE(RWS_LGL) || kind == RWS_VALUE(RWS_INT) ? 4 * n : 0) + (kind == RWS_VALUE(RWS_REAL) ? 8 * n : 0)
)
static int find_mask(rws_masks** cache, const uint8_t* data, size_t n, uint8_t kind)
{
  if (*cache != NULL)
    (*cache)->found.rows = 0;
  if (!eligible(kind) || n < RWS_MASK_MIN_ROWS || n > RWS_MASK_MAX_ROWS)
    return -1;

  unsigned width = kind == RWS_REAL ? 8 : 4;
  size_t i = 0;
  uint64_t word = 0;
  for (; i < n; i += 64) {
    word = word_at(data, i, n, width);
    if (word)
      break;
  }
  if (!word)
    return -1;

  rws_masks* masks = *cache;
  if (masks == NULL) {
    masks = calloc(1, sizeof(*masks));
    if (masks == NULL)
      rws_no_memory("rws: cannot allocate missingness masks");
    *cache = masks;
  }

  memset(masks->scratch, 0, i / 8);
  size_t count = 0, runs = 0;
  uint64_t previous = 0; /* whether the row before the word is missing */
  for (; i < n; i += 64) {
    word = word_at(data, i, n, width);
    masks->scratch[i / 64] = word;
    count += count_bits(word);
    runs += count_bits(word & ~(word << 1 | previous));
    previous = word >> 63;
  }
  if (count == n)
    return -1;

  size_t bytes = (n + 63) / 64 * sizeof(uint64_t);
  for (unsigned j = 0; j < RWS_MASK_SLOTS; j++) {
    const rws_mask* m = &masks->slots[j];
    if (m->rows == n && m->dense == n - count && m->runs == runs && memcmp(m->bits, masks->scratch, bytes) == 0)
      return (int) j;
  }

  masks->found = (rws_mask) { n, n - count, runs, NULL };
  return -1;
}

static void keep_mask(rws_masks* masks)
{
  if (masks == NULL || masks->found.rows == 0)
    return;

  rws_mask* m = &masks->slots[masks->next];
  size_t bytes = (masks->found.rows + 63) / 64 * sizeof(uint64_t);
  uint64_t* bits = realloc(m->bits, bytes);
  if (bits == NULL)
    rws_no_memory("rws: cannot allocate missingness mask");

  memcpy(bits, masks->scratch, bytes);
  *m = masks->found;
  RWS_TRUSTED_BOUND(m->rows == masks->found.rows, "the mask was just copied from it");
  m->bits = bits;
  masks->found.rows = 0;
  masks->next = (masks->next + 1) % RWS_MASK_SLOTS;
}

static bool omitted(const rws_mask* m, size_t i)
{
  return m->bits[i / 64] >> (i % 64) & 1;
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
        size += rws_part_cost(w, block, used, width);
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

/* A mask cannot save more than the literal takes, and that can be all of it:
   the literal of one value and scattered gaps is mostly the gaps. The values
   present are compressed at up to 500 MiB a second. If the literal takes less
   than one byte for this many of theirs, the trial costs over 250 ms for each
   MiB that it saves. */
#define SMALL_LITERAL 128

/* The blocks of up to this many bytes of values are kept for the write, and
   those of longer columns are made again. The literal's are kept meanwhile,
   and a table of long columns took 50 MiB more at its peak. */
#define KEEP_DENSE (4 * RWS_BLOCK_SIZE)

int rws_plan_mask(rws_writer* w, const uint8_t* data, size_t n, uint8_t kind, size_t literal, bool coded)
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

  unsigned width = kind == RWS_REAL ? 8 : 4;
  if (!literal)
    literal = rws_matrix_cost(w, data, n * width, width);
  if (literal * SMALL_LITERAL < m->dense * width)
    return -1;
  /* A column whose contexts leave less than a byte for each value present
     mostly has its gaps from them as well. */
  if (coded && literal < m->dense)
    return -1;

  if (masks->block == NULL) {
    masks->block = malloc(RWS_BLOCK_SIZE);
    if (masks->block == NULL)
      rws_no_memory("rws: cannot allocate dense block");
  }
  rws_prediction saved = rws_suspend_prediction(w);
  if (m->dense * width <= KEEP_DENSE)
    rws_start_parts(w, data, m->dense * width, 0);
  else
    rws_forget_parts(w); /* a plan that was dropped can have left some */
  size_t size = dense_blocks(w, m, data, width, masks->block, literal);
  /* Reserve the full length marker and slot, without taking credit for
     the old length. Both block totals include their headers. */
  bool smaller = size + RWS_VARINT_MAX + 1 < literal && n * width <= size * (uint64_t) RWS_MAX_EXPANSION;
  w->prediction = saved;
  if (!smaller)
    rws_forget_parts(w);
  return smaller ? slot : -1;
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
  rws_add_feature(&w->versions, RWS_VERSION_MISSING_MASKS);
  rws_put_varint(w, RWS_MASK_MARKER);
  rws_put_u8(w, (uint8_t) slot);
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  if (!rws_replay_parts(w, data, m->dense * width, 0, 0))
    dense_blocks(w, m, data, width, masks->block, 0);
  rws_forget_parts(w);
  rws_writer_progress(w, (m->rows - m->dense) * width);
  w->prediction = saved;
}

void rws_remember_mask(rws_reader* r, const uint8_t* data, size_t n, uint8_t kind)
{
  find_mask(&r->histories.masks, data, n, kind);
  keep_mask(r->histories.masks);
}

RWS_ENSURES(kind >= RWS_VALUE(RWS_LGL) && kind <= RWS_VALUE(RWS_REAL))
size_t rws_mask_shape(rws_reader* r, uint8_t kind, const rws_mask** mask)
{
  const rws_masks* masks = r->histories.masks;
  if (!rws_has_feature(r->block_versions, RWS_VERSION_MISSING_MASKS) || masks == NULL || !eligible(kind))
    rws_corrupt("invalid missingness mask");
  unsigned slot = rws_get_u8(r);
  if (slot >= RWS_MASK_SLOTS || masks->slots[slot].rows == 0)
    rws_corrupt("invalid missingness mask slot");
  *mask = &masks->slots[slot];
  return (*mask)->rows;
}

/* Expand backwards in place until the untouched dense prefix remains. */
RWS_TAKES(data, m->rows * width) RWS_REQUIRES(width == 4 || width == 8)
static inline void expand_width(uint8_t* data, const rws_mask* m, unsigned width)
{
  uint64_t na = missing_pattern(width);
  size_t remaining = m->dense;
  for (size_t i = m->rows; i > remaining; i--) {
    uint8_t* p = data + (i - 1) * width;
    if (omitted(m, i - 1))
      memcpy(p, &na, width);
    else {
      RWS_TRUSTED_BOUND(remaining > 0, "dense counts the rows not omitted, and this one has yet to be expanded");
      memcpy(p, data + --remaining * width, width);
    }
  }
}

void rws_read_masked(rws_reader* r, uint8_t* data, const rws_mask* m, unsigned width RWS_GHOST(, size_t n))
{
  RWS_TRUSTED_BOUND(m->rows == n, "rws_mask_shape() returned the rows of this slot as the length");
  RWS_TRUSTED_BOUND(m->dense <= m->rows, "find_mask() counts at most one missing bit per row");
  rws_get_bytes(r, data, m->dense * width);
  if (width == 4)
    expand_width(data, m, 4);
  else
    expand_width(data, m, 8);
  r->unpolled += (m->rows - m->dense) * width;
  rws_reader_poll(r);
}
