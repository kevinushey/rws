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
 * each names what it is computed from by its place in the list, as the
 * effects of a fit do (rws_fit_place). plan_glm() in rws-write.c finds
 * the elements, and says when a reader has them as they are here.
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

RWS_CONSTANT(RWS_GLM_PRODUCT)
RWS_CONSTANT(RWS_GLM_WEIGHTS)

/* What a vector is computed from. */
typedef struct glm_source {
  unsigned kind, link;
  size_t columns;         /* RWS_GLM_WEIGHTS: how many leading elements have no scale */
  RWS_GHOST(size_t kept_rows;)
  const double* kept RWS_HAS(kept_rows); /* the product, or the scales */
  const double* eta RWS_HAS(rows);
  const double* response RWS_HAS(rows); /* or 'counts': R subtracts from an integer as from the double that it is */
  const int* counts RWS_HAS(rows);
  RWS_GHOST(
    size_t rows RWS_WHERE(kind != RWS_VALUE(RWS_GLM_PRODUCT) || rows <= kept_rows)
      RWS_WHERE(kind != RWS_VALUE(RWS_GLM_WEIGHTS) || rows <= kept_rows + columns);
  )
} glm_source;

/* Elements 'from' to 'from' + 'count' - 1 of the vector, into 'out'. */
RWS_TAKES(out, count)
RWS_REQUIRES(count <= s->rows && from <= s->rows - count)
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
  /* the inverse of a large linear predictor is below DBL_MIN, where a
     processor that was told to can give zero */
  volatile double tiny = DBL_MIN;
  if (!rws_exact_division() || !(tiny * 0.5 > 0))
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
RWS_TAKES(data, n) RWS_REQUIRES(n <= s->rows)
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
  if (!rws_has_feature(r->block_versions, RWS_VERSION_GLM))
    rws_corrupt("invalid glm vector");

  /* an empty vector reads no record */
  uint64_t n = rws_get_varint(r);
  if (n == 0)
    rws_corrupt("invalid glm vector");
  return n;
}

/* An element that a place led to, as a vector of 'n' doubles or, if
   'integers' allows, of integers. A writer computes from vectors that are
   read as such, and asking another object for its data can run code. */
static const void* vector_of(SEXP x, size_t n, bool* integers)
{
  int type = TYPEOF(x);
  bool known = type == REALSXP || (type == INTSXP && integers != NULL);
  if (!known || ALTREP(x) || (uint64_t) XLENGTH(x) != n)
    rws_corrupt("invalid glm vector");
  if (integers != NULL)
    *integers = type == INTSXP;
  return DATAPTR_RO(x);
}

void rws_read_glm(rws_reader* r, double* data, size_t n)
{
  /* Each is an element of a list, as a writer has them. The two that are
     computed from other elements find that out by looking for those. */
  bool listed = r->filling != NULL && TYPEOF(r->filling->list) == VECSXP;

  rws_kept_qr* kept = &r->kept_qr;
  glm_source source = { 0 };
  source.kind = rws_get_u8(r);
  switch (source.kind) {
  case RWS_GLM_PRODUCT:
    if (!listed || kept->product == NULL || kept->rows != n)
      rws_corrupt("invalid glm vector");
    RWS_GHOST(source.kept_rows = n;)
    source.kept = kept->product;
    RWS_GHOST(source.rows = n;)
    break;
  case RWS_GLM_WEIGHTS:
    if (!listed || kept->scales == NULL || kept->rows != n)
      rws_corrupt("invalid glm vector");
    RWS_GHOST(source.kept_rows = n - kept->columns;)
    source.kept = kept->scales;
    source.columns = kept->columns;
    RWS_GHOST(source.rows = n;)
    break;
  case RWS_GLM_FITTED:
  case RWS_GLM_RESIDUALS:
    source.link = rws_get_u8(r);
    if (source.link >= RWS_LINKS)
      rws_corrupt("invalid glm vector");
    RWS_GHOST(source.rows = n;)
    source.eta = vector_of(rws_fit_part(r), n, NULL);
    if (source.kind == RWS_GLM_RESIDUALS) {
      bool integers;
      const void* response = vector_of(rws_fit_part(r), n, &integers);
      if (integers) {
        RWS_TRUSTED_BOUND(RWS_ROOM(response) >= n * 4, "vector_of() checked the length and found an integer vector");
        source.counts = response;
      } else {
        RWS_TRUSTED_BOUND(RWS_ROOM(response) >= n * 8, "vector_of() checked the length and found a real vector");
        source.response = response;
      }
    }
    break;
  default:
    rws_corrupt("invalid glm vector");
  }

  /* Nothing runs between here and the last element. */
  RWS_NEED_EXACT(r, exact(&source));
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
  if (rws_hash_bytes(data, n * sizeof(double)) != expected)
    rws_not_restored(r, "a vector of a model");
}

/* ---- writer ---- */

/* The link function that gives the most of the leading elements, or
   RWS_LINKS if none gives most of them. */
RWS_TAKES(data, n) RWS_REQUIRES(n <= s->rows)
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

/* The fitted values of 'fit', or with 'residuals' its residuals, as
   functions of its parts, without a link. */
static glm_source from_parts(const rws_glm* fit, bool residuals)
{
  glm_source s = { 0 };
  s.kind = residuals ? RWS_GLM_RESIDUALS : RWS_GLM_FITTED;
  RWS_GHOST(s.rows = fit->rows;)
  s.eta = DATAPTR_RO(fit->parts[RWS_GLM_ETA]);
  if (residuals) {
    SEXP response = fit->parts[RWS_GLM_RESPONSE];
    if (TYPEOF(response) == INTSXP)
      s.counts = DATAPTR_RO(response);
    else
      s.response = DATAPTR_RO(response);
  }
  return s;
}

bool rws_glm_has_link(const rws_glm* fit, bool residuals, const double* data)
{
  glm_source s = from_parts(fit, residuals);
  return find_link(&s, data, fit->rows) < RWS_LINKS;
}

/* What computes 'data', the element that the list of 'fit' is writing,
   from what a reader has by then, or false. */
RWS_TAKES(data, n) RWS_ENSURES_IF_TRUE(s->rows == n)
static bool find_source(rws_writer* w, const rws_glm* fit, const double* data, size_t n, glm_source* s)
{
  if (n != fit->rows)
    return false;

  const rws_kept_qr* kept = &w->kept_qr;
  bool from_qr = fit->qr != NULL && kept->owner == fit->qr && kept->rows == n;
  memset(s, 0, sizeof(*s));
  s->kind = fit->kind;
  switch (fit->kind) {
  case RWS_GLM_PRODUCT:
    if (!from_qr || kept->product == NULL)
      return false;
    RWS_GHOST(s->kept_rows = n;)
    s->kept = kept->product;
    RWS_GHOST(s->rows = n;)
    return exact(s);
  case RWS_GLM_WEIGHTS:
    if (!from_qr || kept->scales == NULL)
      return false;
    RWS_GHOST(s->kept_rows = n - kept->columns;)
    s->kept = kept->scales;
    s->columns = kept->columns;
    RWS_GHOST(s->rows = n;)
    return exact(s);
  default:
    *s = from_parts(fit, fit->kind == RWS_GLM_RESIDUALS);
    s->link = find_link(s, data, n);
    return s->link < RWS_LINKS;
  }
}

/* How many elements of 'data' are not what is computed, and in 'size' the
   bytes of the record that corrects them. Gives up once they are more
   than 'limit'. */
RWS_TAKES(data, n) RWS_REQUIRES(n <= s->rows)
static size_t corrections(const glm_source* s, const double* data, size_t n, size_t limit, size_t* size)
{
  uint8_t bytes[RWS_VARINT_MAX];
  double computed[CHUNK];
  size_t wrong = 0, at = 0;
  /* the marker, the length and the count, the kind and the link, two
     places and the hash */
  *size = 3 * RWS_VARINT_MAX + 2 + 2 * (1 + RWS_VARINT_MAX) + sizeof(uint64_t);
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

size_t rws_plan_glm(rws_writer* w, rws_glm* fit, const double* data, size_t n)
{
  glm_source source;
  if (!find_source(w, fit, data, n, &source))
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

  fit->planned = source.kind;
  fit->planned_link = source.link;
  fit->planned_wrong = wrong;
  return size;
}

void rws_write_glm(rws_writer* w, rws_glm* fit, const double* data, size_t n)
{
  /* As the trial found it, from the same bytes and with the same
     arithmetic: no R code runs before the literal ends. */
  glm_source source;
  if (!find_source(w, fit, data, n, &source) || source.kind != fit->planned ||
      (source.kind >= RWS_GLM_FITTED && source.link != fit->planned_link))
    rws_error("rws: internal error: a vector of a model changed while it was written");

  rws_add_feature(&w->versions, RWS_VERSION_GLM);
  rws_put_varint(w, RWS_GLM_MARKER);
  rws_put_varint(w, n);
  rws_put_u8(w, (uint8_t) source.kind);
  if (source.kind >= RWS_GLM_FITTED) {
    rws_put_u8(w, (uint8_t) source.link);
    rws_put_fit_place(w, &fit->places[RWS_GLM_ETA]);
    if (source.kind == RWS_GLM_RESIDUALS)
      rws_put_fit_place(w, &fit->places[RWS_GLM_RESPONSE]);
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
  rws_writer_progress(w, n * sizeof(double));
}
