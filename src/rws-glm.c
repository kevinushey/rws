#include <float.h>
#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

/* as in rws-qr.c: no sum or product here may be regrouped */
#if defined(__clang__) && __clang_major__ >= 13
# pragma clang fp reassociate(off)
#endif

/*
 * Four vectors of a glm() fit, computed from other elements of its list.
 *
 * glm.fit() ends with
 *
 *   eta <- drop(x %*% start)
 *   mu <- linkinv(eta <- eta + offset)
 *   residuals <- (y - mu) / mu.eta(eta)
 *   wt[good] <- w^2
 *
 * where 'x' is the model matrix, 'start' the coefficients with zero for
 * those that are NA, and 'w' what each row of 'x' was multiplied by before
 * the last QR factorization. A replayed QR matrix (rws-qr.c) holds the
 * columns of 'x' and, as the scale of each row below the first p, 'w'. So
 *
 *   linear.predictors  is the product that the QR matrix kept, in a fit
 *                      without an offset: RWS_GLM_PRODUCT
 *   weights            is the square of each scale that it kept:
 *                      RWS_GLM_WEIGHTS
 *   fitted.values      is linkinv(linear.predictors): RWS_GLM_FITTED
 *   residuals          is (y - linkinv(eta)) / mu.eta(eta) of the linear
 *                      predictors 'eta': RWS_GLM_RESIDUALS
 *
 * The first two come after the QR matrix in the list. The other two come
 * before the linear predictors and the response: the list is written with
 * those two elements moved behind them, after RWS_COLUMN_ORDER_MARKER, and
 * each names by its position in the list what it is computed from.
 *
 * R's link functions call the C library's exp(), which differs in the last
 * bit from one platform to another, and here it is rws_exp(), the
 * correctly rounded one. Whatever a reader computes otherwise than the
 * writer's R did is in the record, as corrections: an element in a
 * thousand or so for the logit and log links, the first p weights, which
 * have no scale, and any of the first p linear predictors whose row of the
 * model matrix the QR matrix did not need to the bit. A vector with more
 * than one element in CORRECTION_SHARE wrong is written as it is.
 *
 * As for a QR matrix, the hash of the vector says that a reader's
 * arithmetic gave the bits that were written.
 */

#define CORRECTION_SHARE 8

/* A fit has at least the elements that glm.fit() returns, and few more
   than the ones that glm() adds. */
#define MIN_ELEMENTS 16
#define MAX_ELEMENTS 256

/* A shorter vector is not worth the look. */
#define MIN_ROWS 32

/* How many leading elements choose the link function. */
#define LINK_SAMPLE 64

/* Elements computed at a time, to be compared with the vector. */
#define CHUNK 256

void rws_free_kept_qr(rws_kept_qr* kept)
{
  free(kept->product);
  free(kept->scales);
  memset(kept, 0, sizeof(*kept));
}

void rws_keep_qr(rws_kept_qr* kept, size_t rows, size_t columns, bool product, bool scales)
{
  rws_free_kept_qr(kept);
  kept->rows = rows;
  kept->columns = columns;

  if (product) {
    kept->product = calloc(rows, sizeof(double));
    if (kept->product == NULL)
      rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) rows * sizeof(double));
  }
  if (scales) {
    kept->scales = malloc((rows - columns) * sizeof(double));
    if (kept->scales == NULL)
      rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) (rows - columns) * sizeof(double));
  }
}

/* ---- the arithmetic, as both sides run it ---- */

/* Each operation rounds by itself, as it does in R: its link functions are
   compiled from expressions that have no product to fuse with a sum, and
   these have none either, whatever a compiler makes of the functions that
   they are inlined into. */
#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(_MSC_VER)
# pragma fp_contract(off)
#endif
#if defined(__GNUC__) && !defined(__clang__)
# define GLM_APART __attribute__((optimize("fp-contract=off")))
#else
# define GLM_APART
#endif

/* exp() as pmax(exp(eta), .Machine$double.eps) needs it: below the range
   of rws_exp() the result is less than that, and above it nothing is
   computed, which leaves a NaN for a correction. */
GLM_APART
static inline double floored_exp(double eta)
{
  if (eta < -RWS_EXP_MAX)
    return DBL_EPSILON;

  double e = rws_exp(eta);
  return e < DBL_EPSILON ? DBL_EPSILON : e;
}

/* linkinv(eta) and mu.eta(eta) of make.link(), and of logit_linkinv() and
   logit_mu_eta() in R's family.c, operation for operation. */
GLM_APART
static inline void link_values(unsigned link, double eta, double* mu, double* mu_eta)
{
  switch (link) {
  case RWS_LINK_LOG:
    *mu = *mu_eta = floored_exp(eta);
    return;
  case RWS_LINK_LOGIT: {
    if (eta < -30 || eta > 30) {
      double odds = eta < -30 ? DBL_EPSILON : 1 / DBL_EPSILON;
      *mu = odds / (1 + odds);
      *mu_eta = DBL_EPSILON;
      return;
    }
    double e = rws_exp(eta);
    double one_plus = 1 + e;
    *mu = e / one_plus;
    *mu_eta = e / (one_plus * one_plus);
    return;
  }
  case RWS_LINK_INVERSE:
    *mu = 1 / eta;
    *mu_eta = -(1 / (eta * eta));
    return;
  default:
    *mu = eta;
    *mu_eta = 1;
    return;
  }
}

/* What a vector is computed from. */
typedef struct glm_source {
  unsigned kind, link;
  size_t columns;         /* RWS_GLM_WEIGHTS: how many leading elements have no scale */
  const double* kept;     /* the product, or the scales */
  const double* eta;
  const double* response; /* or 'counts': R subtracts from an integer as from the double that it is */
  const int* counts;
} glm_source;

/* Elements 'from' to 'from' + 'count' - 1 of the vector, into 'out'. */
GLM_APART
static void compute(const glm_source* s, size_t from, size_t count, double* out)
{
  switch (s->kind) {
  case RWS_GLM_PRODUCT:
    memcpy(out, s->kept + from, count * sizeof(double));
    return;
  case RWS_GLM_WEIGHTS:
    for (size_t i = 0; i < count; i++) {
      size_t row = from + i;
      out[i] = row < s->columns ? 0 : s->kept[row - s->columns] * s->kept[row - s->columns];
    }
    return;
  case RWS_GLM_FITTED:
    for (size_t i = 0; i < count; i++) {
      double mu_eta;
      link_values(s->link, s->eta[from + i], &out[i], &mu_eta);
    }
    return;
  default:
    for (size_t i = 0; i < count; i++) {
      double mu, mu_eta;
      link_values(s->link, s->eta[from + i], &mu, &mu_eta);
      double y = s->counts != NULL ? (double) s->counts[from + i] : s->response[from + i];
      out[i] = (y - mu) / mu_eta;
    }
    return;
  }
}
#if defined(__clang__)
# pragma clang fp contract(on)
#elif defined(_MSC_VER)
# pragma fp_contract(on)
#endif

/* Whether compute() gives here, and now, what it gives everywhere: other
   code can have changed the rounding mode since the last look. */
static bool exact(const glm_source* s)
{
  if (!rws_exact_division())
    return false;

  bool exponential = s->kind >= RWS_GLM_FITTED && (s->link == RWS_LINK_LOG || s->link == RWS_LINK_LOGIT);
  return !exponential || rws_exp_exact();
}

/* A NaN that is computed has whatever sign and payload the processor
   makes, so it is never taken for the one that was stored. */
static inline bool same_double(double computed, double stored)
{
  uint64_t a, b;
  memcpy(&a, &computed, 8);
  memcpy(&b, &stored, 8);
  return a == b && computed == computed;
}

/* How many of the first 'n' elements of 'data' are not what is computed,
   giving up once that is more than 'limit'. */
static size_t differing(const glm_source* s, const double* data, size_t n, size_t limit)
{
  double computed[CHUNK];
  size_t wrong = 0;
  for (size_t from = 0; from < n && wrong <= limit; from += CHUNK) {
    size_t count = n - from < CHUNK ? n - from : CHUNK;
    compute(s, from, count, computed);
    for (size_t i = 0; i < count; i++)
      wrong += !same_double(computed[i], data[from + i]);
  }
  return wrong;
}

/* ---- reader ---- */

uint64_t rws_glm_shape(rws_reader* r)
{
  if (!(r->block_versions & RWS_VERSION_GLM))
    rws_corrupt("invalid glm vector");

  /* an empty vector reads no record */
  uint64_t n = rws_get_varint(r);
  if (n == 0)
    rws_corrupt("invalid glm vector");
  return n;
}

/* The element of the list being read that the stream names by its
   position: a vector of 'n' elements that the list has already, of doubles
   or, if 'integers' allows, of integers. */
static const void* element_at(rws_reader* r, size_t n, bool* integers)
{
  uint64_t at = rws_get_varint(r);
  SEXP list = r->filling != NULL ? r->filling->list : NULL;
  if (list == NULL || TYPEOF(list) != VECSXP || at >= (uint64_t) XLENGTH(list))
    rws_corrupt("invalid glm vector");

  /* One that shares its data was read as a wrapper, around a wrapper if
     what has the data was read as one: its data is asked of the vector
     inside, as asking the wrapper can make it copy them. */
  SEXP x = VECTOR_ELT(list, (R_xlen_t) at);
  int type = TYPEOF(x);
  for (int depth = 0; depth < 2 && ALTREP(x) && TYPEOF(R_altrep_data1(x)) == type; depth++)
    x = R_altrep_data1(x);

  bool known = type == REALSXP || (type == INTSXP && integers != NULL);
  if (!known || ALTREP(x) || (uint64_t) XLENGTH(x) != n)
    rws_corrupt("invalid glm vector");
  if (integers != NULL)
    *integers = type == INTSXP;
  return DATAPTR_RO(x);
}

void rws_read_glm(rws_reader* r, double* data, size_t n)
{
  rws_kept_qr* kept = &r->kept_qr;
  glm_source source = { 0 };
  source.kind = rws_get_u8(r);
  switch (source.kind) {
  case RWS_GLM_PRODUCT:
    if (kept->product == NULL || kept->rows != n)
      rws_corrupt("invalid glm vector");
    source.kept = kept->product;
    break;
  case RWS_GLM_WEIGHTS:
    if (kept->scales == NULL || kept->rows != n)
      rws_corrupt("invalid glm vector");
    source.kept = kept->scales;
    source.columns = kept->columns;
    break;
  case RWS_GLM_FITTED:
  case RWS_GLM_RESIDUALS:
    source.link = rws_get_u8(r);
    if (source.link >= RWS_LINKS)
      rws_corrupt("invalid glm vector");
    source.eta = element_at(r, n, NULL);
    if (source.kind == RWS_GLM_RESIDUALS) {
      bool integers;
      const void* response = element_at(r, n, &integers);
      if (integers)
        source.counts = response;
      else
        source.response = response;
    }
    break;
  default:
    rws_corrupt("invalid glm vector");
  }

  /* Nothing runs between here and the last element. */
  if (!exact(&source))
    rws_unsupported("rws: input holds numbers in a form that cannot be read exactly on this platform");
  for (size_t from = 0; from < n; from += CHUNK)
    compute(&source, from, n - from < CHUNK ? n - from : CHUNK, data + from);

  /* each is kept for one vector */
  if (source.kind == RWS_GLM_PRODUCT) {
    free(kept->product);
    kept->product = NULL;
  } else if (source.kind == RWS_GLM_WEIGHTS) {
    free(kept->scales);
    kept->scales = NULL;
  }

  uint64_t count = rws_get_varint(r);
  if (count > n)
    rws_corrupt("invalid glm vector corrections");
  uint64_t at = 0;
  for (uint64_t j = 0; j < count; j++) {
    uint64_t gap = rws_get_varint(r);
    if (gap >= n - at || (j != 0 && gap == 0))
      rws_corrupt("invalid glm vector correction");
    at += gap;
    rws_get_bytes(r, data + at, 8);
  }

  /* an exponential takes about as long as a few bytes of a block */
  r->unpolled += n * (source.kind >= RWS_GLM_FITTED ? 8 : 1);
  rws_reader_poll(r);

  uint64_t expected;
  rws_get_bytes(r, &expected, sizeof(expected));
  if (rws_hash_bytes(data, n * sizeof(double)) != expected) {
    /* damage is the likelier cause, and the digest of a file tells it
       from the other one */
    rws_reader_check_ahead(r);
    rws_error(
      "rws: a vector of a model was not restored as it was saved: "
      "the input is corrupt or cannot be read exactly on this platform"
    );
  }
}

/* ---- writer ---- */

static SEXP find_attribute(SEXP name, SEXP value, void* data)
{
  return name == data ? value : NULL;
}

/* The vector that has the elements of 'x' as they are written, if 'x' is
   of 'type' and its length can be asked without running the code of a
   package's ALTREP class. */
static SEXP plain(rws_writer* w, SEXP x, int type)
{
  return TYPEOF(x) == type ? rws_plain_elements(w, x) : NULL;
}

/* The data of 'x' as it is written, if 'x' is such a vector of 'n'
   elements. */
static const void* elements(rws_writer* w, SEXP x, int type, size_t n)
{
  SEXP vector = plain(w, x, type);
  return vector != NULL && (size_t) XLENGTH(vector) == n ? DATAPTR_RO(vector) : NULL;
}

const void* rws_glm_element(rws_writer* w, SEXP x)
{
  int type = TYPEOF(x);
  SEXP vector = type == REALSXP || type == INTSXP ? plain(w, x, type) : NULL;
  return vector != NULL ? DATAPTR_RO(vector) : NULL;
}

/* The names of the list 'x' if it has one for each of its 'n' elements. */
static const SEXP* element_names(SEXP x, R_xlen_t n)
{
  if (TYPEOF(x) != VECSXP || ALTREP(x) || XLENGTH(x) != n)
    return NULL;

  SEXP names = rws_map_attributes(x, find_attribute, R_NamesSymbol);
  if (names == NULL || TYPEOF(names) != STRSXP || ALTREP(names) || XLENGTH(names) != n)
    return NULL;
  return STRING_PTR_RO(names);
}

/* The QR matrix of a fit and what it was pivoted by, from its 'qr'. */
static void find_qr(rws_writer* w, SEXP qr, rws_glm* fit)
{
  R_xlen_t n = TYPEOF(qr) == VECSXP && !ALTREP(qr) ? XLENGTH(qr) : 0;
  const SEXP* names = n > 0 ? element_names(qr, n) : NULL;
  if (names == NULL)
    return;

  SEXP matrix = NULL, pivot = NULL;
  const SEXP* items = DATAPTR_RO(qr);
  for (R_xlen_t i = 0; i < n; i++) {
    const char* name = CHAR(names[i]);
    if (strcmp(name, "qr") == 0)
      matrix = items[i];
    else if (strcmp(name, "pivot") == 0)
      pivot = items[i];
  }
  SEXP inside = matrix != NULL ? plain(w, matrix, REALSXP) : NULL;
  if (inside == NULL)
    return;

  SEXP dim = rws_map_attributes(matrix, find_attribute, R_DimSymbol);
  if (dim == NULL || TYPEOF(dim) != INTSXP || ALTREP(dim) || XLENGTH(dim) != 2)
    return;
  const int* extent = DATAPTR_RO(dim);
  int rows = extent[0], columns = extent[1];
  if (columns < 1 || rows <= columns || (R_xlen_t) rows * columns != XLENGTH(inside))
    return;

  fit->qr = DATAPTR_RO(inside);
  fit->rows = (size_t) rows;
  fit->columns = (size_t) columns;
  if (pivot != NULL)
    fit->pivot = elements(w, pivot, INTSXP, (size_t) columns);
}

/* The link function that gives the most of the leading elements, or
   RWS_LINKS if none gives most of them. */
static unsigned find_link(glm_source* s, const double* data, size_t n)
{
  size_t sample = n < LINK_SAMPLE ? n : LINK_SAMPLE;
  unsigned best = RWS_LINKS;
  size_t fewest = sample / CORRECTION_SHARE;
  for (unsigned link = 0; link < RWS_LINKS; link++) {
    s->link = link;
    if (!exact(s))
      continue;

    size_t wrong = differing(s, data, sample, fewest);
    if (wrong <= fewest) {
      best = link;
      fewest = wrong == 0 ? 0 : wrong - 1;
      if (wrong == 0)
        break;
    }
  }
  return best;
}

bool rws_glm_find(
  rws_writer* w,
  SEXP x,
  const SEXP* items,
  R_xlen_t n,
  bool reorder,
  rws_glm* fit,
  rws_column_order* order
) {
  if (!w->policy.try_glm || n < MIN_ELEMENTS || n > MAX_ELEMENTS)
    return false;
  const SEXP* names = element_names(x, n);
  if (names == NULL)
    return false;

  enum { QR, COEFFICIENTS, ETA, WEIGHTS, FITTED, RESIDUALS, RESPONSE, OFFSET, PARTS };
  static const char* const part_names[PARTS] = {
    "qr", "coefficients", "linear.predictors", "weights", "fitted.values", "residuals", "y", "offset"
  };
  R_xlen_t at[PARTS];
  for (int part = 0; part < PARTS; part++)
    at[part] = -1;
  for (R_xlen_t i = 0; i < n; i++) {
    const char* name = CHAR(names[i]);
    for (int part = 0; part < PARTS; part++) {
      if (strcmp(name, part_names[part]) == 0)
        at[part] = i;
    }
  }
  if (at[ETA] < 0)
    return false;

  memset(fit, 0, sizeof(*fit));
  if (at[QR] >= 0)
    find_qr(w, items[at[QR]], fit);

  /* Rows of no weight are not in the QR matrix, which is then the matrix
     of other rows than the vectors have. */
  SEXP predictors = plain(w, items[at[ETA]], REALSXP);
  size_t rows = predictors != NULL ? (size_t) XLENGTH(predictors) : 0;
  if (fit->qr != NULL && fit->rows != rows)
    fit->qr = NULL;
  fit->rows = rows;
  if (rows < MIN_ROWS)
    return false;

  fit->eta = DATAPTR_RO(predictors);
  fit->eta_at = (unsigned) at[ETA];
  fit->offset = at[OFFSET] >= 0 && items[at[OFFSET]] != R_NilValue;
  if (at[COEFFICIENTS] >= 0 && fit->qr != NULL) {
    fit->coefficients = elements(w, items[at[COEFFICIENTS]], REALSXP, fit->columns);
    fit->coefficients_at = (unsigned) at[COEFFICIENTS];
  }
  if (at[WEIGHTS] >= 0 && fit->qr != NULL) {
    fit->weights = elements(w, items[at[WEIGHTS]], REALSXP, rows);
    fit->weights_at = (unsigned) at[WEIGHTS];
  }
  if (at[RESPONSE] >= 0) {
    fit->counts = TYPEOF(items[at[RESPONSE]]) == INTSXP;
    fit->response = elements(w, items[at[RESPONSE]], fit->counts ? INTSXP : REALSXP, rows);
    fit->response_at = (unsigned) at[RESPONSE];
  }
  if (at[FITTED] >= 0) {
    fit->fitted = elements(w, items[at[FITTED]], REALSXP, rows);
    fit->fitted_at = (unsigned) at[FITTED];
  }
  if (at[RESIDUALS] >= 0 && fit->response != NULL) {
    fit->residuals = elements(w, items[at[RESIDUALS]], REALSXP, rows);
    fit->residuals_at = (unsigned) at[RESIDUALS];
  }

  /* Not with a link function that this file does not have, for which the
     order of the list is then left as it is. */
  glm_source source = { .eta = fit->eta };
  if (fit->counts)
    source.counts = fit->response;
  else
    source.response = fit->response;
  source.kind = RWS_GLM_FITTED;
  if (fit->fitted != NULL && find_link(&source, fit->fitted, rows) == RWS_LINKS)
    fit->fitted = NULL;
  source.kind = RWS_GLM_RESIDUALS;
  if (fit->residuals != NULL && find_link(&source, fit->residuals, rows) == RWS_LINKS)
    fit->residuals = NULL;

  /* The fitted values and the residuals are written after what they are
     computed from. In a fit they come before it, next to one another:
     the elements from the first of the two to the last are moved behind
     the last of what they are computed from, unless that would move some
     of it as well. */
  R_xlen_t eta = at[ETA];
  R_xlen_t sources = fit->residuals != NULL && at[RESPONSE] > eta ? at[RESPONSE] : eta;
  bool fitted_early = fit->fitted != NULL && at[FITTED] < eta;
  bool residuals_early = fit->residuals != NULL && at[RESIDUALS] < sources;
  *order = (rws_column_order) { 0 };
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
    R_xlen_t end = (residuals_early ? sources : eta) + 1;

    bool apart = eta >= middle && (!residuals_early || at[RESPONSE] >= middle);
    if (reorder && apart) {
      order->first = (unsigned) first;
      order->middle = (unsigned) middle;
      order->end = (unsigned) end;
    } else {
      if (fitted_early)
        fit->fitted = NULL;
      if (residuals_early)
        fit->residuals = NULL;
    }
  }

  bool from_qr = fit->qr != NULL && (fit->weights != NULL || (fit->coefficients != NULL && fit->pivot != NULL &&
                                                              !fit->offset));
  return from_qr || fit->fitted != NULL || fit->residuals != NULL;
}

/* Whether the list that holds the fit still has 'data' as its element
   'at': C code that ran at a look for an interrupt can have put another
   there, and nothing else then keeps 'data'. */
static bool still_holds(rws_writer* w, const rws_glm* fit, unsigned at, const void* data)
{
  return rws_glm_element(w, VECTOR_ELT(fit->filling->list, at)) == data;
}

bool rws_glm_multipliers(rws_writer* w, const double* qr, size_t rows, size_t columns, double* out)
{
  const rws_glm* fit = w->glm;
  if (fit == NULL || fit->qr != qr || fit->rows != rows || fit->columns != columns || fit->offset ||
      fit->coefficients == NULL || fit->pivot == NULL ||
      !still_holds(w, fit, fit->coefficients_at, fit->coefficients))
    return false;

  /* glm.fit() multiplies by zero where a coefficient is NA */
  for (size_t k = 0; k < columns; k++) {
    int column = fit->pivot[k];
    if (column < 1 || (size_t) column > columns)
      return false;

    double coefficient = fit->coefficients[column - 1];
    if (isinf(coefficient))
      return false;
    out[k] = isnan(coefficient) ? 0 : coefficient;
  }
  return true;
}

const double* rws_glm_weights(rws_writer* w, const double* qr, size_t rows, size_t columns)
{
  const rws_glm* fit = w->glm;
  if (fit == NULL || fit->qr != qr || fit->rows != rows || fit->columns != columns || fit->weights == NULL ||
      !still_holds(w, fit, fit->weights_at, fit->weights))
    return NULL;
  return fit->weights;
}

/* Whether the list that holds the fit is writing 'data', which it has as
   'part', as its element 'at'. With an identity link R has one vector be
   the linear predictors and the fitted values, so the element says which
   of the two is written, and not the data. */
static bool writing(const rws_writer* w, const rws_glm* fit, const void* data, const void* part, unsigned at)
{
  return w->filling == fit->filling && fit->current == data && data == part && fit->at == at;
}

static size_t response_size(const rws_glm* fit)
{
  return fit->rows * (fit->counts ? sizeof(int) : sizeof(double));
}

void rws_glm_written(rws_writer* w, const void* data, size_t n)
{
  rws_glm* fit = w->glm;
  if (n != fit->rows)
    return;

  if (writing(w, fit, data, fit->eta, fit->eta_at)) {
    fit->eta_written = true;
    fit->eta_hash = rws_hash_bytes(data, n * sizeof(double));
  } else if (writing(w, fit, data, fit->response, fit->response_at)) {
    fit->response_written = true;
    fit->response_hash = rws_hash_bytes(data, response_size(fit));
  }
}

/* What computes 'data', the element that the fit's list is writing, from
   what a reader has by then, or false. */
static bool find_source(rws_writer* w, const double* data, size_t n, glm_source* s)
{
  const rws_glm* fit = w->glm;
  if (n != fit->rows)
    return false;

  const rws_kept_qr* kept = &w->kept_qr;
  bool from_qr = fit->qr != NULL && kept->owner == fit->qr && kept->rows == n;
  memset(s, 0, sizeof(*s));
  if (writing(w, fit, data, fit->eta, fit->eta_at)) {
    if (!from_qr || kept->product == NULL)
      return false;

    s->kind = RWS_GLM_PRODUCT;
    s->kept = kept->product;
    return exact(s);
  }
  if (writing(w, fit, data, fit->weights, fit->weights_at)) {
    if (!from_qr || kept->scales == NULL)
      return false;

    s->kind = RWS_GLM_WEIGHTS;
    s->kept = kept->scales;
    s->columns = kept->columns;
    return exact(s);
  }

  /* From the linear predictors and the response as the stream has them:
     R code that ran since, at a look for an interrupt, can have changed
     either. */
  bool fitted = writing(w, fit, data, fit->fitted, fit->fitted_at);
  bool residuals = !fitted && writing(w, fit, data, fit->residuals, fit->residuals_at);
  if (!(fitted || residuals) || !fit->eta_written || !still_holds(w, fit, fit->eta_at, fit->eta) ||
      rws_hash_bytes(fit->eta, n * sizeof(double)) != fit->eta_hash)
    return false;
  if (residuals && (!fit->response_written || !still_holds(w, fit, fit->response_at, fit->response) ||
                    rws_hash_bytes(fit->response, response_size(fit)) != fit->response_hash))
    return false;

  s->kind = fitted ? RWS_GLM_FITTED : RWS_GLM_RESIDUALS;
  s->eta = fit->eta;
  if (fit->counts)
    s->counts = fit->response;
  else
    s->response = fit->response;
  s->link = find_link(s, data, n);
  return s->link < RWS_LINKS;
}

/* How many elements of 'data' are not what is computed, and in 'size' the
   bytes of the record that corrects them. Gives up once they are more
   than 'limit'. */
static size_t corrections(const glm_source* s, const double* data, size_t n, size_t limit, size_t* size)
{
  uint8_t bytes[RWS_VARINT_MAX];
  double computed[CHUNK];
  size_t wrong = 0, at = 0;
  *size = 4 * RWS_VARINT_MAX + 3 + sizeof(uint64_t);
  for (size_t from = 0; from < n && wrong <= limit; from += CHUNK) {
    size_t count = n - from < CHUNK ? n - from : CHUNK;
    compute(s, from, count, computed);
    for (size_t i = 0; i < count; i++) {
      if (!same_double(computed[i], data[from + i])) {
        *size += (size_t) (rws_encode_varint(bytes, from + i - at) - bytes) + 8;
        at = from + i;
        wrong++;
      }
    }
  }
  return wrong;
}

size_t rws_plan_glm(rws_writer* w, const double* data, size_t n)
{
  glm_source source;
  if (w->glm == NULL || !find_source(w, data, n, &source))
    return SIZE_MAX;

  size_t limit = n / CORRECTION_SHARE;
  size_t size;
  size_t wrong = corrections(&source, data, n, limit, &size);
  if (wrong > limit)
    return SIZE_MAX;

  /* A vector that is all one value takes less as it is than its
     corrections would. */
  if (wrong > 0 && rws_payload_cost(w, (const uint8_t*) data, n * sizeof(double), 8, size) <= size)
    return SIZE_MAX;

  w->glm->planned = source.kind;
  w->glm->planned_link = source.link;
  w->glm->planned_wrong = wrong;
  return size;
}

void rws_write_glm(rws_writer* w, const double* data, size_t n)
{
  /* As the trial found it, from the same bytes and with the same
     arithmetic: no R code runs before the literal ends. */
  rws_glm* fit = w->glm;
  glm_source source;
  if (fit == NULL || !find_source(w, data, n, &source) || source.kind != fit->planned ||
      (source.kind >= RWS_GLM_FITTED && source.link != fit->planned_link))
    rws_error("rws: internal error: a vector of a model changed while it was written");

  w->versions |= RWS_VERSION_GLM;
  rws_put_varint(w, RWS_GLM_MARKER);
  rws_put_varint(w, n);
  rws_put_u8(w, (uint8_t) source.kind);
  if (source.kind >= RWS_GLM_FITTED) {
    rws_put_u8(w, (uint8_t) source.link);
    rws_put_varint(w, fit->eta_at);
    if (source.kind == RWS_GLM_RESIDUALS)
      rws_put_varint(w, fit->response_at);
  }
  rws_category(w, RWS_STAT_numeric);

  rws_put_varint(w, fit->planned_wrong);
  double computed[CHUNK];
  size_t wrong = 0, at = 0;
  for (size_t from = 0; from < n; from += CHUNK) {
    size_t count = n - from < CHUNK ? n - from : CHUNK;
    compute(&source, from, count, computed);
    for (size_t i = 0; i < count; i++) {
      if (!same_double(computed[i], data[from + i])) {
        rws_put_varint(w, from + i - at);
        rws_put_bytes(w, data + from + i, 8);
        at = from + i;
        wrong++;
      }
    }
  }
  if (wrong != fit->planned_wrong)
    rws_error("rws: internal error: a vector of a model changed while it was written");
  if (w->stats != NULL) {
    static const unsigned records[RWS_GLM_KINDS] = {
      [RWS_GLM_PRODUCT] = RWS_STAT_glm_product,
      [RWS_GLM_WEIGHTS] = RWS_STAT_glm_weights,
      [RWS_GLM_FITTED] = RWS_STAT_glm_fitted,
      [RWS_GLM_RESIDUALS] = RWS_STAT_glm_residuals
    };
    w->stats->values[records[source.kind]]++;
    w->stats->values[RWS_STAT_glm_corrections] += (double) wrong;
  }

  /* as a reader gives up what it kept: see rws_read_glm() */
  if (source.kind == RWS_GLM_PRODUCT) {
    free(w->kept_qr.product);
    w->kept_qr.product = NULL;
  } else if (source.kind == RWS_GLM_WEIGHTS) {
    free(w->kept_qr.scales);
    w->kept_qr.scales = NULL;
  }

  uint64_t hash = rws_hash_bytes(data, n * sizeof(double));
  rws_put_bytes(w, &hash, sizeof(hash));
}
