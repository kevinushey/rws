#include <limits.h>
#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

/*
 * How many elements ahead of the one being written to prefetch for. From
 * 8 to 32 there is nothing to choose between them, and less than 8 does
 * less for a table that has outgrown the cache.
 */
#define RWS_PREFETCH_AHEAD 8

static bool write_value(rws_writer* w, SEXP x, bool force_shared, uintptr_t name);
static bool write_held(rws_writer* w, SEXP x, bool force_shared, uintptr_t name);
static bool fit_unchanged(rws_writer* w, const rws_fit* fit, SEXP x);
static void fit_went_out(rws_writer* w, SEXP x, const void* data, size_t size);
static bool glm_unchanged(rws_writer* w, const rws_glm* fit);
static bool write_item(rws_writer* w, SEXP x, bool force_shared)
{
  return write_value(w, x, force_shared, 0);
}

static bool write_custom(rws_writer* w, SEXP x);
static void write_code(rws_writer* w, SEXP code);

/* ---- ids ---- */

/*
 * Only objects that stay reachable until the next callback may be given an
 * id: the table is keyed by address, and the address of a temporary can be
 * reused by a different object once the temporary is collected. From that
 * callback on the writer holds them; see rws_writer_track(). See
 * write_native() for the temporaries that the writer has to hold itself.
 */
static void add_object(rws_writer* w, SEXP x)
{
  if (w->n_objects == UINT32_MAX)
    rws_error("rws: too many shared objects");

  bool inserted;
  uint32_t* id = rws_table_insert(&w->table, x, &inserted);
  if (!inserted)
    rws_error("rws: internal error: object registered twice");

  *id = w->n_objects++;
}

static void register_object(rws_writer* w, SEXP x)
{
  add_object(w, x);
  rws_writer_track(w, x);
}

static bool write_ref(rws_writer* w, SEXP x)
{
  uint32_t id;
  if (!rws_table_get(&w->table, x, &id))
    return false;

  rws_put_u8(w, RWS_REF);
  rws_put_varint(w, id);
  return true;
}

/*
 * Closures, environments, wrappers and natively serialized objects take
 * their id after their children are written, because a reader can only
 * create them at that point. If a cycle led back to 'x' in the meantime
 * then 'x' has been written in full already, and all that is left to say is
 * which object it was. Returns true in that case.
 */
static bool write_postorder_marker(rws_writer* w, SEXP x, bool shared)
{
  if (!shared)
    return false;

  uint32_t id;
  if (rws_table_get(&w->table, x, &id)) {
    rws_put_u8(w, RWS_MARKER_DEFINED);
    rws_put_varint(w, id);
    return true;
  }

  /* write_value() had the writer hold 'x' before the callbacks that its
     children can make, which could have dropped it by now. */
  rws_put_u8(w, RWS_MARKER_NEW);
  add_object(w, x);
  return false;
}

/* ---- strings ---- */

/*
 * A string is written as a varint 'v':
 *
 *   v == 0   NA_STRING
 *   v odd    the string with id v >> 1
 *   v even   a new string, which takes the next string id; with
 *            u = (v >> 1) - 1, its encoding is u & 3 and u >> 2 bytes follow
 *
 * R keeps one CHARSXP per distinct string, so going by address writes each
 * distinct string once, and a reader creates it once.
 */

/* What a string that is new to the stream starts with, ahead of its bytes. */
static uint64_t string_header(SEXP string)
{
  /* A string with no mark is in the native encoding of this session,
     which the header names. It is written as it is, as R's serialization
     writes it: it need not be valid in that encoding, and a reader in a
     session with the same encoding must get the same bytes. */
  unsigned encoding;
  switch (Rf_getCharCE(string)) {
  case CE_UTF8:
    encoding = RWS_ENC_UTF8;
    break;
  case CE_LATIN1:
    encoding = RWS_ENC_LATIN1;
    break;
  case CE_BYTES:
    encoding = RWS_ENC_BYTES;
    break;
  default:
    encoding = RWS_ENC_NATIVE;
    break;
  }

  return ((((uint64_t) LENGTH(string) << 2) | encoding) + 1) << 1;
}

/* Write a string that rws_table_insert() has just added, with 'id' where
   the table keeps its id. */
static void write_new_string(rws_writer* w, SEXP string, uint32_t* id)
{
  if (w->n_strings == UINT32_MAX)
    rws_error("rws: too many distinct strings");
  *id = w->n_strings++;
  rws_writer_track_string(w, string);

  rws_put_varint(w, string_header(string));
  rws_put_bytes(w, CHAR(string), (size_t) LENGTH(string));
}

static void write_string(rws_writer* w, SEXP string)
{
  if (string == NA_STRING) {
    rws_put_varint(w, 0);
    return;
  }

  bool inserted;
  uint32_t* id = rws_table_insert(&w->table, string, &inserted);
  if (inserted)
    write_new_string(w, string, id);
  else
    rws_put_varint(w, ((uint64_t) *id << 1) | 1);
}

/* ---- attributes ---- */

/* R writes the bit even when the spare capacity is gone, for instance
   after a round trip through R's own serialization. */
static bool keep_growable_bit(SEXP x)
{
  return rws_serializes_growable() && rws_vector_type(TYPEOF(x)) && rws_growable(x);
}

static void write_symbol(rws_writer* w, SEXP x)
{
  uint32_t id;
  if (rws_table_get(&w->table, x, &id)) {
    rws_put_u8(w, RWS_REF);
    rws_put_varint(w, id);
  } else {
    rws_put_u8(w, RWS_SYMBOL | RWS_FLAG_SHARED);
    register_object(w, x);
    write_string(w, PRINTNAME(x));
  }
}

/* Reading even the length of an ALTREP vector can run package code.
   This applies to metadata inspected before writing the vector itself. */
static void before_altrep_access(rws_writer* w, SEXP x)
{
  if (ALTREP(x))
    rws_writer_before_callback(w);
}

/* Unlike Rf_getAttrib(), looking up an attribute this way does not
   mark its value as shared and change how it is written. */
static SEXP find_attribute(SEXP name, SEXP value, void* data)
{
  return name == data ? value : NULL;
}

static SEXP inspect_attribute(rws_writer* w, SEXP x, SEXP name)
{
  SEXP value = rws_map_attributes(x, find_attribute, name);
  if (value != NULL)
    before_altrep_access(w, value);
  return value;
}

/* Wrappers select by the class attribute, which slot<-(check = FALSE)
   can attach without setting the object bit (#518). */
static bool maybe_wrapped(rws_writer* w, SEXP x)
{
  if (w->wrappers == NULL)
    return false;
  return Rf_isObject(x) || rws_map_attributes(x, find_attribute, R_ClassSymbol) != NULL;
}

typedef struct attribute_writer {
  rws_writer* w;
  bool class_sets_object;
} attribute_writer;

/* Preserve the stored order and values even when R would no longer
   accept them through an attribute setter. */
static SEXP write_attribute(SEXP name, SEXP value, void* data)
{
  attribute_writer* state = data;
  if (name == R_ClassSymbol) {
    before_altrep_access(state->w, value);
    state->class_sets_object = rws_class_sets_object(value);
  }

  write_symbol(state->w, name);
  write_item(state->w, value, false);
  return NULL;
}

static void write_attributes(rws_writer* w, SEXP x)
{
  attribute_writer state = { w, false };
  rws_map_attributes(x, write_attribute, &state);

  /* R can keep the object bit when subassignment drops the class.
     Only write what setting the attributes will not restore. */
  uint8_t end = RWS_NULL;
  if (keep_growable_bit(x))
    end |= RWS_NULL_GROWABLE;
  if ((Rf_isObject(x) != 0) != state.class_sets_object)
    end |= RWS_NULL_INVERT_OBJECT;
  rws_put_u8(w, end);
}

/* ---- vectors ---- */

/* Sample nine words from the first through the last, even for a raw
   vector whose length is not a multiple of eight. A match only tells
   us which vector to compare in full. */
RWS_TAKES(data, size) RWS_REQUIRES(size >= 8)
static uint64_t payload_sample(const uint8_t* data, size_t size)
{
  uint64_t hash = 0;
  for (size_t i = 0; i <= 8; i++) {
    uint64_t word;
    memcpy(&word, data + i * (size - 8) / 8, 8);
    hash = (hash ^ word) * UINT64_C(0x9e3779b97f4a7c15);
  }
  return hash;
}

/*
 * Whether the extents in 'dim' can be read here, with INTEGER_ELT(). R
 * keeps a range given as dimensions as a compact sequence, whose elements
 * come without allocating or calling R, expanded or not (#394). Other
 * ALTREP classes could run package code. The serializer still writes the
 * attributes as supplied, including any nonstandard shape.
 */
static bool readable_dim(SEXP dim)
{
  if (dim == NULL || TYPEOF(dim) != INTSXP)
    return false;
  if (!ALTREP(dim))
    return true;

  if (rws_altrep_class_package(dim) != Rf_install("base") ||
      rws_altrep_class_name(dim) != Rf_install("compact_intseq"))
    return false;

  RWS_TRUSTED_PLAIN(dim, "R's own sequences run no code of a package");
  return true;
}

static uint32_t matrix_rows(SEXP dim, size_t n)
{
  if (!readable_dim(dim) || XLENGTH(dim) != 2)
    return 0;

  int rows = INTEGER_ELT(dim, 0), columns = INTEGER_ELT(dim, 1);
  if (rows < 2 || columns < 2 || (uint64_t) rows * columns != n)
    return 0;
  return (uint32_t) rows;
}

/* The columns of a vector: those of a matrix, which diff() can leave with
   just one row, or one. */
static size_t vector_columns(SEXP dim, size_t n)
{
  if (!readable_dim(dim) || XLENGTH(dim) != 2)
    return 1;

  int rows = INTEGER_ELT(dim, 0), columns = INTEGER_ELT(dim, 1);
  return rows > 0 && columns > 0 && (uint64_t) rows * columns == n ? (size_t) columns : 1;
}

/* The distance between neighbours along each later dimension of an
   array, up to the first that leaves no neighbour within a block. */
static rws_float32_strides float32_strides(SEXP dim, size_t n)
{
  rws_float32_strides strides = { { 0 }, 0 };
  if (!readable_dim(dim) || XLENGTH(dim) < 2)
    return strides;

  uint64_t product = 1;
  for (R_xlen_t j = 0; j < XLENGTH(dim); j++) {
    int extent = INTEGER_ELT(dim, j);
    if (extent < 0)
      return strides;
    product *= (uint64_t) extent;
  }
  if (product != n)
    return strides;

  uint64_t stride = 1;
  for (R_xlen_t j = 0; j + 1 < XLENGTH(dim) && strides.count < RWS_FLOAT32_MAX_STRIDES; j++) {
    stride *= (uint64_t) INTEGER_ELT(dim, j);
    if (stride >= RWS_BLOCK_SIZE / 8)
      break;
    if (stride >= 2 && (strides.count == 0 || stride != strides.strides[strides.count - 1]))
      strides.strides[strides.count++] = (uint32_t) stride;
  }
  return strides;
}

/* What scale() left in an attribute of its result: a double for each column. */
static const double* column_table(SEXP x, const char* name, size_t columns)
{
  SEXP value = rws_map_attributes(x, find_attribute, Rf_install(name));
  if (value == NULL || TYPEOF(value) != REALSXP || ALTREP(value) || (size_t) XLENGTH(value) != columns)
    return NULL;

  return DATAPTR_RO(value);
}

/* The shape of an array of 'n' doubles, for rws_find_recycled(). An
   array of more dimensions than that looks along has none. */
static rws_array array_shape(SEXP x, SEXP dim, size_t n)
{
  rws_array shape = { { 0 }, 0, NULL, NULL };
  if (!readable_dim(dim) || XLENGTH(dim) < 2 || XLENGTH(dim) > RWS_RECYCLED_EXTENTS)
    return shape;

  uint64_t product = 1;
  for (R_xlen_t j = 0; j < XLENGTH(dim); j++) {
    int extent = INTEGER_ELT(dim, j);
    if (extent < 1)
      return shape;
    shape.extents[j] = (size_t) extent;
    product *= (uint64_t) extent;
  }
  if (product != n)
    return shape;

  shape.n_extents = (unsigned) XLENGTH(dim);
  if (shape.n_extents == 2) {
    shape.center = column_table(x, "scaled:center", shape.extents[1]);
    shape.scale = column_table(x, "scaled:scale", shape.extents[1]);
  }
  return shape;
}

static void write_payload_reference(rws_writer* w, unsigned slot, size_t size, uint32_t rows)
{
  if (rows)
    rws_add_feature(&w->versions, RWS_VERSION_TRANSPOSE);
  else
    w->flags |= RWS_HEADER_PAYLOADS;
  rws_put_varint(w, rows ? RWS_TRANSPOSE_MARKER : RWS_PAYLOAD_MARKER);
  rws_put_u8(w, (uint8_t) slot);
  if (rows)
    rws_put_varint(w, rows);
  rws_writer_progress(w, size);
}

/* The bytes of an element of a payload of 'kind' that can be referred to. */
static size_t payload_width(uint8_t kind)
{
  return kind == RWS_LGL || kind == RWS_INT ? 4 : kind == RWS_REAL ? 8 : kind == RWS_CPLX ? 16 : 1;
}

/* The data pointer was needed for writing in any case. Never ask R to
   compare objects, force promises, or materialize another vector here. */
/* The slot of an earlier payload with the same bytes, or -1. */
RWS_TAKES(data, size) RWS_REQUIRES(size >= 8)
static int find_payload(const rws_payloads* cache, uint8_t kind, const uint8_t* data, size_t size, uint64_t* hash)
{
  bool sample = cache->sampled;
  *hash = sample ? payload_sample(data, size) : rws_hash_bytes(data, size);
  for (unsigned i = 0; i < cache->count; i++) {
    unsigned slot = (cache->next + RWS_PAYLOAD_SLOTS - 1 - i) % RWS_PAYLOAD_SLOTS;
    const rws_payload* entry = &cache->slots[slot];
    if (entry->size != size || entry->kind != kind || entry->hash != *hash)
      continue;

    /* Many sparse columns can agree on every sample. A sampled search
       spends at most one full comparison, on the most recent candidate. */
    if (memcmp(data, entry->data, size) != 0) {
      if (sample)
        break;
      continue;
    }
    return (int) slot;
  }
  return -1;
}

RWS_TAKES(data, size) RWS_REQUIRES(size >= 8)
static bool payload_reference(
  rws_writer* w,
  uint8_t kind,
  const uint8_t* data,
  size_t size,
  uint32_t rows,
  uint64_t* hash
)
{
  const rws_payloads* cache = &w->histories.payloads;
  int slot = find_payload(cache, kind, data, size, hash);
  uint32_t transposed = 0;
  if (slot < 0 && rows && w->policy.try_transpose) {
    slot = rws_find_transpose(cache, kind, data, size, rows);
    transposed = rows;
  }
  if (slot < 0)
    return false;

  rws_remember_reference(&w->histories, kind, data, size, NULL);
  /* a caller keeps only the storage of a literal: see write_integers() */
  rws_remember_context(&w->histories, kind, data, size / payload_width(kind), false, NULL);

  write_payload_reference(w, (unsigned) slot, size, transposed);
  return true;
}

/* What the blocks of a vector of 'rows' numbers can be predicted from. */
void rws_predict_literal(rws_writer* w, size_t rows)
{
  rws_prediction* p = &w->prediction;
  p->key_rows = w->histories.predict ? rows : 0;
  p->column_rows = w->histories.transform ? rows : 0;
  p->derived_rows = w->histories.derive ? rows : 0;
}

static void begin_literal(rws_writer* w, uint8_t kind, size_t rows)
{
  if (kind == RWS_INT || kind == RWS_REAL)
    rws_predict_literal(w, rows);
}

static void finish_literal(rws_writer* w)
{
  memset(&w->prediction, 0, sizeof(w->prediction));
  rws_category(w, RWS_STAT_metadata);
}

typedef struct atomic_vector {
  size_t n RWS_AT_MOST(R_XLEN_T_MAX);
  size_t size; /* bytes, including both halves of complex elements */
  const void* data RWS_HAS(size);
  unsigned width RWS_AT_MOST(16) RWS_WHERE(n * width <= size); /* for block compression */
  uint8_t kind;
  uint32_t rows;
  const rws_fit* fit; /* the list that this is the effects or the residuals of, or NULL */
  bool residuals;
  rws_glm* glm;       /* the list that this is a vector to compute of, or NULL */
} atomic_vector;

/* QR and context trials keep their plans in the writer while a dictionary
   tries to beat them, and a product keeps its own in plan_literal(). A
   selection, dictionary or mask wins outright. */
typedef union literal_plan {
  rws_selection_plan selection;
  rws_product_plan product;
  rws_matrix_plan matrix;
  int mask;
} literal_plan;

static bool takes_from_replay(rws_writer* w, const double* qr, size_t rows, size_t columns);
static size_t most_spared(rws_writer* w, const double* qr, size_t rows);
static bool replay_spares(rws_writer* w, const double* qr, size_t rows, size_t bytes);

/* The search for the scalars of a narrower matrix takes less time than a
   dictionary of its rows does. */
#define SEARCH_MIN_COLUMNS 8

/*
 * rws_plan_qr() for a matrix that may not be one of QR. Its search can take
 * a hundred times as long as everything else that is done for a fit, and
 * for nothing where the fit is to a factor of many levels: that matrix has
 * few different rows, and a replay writes the first p of them and a scalar
 * for every pair of columns (#676). So a dictionary of few rows is planned
 * before the search, which then ends once the replay cannot win.
 *
 * '*tried' says whether the dictionary was planned, and '*dictionary'
 * whether it beats the ordinary blocks. Its plan is then in the working
 * space, and the search takes another.
 */
RWS_TAKES(data, 8 * n) RWS_REQUIRES(rows > 0 && rows <= R_XLEN_T_MAX)
RWS_TAKES(tried, 1) RWS_TAKES(dictionary, 1)
static size_t plan_replay(
  rws_writer* w,
  const void* data,
  size_t n,
  size_t rows,
  size_t* cost,
  rws_matrix_plan* plan,
  bool* tried,
  bool* dictionary
) {
  if (!rws_begin_qr(w, data, n, rows))
    return SIZE_MAX;

  size_t rival = SIZE_MAX;
  *tried = w->policy.try_matrix_rows && n / rows >= SEARCH_MIN_COLUMNS &&
    rws_few_rows(data, n, rows, sizeof(double));
  if (*tried) {
    *dictionary = rws_plan_matrix(w, data, n, sizeof(double), rows, cost, false, SIZE_MAX, plan);
    if (*dictionary)
      rival = plan->size;
    else if (*cost > 0)
      rival = *cost;
  }

  if (*dictionary)
    rws_writer_swap_scratch(w);

  /* the vectors that only a replay gives are for it to win with (#666) */
  if (*dictionary && takes_from_replay(w, data, rows, n / rows))
    rival += most_spared(w, data, rows);
  size_t replay = SIZE_MAX;
  if (rws_least_qr(w, data, n, rows, rival) <= rival)
    replay = rws_plan_qr(w, data, n, rows, rival, cost);

  if (*dictionary)
    rws_writer_swap_scratch(w);

  /* a dictionary has only the replay to beat then, and not the blocks */
  if (replay != SIZE_MAX)
    *cost = 0;
  return replay;
}

/* '*size' is the size of the layout, or no less than it for a mask, or
   zero if the trials left it unmeasured or need a matrix. */
static rws_layout plan_literal(
  rws_writer* w,
  const atomic_vector* v,
  bool column,
  bool selects,
  literal_plan* plan,
  size_t* size
) {
  const void* data = v->data;
  size_t n = v->n, rows = v->rows;
  unsigned width = v->width;
  *size = 0;

  /* What a replay takes is known, so the blocks are measured only as far
     as that: a vector of one value takes less. */
  if (v->fit != NULL) {
    size_t replay = rws_fit_size(w, v->fit, v->residuals);
    if (rws_payload_cost(w, data, v->size, width, replay) > replay)
      return RWS_LAYOUT_FIT;
  }

  if (v->glm != NULL && rws_plan_glm(w, v->glm, data, n) != SIZE_MAX)
    return RWS_LAYOUT_GLM;

  if (selects && rws_plan_selection(w, data, n, width, rows, &plan->selection))
    return RWS_LAYOUT_SELECTION;

  /* A losing trial leaves the full cost of ordinary blocks in 'cost'
     if it measured them all. A rival must be beaten as well: a product
     that carries its factor can take more than a dictionary of the few
     rows that its matrix has. */
  size_t cost = 0;
  size_t replay = SIZE_MAX;
  rws_product_plan product;
  bool multiplied = rows && v->kind == RWS_REAL && w->policy.try_products &&
    rws_plan_product(w, data, n, rows, &product);
  bool tried = false, dictionary = false;
  if (multiplied)
    replay = product.cost;
  else if (rows && v->kind == RWS_REAL && w->policy.try_qr)
    replay = plan_replay(w, data, n, rows, &cost, &plan->matrix, &tried, &dictionary);

  /* A wide layout competes with the literal or with a product, and is
     no shape that a QR matrix has. A matrix that skips or loses that
     trial can still use a row dictionary. */
  if (rows && w->policy.try_matrix_rows) {
    if ((multiplied || replay == SIZE_MAX) && rws_plan_wide(w, data, n, width, rows, &cost, replay))
      return RWS_LAYOUT_WIDE;

    /* With many different rows the index alone seldom beats a QR
       replay under one bit a row (#833). From eight columns on,
       plan_replay() already sampled the rows and tried a dictionary
       if there were few. */
    bool skip = !multiplied && replay <= (rows - 1) / 8 &&
      (n / rows >= SEARCH_MIN_COLUMNS ? !tried : !rws_few_rows(data, n, rows, width));

    /* One that lost to the blocks can still beat the replay: balanced
       mode asks less of a dictionary that has a rival. */
    if (dictionary)
      dictionary = plan->matrix.size < replay;
    else if (!skip && (!tried || (replay != SIZE_MAX && w->policy.try_matrix_rows == RWS_SAMPLE)))
      dictionary = rws_plan_matrix(w, data, n, width, rows, &cost, false, replay, &plan->matrix);

    /* A fit to factors has few different rows, and a dictionary of them
       can take a little less than the replay does. The vectors that only
       the replay gives can then cost far more than that (#666). */
    if (dictionary && !multiplied && replay != SIZE_MAX && takes_from_replay(w, data, rows, n / rows)) {
      rws_writer_swap_scratch(w);
      bool spares = rws_keep_planned_qr(w, data, n, rows) &&
        replay_spares(w, data, rows, replay - plan->matrix.size);
      rws_writer_swap_scratch(w);
      if (spares)
        return RWS_LAYOUT_QR;
    }
    if (dictionary)
      return RWS_LAYOUT_MATRIX;
  }

  /* Before contexts, which measure the blocks of a column that no layout
     has tried. Balanced mode turns most matrices away unmeasured. */
  bool lost = cost > 0 || (rows >= RWS_MATRIX_MIN_ROWS && n / rows <= RWS_MATRIX_MAX_COLUMNS);
  size_t coded = SIZE_MAX;
  if (column && !rows && v->kind != RWS_CPLX && v->kind != RWS_RAW)
    coded = rws_plan_contexts(w, data, n, width, v->kind, &cost);

  /* Values that repeat far apart can use a one-column dictionary even
     after a losing trial on the original matrix (#404). */
  size_t rival = replay < coded ? replay : coded;
  if (w->policy.try_matrix_rows && n >= RWS_MATRIX_MIN_ROWS && (v->kind == RWS_REAL || v->kind == RWS_INT) &&
      rws_plan_matrix(w, data, n, width, n, &cost, lost, rival, &plan->matrix)) {
    *size = plan->matrix.size;
    return RWS_LAYOUT_MATRIX;
  }

  if (multiplied) {
    plan->product = product;
    return RWS_LAYOUT_PRODUCT;
  }
  if (replay != SIZE_MAX)
    return RWS_LAYOUT_QR;
  *size = coded != SIZE_MAX ? coded : cost;
  if (w->policy.try_masks) {
    size_t literal = coded != SIZE_MAX ? coded - rws_planned_margin(w) : cost;
    plan->mask = rws_plan_mask(w, data, n, v->kind, literal, coded != SIZE_MAX);
    if (plan->mask >= 0)
      return RWS_LAYOUT_MASK;
  }
  return coded != SIZE_MAX ? RWS_LAYOUT_CONTEXT : RWS_LAYOUT_LITERAL;
}

/* What plan_literal() chose. Its plan is in the writer's buffers, and the
   blocks of a literal are kept if they were measured: write nothing else
   in between that uses either. */
static void write_planned(rws_writer* w, const atomic_vector* v, rws_layout layout, const literal_plan* plan, SEXP tables)
{
  if (layout == RWS_LAYOUT_LITERAL || layout == RWS_LAYOUT_CONTEXT)
    rws_keep_planned_mask(w);

  /* blocks that will not be written need not take memory meanwhile */
  if (layout != RWS_LAYOUT_LITERAL || !w->measured.complete)
    rws_forget_measured(w);
  if (layout != RWS_LAYOUT_MATRIX && layout != RWS_LAYOUT_WIDE && layout != RWS_LAYOUT_MASK)
    rws_forget_parts(w);

  switch (layout) {
  case RWS_LAYOUT_SELECTION:
    rws_write_selection(w, &plan->selection, v->n, v->width);
    break;
  case RWS_LAYOUT_WIDE:
    rws_write_wide(w, v->data, v->n, v->width, v->rows);
    break;
  case RWS_LAYOUT_MATRIX:
    rws_write_matrix(w, v->data, v->n, v->width, &plan->matrix);
    break;
  case RWS_LAYOUT_QR:
    rws_write_qr(w, v->data, v->n, v->rows);
    break;
  case RWS_LAYOUT_FIT:
    rws_write_fit(w, v->fit, v->residuals, v->data, v->n);
    break;
  case RWS_LAYOUT_GLM:
    rws_write_glm(w, v->glm, v->data, v->n);
    break;
  case RWS_LAYOUT_PREDICTION:
    rws_write_prediction(w, v->data, v->n);
    break;
  case RWS_LAYOUT_PRODUCT:
    rws_write_product(w, &plan->product, v->data, v->n);
    break;
  case RWS_LAYOUT_MASK:
    rws_write_masked(w, v->data, v->width, plan->mask);
    break;
  case RWS_LAYOUT_CONTEXT:
    rws_write_contexts(w, v->data, v->width);
    break;
  case RWS_LAYOUT_LITERAL:
    rws_write_recycled(w, tables, v->n);
    rws_category(w, v->width == 1 ? RWS_STAT_raw : RWS_STAT_numeric);
    rws_put_payload(w, v->data, v->size, v->width, v->kind);
    break;
  case RWS_LAYOUT_REFERENCE:
  case RWS_LAYOUT_TRANSPOSE:
  case RWS_LAYOUT_ROW_MAP:
    rws_error("rws: internal error: unexpected reference in a literal");
  }
  rws_forget_measured(w);
}

/* Returns the size of what it wrote, or zero for a layout that leaves it
   unmeasured. */
static size_t write_blocks(rws_writer* w, const atomic_vector* v, bool column, bool selects, SEXP tables)
{
  literal_plan plan;
  size_t size = 0;
  rws_measure_literal(w, v->data, v->size);
  /* Only actual double columns can be predictions. write_digits() calls
     plan_literal() on synthetic numbers while it owns the plan buffer
     for the positions of repeated strings. */
  rws_layout layout;
  if (column && !v->rows && v->kind == RWS_REAL && w->n_coefficients && rws_plan_prediction(w, v->data, v->n)) {
    layout = RWS_LAYOUT_PREDICTION;
  } else {
    RWS_TRUSTED("nothing takes the space of a plan that has won");
    layout = plan_literal(w, v, column, selects, &plan, &size);
  }
  write_planned(w, v, layout, &plan, tables);
  return layout == RWS_LAYOUT_LITERAL ? w->payload_size : size;
}

/*
 * Vectors of a few KiB that went out lately. Each has blocks of its own and
 * is too short for a payload slot, so a copy of one would be written in
 * full. Shorter vectors go into the writer's buffer, where Zstandard finds
 * those that repeat within a block, and so can copies of these (#677). A
 * reader takes a vector from whichever blocks have its bytes, and has the
 * same histories after it either way.
 *
 * The first copy in the buffer can take several times what it does in
 * blocks of its own, which suit numbers better, and pays only if others
 * join it before the buffer goes out. Any other vector with blocks of its
 * own cuts the buffer short. So a copy starts there only once as many as
 * would take that much on their own have gone out with no such cut in
 * between, and after twice as many each time that too few join it.
 *
 * All this decides is where bytes go that are written in full. A mistake
 * here costs some of the savings, and nothing else.
 */
#define REPEAT_SLOTS (RWS_BLOCK_SIZE / RWS_FILTER_MIN_SIZE)
#define REPEAT_MOST_COPIES 4 /* to make up for the one that starts in the buffer */

typedef struct repeated_vector {
  size_t size RWS_AT_MOST(RWS_PAYLOAD_MIN);
  const void* data RWS_POINTS_INSIDE RWS_HAS(size); /* borrowed from the first until a callback */
  size_t alone;     /* what the first took in blocks of its own, or zero if copies keep to those */
  size_t shared;    /* what one takes in the buffer that no other joins, or zero if not known to */
  unsigned wasted;  /* how many in a row started there that too few joined */
  size_t at;        /* where in the buffer the last copy started that others can join */
  size_t joined;    /* how many are there with it, or zero before the first */
  uint64_t cuts;    /* made by other vectors when the last one went out */
  size_t count;     /* how many have gone out since the last such cut */
  size_t seen;      /* how many have gone out in all */
} repeated_vector;

typedef struct rws_repeats {
  uint64_t hashes[REPEAT_SLOTS]; /* apart from the rest, as every search reads them */
  repeated_vector vectors[REPEAT_SLOTS];
  unsigned next RWS_AT_MOST(REPEAT_SLOTS - 1);
  unsigned pending;  /* the newest slots, whose data is still borrowed */
  uint64_t own_cuts; /* those of the writer's cuts made for copies that can share */
  uint8_t snapshots[REPEAT_SLOTS][RWS_PAYLOAD_MIN];
} rws_repeats;

void rws_snapshot_repeats(rws_writer* w)
{
  rws_repeats* repeats = w->repeats;
  if (repeats == NULL)
    return;

  for (; repeats->pending != 0; repeats->pending--) {
    unsigned slot = (repeats->next + REPEAT_SLOTS - repeats->pending) % REPEAT_SLOTS;
    repeated_vector* vector = &repeats->vectors[slot];
    memcpy(repeats->snapshots[slot], vector->data, vector->size);
    vector->data = repeats->snapshots[slot];
    w->histories.copied += vector->size;
  }
}

/* Leaves out what the mode already repeats for a few bytes in blocks of
   its own: numbers through derived columns, and the logical columns of a
   table through contexts. */
static bool can_repeat(const rws_writer* w, const atomic_vector* v, bool column)
{
  bool number = v->kind == RWS_INT || v->kind == RWS_REAL;
  bool derived = w->histories.derive && number && v->n >= RWS_KEY_MIN_ROWS;
  bool coded = w->policy.try_contexts && column && v->kind == RWS_LGL && v->n >= RWS_CONTEXT_MIN_ROWS;
  return w->histories.payloads.enabled && !derived && !coded && rws_is_element_width(v->width) &&
         v->size >= RWS_FILTER_MIN_SIZE && v->size < RWS_PAYLOAD_MIN;
}

/* The vector with the same bytes, or a new one, which none was seen of. As in
   a sampled search of the payloads, one candidate at most is compared in
   full. */
RWS_TAKES(data, size) RWS_REQUIRES(size >= 8 && size <= RWS_PAYLOAD_MIN)
RWS_LENDS_TO(w) static repeated_vector* find_repeated(rws_writer* w, const void* data, size_t size)
{
  if (w->repeats == NULL) {
    w->repeats = calloc(1, sizeof(rws_repeats));
    if (w->repeats == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }

  rws_repeats* repeats = w->repeats;
  uint64_t hash = payload_sample(data, size);
  for (unsigned i = 1; i <= REPEAT_SLOTS; i++) {
    unsigned slot = (repeats->next + REPEAT_SLOTS - i) % REPEAT_SLOTS;
    repeated_vector* vector = &repeats->vectors[slot];
    if (repeats->hashes[slot] != hash || vector->size != size)
      continue;
    if (memcmp(vector->data, data, size) != 0)
      break;
    return vector;
  }

  unsigned slot = repeats->next;
  repeats->next = (slot + 1) % REPEAT_SLOTS;
  if (repeats->pending < REPEAT_SLOTS)
    repeats->pending++;
  repeats->hashes[slot] = hash;
  repeats->vectors[slot] = (repeated_vector) { .size = size, .data = data };
  return &repeats->vectors[slot];
}

/* Whether the buffer still has the last copy that started there, and room
   for another: without it, the buffer goes out ahead of that one. */
static bool joins_copy(const rws_writer* w, const repeated_vector* vector, const void* data)
{
  size_t size = vector->size;
  return vector->joined != 0 && w->capacity - w->size >= RWS_VARINT_MAX + size &&
         vector->at + size <= w->size && memcmp(w->buffer + vector->at, data, size) == 0;
}

/* One that hardly compresses takes about as much anywhere. For any other, a
   pair is not worth finding out. The third in all is measured, whatever went
   out in between, as two that alternate cut each other off until then. One
   that packs so well that it takes many copies to make up for the first
   saves little, and could lose most of that where they end soon after. */
static void measure_shared(rws_writer* w, repeated_vector* vector, const void* data)
{
  if (vector->shared != 0 || vector->alone == 0)
    return;

  if (vector->alone + vector->alone / 8 >= vector->size)
    vector->shared = vector->alone;
  else if (vector->seen >= 2) {
    size_t limit = REPEAT_MOST_COPIES * vector->alone;
    size_t cost = rws_binary_cost(w, data, vector->size, limit);
    if (cost <= limit)
      vector->shared = cost;
    else
      vector->alone = 0;
  }
}

static bool starts_copy(repeated_vector* vector)
{
  if (vector->shared == 0)
    return false;

  /* Where more goes out between two copies than a block has room for, none
     can join the last one though nothing cut the buffer short. */
  if (vector->joined != 0) {
    bool paid = vector->joined > 1 && vector->joined * vector->alone >= vector->shared;
    vector->wasted = paid ? 0 : vector->wasted + 1;
  }
  return vector->count * vector->alone >= vector->shared << vector->wasted;
}

static void write_literal(rws_writer* w, const atomic_vector* v, bool column, bool selects, SEXP tables)
{
  if (!can_repeat(w, v, column)) {
    write_blocks(w, v, column, selects, tables);
    return;
  }

  repeated_vector* vector = find_repeated(w, v->data, v->size);
  rws_repeats* repeats = w->repeats;
  if (vector->seen == 0) {
    vector->alone = write_blocks(w, v, column, selects, tables);
    vector->cuts = w->cuts - repeats->own_cuts;
    vector->count = vector->seen = 1;
    return;
  }

  measure_shared(w, vector, v->data);
  uint64_t before = w->cuts;
  if (vector->cuts != before - repeats->own_cuts)
    vector->count = 0;

  bool joins = joins_copy(w, vector, v->data);
  if (joins || starts_copy(vector)) {
    rws_put_varint(w, v->n);
    rws_category(w, RWS_STAT_numeric);
    /* as single bytes, which share a block whatever their number */
    rws_put_payload(w, v->data, v->size, 1, v->kind);
    if (!joins) {
      vector->at = w->size - v->size;
      vector->joined = 0;
    }
    vector->joined++;
  } else {
    vector->joined = 0;
    write_blocks(w, v, column, selects, tables);
  }

  /* Until it is known to share, it cuts the buffer short like any other.
     From then on none of its cuts count, not even where it goes out alone
     after one: two that alternate would hold each other up for good. */
  if (vector->shared != 0)
    repeats->own_cuts += w->cuts - before;
  vector->cuts = w->cuts - repeats->own_cuts;
  vector->count++;
  vector->seen++;
}

/* A shorter fit saves too little to ask a reader for the feature. */
#define FIT_MIN_ROWS 1024

/*
 * The effects and the residuals of a fit are replayed from other vectors
 * (see plan_fit()), and the fitted values and the residuals of a glm() fit
 * are computed from others (see plan_glm()), which a reader has as they
 * went out. One that went
 * out before the fit is reached can have been changed since, by R code
 * that ran in between. So each one that has an id is kept as it goes out,
 * and the next callback takes the hash of what it has, which is what it
 * went out with: see rws_writer_before_callback(). A save that runs no R
 * code takes no hash. 'size' bytes at 'data' are about to be written for
 * 'x', and nothing runs before they are.
 *
 * The factors that a QR matrix is looked up in are kept as well: see
 * code_factor(). Of strings those are the pointers, which tell which of
 * them are the same.
 */
RWS_LENDS_TO(w) static void note_fit_source(rws_writer* w, SEXP x, const void* data, size_t size)
{
  bool inserted;
  uint32_t* at = rws_table_insert(&w->fit_sources, x, &inserted);
  if (!inserted) {
    /* written again, after a callback or not */
    if (*at < w->fit_hashed)
      w->fit_kept[*at].hash = rws_hash_bytes(data, size);
    return;
  }

  *at = (uint32_t) (w->fit_sources.count - 1);
  if (w->fit_sources.count > w->fit_kept_capacity) {
    size_t capacity = w->fit_kept_capacity == 0 ? 64 : 2 * w->fit_kept_capacity;
    rws_fit_source* kept = realloc(w->fit_kept, capacity * sizeof(rws_fit_source));
    if (kept == NULL)
      rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) (capacity * sizeof(rws_fit_source)));
    w->fit_kept_capacity = capacity;
    w->fit_kept = kept;
  }
  w->fit_kept[*at] = (rws_fit_source) { x, 0 };
}

/* 'width' says what an element is made of, for compression; see rws_put_payload(). */
/*
 * 'elements' is 'x', or the vector inside 'x' if 'x' is a wrapper: asking a
 * wrapper for its data makes it copy the data it shares, as of R 4.6.2.
 */
/* Whether the data went out as a literal, whose storage later blocks can
   borrow, and not as a reference to an earlier payload. */
RWS_REQUIRES(width <= element_size) RWS_REQUIRES(element_size <= 16)
static RWS_NOINLINE bool write_atomic(
  rws_writer* w,
  SEXP x,
  SEXP elements,
  uint8_t tag,
  size_t element_size,
  unsigned width,
  uintptr_t name,
  bool column,
  bool pin_only
)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(elements);
  size_t size = (size_t) n * element_size;
  const void* data = DATAPTR_RO(elements);
  RWS_TRUSTED_BOUND(
    RWS_ROOM(data) >= size,
    "R gives a vector its XLENGTH() elements, of the size that each caller names for its type"
  );
  uint8_t kind = tag & RWS_KIND_MASK;
  /* The matrix layouts and float32 strides share one lookup of the
     dimensions. 'dim' stays NULL while the layouts are off, as it also
     decides below whether a named vector tries rws_write_rows(). */
  bool layouts = w->policy.try_matrix_rows || w->policy.try_transpose || w->policy.try_selections ||
                 w->policy.try_qr || w->policy.try_products;
  bool strides = kind == RWS_REAL && w->policy.try_float32_strides;
  bool recycles = kind == RWS_REAL && w->histories.derive;
  /* What a fit can have as its response, its weights or its offset. Its
     QR matrix is in the fit: a matrix is not noted, and a fit is not
     replayed from one that went out before it. */
  bool noted = (tag & RWS_FLAG_SHARED) && elements == x && !ALTREP(x) && n >= FIT_MIN_ROWS &&
               ((w->policy.try_fit && (kind == RWS_REAL || kind == RWS_INT)) ||
                (w->policy.try_qr_lookups && (kind == RWS_INT || kind == RWS_LGL)));
  SEXP shape = NULL;
  if ((layouts || strides || recycles || noted) && size >= RWS_FILTER_MIN_SIZE &&
      (tag & RWS_FLAG_ATTR) && (kind == RWS_REAL || kind == RWS_INT))
    shape = rws_map_attributes(x, find_attribute, R_DimSymbol);
  SEXP dim = layouts ? shape : NULL;
  uint32_t rows = matrix_rows(dim, (size_t) n);
  uint64_t hash = 0;
  SEXP tables = R_NilValue;
  bool track_payload = rws_tracks_payload(&w->histories.payloads, size);
  if (noted && shape == NULL)
    note_fit_source(w, x, data, size);
  if (w->fit != NULL)
    fit_went_out(w, x, data, size);
  /* what a reader will have at the place that a glm vector names: these
     bytes, and nothing runs before they are written */
  rws_glm* sender = w->glm;
  if (sender != NULL && sender->sending >= 0 && sender->elements[sender->sending] == x) {
    sender->sent[sender->sending] = rws_hash_bytes(data, size);
    sender->went |= 1u << sender->sending;
  }
  bool literal = !track_payload || !payload_reference(w, kind, data, size, rows, &hash);
  if (literal) {
    begin_literal(w, kind, (size_t) n);
    if (strides)
      w->prediction.float32 = float32_strides(shape, (size_t) n);
    if (dim != NULL || !name || !rws_write_rows(w, name, data, (size_t) n, width)) {
      /* Synthetic seconds can evict a pending source like any integer
         literal, but must not become a named source themselves. */
      if (pin_only || (name && (kind == RWS_REAL || kind == RWS_INT)))
        rws_pin_rows(w, data, (size_t) n, width);
      /* An array that sweep() or scale() made of an earlier one. The
         layouts below are measured against its blocks and its tables, and
         the tables are written only if none of them wins. */
      if (recycles && shape != NULL) {
        rws_array array = array_shape(x, shape, (size_t) n);
        tables = rws_find_recycled(w, data, (size_t) n, &array);
      }
      PROTECT(tables);
      if (kind == RWS_REAL && w->policy.try_logarithms && tables == R_NilValue)
        rws_find_logarithms(w, data, (size_t) n, vector_columns(shape, (size_t) n));
      /* A matrix can be rows or columns of an earlier one (#460), or
         the product of one (#644), which has to be in the extended key
         history still: keep that history from the first matrix that could
         be either of the two. One that a key holds only the start of is
         neither (#457). */
      bool sources = rows && (w->policy.try_selections || w->policy.try_products) &&
        n >= RWS_KEY_MIN_ROWS && size <= RWS_DERIVED_BUDGET;
      if (sources)
        w->histories.extended_keys = true;
      bool selects = sources && w->policy.try_selections;
      atomic_vector vector = { (size_t) n, size, data, width, kind, rows, NULL, false, NULL };
      rws_fit* fit = w->fit;
      if (fit != NULL && fit->writing == x && elements == x && fit_unchanged(w, fit, x)) {
        vector.fit = fit;
        vector.residuals = x == fit->residuals;
      }
      /* such a vector can be inside a wrapper: see plan_glm() */
      rws_glm* glm = w->glm;
      if (glm != NULL && glm->writing == x && kind == RWS_REAL && glm_unchanged(w, glm))
        vector.glm = glm;
      write_literal(w, &vector, column, selects, tables);
      rws_remember_literal(&w->histories, tag, data, size, hash, rows, name, NULL);
      if (sources)
        w->histories.derived->keys[0].matrix_rows = rows;
      UNPROTECT(1);
    } else if (w->histories.derive) {
      rws_cache_mapped(&w->histories, data, (size_t) n, width, NULL);
      w->histories.derived->mapped[0].name = name;
    }
    rws_remember_context(&w->histories, kind, data, (size_t) n, true, NULL);
    finish_literal(w);
  }

  return literal;
}

RWS_TAKES(strings, n) RWS_REQUIRES(n >= 1024)
static bool periodic_strings(const SEXP* strings, R_xlen_t n);

/* Keep the ordinary dictionary for the next column. Give back a larger
   trial table after its last lookup, before the stream's own table grows
   to hold the same strings. */
static void trim_dictionary(rws_table* table)
{
  if (table->capacity > (size_t) 1 << (RWS_DICTIONARY_BITS + 2))
    rws_table_free(table);
}

/* The shortest column that is tried with a dictionary for each region, and
   the fewest rows that a trial of a longer region compresses. */
#define RWS_CHUNK_MIN_ROWS 4096

/*
 * Whether nearly every string of a region is a new one, going by 48
 * stretches that make up an eighth of it. Without this, columns of keys took
 * most of the time that plan_chunk() did, to have no dictionary.
 *
 * Strings that come back at a fixed distance, like the subjects of each
 * visit, can all be new in stretches that are evenly spaced. The hash of a
 * square leaves few pairs of stretches as far apart as others are, where that
 * of 'j' itself does not.
 *
 * A dictionary of one label has to replace a reference in one row of 24 to
 * pay for its indices, and one of more labels in more rows. So many repeats
 * leave far more than one in 64 within the stretches.
 */
RWS_TAKES(strings, n)
static bool mostly_distinct(rws_writer* w, const SEXP* strings, size_t n)
{
  /* A set of an eighth of RWS_CHUNK_ROWS strings is at most half full, and
     takes half of the workspace's RWS_BLOCK_SIZE bytes. */
  enum { STRETCHES = 48, SLOT_BITS = 14, SLOTS = 1 << SLOT_BITS };
  const void** seen = (const void**) w->workspace.codes;
  for (size_t i = 0; i < SLOTS; i++)
    seen[i] = NULL;

  size_t width = n / STRETCHES;
  size_t rows = width / 8;
  size_t repeats = 0;
  for (uint32_t j = 0; j < STRETCHES; j++) {
    uint32_t place = (j + 1) * (j + 1) * 2654435761u;
    const SEXP* from = strings + j * width + place % (width - rows);
    for (size_t i = 0; i < rows; i++) {
      uint64_t hash = (uint64_t) (uintptr_t) from[i] * UINT64_C(0x9E3779B97F4A7C15);
      size_t slot = hash >> (64 - SLOT_BITS);
      while (seen[slot] != NULL && seen[slot] != from[i])
        slot = (slot + 1) & (SLOTS - 1);
      repeats += seen[slot] != NULL;
      seen[slot] = from[i];
    }
  }
  return repeats < STRETCHES * rows / 64;
}

/* Compare all labels and just the frequent labels in a bounded region.
   First occurrences cost the same either way. Estimate the references
   saved by each dictionary against packed indices and framing.

   Returns how many labels the best dictionary has, or zero for none. The
   writer's dictionary table then has an id for each string of the region:
   a label's is its index, and every other string has one of its own from
   the number of labels up.

   In a grouped region most rows have the string of the row before or the
   next new one, and take about a bit in an index of all labels. Leave that
   to labels that are new to the stream. References to others can repeat or
   follow the order they were written in, and then take far less than their
   widths. 'w->chunk_certain' gets whether the estimate for a grouped region
   is so far ahead that it needs no trial. */
RWS_TAKES(strings, n) RWS_REQUIRES(n <= RWS_CHUNK_ROWS) RWS_RETURNS_AT_MOST(n)
static size_t plan_chunk(rws_writer* w, const SEXP* strings, size_t n, SEXP labels)
{
  w->chunk_certain = false;
  if (n >= RWS_CHUNK_MIN_ROWS && mostly_distinct(w, strings, n))
    return 0;

  if (w->stats != NULL)
    w->stats->values[RWS_STAT_dict_planned_rows] += n;

  /* Every slot is looked at below, so let the table grow to what this
     region needs rather than start with what another one did. */
  rws_table* table = &w->regions;
  int bits = 1;
  while (((size_t) 1 << bits) < n / 2)
    bits++;
  if (table->capacity > (size_t) 1 << bits)
    rws_table_free(table);
  rws_table_reset(table, bits);
  uint32_t* freq = w->workspace.codes;
  uint32_t last = 0;
  size_t jumps = 0;
  for (size_t i = 0; i < n; i++) {
    bool inserted;
    uint32_t* id = rws_table_insert(table, strings[i], &inserted);
    if (inserted) {
      *id = (uint32_t) table->count - 1;
      freq[*id] = 0;
    }
    freq[*id]++;
    jumps += *id - last > 1;
    last = *id;
  }

  /* Each repeat saves at most three bytes in the estimate below. With
     more than one string even a single label needs an escape bit. */
  if (table->count > 1 && 3 * (n - table->count) <= 32 + rws_packed_size(n, 1))
    return 0;

  /* Count the four thresholds together. The first two save the same
     references, since a string seen only once saves none. */
  size_t counts[4] = { table->count, 0, 0, 0 };
  size_t savings[4] = { 0 };
  size_t fresh = 0;
  for (size_t i = 0; i < table->capacity; i++) {
    SEXP key = table->keys[i];
    if (key == NULL || freq[table->ids[i]] == 1)
      continue;
    uint32_t id;
    if (!rws_table_get(&w->table, key, &id)) {
      id = w->n_strings + table->ids[i];
      fresh++;
    }
    size_t bytes = key == NA_STRING ? 1 : 1 + (id >= 64) + (id >= 8192);
    size_t uses = freq[table->ids[i]];
    for (unsigned j = 1; j < 4 && uses >= (1u << j); j++) {
      savings[j] += (uses - 1) * bytes;
      counts[j]++;
    }
  }
  savings[0] = savings[1];

  size_t best = 0;
  unsigned threshold = 0;
  for (unsigned j = 0; j < 4; j++) {
    size_t count = counts[j];
    if (count == 0 || count > RWS_CHUNK_LABELS)
      continue;
    size_t high = count - (count == table->count);
    unsigned width = 0;
    while (high != 0) {
      high >>= 1;
      width++;
    }
    size_t cost = 32 + rws_packed_size(n, width);
    if (j == 0 && jumps <= n / 8 && fresh > counts[1] / 2) {
      cost = 32 + rws_packed_size(n, 1) + rws_packed_size(jumps, width);
      w->chunk_certain = savings[0] >= 4 * cost;
    }
    if (savings[j] > cost + best) {
      best = savings[j] - cost;
      threshold = 1u << j;
    }
  }
  w->chunk_certain = w->chunk_certain && threshold == 1;

  /* The widths above are estimates. A win smaller than the framing
     allowance is too close to justify compressing the region twice. */
  if (best < 32)
    return 0;

  /* The ids are in first-use order, whatever the addresses. Move those of
     the labels ahead of the others, each kind still in that order. */
  uint32_t count = 0;
  for (size_t i = 0; i < table->count; i++)
    count += freq[i] >= threshold;

  uint32_t label = 0;
  uint32_t rest = count;
  for (size_t i = 0; i < table->count; i++)
    freq[i] = freq[i] >= threshold ? label++ : rest++;

  for (size_t i = 0; i < table->capacity; i++) {
    SEXP key = table->keys[i];
    if (key == NULL)
      continue;

    uint32_t id = freq[table->ids[i]];
    if (id < count)
      SET_STRING_ELT(labels, id, key);
    table->ids[i] = id;
  }
  return count;
}

static inline uint8_t* encode_reference(uint8_t* out, uint32_t id, uint32_t count);

/* What a trial has for NA in place of the id that a reference to a
   string holds, and for a string that is new to the stream until it has
   numbered it. */
#define RWS_REFERENCE_NA (UINT32_MAX - 1)
#define RWS_REFERENCE_NEW UINT32_MAX

/*
 * A trial of part of a region as the bytes that write_string() makes of
 * its strings, to see what they compress to. The bytes gather in the
 * block workspace, which is idle between blocks, and are compressed a
 * block at a time, as the writer's own buffer is.
 */
typedef struct text_trial {
  rws_writer* w;
  uint8_t* end;          /* of the bytes gathered in the workspace */
  size_t size;           /* of the blocks compressed so far */
  uint32_t known;        /* strings of the stream, as far as the trial has come */
  rws_prefix* window;    /* if not NULL, the text before each block, which joins it */
  bool deltas;           /* references as steps, as write_strings() can write them */
  uint32_t previous;     /* the id the next step is from */
  unsigned stride;       /* literal width for a trial of string planes, or zero */
  bool fast;             /* skip the stronger text codec */
} text_trial;

static void trial_flush(text_trial* trial)
{
  rws_block_workspace* space = &trial->w->workspace;
  size_t n = (size_t) (trial->end - space->work);
  if (n == 0)
    return;

  /* Text takes level 6 where the writer tries it: see text_block(). */
  uint8_t* compressed = space->work + RWS_BLOCK_SIZE;
  bool text = trial->w->policy.text_zstd && !trial->fast && n >= RWS_FILTER_MIN_SIZE;
  size_t found = text ?
    rws_zstd_text(space->encoder, space->work, n, compressed, n) :
    rws_zstd_compress(space->encoder, space->work, n, compressed, n);
  if (found == 0)
    found = n;

  if (trial->stride && n >= RWS_FILTER_MIN_SIZE) {
    size_t size = rws_string_planes(space, space->work, n, trial->stride, compressed);
    if (size && size + 1 < found)
      found = size + 1;
  }

  /* as rws_compress() matches a block of text */
  rws_prefix* window = trial->window;
  if (window != NULL) {
    if (window->size >= RWS_PREFIX_MIN_SIZE && n >= RWS_PREFIX_MIN_SIZE) {
      const uint8_t* before = rws_prefix_suffix(window, window->size);
      size_t matched = rws_zstd_prefix(space->encoder, space->work, n, before, window->size, compressed, n);
      if (matched != 0 && matched + sizeof(uint32_t) < found)
        found = matched + sizeof(uint32_t);
    }

    /* With text prefixes off, a block still holds the references of two or
       three regions. What is before the first block stands for those. */
    if (trial->w->policy.try_prefix)
      rws_keep_prefix(window, space->work, n);
    else {
      trial->window = NULL;
      trial->fast = false;
    }
  }

  trial->size += found;
  trial->end = space->work;
}

/*
 * 'reference' is the id that a reference to 'string' holds. New strings
 * are numbered in the order that the trial meets them in, so the first
 * use of one is the first with a number of 'known' or more, and is
 * written in full.
 */
static void trial_string(text_trial* trial, SEXP string, uint32_t reference)
{
  uint8_t* work = trial->w->workspace.work;
  if ((size_t) (trial->end - work) > RWS_BLOCK_SIZE - RWS_VARINT_MAX)
    trial_flush(trial);

  if (reference == RWS_REFERENCE_NA) {
    *trial->end++ = 0;
    return;
  }

  if (reference < trial->known) {
    if (trial->deltas) {
      uint32_t step = reference - trial->previous;
      uint32_t code = (step << 1) ^ (0u - (step >> 31));
      trial->end = rws_encode_varint(trial->end, ((uint64_t) code << 1) | 1);
      trial->previous = reference;
    } else {
      trial->end = encode_reference(trial->end, reference, trial->known);
    }
    return;
  }

  trial->known = reference + 1;
  trial->previous = reference;
  trial->end = rws_encode_varint(trial->end, string_header(string));
  size_t n = (size_t) LENGTH(string);
  if (n > RWS_BLOCK_SIZE - (size_t) (trial->end - work))
    trial_flush(trial);

  /* A string that fills a block bypasses the buffer, and is the same
     bytes wherever it is written. */
  if (n >= RWS_BLOCK_SIZE) {
    trial->size += n;
    return;
  }

  memcpy(trial->end, CHAR(string), n);
  trial->end += n;
}

/* What a dictionary of 'count' labels has for each row of a region: the
   index of its label, or 'count' for a string that follows the indices. */
RWS_TAKES(strings, n) RWS_TAKES(indices, n)
static void chunk_indices(const rws_table* table, const SEXP* strings, size_t n, size_t count, uint32_t* indices)
{
  for (size_t i = 0; i < n; i++) {
    uint32_t id = table->ids[rws_table_find(table, strings[i])];
    indices[i] = id < count ? id : (uint32_t) count;
  }
}

/* The rows that the trial of a first region compresses: a quarter of them,
   from its middle on. */
typedef struct trial_rows {
  size_t start;
  size_t end;
} trial_rows;

static trial_rows tried_rows(size_t n)
{
  size_t rows = n / 4 > RWS_CHUNK_MIN_ROWS ? n / 4 : RWS_CHUNK_MIN_ROWS;
  if (rows > n)
    rows = n;
  size_t start = n / 2 < n - rows ? n / 2 : n - rows;
  return (trial_rows) { start, start + rows };
}

/* Add a reference to the bytes in the block workspace that end at 'end', and
   those to 'window' once there is no room for another. */
static inline uint8_t* keep_reference(
  rws_writer* w,
  uint8_t* end,
  uint32_t reference,
  uint32_t known,
  rws_prefix* window
) {
  uint8_t* work = w->workspace.work;
  if (reference == RWS_REFERENCE_NA)
    *end++ = 0;
  else
    end = encode_reference(end, reference, known);

  if ((size_t) (end - work) > RWS_BLOCK_SIZE - RWS_VARINT_MAX) {
    rws_keep_prefix(window, work, (size_t) (end - work));
    end = work;
  }
  return end;
}

/*
 * The rows before those of a trial, as ordinary references for its own to be
 * matched against: those of the earlier region 'before' if that is not NULL,
 * and the first 'n' of the region. Strings that are new there are references
 * too, as what is matched is their order. 'references' has a number for each
 * of 'indices', the ids of the region's strings, and the strings of an
 * earlier region are in the stream by now.
 */
RWS_TAKES(before, RWS_CHUNK_ROWS) RWS_TAKES(indices, n)
RWS_TAKES(references, RWS_CHUNK_ROWS) RWS_TAKES_BELOW(indices, RWS_CHUNK_ROWS)
static void keep_references(
  rws_writer* w,
  const SEXP* before,
  const uint32_t* references,
  const uint32_t* indices,
  size_t n,
  uint32_t known,
  rws_prefix* window
) {
  uint8_t* work = w->workspace.work;
  uint8_t* end = work;
  for (size_t i = 0; before != NULL && i < RWS_CHUNK_ROWS; i++) {
    uint32_t reference = RWS_REFERENCE_NA;
    rws_table_get(&w->table, before[i], &reference);
    end = keep_reference(w, end, reference, known, window);
  }
  for (size_t i = 0; i < n; i++)
    end = keep_reference(w, end, references[indices[i]], known, window);
  rws_keep_prefix(window, work, (size_t) (end - work));
}

/*
 * plan_chunk() weighs references at their widths against packed indices,
 * before Zstandard has seen either. That misjudges words in the order of
 * a text: references to them repeat in phrases and compress to far less
 * than their widths, and the index of a dictionary does not (#432). So
 * compress rows of the region both ways for the dictionary that it chose,
 * and keep it only if they come out smaller.
 *
 * In the rows of tried_rows(), most labels have been used before and no
 * longer hide what the rest takes. All of the region took three times as
 * long to tell the same (#827). The references are compressed against those
 * of the rows before, as the writer would match them to. On their own they
 * made the dictionary look better than it is for the words of a text.
 *
 * Where most labels are new to the stream, the dictionary may take a little
 * more than the references do, as a share of its indices: the strings can be
 * of any length, and are the same either way. It writes them first, so those
 * that a column uses most get the lowest numbers, and references to them are
 * shorter from then on: that made the later blocks of a text up to 2%
 * smaller. References also take more in the first rows of the region, where
 * they have less to match, than in the ones that are tried.
 *
 * 'before', if not NULL, is an earlier region of the column, and stands for
 * the rows before this one. All rows are compressed then, as any part of a
 * region can be what repeats the other. '*cost', if not NULL, has the most
 * that the indices of the whole region may take, going by the rows that are
 * compressed, and gets what the region takes with the dictionary beyond
 * writing each of its strings once.
 */
RWS_TAKES(strings, n) RWS_TAKES(before, RWS_CHUNK_ROWS)
RWS_REQUIRES(count <= n && n <= RWS_CHUNK_ROWS)
static bool chunk_saves(
  rws_writer* w,
  const SEXP* strings,
  size_t n,
  SEXP labels,
  size_t count,
  const SEXP* before,
  size_t* cost
) {
  trial_rows tried = before != NULL ? (trial_rows) { 0, n } : tried_rows(n);
  size_t start = tried.start;
  size_t end = tried.end;
  RWS_BOUND(start <= end && end <= n);
  size_t rows = end - start;
  size_t held = (end + rows) * sizeof(uint32_t);
  bool matched = w->policy.try_prefix || before != NULL;
  uint8_t* room = rws_writer_scratch(w, held + (matched ? RWS_TEXT_HISTORY_SIZE : 0));
  uint32_t* indices = (uint32_t*) room;
  RWS_EACH_BELOW(indices, RWS_CHUNK_ROWS);
  uint32_t* written = indices + end;

  const rws_table* table = &w->regions;
  for (size_t i = 0; i < end; i++)
    indices[i] = table->ids[rws_table_find(table, strings[i])];
  for (size_t i = 0; i < rows; i++) {
    uint32_t id = indices[start + i];
    written[i] = id < count ? id : (uint32_t) count;
  }

  if (w->stats != NULL)
    w->stats->values[RWS_STAT_dict_trial_rows] += rows;

  /* The indices first, as they take the least time and can settle it. This
     uses the workspace, so it comes before anything is kept there. */
  size_t most = cost != NULL ? (size_t) ((uint64_t) *cost * rows / n) : SIZE_MAX;
  size_t index = rws_payload_cost(w, (const uint8_t*) written, rows * sizeof(uint32_t), sizeof(uint32_t), most);
  if (index >= most)
    return false;

  /* Every string is a label then, so nothing follows the indices. */
  if (w->chunk_certain) {
    if (cost != NULL)
      *cost = (size_t) ((uint64_t) index * n / rows) + 32;
    return true;
  }

  uint32_t* references = w->workspace.codes;
  for (size_t i = 0; i < table->capacity; i++) {
    SEXP key = table->keys[i];
    if (key == NULL)
      continue;

    uint32_t* reference = &references[table->ids[i]];
    if (key == NA_STRING)
      *reference = RWS_REFERENCE_NA;
    else if (!rws_table_get(&w->table, key, reference))
      *reference = RWS_REFERENCE_NEW;
  }
  size_t fresh = 0;
  for (size_t j = 0; j < count; j++)
    fresh += references[j] == RWS_REFERENCE_NEW;

  /* Without a dictionary, new strings are numbered where the rows first
     use them. Labels are in the order of their first use, so those that
     the trial's rows are the first to use are the ones from 'first' to
     'last'. */
  uint32_t next = w->n_strings;
  uint32_t known = next;
  size_t first = 0;
  size_t last = 0;
  for (size_t i = 0; i < end; i++) {
    if (i == start) {
      known = next;
      first = last;
    }
    uint32_t id = indices[i];
    if (id < count && id >= last)
      last = (size_t) id + 1;
    if (references[id] == RWS_REFERENCE_NEW)
      references[id] = next++;
  }

  /* Where the writer matches no block of text to the text before it, the
     first trial does not either. */
  rws_prefix window = { matched ? room + held : NULL, 0, 0 };
  if (matched)
    keep_references(w, before, references, indices, start, known, &window);
  text_trial plain = { w, w->workspace.work, 0, known, matched ? &window : NULL };
  plain.fast = window.size >= RWS_PREFIX_MIN_SIZE;
  for (size_t i = start; i < end; i++)
    trial_string(&plain, strings[i], references[indices[i]]);
  trial_flush(&plain);

  /* With one, the labels are written ahead of the indices, and are
     numbered before the strings that follow them. Where every string is
     a label there are none to follow, and the numbers are those above. */
  uint32_t known_labels = known;
  if (count < table->count) {
    for (size_t i = 0; i < table->count; i++) {
      if (references[i] >= w->n_strings && references[i] != RWS_REFERENCE_NA)
        references[i] = RWS_REFERENCE_NEW;
    }
    next = w->n_strings;
    for (size_t j = 0; j < count; j++) {
      if (j == first)
        known_labels = next;
      if (references[j] == RWS_REFERENCE_NEW)
        references[j] = next++;
    }
    for (size_t i = 0; i < end; i++) {
      if (i == start)
        known = next;
      if (references[indices[i]] == RWS_REFERENCE_NEW)
        references[indices[i]] = next++;
    }
  }

  /* with these rows' share of what plan_chunk() reserves for the
     dictionary's count and block headers */
  text_trial kept = { w, w->workspace.work, 32 * rows / n, known_labels, NULL };
  for (size_t j = first; j < last; j++)
    trial_string(&kept, STRING_ELT(labels, (R_xlen_t) j), references[j]);
  trial_flush(&kept);
  kept.known = known;
  for (size_t i = start; i < end; i++) {
    if (indices[i] >= count)
      trial_string(&kept, strings[i], references[indices[i]]);
  }
  trial_flush(&kept);

  /* Leave each string's first use in the region out of the cost, where
     coded labels have it too. These rows can have far fewer of those than
     their share, or one that is longer than all the others. The strings
     that are not labels have ids in the order of their first use. */
  if (cost != NULL) {
    uint32_t unused = (uint32_t) count;
    text_trial again = { w, w->workspace.work, 32 * rows / n, next, NULL };
    for (size_t i = 0; i < end; i++) {
      uint32_t id = indices[i];
      if (id >= unused)
        unused = id + 1;
      else if (i >= start && id >= count)
        trial_string(&again, strings[i], references[id]);
    }
    trial_flush(&again);
    *cost = (size_t) ((uint64_t) (again.size + index) * n / rows);
  }

  size_t size = kept.size + index;
  size_t limit = plain.size;
  if (fresh > count / 2)
    limit += index / 24;
  return size < limit;
}

/* The id that a reference to 'string' would hold in the stream so far. */
static inline uint32_t stream_reference(const rws_writer* w, SEXP string)
{
  uint32_t reference = string == NA_STRING ? RWS_REFERENCE_NA : RWS_REFERENCE_NEW;
  rws_table_get(&w->table, string, &reference);
  return reference;
}

/* A hash of the references to two strings in a row. Its low bits are never
   zero, which stands for no pair. */
static inline uint64_t hash_pair(uint32_t first, uint32_t second)
{
  uint64_t hash = first * UINT64_C(0x9E3779B97F4A7C15);
  return ((hash ^ (hash >> 32)) + second) * UINT64_C(0xC2B2AE3D27D4EB4F) | 1;
}

/*
 * Whether one in 16 pairs of strings in a region of 'n' rows is also one of
 * the region 'before', which the stream has the strings of. If not, its
 * ordinary references gain nothing from those of that region. Pairs that
 * share a slot hide one another, which leaves more than half of a region
 * that repeats the other. Which ones do goes by the ids of the strings, as
 * their addresses would make the bytes depend on the session.
 */
RWS_TAKES(strings, n) RWS_TAKES(before, RWS_CHUNK_ROWS) RWS_REQUIRES(n >= 1)
static bool repeats_rows(rws_writer* w, const SEXP* before, const SEXP* strings, size_t n)
{
  enum { SLOT_BITS = 16 };
  uint32_t* seen = w->workspace.codes;
  memset(seen, 0, sizeof(uint32_t) << SLOT_BITS);
  uint32_t last = stream_reference(w, before[0]);
  for (size_t i = 1; i < RWS_CHUNK_ROWS; i++) {
    uint32_t next = stream_reference(w, before[i]);
    uint64_t hash = hash_pair(last, next);
    seen[hash >> (64 - SLOT_BITS)] = (uint32_t) hash;
    last = next;
  }

  size_t found = 0;
  last = stream_reference(w, strings[0]);
  for (size_t i = 1; i < n; i++) {
    uint32_t next = stream_reference(w, strings[i]);
    uint64_t hash = hash_pair(last, next);
    found += seen[hash >> (64 - SLOT_BITS)] == (uint32_t) hash;
    last = next;
  }
  return found * 16 >= n - 1;
}

/*
 * Only two regions of a column are tried. The first has to save for the
 * column to have dictionaries at all: 'saves' if a trial of it has found
 * that already, for coded_labels(). The second trial is of the next region
 * that plan_chunk() gives a dictionary and that repeats some of the first,
 * or of the one before it, and decides for the rest of the column. It asks
 * what the first could not: what a region gains from ordinary references in
 * an earlier one. One that repeats nothing gains nothing, and says nothing
 * about the others.
 *
 * The references of the region that it repeats stand for those. The stream
 * does not have them, as that region has its dictionary by then, and others
 * or a long string may lie between the two. So do not leave them out for
 * what the writer can no longer reach. That is right for the second region
 * alone, which is the one this can misjudge, and wrong for every region
 * after it: see tools/large-dictionaries.md.
 */
RWS_TAKES(strings, n)
static bool write_chunks(rws_writer* w, const SEXP* strings, R_xlen_t n, uint8_t tag, bool saves)
{
  if (!w->policy.try_chunks || n < RWS_CHUNK_MIN_ROWS || periodic_strings(strings, n))
    return false;

  SEXP labels = PROTECT(Rf_allocVector(STRSXP, RWS_CHUNK_LABELS));

  /* The indices of a region. Most columns with many strings have no
     dictionary to try, so make these only for one that has. */
  PROTECT_INDEX held;
  SEXP scratch = R_NilValue;
  PROTECT_WITH_INDEX(scratch, &held);
  uint32_t* indices = NULL;
  bool settled = false;
  bool ordinary = false;

  for (size_t start = 0; start < (size_t) n; ) {
    const SEXP* from = strings + start;
    size_t left = (size_t) n - start;
    size_t rows = left > RWS_CHUNK_ROWS ? RWS_CHUNK_ROWS : left;
    size_t count = ordinary ? 0 : plan_chunk(w, from, rows, labels);
    if (count != 0 && start == 0) {
      if (!saves && !w->chunk_certain && !chunk_saves(w, from, rows, labels, count, NULL, NULL))
        count = 0;
    }
    else if (count != 0 && !settled) {
      const SEXP* before = strings;
      settled = repeats_rows(w, before, from, rows);
      if (!settled && start > RWS_CHUNK_ROWS) {
        before = from - RWS_CHUNK_ROWS;
        settled = repeats_rows(w, before, from, rows);
      }

      ordinary = settled && !chunk_saves(w, from, rows, labels, count, before, NULL);
      if (ordinary)
        count = 0;
    }
    if (start == 0 && count == 0) {
      UNPROTECT(2);
      return false;
    }

    if (count != 0) {
      if (indices == NULL) {
        REPROTECT(scratch = Rf_allocVector(RAWSXP, RWS_CHUNK_ROWS * sizeof(uint32_t)), held);
        indices = (uint32_t*) RAW(scratch);
      }
      chunk_indices(&w->regions, from, rows, count, indices);
    }

    if (start == 0) {
      w->flags |= RWS_HEADER_DICTIONARIES | RWS_HEADER_CHUNKS;
      if (w->stats != NULL)
        w->stats->values[RWS_STAT_dict_chunked]++;
      rws_put_u8(w, (tag & ~RWS_KIND_MASK) | RWS_STR_DICT);
      rws_put_varint(w, (uint64_t) n);
      rws_put_varint(w, 0);
    }

    rws_put_varint(w, count);
    if (count != 0) {
      for (size_t i = 0; i < count; i++)
        write_string(w, STRING_ELT(labels, i));
      rws_writer_flush(w, 1);
      memcpy(w->buffer, indices, rows * sizeof(uint32_t));
      w->size = rows * sizeof(uint32_t);
      rws_writer_flush(w, sizeof(uint32_t));
    }
    if (count == 0 || count < w->regions.count) {
      for (size_t i = 0; i < rows; i++) {
        if (count == 0 || indices[i] == count)
          write_string(w, from[i]);
      }
    }
    start += rows;
  }
  UNPROTECT(2);
  return true;
}

/* Long runs and short cycles already compress to very little as ordinary
   references. Look for a period in two stretches of the column before
   making a dictionary. */
static bool periodic_strings(const SEXP* strings, R_xlen_t n)
{
  const SEXP* first = strings + n / 3;
  const SEXP* second = strings + 2 * (n / 3);
  for (size_t period = 1; period <= 64; period++) {
    if (first[0] == first[period]
        && memcmp(first, first + period, 256 * sizeof(SEXP)) == 0
        && memcmp(second, second + period, 256 * sizeof(SEXP)) == 0)
      return true;
  }
  return false;
}

/*
 * First occurrences have the same cost in either representation. Compare
 * the remaining references, in their actual widths and order, against
 * packed indices for every row. This is an estimate: moving the first
 * occurrences can change what else Zstandard finds in the same frame.
 * Reserve 32 bytes for the dictionary count and extra block headers.
 *
 * Only columns shorter than 16 * RWS_DICTIONARY_MAX reach this point.
 * The block buffers are idle. Predict new ids in first-use order without
 * inserting anything into the writer's global table.
 */
RWS_TAKES(strings, n) RWS_REQUIRES(n <= R_XLEN_T_MAX)
static bool dictionary_saves(rws_writer* w, const SEXP* strings, R_xlen_t n, SEXP labels)
{
  rws_block_workspace* space = &w->workspace;
  size_t count = w->dictionary.count;
  unsigned bits = 0;
  while (((size_t) 1 << bits) < count)
    bits++;
  RWS_TRUSTED_BOUND(bits <= 64, "the loop goes on only after a shift by 'bits', which is by less than 64");
  size_t cost = 32 + rws_packed_size((size_t) n, bits);

  uint32_t next = w->n_strings;
  for (size_t j = 0; j < count; j++) {
    SEXP label = STRING_ELT(labels, j);
    if (label != NA_STRING && !rws_table_get(&w->table, label, &space->codes[j]))
      space->codes[j] = next++;
  }

  size_t seen = 0;
  uint8_t* end = space->work;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP s = strings[i];
    uint32_t id = w->dictionary.ids[rws_table_find(&w->dictionary, s)];
    if (id == seen) {
      seen++;
      continue;
    }
    if ((size_t) (end - space->work) > RWS_BLOCK_SIZE - RWS_VARINT_MAX)
      break;
    uint64_t ref = s == NA_STRING ? 0 : ((uint64_t) space->codes[id] << 1) | 1;
    end = rws_encode_varint(end, ref);
  }

  size_t bytes = (size_t) (end - space->work);
  if (bytes <= cost)
    return false;
  size_t size = rws_zstd_compress(space->encoder, space->work, bytes, space->work + RWS_BLOCK_SIZE, bytes);
  return size == 0 || size > cost;
}

RWS_TAKES(strings, n)
static bool ordered_references(rws_writer* w, const SEXP* strings, R_xlen_t n);

/* 'window' gets what the writer would match its next block against: the
   text it has kept, and what it has yet to write as a block. */
static void start_window(rws_writer* w, rws_prefix* window)
{
  window->size = 0;
  if (w->text.size != 0)
    rws_keep_prefix(window, w->text.bytes + (w->text.end - w->text.size), w->text.size);
  size_t pending = w->size < RWS_PREFIX_SIZE ? w->size : RWS_PREFIX_SIZE;
  rws_keep_prefix(window, w->buffer + (w->size - pending), pending);
}

/*
 * What the 'n' strings of a column take as write_strings() writes them,
 * less what its 'count' labels take as a dictionary writes them: what its
 * references cost. Both are tried as text, as
 * chunk_saves() tries them. The writer's dictionary table has the index
 * of each label.
 *
 * Where the writer matches a block of text against the text before it
 * (rws_keep_prefix()), each trial does too, from a copy of what the writer
 * has kept and has yet to write as a block. Strings can draw on that
 * text: 38,100 labels in a sequence of 100,000 rows, four times over,
 * were coded at 51% more bytes than their strings took, and a table of
 * strings that an earlier vector has in the same order at 12% more.
 *
 * '*known' gets how many strings the stream has with the labels.
 */
RWS_TAKES(strings, n) RWS_TAKES(labels, count)
static size_t reference_cost(
  rws_writer* w,
  const SEXP* strings,
  size_t n,
  const SEXP* labels,
  size_t count,
  uint32_t* known
) {
  const rws_table* table = &w->dictionary;
  bool prefix = w->policy.try_prefix;
  uint8_t* room = rws_writer_scratch(w, count * sizeof(uint32_t) + (prefix ? RWS_TEXT_HISTORY_SIZE : 0));
  uint32_t* references = (uint32_t*) room;
  rws_prefix window = { prefix ? room + count * sizeof(uint32_t) : NULL, 0, 0 };
  uint32_t next = w->n_strings;
  for (size_t j = 0; j < count; j++) {
    SEXP label = labels[j];
    if (label == NA_STRING)
      references[j] = RWS_REFERENCE_NA;
    else if (!rws_table_get(&w->table, label, &references[j]))
      references[j] = next++;
  }
  *known = next;

  if (prefix)
    start_window(w, &window);
  text_trial plain = { w, w->workspace.work, 0, w->n_strings, prefix ? &window : NULL };
  plain.deltas = ordered_references(w, strings, (R_xlen_t) n);
  for (size_t i = 0; i < n; i++) {
    if (i % RWS_BLOCK_SIZE == 0)
      rws_writer_poll(w);
    trial_string(&plain, strings[i], references[table->ids[rws_table_find(table, strings[i])]]);
  }
  trial_flush(&plain);

  if (prefix)
    start_window(w, &window);
  text_trial kept = { w, w->workspace.work, 0, w->n_strings, prefix ? &window : NULL };
  for (size_t j = 0; j < count; j++)
    trial_string(&kept, labels[j], references[j]);
  trial_flush(&kept);

  return plain.size > kept.size ? plain.size - kept.size : 0;
}

/* What chunks would take for a column beyond writing each of its 'count'
   strings once, going by what its first region takes for each of its rows;
   or SIZE_MAX if write_chunks() would not give that region a dictionary, and
   so write no chunks, or if the indices alone would take 'most'. 'known' is
   how many strings the stream has with those of the column, and 'room' a
   vector of RWS_CHUNK_LABELS strings for the region's labels. */
RWS_TAKES(strings, n)
static size_t chunks_cost(
  rws_writer* w,
  const SEXP* strings,
  R_xlen_t n,
  size_t count,
  uint32_t known,
  SEXP room,
  size_t most
) {
  if (!w->policy.try_chunks || n < RWS_CHUNK_MIN_ROWS || periodic_strings(strings, n))
    return SIZE_MAX;

  size_t rows = n > RWS_CHUNK_ROWS ? RWS_CHUNK_ROWS : (size_t) n;
  size_t labels = plan_chunk(w, strings, rows, room);
  size_t cost = (size_t) ((uint64_t) most * rows / (uint64_t) n);
  if (labels == 0 || !chunk_saves(w, strings, rows, room, labels, NULL, &cost))
    return SIZE_MAX;

  /* Every region writes the strings that it uses, those that another has
     as references. */
  size_t written = (size_t) ((uint64_t) w->regions.count * (uint64_t) n / rows);
  size_t again = written > count ? written - count : 0;
  size_t width = known > 8192 ? 3 : 2;
  return (size_t) ((uint64_t) cost * (uint64_t) n / rows) + again * width;
}

/*
 * Whether a column of more labels than a local dictionary holds is better
 * written as a coded dictionary (#485). It has to beat what the writer
 * would write otherwise: the strings as write_strings() writes them, or
 * chunks, which write_chunks() gives a column whose first region saves
 * with them. Each writes the labels, so each is weighed by what it takes
 * beyond them. '*chunks_save' gets whether chunks won, so that
 * write_chunks() need not try that region again. See tools/contexts.md.
 */
RWS_TAKES(strings, n) RWS_TAKES(labels, count) RWS_TAKES(chunks_save, 1)
static bool coded_labels(
  rws_writer* w,
  const SEXP* strings,
  R_xlen_t n,
  const SEXP* labels,
  size_t count,
  SEXP room,
  bool* chunks_save
) {
  uint32_t known = 0;
  size_t references = reference_cost(w, strings, (size_t) n, labels, count, &known);
  size_t coded = rws_plan_context_labels(w, strings, (size_t) n, &w->dictionary, count, references);
  if (coded == SIZE_MAX)
    return false;

  size_t chunks = chunks_cost(w, strings, n, count, known, room, rws_context_rival(coded, (size_t) n));
  bool use = chunks == SIZE_MAX || rws_context_saves(coded, chunks, (size_t) n);
  *chunks_save = !use;
  return use;
}

/*
 * A column of labels can be the first few strings of the stream, or
 * come after millions of others. Give it indices of its own so they
 * take as few bits as the labels need in either case.
 *
 * Find the labels in order of first use before writing anything. If
 * there are too many, the ordinary writer starts with its table and
 * buffer untouched. NA is a label like any other. Keep the fast path for
 * large columns averaging at least sixteen uses per entry.
 *
 * '*chunks_save' is for write_chunks(), which comes next: see
 * coded_labels().
 */
RWS_TAKES(strings, n) RWS_TAKES(chunks_save, 1) RWS_REQUIRES(n <= R_XLEN_T_MAX)
static bool write_dictionary(
  rws_writer* w,
  const SEXP* strings,
  R_xlen_t n,
  uint8_t tag,
  bool column,
  bool* chunks_save
) {
  bool too_short = n < 1024;
  if (too_short || periodic_strings(strings, n)) {
    if (w->stats != NULL)
      w->stats->values[too_short ? RWS_STAT_dict_short : RWS_STAT_dict_periodic]++;
    return false;
  }

  size_t limit = (size_t) n / 2;
  if (limit > RWS_DICTIONARY_MAX)
    limit = RWS_DICTIONARY_MAX;

  /* A column of a table can have more labels if their indices are coded
     (#485). */
  size_t most = column ? rws_context_labels(w, (size_t) n) : 0;
  if (most < limit)
    most = limit;

  /* The two passes over the column both pay for collisions. Keep the
     table at most a quarter full and reuse it across columns, but for
     one grown for a column of more labels, which every later column
     would have to clear all of. */
  rws_table* table = &w->dictionary;
  trim_dictionary(table);
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);

  /* Room for the labels. More of them than 'limit' go in the writer's
     plan, and the room is then for those of the region that chunks_cost()
     tries. */
  size_t room = most > limit ? RWS_CHUNK_LABELS : limit;
  SEXP labels = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) room));

  for (R_xlen_t i = 0; i < n; i++) {
    if (i % RWS_BLOCK_SIZE == 0)
      rws_writer_poll(w);

    if (table->keys[rws_table_index(table, strings[i])] == strings[i])
      continue;

    bool inserted;
    uint32_t* id = rws_table_insert(table, strings[i], &inserted);
    if (inserted) {
      if (table->count > most)
        break;
      *id = (uint32_t) (table->count - 1);
      if (*id < room)
        SET_STRING_ELT(labels, *id, strings[i]);
    }
  }

  size_t distinct = table->count;
  bool use = distinct > 1 && distinct <= limit;
  bool large = distinct > limit && distinct <= most;
  SEXP* order = large ? rws_writer_plan(w, distinct * sizeof(SEXP)) : NULL;
  for (size_t i = 0; large && i < table->capacity; i++) {
    if (table->keys[i] != NULL)
      order[table->ids[i]] = table->keys[i];
  }

  RWS_TRUSTED_PLAIN(order, "they are the strings of the vector");
  if (use && (n < 4096 || distinct > (size_t) n / 16))
    use = dictionary_saves(w, strings, n, labels);

  /* With more labels, only coded indices can be written. */
  if (large)
    use = coded_labels(w, strings, n, order, distinct, labels, chunks_save);

  if (w->stats != NULL) {
    if (distinct <= 1) {
      w->stats->values[RWS_STAT_dict_single]++;
    } else if (distinct > most) {
      w->stats->values[RWS_STAT_dict_limit]++;
    } else if (!use) {
      w->stats->values[RWS_STAT_dict_cost]++;
    } else {
      w->stats->values[RWS_STAT_dict_used]++;
      unsigned bits = 0;
      while (((size_t) 1 << bits) < distinct)
        bits++;
      w->stats->values[RWS_STAT_dict_index_estimate] += ((uint64_t) n * bits + 7) / 8;
    }
  }

  /* A column of a table can have its indices coded from the columns
     before it (#476). */
  bool coded = use && column && (large || rws_plan_context_indices(w, strings, (size_t) n, table, distinct));

  if (use) {
    w->flags |= RWS_HEADER_DICTIONARIES;
    rws_put_u8(w, (tag & ~RWS_KIND_MASK) | RWS_STR_DICT);
    if (coded) {
      rws_write_context_header(w);
    } else {
      rws_put_varint(w, (uint64_t) n);
      rws_put_varint(w, distinct);
    }
    for (size_t i = 0; i < distinct; i++)
      write_string(w, large ? order[i] : STRING_ELT(labels, i));

    if (w->stats != NULL) {
      /* First uses cost the same. Count the remaining global references
         at their actual widths before any Zstandard compression. */
      size_t seen = 0;
      for (R_xlen_t i = 0; i < n; i++) {
        if (i % RWS_BLOCK_SIZE == 0)
          rws_writer_poll(w);
        SEXP s = strings[i];
        if (table->ids[rws_table_find(table, s)] == seen) {
          seen++;
          continue;
        }
        uint32_t id;
        uint8_t bytes[RWS_VARINT_MAX];
        size_t length = 1;
        if (s != NA_STRING && rws_table_get(&w->table, s, &id))
          length = (size_t) (rws_encode_varint(bytes, ((uint64_t) id << 1) | 1) - bytes);
        w->stats->values[RWS_STAT_dict_reference_estimate] += length;
      }
    }

    if (coded) {
      const uint32_t* ids = rws_write_context_indices(w);
      rws_remember_dictionary_indices(&w->histories, ids, (size_t) n, 0, (size_t) n);
      UNPROTECT(1);
      return true;
    }

    /* Use the writer's own buffer one block at a time, so the indices
       take no space proportional to the length of the column. */
    rws_writer_flush(w, 1);
    uint32_t* ids = (uint32_t*) w->buffer;
    if (w->histories.transform)
      w->prediction.column_rows = (size_t) n;
    for (R_xlen_t i = 0; i < n; ) {
      size_t count = (size_t) (n - i);
      if (count > RWS_INDEX_PIECE)
        count = RWS_INDEX_PIECE;
      for (size_t j = 0; j < count; j++)
        ids[j] = table->ids[rws_table_find(table, strings[i + j])];
      /* Publish each piece after emitting it, as on read. The first
         piece shifts the slots, so choose a key again for each block. */
      if (w->prediction.column_rows)
        w->prediction.start = (size_t) i;
      w->size = count * sizeof(uint32_t);
      rws_writer_flush(w, sizeof(uint32_t));
      rws_remember_dictionary_indices(&w->histories, ids, (size_t) n, (size_t) i, count);
      i += (R_xlen_t) count;
    }
    memset(&w->prediction, 0, sizeof(w->prediction));
  }

  UNPROTECT(1);
  return use;
}

/*
 * A reference has six bits of the id in the first byte and seven in
 * each byte after it. With 128 equally common labels the next reference
 * is as likely to take one byte as two. With 16384 it is much the same
 * for two bytes and three.
 *
 * Choose how many bytes to write by the number of strings seen so far,
 * which rarely changes, and set the continuation bits and advance by
 * the actual id. There are RWS_VARINT_MAX bytes at 'out'. Only the
 * bytes up to the pointer returned here are kept.
 */
RWS_TAKES(out, RWS_VARINT_MAX)
static inline uint8_t* encode_reference(uint8_t* out, uint32_t id, uint32_t count)
{
  if (count <= 64) {
    *out = (uint8_t) ((id << 1) | 1);
    return out + 1;
  }

  if (count <= 8192) {
    uint32_t second = id >= 64;
    out[0] = (uint8_t) (((id & 63) << 1) | 1 | (second << 7));
    out[1] = (uint8_t) (id >> 6);
    return out + 1 + second;
  }

  if (count > (1u << 20))
    return rws_encode_varint(out, ((uint64_t) id << 1) | 1);

  uint32_t value = (id << 1) | 1;
  uint32_t second = id >= 64;
  uint32_t third = id >= 8192;
  uint32_t bytes = (value & 0x7f) | ((value << 1) & 0x7f00) | ((value << 2) & 0x7f0000);
  bytes |= (second << 7) | (third << 15);
  memcpy(out, &bytes, sizeof(bytes));
  return out + 1 + second + third;
}

/* Sample pairs across the vector. Small nonzero steps distinguish an
   ordered subset from shuffled ids and runs of the same string. */
RWS_TAKES(strings, n)
static bool ordered_references(rws_writer* w, const SEXP* strings, R_xlen_t n)
{
  if (!w->policy.try_string_deltas || n < 1024 || w->n_strings < 1024)
    return false;

  /* Vary the offset within each interval so a periodic pattern does
     not put the same kind of pair at every sample point. */
  R_xlen_t width = n / 32;
  unsigned hits = 0;
  for (unsigned i = 0; i < 32; i++) {
    uint32_t hash = (i + 1) * 2654435761u;
    const SEXP* pair = strings + width * i + hash % (width - 1);
    uint32_t a, b;
    if (pair[0] != pair[1] && rws_table_get(&w->table, pair[0], &a) &&
        rws_table_get(&w->table, pair[1], &b) && (a > b ? a - b : b - a) <= 256)
      hits++;
  }
  return hits >= 24;
}

RWS_TAKES(strings, n)
static void write_strings(rws_writer* w, const SEXP* strings, R_xlen_t n, uint8_t tag)
{
  bool deltas = ordered_references(w, strings, n);
  uint32_t previous = 0;
  rws_put_u8(w, tag);
  if (deltas) {
    rws_add_feature(&w->versions, RWS_VERSION_STRING_DELTAS);
    rws_put_varint(w, RWS_STRING_DELTA_MARKER);
  }
  rws_put_varint(w, (uint64_t) n);

  /*
   * What follows is write_string() for each element, with where the next
   * byte goes kept here rather than in the writer. A column of labels is
   * all strings that were written before, each a byte or two, and going
   * to the writer for every one of them is most of what writing it takes.
   * The writer is told where its buffer ends before anything else gets
   * to write to it, and asked again after.
   */
  const SEXP na = NA_STRING;
  uint8_t* out = w->buffer + w->size;
  const uint8_t* end = w->buffer + w->capacity;

  for (R_xlen_t i = 0; i < n; i++) {
    if (i + RWS_PREFETCH_AHEAD < n) {
      SEXP ahead = strings[i + RWS_PREFETCH_AHEAD];
      RWS_PREFETCH(rws_table_first_slot(&w->table, ahead));

      /* Only a new string is read itself, and whether this one is new is
         not known before it is looked up. Asking anyway costs a vector of
         repeated strings nothing that shows, and is most of what there is
         to gain for new strings that are scattered in memory. */
      RWS_PREFETCH(ahead);
    }

    /* as rws_put_varint() makes room, so that a block is cut where it
       would be if every string went through write_string() */
    if (RWS_UNLIKELY(end - out < RWS_VARINT_MAX)) {
      w->size = (size_t) (out - w->buffer);
      rws_writer_reserve(w, RWS_VARINT_MAX);
      out = w->buffer + w->size;
      end = w->buffer + w->capacity;
    }

    SEXP string = strings[i];
    if (string == na) {
      *out++ = 0;
      continue;
    }

    bool inserted;
    uint32_t* id = rws_table_insert(&w->table, string, &inserted);
    if (!inserted) {
      if (deltas) {
        uint32_t step = *id - previous;
        uint32_t code = (step << 1) ^ (0u - (step >> 31));
        out = rws_encode_varint(out, ((uint64_t) code << 1) | 1);
        previous = *id;
      } else {
        out = encode_reference(out, *id, w->n_strings);
      }
      continue;
    }

    w->size = (size_t) (out - w->buffer);
    size_t start = w->size;
    write_new_string(w, string, id);
    previous = w->n_strings - 1;
    out = w->buffer + w->size;
    end = w->buffer + w->capacity;

    /* Cancel unlike widths in pairs to find a majority without a
       histogram. Ignore literals split by a block boundary. */
    if (w->policy.try_string_planes && n >= 1024 && w->size > start) {
      size_t stride = w->size - start;
      if (stride >= 2 && stride <= RWS_MAX_STRING_STRIDE && stride > (size_t) LENGTH(string)) {
        if (!w->string_votes)
          w->string_stride = stride;
        if (w->string_stride == stride)
          w->string_votes++;
        else
          w->string_votes--;
      }
    }
  }

  w->size = (size_t) (out - w->buffer);
}

/* Whether write_integers() would refer to an earlier payload with the
   same bytes. */
static bool integer_repeats(rws_writer* w, SEXP x)
{
  size_t size = (size_t) XLENGTH(x) * sizeof(int);
  const rws_payloads* cache = &w->histories.payloads;
  uint64_t hash;
  return rws_tracks_payload(cache, size) && cache->count &&
         find_payload(cache, RWS_INT, (const uint8_t*) INTEGER(x), size, &hash) >= 0;
}

/* What a reference to an earlier payload takes at most: its marker and slot. */
#define PAYLOAD_REFERENCE (RWS_VARINT_MAX + 1)

/* What write_integers() takes, or 'limit' or more if that is not less. */
static size_t integer_cost(rws_writer* w, SEXP x, size_t limit)
{
  size_t n = (size_t) XLENGTH(x);
  size_t size = n * sizeof(int);
  const uint8_t* data = (const uint8_t*) INTEGER(x);
  bool hit = integer_repeats(w, x);

  /* Give the trial the same predictors as the eventual integer item.
     A losing trial must leave nothing active for the string writer. */
  rws_prediction saved = w->prediction;
  begin_literal(w, RWS_INT, n);
  size_t cost = hit ? PAYLOAD_REFERENCE : rws_payload_cost(w, data, size, sizeof(int), limit);
  w->prediction = saved;
  return cost;
}

/* An INT item in place of strings. A reference copies the keys it needs
   before returning, so keep only the storage of a literal. */
static void write_integers(rws_writer* w, SEXP x, bool pin)
{
  if (write_atomic(w, x, x, RWS_INT, sizeof(int), sizeof(int), 0, false, pin))
    rws_writer_keep(w, x);
}

/* Try only columns of mostly new timestamps. The ordinary dictionaries
   have already had first choice of the repetitive ones. Limit the trial
   to four MiB of seconds. The writer may borrow them for later columns. */
RWS_TAKES(strings, n)
static bool write_timestamps(rws_writer* w, const SEXP* strings, R_xlen_t n, uint8_t tag, bool pin)
{
  if (!w->policy.try_timestamps || n < 1024 || n > RWS_TIMESTAMP_MAX ||
      (uint64_t) w->n_strings + n >= RWS_REFERENCE_NA)
    return false;

  unsigned hits = 0;
  for (unsigned i = 0; i < 32; i++) {
    SEXP string = strings[i * n / 32];
    int value;
    uint32_t id;
    if (!rws_timestamp(string, &value))
      return false;
    if (string != NA_STRING && !rws_table_get(&w->table, string, &id))
      hits++;
  }
  if (hits < 24 || periodic_strings(strings, n))
    return false;

  SEXP seconds = PROTECT(Rf_allocVector(INTSXP, n));
  int* values = INTEGER(seconds);
  /* What the ordinary string writer would do, without changing its
     table. The two-byte header and the 19 characters form one row. */
  rws_table* table = &w->dictionary;
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);
  text_trial plain = { w, w->workspace.work, 0, w->n_strings, NULL, false };
  plain.deltas = ordered_references(w, strings, n);
  if (w->policy.try_string_planes)
    plain.stride = 21;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP string = strings[i];
    if (!rws_timestamp(string, values + i)) {
      trim_dictionary(table);
      UNPROTECT(1);
      return false;
    }
    bool added;
    uint32_t* ref = rws_table_insert(table, string, &added);
    if (added) {
      if (string == NA_STRING)
        *ref = RWS_REFERENCE_NA;
      else if (!rws_table_get(&w->table, string, ref))
        *ref = plain.known;
    }
    trial_string(&plain, string, *ref);
  }
  size_t distinct = table->count;
  trim_dictionary(table);
  if (distinct <= (size_t) n / 2) {
    UNPROTECT(1);
    return false;
  }
  trial_flush(&plain);

  /* Leave room for the timestamp marker, the INT item and a block
     boundary. */
  size_t cost = integer_cost(w, seconds, plain.size);
  bool use = cost + 32 < plain.size;
  if (use) {
    /* A reader needn't look up the strings it has made. Give every
       nonmissing row a slot. Later references use the first one. */
    for (R_xlen_t i = 0; i < n; i++) {
      if (strings[i] == NA_STRING)
        continue;
      bool added;
      uint32_t* id = rws_table_insert(&w->table, strings[i], &added);
      if (added) {
        *id = w->n_strings;
        rws_writer_track_string(w, strings[i]);
      }
      w->n_strings++;
    }
    rws_add_feature(&w->versions, RWS_VERSION_TIMESTAMPS);
    rws_put_u8(w, tag);
    rws_put_varint(w, RWS_TIMESTAMP_MARKER);
    write_integers(w, seconds, pin);
  }
  UNPROTECT(1);
  return use;
}

typedef struct dated_string {
  SEXP string;
  rws_day day;
  uint32_t reference;
} dated_string;

static void extend_range(int range[2], int value)
{
  if (value < range[0])
    range[0] = value;
  if (value > range[1])
    range[1] = value;
}

/* The width of the range packed, with a code for a missing value. */
RWS_TAKES(range, 2)
static unsigned range_bits(const int range[2], bool missing)
{
  unsigned codes = (unsigned) (range[1] - range[0]) + 1 + missing;
  unsigned bits = 0;
  while ((1u << bits) < codes)
    bits++;
  RWS_TRUSTED_BOUND(bits <= 32, "the loop goes on only after a shift by 'bits', which is by less than 32");
  return bits;
}

/*
 * Dates as two INT items, their years and their days within the year. A
 * count of days saved a third as much: neither the seasons nor the few
 * different years show in it. See tools/dates.md.
 *
 * write_dictionary() has numbered the column's labels by now, up to one
 * more than it takes. Leave it the columns with fewer: their dates repeat,
 * and trials of them found next to nothing.
 */
RWS_TAKES(strings, n)
static bool write_dates(rws_writer* w, const SEXP* strings, R_xlen_t n, uint8_t tag, bool pin)
{
  size_t few = (size_t) n / 2 < RWS_DICTIONARY_MAX ? (size_t) n / 2 : RWS_DICTIONARY_MAX;
  if (!w->policy.try_dates || n < 1024 || n > RWS_TIMESTAMP_MAX || w->dictionary.count <= few ||
      (uint64_t) w->n_strings + n >= RWS_REFERENCE_NA)
    return false;

  unsigned present = 0;
  for (unsigned i = 0; i < 32; i++) {
    SEXP string = strings[i * n / 32];
    rws_day sampled;
    if (!rws_date(string, &sampled))
      return false;
    present += sampled.year != NA_INTEGER;
  }
  if (present < 8 || periodic_strings(strings, n))
    return false;

  /* What the strings cost, with the fast codec alone. */
  text_trial plain = { w, w->workspace.work, 0, w->n_strings, NULL, false };
  plain.fast = true;
  plain.deltas = ordered_references(w, strings, n);
  /* Dates in the order of an earlier column match its text. */
  rws_prefix window = { NULL, 0, 0 };
  if (w->policy.try_prefix) {
    window.bytes = rws_writer_scratch(w, RWS_TEXT_HISTORY_SIZE);
    start_window(w, &window);
    plain.window = &window;
  }
  if (w->policy.try_string_planes)
    plain.stride = 11;

  SEXP years = PROTECT(Rf_allocVector(INTSXP, n));
  SEXP days = PROTECT(Rf_allocVector(INTSXP, n));

  dated_string* entries = rws_writer_plan(w, (size_t) n * sizeof(dated_string));
  int* year = INTEGER(years);
  int* day = INTEGER(days);
  int year_range[2] = { INT_MAX, INT_MIN };
  int day_range[2] = { INT_MAX, INT_MIN };
  bool no_year = false, no_day = false;

  rws_table* table = &w->dictionary;
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);
  for (R_xlen_t i = 0; i < n; i++) {
    if (i + RWS_PREFETCH_AHEAD < n)
      RWS_PREFETCH(strings[i + RWS_PREFETCH_AHEAD]);
    bool added;
    uint32_t* id = rws_table_insert(table, strings[i], &added);
    if (added)
      *id = (uint32_t) table->count - 1;
    dated_string* e = &entries[*id];
    if (added) {
      e->string = strings[i];
      if (!rws_date(strings[i], &e->day)) {
        trim_dictionary(table);
        UNPROTECT(2);
        return false;
      }
      if (e->day.year == NA_INTEGER)
        no_year = true;
      else
        extend_range(year_range, e->day.year);
      if (e->day.day == NA_INTEGER)
        no_day = true;
      else
        extend_range(day_range, e->day.day);

      if (strings[i] == NA_STRING)
        e->reference = RWS_REFERENCE_NA;
      else if (!rws_table_get(&w->table, strings[i], &e->reference))
        e->reference = plain.known;
    }

    year[i] = e->day.year;
    day[i] = e->day.day;
    trial_string(&plain, strings[i], e->reference);
  }
  size_t distinct = table->count;
  trim_dictionary(table);
  trial_flush(&plain);

  /* Leave a sixteenth for the text codecs that this trial left out. The
     packed blocks are the most that the numbers can take: only measure
     them if that much does not win already. */
  size_t limit = plain.size - plain.size / 16;
  size_t cost = 64 + rws_packed_size((size_t) n, range_bits(year_range, no_year)) +
    rws_packed_size((size_t) n, range_bits(day_range, no_day));
  if (cost >= limit) {
    cost = 32 + integer_cost(w, years, limit);
    if (cost < limit)
      cost += integer_cost(w, days, limit - cost);
  }
  bool use = cost < limit;
  if (use) {
    /* Each date takes an id where the rows first use it, even if its
       string has an older one, which a reader cannot tell. */
    for (size_t i = 0; i < distinct; i++) {
      SEXP string = entries[i].string;
      if (string == NA_STRING)
        continue;
      bool added;
      uint32_t* id = rws_table_insert(&w->table, string, &added);
      if (added) {
        *id = w->n_strings;
        rws_writer_track_string(w, string);
      }
      w->n_strings++;
    }
    rws_add_feature(&w->versions, RWS_VERSION_DATES);
    rws_put_u8(w, tag);
    rws_put_varint(w, RWS_DATE_MARKER);
    write_integers(w, years, pin);
    write_integers(w, days, pin);
  }
  UNPROTECT(2);
  return use;
}

/*
 * A column of strings that spell whole numbers, while it is weighed.
 *
 * A column with few labels is left to the dictionaries. In one where
 * strings repeat, each is read once: 'first' has the row that each comes
 * from, in order of first use, and 'ids' its position there for each row.
 */
typedef struct digits_column {
  R_xlen_t n RWS_FIXED RWS_AT_MOST(RWS_DIGITS_ROWS);
  const SEXP* strings RWS_PLAIN RWS_HAS(n);
  rws_digits shape;
  bool repeat;
  bool real;         /* the numbers are doubles, not integers */
  void* numbers RWS_HAS(n * (4 + 4 * real)); /* of an R vector */
  unsigned longest;  /* number of digits */
  uint32_t* ids RWS_HAS(n); /* both NULL unless strings repeat */
  uint32_t* first RWS_HAS(n);
  uint32_t distinct RWS_AT_MOST(n);
} digits_column;

/* Whether a sample has enough different strings that are not in the
   stream already, and whether any of them repeat. A column that repeats
   an earlier one in its order is next to nothing as steps between
   references. */
static bool sample_digits(rws_writer* w, digits_column* c)
{
  /* a table of the size that write_dictionary() keeps */
  rws_table* table = &w->dictionary;
  trim_dictionary(table);
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);

  size_t n = (size_t) c->n;
  size_t count = n < 8192 ? n : 8192, present = 0, known = 0;
  uint64_t state = 0;
  for (size_t i = 0; i < count; i++) {
    /* Even steps can pass over every repeat of a sequence that comes
       round again, so take any row between two of them. */
    size_t start = i * n / count, next = (i + 1) * n / count;
    state = (state + i + 1) * UINT64_C(0x9e3779b97f4a7c15);
    SEXP string = c->strings[start + (size_t) (state >> 32) % (next - start)];
    if (string == NA_STRING)
      continue;

    bool added;
    uint32_t id;
    present++;
    *rws_table_insert(table, string, &added) = 0;
    if (added)
      known += rws_table_get(&w->table, string, &id);
  }

  c->repeat = table->count < present;
  size_t least = count < 2048 ? count / 2 : 1024;
  return table->count > least && !(known == table->count && ordered_references(w, c->strings, c->n));
}

/* A vector for the numbers. */
static SEXP allocate_numbers(const digits_column* c)
{
  return Rf_allocVector(c->real ? REALSXP : INTSXP, c->n);
}

RWS_REQUIRES(i < c->n)
static void put_number(const digits_column* c, R_xlen_t i, uint64_t value, bool missing)
{
  if (!c->real) {
    ((int*) c->numbers)[i] = missing ? NA_INTEGER : (int) value;
    return;
  }

  double number = (double) value;
  uint64_t bits;
  memcpy(&bits, &number, sizeof(bits));
  if (missing)
    bits = RWS_DIGITS_NA;
  memcpy((double*) c->numbers + i, &bits, sizeof(bits));
}

/* The numbers of the column and their least number of digits, or false if
   a string is not of its shape. '*wide' is then whether that is only for
   a number that is no int. */
static bool parse_digits(rws_writer* w, digits_column* c, bool* wide)
{
  rws_table* table = &w->dictionary;
  c->distinct = 0;
  if (c->repeat)
    rws_table_reset(table, RWS_DICTIONARY_BITS + 2);

  *wide = false;
  c->longest = 0;
  unsigned least = RWS_DIGITS_MAX, padded = 0;
  for (R_xlen_t i = 0; i < c->n; i++) {
    SEXP string = c->strings[i];
    if (c->repeat) {
      bool added;
      uint32_t* id = rws_table_insert(table, string, &added);
      if (added) {
        *id = c->distinct++;
        c->first[*id] = (uint32_t) i;
      }
      c->ids[i] = *id;
      if (!added) {
        if (c->real)
          memcpy((double*) c->numbers + i, (double*) c->numbers + c->first[*id], sizeof(double));
        else
          ((int*) c->numbers)[i] = ((int*) c->numbers)[c->first[*id]];
        continue;
      }
    } else if (i + RWS_PREFETCH_AHEAD < c->n) {
      RWS_PREFETCH(c->strings[i + RWS_PREFETCH_AHEAD]);
    }

    if (string == NA_STRING) {
      put_number(c, i, 0, true);
      continue;
    }

    unsigned length;
    uint64_t value;
    if (!rws_digits_value(&c->shape, string, &length, &value))
      return false;
    if (!c->real && value > INT32_MAX) {
      *wide = true;
      return false;
    }
    put_number(c, i, value, false);

    if (length < least)
      least = length;
    if (length > c->longest)
      c->longest = length;
    if (length > padded && length > 1 && CHAR(string)[c->shape.prefix] == '0')
      padded = length;
  }

  /* "007" and "7" would be the same number */
  c->shape.width = least;
  return padded <= least;
}

/* The reference that the ordinary writer has for a string, or a new one. */
static uint32_t trial_reference(const text_trial* trial, SEXP string)
{
  uint32_t reference;
  if (string == NA_STRING)
    return RWS_REFERENCE_NA;
  if (!rws_table_get(&trial->w->table, string, &reference))
    reference = trial->known;
  return reference;
}

/* About what 'n' strings take written out, from four blocks of them spread
   evenly, or from all of them if they fill no more: '*exact'. They are
   the column's, or those that 'rows' has if it is not NULL. */
RWS_TAKES(rows, n) RWS_REQUIRES(n <= c->n) RWS_TAKES(exact, 1)
static size_t text_cost(rws_writer* w, const digits_column* c, const uint32_t* rows, size_t n, bool* exact)
{
  text_trial trial = { w, w->workspace.work, 0, w->n_strings, NULL, false };
  if (rows == NULL)
    trial.deltas = ordered_references(w, c->strings, c->n);

  /* the header takes a byte for up to 15 bytes of text, or two */
  size_t text = c->shape.prefix + c->longest + c->shape.suffix;
  uint8_t header[RWS_VARINT_MAX];
  SEXP sample = R_NilValue;
  for (size_t i = 0; i < n && (sample == R_NilValue || sample == NA_STRING); i++)
    sample = c->strings[rows != NULL ? rows[i] : i];
  size_t stride = text + (size_t) (rws_encode_varint(header, string_header(sample)) - header);
  if (w->policy.try_string_planes && c->shape.width == c->longest && stride <= RWS_MAX_STRING_STRIDE)
    trial.stride = (unsigned) stride;

  size_t block = RWS_BLOCK_SIZE / (stride + 1);
  unsigned pieces = n > 4 * block ? 4 : 1;
  size_t take = pieces == 1 ? n : block;
  *exact = pieces == 1;
  for (unsigned p = 0; p < pieces; p++) {
    size_t start = pieces == 1 ? 0 : (n - take) / (pieces - 1) * p;
    for (size_t i = start; i < start + take; i++) {
      SEXP string = c->strings[rows != NULL ? rows[i] : i];
      trial_string(&trial, string, trial_reference(&trial, string));
    }
    trial_flush(&trial);
  }
  return (size_t) ((uint64_t) trial.size * n / (take * pieces));
}

typedef struct repeat_costs {
  size_t references;
  size_t indices;
} repeat_costs;

/*
 * About what a column that repeats strings takes past its labels: the
 * less of references, as write_strings() writes them, and indices, as a
 * dictionary has them. Both are compressed for one block of indices, three
 * quarters of the way down, and counted for every row.
 *
 * Compact mode matches references against those before them, which can
 * leave little of a sequence that comes round again. Numbers have no such
 * window, so this is what tells the two apart.
 */
static repeat_costs repeats(rws_writer* w, const digits_column* c)
{
  size_t n = (size_t) c->n;
  size_t take = n < RWS_INDEX_PIECE ? n : RWS_INDEX_PIECE;
  size_t start = n - take < n / 4 * 3 ? n - take : n / 4 * 3;
  bool prefix = w->policy.try_prefix;
  size_t before = prefix ? start : 0;
  if (before > RWS_PREFIX_SIZE / 4)
    before = RWS_PREFIX_SIZE / 4;

  size_t room = c->distinct * sizeof(uint32_t);
  uint32_t* references = rws_writer_scratch(w, room + (prefix ? RWS_TEXT_HISTORY_SIZE : 0));
  rws_prefix window = { prefix ? (uint8_t*) references + room : NULL, 0, 0 };
  text_trial trial = { w, w->workspace.work, 0, w->n_strings, NULL, false };
  for (uint32_t j = 0; j < c->distinct; j++) {
    references[j] = trial_reference(&trial, c->strings[c->first[j]]);
    if (references[j] == trial.known)
      trial.known++;
  }

  uint8_t* work = w->workspace.work;
  for (size_t i = start - before; i < start; i++) {
    uint32_t reference = references[c->ids[i]];
    if (reference == RWS_REFERENCE_NA)
      *trial.end++ = 0;
    else
      trial.end = encode_reference(trial.end, reference, trial.known);
    if ((size_t) (trial.end - work) > RWS_BLOCK_SIZE - RWS_VARINT_MAX || i + 1 == start) {
      rws_keep_prefix(&window, work, (size_t) (trial.end - work));
      trial.end = work;
    }
  }
  if (window.size != 0)
    trial.window = &window;
  trial.deltas = ordered_references(w, c->strings, c->n);
  for (size_t i = start; i < start + take; i++)
    trial_string(&trial, c->strings[i], references[c->ids[i]]);
  trial_flush(&trial);

  rws_prediction saved = rws_suspend_prediction(w);
  size_t indices = rws_matrix_cost(w, (const uint8_t*) (c->ids + start), take * sizeof(uint32_t), sizeof(uint32_t));
  w->prediction = saved;
  return (repeat_costs) {
    (size_t) ((uint64_t) trial.size * n / take),
    (size_t) ((uint64_t) indices * n / take)
  };
}

static size_t repeat_cost(rws_writer* w, const digits_column* c)
{
  repeat_costs costs = repeats(w, c);
  return costs.references < costs.indices ? costs.references : costs.indices;
}

/* Number the strings as a reader that makes them from their numbers does. */
static void track_digits(rws_writer* w, const digits_column* c)
{
  size_t n = c->repeat ? c->distinct : (size_t) c->n;
  uint32_t start = w->n_strings;
  for (size_t i = 0; i < n; i++) {
    SEXP string = c->strings[c->repeat ? c->first[i] : i];
    if (string == NA_STRING)
      continue;

    bool added;
    uint32_t* id = rws_table_insert(&w->table, string, &added);
    if (added)
      rws_writer_track_string(w, string);
    /* the first of these has the shortest steps to what comes next */
    if (added || *id < start)
      *id = w->n_strings;
    w->n_strings++;
  }
}

/*
 * Try the numbers that the strings of a column spell. This comes before
 * the dictionaries: the numbers have layouts of their own for values that
 * repeat, and are compared with what a dictionary would take.
 */
RWS_TAKES(strings, n)
static bool write_digits(rws_writer* w, const SEXP* strings, R_xlen_t n, uint8_t tag, bool pin, bool column)
{
  if (!w->policy.try_digits || n < 1024 || n > RWS_DIGITS_ROWS || (uint64_t) w->n_strings + n >= RWS_REFERENCE_NA)
    return false;

  digits_column c = { .n = n, .strings = strings };
  if (!rws_digits_shape(strings, n, &c.shape, &c.real) || !sample_digits(w, &c))
    return false;

  if (c.repeat) {
    /* which of the layouts below only QR takes, for a matrix */
    uint32_t* ids = rws_writer_plan(w, 2 * (size_t) n * sizeof(uint32_t));
    c.ids = ids;
    c.first = ids + n;
  }

  /* Allocate before reading the strings: a collection runs finalizers,
     which are R code that can change them. */
  PROTECT_INDEX held;
  SEXP numbers = allocate_numbers(&c);
  PROTECT_WITH_INDEX(numbers, &held);
  c.numbers = c.real ? (void*) REAL(numbers) : (void*) INTEGER(numbers);
  bool wide;
  bool use = parse_digits(w, &c, &wide);
  if (!use && wide) {
    c.real = true;
    REPROTECT(numbers = allocate_numbers(&c), held);
    c.numbers = REAL(numbers);
    use = parse_digits(w, &c, &wide);
  }
  /* The first rows and indices in the plan suffice from here on. */
  trim_dictionary(&w->dictionary);
  if (!use) {
    UNPROTECT(1);
    return false;
  }

  uint8_t kind = c.real ? RWS_REAL : RWS_INT;
  unsigned width = c.real ? sizeof(double) : sizeof(int);
  atomic_vector v = { (size_t) n, (size_t) n * width, c.numbers, width, kind, 0, NULL, false, NULL };
  uint64_t hash = 0;
  bool track = rws_tracks_payload(&w->histories.payloads, v.size);
  bool hit = track && find_payload(&w->histories.payloads, kind, v.data, v.size, &hash) >= 0;

  /* The strings first, as the plan for the numbers stays in the buffers. */
  bool exact;
  size_t text = text_cost(w, &c, c.first, c.repeat ? c.distinct : (size_t) n, &exact);
  if (c.repeat) {
    text += repeat_cost(w, &c);
    exact = false;
  }

  rws_layout layout = RWS_LAYOUT_REFERENCE;
  literal_plan plan;
  size_t cost = RWS_VARINT_MAX + 1;
  if (!hit) {
    rws_prediction saved = w->prediction;
    begin_literal(w, kind, v.n);
    rws_measure_literal(w, v.data, v.size);
    RWS_TRUSTED("only a matrix takes the plan again, and nothing the space of a plan that has won");
    layout = plan_literal(w, &v, column, false, &plan, &cost);
    if (cost == 0)
      cost = rws_payload_cost(w, v.data, v.size, width, SIZE_MAX);
    w->prediction = saved;
  }

  /* Leave room for the marker, the text around the digits and a block
     boundary, and more where the strings were only sampled. */
  cost += 32 + c.shape.prefix + c.shape.suffix;
  if (cost >= text - (exact ? 0 : text / 20)) {
    rws_forget_measured(w);
    rws_forget_parts(w);
    UNPROTECT(1);
    return false;
  }

  track_digits(w, &c);
  rws_add_feature(&w->versions, RWS_VERSION_DIGITS);
  rws_put_u8(w, tag);
  rws_put_varint(w, RWS_DIGITS_MARKER);
  rws_put_u8(w, (uint8_t) (c.shape.width | (c.repeat ? RWS_DIGITS_REPEAT : 0)));
  rws_put_u8(w, (uint8_t) c.shape.prefix);
  rws_put_u8(w, (uint8_t) c.shape.suffix);
  rws_put_bytes(w, c.shape.affix, c.shape.prefix + c.shape.suffix);

  /* as write_atomic() writes a vector without attributes */
  rws_put_u8(w, kind);
  RWS_TRUSTED("it frees nothing unless it writes a reference, and then there is no plan");
  if (!hit || !payload_reference(w, kind, v.data, v.size, 0, &hash)) {
    /* Only a literal can lend its storage to later blocks. */
    rws_writer_keep(w, numbers);
    begin_literal(w, kind, v.n);
    if (pin)
      rws_pin_rows(w, v.data, v.n, width);
    write_planned(w, &v, layout, &plan, R_NilValue);
    rws_remember_literal(&w->histories, kind, v.data, v.size, hash, 0, 0, NULL);
    rws_remember_context(&w->histories, kind, v.data, v.n, true, NULL);
    finish_literal(w);
  }
  UNPROTECT(1);
  return true;
}

/* About what a column of strings that the stream has already takes, from
   the rows three quarters of the way down and those before them. */
RWS_TAKES(strings, n)
static size_t known_strings_cost(rws_writer* w, const SEXP* strings, R_xlen_t n)
{
  R_xlen_t rows = n < 2 * (R_xlen_t) RWS_INDEX_PIECE ? n : 2 * (R_xlen_t) RWS_INDEX_PIECE;
  R_xlen_t start = n - rows < n / 4 * 3 - rows / 2 ? n - rows : n / 4 * 3 - rows / 2;
  digits_column c = { .n = rows, .strings = strings + (start > 0 ? start : 0) };
  uint32_t* ids = rws_writer_plan(w, 2 * (size_t) rows * sizeof(uint32_t));
  c.ids = ids;
  c.first = ids + rows;

  rws_table* table = &w->dictionary;
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);
  for (R_xlen_t i = 0; i < rows; i++) {
    bool added;
    uint32_t* id = rws_table_insert(table, c.strings[i], &added);
    if (added) {
      *id = c.distinct++;
      c.first[*id] = (uint32_t) i;
    }
    c.ids[i] = *id;
  }
  repeat_costs costs = repeats(w, &c);
  size_t cost = (size_t) ((uint64_t) costs.references * (uint64_t) n / (uint64_t) rows);

  /* what write_dictionary() can have, with at least two bytes for a label */
  if (c.distinct <= RWS_DICTIONARY_MAX && c.distinct <= (uint64_t) n / 2) {
    size_t indices = (size_t) ((uint64_t) costs.indices * (uint64_t) n / (uint64_t) rows) + 2 * (size_t) c.distinct;
    if (indices < cost)
      cost = indices;
  }
  return cost;
}

/*
 * A column that has the rows of an earlier one, by the map that the numeric
 * columns of its table found: see rws_plan_rows(). It takes no part in that
 * search, so a table without a map pays nothing here.
 *
 * Next to a map that some column pays for, this one is a few bytes, which is
 * less than its strings take in any other way. Otherwise it has to pay for
 * the map itself.
 */
RWS_TAKES(strings, n)
static bool write_string_rows(rws_writer* w, const SEXP* strings, R_xlen_t n, uint8_t tag, uintptr_t name)
{
  if (!name || !w->policy.try_string_rows)
    return false;

  unsigned slot;
  bool use = rws_find_string_rows(w, name, strings, (size_t) n, &slot) &&
             (rws_map_is_paid(w) || rws_map_cost(w) < known_strings_cost(w, strings, n));
  if (use) {
    rws_put_u8(w, tag);
    rws_write_string_rows(w, slot, (size_t) n);
  }
  return use;
}

/* 'elements' as for write_atomic() */
static RWS_NOINLINE void write_character(rws_writer* w, SEXP x, SEXP elements, uint8_t tag, uintptr_t name, bool column)
{
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(elements);
  const SEXP* strings = STRING_PTR_RO(elements);
  bool pin = name != 0;
  bool noted = w->policy.try_qr_lookups && (tag & RWS_FLAG_SHARED) && elements == x && !ALTREP(x) && n >= FIT_MIN_ROWS;
  if (noted)
    note_fit_source(w, x, strings, (size_t) n * sizeof(SEXP));
  rws_category(w, RWS_STAT_character);
  if (!w->blocks || !write_string_rows(w, strings, n, tag, name)) {
    bool chunks_save = false;
    if (!w->blocks || (!write_digits(w, strings, n, tag, pin, column) &&
                       !write_dictionary(w, strings, n, tag, column, &chunks_save) &&
                       !write_dates(w, strings, n, tag, pin) &&
                       !write_chunks(w, strings, n, tag, chunks_save) && !write_timestamps(w, strings, n, tag, pin)))
      write_strings(w, strings, n, tag);
    /* With a fit to predict from, keep shared vectors and nested columns
       for lookup by identity. Without one avoid extra copies of string
       pointers at callbacks. Nested columns cannot shadow the parent's
       named sources. */
    bool predictor = w->n_coefficients && ((tag & RWS_FLAG_SHARED) || (w->filling && w->filling->names));
    rws_cache_strings(&w->histories, name || predictor ? strings : NULL, (size_t) n, name, NULL);
  }
  rws_category(w, RWS_STAT_metadata);
}

static bool is_wrapper(rws_writer* w, SEXP x, SEXPTYPE type);
static bool plain_wrapper(SEXP x);

/* The vector that holds the elements of 'x' as they are written: 'x', or
   the vector inside a wrapper that knows nothing about it, which is
   written as that vector. NULL for any other ALTREP object. Asking such a
   wrapper for its data would make it copy what it shares, as of R 4.6.2.
   Nothing here runs package code. */
SEXP rws_plain_elements(rws_writer* w, SEXP x)
{
  if (!ALTREP(x))
    return x;

  /* before is_wrapper(), which would ready the writer for package code */
  if (ALTREP(R_altrep_data1(x)) || !is_wrapper(w, x, TYPEOF(x)) || !plain_wrapper(x))
    return NULL;
  return R_altrep_data1(x);
}

/* The vector that holds the bytes of a column of a table, if the column
   can take part in row maps: the column, or the vector inside a wrapper
   that write_held() writes as that vector. Asking such a wrapper for its
   data would make it copy what it shares, as of R 4.6.2. NULL for any
   other column. A matrix-valued column has its own layout trial and its
   flattened length can differ from the number of rows in the enclosing
   frame. Nothing here runs package code. */
SEXP rws_row_column(rws_writer* w, SEXP x)
{
  SEXP elements = rws_plain_elements(w, x);
  if (elements == NULL)
    return NULL;

  bool numeric = TYPEOF(elements) == INTSXP || TYPEOF(elements) == REALSXP;
  return numeric && rws_map_attributes(x, find_attribute, R_DimSymbol) == NULL ? elements : NULL;
}

static R_xlen_t class_index(rws_writer* w, SEXP classes);

/* Whether a class wrapper writes 'x', which then registers none of
   its data: see write_custom(). Nothing here may run package code, so a
   class vector that is ALTREP is not looked at, and 'unknown' is the
   answer for it. */
bool rws_has_class_wrapper(rws_writer* w, SEXP x, bool unknown)
{
  /* The class decides, with or without the object bit: see maybe_wrapped(). */
  if (w->wrappers == NULL)
    return false;

  SEXP classes = rws_map_attributes(x, find_attribute, R_ClassSymbol);
  if (classes != NULL && ALTREP(classes))
    return unknown;
  return classes != NULL && class_index(w, classes) >= 0;
}

/* Whether the row column items[i] of a table will be written as a
   reference, or through a class wrapper: to an object or a wrapper's
   data written before, to an earlier column of the table or one that
   shares its data, or to a payload, including that of the 'n' elements of
   'width' bytes being written as a literal. That literal can be ALTREP
   data, so only its bytes are passed. Keep in step with write_value() and
   write_atomic(). */
bool rws_written_before(rws_writer* w, const SEXP* items, size_t i, const void* literal, size_t n, unsigned width)
{
  SEXP x = items[i];
  SEXP elements = rws_row_column(w, x);
  if (elements == NULL)
    rws_error("rws: internal error: a row column has no data");

  uint32_t id;
  if (rws_table_get(&w->table, x, &id) || rws_table_get(&w->data_written, x, &id))
    return true;
  /* A wrapper whose data went out with another object is RWS_SAME_DATA. */
  if (elements != x && rws_maybe_shared(elements) &&
      (rws_table_get(&w->table, elements, &id) || rws_table_get(&w->data_written, elements, &id)))
    return true;
  /* Where the class cannot be looked at, keep the pin. */
  if (rws_has_class_wrapper(w, x, false))
    return true;
  for (size_t k = 0; k < i; k++) {
    if (items[k] == x)
      return true;
    if ((items[k] == elements || rws_row_column(w, items[k]) == elements) && !rws_has_class_wrapper(w, items[k], true))
      return true;
  }

  const rws_payloads* cache = &w->histories.payloads;
  uint8_t kind = TYPEOF(elements) == INTSXP ? RWS_INT : RWS_REAL;
  unsigned element = kind == RWS_INT ? sizeof(int) : sizeof(double);
  size_t size = (size_t) XLENGTH(elements) * element;
  if (!rws_tracks_payload(cache, size))
    return false;

  const void* data = DATAPTR_RO(elements);
  if (width == element && n * width == size && memcmp(literal, data, size) == 0)
    return true;

  /* Hash only a column that some payload matches in size. */
  for (unsigned j = 0; j < cache->count; j++) {
    unsigned slot = (cache->next + RWS_PAYLOAD_SLOTS - 1 - j) % RWS_PAYLOAD_SLOTS;
    const rws_payload* entry = &cache->slots[slot];
    if (entry->size == size && entry->kind == kind) {
      uint64_t hash;
      return find_payload(cache, kind, data, size, &hash) >= 0;
    }
  }
  return false;
}

/* Whether 'x' has the class 'name', by a class that is not ALTREP: one that
   is can run code of a package. */
static bool has_class(SEXP x, const char* name)
{
  if (!Rf_isObject(x))
    return false;
  SEXP classes = rws_map_attributes(x, find_attribute, R_ClassSymbol);
  if (!classes || TYPEOF(classes) != STRSXP || ALTREP(classes))
    return false;
  for (R_xlen_t i = 0; i < XLENGTH(classes); i++) {
    if (strcmp(CHAR(STRING_ELT(classes, i)), name) == 0)
      return true;
  }
  return false;
}

/* Whether a list is a data frame, whose elements are then columns. */
static bool is_table(SEXP x)
{
  return has_class(x, "data.frame");
}

/* Leave ALTREP classes and names to their ordinary serialization path. */
static SEXP frame_names(SEXP x, R_xlen_t n)
{
  if (n < 2 || n > 256 || !Rf_isObject(x))
    return NULL;
  SEXP classes = rws_map_attributes(x, find_attribute, R_ClassSymbol);
  if (!classes || TYPEOF(classes) != STRSXP || ALTREP(classes))
    return NULL;
  for (R_xlen_t i = 0; i < XLENGTH(classes); i++) {
    if (strcmp(CHAR(STRING_ELT(classes, i)), "data.frame") == 0) {
      SEXP names = rws_map_attributes(x, find_attribute, R_NamesSymbol);
      if (names && TYPEOF(names) == STRSXP && !ALTREP(names) && XLENGTH(names) == n)
        return names;
    }
  }
  return NULL;
}

/*
 * Whether the elements of a list are being written further out already as
 * they are gone through again, by a wrapper around the list that one of
 * them leads to. The wrapper is written as a list, or around a twin of the
 * list (see write_wrapper_data()). Elements with no references of their
 * own have no ids (see write_held()), and in a chain of such wrappers,
 * each reached inside the one before, every one would write them all
 * again. So the elements of this pass get ids, and every pass further out
 * refers to them from here on. Those that it has written already are
 * still written twice.
 */
static bool elements_repeated(rws_writer* w, SEXP elements)
{
  bool repeated = false;
  for (rws_filling* f = w->filling; f != NULL; f = f->previous) {
    if (f->list == elements) {
      f->ids = true;
      repeated = true;
    }
  }

  return repeated;
}

/* Keep lookahead to plain columns, allowing simple attributes such
   as factor levels or a time zone, and the wrappers that R makes to
   change those. A nested object could run a wrapper or refer back to the
   table while it is only partly written. */
static SEXP complex_attribute(SEXP name, SEXP value, void* data)
{
  (void) name;
  (void) data;
  return TYPEOF(value) == STRSXP && !ALTREP(value) && !rws_has_attributes(value) ? NULL : value;
}

RWS_TAKES(items, n) RWS_ENSURES_IF_TRUE(n <= RWS_ORDER_MAX_COLUMNS)
static bool orderable(rws_writer* w, const SEXP* items, R_xlen_t n)
{
  /* A row map can pin sources until their columns have been written.
     Its lookahead relies on the order in the original list. */
  if (n < 3 || n > RWS_ORDER_MAX_COLUMNS || (w->histories.derived && w->histories.derived->map.rows))
    return false;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP x = items[i];
    int type = TYPEOF(x);
    if ((type != INTSXP && type != REALSXP && type != STRSXP && type != LGLSXP) || rws_plain_elements(w, x) == NULL)
      return false;
    R_xlen_t rows = XLENGTH(x);
    RWS_TRUSTED("the first was let in before the others are compared with it");
    if (rows < RWS_CONTEXT_SAMPLE_ROWS || rows > RWS_ORDER_MAX_ROWS || rows != XLENGTH(items[0]))
      return false;
    if (rws_has_attributes(x) && (rws_has_class_wrapper(w, x, true) || rws_map_attributes(x, complex_attribute, NULL)))
      return false;
  }
  return true;
}

static uint8_t vector_kind(SEXPTYPE type);

/* Only check the column that a move aims to compress, after its cheap
   screen. A reference to the object, its backing data or an equal
   payload needs no predictor. Other columns may still benefit. */
bool rws_column_is_reference(rws_writer* w, const SEXP* items, unsigned prefix, SEXP x)
{
  uint32_t id;
  if (rws_table_get(&w->table, x, &id) ||
      (w->data_written.count && rws_maybe_shared(x) && rws_table_get(&w->data_written, x, &id)))
    return true;

  /* A wrapper whose data went out with another object is RWS_SAME_DATA. */
  SEXP elements = rws_plain_elements(w, x);
  if (elements != x && rws_maybe_shared(elements) &&
      (rws_table_get(&w->table, elements, &id) || rws_table_get(&w->data_written, elements, &id)))
    return true;

  /* The unchanged prefix has no object IDs yet. */
  for (unsigned j = 0; j < prefix; j++)
    if (rws_plain_elements(w, items[j]) == elements)
      return true;

  const rws_payloads* cache = &w->histories.payloads;
  if (!cache->count || TYPEOF(x) == STRSXP)
    return false;
  uint8_t kind = vector_kind(TYPEOF(x));
  size_t size = (size_t) XLENGTH(x) * payload_width(kind);
  uint64_t hash;
  return rws_tracks_payload(cache, size) && find_payload(cache, kind, DATAPTR_RO(elements), size, &hash) >= 0;
}

/* ---- fits ---- */

/* A vector that can be written as a replay: what a reader gets for it has
   these bytes, which is not known of one that a class wrapper writes.
   Nothing here runs package code. */
static bool fit_vector(rws_writer* w, SEXP x, SEXPTYPE type, size_t n)
{
  return x != NULL && (SEXPTYPE) TYPEOF(x) == type && !ALTREP(x) && (size_t) XLENGTH(x) == n &&
    !rws_has_class_wrapper(w, x, true);
}

static bool fit_written(rws_writer* w, SEXP x)
{
  uint32_t id;
  return rws_table_get(&w->table, x, &id) || rws_table_get(&w->data_written, x, &id);
}

static bool attributes_hold_values(SEXP x);

/* The vector that holds what a reader gets as the element 'x', if a replay
   can be computed from it: 'x', or the vector inside a wrapper that
   write_held() writes as that vector. lm.fit() names the columns of a
   pivoted matrix, which wraps it. NULL for any other element, and for a
   wrapper whose data have gone out: it is written as a reference to them.
   What else has the data does not matter if it is still to be written, as
   it then refers to what went out of 'x', unless attributes that can lead
   back make write_held() keep the wrapper for that. Nothing here runs
   package code. */
static SEXP fit_source(rws_writer* w, SEXP x, SEXPTYPE type, size_t n)
{
  if (x == NULL || (SEXPTYPE) TYPEOF(x) != type)
    return NULL;

  SEXP data = x;
  if (ALTREP(x)) {
    data = R_altrep_data1(x);
    /* before is_wrapper(), which would ready the writer for package code */
    if (ALTREP(data) || !is_wrapper(w, x, type) || !plain_wrapper(x) || fit_written(w, data))
      return NULL;
    if (rws_maybe_shared(data) && rws_has_attributes(x) && !attributes_hold_values(x))
      return NULL;
  }

  return (size_t) XLENGTH(data) == n && !rws_has_class_wrapper(w, x, true) ? data : NULL;
}

/* The names of a list on the way to such a vector, or NULL if it has no
   name for each element. A list that a class wrapper writes is asked for
   separately. */
static SEXP fit_names(SEXP x)
{
  if (TYPEOF(x) != VECSXP || ALTREP(x))
    return NULL;

  SEXP names = rws_map_attributes(x, find_attribute, R_NamesSymbol);
  if (names == NULL || TYPEOF(names) != STRSXP || ALTREP(names) || XLENGTH(names) != XLENGTH(x))
    return NULL;
  return names;
}

static R_xlen_t fit_position(SEXP names, const char* name)
{
  for (R_xlen_t i = 0; i < XLENGTH(names); i++) {
    if (strcmp(CHAR(STRING_ELT(names, i)), name) == 0)
      return i;
  }
  return -1;
}

/* Whether a vector with 'hash' that has gone out already went out as
   itself, with what it has now: see note_fit_source(). */
static bool fit_source_kept(rws_writer* w, SEXP x, uint64_t hash)
{
  uint32_t at;
  if (!rws_table_get(&w->fit_sources, x, &at))
    return false;
  /* no callback since it went out, or the same after those there were */
  return at >= w->fit_hashed || w->fit_kept[at].hash == hash;
}

/* Takes 'data' as the vector that a part of the fit is replayed from, and
   the positions that lead to the element that has it: 'outer' in the fit,
   and then 'inner' in the list 'way', if the element is not in the fit
   itself. False if there is no such vector. */
static bool fit_place(rws_fit* fit, int part, SEXP element, SEXP data, SEXP way, R_xlen_t outer, R_xlen_t inner)
{
  if (data == NULL)
    return false;

  fit->elements[part] = element;
  fit->parts[part] = data;
  fit->ways[part] = way;
  fit->places[part].depth = way == NULL ? 1 : 2;
  fit->places[part].at[0] = (uint32_t) outer;
  fit->places[part].at[1] = way == NULL ? 0 : (uint32_t) inner;
  return true;
}

/*
 * What a writer has seen of a vector that a fit is replayed from, which
 * is what a reader then has. A reader finds the vector by its place, and
 * computes from what it read there. R code that runs between the trial
 * and the vectors to replay can change a vector before it goes out, and
 * put it back afterwards, or do the same to an element of a list on the
 * way. So nothing is taken from how things are when the replay is
 * written: each of these is seen when it happens.
 */
enum {
  FIT_WENT_OUT = 1, /* the element went out as itself, with what the trial computed from */
  FIT_IN_PLACE = 2, /* the list that has the element wrote it in its position */
  FIT_ON_WAY = 4    /* the fit wrote that list in its position, if it is not that list */
};

/* 'x' is about to go out as a vector of its own, with 'size' bytes at
   'data', and nothing runs before it does. One that goes out as the data
   of a wrapper around it, and is read as a wrapper itself, does not come
   here as 'x'. */
static RWS_NOINLINE void fit_went_out(rws_writer* w, SEXP x, const void* data, size_t size)
{
  for (rws_fit* fit = w->fit; fit != NULL; fit = fit->outer) {
    for (int part = 0; part < RWS_FIT_PARTS; part++) {
      if (fit->elements[part] != x || fit->parts[part] == NULL)
        continue;
      if (fit->callbacks == w->callbacks || rws_hash_bytes(data, size) == fit->hashes[part])
        fit->seen[part] |= FIT_WENT_OUT;
      else
        fit->spoiled = true;
    }
  }
}

/* Whether 'x' is a list between 'fit' and a vector it is replayed from. */
static bool fit_way(const rws_fit* fit, SEXP x)
{
  for (int part = 0; part < RWS_FIT_PARTS; part++) {
    if (fit->ways[part] == x)
      return true;
  }
  return false;
}

/* 'list', which is the list of 'fit' or one that fit_way() knows, is about
   to write 'item', or a reference to it, as its element 'i'. */
static RWS_NOINLINE void fit_wrote(rws_fit* fit, SEXP list, R_xlen_t i, SEXP item)
{
  for (int part = 0; part < RWS_FIT_PARTS; part++) {
    if (fit->parts[part] == NULL)
      continue;

    const rws_fit_place* place = &fit->places[part];
    SEXP way = fit->ways[part];
    if (list == fit->list && i == (R_xlen_t) place->at[0]) {
      if (item != (way != NULL ? way : fit->elements[part]))
        fit->spoiled = true;
      fit->seen[part] |= way != NULL ? FIT_ON_WAY : FIT_IN_PLACE;
    } else if (list == way && i == (R_xlen_t) place->at[1]) {
      if (item != fit->elements[part])
        fit->spoiled = true;
      fit->seen[part] |= FIT_IN_PLACE;
    }
  }
}

/*
 * Whether 'x', which is the effects or the residuals of 'fit', can go out
 * as a replay: whether a reader has, where the places lead it, the vectors
 * that the trial computed 'x' from, and 'x' is still what the trial
 * compared. Nothing runs from here until the literal ends.
 *
 * A reader replays 'x' from what it has read, which no other code can
 * reach until the reader gives that code something it has read: see
 * before_handover() in rws-read.c. That code can change a vector that it
 * reaches, and what it changed would not replay, so after an item that a
 * reader hands to an unwrap method, or to R's unserialization of what
 * has a vector of a package's ALTREP class in it, 'x' is written as it is
 * too: see reads_package_altrep(). What R reads other compiled code from
 * is not counted, which a session that keeps the source of its functions
 * has in most of them: R runs no code of a package on it.
 */
static bool fit_unchanged(rws_writer* w, const rws_fit* fit, SEXP x)
{
  if (w->handed_over || fit->spoiled)
    return false;

  for (int part = 0; part < RWS_FIT_PARTS; part++) {
    int seen = FIT_WENT_OUT | FIT_IN_PLACE | (fit->ways[part] != NULL ? FIT_ON_WAY : 0);
    if (fit->parts[part] != NULL && fit->seen[part] != seen)
      return false;
  }

  RWS_TRUSTED_PLAIN(x, "it is one of the two that fit_vector() let in");
  return fit->callbacks == w->callbacks ||
    rws_fit_hash(x) == (x == fit->residuals ? fit->residuals_hash : fit->effects_hash);
}

/* Room for 'count' more doubles after those of the fits being written. */
static double* fit_scalars(rws_writer* w, size_t count)
{
  size_t needed = w->n_fit_scalars + count;
  if (needed > w->fit_scalars_capacity) {
    double* scalars = realloc(w->fit_scalars, needed * sizeof(double));
    if (scalars == NULL)
      rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) (needed * sizeof(double)));
    w->fit_scalars_capacity = needed;
    w->fit_scalars = scalars;
  }
  return w->fit_scalars + w->n_fit_scalars;
}

/*
 * Whether the list 'x' holds a fit as lm() returns one, whose effects or
 * residuals follow from its other elements (see rws-qr.c): then 'fit' has
 * what writes them, and 'order' puts every element that they follow from
 * ahead of them. A reader computes them from the elements it has read, so
 * one that comes after what it follows from in neither order is written as
 * it is. The elements are found by name, and nothing is asked of the class.
 * Out of line, to keep it out of the way of every other list.
 */
RWS_TAKES(items, n)
static RWS_NOINLINE bool plan_fit(rws_writer* w, SEXP x, SEXP names, const SEXP* items, R_xlen_t n, rws_fit* fit,
                                  rws_column_order* order)
{
  if (w->handed_over)
    return false;

  R_xlen_t at_qr = -1, at_effects = -1, at_residuals = -1, at_model = -1, at_y = -1, at_weights = -1, at_offset = -1;
  for (R_xlen_t i = 0; i < n; i++) {
    const char* name = CHAR(STRING_ELT(names, i));
    if (strcmp(name, "qr") == 0)
      at_qr = i;
    else if (strcmp(name, "effects") == 0)
      at_effects = i;
    else if (strcmp(name, "residuals") == 0)
      at_residuals = i;
    else if (strcmp(name, "model") == 0)
      at_model = i;
    else if (strcmp(name, "y") == 0)
      at_y = i;
    else if (strcmp(name, "weights") == 0)
      at_weights = i;
    else if (strcmp(name, "offset") == 0)
      at_offset = i;
  }
  if (at_qr < 0 || (at_effects < 0 && at_residuals < 0) || (at_model < 0 && at_y < 0))
    return false;

  /* asked of the few lists that have the names */
  if (rws_has_class_wrapper(w, x, true))
    return false;

  memset(fit, 0, sizeof(*fit));

  /* the matrix, what dqrdc2 kept of each reflection, and the rank */
  SEXP qr = items[at_qr];
  SEXP qr_names = rws_has_class_wrapper(w, qr, true) ? NULL : fit_names(qr);
  if (qr_names == NULL)
    return false;
  /* A list on the way that has an id is written here as a reference. It
     can be one whose elements are still being written, which a reader
     then has without the ones to come, and what it wrote in a position
     was not seen: see fit_wrote(). */
  if (fit_written(w, qr))
    return false;
  R_xlen_t at_matrix = fit_position(qr_names, "qr");
  R_xlen_t at_aux = fit_position(qr_names, "qraux");
  R_xlen_t at_rank = fit_position(qr_names, "rank");
  if (at_matrix < 0 || at_aux < 0 || at_rank < 0)
    return false;

  SEXP matrix = VECTOR_ELT(qr, at_matrix);
  SEXP rank = VECTOR_ELT(qr, at_rank);
  SEXP dim = TYPEOF(matrix) == REALSXP ? rws_map_attributes(matrix, find_attribute, R_DimSymbol) : NULL;
  if (!readable_dim(dim) || XLENGTH(dim) != 2 || TYPEOF(rank) != INTSXP || ALTREP(rank) || XLENGTH(rank) != 1)
    return false;
  int rows = INTEGER_ELT(dim, 0), columns = INTEGER_ELT(dim, 1), steps = INTEGER(rank)[0];
  if (rows < FIT_MIN_ROWS || columns < 1 || steps < 1 || steps > columns || steps > RWS_QR_MAX_COLUMNS ||
      steps >= rows)
    return false;
  size_t rows_ = (size_t) rows;
  SEXP aux = VECTOR_ELT(qr, at_aux);
  SEXP matrix_data = fit_source(w, matrix, REALSXP, rows_ * (size_t) columns);
  SEXP aux_data = fit_source(w, aux, REALSXP, (size_t) columns);
  if (!fit_place(fit, RWS_FIT_QR, matrix, matrix_data, qr, at_qr, at_matrix) ||
      !fit_place(fit, RWS_FIT_AUX, aux, aux_data, qr, at_qr, at_aux))
    return false;
  fit->rows = rows_;
  fit->steps = (size_t) steps;

  /* the response: kept by itself, or the first column of the model frame */
  R_xlen_t at_response = at_y, in_model = -1;
  SEXP response = at_y >= 0 ? items[at_y] : NULL;
  if (at_y < 0) {
    SEXP model = items[at_model];
    if (TYPEOF(model) != VECSXP || ALTREP(model) || XLENGTH(model) < 1 || rws_has_class_wrapper(w, model, true) ||
        fit_written(w, model))
      return false;
    response = VECTOR_ELT(model, 0);
    at_response = at_model;
    in_model = 0;
  }
  SEXP response_data = fit_source(w, response, REALSXP, rows_);
  if (response_data == NULL)
    response_data = fit_source(w, response, INTSXP, rows_);
  if (!fit_place(fit, RWS_FIT_RESPONSE, response, response_data, at_y < 0 ? items[at_model] : NULL, at_response,
                 in_model))
    return false;

  /* a fit that has either was computed with it */
  if (at_weights >= 0) {
    SEXP data = fit_source(w, items[at_weights], REALSXP, rows_);
    if (!fit_place(fit, RWS_FIT_WEIGHTS, items[at_weights], data, NULL, at_weights, -1))
      return false;
  }
  if (at_offset >= 0) {
    SEXP data = fit_source(w, items[at_offset], REALSXP, rows_);
    if (!fit_place(fit, RWS_FIT_OFFSETS, items[at_offset], data, NULL, at_offset, -1))
      return false;
  }

  /* What the trial computes from, and whether a reader has one that went
     out before the fit as it is now. */
  for (int part = 0; part < RWS_FIT_PARTS; part++) {
    SEXP source = fit->parts[part];
    if (source == NULL)
      continue;
    fit->hashes[part] = rws_fit_hash(source);
    if (!fit_written(w, fit->elements[part]))
      continue;
    if (!fit_source_kept(w, fit->elements[part], fit->hashes[part]))
      return false;
    fit->seen[part] = FIT_WENT_OUT;
  }

  /* one that has gone out is written as a reference to it */
  SEXP effects = at_effects >= 0 ? items[at_effects] : NULL;
  SEXP residuals = at_residuals >= 0 ? items[at_residuals] : NULL;
  if (!fit_vector(w, effects, REALSXP, rows_) || fit_written(w, effects))
    effects = NULL;
  if (!fit_vector(w, residuals, REALSXP, rows_) || fit_written(w, residuals) || residuals == effects)
    residuals = NULL;
  if (effects == NULL && residuals == NULL)
    return false;

  /* Every element that the vectors follow from goes ahead of the first of
     them: those after it, from the nearest one on to the last. What
     follows the last stays where it is: a reader that hands one of those
     to other code has read the vectors by then, as in the fit's own
     order. */
  R_xlen_t sources[] = { at_qr, at_response, at_weights, at_offset };
  R_xlen_t first = effects == NULL || (residuals != NULL && at_residuals < at_effects) ? at_residuals : at_effects;
  R_xlen_t middle = n, last = -1;
  for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
    if (sources[i] > first && sources[i] < middle)
      middle = sources[i];
    if (sources[i] > last)
      last = sources[i];
  }
  if (effects != NULL && at_effects > middle)
    effects = NULL;
  if (residuals != NULL && at_residuals > middle)
    residuals = NULL;

  double* scalars = fit_scalars(w, rws_fit_room(fit));
  unsigned found = rws_plan_fit(
    w,
    fit,
    effects != NULL ? DATAPTR_RO(effects) : NULL,
    residuals != NULL ? DATAPTR_RO(residuals) : NULL,
    scalars
  );
  if (found == 0)
    return false;

  fit->list = x;
  fit->effects = found & RWS_FIT_HAS_EFFECTS ? effects : NULL;
  fit->residuals = found & RWS_FIT_HAS_RESIDUALS ? residuals : NULL;
  if (fit->effects != NULL)
    fit->effects_hash = rws_fit_hash(effects);
  if (fit->residuals != NULL)
    fit->residuals_hash = rws_fit_hash(residuals);
  fit->effects_at = at_effects;
  fit->residuals_at = at_residuals;
  fit->scalars = w->n_fit_scalars;
  fit->callbacks = w->callbacks;
  if (middle < n)
    *order = (rws_column_order) { (unsigned) first, (unsigned) middle, (unsigned) last + 1 };
  return true;
}

/* ---- glm fits ---- */

/* A fit has at least the elements that glm.fit() returns, and a reader
   takes another order for no more than 256. */
#define GLM_MIN_ELEMENTS 16
#define GLM_MAX_ELEMENTS 256

/* The element of the list that a place leads to, or NULL if the lists on
   the way are no longer what they were. */
static SEXP glm_element(SEXP list, const rws_fit_place* place)
{
  SEXP x = list;
  for (unsigned i = 0; i < place->depth; i++) {
    if (TYPEOF(x) != VECSXP || ALTREP(x) || (R_xlen_t) place->at[i] >= XLENGTH(x))
      return NULL;
    x = VECTOR_ELT(x, (R_xlen_t) place->at[i]);
  }
  return x;
}

/* The data of an element that 'fit' found at 'place', if its list still
   has the element there, with the vector that had its data: C code that a
   callback ran can have put another in its place, and nothing else then
   keeps the vector. */
static const void* glm_held(const rws_glm* fit, SEXP element, SEXP data, const rws_fit_place* place)
{
  if (element == NULL || glm_element(fit->list, place) != element)
    return NULL;
  if (element != data && R_altrep_data1(element) != data)
    return NULL;
  return DATAPTR_RO(data);
}

/*
 * Whether a reader has what the element that the list of 'fit' is writing
 * is computed from as it is here. The linear predictors and the weights
 * are computed from what the stream holds of a QR matrix, whatever has
 * run. The fitted values and the residuals are computed from vectors that
 * a reader has in memory, at places in the list.
 *
 * A reader has at a place the bytes that went out of it, and write_atomic()
 * took their hash as they did. So a vector counts only if its bytes went
 * out of its own place, and it has those bytes now. R code that ran in
 * between can have changed it, or put another in its place for a while:
 * then nothing went out of the place, or the hash differs. One that was
 * written before its place was reached goes out of it as a reference, and
 * is not computed from, whatever a reader makes of the reference.
 *
 * A reader computes from what it has read, which other code can reach
 * once the reader hands that code something: see fit_unchanged().
 */
static bool glm_unchanged(rws_writer* w, const rws_glm* fit)
{
  if (fit->kind < RWS_GLM_FITTED)
    return true;
  if (w->handed_over)
    return false;

  int parts = fit->kind == RWS_GLM_RESIDUALS ? RWS_GLM_PARTS : RWS_GLM_ETA + 1;
  for (int part = 0; part < parts; part++) {
    SEXP source = fit->parts[part];
    if (source == NULL || !(fit->went & (1u << part)))
      return false;

    /* still in the list, which is what holds it */
    if (glm_held(fit, fit->elements[part], source, &fit->places[part]) == NULL)
      return false;
    if (rws_fit_hash(source) != fit->sent[part])
      return false;
  }
  return true;
}

bool rws_glm_multipliers(rws_writer* w, const double* qr, size_t rows, size_t columns, double* out)
{
  const rws_glm* fit = w->glm;
  if (fit == NULL || fit->qr != qr || fit->rows != rows || fit->columns != columns ||
      fit->at[RWS_GLM_PRODUCT] == UINT_MAX)
    return false;

  const double* coefficients = glm_held(fit, fit->coefficients.element, fit->coefficients.data, &fit->coefficients.place);
  const int* pivot = glm_held(fit, fit->pivot.element, fit->pivot.data, &fit->pivot.place);
  if (coefficients == NULL || pivot == NULL)
    return false;

  /* glm.fit() multiplies by zero where a coefficient is NA */
  for (size_t k = 0; k < columns; k++) {
    int column = pivot[k];
    if (column < 1 || (size_t) column > columns)
      return false;

    double coefficient = coefficients[column - 1];
    if (isinf(coefficient))
      return false;
    out[k] = isnan(coefficient) ? 0 : coefficient;
  }
  return true;
}

const double* rws_glm_weights(rws_writer* w, const double* qr, size_t rows, size_t columns)
{
  const rws_glm* fit = w->glm;
  if (fit == NULL || fit->qr != qr || fit->rows != rows || fit->columns != columns ||
      fit->at[RWS_GLM_WEIGHTS] == UINT_MAX)
    return NULL;
  return glm_held(fit, fit->weights.element, fit->weights.data, &fit->weights.place);
}

/* Whether 'element' is a reference once 'other' has gone out: that is the
   same object, or goes out with its 'data'. Other ALTREP classes than
   wrappers can hold the data without writing them. */
static bool glm_shares(rws_writer* w, SEXP other, SEXP element, SEXP data)
{
  return other == element || other == data ||
    (ALTREP(other) && R_altrep_data1(other) == data && is_wrapper(w, other, TYPEOF(other)));
}

/* What the 'n' doubles of a vector of a fit take if nothing computes them. */
RWS_REQUIRES(n <= R_XLEN_T_MAX)
static size_t uncomputed_size(rws_writer* w, const double* data, size_t n)
{
  atomic_vector v = { n, n * sizeof(double), data, sizeof(double), RWS_REAL, 0, NULL, false, NULL };
  literal_plan plan;
  size_t size;
  rws_prediction saved = rws_suspend_prediction(w);
  rws_predict_literal(w, n);
  plan_literal(w, &v, false, false, &plan, &size);
  if (size == 0)
    size = rws_payload_cost(w, v.data, v.size, v.width, SIZE_MAX);
  w->prediction = saved;
  return size;
}

/*
 * What the weights of a fit take after its linear predictors 'eta', which
 * most of them follow from: where the predictors repeat, the weights can
 * cost next to nothing. The predictors have not gone out yet, and must not
 * push anything out of the histories, which a reader has to match. So these
 * are put aside for some that hold the predictors only.
 */
RWS_REQUIRES(n <= R_XLEN_T_MAX)
static size_t size_after(rws_writer* w, const double* eta, const double* weights, size_t n)
{
  w->aside = w->histories;
  w->histories = (rws_histories) {
    .borrow = w->aside.borrow,
    .lookup.sampled = w->aside.lookup.sampled,
    .predict = w->aside.predict,
    .transform = w->aside.transform,
    .derive = w->aside.derive,
    .long_keys = w->aside.long_keys
  };

  rws_remember_literal(&w->histories, RWS_REAL, eta, n * sizeof(double), 0, 0, 0, NULL);
  size_t size = uncomputed_size(w, weights, n);

  rws_free_histories(&w->histories);
  w->histories = w->aside;
  memset(&w->aside, 0, sizeof(w->aside));
  return size;
}

/* Whether 'qr' is the matrix of the fit being written, and what a replay of
   it keeps would be the fit's to take. A reader keeps that for one matrix
   at a time, and a fit that this one is inside of may still have to take
   what its own matrix kept. Another matrix can have the same data in
   another shape. */
static bool takes_from_replay(rws_writer* w, const double* qr, size_t rows, size_t columns)
{
  if (w->glm == NULL || w->glm->qr != qr || w->glm->rows != rows || w->glm->columns != columns)
    return false;

  const rws_kept_qr* kept = &w->kept_qr;
  for (const rws_glm* outer = w->glm->outer; outer != NULL; outer = outer->outer) {
    if (outer->qr == kept->owner && (kept->product != NULL || kept->scales != NULL))
      return false;
  }
  return true;
}

/* The linear predictors and the weights of the fit being written, whose
   matrix is 'qr': NULL for one that it does not hold. */
static void spared_vectors(rws_writer* w, const double* qr, size_t rows, const double* vectors[2])
{
  const rws_glm* fit = w->glm;
  vectors[RWS_GLM_PRODUCT] = glm_held(fit, fit->predictors.element, fit->predictors.data, &fit->predictors.place);
  vectors[RWS_GLM_WEIGHTS] = rws_glm_weights(w, qr, rows, fit->columns);
}

/* Whether a replay that gives one of them spares anything. */
static bool can_spare(rws_writer* w, const double* const vectors[2], unsigned kind)
{
  const rws_glm* fit = w->glm;
  if (vectors[kind] == NULL || fit->at[kind] == UINT_MAX)
    return false;

  /* An element before the matrix can have had it, or a copy of it. */
  SEXP element = VECTOR_ELT(fit->list, fit->at[kind]);
  SEXP data = ALTREP(element) ? R_altrep_data1(element) : element;
  RWS_TRUSTED_PLAIN(data, "glm_held() gave its elements, so that it is what fit_source() let in");
  return !fit_written(w, element) && !rws_column_is_reference(w, NULL, 0, data);
}

/* What one of them takes if no replay gives it. */
RWS_TAKES(vectors, 2) RWS_REQUIRES(kind < 2 && rows <= R_XLEN_T_MAX)
static size_t spared_size(rws_writer* w, const double* const vectors[2], unsigned kind, size_t rows)
{
  size_t size = uncomputed_size(w, vectors[kind], rows);
  if (kind != RWS_GLM_WEIGHTS || vectors[RWS_GLM_PRODUCT] == NULL)
    return size;

  /* the earlier vectors can serve the weights better than the predictors do */
  size_t after = size_after(w, vectors[RWS_GLM_PRODUCT], vectors[kind], rows);
  return after < size ? after : size;
}

/*
 * Whether the linear predictors and the weights of the fit being written
 * take at least 'bytes' less, which is not zero, if its matrix 'qr' goes
 * out as the replay that rws_keep_planned_qr() was asked for, and not as
 * itself. Each is asked of what that kept, which this gives up for what was
 * kept before it: with another BLAS than R's own the product is not the
 * linear predictors, and spares nothing.
 */
RWS_REQUIRES(rows <= R_XLEN_T_MAX)
static bool replay_spares(rws_writer* w, const double* qr, size_t rows, size_t bytes)
{
  rws_glm* fit = w->glm;
  const double* vectors[2];
  spared_vectors(w, qr, rows, vectors);
  /* The matrix has the multipliers of a product that the linear
     predictors turn out not to be as well. */
  if (w->kept_qr.product != NULL)
    bytes += fit->columns * sizeof(double);

  /* Tables that were found along the matrix are not along its vectors,
     and name a key that size_after() puts aside. */
  rws_prediction matrix = rws_suspend_prediction(w);
  rws_predict_literal(w, rows);

  size_t spared = 0;
  for (unsigned kind = RWS_GLM_PRODUCT; kind <= RWS_GLM_WEIGHTS && spared < bytes; kind++) {
    if (!can_spare(w, vectors, kind))
      continue;

    fit->kind = kind;
    size_t record = rws_plan_glm(w, fit, vectors[kind], rows);
    if (record == SIZE_MAX)
      continue;
    size_t size = spared_size(w, vectors, kind, rows);
    if (size > record)
      spared += size - record;
  }

  w->prediction = matrix;
  rws_free_kept_qr(&w->kept_qr);
  w->kept_qr = w->kept_aside;
  memset(&w->kept_aside, 0, sizeof(w->kept_aside));
  return spared >= bytes;
}

/* The most that replay_spares() can find to be spared, whatever the replay
   turns out to give. */
RWS_REQUIRES(rows <= R_XLEN_T_MAX)
static size_t most_spared(rws_writer* w, const double* qr, size_t rows)
{
  const double* vectors[2];
  spared_vectors(w, qr, rows, vectors);
  rws_prediction matrix = rws_suspend_prediction(w);
  rws_predict_literal(w, rows);

  size_t spared = 0;
  for (unsigned kind = RWS_GLM_PRODUCT; kind <= RWS_GLM_WEIGHTS; kind++) {
    if (can_spare(w, vectors, kind))
      spared += spared_size(w, vectors, kind, rows);
  }

  w->prediction = matrix;
  return spared;
}

/* Whether element 'at' of a list goes out as a vector, with its 'data',
   and not as a reference. Nothing is computed from a reference, or for
   one. */
static bool glm_goes_out(rws_writer* w, const SEXP* items, R_xlen_t at, SEXP data)
{
  if (fit_written(w, items[at]))
    return false;

  for (R_xlen_t i = 0; i < at; i++) {
    if (glm_shares(w, items[i], items[at], data))
      return false;
  }
  return true;
}

/* Whether element 'at' of a list that is written in 'order' goes out
   after element 'qr', and before any other element that shares its
   'data': a reference takes nothing that the matrix keeps. */
static bool glm_follows(
  rws_writer* w,
  const SEXP* items,
  R_xlen_t n,
  rws_column_order order,
  R_xlen_t qr,
  R_xlen_t at,
  SEXP data
)
{
  bool after = false;
  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t element = rws_column_at(order, i);
    if (element == at)
      return after;

    if (glm_shares(w, items[element], items[at], data))
      return false;
    after = after || element == qr;
  }
  return false;
}

/* The QR matrix of a fit and what it was pivoted by, from its 'qr', which
   is element 'at' of its list. */
static void glm_qr(rws_writer* w, SEXP qr, R_xlen_t at, rws_glm* fit)
{
  SEXP names = rws_has_class_wrapper(w, qr, true) ? NULL : fit_names(qr);
  R_xlen_t at_matrix = names != NULL ? fit_position(names, "qr") : -1;
  if (at_matrix < 0)
    return;

  /* lm.fit() names the columns of a pivoted matrix, which wraps it */
  RWS_TRUSTED_PLAIN(qr, "fit_names() gave its names");
  SEXP matrix = VECTOR_ELT(qr, at_matrix);
  SEXP inside = TYPEOF(matrix) == REALSXP ? rws_plain_elements(w, matrix) : NULL;
  SEXP dim = inside != NULL ? rws_map_attributes(matrix, find_attribute, R_DimSymbol) : NULL;
  if (!readable_dim(dim) || XLENGTH(dim) != 2)
    return;

  /* Rows of no weight are not in the QR matrix, which is then the matrix
     of other rows than the vectors have. */
  int rows = INTEGER_ELT(dim, 0), columns = INTEGER_ELT(dim, 1);
  if (columns < 1 || rows <= columns || (size_t) rows != fit->rows || (R_xlen_t) rows * columns != XLENGTH(inside))
    return;

  fit->qr = DATAPTR_RO(inside);
  fit->columns = (size_t) columns;
  R_xlen_t at_pivot = fit_position(names, "pivot");
  SEXP pivot = at_pivot >= 0 ? VECTOR_ELT(qr, at_pivot) : NULL;
  fit->pivot.data = fit_source(w, pivot, INTSXP, fit->columns);
  if (fit->pivot.data != NULL) {
    fit->pivot.element = pivot;
    fit->pivot.place = (rws_fit_place) { 2, { (uint32_t) at, (uint32_t) at_pivot } };
  }
}

/*
 * Whether the list 'x' holds a fit as glm() returns one, some of whose
 * vectors follow from its other elements (see rws-glm.c): then 'fit' has
 * what writes them. The linear predictors and the weights follow from
 * what the QR matrix keeps as it is replayed, and come after it in the
 * list. The fitted values and the residuals follow from the linear
 * predictors and the response, which a reader has to have read: in a fit
 * they come before those, so unless 'order' is taken already it puts them
 * behind, where another order is allowed. One that comes before what it
 * follows from in the order that the list is written in is written as it
 * is. The elements are found by name, and nothing is asked of the class.
 * R wraps a vector of a fit that it names while something else refers to
 * it, as the model frame does to the response, so each is taken as
 * fit_source() takes a vector, whether it is computed or computed from.
 * Out of line, to keep it out of the way of every other list.
 */
RWS_TAKES(items, n)
static RWS_NOINLINE bool plan_glm(
  rws_writer* w,
  SEXP x,
  SEXP names,
  const SEXP* items,
  R_xlen_t n,
  rws_glm* fit,
  rws_column_order* order
) {
  /* A data frame is no fit, whatever its columns are called, and its
     columns are planned in the order that they have. */
  if (is_table(x))
    return false;

  enum { QR, COEFFICIENTS, ETA, WEIGHTS, FITTED, RESIDUALS, RESPONSE, OFFSET, ELEMENTS };
  static const char* const element_names[ELEMENTS] = {
    "qr", "coefficients", "linear.predictors", "weights", "fitted.values", "residuals", "y", "offset"
  };
  R_xlen_t positions[ELEMENTS]; /* n if the list has no such element */
  R_xlen_t* at = positions;
  RWS_EACH_BELOW(at, n + 1);
  for (int element = 0; element < ELEMENTS; element++)
    at[element] = n;
  for (R_xlen_t i = 0; i < n; i++) {
    const char* name = CHAR(STRING_ELT(names, i));
    for (int element = 0; element < ELEMENTS; element++) {
      if (strcmp(name, element_names[element]) == 0)
        at[element] = i;
    }
  }
  if (at[ETA] == n)
    return false;

  /* asked of the few lists that have the name */
  SEXP eta = items[at[ETA]];
  SEXP inside = TYPEOF(eta) == REALSXP ? rws_plain_elements(w, eta) : NULL;
  size_t rows = inside != NULL ? (size_t) XLENGTH(inside) : 0;
  SEXP eta_data = rows >= FIT_MIN_ROWS && !rws_has_class_wrapper(w, x, true) ? fit_source(w, eta, REALSXP, rows) : NULL;
  if (eta_data == NULL)
    return false;

  memset(fit, 0, sizeof(*fit));
  fit->list = x;
  fit->rows = rows;
  fit->sending = -1;
  for (unsigned kind = 0; kind < RWS_GLM_KINDS; kind++)
    fit->at[kind] = UINT_MAX;

  if (at[QR] < n)
    glm_qr(w, items[at[QR]], at[QR], fit);
  fit->offset = at[OFFSET] < n && items[at[OFFSET]] != R_NilValue;
  if (fit->qr != NULL) {
    SEXP coefficients = at[COEFFICIENTS] < n ? items[at[COEFFICIENTS]] : NULL;
    fit->coefficients.data = fit_source(w, coefficients, REALSXP, fit->columns);
    if (fit->coefficients.data != NULL) {
      fit->coefficients.element = coefficients;
      fit->coefficients.place = (rws_fit_place) { 1, { (uint32_t) at[COEFFICIENTS] } };
    }
    SEXP weights = at[WEIGHTS] < n ? items[at[WEIGHTS]] : NULL;
    fit->weights.data = fit_source(w, weights, REALSXP, rows);
    if (fit->weights.data != NULL && !fit_written(w, weights)) {
      fit->weights.element = weights;
      fit->weights.place = (rws_fit_place) { 1, { (uint32_t) at[WEIGHTS] } };
      fit->at[RWS_GLM_WEIGHTS] = (unsigned) at[WEIGHTS];
    }
    fit->predictors.element = eta;
    fit->predictors.data = eta_data;
    fit->predictors.place = (rws_fit_place) { 1, { (uint32_t) at[ETA] } };
    if (fit->coefficients.data != NULL && fit->pivot.data != NULL && !fit->offset && !fit_written(w, eta))
      fit->at[RWS_GLM_PRODUCT] = (unsigned) at[ETA];
  }

  /* With an identity link R can have one vector be the linear predictors
     and the fitted values: the second of the two to go out is then a
     reference to the first. */
  SEXP response = at[RESPONSE] < n ? items[at[RESPONSE]] : NULL;
  SEXP response_data = fit_source(w, response, REALSXP, rows);
  if (response_data == NULL)
    response_data = fit_source(w, response, INTSXP, rows);
  SEXP fitted = at[FITTED] < n ? items[at[FITTED]] : NULL;
  SEXP fitted_data = fit_source(w, fitted, REALSXP, rows);
  if (w->handed_over || fitted_data == NULL || !glm_goes_out(w, items, at[FITTED], fitted_data))
    fitted = NULL;
  SEXP residuals = at[RESIDUALS] < n ? items[at[RESIDUALS]] : NULL;
  SEXP residuals_data = fit_source(w, residuals, REALSXP, rows);
  if (w->handed_over || response_data == NULL || residuals_data == NULL ||
      !glm_goes_out(w, items, at[RESIDUALS], residuals_data))
    residuals = NULL;

  /* Each is still to go out, from its own place: see glm_unchanged(). */
  if (fitted != NULL || residuals != NULL) {
    if (glm_goes_out(w, items, at[ETA], eta_data)) {
      fit->parts[RWS_GLM_ETA] = eta_data;
      fit->elements[RWS_GLM_ETA] = eta;
      fit->places[RWS_GLM_ETA] = (rws_fit_place) { 1, { (uint32_t) at[ETA] } };
    } else {
      fitted = residuals = NULL;
    }
  }
  if (residuals != NULL) {
    if (glm_goes_out(w, items, at[RESPONSE], response_data)) {
      fit->parts[RWS_GLM_RESPONSE] = response_data;
      fit->elements[RWS_GLM_RESPONSE] = response;
      fit->places[RWS_GLM_RESPONSE] = (rws_fit_place) { 1, { (uint32_t) at[RESPONSE] } };
    } else {
      residuals = NULL;
    }
  }

  /* Not with a link function that a reader does not have, for which the
     order of the list is then left as it is. */
  if (fitted != NULL && !rws_glm_has_link(fit, false, DATAPTR_RO(fitted_data)))
    fitted = NULL;
  if (residuals != NULL && !rws_glm_has_link(fit, true, DATAPTR_RO(residuals_data)))
    residuals = NULL;

  /* In a fit the two are next to one another, ahead of what they are
     computed from: the elements from the first of them to the last are
     moved behind the last of that, unless some of it is among them. */
  R_xlen_t sources = residuals != NULL && at[RESPONSE] > at[ETA] ? at[RESPONSE] : at[ETA];
  bool fitted_early = fitted != NULL && at[FITTED] < at[ETA];
  bool residuals_early = residuals != NULL && at[RESIDUALS] < sources;
  if (fitted_early || residuals_early) {
    R_xlen_t first = n, middle = 0;
    if (fitted_early) {
      first = at[FITTED];
      middle = at[FITTED] + 1;
    }
    if (residuals_early) {
      first = at[RESIDUALS] < first ? at[RESIDUALS] : first;
      middle = at[RESIDUALS] + 1 > middle ? at[RESIDUALS] + 1 : middle;
    }
    R_xlen_t end = (residuals_early ? sources : at[ETA]) + 1;
    if (at[ETA] >= middle && (!residuals_early || at[RESPONSE] >= middle))
      *order = (rws_column_order) { (unsigned) first, (unsigned) middle, (unsigned) end };
  }

  /* where each element comes in the order that the list is written in */
  R_xlen_t written[ELEMENTS] = { 0 };
  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t element = rws_column_at(*order, i);
    for (int e = 0; e < ELEMENTS; e++) {
      if (at[e] == element)
        written[e] = i;
    }
  }
  /* a reader keeps what the QR matrix gives only for a vector to take */
  if (fit->at[RWS_GLM_PRODUCT] != UINT_MAX && !glm_follows(w, items, n, *order, at[QR], at[ETA], eta_data))
    fit->at[RWS_GLM_PRODUCT] = UINT_MAX;
  if (fit->at[RWS_GLM_WEIGHTS] != UINT_MAX &&
      !glm_follows(w, items, n, *order, at[QR], at[WEIGHTS], fit->weights.data))
    fit->at[RWS_GLM_WEIGHTS] = UINT_MAX;

  if (fitted != NULL && written[FITTED] > written[ETA])
    fit->at[RWS_GLM_FITTED] = (unsigned) at[FITTED];
  if (residuals != NULL && written[RESIDUALS] > written[ETA] && written[RESIDUALS] > written[RESPONSE])
    fit->at[RWS_GLM_RESIDUALS] = (unsigned) at[RESIDUALS];

  for (unsigned kind = 0; kind < RWS_GLM_KINDS; kind++) {
    if (fit->at[kind] != UINT_MAX)
      return true;
  }
  return false;
}

/* ---- model frames ---- */

/* fit_source_kept() of a vector whose hash nothing else asks for: it is only
   taken if a callback has run since the vector went out. */
static bool factor_kept(rws_writer* w, SEXP x)
{
  uint32_t at;
  return rws_table_get(&w->fit_sources, x, &at) &&
    (at >= w->fit_hashed || w->fit_kept[at].hash == rws_fit_hash(x));
}

/* Whether a QR matrix can look a column of its model matrix up in 'x', which
   is a column of the model frame: a factor, or strings or logicals, which a
   model makes one of. A reader gets an ordinary vector for it, with what it
   has now if it goes out before anything runs, or went out before. */
static bool is_factor(rws_writer* w, SEXP x, size_t rows)
{
  bool categorical = TYPEOF(x) == STRSXP || TYPEOF(x) == LGLSXP || (TYPEOF(x) == INTSXP && has_class(x, "factor"));
  return categorical && !ALTREP(x) && (size_t) XLENGTH(x) == rows && !rws_has_class_wrapper(w, x, true) &&
    (!fit_written(w, x) || factor_kept(w, x));
}

/* Only unmarked non-ASCII strings may be translated in another locale. */
bool rws_string_may_change(SEXP string)
{
  if (Rf_getCharCE(string) != CE_NATIVE)
    return false;
  for (const char* c = CHAR(string); *c != '\0'; c++) {
    if ((unsigned char) *c > 0x7f)
      return true;
  }
  return false;
}

/* Whether a reader in a session with another encoding gets as many
   different strings for 'x', whose codes are 'codes', as it has here: it
   can translate a string that has no encoding to one that 'x' has too. */
static bool strings_stay_apart(SEXP x, const uint8_t* codes)
{
  const SEXP* strings = STRING_PTR_RO(x);
  size_t next = 0;
  for (R_xlen_t i = 0; i < XLENGTH(x); i++) {
    if (codes[i] != next)
      continue;

    next++;
    if (rws_string_may_change(strings[i]))
      return false;
  }
  return true;
}

/* Whether the 'levels' different values of a factor, whose codes are
   'codes', are the integers from 1 on, as they are in a model frame, which
   has no unused levels. Then 'integers' has the one of each code. */
RWS_TAKES(integers, RWS_POLY_LEVELS)
static bool all_levels(SEXP x, const uint8_t* codes, size_t levels, uint8_t* integers)
{
  if (TYPEOF(x) != INTSXP || levels < 2 || levels > RWS_POLY_LEVELS)
    return false;

  const int* values = DATAPTR_RO(x);
  size_t next = 0;
  for (size_t i = 0; next < levels; i++) {
    if (codes[i] != next)
      continue;
    if (values[i] < 1 || (size_t) values[i] > levels)
      return false;
    integers[next++] = (uint8_t) values[i];
  }
  return true;
}

/* Column 'at' of the model frame of 'model' has just gone out as 'x', with
   what it still has: keep its codes for the QR matrix. */
static void code_factor(rws_writer* w, rws_model* model, R_xlen_t at, SEXP x)
{
  if (model->count == RWS_QR_FACTORS)
    return;

  size_t used = w->n_model_codes, needed = used + rws_factor_size(model->rows);
  if (needed > w->model_codes_capacity) {
    uint8_t* codes = realloc(w->model_codes, needed);
    if (codes == NULL)
      rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) needed);
    w->model_codes_capacity = needed;
    w->model_codes = codes;
  }

  uint8_t* codes = w->model_codes + used;
  size_t levels = rws_code_vector(x, model->rows, codes);
  if (levels == 0 || (TYPEOF(x) == STRSXP && !strings_stay_apart(x, codes)))
    return;

  w->n_model_codes = needed;
  model->columns[model->count] = (uint32_t) at;
  model->levels[model->count] = (uint32_t) levels;
  model->polynomial[model->count] = all_levels(x, codes, levels, codes + model->rows);
  model->count++;
}

/* Whether element 'at' of a list goes out behind its QR matrix, element
   'qr', or is that: what 'fit' and 'glm', if they are not NULL, have
   replayed from it does, and what refers to the data of such a vector. */
static bool follows_matrix(
  rws_writer* w,
  const SEXP* items,
  R_xlen_t at,
  R_xlen_t qr,
  const rws_fit* fit,
  const rws_glm* glm
) {
  if (at == qr || (fit != NULL && (at == fit->effects_at || at == fit->residuals_at)))
    return true;

  for (unsigned kind = 0; glm != NULL && kind < RWS_GLM_KINDS; kind++) {
    if (glm->at[kind] == UINT_MAX)
      continue;
    SEXP vector = items[glm->at[kind]];
    if (glm_shares(w, items[at], vector, ALTREP(vector) ? R_altrep_data1(vector) : vector))
      return true;
  }
  return false;
}

/*
 * Whether the list 'x' holds a fit with a QR matrix, some of whose model
 * matrix a reader can look up in the factors of the model frame: then
 * 'model' has what the two go by. A reader has to have the frame by then,
 * which R puts behind the matrix, so 'order' is changed to have the matrix
 * right behind the frame, and then what plan_fit() and plan_glm() have
 * replayed from it: 'places' has room for the new one. All else keeps its
 * order. The frame can be rows of a table that is in the call or in the
 * environment of the terms, and share the response of a glm() fit, all of
 * which R puts ahead of it.
 * The elements are found by name, and nothing is asked of the class. Out
 * of line, to keep it out of the way of every other list.
 */
RWS_TAKES(items, n) RWS_TAKES(places, n)
static RWS_NOINLINE bool plan_model(
  rws_writer* w,
  SEXP x,
  SEXP names,
  const SEXP* items,
  R_xlen_t n,
  const rws_fit* fit,
  const rws_glm* glm,
  rws_model* model,
  uint8_t* places,
  rws_column_order* order
) {
  if (w->handed_over)
    return false;

  R_xlen_t at_qr = fit_position(names, "qr"), at_model = fit_position(names, "model");
  if (at_qr < 0 || at_model < 0 || is_table(x) || rws_has_class_wrapper(w, x, true) ||
      !(rws_qr_exact(false) || rws_qr_exact(true)))
    return false;

  /* both still to go out, as lists that a reader finds in this one */
  SEXP qr = items[at_qr], frame = items[at_model];
  SEXP qr_names = fit_written(w, qr) || rws_has_class_wrapper(w, qr, true) ? NULL : fit_names(qr);
  R_xlen_t at_matrix = qr_names != NULL ? fit_position(qr_names, "qr") : -1;
  if (at_matrix < 0 || TYPEOF(frame) != VECSXP || ALTREP(frame) || fit_written(w, frame) ||
      rws_has_class_wrapper(w, frame, true))
    return false;

  RWS_TRUSTED_PLAIN(qr, "fit_names() gave its names");
  SEXP matrix = VECTOR_ELT(qr, at_matrix);
  SEXP elements = TYPEOF(matrix) == REALSXP ? rws_plain_elements(w, matrix) : NULL;
  if (elements == NULL)
    return false;
  size_t size = (size_t) XLENGTH(elements);
  size_t rows = matrix_rows(rws_map_attributes(matrix, find_attribute, R_DimSymbol), size);
  if (rows == 0 || !rws_qr_fits(rows, size / rows))
    return false;

  /* What the matrix keeps for a glm() fit gives the frame its weights, or
     nearly, and with the residuals its response, which is in no other
     element if the fit has no 'y'. A frame that came first would pay for
     them, which can cost more than a lookup saves. */
  SEXP column_names = fit_names(frame);
  if (glm != NULL && column_names != NULL && XLENGTH(frame) > 0 &&
      ((glm->at[RWS_GLM_WEIGHTS] != UINT_MAX && fit_position(column_names, "(weights)") >= 0) ||
       (fit_position(names, "y") < 0 && TYPEOF(VECTOR_ELT(frame, 0)) == REALSXP)))
    return false;

  /* Where the matrix has few different rows, as with nothing but factors in
     the model, the scales of a glm() fit are as few. A dictionary of those
     rows then says of the frame what the frame would of the matrix. */
  if (glm != NULL && rws_few_rows(DATAPTR_RO(elements), size, rows, sizeof(double)))
    return false;

  /* the first column is the response */
  bool any = false;
  for (R_xlen_t i = 1; i < XLENGTH(frame) && !any; i++)
    any = is_factor(w, VECTOR_ELT(frame, i), rows);
  if (!any)
    return false;

  memset(model, 0, sizeof(*model));
  model->qr = qr;
  model->frame = frame;
  model->at = (uint32_t) at_model;
  model->rows = rows;
  model->codes = w->n_model_codes;

  R_xlen_t from = 0, to = 0;
  while (rws_column_at(*order, from) != at_qr)
    from++;
  while (rws_column_at(*order, to) != at_model)
    to++;
  if (to < from)
    return true;

  R_xlen_t next = from;
  for (int behind = 0; behind < 2; behind++) {
    for (R_xlen_t i = from; i <= to; i++) {
      R_xlen_t element = rws_column_at(*order, i);
      if (follows_matrix(w, items, element, at_qr, fit, glm) == (behind == 1))
        places[next++] = (uint8_t) element;
    }
  }
  for (R_xlen_t i = 0; i < n; i++) {
    if (i < from || i > to)
      places[i] = (uint8_t) rws_column_at(*order, i);
  }
  *order = (rws_column_order) { .places = places RWS_GHOST(, .length = n) };
  return true;
}

/* ---- lists that hold a fit ---- */

/* What says how a list that holds a fit is written, while its elements
   are. This takes more than a kilobyte, and write_list() has a stack frame
   for each level that lists are nested: with this in it, the C stack ran
   out at a sixth of the levels that R's serialize() can write (#789). So
   it is in a raw vector, made for the few lists that have a use for it. */
typedef struct list_plans {
  bool fitted;   /* whether 'fit' holds, and so on */
  bool computed;
  bool modelled;
  rws_fit fit;
  rws_glm glm;
  rws_model model;
  uint8_t places[RWS_ORDER_MAX_COLUMNS]; /* the order of the list, if plan_model() made it */
} list_plans;

/*
 * The plans of the list 'x', which has attributes, and 'order' as they have
 * its elements written, or NULL for a list with no use for them. What is
 * returned is protected, and the writer refers to it, until end_plans().
 * Out of line, to keep it out of the way of every other list.
 */
RWS_TAKES(items, n) RWS_REQUIRES(n <= RWS_ORDER_MAX_COLUMNS)
static RWS_NOINLINE list_plans* plan_list(
  rws_writer* w,
  SEXP x,
  const SEXP* items,
  R_xlen_t n,
  rws_column_order* order
) {
  SEXP names = fit_names(x);
  if (names == NULL)
    return NULL;

  /* Every list with names comes here, and a workspace or parsed JSON can
     be made of those. Each plan needs one of two names, and R keeps one
     string of a name that is in ASCII, so most lists are turned away
     without reading a name. */
  if (w->fit_qr_name == NULL) {
    w->fit_qr_name = PRINTNAME(Rf_install("qr"));
    w->glm_eta_name = PRINTNAME(Rf_install("linear.predictors"));
  }
  const SEXP* strings = STRING_PTR_RO(names);
  R_xlen_t named = 0;
  while (named < n && strings[named] != w->fit_qr_name && strings[named] != w->glm_eta_name)
    named++;
  if (named == n)
    return NULL;

  /* On the stack for now, as an allocation for each list that has such a
     name and is no fit would make many small ones slow to write. */
  list_plans found;
  found.fitted = w->policy.try_fit && n >= 3 && plan_fit(w, x, names, items, n, &found.fit, order);
  /* A list that plan_fit() took is that one's alone: its vectors follow
     from elements in the order that it chose, or left. */
  found.computed = !found.fitted && w->policy.try_glm && n >= GLM_MIN_ELEMENTS && n <= GLM_MAX_ELEMENTS &&
    plan_glm(w, x, names, items, n, &found.glm, order);
  /* after those two, whose orders it keeps but for the model frame */
  const rws_fit* fit = found.fitted ? &found.fit : NULL;
  const rws_glm* glm = found.computed ? &found.glm : NULL;
  found.modelled = w->policy.try_qr_lookups &&
    plan_model(w, x, names, items, n, fit, glm, &found.model, found.places, order);
  if (!found.fitted && !found.computed && !found.modelled)
    return NULL;

  list_plans* plans = (list_plans*) RAW(PROTECT(Rf_allocVector(RAWSXP, sizeof(found))));
  memcpy(plans, &found, sizeof(found));
  if (order->places != NULL)
    order->places = plans->places;
  if (plans->fitted) {
    w->n_fit_scalars += rws_fit_taken(&plans->fit);
    plans->fit.outer = w->fit;
    w->fit = &plans->fit;
  }
  if (plans->computed) {
    plans->glm.outer = w->glm;
    w->glm = &plans->glm;
  }
  if (plans->modelled) {
    plans->model.outer = w->model;
    w->model = &plans->model;
  }
  return plans;
}

/* The list that 'plans' are for is about to write its element 'i'. */
RWS_TAKES(items, i + 1)
static RWS_NOINLINE void plan_element(list_plans* plans, const SEXP* items, R_xlen_t i)
{
  /* By its place as well: the same vector in an earlier one goes out
     before what it is replayed from. Other code can have put another
     element in the place since the trial. */
  if (plans->fitted) {
    rws_fit* fit = &plans->fit;
    SEXP planned = i == fit->effects_at ? fit->effects : i == fit->residuals_at ? fit->residuals : NULL;
    fit->writing = items[i] == planned ? planned : NULL;
  }
  if (plans->computed) {
    rws_glm* glm = &plans->glm;
    glm->writing = NULL;
    for (unsigned kind = 0; kind < RWS_GLM_KINDS; kind++) {
      if (glm->at[kind] == (unsigned) i) {
        glm->writing = items[i];
        glm->kind = kind;
      }
    }
    glm->sending = -1;
    for (int part = 0; part < RWS_GLM_PARTS; part++) {
      if (glm->parts[part] != NULL && glm->places[part].at[0] == (uint32_t) i && items[i] == glm->elements[part])
        glm->sending = part;
    }
  }
  if (plans->modelled)
    plans->model.sending = i == (R_xlen_t) plans->model.at && items[i] == plans->model.frame;
}

/* The elements of the list are written. */
static void end_plans(rws_writer* w, const list_plans* plans)
{
  if (plans->fitted) {
    w->fit = plans->fit.outer;
    w->n_fit_scalars = plans->fit.scalars;
  }
  if (plans->computed)
    w->glm = plans->glm.outer;
  if (plans->modelled) {
    w->model = plans->model.outer;
    w->n_model_codes = plans->model.codes;
  }
  UNPROTECT(1);
}

static SEXP table_owner(rws_writer* w, SEXP x, SEXP elements);

/* ---- lists of row numbers ---- */

/*
 * The rows of each group of a table, as group_by() keeps them beside it: a
 * list of integer vectors, each increasing, that hold every number from one
 * to the rows between them (#775). split() makes the same list of
 * seq_along(), and so are the folds of a cross-validation. Written as it
 * is, each vector is a literal of its own, and one below
 * RWS_FILTER_MIN_SIZE goes into the buffer with no filter at all.
 *
 * The same list is one vector that has the group of each row. That is in
 * the order of the table: runs where the table is sorted by its groups, and
 * otherwise a column that the others of the table are contexts for. A
 * reader counts the rows of each group and puts each row number in its
 * place.
 *
 * A reader makes every element the same way, so nothing but its numbers
 * may tell one from another: each is an integer vector with no attributes
 * that is not ALTREP. If something else may hold one of them, they all take
 * an id, which costs nothing in the file. One that has an id already, or
 * is in the list twice, would be a reference.
 */
typedef struct partition {
  size_t rows;
  size_t small_bytes; /* what the elements that go into the buffer take there */
  uint8_t flags;
} partition;

/* No more than the tag and the length ahead of an element in the buffer. */
#define PARTITION_ITEM_HEADER 3

/* A list can have millions of elements, and what looks at each of them
   looks for an interrupt this often. */
#define PARTITION_POLL 4096

static bool row_numbers(SEXP x)
{
  return TYPEOF(x) == INTSXP && !ALTREP(x) && !rws_has_attributes(x) && !Rf_isObject(x) && !Rf_isS4(x);
}

/*
 * Whether no vector is in the list twice. Only an empty one can be, where
 * every row number is in the list once. dplyr gives all the empty groups
 * of a table one vector, so this most often ends at the second.
 */
RWS_TAKES(items, n)
static bool distinct_empty(rws_writer* w, const SEXP* items, R_xlen_t n, size_t empty)
{
  if (empty < 2)
    return true;

  /* open addressing, in a table that is no more than half full */
  unsigned bits = 2;
  while (((size_t) 1 << bits) < 2 * empty)
    bits++;
  size_t slots = (size_t) 1 << bits;
  SEXP space = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) (slots * sizeof(SEXP))));
  SEXP* seen = (SEXP*) RAW(space);
  memset(seen, 0, slots * sizeof(SEXP));

  bool distinct = true;
  for (R_xlen_t i = 0; i < n && distinct; i++) {
    if (i % PARTITION_POLL == PARTITION_POLL - 1)
      rws_writer_poll(w);
    if (XLENGTH(items[i]) != 0)
      continue;

    /* the low bits of an address are those of its alignment */
    size_t slot = (size_t) ((((uint64_t) (uintptr_t) items[i] >> 4) * UINT64_C(0x9e3779b97f4a7c15)) >> (64 - bits));
    while (seen[slot] != NULL && seen[slot] != items[i])
      slot = (slot + 1) & (slots - 1);
    distinct = seen[slot] == NULL;
    seen[slot] = items[i];
  }
  UNPROTECT(1);
  return distinct;
}

/* Whether the elements of a list can be row numbers, by all but the
   numbers, and are 'allowance' rows at most. 'ids' is whether each takes
   an id whatever its references. */
RWS_TAKES(items, n)
static bool partition_shape(
  rws_writer* w,
  const SEXP* items,
  R_xlen_t n,
  bool ids,
  size_t allowance,
  partition* shape
)
{
  size_t rows = 0, small_bytes = 0, growable = 0, shared = 0, empty = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP x = items[i];
    if (!row_numbers(x))
      return false;

    size_t length = (size_t) XLENGTH(x);
    rows += length;
    if (rows > allowance)
      return false;
    if (i % PARTITION_POLL == PARTITION_POLL - 1)
      rws_writer_poll(w);
    empty += length == 0;
    growable += keep_growable_bit(x);
    shared += ids || rws_maybe_shared(x);
    if (length * sizeof(int) < RWS_FILTER_MIN_SIZE)
      small_bytes += PARTITION_ITEM_HEADER + length * sizeof(int);
  }

  RWS_TRUSTED_PLAIN(items, "all are row_numbers()");
  if (rows < RWS_PARTITION_MIN_ROWS || rows > INT_MAX || (size_t) n > rows)
    return false;
  if (growable != 0 && growable != (size_t) n)
    return false;

  /* the cheap half of what partition_groups() checks: most lists of
     integer vectors are not row numbers, and end here */
  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t length = XLENGTH(items[i]);
    const int* numbers = (const int*) DATAPTR_RO(items[i]);
    if (length != 0 && (numbers[0] < 1 || (size_t) numbers[length - 1] > rows))
      return false;
    if (i % PARTITION_POLL == PARTITION_POLL - 1)
      rws_writer_poll(w);
  }

  if (shared != 0) {
    uint32_t id;
    for (R_xlen_t i = 0; i < n; i++) {
      if (rws_table_get(&w->table, items[i], &id) || rws_table_get(&w->data_written, items[i], &id))
        return false;
      if (i % PARTITION_POLL == PARTITION_POLL - 1)
        rws_writer_poll(w);
    }
    if (!distinct_empty(w, items, n, empty))
      return false;
  }

  uint8_t flags = 0;
  if (shared != 0)
    flags |= RWS_PARTITION_IDS;
  if (growable != 0)
    flags |= RWS_PARTITION_GROWABLE;
  *shape = (partition) { rows, small_bytes, flags };
  return true;
}

/* The group of each row, from one, if the elements are the rows of their
   groups; NULL if they are not. The result is protected. */
RWS_TAKES(items, n)
static SEXP partition_groups(rws_writer* w, const SEXP* items, R_xlen_t n, size_t rows)
{
  SEXP groups = PROTECT(Rf_allocVector(INTSXP, (R_xlen_t) rows));
  int* group = INTEGER(groups);
  memset(group, 0, rows * sizeof(int));

  size_t unpolled = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t length = XLENGTH(items[i]);
    /* an empty element counts as well */
    unpolled += (size_t) length * sizeof(int) + RWS_BLOCK_SIZE / PARTITION_POLL;
    if (unpolled >= RWS_BLOCK_SIZE) {
      unpolled = 0;
      rws_writer_poll(w);
    }

    const int* numbers = (const int*) DATAPTR_RO(items[i]);
    int previous = 0;
    for (R_xlen_t j = 0; j < length; j++) {
      int row = numbers[j];
      /* as many numbers as rows, so each row has one if none has two */
      if (row <= previous || (size_t) row > rows || group[row - 1] != 0) {
        UNPROTECT(1);
        return NULL;
      }
      group[row - 1] = (int) (i + 1);
      previous = row;
    }
  }

  return groups;
}

/* The short elements of a list as the buffer would have them, a block at
   a time, and the streams that encode_records() would gather the block
   into: see rws_note_record(). */
typedef struct partition_block {
  uint8_t* bytes;
  size_t size;
  uint8_t* stream[RWS_RECORD_PARTS];
  size_t gathered[RWS_RECORD_PARTS];
  size_t gap;      /* the bytes since the last numbers */
  size_t payloads; /* as the writer's small_payloads */
} partition_block;

static void buffer_element(partition_block* block, SEXP x, bool gather)
{
  size_t length = (size_t) XLENGTH(x) * sizeof(int);
  uint8_t* head = block->bytes + block->size;
  head[0] = RWS_INT;
  size_t header = (size_t) (rws_encode_varint(head + 1, length / sizeof(int)) - head);
  memcpy(head + header, (const int*) DATAPTR_RO(x), length);
  block->size += header + length;
  if (!gather)
    return;

  /* An empty one is no record, and neither are the first few of a block:
     see rws_note_record(). They are in the gap of the next record. */
  bool record = length != 0 && ++block->payloads > 16;
  size_t between = record ? header : header + length;
  memcpy(block->stream[RWS_RECORD_BYTES] + block->gathered[RWS_RECORD_BYTES], head, between);
  block->gathered[RWS_RECORD_BYTES] += between;
  block->gap += between;
  if (!record)
    return;

  unsigned part = length == sizeof(int) ? RWS_RECORD_ID : RWS_RECORD_INTEGER;
  uint32_t entry = (uint32_t) ((block->gap << 12) | length | (part - RWS_RECORD_LOGICAL));
  memcpy(block->stream[RWS_RECORD_MAP] + block->gathered[RWS_RECORD_MAP], &entry, sizeof(entry));
  block->gathered[RWS_RECORD_MAP] += sizeof(entry);
  memcpy(block->stream[part] + block->gathered[part], head + header, length);
  block->gathered[part] += length;
  block->gap = 0;
}

/* What the buffer takes for the block: as it is, or as its records. */
static size_t buffered_cost(rws_writer* w, partition_block* block, size_t limit)
{
  size_t cost = rws_binary_cost(w, block->bytes, block->size, limit);
  if (block->gathered[RWS_RECORD_MAP] != 0) {
    size_t records = rws_records_cost(w, block->stream, block->gathered, block->size);
    if (records != 0 && records < cost)
      cost = records;
  }

  block->size = block->gap = block->payloads = 0;
  memset(block->gathered, 0, sizeof(block->gathered));
  return cost;
}

/* No more than the marker, the flags, the length and the tag of the item. */
#define PARTITION_HEADER (2 * RWS_VARINT_MAX + 2)

/*
 * Whether 'groups' takes less than the elements do, with the 'lost' bytes
 * that writing it costs the table being filled. What the elements take
 * is an estimate, which leaves out what they would share with other
 * vectors, so the list is left as it is unless that is more than the
 * groups take with their header. The elements are measured only until it
 * is: each measure may stop at its limit, which is one more than what
 * remains. Out of line, to keep the block off the stack frame of
 * write_list(): see list_plans.
 */
RWS_TAKES(items, n)
static RWS_NOINLINE bool partition_saves(
  rws_writer* w,
  const SEXP* items,
  R_xlen_t n,
  SEXP groups,
  const partition* shape,
  size_t lost
)
{
  size_t most = shape->rows * sizeof(int);
  size_t cost = integer_cost(w, groups, most);
  if (cost >= most)
    return false;
  cost += PARTITION_HEADER + lost;

  /* The short elements a block at a time. No stream of a block is longer
     than the block: a record takes six bytes of it at least, and four of
     its map. */
  bool gather = w->policy.try_records != 0;
  size_t room = shape->small_bytes < RWS_BLOCK_SIZE ? shape->small_bytes : RWS_BLOCK_SIZE;
  SEXP space = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) (gather ? 5 * room : room)));
  /* the first block follows what the buffer has already */
  partition_block block = { .bytes = RAW(space), .payloads = w->small_payloads };
  if (gather) {
    block.stream[RWS_RECORD_MAP] = block.bytes + room;
    block.stream[RWS_RECORD_BYTES] = block.bytes + 2 * room;
    block.stream[RWS_RECORD_INTEGER] = block.bytes + 3 * room;
    block.stream[RWS_RECORD_ID] = block.bytes + 4 * room;
  }

  size_t plain = 0;
  for (R_xlen_t i = 0; i < n && plain <= cost; i++) {
    size_t length = (size_t) XLENGTH(items[i]) * sizeof(int);
    if (length >= RWS_FILTER_MIN_SIZE) {
      /* a reference to an earlier payload is a few bytes of the buffer */
      if (integer_repeats(w, items[i])) {
        plain += PAYLOAD_REFERENCE;
        continue;
      }

      /* a literal of its own ends the block of the buffer ahead of it */
      if (block.size != 0)
        plain += buffered_cost(w, &block, cost - plain + 1);
      block.payloads = 0;
      if (plain <= cost)
        plain += integer_cost(w, items[i], cost - plain + 1);
      continue;
    }

    if (block.size + PARTITION_ITEM_HEADER + length > room)
      plain += buffered_cost(w, &block, cost - plain + 1);
    if (plain <= cost)
      buffer_element(&block, items[i], gather);
  }
  if (block.size != 0 && plain <= cost)
    plain += buffered_cost(w, &block, cost - plain + 1);

  UNPROTECT(1);
  return plain > cost;
}

/* Returns whether the list went out as the group of each row, with all
   but its attributes. */
static bool write_partition(rws_writer* w, SEXP x, SEXP elements)
{
  /* A fit names the vectors that it is replayed from by their places in
     lists, and takes them as they go out one by one. The columns of a
     table have encodings of their own. */
  if (w->fit != NULL || w->glm != NULL || w->model != NULL || is_table(table_owner(w, x, elements)))
    return false;

  /* the rows that the writer can still hold the groups of, before
     anything looks at the elements: none has fewer elements than rows */
  size_t allowance = (RWS_PARTITION_BUDGET - w->partition_bytes) / sizeof(int);
  R_xlen_t n = XLENGTH(elements);
  if (allowance < RWS_PARTITION_MIN_ROWS || (size_t) n > allowance)
    return false;

  const SEXP* items = DATAPTR_RO(elements);
  RWS_TRUSTED_BOUND(
    RWS_ROOM(items) >= (size_t) n * sizeof(SEXP),
    "R gives a list a pointer for each of its XLENGTH() elements"
  );
  partition shape;
  bool ids = elements != x && elements_repeated(w, elements);
  if (!partition_shape(w, items, n, ids, allowance, &shape))
    return false;

  SEXP groups = partition_groups(w, items, n, shape.rows);
  if (groups == NULL)
    return false;
  /* The groups take a place among the sources of rows, which the short
     elements do not. Where the table being filled still selects its
     columns from every source that could give its place up, the groups
     have to save more than the column that is then written in full. */
  size_t lost = w->filling != NULL ? rws_evicted_columns(&w->histories, shape.rows, sizeof(int)) : 0;
  if (!partition_saves(w, items, n, groups, &shape, lost)) {
    UNPROTECT(1);
    return false;
  }

  rws_add_feature(&w->versions, RWS_VERSION_PARTITIONS);
  rws_put_varint(w, RWS_PARTITION_MARKER);
  rws_put_u8(w, shape.flags);
  rws_put_varint(w, (uint64_t) n);
  /* As a column, for the contexts that the columns of its table left. It
     is no column of that table by name, but can take the place of a
     column that the table has yet to select: see rws_pin_rows(). */
  if (write_atomic(w, groups, groups, RWS_INT, sizeof(int), sizeof(int), 0, true, true)) {
    rws_writer_keep(w, groups);
    w->partition_bytes += shape.rows * sizeof(int);
  }
  UNPROTECT(1);
  /* A table gives up what the trials of its columns took when it ends,
     and nothing else would for a list that is in none. */
  if (w->filling == NULL || w->filling->names == NULL)
    rws_trim_contexts(w->histories.contexts);

  if (shape.flags & RWS_PARTITION_IDS) {
    /* A fit that comes later can have one of them as its response, and
       is replayed from it only if it was noted as it went out: see
       write_atomic(). The groups just written are what a reader has it
       from, and no R code has run since. */
    bool noted = w->policy.try_fit || w->policy.try_qr_lookups;
    for (R_xlen_t i = 0; i < n; i++) {
      register_object(w, items[i]);
      R_xlen_t length = XLENGTH(items[i]);
      if (noted && length >= FIT_MIN_ROWS)
        note_fit_source(w, items[i], DATAPTR_RO(items[i]), (size_t) length * sizeof(int));
      if (i % PARTITION_POLL == PARTITION_POLL - 1)
        rws_writer_poll(w);
    }
  }
  return true;
}

/* 'elements' as for write_atomic() */
static RWS_NOINLINE void write_list(rws_writer* w, SEXP x, SEXP elements, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  if (w->policy.try_partitions && (tag & RWS_KIND_MASK) == RWS_LIST && write_partition(w, x, elements))
    return;

  /* The elements of a list are mostly of a kind: where one was looked
     up, the ones after it probably are too. */
  bool looked_up = false;

  R_xlen_t n = XLENGTH(elements);

  /* through a pointer, so that looking ahead is not a second call into R
     for each element */
  const SEXP* items = DATAPTR_RO(elements);
  RWS_TRUSTED_BOUND(
    RWS_ROOM(items) >= (size_t) n * sizeof(SEXP),
    "R gives a list a pointer for each of its XLENGTH() elements"
  );
  /* A leading list column can contain another data frame. Give the
     single map to the enclosing selection until its last column, so a
     nested plan cannot replace either its pending or emitted index. */
  bool available = !w->histories.derived || !w->histories.derived->map.rows;
  SEXP owner = table_owner(w, x, elements);
  /* A wrapper can own the names of an unnamed list. Keep them for
     predictions even when the enclosing table has the row map. */
  SEXP columns = w->policy.try_row_maps && (available || w->n_coefficients) ? frame_names(owner, n) : NULL;
  if (columns != NULL)
    PROTECT(columns);
  SEXP names = available ? columns : NULL;
  if (names != NULL) {
    w->histories.extended_keys = true;
    w->histories.row_maps = true;
    w->histories.string_rows = w->policy.try_string_rows;
    rws_plan_rows(w, names, items, (size_t) n);
  }
  bool table = w->policy.try_contexts && n >= 2 && is_table(owner);
  bool loose = w->policy.try_contexts && n >= 2 && !table;
  rws_column_order order = { 0 };
  /* The reader takes an order only for a list with attributes of its own. */
  if (table && (tag & RWS_FLAG_ATTR) && w->policy.try_column_order && elements == x &&
      !ALTREP(x) && (tag & RWS_KIND_MASK) == RWS_LIST && orderable(w, items, n)) {
    RWS_TRUSTED_PLAIN(items, "orderable() lets in none that would run code");
    order = rws_plan_column_order(w, items, (unsigned) n, (size_t) XLENGTH(items[0]));
  }

  /* a reader takes another order only for a list with attributes */
  list_plans* plans = NULL;
  if (!table && (w->policy.try_fit || w->policy.try_glm || w->policy.try_qr_lookups) && elements == x && !ALTREP(x) &&
      tag == (RWS_LIST | RWS_FLAG_ATTR | (tag & RWS_FLAG_SHARED)) && n >= 2 && n <= RWS_ORDER_MAX_COLUMNS)
    plans = plan_list(w, x, items, n, &order);
  /* the fit that sees what this list writes in each position: its own,
     or the one that has it on the way to a vector */
  rws_fit* seeing = plans != NULL && plans->fitted ? &plans->fit : w->fit != NULL && fit_way(w->fit, x) ? w->fit : NULL;
  /* the model whose frame this list is, if that is where a reader finds it */
  rws_model* framing = w->model != NULL && w->model->sending && w->model->frame == x && elements == x &&
    w->filling == w->model->filling ? w->model : NULL;

  if (order.places != NULL) {
    rws_add_feature(&w->versions, RWS_VERSION_QR_LOOKUPS);
    rws_put_varint(w, RWS_LIST_ORDER_MARKER);
    rws_put_varint(w, (uint64_t) n);
    rws_put_bytes(w, order.places, (size_t) n);
  } else if (order.end) {
    rws_add_feature(&w->versions, RWS_VERSION_COLUMN_ORDER);
    rws_put_varint(w, RWS_COLUMN_ORDER_MARKER);
    rws_put_varint(w, (uint64_t) n);
    rws_put_u8(w, (uint8_t) order.first);
    rws_put_u8(w, (uint8_t) order.middle);
    rws_put_u8(w, (uint8_t) (order.end - 1));
  } else {
    rws_put_varint(w, (uint64_t) n);
  }

  /* A list's own pass can be inside a wrapper's, but not inside another
     of its own, so it writes its elements once more at most: see
     write_held(). Only a wrapper's, which can be one of a chain, looks for
     another, and an ordinary list does not walk the stack. */
  rws_filling filling = {
    .list = elements,
    .previous = w->filling,
    .ids = elements != x && elements_repeated(w, elements),
    .names = columns
  };
  w->filling = &filling;
  if (plans != NULL)
    plans->model.filling = &filling;
  for (R_xlen_t pos = 0; pos < n; pos++) {
    R_xlen_t i = rws_column_at(order, pos);
    if (pos + RWS_PREFETCH_AHEAD < n) {
      SEXP ahead = items[rws_column_at(order, pos + RWS_PREFETCH_AHEAD)];
      if (looked_up)
        RWS_PREFETCH(rws_table_first_slot(&w->table, ahead));

      /* Not into the first-level cache: writing the elements in between
         can take long, when they are lists themselves, and an Apple M4
         then writes a list of small lists a quarter slower. */
      RWS_PREFETCH_L2(ahead);
    }

    /* A timestamp or date column writes integer items. Give it the column
       name too, so a literal can pin the sources of pending row maps. */
    bool named = names && (TYPEOF(items[i]) == STRSXP || rws_row_column(w, items[i]));
    uintptr_t name = named ? (uintptr_t) STRING_ELT(names, i) : 0;
    if (name)
      rws_unplan_rows(w->histories.derived, (size_t) i);
    w->table_column = table || (columns && w->n_coefficients && TYPEOF(items[i]) == REALSXP);
    w->loose_vector = loose && !w->table_column;
    filling.written = rws_is_reordered(order) ? 0 : pos;
    if (seeing != NULL)
      fit_wrote(seeing, x, i, items[i]);
    if (plans != NULL)
      plan_element(plans, items, i);
    SEXP factor = framing != NULL && i > 0 && is_factor(w, items[i], framing->rows) ? items[i] : NULL;
    uint64_t callbacks = w->callbacks;
    looked_up = write_value(w, items[i], filling.ids, name);
    /* Its attributes can run code, as labels that R has yet to make of
       numbers do. An id then holds it, and what it went out with. */
    RWS_TRUSTED_PLAIN(factor, "is_factor() lets in none that is ALTREP");
    if (factor != NULL && (callbacks == w->callbacks || (fit_written(w, factor) && factor_kept(w, factor))))
      code_factor(w, framing, i, factor);
  }
  w->filling = filling.previous;
  rws_end_pins(w->histories.derived, &filling);
  /* the trials of its elements are done with */
  if (table || loose || columns != NULL)
    rws_trim_contexts(w->histories.contexts);
  if (plans != NULL)
    end_plans(w, plans);

  if (names != NULL)
    rws_end_plan(w->histories.derived);
  if (columns != NULL)
    UNPROTECT(1);
}

/* ---- pairlists ---- */

static bool is_cell(SEXP x)
{
  return TYPEOF(x) == LISTSXP || TYPEOF(x) == LANGSXP || TYPEOF(x) == DOTSXP;
}

/* What kind of cell 'x' is, as the shape of a list that starts with it. */
static uint8_t cell_shape(SEXP x)
{
  switch (TYPEOF(x)) {
  case LANGSXP:
    return RWS_SHAPE_CALL;
  case DOTSXP:
    return RWS_SHAPE_DOTS;
  default:
    return RWS_SHAPE_LIST;
  }
}

static bool shared_cell(rws_writer* w, SEXP cell)
{
  return rws_maybe_shared(cell) || cell == w->root_object;
}

/*
 * Only the first cell of a run can get an id or use its wrapper. End
 * the run before a shared cell or a possible wrapper. An earlier cell
 * can add the wrapper after we have counted the run.
 */
static SEXP write_cells(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = 0;
  bool mixed = false;
  SEXP tail = x;
  for (; is_cell(tail); tail = CDR(tail)) {
    if (n > 0 && (shared_cell(w, tail) || maybe_wrapped(w, tail)))
      break;
    if (n > 0 && TYPEOF(tail) != LISTSXP)
      mixed = true;
    n++;
  }

  rws_put_varint(w, (uint64_t) n);
  if (mixed) {
    rws_put_u8(w, RWS_SHAPE_MIXED);
    SEXP cell = x;
    for (R_xlen_t i = 0; i < n; i++, cell = CDR(cell))
      rws_put_u8(w, cell_shape(cell));
  } else {
    rws_put_u8(w, cell_shape(x));
  }

  SEXP cell = x;
  for (R_xlen_t i = 0; i < n; i++, cell = CDR(cell)) {
    uint8_t flags = 0;
    if (TAG(cell) != R_NilValue)
      flags |= RWS_CELL_TAG;
    if (rws_has_attributes(cell) || Rf_isObject(cell))
      flags |= RWS_CELL_ATTR;
    /* asked for once: a list of code is mostly cells */
    int levels = rws_levels(cell, RWS_USE_CELLS);
    if (levels & RWS_LEVELS_S4)
      flags |= RWS_CELL_S4;
    flags |= (uint8_t) ((levels & RWS_LEVELS_MISSING) << RWS_CELL_NOTE_SHIFT);

    rws_put_u8(w, flags);
    if (flags & RWS_CELL_TAG)
      write_item(w, TAG(cell), false);
    write_item(w, CAR(cell), false);
    if (flags & RWS_CELL_ATTR)
      write_attributes(w, cell);
  }

  return tail;
}

/* Iterate even when every cell is shared, as it may be before R 4.0. */
static void write_pairlist(rws_writer* w, SEXP x, uint8_t tag)
{
  SEXP tail = write_cells(w, x, tag);
  while (is_cell(tail)) {
    if (maybe_wrapped(w, tail) && write_custom(w, tail))
      return;
    if (write_ref(w, tail))
      return;

    bool shared = shared_cell(w, tail);
    tail = write_cells(w, tail, RWS_PAIRLIST | (shared ? RWS_FLAG_SHARED : 0));
  }
  write_item(w, tail, false);
}

/*
 * The enclosure of an environment, or the environment of a closure or of
 * a promise that is yet to be evaluated. C code can leave R_NilValue
 * there, as Rf_allocSExp() does, which R's serialization writes and
 * then reads as 'if_null'. Write that instead: R_NilValue is not an
 * environment to give back to R, and a reader refuses it.
 */
static void write_environment(rws_writer* w, SEXP env, SEXP if_null)
{
  if (env != R_NilValue) {
    write_item(w, env, false);
    return;
  }

  /* Not as an item: where the base environment is the workspace that is
     saved, it would be written as wherever the file is loaded into. */
  rws_put_u8(w, if_null == R_EmptyEnv ? RWS_EMPTY_ENV : RWS_BASE_ENV);
}

/* ---- promises ---- */

/*
 * A promise that is an object in what is written: the code of another
 * promise, an argument in a '...' list, or what a variable is bound to
 * when something else may hold the promise as well or it has already
 * started evaluation. See share_promise().
 */
static void write_promise(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  register_object(w, x);

  rws_binding promise;
  rws_promise_binding(x, &promise);

  /* Writing the code can force the promise. Keep the environment it had
     until the writer is done with any data borrowed from it. */
  if (promise.env != R_NilValue)
    rws_writer_keep(w, promise.env);

  uint8_t flags = 0;
  if (promise.type == RWS_BINDING_FORCED) {
    flags |= RWS_PROMISE_FORCED;
    if (promise.env != R_NilValue)
      flags |= RWS_PROMISE_ENV;
  } else {
    int seen = rws_promise_seen(x);
    if (seen) {
      rws_add_feature(&w->versions, RWS_VERSION_PROMISE_STATE);
      flags |= (uint8_t) (seen << RWS_PROMISE_SEEN_SHIFT);
    }
  }
  rws_put_u8(w, flags);

  write_code(w, promise.code);
  if (flags & RWS_PROMISE_FORCED) {
    /* as for a binding: see write_bindings() */
    write_item(w, promise.value, true);
    if (flags & RWS_PROMISE_ENV)
      write_item(w, promise.env, false);
  } else {
    write_environment(w, promise.env, R_BaseEnv);
  }

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* ---- closures ---- */

static void write_closure(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);

  int jit = rws_closure_jit(x);
  uint8_t flags = 0;
  if (jit & RWS_LEVELS_NOJIT)
    flags |= RWS_CLOSURE_NOJIT;
  if (jit & RWS_LEVELS_MAYBEJIT)
    flags |= RWS_CLOSURE_MAYBEJIT;
  rws_put_u8(w, flags);

  /* the body of a compiled closure is its bytecode, which is written as
     R's serialization writes it and has the expression inside it */
  write_item(w, rws_closure_formals(x), false);
  write_code(w, rws_closure_body(x));
  write_environment(w, rws_closure_env(x), R_BaseEnv);
  if (write_postorder_marker(w, x, tag & RWS_FLAG_SHARED))
    return;

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* ---- environments ---- */

/* What 'sym' is bound to in the frame of 'env', or NULL if that is a
   promise, an active binding or nothing. */
static SEXP bound_value(SEXP sym, SEXP env)
{
  if (!rws_has_binding(sym, env))
    return NULL;

  rws_binding binding;
  rws_get_binding(sym, env, &binding);

  return binding.type == RWS_BINDING_VALUE ? binding.value : NULL;
}

/* The 'spec' of a namespace, as R_NamespaceEnvSpec() finds it, but without
   running R code; or NULL. */
static SEXP namespace_spec(SEXP env)
{
  if (env == R_BaseNamespace) {
    RWS_TRUSTED("the spec of the base namespace is R's own");
    return R_NamespaceEnvSpec(env);
  }

  SEXP info = bound_value(R_NamespaceEnvSymbol, env);
  if (info == NULL || TYPEOF(info) != ENVSXP)
    return NULL;

  SEXP spec = bound_value(R_SpecSymbol, info);
  return spec != NULL && TYPEOF(spec) == STRSXP ? spec : NULL;
}

/*
 * What R_IsNamespaceEnv() tells, by what it goes by: a namespace has an
 * environment as its '.__NAMESPACE__.', which has a character vector as its
 * 'spec'. R looks the two up by their value, which calls the function of
 * an active binding of either name; a namespace has none, so one is left
 * alone here and the answer is no.
 */
static bool is_namespace(rws_writer* w, SEXP env)
{
  if (env == R_BaseNamespace)
    return true;

  SEXP spec = namespace_spec(env);
  if (spec == NULL)
    return false;

  before_altrep_access(w, spec);
  return LENGTH(spec) > 0;
}

/* R_IsPackageEnv() can inspect the elements of the name attribute. */
static bool is_package_env(rws_writer* w, SEXP env)
{
  if (rws_has_attributes(env)) {
    SEXP name = inspect_attribute(w, env, Rf_install("name"));
    RWS_ATTRIBUTES_ASK(env, name, "R_IsPackageEnv() asks no other");
  }
  return R_IsPackageEnv(env);
}

static bool is_active(SEXP sym, SEXP env)
{
  return rws_has_binding(sym, env) && R_BindingIsActive(sym, env);
}

/* Whether R_IsNamespaceEnv() would call a function to tell what 'env' is;
   see is_namespace(). */
static bool namespace_check_evaluates(SEXP env)
{
  if (is_active(R_NamespaceEnvSymbol, env))
    return true;

  SEXP info = bound_value(R_NamespaceEnvSymbol, env);
  return info != NULL && TYPEOF(info) == ENVSXP && is_active(R_SpecSymbol, info);
}

static bool write_special_env(rws_writer* w, SEXP env)
{
  uint8_t kind;
  if (env == w->root_env)
    kind = RWS_ROOT_ENV;
  else if (env == R_GlobalEnv)
    kind = RWS_GLOBAL_ENV;
  else if (env == R_BaseEnv)
    kind = RWS_BASE_ENV;
  else if (env == R_EmptyEnv)
    kind = RWS_EMPTY_ENV;
  else
    return false;

  rws_put_u8(w, kind);
  return true;
}

/*
 * Write a shared promise as an object so that two environments that hold
 * it do not each evaluate it. Do the same for one whose evaluation has
 * started or that has attributes, as C code can give it: the binding has
 * no room for PRSEEN or for those. Usually it can be the value of an
 * ordinary binding, which the reader binds as it is.
 *
 * An ordinary binding cannot carry the note that an argument was left
 * to its default. Write a delayed binding whose code is the promise
 * itself. Even an older reader then evaluates the default only once.
 * The promise has its own environment, so the outer one is unused.
 * The empty environment cannot be the frame of a call, which lets
 * read_bindings() recognize this case and bind the promise directly.
 */
static void share_promise(SEXP sym, SEXP env, rws_binding* binding)
{
  if (binding->type != RWS_BINDING_DELAYED && binding->type != RWS_BINDING_FORCED)
    return;

  SEXP promise = rws_binding_promise(sym, env);
  if (promise == NULL ||
      (!rws_maybe_shared(promise) && !rws_promise_seen(promise) && !rws_has_attributes(promise)))
    return;

  if (binding->missing == 0) {
    binding->type = RWS_BINDING_VALUE;
    binding->value = promise;
  } else {
    binding->type = RWS_BINDING_DELAYED;
    binding->code = promise;
    binding->env = R_EmptyEnv;
  }
}

/*
 * with(list(x = 1, x = 2), environment()) has two different bindings
 * for x. A lookup only finds the first. Follow the frame (or hash chain)
 * from there, remembering how far we got at each name's first position.
 */
static SEXP shadowed_bindings(SEXP env, SEXP names, SEXP* visible, R_xlen_t* count)
{
  R_xlen_t n = XLENGTH(names);
  if (n < 2)
    return R_NilValue;
  if (n > INT_MAX)
    rws_error("rws: too many bindings");

  RWS_TRUSTED("names that R lists have no class, whose method it would call");
  SEXP first = PROTECT(Rf_match(names, names, 0));

  SEXP cells = R_NilValue;
  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t j = INTEGER(first)[i] - 1;
    if (i == j)
      continue;

    if (cells == R_NilValue) {
      cells = PROTECT(Rf_allocVector(VECSXP, n));
      *visible = PROTECT(Rf_allocVector(VECSXP, n));
    }

    SEXP sym = Rf_installTrChar(STRING_ELT(names, i));
    SEXP cell = VECTOR_ELT(cells, j);
    if (cell == R_NilValue) {
      cell = rws_binding_cell(sym, env, RWS_USE_SHADOWED);
      if (cell == NULL)
        rws_error("rws: no binding for '%s'", CHAR(PRINTNAME(sym)));
      SET_VECTOR_ELT(*visible, j, cell);
    }
    do {
      cell = CDR(cell);
      if (cell == R_NilValue)
        rws_error("rws: no further binding for '%s'", CHAR(PRINTNAME(sym)));
    } while (TAG(cell) != sym);

    SET_VECTOR_ELT(cells, i, cell);
    SET_VECTOR_ELT(cells, j, cell);
    (*count)++;
  }

  if (cells != R_NilValue)
    UNPROTECT(2);
  UNPROTECT(1);
  return cells;
}

/* A one-slot table lets R inspect any cell as a visible binding. In
   particular R can expand an immediate value before we read the cell. */
static SEXP binding_probe(rws_writer* w, rws_use use)
{
  /* If an older R lacks the C constructor, this evaluates
     base::new.env(). A tracer can change an earlier vector. */
  rws_writer_before_callback(w);
  SEXP probe = PROTECT(rws_new_env(R_EmptyEnv, true, 1));
  SEXP table = rws_hashtab(probe, use);
  if (table == R_NilValue || LENGTH(table) != 1)
    rws_error("rws: cannot inspect a binding cell");
  UNPROTECT(1);
  return probe;
}

/* Write the bindings of 'env' that 'names' lists, last to first if 'reverse'. */
static void write_bindings(rws_writer* w, SEXP env, SEXP names, bool reverse)
{
  R_xlen_t n = XLENGTH(names);
  rws_put_varint(w, (uint64_t) n);

  R_xlen_t count = 0;
  /* A plain frame written as an object was already checked for duplicates. */
  SEXP cells = R_NilValue;
  SEXP visible = R_NilValue;
  if (!reverse || rws_env_hash_size(env) > 0)
    cells = shadowed_bindings(env, names, &visible, &count);
  SEXP probe = R_NilValue;
  if (count != 0) {
    PROTECT(cells);
    PROTECT(visible);
    probe = PROTECT(binding_probe(w, RWS_USE_SHADOWED));
    w->flags |= RWS_HEADER_SHADOWED;
    rws_put_u8(w, RWS_BINDING_DUPLICATES);
    rws_put_varint(w, (uint64_t) count);
  }

  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t pos = reverse ? n - 1 - i : i;
    SEXP sym = Rf_installTrChar(STRING_ELT(names, pos));
    SEXP source = env;
    if (count != 0 && VECTOR_ELT(cells, pos) != R_NilValue) {
      RWS_TRUSTED_PLAIN(visible, "shadowed_bindings() allocates it with the cells");
      SEXP head = VECTOR_ELT(visible, pos);
      if (head == R_NilValue) {
        source = probe;
        SET_VECTOR_ELT(rws_hashtab(probe, RWS_USE_SHADOWED), 0, VECTOR_ELT(cells, pos));
      } else if (rws_binding_cell(sym, env, RWS_USE_SHADOWED) != head) {
        /* A wrapper removed the visible binding. Looking it up again
           would now write the hidden value twice. */
        rws_error("rws: binding changed while writing '%s'", CHAR(PRINTNAME(sym)));
      }
    }

    rws_binding binding;
    rws_get_binding(sym, source, &binding);
    if (binding.type == RWS_BINDING_UNBOUND)
      rws_error("rws: no binding for '%s'", CHAR(PRINTNAME(sym)));

    share_promise(sym, source, &binding);
    if (env == w->root_env)
      w->variable = CHAR(PRINTNAME(sym));

    /* What the binding holds is written after its name, and a forced
       value after its code. R code that a callback runs in between can
       remove the binding, and with it the last reference to both. So
       they are in progress from here, as in write_value(). */
    rws_in_progress value = { binding.value, false, w->in_progress };
    rws_in_progress code = { binding.code, false, &value };
    w->in_progress = &code;

    /* As for plain frames, keeping a binding cell does not keep its
       contents alive if a later callback removes that binding. */
    if (count != 0) {
      if (binding.value != R_NilValue)
        rws_writer_keep(w, binding.value);
      if (binding.code != R_NilValue)
        rws_writer_keep(w, binding.code);
    }

    /* Writing a binding can force its promise. Its evaluation environment
       can then be collected, including data already borrowed from it. */
    if ((binding.type == RWS_BINDING_DELAYED || binding.type == RWS_BINDING_FORCED) &&
        binding.env != R_NilValue)
      rws_writer_keep(w, binding.env);

    uint8_t flags = (uint8_t) binding.type;
    if (R_BindingIsLocked(sym, source))
      flags |= RWS_BINDING_LOCKED;
    if (source == probe) {
      flags |= RWS_BINDING_SHADOWED;
      SET_VECTOR_ELT(rws_hashtab(probe, RWS_USE_SHADOWED), 0, R_NilValue);
    }
    flags |= (uint8_t) ((binding.missing & RWS_BINDING_MISSING_MASK) << RWS_BINDING_MISSING_SHIFT);
    if (binding.type == RWS_BINDING_FORCED && binding.env != R_NilValue)
      flags |= RWS_BINDING_PROMISE_ENV;

    rws_put_u8(w, flags);
    write_item(w, sym, false);

    switch (binding.type) {
    case RWS_BINDING_VALUE:
      w->loose_vector = n >= 2;
      write_item(w, binding.value, false);
      break;
    case RWS_BINDING_ACTIVE:
      write_item(w, binding.value, false);
      break;
    case RWS_BINDING_DELAYED:
      write_code(w, binding.code);
      write_environment(w, binding.env, R_BaseEnv);
      break;
    case RWS_BINDING_FORCED:
      write_code(w, binding.code);

      /* One promise can be bound in several environments, and the
         reference counts that reveal it belong to the promise rather
         than to its value. */
      write_item(w, binding.value, true);
      if (flags & RWS_BINDING_PROMISE_ENV)
        write_item(w, binding.env, false);
      break;
    default:
      break;
    }

    w->in_progress = value.outer;
  }
  rws_trim_contexts(w->histories.contexts);

  if (count != 0)
    UNPROTECT(3);
}

/* The rows of a table long enough for a row map, or zero. Nothing is
   written yet, so no ALTREP method may run: one could change a binding. */
static R_xlen_t table_rows(SEXP x)
{
  if (TYPEOF(x) != VECSXP || ALTREP(x) || frame_names(x, XLENGTH(x)) == NULL)
    return 0;

  SEXP row_names = rws_map_attributes(x, find_attribute, R_RowNamesSymbol);
  if (row_names == NULL || ALTREP(row_names) ||
      (TYPEOF(row_names) != INTSXP && TYPEOF(row_names) != STRSXP))
    return 0;

  R_xlen_t rows = XLENGTH(row_names);
  /* the compact form, c(NA, n) or c(NA, -n) */
  if (rows == 2 && TYPEOF(row_names) == INTSXP &&
      INTEGER(row_names)[0] == NA_INTEGER && INTEGER(row_names)[1] != NA_INTEGER)
    rows = INTEGER(row_names)[1] < 0 ? -(R_xlen_t) INTEGER(row_names)[1] : INTEGER(row_names)[1];

  return rows >= RWS_KEY_MIN_ROWS ? rows : 0;
}

/* The rows and columns of an integer or double matrix long enough to be
   the source of a matrix product, or false. As for table_rows(), no
   ALTREP method may run. 'type' is REALSXP for doubles only. */
static bool long_matrix(SEXP x, SEXPTYPE type, R_xlen_t* rows, R_xlen_t* columns)
{
  if ((TYPEOF(x) != REALSXP && (SEXPTYPE) TYPEOF(x) != type) || ALTREP(x))
    return false;

  SEXP dim = rws_map_attributes(x, find_attribute, R_DimSymbol);
  if (dim == NULL || ALTREP(dim) || TYPEOF(dim) != INTSXP || XLENGTH(dim) != 2)
    return false;

  *rows = INTEGER(dim)[0];
  *columns = INTEGER(dim)[1];
  return *rows >= RWS_KEY_MIN_ROWS && *columns >= 2 && (uint64_t) *rows * (uint64_t) *columns == (uint64_t) XLENGTH(x);
}

/* Whether 'x' is a list that could hold a product: one short enough for
   the writer to look for a factor in, with a double matrix long enough to
   be one. Most values of a workspace are not, and are held against no
   matrix. */
static bool holds_long_matrix(SEXP x)
{
  if (TYPEOF(x) != VECSXP || ALTREP(x) || XLENGTH(x) > RWS_PRODUCT_LIST)
    return false;

  const SEXP* items = DATAPTR_RO(x);
  R_xlen_t rows, columns;
  for (R_xlen_t i = 0; i < XLENGTH(x); i++) {
    if (long_matrix(items[i], REALSXP, &rows, &columns))
      return true;
  }
  return false;
}

/* Whether such a list 'x' holds a double matrix of 'rows' rows beside a
   double vector with an element for each of its columns and each of
   'terms': scores beside their rotation, as prcomp() returns them, if a
   matrix of 'rows' by 'terms' is what it was given. Keep in step with
   siblings() in rws-product.c. Each vector looked at takes one of
   'steps', and with none left the answer is no. */
static bool holds_product(rws_writer* w, SEXP x, R_xlen_t rows, R_xlen_t terms, uint64_t* steps)
{
  const SEXP* items = DATAPTR_RO(x);
  R_xlen_t n = XLENGTH(x);
  for (R_xlen_t i = 0; i < n && *steps > 0; i++) {
    (*steps)--;
    R_xlen_t held_rows, held_columns;
    if (!long_matrix(items[i], REALSXP, &held_rows, &held_columns) || held_rows != rows ||
        held_columns > RWS_PRODUCT_MAX_COLUMNS)
      continue;

    /* a product carries only what its list wrote before it */
    for (R_xlen_t j = 0; j < i && *steps > 0; j++) {
      (*steps)--;
      SEXP factor = rws_plain_data(items[j]);
      if (factor != NULL && TYPEOF(factor) == REALSXP &&
          (uint64_t) XLENGTH(factor) == (uint64_t) terms * (uint64_t) held_columns &&
          !rws_has_class_wrapper(w, items[j], true))
        return true;
    }
  }
  return false;
}

/* The vectors that tables_first() looks at in the lists of a workspace
   for the matrices they may hold a product of. Every such list is looked
   at for every matrix, with no look for an interrupt: past this many,
   which take some tens of milliseconds, the lists that have yet to move
   stay where their names put them. */
#define ORDER_STEPS ((uint64_t) 1 << 24)

typedef struct ranked_name {
  R_xlen_t rows;
  R_xlen_t position; /* its own, or that of the matrix it goes behind */
  bool moved;
  R_xlen_t original;
  SEXP value; /* what the binding holds, or NULL if that takes evaluation to see */
} ranked_name;

static int compare_ranked(const void* a, const void* b)
{
  const ranked_name* x = a;
  const ranked_name* y = b;
  if (x->rows != y->rows)
    return x->rows > y->rows ? -1 : 1;
  if (x->position != y->position)
    return x->position > y->position ? 1 : -1;
  if (x->moved != y->moved)
    return x->moved ? 1 : -1;

  return (x->original > y->original) - (x->original < y->original);
}

/*
 * A row map takes the columns of a table from an earlier table with as
 * many rows or more. Put tables first, longer before shorter, so that a
 * model or a plot holding the columns of a table, whose name sorts before
 * the table's, does not write those columns first. Shadowed bindings of a
 * name rank as its visible one, and so stay together and in order.
 *
 * A matrix product takes its source from an earlier matrix (#644). Where
 * the writer tries one, a list that holds what could be the product of a
 * matrix whose name sorts after the list's goes right behind that matrix:
 * 'pca' comes before the 'x' that it was computed from. Nothing else
 * moves.
 */
static SEXP tables_first(rws_writer* w, SEXP env, SEXP names)
{
  bool products = w->policy.try_products;
  R_xlen_t n = XLENGTH(names);
  SEXP space = PROTECT(Rf_allocVector(RAWSXP, n * (R_xlen_t) (sizeof(ranked_name) + sizeof(R_xlen_t))));
  ranked_name* ranks = (ranked_name*) RAW(space);
  /* the lists that could hold a product and have yet to be moved */
  R_xlen_t* holders = (R_xlen_t*) (ranks + n);
  RWS_EACH_BELOW(holders, n);
  R_xlen_t n_holders = 0;
  bool any = false;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP sym = Rf_installTrChar(STRING_ELT(names, i));
    rws_binding binding;
    rws_get_binding(sym, env, &binding);
    /* a forced promise holds its value, which takes no evaluation to see */
    bool held = binding.type == RWS_BINDING_VALUE || binding.type == RWS_BINDING_FORCED;
    ranks[i] = (ranked_name) { held ? table_rows(binding.value) : 0, i, false, i, held ? binding.value : NULL };
    if (products && held && ranks[i].rows == 0 && holds_long_matrix(binding.value))
      holders[n_holders++] = i;
    any = any || ranks[i].rows != 0;
  }

  /* The bindings hold the values, and nothing here runs code that could
     change one. The last matrix that a list could hold a product of, so
     that the list follows each of them. */
  uint64_t steps = ORDER_STEPS;
  for (R_xlen_t j = n - 1; n_holders > 0 && steps > 0 && j > 0; j--) {
    R_xlen_t rows, terms;
    if (ranks[j].value == NULL || !long_matrix(ranks[j].value, INTSXP, &rows, &terms))
      continue;
    /* written as what its wrapper returns, which is no source */
    if (rws_has_class_wrapper(w, ranks[j].value, true))
      continue;
    /* too large for a source: see write_atomic() */
    RWS_TRUSTED("long_matrix() lets in none that is ALTREP");
    if ((uint64_t) XLENGTH(ranks[j].value) * (TYPEOF(ranks[j].value) == INTSXP ? 4 : 8) > RWS_DERIVED_BUDGET)
      continue;

    /* in the order of the names, so the ones behind this matrix are the
       last, and are behind every matrix yet to come */
    while (n_holders > 0 && holders[n_holders - 1] >= j)
      n_holders--;

    R_xlen_t left = 0;
    for (R_xlen_t k = 0; k < n_holders; k++) {
      R_xlen_t i = holders[k];
      RWS_TRUSTED("holds_long_matrix() lets in none that is ALTREP");
      if (!holds_product(w, ranks[i].value, rows, terms, &steps)) {
        holders[left++] = i;
        continue;
      }
      ranks[i].position = j;
      ranks[i].moved = true;
      any = true;
    }
    n_holders = left;
  }

  SEXP ordered = names;
  if (any) {
    qsort(ranks, (size_t) n, sizeof(ranked_name), compare_ranked);
    ordered = Rf_allocVector(STRSXP, n);
    for (R_xlen_t i = 0; i < n; i++)
      SET_STRING_ELT(ordered, i, STRING_ELT(names, ranks[i].original));
  }

  UNPROTECT(1);
  return ordered;
}

/* The variables of a user-defined database are not in the environment,
   and what R's serialize() writes of one cannot be used once it is read:
   the table that finds them does not come back. */
static void refuse_database(SEXP env, bool by_class)
{
  RWS_TRUSTED("the class is only asked before the first object is written");
  if (rws_env_is_database(env) || (by_class && Rf_inherits(env, "UserDefinedDatabase")))
    rws_error("rws: cannot save a user-defined database environment");
}

SEXP rws_workspace_names(SEXP env)
{
  /* Before the database is asked for its variables. R goes by the class,
     which is all that an R without HASHTAB shows of one. A class can be
     ALTREP and run code when it is read, so only here, where the writer
     has nothing in progress: write_env() cannot do without HASHTAB. */
  refuse_database(env, true);

  /* A workspace restores named variables into an existing environment.
     A hashed one has no frame. Under an R without FRAME, R_lsInternal3()
     below fails on an unnamed binding instead, as save() does. */
  if (rws_has_frames())
    for (SEXP cell = rws_frame(env, RWS_USE_ENVIRONMENTS); cell != R_NilValue; cell = CDR(cell))
      if (TAG(cell) == R_NilValue)
        rws_error("rws: cannot save an unnamed binding as a workspace variable");

  RWS_TRUSTED("only a database runs code to list its variables");
  return R_lsInternal3(env, TRUE, TRUE);
}

/* The coefficients of the fits among the variables. No promise is forced,
   and no active binding is called. Each variable is looked up again, as
   it is when it is written: noting a fit allocates, so the values that
   tables_first() saw are not held across it. */
static void note_fits(rws_writer* w, SEXP env, SEXP names)
{
  for (R_xlen_t i = 0; i < XLENGTH(names) && w->n_coefficients < RWS_PREDICTION_FITS; i++) {
    SEXP sym = Rf_installTrChar(STRING_ELT(names, i));
    rws_binding binding;
    rws_get_binding(sym, env, &binding);
    if (binding.type == RWS_BINDING_VALUE || binding.type == RWS_BINDING_FORCED)
      rws_note_coefficients(w, binding.value);
  }
}

/* In the order of their names, which is the order load() and rws_load()
   return them in, except that tables_first() moves long tables ahead, and
   a list behind the matrix that it may hold a product of. */
void rws_write_workspace(rws_writer* w, SEXP env)
{
  SEXP names = PROTECT(rws_workspace_names(env));
  names = PROTECT(tables_first(w, env, names));
  RWS_TRUSTED_PLAIN(names, "they are the same names, or a new vector of them");
  if (w->policy.try_predictions)
    note_fits(w, env, names);
  write_bindings(w, env, names, false);
  UNPROTECT(2);
}

/* A frame built by eval() from a pairlist can have an unnamed cell
   (which R_lsInternal3 cannot list), or attributes on any suffix. */
static bool needs_frame_cells(SEXP frame)
{
  for (SEXP cell = frame; cell != R_NilValue; cell = CDR(cell))
    if (TAG(cell) == R_NilValue || rws_has_attributes(cell) || Rf_isObject(cell) || Rf_isS4(cell))
      return true;
  return false;
}

/* As in R's serializer, write the cells in order, including the promise
   itself for a delayed or forced argument. An unnamed cell comes from the
   supplied pairlist and cannot have been assigned an immediate by name. */
static void write_frame_cells(rws_writer* w, SEXP frame)
{
  w->flags |= RWS_HEADER_FRAME_CELLS;
  RWS_TRUSTED_PLAIN(frame, "it is a pairlist");
  R_xlen_t remaining = Rf_xlength(frame);
  rws_put_varint(w, (uint64_t) remaining);
  SEXP probe = PROTECT(binding_probe(w, RWS_USE_FRAME_CELLS));
  SEXP cell = frame;
  while (cell != R_NilValue) {
    if (remaining == 0)
      rws_error("rws: frame changed while writing");
    remaining--;

    /* A wrapper can remove this binding or one still to come. Keep
       the current cell and its value alive and check the record count. */
    PROTECT(cell);
    SEXP sym = TAG(cell);
    if (sym != R_NilValue) {
      if (TYPEOF(sym) != SYMSXP || sym == R_MissingArg)
        rws_error("rws: invalid frame tag");
      SET_VECTOR_ELT(rws_hashtab(probe, RWS_USE_FRAME_CELLS), 0, cell);
      rws_binding binding;
      rws_get_binding(sym, probe, &binding);
      SET_VECTOR_ELT(rws_hashtab(probe, RWS_USE_FRAME_CELLS), 0, R_NilValue);
      if (binding.type == RWS_BINDING_UNBOUND)
        rws_error("rws: no binding for '%s'", CHAR(PRINTNAME(sym)));
    }

    int levels = rws_levels(cell, RWS_USE_FRAME_CELLS);
    uint8_t flags = (uint8_t) (levels & RWS_LEVELS_MISSING);
    if (levels & RWS_LEVELS_S4)
      flags |= RWS_FRAME_S4;
    if (levels & RWS_LEVELS_LOCKED)
      flags |= RWS_FRAME_LOCKED;
    if (levels & RWS_LEVELS_ACTIVE)
      flags |= RWS_FRAME_ACTIVE;
    if (rws_has_attributes(cell) || Rf_isObject(cell))
      flags |= RWS_FRAME_ATTR;

    /* A later callback can unbind a value whose data the writer has
       borrowed. The cell alone would not keep its old value alive. Held
       in a vector, the value would be left looking shared once the
       writer is done: see release_kept(). */
    SEXP value = CAR(cell);
    rws_writer_keep(w, value);
    rws_put_u8(w, flags);
    write_item(w, sym, false);
    write_item(w, value, false);
    /* The cell belongs to the frame. Its metadata does not describe
       the shape of a standalone pairlist. */
    if (flags & RWS_FRAME_ATTR) {
      rws_writer_keep(w, cell);
      write_attributes(w, cell);
    }
    cell = CDR(cell);
    UNPROTECT(1);
  }
  if (remaining != 0)
    rws_error("rws: frame changed while writing");
  UNPROTECT(1);
}

static void write_env(rws_writer* w, SEXP x, uint8_t tag)
{
  refuse_database(x, false);
  rws_put_u8(w, tag);
  write_environment(w, rws_env_parent(x), rws_default_enclosure());
  if (write_postorder_marker(w, x, true))
    return;

  int hash_size = rws_env_hash_size(x);
  uint8_t flags = 0;
  if (R_EnvironmentIsLocked(x))
    flags |= RWS_ENV_LOCKED;
  SEXP names = R_NilValue;
  bool cells = hash_size == 0 && needs_frame_cells(rws_frame(x, RWS_USE_ENVIRONMENTS));
  if (!cells) {
    RWS_TRUSTED("only a database runs code to list its variables");
    names = PROTECT(R_lsInternal3(x, TRUE, FALSE));
    cells = hash_size == 0 && XLENGTH(names) > 1 && Rf_any_duplicated(names, FALSE);
  }

  if (cells) {
    rws_put_u8(w, flags | RWS_ENV_CELLS);
    write_frame_cells(w, rws_frame(x, RWS_USE_FRAME_CELLS));
  } else {
    if (hash_size > 0)
      flags |= RWS_ENV_HASHED;
    rws_put_u8(w, flags);
    if (hash_size > 0) {
      rws_put_varint(w, (uint64_t) hash_size);
      rws_put_varint(w, (uint64_t) rws_env_hash_chains(x));
    }

    /* R lists bindings in frame or hash chain order. Defining them
       last to first restores that order in a table of the same size. */
    write_bindings(w, x, names, true);
  }
  if (names != R_NilValue)
    UNPROTECT(1);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* An element of an ALTREP vector can run package code, and can be made up
   on the spot and held by nothing else. */
static SEXP metadata_string(rws_writer* w, SEXP x, R_xlen_t i)
{
  if (!ALTREP(x))
    return STRING_ELT(x, i);

  rws_writer_before_callback(w);
  SEXP string = PROTECT(STRING_ELT(x, i));
  rws_writer_keep(w, string);
  UNPROTECT(1);
  return string;
}

static void write_namespace(rws_writer* w, SEXP x)
{
  rws_put_u8(w, RWS_NAMESPACE | RWS_FLAG_SHARED);
  register_object(w, x);

  SEXP spec = namespace_spec(x);
  if (spec == NULL)
    rws_error("rws: internal error: namespace without a spec");

  PROTECT(spec);
  before_altrep_access(w, spec);
  R_xlen_t n = XLENGTH(spec);
  rws_put_varint(w, (uint64_t) n);
  for (R_xlen_t i = 0; i < n; i++)
    write_string(w, metadata_string(w, spec, i));

  UNPROTECT(1);
}

static void write_package_env(rws_writer* w, SEXP x)
{
  rws_put_u8(w, RWS_PACKAGE_ENV | RWS_FLAG_SHARED);
  register_object(w, x);

  /* is_package_env() checked the name as R_PackageEnvName() would, which
     would run the methods of an ALTREP name again here. */
  SEXP name = rws_map_attributes(x, find_attribute, Rf_install("name"));
  if (name == NULL)
    rws_error("rws: internal error: package environment without a name");

  PROTECT(name);
  write_string(w, metadata_string(w, name, 0));
  UNPROTECT(1);
}

/* ---- ALTREP wrappers ---- */

/*
 * R wraps a vector, rather than copying it, when a shared vector's
 * attributes are changed: the wrapper has attributes of its own and shares
 * the wrapped vector's data. R's own serialization writes the two as
 * unrelated vectors.
 */
static bool is_wrapper(rws_writer* w, SEXP x, SEXPTYPE type)
{
  if (rws_altrep_class_package(x) != Rf_install("base"))
    return false;

  if (strncmp(CHAR(PRINTNAME(rws_altrep_class_name(x))), "wrap_", 5) != 0)
    return false;

  SEXP wrapped = R_altrep_data1(x);
  before_altrep_access(w, wrapped);
  RWS_ASKS_ONLY(x, wrapped, "R's own wrappers ask the vector inside them");
  return (SEXPTYPE) TYPEOF(wrapped) == type && XLENGTH(wrapped) == XLENGTH(x);
}

/* What a wrapper knows about the vector it wraps, as RWS_WRAP_* flags: 0 for nothing. */
static uint8_t wrapper_flags(SEXP x)
{
  uint8_t flags = 0;
  const int* metadata = rws_wrapper_metadata(x);
  if (metadata != NULL) {
    if (metadata[0] >= -2 && metadata[0] <= 2)
      flags |= (uint8_t) (metadata[0] + RWS_WRAP_SORTED_BIAS);
    if (metadata[1] == 1)
      flags |= RWS_WRAP_NO_NA;
  }

  return flags;
}

/* Whether write_held() writes the wrapper 'x' as the vector inside it:
   'x' knows nothing about that vector, which is not ALTREP either. */
static bool plain_wrapper(SEXP x)
{
  return wrapper_flags(x) == 0 && !ALTREP(R_altrep_data1(x));
}

/*
 * The strings of a deferred conversion that has made all of them, or NULL.
 * R lets go of the numbers then, and serializes the vector as its strings
 * and its attributes, which is what a reader makes of the strings written
 * here. Left to R, they would go into its stream one by one, each with a
 * header, where no encoding of strings sees them: the names that
 * predict() gives its values, "1" to "27020", took 14.6 KiB that way and
 * take 87 bytes as strings.
 *
 * R holds the strings in a vector that nothing else can reach. One that
 * is shared all the same is left to R.
 */
static SEXP expanded_strings(SEXP x)
{
  if (rws_altrep_class_package(x) != Rf_install("base") ||
      rws_altrep_class_name(x) != Rf_install("deferred_string") || R_altrep_data1(x) != R_NilValue)
    return NULL;

  SEXP strings = R_altrep_data2(x);
  if (TYPEOF(strings) != STRSXP || ALTREP(strings) || rws_has_attributes(strings) || rws_maybe_shared(strings))
    return NULL;
  return strings;
}

/* An ordinary object can be reached again before it has an id, for
   instance through the parent of an environment. A wrapper added
   along the way must not change how that object is written. */
typedef struct rws_pending {
  SEXP object;
  SEXP twin; /* non-NULL only while writing hidden backing data */
  const struct rws_pending* previous;
} rws_pending;

/* A wrapper's attributes may already have established an id for
   these data. Keep it when the outer wrapper finishes. A complete
   list stands for itself, as before. */
static void register_data(rws_writer* w, SEXP data, SEXP x)
{
  bool inserted;
  uint32_t* id = rws_table_insert(&w->data_written, data, &inserted);
  /* register_object() tracked 'x', which the check below requires */
  if (inserted && data != x)
    rws_writer_track(w, data);
  if (inserted || data == x) {
    if (!rws_table_get(&w->table, x, id))
      rws_error("rws: internal error: a vector was written without an id");
  }
}

static R_xlen_t wrapper_index(rws_writer* w, SEXP x);

/* Whether the elements of the list 'data' are being written. */
static bool list_in_progress(rws_writer* w, SEXP data)
{
  for (const rws_filling* f = w->filling; f != NULL; f = f->previous) {
    if (f->list == data)
      return true;
  }

  return false;
}

/* unclass() can leave the original, classed ALTREP vector inside a
   wrapper. Dispatching its method here could re-enter the very method
   that returned this wrapper, or replace the data with another type.

   A wrapper with 'flags' 0 around a vector that is not ALTREP is written
   as one only to keep its attributes from a vector that shares its data
   later, because they can lead back to it: see write_held(). The vector
   inside is written here, or referred to if it has an id. It is written
   as an attribute-free twin instead if it has attributes, which would
   come before this wrapper has an id and can lead back to it. A list
   whose elements are being written is a twin whatever the wrapper's
   'flags', as a reader with no wrappers for lists (R before 4.4.0) would
   copy it as far as it has read. So it is even if the vector is hidden,
   and refers to nothing unfinished. Wrappers after this one share the
   twin, and one reached while it is written has its own. */
static void write_wrapper_data(rws_writer* w, SEXP x, uint8_t flags)
{
  SEXP data = R_altrep_data1(x);
  /* A callback can make even private data shared, then detach the
     wrapper. Keep the address and borrowed bytes valid until commit.
     Locked wrappers cannot detach or acquire a second owner. */
  bool locked = rws_wrapper_data_locked(x);
  if (!locked)
    rws_writer_keep(w, data);

  bool hidden = maybe_wrapped(w, data) && wrapper_index(w, data) >= 0;
  uint32_t id;
  bool bare = !ALTREP(data) &&
    ((TYPEOF(data) == VECSXP && list_in_progress(w, data)) ||
     (flags == 0 && (rws_has_attributes(data) || Rf_isS4(data)) &&
      !rws_table_get(&w->table, data, &id)));
  if (!hidden && !bare) {
    /* Nor may a callback hold locked data while it is written, or R
       refuses R code the wrapper's data pointer. 'x' is in progress, and
       holding it holds them. */
    if (locked)
      write_held(w, data, false, 0);
    else
      write_item(w, data, false);
    return;
  }

  if (hidden && !bare) {
    /* A wrapper added mid-write can match an object already written in
       full. Keep that id, or the id of an earlier twin. */
    if (rws_table_get(&w->table, data, &id) || rws_table_get(&w->data_written, data, &id)) {
      rws_put_u8(w, RWS_REF);
      rws_put_varint(w, id);
      return;
    }

    /* A view reached before the id is known must use the same object
       for the postorder marker to recognize it. */
    for (const rws_pending* p = w->pending; p != NULL; p = p->previous) {
      if (p->object == data) {
        write_item(w, p->twin != NULL ? p->twin : data, true);
        return;
      }
    }
  }

  /* Keep deferred conversions and other ALTREP state without the
     hidden attributes. A direct reference to data still dispatches.
     The class of a package keeps them: it can need them to write the
     state, here and whenever what is read is written again (#675). */
  SEXP twin;
  if (ALTREP(data) && !is_wrapper(w, data, TYPEOF(data))) {
    R_altrep_class_t class = R_SUBTYPE_INIT(ALTREP_CLASS(data));
    twin = PROTECT(R_new_altrep(class, R_altrep_data1(data), R_altrep_data2(data)));
    if (rws_altrep_class_package(data) != Rf_install("base"))
      SHALLOW_DUPLICATE_ATTRIB(twin, data);
  } else {
    /* Let R duplicate a nested wrapper. Only R knows whether its
       backing data are locked and need a private copy. */
    twin = PROTECT(rws_wrap(data));
  }
  rws_writer_keep(w, twin);
  rws_pending pending = { data, twin, w->pending };
  w->pending = &pending;
  write_item(w, twin, true);
  w->pending = pending.previous;
  register_data(w, data, twin);
  UNPROTECT(1);
}

/* What tells whether the list 'x' is a table, and names its columns: 'x', or
   the wrapper that write_wrapper_data() is writing the data of, as 'x' then
   has none of the wrapper's attributes. 'elements' as for write_atomic(). */
static SEXP table_owner(rws_writer* w, SEXP x, SEXP elements)
{
  const rws_pending* p = w->pending;
  if (p == NULL || rws_has_attributes(x))
    return x;

  if (p->twin == x)
    p = p->previous;
  if (p == NULL || p->twin != NULL || TYPEOF(p->object) != VECSXP || !ALTREP(p->object))
    return x;
  return R_altrep_data1(p->object) == elements ? p->object : x;
}

static void write_wrapper(rws_writer* w, SEXP x, uint8_t tag)
{
  uint8_t flags = wrapper_flags(x);
  rws_put_u8(w, tag);
  rws_put_u8(w, flags);

  write_wrapper_data(w, x, flags);
  if (write_postorder_marker(w, x, tag & RWS_FLAG_SHARED))
    return;

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* ---- objects written with R's own serialization ---- */

typedef struct native_output {
  SEXP bytes RWS_PLAIN;
  PROTECT_INDEX bytes_index;
  size_t size;

  SEXP hooks RWS_PLAIN;
  PROTECT_INDEX hooks_index;
  R_xlen_t n_hooks;

  /* while the methods of a package's ALTREP class see the attributes of
     the vector: see package_twin() */
  SEXP twin;
  SEXP original;
  SEXP handle;
} native_output;

RWS_TAKES(data, n)
static void native_append(native_output* out, const void* data, size_t n)
{
  size_t capacity = (size_t) XLENGTH(out->bytes);
  if (out->size + n > capacity) {
    capacity *= 2;
    if (capacity < out->size + n)
      capacity = out->size + n;

    SEXP bytes = Rf_allocVector(RAWSXP, (R_xlen_t) capacity);
    memcpy(RAW(bytes), RAW(out->bytes), out->size);
    REPROTECT(out->bytes = bytes, out->bytes_index);
  }

  memcpy(RAW(out->bytes) + out->size, data, n);
  out->size += n;
}

static void native_put_char(R_outpstream_t stream, int c)
{
  unsigned char byte = (unsigned char) c;
  native_append(stream->data, &byte, 1);
}

static bool begins_vector(const native_output* out);
static int hide_attributes(native_output* out, int flags);

RWS_TAKES(data, n)
static void native_put_bytes(R_outpstream_t stream, void* data, int n)
{
  native_output* out = stream->data;
  if (out->twin != NULL && n > 0 && begins_vector(out)) {
    int flags;
    if (n != (int) sizeof(flags))
      rws_error("rws: internal error: R did not write the flags of a vector");
    memcpy(&flags, data, sizeof(flags));
    flags = hide_attributes(out, flags);
    native_append(out, &flags, sizeof(flags));
    return;
  }

  native_append(out, data, (size_t) n);
}

/*
 * R calls this for each environment, external pointer and weak reference
 * inside the object being serialized, and stores the returned name in
 * place of the object. That keeps those objects, which have identity, in
 * this library's hands: they are written as ordinary items ahead of the
 * serialized bytes, and the name is their position among those items.
 */
static SEXP native_persistent_name(SEXP object, SEXP handle)
{
  native_output* out = R_ExternalPtrAddr(handle);

  R_xlen_t capacity = XLENGTH(out->hooks);
  if (out->n_hooks == capacity) {
    SEXP hooks = PROTECT(Rf_allocVector(VECSXP, capacity * 2));
    for (R_xlen_t i = 0; i < capacity; i++)
      SET_VECTOR_ELT(hooks, i, VECTOR_ELT(out->hooks, i));

    REPROTECT(out->hooks = hooks, out->hooks_index);
    UNPROTECT(1);
  }

  char name[32];
  snprintf(name, sizeof(name), "%.0f", (double) out->n_hooks);
  SET_VECTOR_ELT(out->hooks, out->n_hooks++, object);

  return Rf_mkString(name);
}

/*
 * The environments that R's serialization writes by name, without asking
 * native_persistent_name() about them, and one that it would evaluate an
 * active binding of to tell that it has no name: it calls
 * R_IsNamespaceEnv(). Neither is for R's serialization to meet where it is
 * the environment being saved.
 */
static bool is_named_by_r(rws_writer* w, SEXP env)
{
  return env == R_GlobalEnv
    || env == R_BaseEnv
    || is_namespace(w, env)
    || is_package_env(w, env)
    || namespace_check_evaluates(env);
}

typedef struct reference_search {
  rws_writer* w;
  bool found;
} reference_search;

static bool refers_to_root(rws_writer* w, SEXP x);

static SEXP attribute_refers_to_root(SEXP name, SEXP value, void* data)
{
  reference_search* search = data;
  search->found = search->found || refers_to_root(search->w, value);
  return NULL;
}

static bool search_for_root(rws_writer* w, SEXP x)
{
  R_CheckStack();

  /* a loop for the cells of a list, of which there can be many */
  for (;;) {
    switch (TYPEOF(x)) {
    case ENVSXP:
      return x == w->root_env;
    case NILSXP:
    case SYMSXP:
    case CHARSXP:
    case SPECIALSXP:
    case BUILTINSXP:
    case EXTPTRSXP:
    case WEAKREFSXP:
      return false;
    default:
      break;
    }

    if (rws_has_attributes(x)) {
      reference_search search = { w, false };
      rws_map_attributes(x, attribute_refers_to_root, &search);
      if (search.found)
        return true;
    }

    SEXP rest;
    switch (TYPEOF(x)) {
    case LISTSXP:
    case LANGSXP:
    case DOTSXP:
      if (refers_to_root(w, CAR(x)))
        return true;
      rest = CDR(x);
      break;
    case BCODESXP:
      rest = rws_bytecode_constants(x);
      break;
    case CLOSXP:
      return rws_closure_env(x) == w->root_env
        || refers_to_root(w, rws_closure_formals(x))
        || refers_to_root(w, rws_closure_body(x));
    case PROMSXP: {
      rws_binding promise;
      rws_promise_binding(x, &promise);
      return promise.env == w->root_env
        || refers_to_root(w, promise.code)
        || (promise.type == RWS_BINDING_FORCED && refers_to_root(w, promise.value));
    }
    case VECSXP:
    case EXPRSXP:
      /* Each time around: the search goes by where the elements are, and
         a list of a package's can drop one when it is asked for the next. */
      for (R_xlen_t i = 0;; i++) {
        before_altrep_access(w, x);
        if (i >= XLENGTH(x))
          return false;
        if (refers_to_root(w, VECTOR_ELT(x, i)))
          return true;
      }
    default:
      return false;
    }

    /* what can be reached another way is searched once */
    if (rws_known_shared(rest))
      return refers_to_root(w, rest);

    x = rest;
  }
}

/*
 * Whether 'x' refers to the environment being saved other than through
 * another environment, which is as far as R's serialization goes into an
 * object before it asks native_persistent_name().
 *
 * An object with more than one reference can be reached along more than
 * one path, and along a great many if what refers to it is like that too.
 * What was found for it is kept, and holds for as long as the writer does.
 */
static bool refers_to_root(rws_writer* w, SEXP x)
{
  if (!rws_known_shared(x) || TYPEOF(x) == ENVSXP)
    return search_for_root(w, x);

  uint32_t known;
  if (rws_table_get(&w->searched, x, &known))
    return known != 0;

  bool found = search_for_root(w, x);
  bool inserted;
  *rws_table_insert(&w->searched, x, &inserted) = found;
  if (inserted)
    rws_writer_track(w, x);

  return found;
}

/*
 * The body of a closure or the code of a promise.
 *
 * R's serialization would write the environment being saved by its name,
 * and compiled code would refer to the one of that name wherever it is
 * loaded; or it would evaluate an active binding of it to find that it has
 * no name. What the code was compiled from is written in its place, and R
 * compiles that again when it is used. Compiled code that is a value has
 * to stay compiled code, and is left to R's serialization.
 */
static void write_code(rws_writer* w, SEXP code)
{
  bool compiled = TYPEOF(code) == BCODESXP && w->root_env != NULL && is_named_by_r(w, w->root_env);
  if (compiled && refers_to_root(w, code)) {
    write_item(w, R_BytecodeExpr(code), rws_maybe_shared(code));
    return;
  }

  write_item(w, code, false);
}

/* ---- the attributes of an ALTREP object ---- */

/*
 * R's serialization writes an ALTREP object with its attributes, and what
 * those lead to as it writes anything. Nothing in them is then shared with
 * the rest of the file, and the environment being saved is written by its
 * name if it has one, so that a function in an attribute refers to the
 * environment of that name wherever it is loaded.
 *
 * So R is given a twin of the object instead: of its class, with its data,
 * and with an external pointer in the place of each attribute. R asks
 * native_persistent_name() about an external pointer rather than write it,
 * and write_native() writes the attribute where it would have written the
 * pointer. A reader hands R what was written there, as it does for
 * anything R asks it for, and so needs to know nothing of this.
 *
 * The methods of R's own classes do not look at the attributes. Those of a
 * package can, for which see package_twin().
 */
typedef struct twin_maker {
  SEXP tail;
  SEXP handle;
} twin_maker;

static bool is_stand_in(SEXP object, SEXP handle)
{
  return TYPEOF(object) == EXTPTRSXP && R_ExternalPtrTag(object) == handle;
}

/* The value is held elsewhere, so the pointer can let go of it. */
static SEXP take_stand_in(SEXP pointer)
{
  SEXP value = R_ExternalPtrProtected(pointer);
  R_SetExternalPtrProtected(pointer, R_NilValue);

  return value;
}

static SEXP add_stand_in(SEXP name, SEXP value, void* data)
{
  twin_maker* maker = data;
  SEXP pointer = PROTECT(R_MakeExternalPtr(NULL, maker->handle, value));
  SEXP cell = Rf_cons(pointer, R_NilValue);
  SETCDR(maker->tail, cell);
  SET_TAG(cell, name);
  maker->tail = cell;
  UNPROTECT(1);

  return NULL;
}

static SEXP drop_stand_in(SEXP name, SEXP value, void* data)
{
  if (is_stand_in(value, data))
    take_stand_in(value);

  return NULL;
}

/* Have the twin let go of the data it shares, which is not to look shared for having been written. */
static void release_twin(SEXP twin)
{
  R_set_altrep_data1(twin, R_NilValue);
  R_set_altrep_data2(twin, R_NilValue);
}

/*
 * A deferred conversion is serialized as a pair of the numbers and
 * formatting information. Let the numbers use the same hook as attributes,
 * so the ordinary vector writer can filter them and recognize references.
 * Leave compact sequences, expanded strings and other states to R. In
 * particular R drops any attributes it finds on the numbers themselves.
 */
static bool deferred_numbers(SEXP x)
{
  if (TYPEOF(x) != STRSXP || rws_altrep_class_package(x) != Rf_install("base") ||
      rws_altrep_class_name(x) != Rf_install("deferred_string"))
    return false;

  SEXP state = R_altrep_data1(x);
  if (TYPEOF(state) != LISTSXP || TAG(state) != R_NilValue || rws_has_attributes(state) ||
      TYPEOF(CDR(state)) != INTSXP || XLENGTH(CDR(state)) != 1)
    return false;

  SEXP numbers = CAR(state);
  if (ALTREP(numbers) || rws_has_attributes(numbers))
    return false;

  return (TYPEOF(numbers) == INTSXP &&
          (size_t) XLENGTH(numbers) >= RWS_FILTER_MIN_SIZE / sizeof(int)) ||
         (TYPEOF(numbers) == REALSXP &&
          (size_t) XLENGTH(numbers) >= RWS_FILTER_MIN_SIZE / sizeof(double));
}

/* Whether R has written the header of a stream, which ends with the name
   of the encoding after its length, and so writes the vector next. */
static bool begins_vector(const native_output* out)
{
  int length;
  if (out->size < 14 + sizeof(length))
    return false;

  memcpy(&length, RAW(out->bytes) + 14, sizeof(length));
  return out->size == 14 + sizeof(length) + (size_t) length;
}

/* In the flags that R's serialization writes of an object. */
#define SERIALIZED_OBJECT (1 << 8)
#define SERIALIZED_S4 (1 << 16)

/*
 * The twin of a vector whose ALTREP class is from a package.
 *
 * The methods of such a class can run R code on the vector they are given,
 * and that can ask for any attribute: UseMethod() fails on a pointer in the
 * place of the class (#675). So this twin has the attributes themselves
 * while R asks the class for the state it is to write. R has that by the
 * time it writes the flags of the vector, and reads the attributes only
 * once it has written the state. hide_attributes() puts the stand-ins in
 * their place in between. A class that makes no state is asked for its
 * elements after that, and then sees the stand-ins.
 */
static SEXP package_twin(SEXP x, native_output* out)
{
  if (!rws_has_attributes(x))
    return x;

  R_altrep_class_t class = R_SUBTYPE_INIT(ALTREP_CLASS(x));
  SEXP twin = PROTECT(R_new_altrep(class, R_altrep_data1(x), R_altrep_data2(x)));
  SHALLOW_DUPLICATE_ATTRIB(twin, x);
  out->twin = twin;
  out->original = x;
  UNPROTECT(1);

  return twin;
}

/*
 * Give the twin that package_twin() made the stand-ins for the attributes
 * of the original. Returns the flags for R's serialization to write of it,
 * which has made them out of what the twin had until now.
 */
static int hide_attributes(native_output* out, int flags)
{
  SEXP twin = out->twin;
  SEXP x = out->original;
  out->twin = NULL;

  /* the object bit of the twin no longer matters: it is in the flags */
  SEXP head = PROTECT(Rf_cons(R_NilValue, R_NilValue));
  twin_maker maker = { head, out->handle };
  rws_map_attributes(x, add_stand_in, &maker);
  rws_clear_attributes(twin);
  rws_attach_attributes(twin, CDR(head), false);
  UNPROTECT(1);

  flags &= ~(SERIALIZED_OBJECT | SERIALIZED_S4);
  if (Rf_isObject(x))
    flags |= SERIALIZED_OBJECT;
  if (Rf_isS4(x))
    flags |= SERIALIZED_S4;

  return flags;
}

/* The twin described above, or 'x' if it does not need or cannot use one. */
static SEXP native_subject(rws_writer* w, SEXP x, native_output* out)
{
  if (!ALTREP(x))
    return x;
  if (rws_altrep_class_package(x) != Rf_install("base"))
    return package_twin(x, out);

  SEXP handle = out->handle;
  bool deferred = w->blocks && deferred_numbers(x);
  if (!deferred && !rws_has_attributes(x))
    return x;

  /* An R without SET_ATTRIB and SET_OBJECT cannot give the twin of an
     object without a class its object bit, so R writes that one whole. */
  bool object = Rf_isObject(x) != 0;
  if (object && rws_r.set_attrib == NULL && rws_r.set_object == NULL &&
      rws_map_attributes(x, find_attribute, R_ClassSymbol) == NULL)
    return x;

  R_altrep_class_t class = R_SUBTYPE_INIT(ALTREP_CLASS(x));
  SEXP twin = PROTECT(R_new_altrep(class, R_altrep_data1(x), R_altrep_data2(x)));

  /* Attach the stand-ins in order. Setting each by name would replace
     the first occurrence of a repeated attribute. */
  SEXP head = PROTECT(Rf_cons(R_NilValue, R_NilValue));
  twin_maker maker = { head, handle };
  rws_map_attributes(x, add_stand_in, &maker);
  rws_attach_attributes(twin, CDR(head), object);
  UNPROTECT(1);

  /* the one bit of the gp field, which R's serialization writes, that R
     gives an ALTREP vector; Rf_asS4() copies one that looks shared */
  if (Rf_isS4(x)) {
    RWS_TRUSTED("nothing else has the twin yet, so that it is not copied");
    Rf_asS4(twin, TRUE, 0);
  }

  if ((Rf_isObject(twin) != 0) != object || (Rf_isS4(twin) != 0) != (Rf_isS4(x) != 0)) {
    rws_map_attributes(twin, drop_stand_in, handle);
    release_twin(twin);
    twin = x;
  } else if (deferred) {
    /* Install the stand-in last. While adding attributes R may ask the
       twin for its length, which needs the actual numbers. */
    SEXP state = R_altrep_data1(twin);
    /* A later callback may expand 'x' and release its numbers while
       the writer is still borrowing their bytes. */
    rws_writer_keep(w, CAR(state));
    SEXP pointer = PROTECT(R_MakeExternalPtr(NULL, handle, CAR(state)));
    SEXP pair = PROTECT(Rf_cons(pointer, CDR(state)));
    R_set_altrep_data1(twin, pair);
    UNPROTECT(2);
  }

  UNPROTECT(1);
  return twin;
}

static bool known_altrep(SEXP x, SEXP* wrapped);

/* How many objects reads_package_altrep() looks at before it gives up. */
#define RWS_NATIVE_WALK 65536

/* What reads_package_altrep() has left to look at, and has found. */
typedef struct native_walk {
  int budget;
  bool leaves_closures; /* the writer's, see leaves_closures() */

  /* whether R's serialization can run R code other than a method of a
     package's ALTREP class: see runs_code() */
  bool runs_code;
} native_walk;

static bool reads_package_altrep(SEXP x, native_walk* walk);

static SEXP attribute_reads_altrep(SEXP name, SEXP value, void* data)
{
  return reads_package_altrep(value, data) ? value : NULL;
}

/* Whether looking a variable up in 'env' can run the code of a package,
   as it does in a user-defined database. An R without HASHTAB does not
   tell one from another environment. */
static bool lookup_runs_code(SEXP env)
{
  return rws_r.hashtab == NULL || rws_env_is_database(env);
}

/* Whether this R lets a promise be looked into, which a look at a
   variable that is bound to one needs. */
static bool reads_promises(void)
{
  return rws_r.prcode != NULL && rws_r.prenv != NULL && rws_r.prvalue != NULL;
}

/*
 * Whether R's serialization runs R code when it comes to 'env'. It asks
 * native_persistent_name() about an environment unless R_IsNamespaceEnv()
 * or R_IsPackageEnv() says that it has a name, and then writes the name:
 *
 * - the first looks up '.__NAMESPACE__.' and the 'spec' of that, which
 *   calls the function of an active binding and the code of a
 *   user-defined database, and R reads the elements of what it found;
 * - the second reads the elements of the 'name' attribute;
 * - R warns that a package may not be available when loading, and a
 *   calling handler runs at the warning.
 *
 * The elements matter where the vector is ALTREP, whose class can be of a
 * package. Nothing is looked up here before it is known to run no code.
 */
static bool env_runs_code(SEXP env)
{
  if (env == R_GlobalEnv || env == R_BaseEnv || env == R_EmptyEnv || env == R_BaseNamespace)
    return false;
  /* what a look at a binding needs of R */
  if (!reads_promises() || !rws_has_binding_cells() || rws_r.levels == NULL)
    return true;
  if (lookup_runs_code(env) || is_active(R_NamespaceEnvSymbol, env))
    return true;

  SEXP info = bound_value(R_NamespaceEnvSymbol, env);
  if (info != NULL && TYPEOF(info) == ENVSXP) {
    if (lookup_runs_code(info) || is_active(R_SpecSymbol, info))
      return true;

    SEXP spec = bound_value(R_SpecSymbol, info);
    if (spec != NULL && ALTREP(spec))
      return true;
    RWS_KNOWN_PLAIN(spec);
  }

  SEXP name = rws_has_attributes(env) ? rws_map_attributes(env, find_attribute, Rf_install("name")) : NULL;
  if (name != NULL && ALTREP(name))
    return true;

  RWS_ATTRIBUTES_ASK(env, name, "R_IsPackageEnv() asks no other");
  return R_IsPackageEnv(env);
}

/*
 * Whether R's unserialization of what its serialization wrote for 'x'
 * may call the Unserialize method of an ALTREP class that is not one of
 * R's own, which gets what the reader made for native_persistent_name()
 * if the state of the vector leads there. R's serialization stops at what
 * it asks that hook about. Says yes once it has looked at 'walk->budget'
 * objects, counting one again for each way to it.
 *
 * Such a class has its methods called by R's serialization too. What else
 * of 'x' has that run R code is noted in 'walk->runs_code' on the way,
 * which is complete only where the answer is no.
 */
static bool reads_package_altrep(SEXP x, native_walk* walk)
{
  R_CheckStack();

  /* a loop for the cells of a list, of which there can be many */
  for (;;) {
    if (--walk->budget < 0)
      return true;

    switch (TYPEOF(x)) {
    case ENVSXP:
      walk->runs_code = walk->runs_code || env_runs_code(x);
      return false;
    case NILSXP:
    case SYMSXP:
    case CHARSXP:
    case SPECIALSXP:
    case BUILTINSXP:
    case EXTPTRSXP:
    case WEAKREFSXP:
      return false;
    default:
      break;
    }

    /* What one of R's own keeps in its first field is what R writes of
       it: the vector that a wrapper is around, the numbers of a sequence,
       and those that a string conversion has yet to format, which can be
       of a package's class. */
    if (ALTREP(x)) {
      SEXP wrapped;
      if (!known_altrep(x, &wrapped) || reads_package_altrep(R_altrep_data1(x), walk))
        return true;
    }
    if (rws_has_attributes(x) && rws_map_attributes(x, attribute_reads_altrep, walk) != NULL)
      return true;

    switch (TYPEOF(x)) {
    case LISTSXP:
    case LANGSXP:
    case DOTSXP:
      /* R writes a tag that is no symbol as it does any object */
      if (TAG(x) != R_NilValue && TYPEOF(TAG(x)) != SYMSXP && reads_package_altrep(TAG(x), walk))
        return true;
      if (reads_package_altrep(CAR(x), walk))
        return true;
      x = CDR(x);
      break;
    case BCODESXP:
      x = rws_bytecode_constants(x);
      break;
    case CLOSXP:
      if (!walk->leaves_closures && TYPEOF(rws_closure_body(x)) != BCODESXP)
        walk->runs_code = true;
      if (reads_package_altrep(rws_closure_env(x), walk) || reads_package_altrep(rws_closure_formals(x), walk))
        return true;
      x = rws_closure_body(x);
      break;
    case PROMSXP: {
      /* an R that does not let a promise be looked into: R's
         serialization writes one all the same, so this is to give up */
      if (!reads_promises())
        return true;

      rws_binding promise;
      rws_promise_binding(x, &promise);
      if (reads_package_altrep(promise.env, walk))
        return true;
      if (promise.type == RWS_BINDING_FORCED && reads_package_altrep(promise.value, walk))
        return true;
      x = promise.code;
      break;
    }
    case VECSXP:
    case EXPRSXP:
      /* not ALTREP: known_altrep() knows no list */
      for (R_xlen_t i = 0; i < XLENGTH(x); i++) {
        if (reads_package_altrep(VECTOR_ELT(x, i), walk))
          return true;
      }
      return false;
    default:
      return false;
    }
  }
}

/*
 * Whether R's serialization leaves a closure that is not compiled as it
 * is. It compiles one, and so runs the compiler, while a package that asks
 * for that is being built: compiler::compilePKGS() turns that on, and
 * nothing tells whether it is on but the call that sets it, which returns
 * what it was. That call is R code, and so is the one that puts it back:
 * an interrupt between the two would leave it off.
 */
static SEXP eval_in_base(void* data)
{
  return Rf_eval(data, R_BaseEnv);
}

static SEXP no_answer(SEXP condition, void* data)
{
  return R_NilValue;
}

static bool leaves_closures(void)
{
  /* Whether R has the function, which is asked with the first call of a
     process: catching an error that never comes took four times as long
     as writing a small object. */
  static enum { UNKNOWN, ABSENT, PRESENT } function = UNKNOWN;
  if (function == ABSENT)
    return false;

  SEXP off = PROTECT(Rf_lang2(Rf_install("compilePKGS"), Rf_ScalarLogical(FALSE)));
  SEXP call = PROTECT(Rf_lang2(Rf_install(".Internal"), off));

  SEXP was;
  if (function == UNKNOWN) {
    SEXP errors = PROTECT(Rf_mkString("error"));
    was = R_tryCatch(eval_in_base, call, errors, no_answer, NULL, NULL, NULL);
    UNPROTECT(1);
    function = TYPEOF(was) == LGLSXP && XLENGTH(was) == 1 ? PRESENT : ABSENT;
  } else {
    was = Rf_eval(call, R_BaseEnv);
  }

  /* an R without the function is not known to leave them */
  bool left = function == PRESENT && LOGICAL(was)[0] == FALSE;
  if (function == PRESENT && !left) {
    SETCAR(CDR(off), Rf_ScalarLogical(TRUE));
    Rf_eval(call, R_BaseEnv);
  }

  UNPROTECT(2);
  return left;
}

/*
 * Whether R's serialization of 'x' can run R code, which makes it a
 * callback: see rws_writer_before_callback(). It runs none for most of what
 * it is given, compiled code above all, and a writer that announced a
 * callback for each would copy its histories at every function of a
 * workspace (#726). What does run R code:
 *
 * - the methods of an ALTREP class of a package, and anything at all once
 *   the walk has given up;
 * - what env_runs_code() tells of an environment;
 * - the compiler, on a closure that is not compiled, unless
 *   leaves_closures() found that R leaves those as they are;
 * - a look for an interrupt, which R's serialization takes every so many
 *   objects, unless the writer holds interrupts: R then returns from the
 *   look at once, so the hold has to stay for as long as R writes.
 *
 * R warns of nothing else as it writes, and what it cannot write is an
 * error, which ends the write. Says in '*reads_altrep' what
 * reads_package_altrep() found.
 */
static bool runs_code(rws_writer* w, SEXP x, bool* reads_altrep)
{
  native_walk walk = { RWS_NATIVE_WALK, w->leaves_closures, false };
  *reads_altrep = reads_package_altrep(x, &walk);
  return *reads_altrep || walk.runs_code || !w->hold.active;
}

/*
 * Bytecode, builtins and ALTREP objects other than wrappers are written
 * with R's own serialization. Only vectors passed through the hook, such
 * as attributes and deferred numbers, are shared with the rest of the file.
 */
static void write_native(rws_writer* w, SEXP x)
{
  /* Asked of 'x' and not of what R is given to write, which is made only
     afterwards: a twin's class is asked for its length while it is made. */
  bool reads_altrep;
  bool callback = runs_code(w, x, &reads_altrep);
  if (callback)
    rws_writer_before_callback(w);

  native_output out = { 0 };
  PROTECT_WITH_INDEX(out.bytes = Rf_allocVector(RAWSXP, 256), &out.bytes_index);
  PROTECT_WITH_INDEX(out.hooks = Rf_allocVector(VECSXP, 4), &out.hooks_index);
  SEXP handle = PROTECT(R_MakeExternalPtr(&out, R_NilValue, R_NilValue));
  out.handle = handle;
  SEXP subject = PROTECT(native_subject(w, x, &out));

  /* Whether a reader's R gives what it is handed to the code of a
     package: see fit_unchanged(). Only a writer that replays fits, or
     looks their factors up, asks, and before any such code runs here,
     which can change what 'x' leads to: R's serialization runs it, and so
     does writing what that found. */
  if (!(w->policy.try_fit || w->policy.try_glm || w->policy.try_qr_lookups) || w->handed_over) {
    reads_altrep = false;
  } else if (subject != x) {
    /* what R is given to write: a stand-in is in place of what the
       writer writes itself, which is asked about when it is written */
    native_walk walk = { RWS_NATIVE_WALK, w->leaves_closures, false };
    reads_altrep = reads_package_altrep(subject, &walk);
  }

  struct R_outpstream_st stream;
  R_InitOutPStream(
    &stream,
    (R_pstream_data_t) &out,
    R_pstream_binary_format,
    3,
    native_put_char,
    native_put_bytes,
    native_persistent_name,
    handle
  );
  if (callback) {
    rws_release_interrupts(&w->hold);
    R_Serialize(subject, &stream);
  } else {
    RWS_TRUSTED("runs_code() found none to run");
    R_Serialize(subject, &stream);
  }
  rws_hold_interrupts(&w->hold);
  if (out.twin != NULL)
    rws_error("rws: internal error: R did not write a vector where it does");
  if (subject != x)
    release_twin(subject);

  rws_put_u8(w, RWS_NATIVE | RWS_FLAG_SHARED);
  rws_put_varint(w, (uint64_t) out.n_hooks);

  bool found_inside = false;
  for (R_xlen_t i = 0; i < out.n_hooks; i++) {
    SEXP object = VECTOR_ELT(out.hooks, i);
    bool stand_in = is_stand_in(object, handle);
    if (stand_in)
      object = take_stand_in(object);
    else
      found_inside = true;

    /* A stand-in has an id whatever its references. One that leads
       back to 'x' has 'x' written from inside it, attributes and all,
       before 'x' is known: what comes ahead of it is then met again. */
    write_item(w, object, stand_in);
  }

  /* a reader gives these to R's unserialization here */
  if (out.n_hooks > 0 && reads_altrep)
    w->handed_over = true;

  if (!write_postorder_marker(w, x, true)) {
    rws_put_varint(w, out.size);
    rws_category(w, RWS_STAT_native);
    rws_put_bytes(w, RAW(out.bytes), out.size);
    rws_category(w, RWS_STAT_metadata);
  }

  /* An ALTREP object says what R's serialization is to write of it, and
     may make that up on the spot. Nothing but 'out.hooks' then holds what
     was found in it, which is given ids and borrowed from like anything
     else, so the writer holds 'out.hooks' for as long as that matters.
     The attributes and deferred numbers are held separately. */
  if (found_inside)
    rws_writer_keep(w, out.hooks);

  UNPROTECT(4);
}

/* ---- the native encoding ---- */

typedef struct header_capture {
  unsigned char bytes[18 + RWS_ENCODING_MAX];
  size_t size RWS_AT_MOST(18 + RWS_ENCODING_MAX);
} header_capture;

RWS_TAKES(data, n)
static void capture_bytes(R_outpstream_t stream, void* data, int n)
{
  header_capture* capture = stream->data;

  size_t size = capture->size;
  size_t room = sizeof(capture->bytes) - size;
  size_t take = (size_t) n < room ? (size_t) n : room;
  memcpy(capture->bytes + size, data, take);
  capture->size = size + take;
}

static void capture_char(R_outpstream_t stream, int c)
{
  unsigned char byte = (unsigned char) c;
  capture_bytes(stream, &byte, 1);
}

/*
 * R has the name, and only tells its own serialization: the header of a
 * serialized object ends with it. So an object is serialized, and the name
 * read from its header, which is two bytes for the format and then four
 * integers: three versions and the length of the name.
 */
RWS_TAKES(name, size) RWS_REQUIRES(size > 0)
static void look_up_native_encoding(char* name, size_t size)
{
  header_capture capture = { { 0 }, 0 };

  struct R_outpstream_st stream;
  R_InitOutPStream(
    &stream,
    (R_pstream_data_t) &capture,
    R_pstream_binary_format,
    3,
    capture_char,
    capture_bytes,
    NULL,
    R_NilValue
  );
  R_Serialize(R_NilValue, &stream);

  name[0] = '\0';
  if (capture.size < 18 || capture.bytes[0] != 'B')
    return;

  int length;
  memcpy(&length, capture.bytes + 14, sizeof(length));
  if (length <= 0 || (size_t) length >= size || 18 + (size_t) length > capture.size)
    return;

  memcpy(name, capture.bytes + 18, (size_t) length);
  name[length] = '\0';
}

void rws_native_encoding(char* name, size_t size)
{
  /* the one name that R can be seen to have without being asked for it */
  static const char utf8[] = "UTF-8";
  if (rws_utf8_locale() && sizeof(utf8) <= size) {
    memcpy(name, utf8, sizeof(utf8));
    return;
  }

  look_up_native_encoding(name, size);
}

/* ---- items ---- */

static uint8_t classify(rws_writer* w, SEXP x, SEXPTYPE type)
{
  switch (type) {
  case LISTSXP:
  case LANGSXP:
  case DOTSXP:
    return RWS_PAIRLIST;
  case CLOSXP:
    return RWS_CLOSURE;
  case ENVSXP:
    if (is_namespace(w, x))
      return RWS_NAMESPACE;
    if (is_package_env(w, x))
      return RWS_PACKAGE_ENV;
    return RWS_ENV;
  case EXTPTRSXP:
    return RWS_EXTPTR;
  case WEAKREFSXP:
    return RWS_WEAKREF;
  case OBJSXP:
    return RWS_OBJECT;
  case PROMSXP:
    return RWS_PROMISE;
  case BCODESXP:
  case SPECIALSXP:
  case BUILTINSXP:
    return RWS_NATIVE;
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
  case EXPRSXP:
    break;
  default:
    rws_error("rws: cannot serialize an object of type '%s'", Rf_type2char(type));
  }

  if (ALTREP(x))
    return is_wrapper(w, x, type) ? RWS_WRAP : RWS_NATIVE;

  RWS_KNOWN_PLAIN(x);
  return vector_kind(type);
}

/* The kind of a vector that is written element by element. */
static uint8_t vector_kind(SEXPTYPE type)
{
  switch (type) {
  case LGLSXP:
    return RWS_LGL;
  case INTSXP:
    return RWS_INT;
  case REALSXP:
    return RWS_REAL;
  case CPLXSXP:
    return RWS_CPLX;
  case RAWSXP:
    return RWS_RAW;
  case STRSXP:
    return RWS_STR;
  case VECSXP:
    return RWS_LIST;
  default:
    return RWS_EXPR;
  }
}

/* The kinds of vector that R has wrappers for. */
static bool is_wrapped_kind(uint8_t kind)
{
  switch (kind) {
  case RWS_LGL:
  case RWS_INT:
  case RWS_REAL:
  case RWS_CPLX:
  case RWS_RAW:
  case RWS_STR:
  case RWS_LIST:
    return true;
  default:
    return false;
  }
}

/* How many objects attributes_hold_values() looks at before it gives up. */
#define RWS_VALUE_WALK 64

static bool holds_values(SEXP x, int* budget);

static SEXP attribute_holds_more(SEXP name, SEXP value, void* data)
{
  return holds_values(value, data) ? NULL : value;
}

/* Whether 'name', which need not end in a NUL, is that of a class of R's
   own: a sequence, a wrapper or strings that R has yet to format. It is one
   only under the package 'base', which any library can register a class of
   its own under. The classes that R maps files with are not among them. */
bool rws_own_altrep_name(const char* name, size_t size)
{
  static const char strings[] = "deferred_string";
  return (size >= 8 && memcmp(name, "compact_", 8) == 0) ||
         (size >= 5 && memcmp(name, "wrap_", 5) == 0) ||
         (size == sizeof(strings) - 1 && memcmp(name, strings, size) == 0);
}

/* Whether an ALTREP vector is one of R's that keeps nothing but numbers,
   or wraps a vector that is not a list. Other classes can keep anything. */
static bool known_altrep(SEXP x, SEXP* wrapped)
{
  *wrapped = NULL;
  if (TYPEOF(x) == VECSXP || rws_altrep_class_package(x) != Rf_install("base"))
    return false;

  const char* class = CHAR(PRINTNAME(rws_altrep_class_name(x)));
  if (!rws_own_altrep_name(class, strlen(class)))
    return false;

  if (strncmp(class, "wrap_", 5) == 0)
    *wrapped = R_altrep_data1(x);
  return true;
}

SEXP rws_plain_data(SEXP x)
{
  if (!ALTREP(x))
    return x;

  SEXP wrapped;
  if (!known_altrep(x, &wrapped) || wrapped == NULL || ALTREP(wrapped) || TYPEOF(wrapped) != TYPEOF(x))
    return NULL;
  return wrapped;
}

/*
 * Whether all that 'x' leads to is plain values: vectors, symbols and
 * lists of them. Those cannot lead back to what holds 'x', as R makes
 * cycles only through environments and other objects with identity. Says
 * no once it has looked at '*budget' objects.
 */
static bool holds_values(SEXP x, int* budget)
{
  if (--*budget < 0)
    return false;

  switch (TYPEOF(x)) {
  case NILSXP:
  case SYMSXP:
  case CHARSXP:
    return true;
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
  case EXPRSXP:
    break;
  default:
    return false;
  }

  if (ALTREP(x)) {
    SEXP wrapped;
    if (!known_altrep(x, &wrapped) || (wrapped != NULL && !holds_values(wrapped, budget)))
      return false;
    RWS_TRUSTED_PLAIN(x, "known_altrep() knows no list, and nothing else is asked below");
  }

  if (rws_has_attributes(x) && rws_map_attributes(x, attribute_holds_more, budget) != NULL)
    return false;

  if (TYPEOF(x) == VECSXP || TYPEOF(x) == EXPRSXP) {
    for (R_xlen_t i = 0; i < XLENGTH(x); i++) {
      if (!holds_values(VECTOR_ELT(x, i), budget))
        return false;
    }
  }

  return true;
}

/* Whether the attributes of 'x' hold plain values only; see holds_values(). */
static bool attributes_hold_values(SEXP x)
{
  int budget = RWS_VALUE_WALK;
  return rws_map_attributes(x, attribute_holds_more, &budget) == NULL;
}

/* Whether the wrapper 'x' is reached again while it is written. */
static bool wrapper_reentered(rws_writer* w, SEXP x)
{
  for (const rws_pending* p = w->pending; p != NULL; p = p->previous) {
    if (p->object == x)
      return true;
  }

  return false;
}

/* Whether a twin of 'data' is being written: see write_wrapper_data(). */
static bool twin_in_progress(rws_writer* w, SEXP data)
{
  for (const rws_pending* p = w->pending; p != NULL; p = p->previous) {
    if (p->object == data && p->twin != NULL)
      return true;
  }

  return false;
}

/* Kinds with identity, or whose ids are what keeps the file small. */
static bool always_shared(uint8_t kind)
{
  switch (kind) {
  case RWS_NAMESPACE:
  case RWS_PACKAGE_ENV:
  case RWS_ENV:
  case RWS_EXTPTR:
  case RWS_WEAKREF:
  case RWS_NATIVE:
  case RWS_PROMISE:
    return true;
  default:
    return false;
  }
}

/* ---- class-specific representations ---- */

/* Called before the first item, and again after each wrap method, which can
   load a package whose objects are in what it returns. The wrappers that
   the writer has already keep their indices, and are used to the end even
   if they have been replaced since. */
static void find_wrappers(rws_writer* w)
{
  SEXP user = PROTECT(rws_user_wrappers());
  SEXP namespaces = PROTECT(rws_loaded_namespaces());
  bool current = w->wrappers != NULL && user == w->wrapper_user &&
    R_compute_identical(namespaces, w->wrapper_namespaces, 0);
  if (!current) {
    SEXP previous = w->wrappers != NULL ? w->wrappers : R_NilValue;
    SEXP wrappers = PROTECT(rws_collect_wrappers(previous, user, namespaces));
    if (wrappers != R_NilValue) {
      rws_writer_keep(w, user);
      rws_writer_keep(w, namespaces);
      rws_writer_keep(w, wrappers);
      w->wrapper_user = user;
      w->wrapper_namespaces = namespaces;
      w->wrappers = wrappers;
    }
    UNPROTECT(1);
  }
  UNPROTECT(2);
}

/* Match the explicit classes in order, including names in another encoding. */
static R_xlen_t class_index(rws_writer* w, SEXP classes)
{
  if (classes == NULL || TYPEOF(classes) != STRSXP)
    return -1;

  RWS_TRUSTED("the list is what rws_collect_wrappers() made, and so are its names");
  SEXP names = Rf_getAttrib(w->wrappers, R_NamesSymbol);
  RWS_TRUSTED_PLAIN(names, "as above");
  for (R_xlen_t i = 0; i < XLENGTH(classes); i++) {
    SEXP name = STRING_ELT(classes, i);
    for (R_xlen_t j = 0; j < XLENGTH(names); j++) {
      RWS_TRUSTED("two strings are compared");
      if (R_compute_identical(name, STRING_ELT(names, j), 0))
        return j;
    }
  }
  return -1;
}

static R_xlen_t wrapper_index(rws_writer* w, SEXP x)
{
  return class_index(w, inspect_attribute(w, x, R_ClassSymbol));
}

typedef struct wrap_call {
  rws_writer* w;
  SEXP x;
  R_xlen_t index;
} wrap_call;

static SEXP call_wrap(void* data)
{
  wrap_call* call = data;
  rws_writer* w = call->w;
  SEXP wrapper = VECTOR_ELT(w->wrappers, call->index);
  SEXP method = VECTOR_ELT(wrapper, RWS_WRAPPER_WRAP);
  const char* class = CHAR(STRING_ELT(Rf_getAttrib(w->wrappers, R_NamesSymbol), call->index));

  if (method == R_NilValue || VECTOR_ELT(wrapper, RWS_WRAPPER_UNWRAP) == R_NilValue) {
    const char* package = CHAR(STRING_ELT(VECTOR_ELT(wrapper, RWS_WRAPPER_PACKAGE), 0));
    if (package[0] == '\0')
      rws_error("rws: the wrapper for class '%s' in the 'rws' option lacks a 'wrap' or 'unwrap' function", class);
    rws_error("rws: the wrapper for class '%s' from package '%s' lacks a 'wrap' or 'unwrap' function", class, package);
  }

  SEXP value = PROTECT(rws_call_method(method, call->x));
  find_wrappers(w);
  if (maybe_wrapped(w, value) && wrapper_index(w, value) == call->index)
    rws_error("rws: wrapper for class '%s' returned an object with the same wrapper", class);
  UNPROTECT(1);
  return value;
}

/* What the wrapper makes of an object, or NULL if it fails and the object
   is to be written as it is: see rws_note_failure(). */
static SEXP wrap_object(rws_writer* w, SEXP x, R_xlen_t index)
{
  wrap_call call = { w, x, index };
  if (w->wrapper_failures == NULL)
    return call_wrap(&call);

  bool failed;
  SEXP value = rws_try(call_wrap, &call, &failed);
  if (!failed)
    return value;

  /* The write starts again without what this one holds for compression,
     and the method is called again: see write_items_or_retry(). */
  PROTECT(value);
  if (w->restarts && Rf_inherits(value, "rws_memory_error")) {
    SEXP stop = PROTECT(Rf_lang2(Rf_install("stop"), value));
    Rf_eval(stop, R_BaseEnv);
  }

  SEXP class = STRING_ELT(Rf_getAttrib(w->wrappers, R_NamesSymbol), index);
  rws_note_failure(w->wrapper_failures, w->variable, class, value);
  UNPROTECT(1);

  /* it can have loaded a package before it failed */
  find_wrappers(w);
  return NULL;
}

/* A custom object has an id only after its representation is complete.
   Reserve its address in the meantime to catch a cycle. Keep these ids
   out of 'table': a vector rebuilt by a method cannot be counted on to
   lend its data to an ALTREP wrapper. */
static RWS_NOINLINE bool write_custom(rws_writer* w, SEXP x)
{
  R_CheckStack();
  R_xlen_t index = wrapper_index(w, x);
  if (index < 0)
    return false;

  /* A method added during this write can match an object that
     already has an ordinary representation. Keep its original id. */
  if (write_ref(w, x))
    return true;

  /* Nor is the twin of a hidden vector for the method of its class: see
     write_wrapper_data(). */
  for (const rws_pending* p = w->pending; p != NULL; p = p->previous) {
    if (p->twin == x || (p->object == x && p->twin == NULL))
      return false;
  }

  RWS_TRUSTED("the list is what rws_collect_wrappers() made, and so are its names");
  SEXP name = STRING_ELT(Rf_getAttrib(w->wrappers, R_NamesSymbol), index);
  uint32_t id;
  if (rws_table_get(&w->custom, x, &id)) {
    if (id == UINT32_MAX)
      rws_error("rws: wrapper for class '%s' refers back to the object being wrapped", CHAR(name));

    rws_put_u8(w, RWS_REF);
    rws_put_varint(w, id);
    return true;
  }
  rws_writer_track(w, x);

  RWS_TRUSTED("so are the lists in it, and the vector in each that names a package");
  SEXP package = VECTOR_ELT(VECTOR_ELT(w->wrappers, index), RWS_WRAPPER_PACKAGE);
  RWS_TRUSTED_PLAIN(package, "as above");
  if ((w->wrapper_flags & RWS_PACKAGE_WRAPPERS_ONLY) && CHAR(STRING_ELT(package, 0))[0] == '\0')
    rws_error("rws: wrapper for class '%s' comes from the 'rws' option", CHAR(name));

  rws_writer_before_callback(w);
  rws_release_interrupts(&w->hold);
  SEXP value = wrap_object(w, x, index);
  rws_hold_interrupts(&w->hold);
  if (value == NULL)
    return false;

  /* The writer can borrow data from the representation until commit. */
  PROTECT(value);
  rws_writer_keep(w, value);
  UNPROTECT(1);

  bool inserted;
  *rws_table_insert(&w->custom, x, &inserted) = UINT32_MAX;

  w->flags |= RWS_HEADER_CUSTOM;
  rws_put_u8(w, RWS_CUSTOM | RWS_FLAG_SHARED);
  write_string(w, name);
  write_string(w, STRING_ELT(package, 0));
  write_item(w, value, false);

  /* a reader gives it to the unwrap method here */
  w->handed_over = true;

  /* Writing the representation may have grown the table. */
  if (w->n_objects == UINT32_MAX)
    rws_error("rws: too many shared objects");
  w->custom.ids[rws_table_find(&w->custom, x)] = w->n_objects++;
  return true;
}

/* The kinds that write_postorder_marker() gives an id. */
static bool takes_postorder_id(uint8_t kind)
{
  return kind == RWS_ENV || kind == RWS_CLOSURE || kind == RWS_WRAP || kind == RWS_NATIVE;
}

/*
 * write_value() once 'x' is where a callback finds it. Out of line: inlined
 * into write_value(), it made lists of small vectors up to 8% slower to
 * write, as the compiler laid the code out differently.
 */
static RWS_NOINLINE bool write_held(rws_writer* w, SEXP x, bool force_shared, uintptr_t name)
{
  /* only this item, and none written in the course of it */
  bool column = w->table_column;
  bool loose = w->loose_vector;
  w->table_column = false;
  w->loose_vector = false;

  SEXPTYPE type = TYPEOF(x);
  switch (type) {
  case NILSXP:
    rws_put_u8(w, RWS_NULL);
    return false;
  case CHARSXP:
    rws_put_u8(w, RWS_CHAR);
    write_string(w, x);
    return true;
  case SYMSXP:
    if (x == R_MissingArg) {
      rws_put_u8(w, RWS_MISSING_ARG);
      return false;
    }
    write_symbol(w, x);
    return true;
  case ENVSXP:
    if (write_special_env(w, x))
      return false;
    break;
  default:
    break;
  }

  uint8_t kind = classify(w, x, type);
  if (maybe_wrapped(w, x) && kind != RWS_NAMESPACE && kind != RWS_PACKAGE_ENV) {
    if (write_custom(w, x))
      return true;

    /* A method that failed can still have changed how R stores 'x'. */
    kind = classify(w, x, type);
  }

  /* R writes a wrapper that knows nothing about the vector inside it, if
     that is not ALTREP too, as a vector with the wrapper's attributes. The
     attributes of the vector inside, which can be large and are out of
     sight, are left out (R's PR#18142). */
  SEXP wrapped = NULL;
  if (kind == RWS_WRAP && plain_wrapper(x)) {
    wrapped = R_altrep_data1(x);
    kind = vector_kind(type);
  }

  SEXP expanded = kind == RWS_NATIVE && type == STRSXP ? expanded_strings(x) : NULL;
  if (expanded != NULL) {
    wrapped = expanded;
    kind = RWS_STR;
  }

  /* A wrapper of a list that knows something about it is written around a
     twin of the list while the list's elements are being written (see
     write_wrapper_data()). Reached again while a twin of its list is
     written, it has no id yet, and would be written around another twin
     each time. There it is a list that keeps the data to itself, as below
     for one whose attributes lead back, and takes its id at its tag.
     Reached again anywhere else, it is written as a wrapper once more. */
  bool reentered = kind == RWS_WRAP && type == VECSXP && !ALTREP(R_altrep_data1(x)) &&
    wrapper_reentered(w, x) && twin_in_progress(w, R_altrep_data1(x));
  if (reentered) {
    wrapped = R_altrep_data1(x);
    kind = vector_kind(type);
  }

  /* An object with at most one reference is reachable along one path
     only, so it is written inline, and costs no table entry or id. The
     object that was asked for can be the exception: see
     rws_write_object(). */
  bool shared = force_shared || reentered || always_shared(kind) || rws_maybe_shared(x) || x == w->root_object;

  /* The other exception is an element of a list that is gone through
     twice, as the list and as a wrapper around it, where one of the two is
     reached from inside the other: see below. Nothing tells of that
     beforehand but the list having a second reference, which most lists
     have without a wrapper, so the element is written twice. That costs
     its bytes, and what is read no longer shares it; giving every element
     of every such list an id costs more. Where the wrapper's pass is the
     one inside, it gives the elements ids, so that the passes outside
     refer to those still to come, and a chain of wrappers does not write
     them again for each: see elements_repeated(). An element that is given
     an id whatever its references, as a wrapper that shares its data is
     below, must be found the second time. */
  bool shares_data = wrapped != NULL && rws_maybe_shared(wrapped);
  bool looked_up = shared || shares_data;
  if (looked_up && write_ref(w, x))
    return true;

  /* Such a wrapper and the vector inside it keep sharing their data, which
     is written with whichever of the two comes first, unless that is a
     wrapper with attributes that can lead back: see below. The other is
     then RWS_SAME_DATA, so the attributes of the vector inside are written
     only if it is reached itself. */
  uint32_t data_id;
  bool same_data = false;
  if (shares_data) {
    /* A list has to be all written first, which is when it is put with
       the data that is written. A reader whose R has no wrappers for
       lists copies the list, and would have the elements read so far. */
    same_data = (kind != RWS_LIST && rws_table_get(&w->table, wrapped, &data_id))
      || rws_table_get(&w->data_written, wrapped, &data_id);
  } else if (shared && w->data_written.count > 0 && is_wrapped_kind(kind)) {
    same_data = rws_table_get(&w->data_written, x, &data_id);
  }

  uint8_t tag = kind;
  if (same_data)
    tag = RWS_SAME_DATA;

  /* the vector inside may be reached later */
  bool lend_data = shares_data && !same_data && !reentered;
  if (lend_data)
    shared = true;

  R_CheckStack();

  if (shared)
    tag |= RWS_FLAG_SHARED;
  if (rws_has_attributes(x) || keep_growable_bit(x) || Rf_isObject(x))
    tag |= RWS_FLAG_ATTR;
  if (Rf_isS4(x))
    tag |= RWS_FLAG_S4;

  /* A vector that shares the data later is read as a wrapper around what
     has it, and so holds these attributes as well. They can lead back to
     that vector, unless they are plain values. Otherwise the wrapper stays
     one, around an item that has the data without them: see
     write_wrapper_data(). That reads back as ALTREP, and the item's
     encodings do not see the wrapper's dimensions or class, except that
     a list is still written as the columns of a table: see table_owner().

     A wrapper takes its id after what it wraps, so one reached again while
     that is written could not be referred to, and would be written around
     another twin of its data each time. There it is written as before but
     keeps the data to itself. */
  if (lend_data && rws_has_attributes(x) && !attributes_hold_values(x)) {
    lend_data = false;
    if (!wrapper_reentered(w, x)) {
      kind = RWS_WRAP;
      tag = (uint8_t) ((tag & ~RWS_KIND_MASK) | RWS_WRAP);
      wrapped = NULL;
    }
  }

  if (same_data) {
    rws_put_u8(w, tag);
    rws_put_varint(w, data_id);
    if (shared)
      register_object(w, x);
    if (tag & RWS_FLAG_ATTR)
      write_attributes(w, x);
    return looked_up;
  }

  bool postorder = takes_postorder_id(kind);
  if (shared && postorder)
    rws_writer_track(w, x);

  /* see write_custom() and wrapper_reentered() */
  rws_pending pending = { x, NULL, w->pending };
  if (kind == RWS_WRAP || (postorder && maybe_wrapped(w, x)))
    w->pending = &pending;

  /* Keep only detachable data, as in write_wrapper_data(). */
  if (wrapped != NULL && (expanded != NULL || !rws_wrapper_data_locked(x)))
    rws_writer_keep(w, wrapped);
  SEXP elements = wrapped;
  if (elements == NULL) {
    RWS_TRUSTED_PLAIN(x, "classify() gives the kind of a vector only to one that is not ALTREP");
    elements = x;
  }

  loose = loose && (kind == RWS_LGL || kind == RWS_INT || kind == RWS_REAL || kind == RWS_STR) &&
    rws_loose_due(w, (size_t) XLENGTH(elements));
  column = column || loose;

  switch (kind) {
  case RWS_LGL:
  case RWS_INT:
    write_atomic(w, x, elements, tag, sizeof(int), sizeof(int), kind == RWS_INT ? name : 0, column, false);
    break;
  case RWS_REAL:
    write_atomic(w, x, elements, tag, sizeof(double), sizeof(double), name, column, false);
    break;
  case RWS_CPLX:
    /* a complex number is two doubles */
    write_atomic(w, x, elements, tag, sizeof(Rcomplex), sizeof(double), 0, false, false);
    break;
  case RWS_RAW:
    write_atomic(w, x, elements, tag, 1, 1, 0, false, false);
    break;
  case RWS_STR:
    write_character(w, x, elements, tag, name, column);
    break;
  case RWS_LIST:
  case RWS_EXPR:
    write_list(w, x, elements, tag);
    break;
  case RWS_PAIRLIST:
    /* attributes and the S4 bit are recorded for each cell */
    write_pairlist(w, x, tag & (RWS_KIND_MASK | RWS_FLAG_SHARED));
    break;
  case RWS_PROMISE:
    write_promise(w, x, tag);
    break;
  case RWS_CLOSURE:
    write_closure(w, x, tag);
    break;
  case RWS_ENV:
    write_env(w, x, tag);
    break;
  case RWS_NAMESPACE:
    write_namespace(w, x);
    break;
  case RWS_PACKAGE_ENV:
    write_package_env(w, x);
    break;
  case RWS_EXTPTR:
    rws_put_u8(w, tag);
    register_object(w, x);
    write_item(w, R_ExternalPtrTag(x), false);
    write_item(w, R_ExternalPtrProtected(x), false);
    if (tag & RWS_FLAG_ATTR)
      write_attributes(w, x);
    break;
  case RWS_WEAKREF:
  case RWS_OBJECT:
    rws_put_u8(w, tag);
    if (shared)
      register_object(w, x);
    if (tag & RWS_FLAG_ATTR)
      write_attributes(w, x);
    break;
  case RWS_WRAP:
    write_wrapper(w, x, tag);
    break;
  default:
    write_native(w, x);
    break;
  }

  if (loose)
    rws_loose_tried(w);

  /* The vector writers are out of line so their stack frames are gone
     before another vector is written as an attribute of this one. */
  if ((tag & RWS_FLAG_ATTR) && (is_wrapped_kind(kind) || kind == RWS_EXPR))
    write_attributes(w, x);

  /* the trials of 'x' are done with */
  rws_writer_trim_work(w);
  w->pending = pending.previous;

  /* Only after a vector: its attributes can have made a callback here
     already, and not every caller is ready for one after a symbol. */
  if (is_wrapped_kind(kind))
    rws_writer_look(w);

  /* Not before everything under the wrapper is written. Its own
     attributes can lead to the vector inside, which would then be read
     as a wrapper around the vector it is an attribute of. R makes no
     such loop, and its .Internal(inspect()) does not come back from
     one. That vector is written whole instead. */
  SEXP written = lend_data ? wrapped : NULL;

  /* a list that is all written is there for a wrapper around it */
  if (kind == RWS_LIST && wrapped == NULL && shared)
    written = x;

  if (written != NULL)
    register_data(w, written, x);

  return looked_up;
}

/* Returns whether 'x' was looked up, by its address or as a string. */
static bool write_value(rws_writer* w, SEXP x, bool force_shared, uintptr_t name)
{
  /* R code that a callback runs can drop the last reference to 'x' while
     the writer still reads its data or goes through its elements. The
     callback holds it first: see rws_writer_before_callback(). */
  rws_in_progress in_progress = { x, false, w->in_progress };
  w->in_progress = &in_progress;
  bool looked_up = write_held(w, x, force_shared, name);
  w->in_progress = in_progress.outer;
  return looked_up;
}

/* ---- entry points ---- */

void rws_write_header(rws_writer* w, uint8_t content)
{
  if (!(w->wrapper_flags & RWS_NO_WRAP))
    find_wrappers(w);
  bool compress = w->policy.mode != RWS_NONE;

  char encoding[RWS_ENCODING_MAX + 1];
  rws_native_encoding(encoding, sizeof(encoding));
  size_t encoding_size = strlen(encoding);
  RWS_TRUSTED_BOUND(encoding_size <= RWS_ENCODING_MAX, "rws_native_encoding() ends the name within the buffer");

  w->content = content;
  if (compress)
    w->initial_flags |= RWS_HEADER_BLOCKS;
  if (encoding_size > 0)
    w->initial_flags |= RWS_HEADER_ENCODING;

  uint8_t bytes[RWS_HEADER_SIZE];
  rws_encode_header(bytes, w);
  rws_put_bytes(w, bytes, sizeof(bytes));

  const uint8_t writer[1 + RWS_WRITER_BYTES] = {
    RWS_WRITER_BYTES,
    RWS_VERSION_MAJOR,
    RWS_VERSION_MINOR,
    RWS_VERSION_PATCH,
    (uint8_t) (rws_r.version >> 16),
    (uint8_t) (rws_r.version >> 8),
    (uint8_t) rws_r.version
  };
  rws_put_bytes(w, writer, sizeof(writer));

  if (encoding_size > 0) {
    rws_put_u8(w, (uint8_t) encoding_size);
    rws_put_bytes(w, encoding, encoding_size);
  }

  if (compress)
    rws_writer_start_blocks(w);

  /* from here on there is something to borrow, and to hold */
  rws_hold_interrupts(&w->hold);

  /* R code, so before there is anything for it to change, and with
     interrupts held, so that none comes between its two calls */
  RWS_TRUSTED("the header is too short to be left where it is");
  w->leaves_closures = leaves_closures();
}

void rws_write_object(rws_writer* w, SEXP object)
{
  /* The caller's reference is not one R counts, so a cycle can lead back
     to the object even when it looks unshared. */
  w->root_object = object;

  /* The fits in a list of a few objects. What a class wrapper writes in
     place of the list need not have them, and only its plain elements
     have a length that no package code is run for. */
  if (w->policy.try_predictions && TYPEOF(object) == VECSXP && !rws_has_class_wrapper(w, object, true)) {
    SEXP elements = rws_plain_elements(w, object);
    R_xlen_t n = elements != NULL && XLENGTH(elements) <= 256 ? XLENGTH(elements) : 0;
    for (R_xlen_t i = 0; i < n; i++)
      rws_note_coefficients(w, VECTOR_ELT(elements, i));
  }

  write_item(w, object, true);
}
