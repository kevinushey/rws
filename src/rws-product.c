#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

/*
 * A matrix that is an earlier matrix times another (#644): the scores
 * that prcomp() keeps, which are the data it was given, centred and
 * perhaps scaled, times the rotation, and what predict() makes of new
 * data. R multiplies with dgemm, and with dgemv where the result has one
 * column. The reference BLAS, which R's own is, starts each column of the
 * result at zero and adds one column of the first matrix at a time, each
 * times one element of the second, and a reader that repeats those steps
 * gets the same bits: see rws_product_rows() in rws-qr.c. Its steps are
 * fused on arm64 and round twice on x86-64, as those of a replayed QR
 * matrix are.
 *
 * After RWS_PRODUCT_MARKER come
 *
 *   the rows and columns of the result, as varints
 *   a flags byte of RWS_PRODUCT_*
 *   the slot of the source in the extended key history: an integer or
 *     double key that is kept whole, with the rows of the result
 *   the factor, with a row for each column of the source and the columns
 *     of the result: with RWS_PRODUCT_FACTOR_KEY its slot in that history,
 *     a double key kept whole, and otherwise its doubles
 *   with RWS_PRODUCT_CENTER, a double for each column of the source
 *   with RWS_PRODUCT_SCALE, another
 *   the XXH64 of the bytes of the result, with seed 0
 *
 * The doubles are payloads for the numeric block codecs, each starting a
 * block, and enter no history. The result is a literal to every history
 * but that of missing masks, as a matrix selection is.
 *
 * The writer compares every element of its own replay with the matrix, so
 * a product that another BLAS summed in another order is written as the
 * blocks it would have been. A replay that gives a NaN is never taken for
 * the matrix: its sign and payload are the processor's. Every other
 * result is the same on every machine whose steps pass rws_qr_exact(),
 * and the hash refuses what a machine that passes and still rounds
 * otherwise computes, as that of a QR matrix does.
 */

#define KNOWN_FLAGS (RWS_PRODUCT_FUSED | RWS_PRODUCT_CENTER | RWS_PRODUCT_SCALE | RWS_PRODUCT_FACTOR_KEY)

/* The steps of one call of rws_product_rows(), at most, where it takes
   more than a row: a look for an interrupt comes between two calls. */
#define BAND_STEPS ((uint64_t) 1 << 27)

/* The rows that one call of rws_product_rows() takes: fewer where the
   result is wide, so that the block of it that every column of the source
   is added into stays in the cache, and fewer where the source is wide
   too. With no 'terms', the most that a result of 'columns' takes. The
   result is the same for every number of rows. */
static size_t band_rows(size_t columns, size_t terms)
{
  size_t rows = RWS_PRODUCT_ROWS;
  while (rows > 64 && rows * columns > ((size_t) 1 << 17))
    rows /= 2;
  while (rows > 1 && (uint64_t) rows * columns * terms > BAND_STEPS)
    rows /= 2;
  return rows;
}

/* Whether 'key' holds every element of an integer or double vector. */
static bool whole_key(const rws_source* key)
{
  return (key->width == 4 || key->width == 8) && key->bytes == key->rows * key->width;
}

/* ---- reader ---- */

/* The key that the next byte names, or NULL. */
static const rws_source* read_key(rws_reader* r)
{
  const rws_derived* h = r->histories.derived;
  unsigned slot = rws_get_u8(r);
  if (!h || slot >= h->kept || !whole_key(&h->keys[slot]))
    return NULL;
  return &h->keys[slot];
}

size_t rws_product_shape_of(rws_reader* r, rws_product_shape* shape)
{
  uint64_t rows = rws_get_varint(r);
  uint64_t columns = rws_get_varint(r);
  unsigned flags = rws_get_u8(r);
  if (flags & ~KNOWN_FLAGS)
    rws_corrupt("invalid matrix product flags");

  const rws_source* source = read_key(r);
  if (source == NULL)
    rws_corrupt("invalid matrix product source");
  if (rows == 0 || columns == 0 || columns > RWS_PRODUCT_MAX_COLUMNS || source->rows % rows != 0 ||
      rows > (uint64_t) R_XLEN_T_MAX / columns)
    rws_corrupt("invalid matrix product dimensions");

  /* as doubles in the input, or in a key that the input gave */
  uint64_t terms = source->rows / rows;
  if (terms > r->input_size / 8 / columns)
    rws_corrupt("invalid matrix product dimensions");

  const double* factor = NULL;
  if (flags & RWS_PRODUCT_FACTOR_KEY) {
    const rws_source* key = read_key(r);
    if (key == NULL || key->width != 8 || key->rows != terms * columns)
      rws_corrupt("invalid matrix product factor");
    RWS_TRUSTED_BOUND(key->bytes == key->rows * 8 && key->rows <= RWS_DERIVED_BUDGET / 8,
                      "read_key() required a whole double key");
    factor = (const double*) key->data;
  }

  RWS_TRUSTED_BOUND(
    rows <= RWS_DERIVED_BUDGET / 4 && terms <= RWS_DERIVED_BUDGET / 4 &&
      source->rows == rows * terms && source->bytes == source->rows * source->width,
    "read_key() required a whole vector, and reading the factor does not change the source"
  );
  shape->flags = flags;
  shape->product = (rws_product) {
    .width = source->width,
    .rows = (size_t) rows,
    .terms = (size_t) terms,
    .columns = (size_t) columns,
    .fused = (flags & RWS_PRODUCT_FUSED) != 0
  };
  shape->product.source = source->data;
  RWS_GHOST(if (factor != NULL) { RWS_BOUND(RWS_ROOM(factor) / 8 >= terms * columns); })
  shape->product.factor = factor;
  return (size_t) (rows * columns);
}

void rws_read_product(rws_reader* r, double* data, const rws_product_shape* shape RWS_GHOST(, size_t n))
{
  rws_product m = shape->product;
  unsigned flags = shape->flags;
  size_t rows = m.rows, columns = m.columns, terms = m.terms;

  RWS_TRUSTED_BOUND(
    columns > 0 && columns <= RWS_PRODUCT_MAX_COLUMNS && rows <= R_XLEN_T_MAX / columns && rows * columns == n,
    "rws_product_shape_of() checked these dimensions and returned their product"
  );
  RWS_TRUSTED_BOUND(
    terms <= RWS_DERIVED_BUDGET / 4,
    "each term is at least one integer of a key that whole_key() required to be complete"
  );

  /* the terms that the product carries, and the working space */
  size_t carried = (flags & RWS_PRODUCT_FACTOR_KEY ? 0 : terms * columns) +
                   (flags & RWS_PRODUCT_CENTER ? terms : 0) + (flags & RWS_PRODUCT_SCALE ? terms : 0);
  SEXP space = PROTECT(Rf_allocVector(REALSXP, (R_xlen_t) (carried + RWS_PRODUCT_WORK)));
  double* next = REAL(space);
  if (!(flags & RWS_PRODUCT_FACTOR_KEY)) {
    rws_get_bytes(r, next, terms * columns * sizeof(double));
    m.factor = next;
    next += terms * columns;
  }
  RWS_GHOST(size_t scale = flags & RWS_PRODUCT_SCALE ? terms : 0;)
  RWS_GHOST(size_t center = flags & RWS_PRODUCT_CENTER ? terms : 0;)
  RWS_BOUND(RWS_ROOM(next) >= (RWS_PRODUCT_WORK + center + scale) * sizeof(double));
  if (flags & RWS_PRODUCT_CENTER) {
    rws_get_bytes(r, next, terms * sizeof(double));
    m.center = next;
    next += terms;
    RWS_BOUND(RWS_ROOM(next) >= (RWS_PRODUCT_WORK + scale) * sizeof(double));
  }
  RWS_BOUND(RWS_ROOM(next) >= (RWS_PRODUCT_WORK + scale) * sizeof(double));
  if (flags & RWS_PRODUCT_SCALE) {
    rws_get_bytes(r, next, terms * sizeof(double));
    m.scale = next;
    next += terms;
  }

  /* The steps are checked for each band, and not once: a look for an
     interrupt runs event handlers, which can change the rounding mode. */
  RWS_BOUND(RWS_ROOM(next) >= RWS_PRODUCT_WORK * sizeof(double));
  size_t band = band_rows(columns, terms);
  for (size_t first = 0; first < rows; first += band) {
    size_t count = rows - first < band ? rows - first : band;
    RWS_NEED_EXACT(r, rws_product_rows(&m, first, count, data + first, rows, next));

    /* a step on an element takes about as long as a byte of a block */
    r->unpolled += count * columns * terms;
    rws_reader_poll(r);
  }
  UNPROTECT(1);

  uint64_t expected;
  rws_get_bytes(r, &expected, sizeof(expected));
  if (rws_hash_bytes(data, rows * columns * sizeof(double)) != expected)
    rws_not_restored(r, "a matrix product");
}

/* ---- writer ---- */

/* A shorter matrix has too little to save. */
#define MIN_ROWS RWS_KEY_MIN_ROWS

/* The rows that a candidate is first tried on, and the columns of those
   that are computed before the others: each row takes a step for every
   element of the factor, and a matrix that is not the product differs
   from it in nearly every element. */
#define SAMPLE_ROWS 16
#define SAMPLE_COLUMNS 2

/* Factors that are tried for one source, sources that have a factor to
   try, and vectors of the list that are tried as a center or a scale:
   prcomp() keeps both behind its standard deviations, which are as many
   where the data has no more columns than rows. */
#define FACTOR_TRIES 3
#define SOURCE_TRIES 4
#define TABLE_TRIES 4

/* A NaN that a replay gives has whatever sign and payload the processor
   makes, so it is never taken for the one that was stored. */
RWS_TAKES(replayed, n) RWS_TAKES(stored, n)
static bool same_doubles(const double* replayed, const double* stored, size_t n)
{
  if (memcmp(replayed, stored, n * sizeof(double)) != 0)
    return false;

  for (size_t i = 0; i < n; i++) {
    if (isnan(replayed[i]))
      return false;
  }
  return true;
}

/* The rows that same_rows() takes at once, and the space it computes
   them in, which is the writer's until the next trial of anything asks
   for it: measuring blocks does. */
static double* trial_space(rws_writer* w, size_t columns)
{
  return rws_writer_scratch(w, (band_rows(columns, 0) * columns + RWS_PRODUCT_WORK) * sizeof(double));
}

/* Whether rows 'first' to 'first + count' of the first 'columns' columns
   of the product are those of the matrix: at most a band of them. */
static bool same_rows(
  rws_writer* w,
  const rws_product* m,
  size_t columns,
  const double* data,
  size_t first,
  size_t count
) {
  rws_product part = *m;
  part.columns = columns;
  double* space = trial_space(w, columns);
  double* work = space + count * columns;
  if (!rws_product_rows(&part, first, count, space, count, work))
    return false;

  for (size_t j = 0; j < columns; j++) {
    if (!same_doubles(space + j * count, data + j * m->rows + first, count))
      return false;
  }
  return true;
}

/* The double vectors of 'n' elements that the list being written has
   written already: at most 'limit' of them, in order. What a product
   carries is then a copy of what the file holds, and of nothing that a
   wrapper kept out of it: a vector whose class has a wrapper was written
   as what that returned, and one that is yet to be written can still get
   a wrapper. prcomp() and princomp() return their scores last.

   A list that is ALTREP could run code to show its elements, and so could
   such an element, unless it is a wrapper of R's: princomp() returns its
   loadings in one. */
RWS_TAKES(found, limit) RWS_RETURNS_AT_MOST(limit)
static unsigned siblings(rws_writer* w, const double* data, size_t n, const double** found, unsigned limit)
{
  if (w->filling == NULL || ALTREP(w->filling->list) || XLENGTH(w->filling->list) > RWS_PRODUCT_LIST)
    return 0;

  SEXP list = w->filling->list;
  const SEXP* items = DATAPTR_RO(list);
  unsigned count = 0;
  for (R_xlen_t i = 0; i < w->filling->written && count < limit; i++) {
    SEXP item = rws_plain_data(items[i]);
    if (item == NULL || TYPEOF(item) != REALSXP || (size_t) XLENGTH(item) != n ||
        rws_has_class_wrapper(w, items[i], true))
      continue;

    const double* values = DATAPTR_RO(item);
    if (values != data)
      found[count++] = values;
  }
  return count;
}

/* What a candidate takes besides its source. */
typedef struct candidate {
  const double* factor;
  int slot; /* of the factor, or -1 */
} candidate;

/*
 * The factors that 'source' could have been multiplied by: the keys of the
 * history that have as many elements, newest first, and then the vectors
 * of the list being written that do, which the product has to carry. A
 * rotation is written just before its scores, and is a key unless it is
 * too short for one. A square matrix can be its own factor.
 */
RWS_TAKES(found, FACTOR_TRIES) RWS_RETURNS_AT_MOST(FACTOR_TRIES)
static unsigned factors(
  rws_writer* w,
  const rws_source* source,
  const double* data,
  size_t size,
  candidate* found
) {
  const rws_derived* h = w->histories.derived;
  unsigned count = 0;
  for (unsigned k = 0; k < h->kept && count < FACTOR_TRIES; k++) {
    const rws_source* key = &h->keys[k];
    if (key->width == 8 && whole_key(key) && key->rows == size)
      found[count++] = (candidate) { (const double*) key->data, (int) k };
  }

  const double* listed[FACTOR_TRIES];
  unsigned n_listed = siblings(w, data, size, listed, FACTOR_TRIES);
  for (unsigned i = 0; i < n_listed && count < FACTOR_TRIES; i++) {
    bool known = false;
    for (unsigned j = 0; j < count; j++)
      known = known || found[j].factor == listed[i];
    if (!known)
      found[count++] = (candidate) { listed[i], -1 };
  }
  return count;
}

/* What a product writes of the terms it carries, at most. */
static size_t carried_cost(rws_writer* w, const rws_product_plan* plan)
{
  const rws_product* m = &plan->product;
  size_t cost = 0;
  if (plan->factor < 0)
    cost += rws_matrix_cost(w, (const uint8_t*) m->factor, m->terms * m->columns * 8, 8);
  if (m->center != NULL)
    cost += rws_matrix_cost(w, (const uint8_t*) m->center, m->terms * 8, 8);
  if (m->scale != NULL)
    cost += rws_matrix_cost(w, (const uint8_t*) m->scale, m->terms * 8, 8);
  return cost;
}

/* What a trial of one candidate came to. */
typedef enum trial {
  DIFFERS,    /* another candidate may still be the product */
  REPLAYS,
  LOSES       /* it takes no less than the blocks, and one that carries less may take less */
} trial;

/* What the trials have learnt of what the matrix takes as blocks: more
   than 'above', and 'exact' once they were measured whole. */
typedef struct blocks_cost {
  size_t above;
  size_t exact; /* or SIZE_MAX */
} blocks_cost;

/* Whether the blocks take more than 'cost'. They are measured with the
   predictors they would be written with, only until they are the larger,
   and not again for a candidate that an earlier measurement decides. */
static bool blocks_exceed(rws_writer* w, blocks_cost* known, const double* data, size_t n, size_t cost)
{
  if (known->exact != SIZE_MAX)
    return known->exact > cost;
  if (cost <= known->above)
    return true;

  size_t blocks = rws_payload_cost(w, (const uint8_t*) data, n * sizeof(double), 8, cost);
  if (blocks <= cost) {
    known->exact = blocks;
    return false;
  }
  known->above = cost;
  return true;
}

/*
 * Whether the matrix is the product that 'plan' names, rounded one way or
 * the other, and takes less written as one. Two columns of the first rows
 * say whether it can be, at next to no cost, and then the others of those
 * rows. The blocks are measured before the rest of the rows are computed,
 * which takes as long as reading them will. For a large product that is
 * seconds, so every band looks for an interrupt.
 */
static trial replays(
  rws_writer* w,
  rws_product_plan* plan,
  const double* data,
  const bool* exact,
  blocks_cost* blocks
) {
  rws_product* m = &plan->product;
  size_t rows = m->rows, columns = m->columns;
  size_t band = band_rows(columns, m->terms);
  size_t sample = rows < SAMPLE_ROWS ? rows : SAMPLE_ROWS;
  /* no more than a band without a look for an interrupt */
  if (sample > band)
    sample = band;
  size_t screen = columns < SAMPLE_COLUMNS ? columns : SAMPLE_COLUMNS;
  size_t cost = SIZE_MAX;

  for (int fused = 1; fused >= 0; fused--) {
    m->fused = fused != 0;
    if (!exact[fused])
      continue;

    /* before each sample, which is up to a band as well */
    rws_writer_poll(w);
    if (!same_rows(w, m, screen, data, 0, sample) || !same_rows(w, m, columns, data, 0, sample))
      continue;

    /* The terms and the hash, against the ordinary blocks. Neither
       depends on how the steps round. */
    if (cost == SIZE_MAX) {
      rws_prediction saved = rws_suspend_prediction(w);
      cost = 2 * RWS_VARINT_MAX + 4 + sizeof(uint64_t) + carried_cost(w, plan);
      w->prediction = saved;
      plan->cost = cost;
      if (!blocks_exceed(w, blocks, data, rows * columns, cost))
        return LOSES;
    }

    bool same = true;
    for (size_t first = sample; first < rows && same; first += band) {
      rws_writer_poll(w);
      size_t count = rows - first < band ? rows - first : band;
      same = same_rows(w, m, columns, data, first, count);
    }
    if (same)
      return REPLAYS;
  }
  return DIFFERS;
}

bool rws_plan_product(rws_writer* w, const double* data, size_t n, size_t rows, rws_product_plan* plan)
{
  const rws_derived* h = w->histories.derived;
  size_t columns = n / rows;
  if (!h || rows < MIN_ROWS || columns > RWS_PRODUCT_MAX_COLUMNS)
    return false;

  /* A product takes the same few bytes however large it is: one of constant
     matrices can be larger than a reader allows, and scores, which are no
     wider than their data, are not. */
  if (!rws_can_expand(w, (uint64_t) n * sizeof(double)))
    return false;

  /* Most matrices end here or in the loop below, at a key of another
     shape, before anything is computed for them. */
  bool exact[2] = { rws_qr_exact(false), rws_qr_exact(true) };
  if (!exact[0] && !exact[1])
    return false;

  blocks_cost blocks = { 0, SIZE_MAX };
  unsigned tried = 0;
  for (unsigned slot = 0; slot < h->kept && tried < SOURCE_TRIES; slot++) {
    const rws_source* source = &h->keys[slot];
    if (source->matrix_rows != rows || !whole_key(source))
      continue;

    size_t terms = source->rows / rows;
    candidate found[FACTOR_TRIES];
    unsigned n_factors = factors(w, source, data, terms * columns, found);
    if (n_factors == 0)
      continue;
    tried++;

    /* What sweep() can have taken from the source before the product: a
       center, a scale, both or neither, each a vector of the list with an
       element for each column of the source. Which vector is which, the
       first rows tell. */
    const double* tables[TABLE_TRIES + 1] = { NULL };
    unsigned n_tables = 1 + siblings(w, data, terms, tables + 1, TABLE_TRIES);

    for (unsigned f = 0; f < n_factors; f++) {
      for (unsigned choice = 0; choice < n_tables * n_tables; choice++) {
        const double* center = tables[choice / n_tables];
        const double* scale = tables[choice % n_tables];
        /* a vector is one thing only */
        if ((center != NULL && (center == scale || center == found[f].factor)) ||
            (scale != NULL && scale == found[f].factor))
          continue;

        *plan = (rws_product_plan) {
          .product = {
            .source = source->data,
            .width = source->width,
            .rows = rows,
            .terms = terms,
            .columns = columns,
            .factor = found[f].factor,
            .center = center,
            .scale = scale
          },
          .source = slot,
          .factor = found[f].slot
        };

        if (replays(w, plan, data, exact, &blocks) == REPLAYS)
          return true;
      }
    }
  }
  return false;
}

static void put_doubles(rws_writer* w, const double* data, size_t n)
{
  rws_writer_flush(w, 1);
  rws_matrix_blocks(w, (const uint8_t*) data, n * 8, 8);
}

void rws_write_product(rws_writer* w, const rws_product_plan* plan, const double* data, size_t n)
{
  const rws_product* m = &plan->product;
  const rws_derived* h = w->histories.derived;
  rws_prediction saved = rws_suspend_prediction(w);

  rws_add_feature(&w->versions, RWS_VERSION_PRODUCTS);
  if (h->keys[plan->source].bytes > h->keys[plan->source].plain ||
      (plan->factor >= 0 && h->keys[plan->factor].bytes > h->keys[plan->factor].plain))
    rws_add_feature(&w->versions, RWS_VERSION_LONG_KEYS);

  uint8_t flags = (uint8_t) ((m->fused ? RWS_PRODUCT_FUSED : 0) | (m->center ? RWS_PRODUCT_CENTER : 0) |
                             (m->scale ? RWS_PRODUCT_SCALE : 0) | (plan->factor >= 0 ? RWS_PRODUCT_FACTOR_KEY : 0));
  rws_put_varint(w, RWS_PRODUCT_MARKER);
  rws_put_varint(w, m->rows);
  rws_put_varint(w, m->columns);
  rws_put_u8(w, flags);
  rws_put_u8(w, (uint8_t) plan->source);
  rws_category(w, RWS_STAT_numeric);
  if (plan->factor >= 0)
    rws_put_u8(w, (uint8_t) plan->factor);
  else
    put_doubles(w, m->factor, m->terms * m->columns);
  if (m->center != NULL)
    put_doubles(w, m->center, m->terms);
  if (m->scale != NULL)
    put_doubles(w, m->scale, m->terms);

  uint64_t hash = rws_hash_bytes(data, n * sizeof(double));
  rws_put_bytes(w, &hash, sizeof(hash));
  rws_writer_progress(w, n * sizeof(double));
  w->prediction = saved;
}
