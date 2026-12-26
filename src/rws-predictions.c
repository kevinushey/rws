#include <math.h>

#include "rws-internal.h"

/*
 * An additive linear prediction is a matrix product with one column
 * of coefficients. Its design matrix need never have been saved: build
 * a few rows at a time from the same histories that supply row maps.
 * Names are hints for the writer alone. A reader needs neither a fit
 * nor the code that made one, and never calls a prediction method.
 *
 * Each term has a kind byte. Besides the intercept it has a slot byte
 * in a history: numbers, mapped numbers or strings. An indicator has
 * one more varint, the positive integer it tests for or the zero-based
 * row of a string it compares against. A selected string column takes
 * its rows through the last row map, as RWS_VERSION_STRING_ROWS does.
 * Coefficients follow in term order. As for a matrix product, the
 * result enters the literal histories but not that of missing masks.
 */
enum {
  INTERCEPT,
  NUMBER,
  MAPPED_NUMBER,
  LEVEL,
  MAPPED_LEVEL,
  STRING,
  SELECTED_STRING
};

#define MAX_TERMS 64
#define BAND 256

typedef struct term {
  unsigned kind;
  unsigned slot;
  unsigned value;
  const rws_source* key;
} term;

typedef struct linear {
  term terms[MAX_TERMS];
  double beta[MAX_TERMS];
  unsigned count;
  bool fused;
} linear;

static bool band(
  const linear* p,
  const rws_derived* h,
  size_t first,
  size_t count,
  double* out,
  double* work
) {
  double* matrix = work + RWS_PRODUCT_WORK;
  for (unsigned j = 0; j < p->count; j++) {
    const term* t = p->terms + j;
    double* x = matrix + j * count;
    if (t->kind == INTERCEPT) {
      for (size_t i = 0; i < count; i++)
        x[i] = 1;
    } else if (t->kind == STRING || t->kind == SELECTED_STRING) {
      const SEXP* strings = (const SEXP*) t->key->data;
      for (size_t i = 0; i < count; i++) {
        size_t row = t->kind == STRING ? first + i : h->map.index[first + i];
        x[i] = strings[row] == strings[t->value];
      }
    } else if (t->key->width == 4) {
      const int32_t* values = (const int32_t*) t->key->data + first;
      for (size_t i = 0; i < count; i++)
        x[i] = t->kind >= LEVEL ? values[i] == (int32_t) t->value : values[i];
    } else {
      memcpy(x, (const double*) t->key->data + first, count * sizeof(double));
    }
  }

  rws_product m = {
    .source = matrix, .width = 8, .rows = count, .terms = p->count,
    .columns = 1, .factor = p->beta, .fused = p->fused
  };
  return rws_product_rows(&m, 0, count, out, count, work);
}

/* ---- reader ---- */

static void read_term(rws_reader* r, term* t, size_t n)
{
  const rws_derived* h = r->histories.derived;
  t->kind = rws_get_u8(r);
  if (t->kind == INTERCEPT)
    return;

  t->slot = rws_get_u8(r);
  if (!h || t->kind > SELECTED_STRING)
    rws_corrupt("invalid prediction term");

  if (t->kind == STRING || t->kind == SELECTED_STRING) {
    if (t->slot >= h->strings_kept)
      rws_corrupt("invalid prediction string source");
    t->key = h->strings + t->slot;
    if (t->kind == STRING ? t->key->rows != n : (h->map.rows != n || h->map.source_rows != t->key->rows))
      rws_corrupt("invalid prediction string length");
    uint64_t row = rws_get_varint(r);
    if (row >= t->key->rows)
      rws_corrupt("invalid prediction string row");
    t->value = (unsigned) row;
    return;
  }

  bool mapped = t->kind == MAPPED_NUMBER || t->kind == MAPPED_LEVEL;
  if (t->slot >= (mapped ? h->mapped_kept : h->kept))
    rws_corrupt("invalid prediction source");
  t->key = (mapped ? h->mapped : h->keys) + t->slot;
  if (t->key->rows != n || t->key->bytes != n * t->key->width)
    rws_corrupt("invalid prediction source length");
  if (t->kind >= LEVEL) {
    uint64_t level = rws_get_varint(r);
    if (!level || level > INT32_MAX || t->key->width != 4)
      rws_corrupt("invalid prediction level");
    t->value = (unsigned) level;
  }
}

void rws_read_prediction(rws_reader* r, double* data, size_t n)
{
  linear p;
  unsigned fused = rws_get_u8(r);
  p.count = rws_get_u8(r);
  if (fused > 1 || !p.count || p.count > MAX_TERMS)
    rws_corrupt("invalid linear prediction header");
  p.fused = fused != 0;
  bool source = false;
  for (unsigned j = 0; j < p.count; j++) {
    read_term(r, p.terms + j, n);
    source = source || p.terms[j].kind != INTERCEPT;
  }
  if (!source)
    rws_corrupt("missing prediction source");
  rws_get_bytes(r, p.beta, p.count * sizeof(double));

  SEXP space = PROTECT(Rf_allocVector(REALSXP, RWS_PRODUCT_WORK + BAND * p.count));
  for (size_t first = 0; first < n; first += BAND) {
    size_t count = n - first < BAND ? n - first : BAND;
    RWS_NEED_EXACT(r, band(&p, r->histories.derived, first, count, data + first, REAL(space)));
    r->unpolled += count * p.count;
    rws_reader_poll(r);
  }
  UNPROTECT(1);

  uint64_t expected;
  rws_get_bytes(r, &expected, sizeof(expected));
  if (rws_hash_bytes(data, n * sizeof(double)) != expected)
    rws_not_restored(r, "a linear prediction");
}

/* ---- writer ---- */

static SEXP strings_attribute(SEXP name, SEXP value, void* data)
{
  bool matches = data ? name == data : TYPEOF(name) == SYMSXP && !strcmp(CHAR(PRINTNAME(name)), "levels");
  return matches && TYPEOF(value) == STRSXP && !ALTREP(value) ? value : NULL;
}

/* One already written number column. A reference did not store a key
   of its own, so look for its data as well as its name. */
static bool number_term(const rws_derived* h, term* t, SEXP name, SEXP x, size_t n)
{
  unsigned width = TYPEOF(x) == REALSXP ? 8 : 4;
  for (unsigned mapped = 0; mapped < 2; mapped++) {
    unsigned kept = mapped ? h->mapped_kept : h->kept;
    const rws_source* keys = mapped ? h->mapped : h->keys;
    for (unsigned i = 0; i < kept; i++) {
      const rws_source* key = keys + i;
      if (key->rows == n && key->width == width && key->bytes == n * width &&
          (key->name == (uintptr_t) name || key->data == DATAPTR_RO(x))) {
        t->key = key;
        t->kind = (t->value ? LEVEL : NUMBER) + mapped;
        t->slot = i;
        return true;
      }
    }
  }
  return false;
}

/* The suffix of a treatment coefficient names its level. Look only
   near the start: a missed level merely loses the trial. */
static bool string_term(const rws_derived* h, term* t, SEXP name, const char* suffix, size_t n)
{
  for (unsigned i = 0; i < h->strings_kept; i++) {
    const rws_source* key = h->strings + i;
    if (key->name != (uintptr_t) name || !key->data)
      continue;
    bool selected = key->rows != n;
    if (selected && (h->map.rows != n || h->map.source_rows != key->rows || h->map.mode != RWS_MAP_REUSE))
      continue;
    const SEXP* strings = (const SEXP*) key->data;
    for (unsigned k = 0; k < RWS_KEY_MIN_ROWS; k++) {
      unsigned row = selected ? h->map.index[k] : k;
      if (strings[row] != NA_STRING && !strcmp(CHAR(strings[row]), suffix)) {
        *t = (term) { selected ? SELECTED_STRING : STRING, i, row, key };
        return true;
      }
    }
  }
  return false;
}

static bool find_term(const rws_derived* h, term* t, const char* label, SEXP frame, SEXP names, size_t n)
{
  *t = (term) { 0 };
  if (!strcmp(label, "(Intercept)"))
    return true;

  for (R_xlen_t i = 0; i < XLENGTH(names); i++) {
    SEXP name = STRING_ELT(names, i);
    size_t length = (size_t) LENGTH(name);
    if (!length || strncmp(label, CHAR(name), length))
      continue;
    SEXP column = VECTOR_ELT(frame, i);
    SEXP x = rws_plain_data(column);
    if (!x || (TYPEOF(x) != STRSXP && TYPEOF(x) != INTSXP && TYPEOF(x) != REALSXP) || (size_t) XLENGTH(x) != n)
      continue;
    const char* suffix = label + length;
    if (TYPEOF(x) == STRSXP) {
      if (string_term(h, t, name, suffix, n))
        return true;
      continue;
    }
    if (*suffix) {
      SEXP levels = rws_map_attributes(column, strings_attribute, NULL);
      if (TYPEOF(x) != INTSXP || !levels || XLENGTH(levels) > MAX_TERMS + 1)
        continue;
      for (R_xlen_t k = 0; k < XLENGTH(levels); k++) {
        if (!strcmp(CHAR(STRING_ELT(levels, k)), suffix)) {
          t->value = (unsigned) k + 1;
          break;
        }
      }
      if (!t->value)
        continue;
    }
    if (number_term(h, t, name, x, n))
      return true;
    t->value = 0;
  }
  return false;
}

/* A translation can merge two strings that the writer told apart.
   Check each string column once, only after a complete match. */
static bool portable(const linear* p, const rws_derived* h, size_t n)
{
  bool checked[RWS_STRING_KEYS] = { false };
  for (unsigned j = 0; j < p->count; j++) {
    const term* t = p->terms + j;
    if ((t->kind != STRING && t->kind != SELECTED_STRING) || checked[t->slot])
      continue;
    checked[t->slot] = true;
    const SEXP* strings = (const SEXP*) t->key->data;
    for (size_t i = 0; i < n; i++) {
      size_t row = t->kind == STRING ? i : h->map.index[i];
      if (rws_string_may_change(strings[row]))
        return false;
    }
  }
  return true;
}

static bool matches(rws_writer* w, const linear* p, const double* data, size_t n)
{
  double* out = rws_writer_scratch(w, (RWS_PRODUCT_WORK + BAND * (1 + p->count)) * sizeof(double));
  for (size_t first = 0; first < n;) {
    size_t count = n - first < BAND ? n - first : BAND;
    if (!first)
      count = 16;
    if (!band(p, w->histories.derived, first, count, out, out + BAND) ||
        memcmp(out, data + first, count * sizeof(double)))
      return false;
    for (size_t i = 0; i < count; i++) {
      if (!isfinite(out[i]))
        return false;
    }
    first += count;
    w->unpolled += count * p->count;
    rws_writer_poll(w);
  }
  return true;
}

bool rws_plan_prediction(rws_writer* w, const double* data, size_t n)
{
  const rws_derived* h = w->histories.derived;
  if (!h || !w->filling || n < RWS_KEY_MIN_ROWS || n > RWS_ROW_MAX_ROWS)
    return false;
  SEXP frame = w->filling->list;
  if (TYPEOF(frame) != VECSXP || ALTREP(frame) || XLENGTH(frame) > 256)
    return false;
  SEXP names = rws_map_attributes(frame, strings_attribute, R_NamesSymbol);
  if (!names || XLENGTH(names) != XLENGTH(frame))
    return false;

  linear* p = rws_writer_plan(w, sizeof(linear));
  for (unsigned i = 0; i < w->n_coefficients; i++) {
    SEXP beta = w->coefficients[i];
    SEXP values = rws_plain_data(beta);
    SEXP labels = rws_map_attributes(beta, strings_attribute, R_NamesSymbol);
    if (!values || !labels || XLENGTH(values) != XLENGTH(labels) || !XLENGTH(values) || XLENGTH(values) > MAX_TERMS)
      continue;
    /* A level in the fit can have no rows in the new data. Leave
       unmatched terms out, and let the comparison decide. */
    p->count = 0;
    bool source = false;
    const double* coefficients = DATAPTR_RO(values);
    for (R_xlen_t j = 0; j < XLENGTH(values); j++) {
      const char* label = CHAR(STRING_ELT(labels, j));
      if (isfinite(coefficients[j]) && find_term(h, p->terms + p->count, label, frame, names, n)) {
        source = source || p->terms[p->count].kind != INTERCEPT;
        p->beta[p->count++] = coefficients[j];
      }
    }
    if (!source)
      continue;

    for (unsigned fused = 0; fused <= 1; fused++) {
      p->fused = fused != 0;
      if (!matches(w, p, data, n) || !portable(p, h, n))
        continue;
      /* Marker, length, header and hash, and at most seven bytes
         per term besides its double. */
      size_t cost = 32 + 15 * p->count;
      return rws_payload_cost(w, (const uint8_t*) data, n * sizeof(double), 8, cost) > cost;
    }
  }
  return false;
}

void rws_write_prediction(rws_writer* w, const double* data, size_t n)
{
  const linear* p = rws_writer_plan(w, sizeof(linear));
  rws_prediction saved = rws_suspend_prediction(w);
  w->versions |= RWS_VERSION_PREDICTIONS;
  rws_put_varint(w, RWS_PREDICTION_MARKER);
  rws_put_varint(w, n);
  rws_put_u8(w, p->fused);
  rws_put_u8(w, (uint8_t) p->count);
  for (unsigned j = 0; j < p->count; j++) {
    const term* t = p->terms + j;
    if (t->kind == MAPPED_NUMBER || t->kind == MAPPED_LEVEL)
      w->versions |= RWS_VERSION_MAPPED_KEYS | RWS_VERSION_DERIVED;
    if (t->kind == STRING || t->kind == SELECTED_STRING)
      w->versions |= RWS_VERSION_STRING_ROWS;
    rws_put_u8(w, (uint8_t) t->kind);
    if (t->kind != INTERCEPT)
      rws_put_u8(w, (uint8_t) t->slot);
    if (t->kind >= LEVEL)
      rws_put_varint(w, t->value);
  }
  rws_put_bytes(w, p->beta, p->count * sizeof(double));
  uint64_t hash = rws_hash_bytes(data, n * sizeof(double));
  rws_put_bytes(w, &hash, sizeof(hash));
  rws_writer_progress(w, n * sizeof(double));
  w->prediction = saved;
}
