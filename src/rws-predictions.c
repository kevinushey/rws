#include <math.h>

#include "rws-internal.h"

/*
 * An additive linear prediction is a matrix product with one column
 * of coefficients. Its design matrix need never have been saved: build
 * a few rows at a time from numeric keys and the character history.
 * Names are hints for the writer alone. A reader needs neither a fit
 * nor the code that made one, and never calls a prediction method.
 *
 * Each term has a kind byte. Besides the intercept it has a slot byte
 * in a history: numbers, mapped numbers or strings. An indicator has
 * one more varint, the positive integer it tests for or the zero-based
 * row of a string it compares against. A selected string column takes
 * its rows through the last row map, as RWS_VERSION_STRING_ROWS does.
 * A contrast has a varint number of levels and one double per level,
 * indexed by the positive integers from one (zero for other codes).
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
  SELECTED_STRING,
  CONTRAST,
  MAPPED_CONTRAST
};

#define MAX_COLUMNS 256
#define MAX_TERMS 64
#define MAX_LEVELS 16
#define BAND 256

typedef struct term {
  unsigned kind;
  unsigned slot;
  unsigned value;
  const rws_source* key;
  double contrast[MAX_LEVELS];
} term;

typedef struct linear {
  term terms[MAX_TERMS];
  double beta[MAX_TERMS];
  unsigned count RWS_AT_MOST(MAX_TERMS);
  bool fused;
} linear;

RWS_TAKES(out, count) RWS_TAKES(work, RWS_PRODUCT_WORK + count * p->count)
RWS_REQUIRES(count <= BAND && first + count <= R_XLEN_T_MAX)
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
      RWS_GHOST(size_t rows = t->key->rows;)
      RWS_TRUSTED_BOUND(
        t->value < t->key->rows && t->key->rows <= RWS_STRING_KEY_ROWS &&
          t->key->bytes == t->key->rows * sizeof(SEXP),
        "read_term() and the writer name a row of a whole string key"
      );
      RWS_TRUSTED_BOUND(
        t->kind == STRING ? first + count <= t->key->rows :
          first + count <= h->map.index_room && h->map.source_rows == t->key->rows,
        "the key or the map has the length of the prediction, and a selected key matches the map"
      );
      const SEXP* strings = (const SEXP*) t->key->data;
      for (size_t i = 0; i < count; i++) {
        RWS_TRUSTED_BOUND(
          t->kind == STRING || first + count <= h->map.index_room,
          "a prediction cannot change the row map"
        );
        size_t row = t->kind == STRING ? first + i : h->map.index[first + i];
        RWS_TRUSTED_BOUND(row < rows, "read_map() checked every selected row against the source length");
        x[i] = strings[row] == strings[t->value];
      }
    } else if (t->key->width == 4) {
      RWS_TRUSTED_BOUND(
        first + count <= t->key->bytes / 4,
        "read_term() and the writer require a whole integer key as long as the prediction"
      );
      const int32_t* values = (const int32_t*) t->key->data + first;
      if (t->kind >= CONTRAST) {
        RWS_TRUSTED_BOUND(t->value <= MAX_LEVELS, "read_term() and factor_term() give a contrast no more levels");
        for (size_t i = 0; i < count; i++) {
          unsigned code = (unsigned) values[i];
          x[i] = code && code <= t->value ? t->contrast[code - 1] : 0;
        }
      } else {
        for (size_t i = 0; i < count; i++)
          x[i] = t->kind >= LEVEL ? values[i] == (int32_t) t->value : values[i];
      }
    } else {
      RWS_TRUSTED_BOUND(
        first + count <= t->key->bytes / 8,
        "read_term() and the writer require a whole double key as long as the prediction"
      );
      memcpy(x, (const double*) t->key->data + first, count * sizeof(double));
    }
  }

  rws_product m = {
    .width = 8, .rows = count, .terms = p->count,
    .columns = 1, .factor = p->beta, .fused = p->fused
  };
  m.source = matrix;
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
  if (!h || t->kind > MAPPED_CONTRAST)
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

  bool mapped = t->kind == MAPPED_NUMBER || t->kind == MAPPED_LEVEL || t->kind == MAPPED_CONTRAST;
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
    if (t->kind >= CONTRAST) {
      if (level < 2 || level > MAX_LEVELS)
        rws_corrupt("invalid prediction contrast");
      rws_get_bytes(r, t->contrast, t->value * sizeof(double));
    }
  }
}

RWS_REQUIRES(n <= R_XLEN_T_MAX)
void rws_read_prediction(rws_reader* r, double* data, size_t n)
{
  SEXP plan = PROTECT(Rf_allocVector(RAWSXP, sizeof(linear)));
  linear* p = (linear*) RAW(plan);
  unsigned fused = rws_get_u8(r);
  unsigned terms = rws_get_u8(r);
  if (fused > 1 || !terms || terms > MAX_TERMS)
    rws_corrupt("invalid linear prediction header");
  p->count = terms;
  p->fused = fused != 0;
  bool source = false;
  for (unsigned j = 0; j < p->count; j++) {
    RWS_TRUSTED("the derived keys stay as long as the histories");
    read_term(r, p->terms + j, n);
    source = source || p->terms[j].kind != INTERCEPT;
  }
  if (!source)
    rws_corrupt("missing prediction source");
  rws_get_bytes(r, p->beta, p->count * sizeof(double));

  RWS_GHOST(unsigned columns = p->count;)
  SEXP space = PROTECT(Rf_allocVector(REALSXP, RWS_PRODUCT_WORK + BAND * p->count));
  for (size_t first = 0; first < n; first += BAND) {
    size_t count = n - first < BAND ? n - first : BAND;
    RWS_TRUSTED_BOUND(p->count == columns, "no band changes the prediction plan");
    RWS_NEED_EXACT(r, band(p, r->histories.derived, first, count, data + first, REAL(space)));
    r->unpolled += count * p->count;
    rws_reader_poll(r);
  }
  UNPROTECT(2);

  uint64_t expected;
  rws_get_bytes(r, &expected, sizeof(expected));
  if (rws_hash_bytes(data, n * sizeof(double)) != expected)
    rws_not_restored(r, "a linear prediction");
}

/* ---- writer ---- */

RWS_PLAIN static SEXP strings_attribute(SEXP name, SEXP value, void* data)
{
  bool matches = data ? name == data : TYPEOF(name) == SYMSXP && !strcmp(CHAR(PRINTNAME(name)), "levels");
  return matches && TYPEOF(value) == STRSXP && !ALTREP(value) ? value : NULL;
}

/* Whether the writer has these coefficients under the same names. R keeps
   one copy of a string, so equal names are the same pointers. */
static bool noted(rws_writer* w, const double* data, SEXP labels, R_xlen_t n)
{
  for (unsigned i = 0; i < w->n_coefficients; i++) {
    SEXP beta = w->coefficients[i];
    RWS_TRUSTED("its names are of a vector that rws_note_coefficients() made");
    if (XLENGTH(beta) == n && !memcmp(REAL(beta), data, (size_t) n * sizeof(double)) &&
        !memcmp(STRING_PTR_RO(Rf_getAttrib(beta, R_NamesSymbol)), STRING_PTR_RO(labels), (size_t) n * sizeof(SEXP)))
      return true;
  }
  return false;
}

/* Copy the coefficients of a fit before anything is written, as a
   workspace puts long tables ahead of their fits. They are only a hint:
   a prediction carries the coefficients it uses, and the writer compares
   every byte before it replays one. So it does not matter whether the fit
   goes out later, or what a callback does to it in the meantime. Nothing
   here runs package code. */
void rws_note_coefficients(rws_writer* w, SEXP fit)
{
  if (TYPEOF(fit) != VECSXP || w->n_coefficients >= RWS_PREDICTION_FITS)
    return;

  /* A wrapped list has the names, and the list inside it the members.
     Asking any other ALTREP list for its length would run its method. */
  SEXP list = rws_plain_elements(w, fit);
  SEXP members = rws_map_attributes(fit, strings_attribute, R_NamesSymbol);
  RWS_TRUSTED_PLAIN(members, "strings_attribute() gives none that is ALTREP");
  if (!list || XLENGTH(list) > RWS_PRODUCT_LIST || !members || XLENGTH(members) != XLENGTH(list) ||
      rws_has_class_wrapper(w, fit, true))
    return;

  R_xlen_t at = 0;
  while (at < XLENGTH(list) && strcmp(CHAR(STRING_ELT(members, at)), "coefficients"))
    at++;
  if (at == XLENGTH(list))
    return;

  SEXP x = VECTOR_ELT(list, at);
  SEXP values = TYPEOF(x) == REALSXP ? rws_plain_data(x) : NULL;
  SEXP labels = rws_map_attributes(x, strings_attribute, R_NamesSymbol);
  RWS_TRUSTED_PLAIN(labels, "strings_attribute() gives none that is ALTREP");
  if (!values || !labels || rws_has_class_wrapper(w, x, true))
    return;

  R_xlen_t n = XLENGTH(values);
  const double* data = DATAPTR_RO(values);
  RWS_TRUSTED_BOUND(RWS_ROOM(data) >= (size_t) n * sizeof(double), "a vector of doubles has its length of them");
  if (!n || n > MAX_TERMS || XLENGTH(labels) != n || noted(w, data, labels, n))
    return;

  /* An intercept alone cannot make a prediction with a source. A
     partially aliased fit can still have usable terms. */
  bool usable = false;
  for (R_xlen_t j = 0; j < n && !usable; j++) {
    SEXP label = STRING_ELT(labels, j);
    usable = label != NA_STRING && LENGTH(label) && isfinite(data[j]) && strcmp(CHAR(label), "(Intercept)");
  }
  if (!usable)
    return;

  /* An allocation can run a finalizer, which could change the fit. */
  PROTECT(values);
  PROTECT(labels);
  SEXP beta = PROTECT(Rf_allocVector(REALSXP, n));
  SEXP names = PROTECT(Rf_allocVector(STRSXP, n));
  memcpy(REAL(beta), data, (size_t) n * sizeof(double));
  for (R_xlen_t j = 0; j < n; j++)
    SET_STRING_ELT(names, j, STRING_ELT(labels, j));
  RWS_TRUSTED("both are new");
  Rf_setAttrib(beta, R_NamesSymbol, names);
  rws_writer_keep(w, beta);
  w->coefficients[w->n_coefficients++] = beta;
  UNPROTECT(4);

  w->histories.extended_keys = true;
  w->histories.string_rows = w->policy.try_string_rows;
}

/* A reference did not store a key of its own. Prefer its data in
   either history to a newer column with the same name. After a
   callback copies the data, take the newest name match across both
   histories: a permutation can have the same length as its source. */
static bool number_term(const rws_derived* h, term* t, SEXP name, SEXP x, size_t n)
{
  unsigned width = TYPEOF(x) == REALSXP ? 8 : 4;
  const void* data = DATAPTR_RO(x);
  unsigned kind = t->kind;
  t->key = NULL;
  for (unsigned mapped = 0; mapped < 2; mapped++) {
    unsigned kept = mapped ? h->mapped_kept : h->kept;
    const rws_source* keys = mapped ? h->mapped : h->keys;
    for (unsigned i = 0; i < kept; i++) {
      const rws_source* key = keys + i;
      if (key->rows != n || key->width != width || key->bytes != n * width)
        continue;
      bool shared = key->data == data;
      if (!shared && (key->name != (uintptr_t) name || (t->key && t->key->age >= key->age)))
        continue;
      t->key = key;
      t->kind = kind + mapped;
      t->slot = i;
      if (shared)
        return true;
    }
  }
  return t->key != NULL;
}

/* One budget for samples and text comparisons across all fits
   tried for one column. */
typedef struct search {
  rws_writer* w;
  size_t left;
  /* A frame position fixes both the name and the data for this trial.
     Zero if unchecked, -1 on a miss, otherwise the one-based slot. */
  int mapped[MAX_COLUMNS];
} search;

static bool spend(search* s, size_t n)
{
  if (n >= s->left) {
    s->left = 0;
    return false;
  }
  s->left -= n;
  return true;
}

static bool same_text(search* s, const char* a, const char* b, size_t n)
{
  if (!spend(s, n))
    return false;
  if (n >= RWS_FILTER_MIN_SIZE)
    rws_writer_poll(s->w);
  return !memcmp(a, b, n);
}

/* The suffix of a treatment coefficient names its level. Look only
   near the start: a missed level merely loses the trial. */
static bool string_term(
  search* s,
  term* t,
  R_xlen_t column,
  SEXP name,
  SEXP x,
  const char* suffix,
  size_t length,
  size_t n
) {
  const rws_derived* h = s->w->histories.derived;
  /* As for number_term(), prefer a shared column. Find it before
     spending any of the comparison budget on other columns. */
  const void* data = STRING_PTR_RO(x);
  const rws_source* source = NULL;
  for (unsigned i = 0; i < h->strings_kept; i++) {
    if (h->strings[i].data == data && h->strings[i].rows == n) {
      source = h->strings + i;
      break;
    }
  }

  /* A mapped column has no key of its own. Verify its source before
     trying a name match, even when the map changes the row count. */
  bool mapped = false;
  if (!source && h->map.mode == RWS_MAP_REUSE && h->map.rows == n) {
    int* cached = &s->mapped[column];
    if (*cached == 0) {
      unsigned slot;
      *cached = rws_find_string_rows(s->w, (uintptr_t) name, data, n, &slot) ? (int) slot + 1 : -1;
      rws_writer_poll(s->w);
    }
    if (*cached > 0) {
      source = &h->strings[*cached - 1];
      mapped = true;
    }
  }

  for (unsigned i = 0; i < h->strings_kept && s->left; i++) {
    const rws_source* key = h->strings + i;
    if (!key->data || (source ? key != source : key->name != (uintptr_t) name))
      continue;
    bool selected = mapped || key->rows != n;
    if (selected && (h->map.rows != n || h->map.source_rows != key->rows || h->map.mode != RWS_MAP_REUSE))
      continue;
    const SEXP* strings = (const SEXP*) key->data;
    rws_table* seen = &s->w->dictionary;
    rws_writer_poll(s->w);
    /* As in sample_digits(), avoid clearing a large earlier column's
       whole dictionary for every sample. */
    if (seen->capacity > (size_t) 1 << (RWS_DICTIONARY_BITS + 2))
      rws_table_free(seen);
    rws_table_reset(seen, 11); /* twice RWS_KEY_MIN_ROWS */
    /* Charge the reset and the whole sample even if every string
       has the wrong length and no text needs comparing. */
    if (!spend(s, (seen->capacity + RWS_KEY_MIN_ROWS) * sizeof(SEXP)))
      return false;
    for (unsigned k = 0; k < RWS_KEY_MIN_ROWS && s->left; k++) {
      unsigned row = selected ? h->map.index[k] : k;
      SEXP string = strings[row];
      if (string == NA_STRING || (size_t) LENGTH(string) != length)
        continue;
      bool inserted;
      rws_table_insert(seen, string, &inserted);
      if (inserted && same_text(s, CHAR(string), suffix, length)) {
        t->kind = selected ? SELECTED_STRING : STRING;
        t->slot = i;
        t->value = row;
        t->key = key;
        return true;
      }
    }
  }
  return false;
}

/* R names the first three polynomial contrasts .L, .Q and .C, and
   the rest by degree. Only the writer computes them: the last bits
   depend on its BLAS. Keep the last set for the following terms. */
typedef struct polynomials {
  unsigned levels;
  double values[MAX_LEVELS * MAX_LEVELS];
  double space[2 * MAX_LEVELS * (MAX_LEVELS + 2)];
} polynomials;

static unsigned degree(const char* suffix)
{
  if (!strcmp(suffix, ".L"))
    return 1;
  if (!strcmp(suffix, ".Q"))
    return 2;
  if (!strcmp(suffix, ".C"))
    return 3;
  RWS_TRUSTED_BOUND(RWS_ROOM(suffix) >= 1, "a string ends with a null byte");
  if (suffix[0] != '^')
    return 0;
  RWS_TRUSTED_BOUND(RWS_ROOM(suffix) >= 2, "the null byte comes after one that is not");
  unsigned d = 0;
  for (const char* c = suffix + 1; *c; c++) {
    RWS_TRUSTED_BOUND(RWS_ROOM(c) >= 2, "the null byte comes after one that is not");
    if (*c < '0' || *c > '9' || d >= MAX_LEVELS)
      return 0;
    d = 10 * d + (unsigned) (*c - '0');
  }
  return d;
}

static bool factor_term(search* s, term* t, SEXP levels, const char* suffix, size_t length, polynomials* poly)
{
  if (!levels || XLENGTH(levels) > MAX_TERMS + 1)
    return false;
  unsigned n = (unsigned) XLENGTH(levels);
  for (unsigned k = 0; k < n; k++) {
    SEXP level = STRING_ELT(levels, k);
    if ((size_t) LENGTH(level) == length && same_text(s, CHAR(level), suffix, length)) {
      t->kind = LEVEL;
      t->value = k + 1;
      return true;
    }
  }

  /* Up to 16 levels, so the longest degree is "^15". */
  unsigned d = length <= 3 ? degree(suffix) : 0;
  if (!d || d >= n || n > MAX_LEVELS)
    return false;
  if (poly->levels != n) {
    rws_polynomial_contrasts(n, poly->values, poly->space);
    poly->levels = n;
  }
  t->kind = CONTRAST;
  t->value = n;
  memcpy(t->contrast, poly->values + d * n, n * sizeof(double));
  return true;
}

static bool find_term(
  search* s,
  term* t,
  SEXP label,
  SEXP frame,
  SEXP names,
  size_t n,
  polynomials* poly
) {
  t->kind = INTERCEPT;
  if (!strcmp(CHAR(label), "(Intercept)"))
    return true;

  size_t total = (size_t) LENGTH(label);
  for (R_xlen_t i = 0; i < XLENGTH(names) && s->left; i++) {
    RWS_BOUND(i < MAX_COLUMNS);
    SEXP name = STRING_ELT(names, i);
    size_t length = (size_t) LENGTH(name);
    if (!length || length > total || !same_text(s, CHAR(label), CHAR(name), length))
      continue;
    SEXP column = VECTOR_ELT(frame, i);
    SEXP x = rws_plain_data(column);
    if (!x || (TYPEOF(x) != STRSXP && TYPEOF(x) != INTSXP && TYPEOF(x) != REALSXP) || (size_t) XLENGTH(x) != n)
      continue;
    const char* suffix = CHAR(label) + length;
    size_t rest = total - length;
    if (TYPEOF(x) == STRSXP) {
      if (string_term(s, t, i, name, x, suffix, rest, n))
        return true;
      continue;
    }
    t->kind = NUMBER;
    if (rest) {
      if (TYPEOF(x) != INTSXP)
        continue;
      SEXP levels = rws_map_attributes(column, strings_attribute, NULL);
      if (!factor_term(s, t, levels, suffix, rest, poly))
        continue;
    }
    if (number_term(s->w->histories.derived, t, name, x, n))
      return true;
  }
  return false;
}

/* A translation can merge two strings that the writer told apart.
   After a complete match, use the string writer's temporary dictionary
   to scan each spelling and encoding once per column. Give up on a
   large dictionary or more than one interrupt interval of text. */
static bool portable(rws_writer* w, const linear* p, size_t n)
{
  const rws_derived* h = w->histories.derived;
  /* A full-length sample may omit rows. If a later term uses the
     same source directly, check all its rows on the first visit. */
  bool direct[RWS_STRING_KEYS] = { false };
  for (unsigned j = 0; j < p->count; j++) {
    const term* t = p->terms + j;
    RWS_TRUSTED_BOUND(
      t->kind != STRING || t->slot < RWS_STRING_KEYS,
      "string_term() took the slot from the strings of the history"
    );
    if (t->kind == STRING)
      direct[t->slot] = true;
  }

  bool checked[RWS_STRING_KEYS] = { false };
  size_t budget = RWS_INTERRUPT_BYTES;
  for (unsigned j = 0; j < p->count; j++) {
    const term* t = p->terms + j;
    RWS_TRUSTED_BOUND(
      (t->kind != STRING && t->kind != SELECTED_STRING) || t->slot < RWS_STRING_KEYS,
      "string_term() took the slot from the strings of the history"
    );
    if ((t->kind != STRING && t->kind != SELECTED_STRING) || checked[t->slot])
      continue;
    checked[t->slot] = true;
    const SEXP* strings = (const SEXP*) t->key->data;
    rws_table* seen = &w->dictionary;
    rws_table_reset(seen, RWS_DICTIONARY_BITS + 1);
    for (size_t i = 0; i < n; i++) {
      size_t row = direct[t->slot] ? i : h->map.index[i];
      SEXP string = strings[row];
      bool inserted;
      rws_table_insert(seen, string, &inserted);
      if (!inserted)
        continue;
      RWS_TRUSTED_PLAIN(string, "the key has the strings of a vector");
      size_t length = (size_t) LENGTH(string);
      if (seen->count > RWS_DICTIONARY_MAX || length > budget || rws_string_may_change(string))
        return false;
      budget -= length;
      rws_writer_poll(w);
    }
  }
  return true;
}

RWS_TAKES(data, n) RWS_REQUIRES(n >= 16)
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
    rws_writer_poll(w);
  }
  return true;
}

bool rws_plan_prediction(rws_writer* w, const double* data, size_t n)
{
  const rws_derived* h = w->histories.derived;
  if (!h || !w->filling || n < RWS_KEY_MIN_ROWS || n > RWS_PREDICTION_MAX_ROWS)
    return false;
  SEXP frame = w->filling->list;
  if (TYPEOF(frame) != VECSXP || ALTREP(frame) || XLENGTH(frame) > MAX_COLUMNS)
    return false;
  SEXP names = w->filling->names;
  if (!names || XLENGTH(names) != XLENGTH(frame))
    return false;

  linear* p = rws_writer_plan(w, sizeof(linear));
  search s = { w, RWS_INTERRUPT_BYTES };
  size_t literal = SIZE_MAX;
  for (unsigned i = 0; i < w->n_coefficients; i++) {
    SEXP values = w->coefficients[i];
    RWS_TRUSTED("rws_note_coefficients() made both");
    SEXP labels = Rf_getAttrib(values, R_NamesSymbol);
    RWS_TRUSTED_PLAIN(labels, "as above");
    /* A level in the fit can have no rows in the new data. Leave
       unmatched terms out, and let the comparison decide. */
    p->count = 0;
    bool source = false;
    polynomials* poly = rws_writer_scratch(w, sizeof(polynomials));
    poly->levels = 0;
    const double* coefficients = DATAPTR_RO(values);
    RWS_TRUSTED_BOUND(
      RWS_ROOM(coefficients) >= (size_t) XLENGTH(values) * sizeof(double),
      "a vector of doubles has its length of them"
    );
    for (R_xlen_t j = 0; j < XLENGTH(values); j++) {
      SEXP label = STRING_ELT(labels, j);
      if (label == NA_STRING || !isfinite(coefficients[j]))
        continue;
      RWS_TRUSTED("the derived keys stay as long as the histories");
      if (find_term(&s, p->terms + p->count, label, frame, names, n, poly)) {
        source = source || p->terms[p->count].kind != INTERCEPT;
        p->beta[p->count++] = coefficients[j];
      }
      if (!s.left)
        return false;
    }
    if (!source)
      continue;

    /* Marker, length, header and hash, and at most seven bytes
       per term besides its double. */
    size_t cost = 32 + 15 * p->count;
    for (unsigned k = 0; k < p->count; k++) {
      if (p->terms[k].kind >= CONTRAST)
        cost += p->terms[k].value * sizeof(double);
    }
    /* A losing trial measured every ordinary block. Only a cheaper
       candidate could now win, whichever rounding matches. */
    if (cost >= literal)
      continue;

    for (unsigned fused = 0; fused <= 1; fused++) {
      p->fused = fused != 0;
      if (!matches(w, p, data, n))
        continue;
      /* Changing the rounding cannot change the string sources. */
      if (!portable(w, p, n))
        break;
      if (literal == SIZE_MAX)
        literal = rws_payload_cost(w, (const uint8_t*) data, n * sizeof(double), 8, cost);
      if (cost < literal)
        return true;
      break;
    }
  }
  return false;
}

void rws_write_prediction(rws_writer* w, const double* data, size_t n)
{
  const linear* p = rws_writer_plan(w, sizeof(linear));
  rws_prediction saved = rws_suspend_prediction(w);
  rws_add_feature(&w->versions, RWS_VERSION_PREDICTIONS);
  rws_put_varint(w, RWS_PREDICTION_MARKER);
  rws_put_varint(w, n);
  rws_put_u8(w, p->fused);
  rws_put_u8(w, (uint8_t) p->count);
  for (unsigned j = 0; j < p->count; j++) {
    const term* t = p->terms + j;
    if (t->kind == MAPPED_NUMBER || t->kind == MAPPED_LEVEL || t->kind == MAPPED_CONTRAST) {
      rws_add_feature(&w->versions, RWS_VERSION_MAPPED_KEYS);
      rws_add_feature(&w->versions, RWS_VERSION_DERIVED);
    }
    rws_put_u8(w, (uint8_t) t->kind);
    if (t->kind == STRING || t->kind == SELECTED_STRING)
      rws_add_feature(&w->versions, RWS_VERSION_STRING_ROWS);
    if (t->kind != INTERCEPT)
      rws_put_u8(w, (uint8_t) t->slot);
    if (t->kind >= LEVEL)
      rws_put_varint(w, t->value);
    if (t->kind >= CONTRAST) {
      rws_category(w, RWS_STAT_numeric);
      RWS_TRUSTED_BOUND(t->value <= MAX_LEVELS, "factor_term() gave the contrast of the plan no more levels");
      rws_put_bytes(w, t->contrast, t->value * sizeof(double));
      rws_category(w, RWS_STAT_metadata);
    }
  }
  rws_category(w, RWS_STAT_numeric);
  rws_put_bytes(w, p->beta, p->count * sizeof(double));
  uint64_t hash = rws_hash_bytes(data, n * sizeof(double));
  rws_put_bytes(w, &hash, sizeof(hash));
  rws_writer_progress(w, n * sizeof(double));
  w->prediction = saved;
}
