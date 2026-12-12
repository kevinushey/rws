#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#include <R_ext/Utils.h>

#include "rws-internal.h"

static SEXP read_item(rws_reader* r);

/* ---- roots ---- */

/*
 * An object that has to stay alive while other items are read is kept in
 * a list of the reader's own, and not on R's protection stack. That stack
 * has a fixed size, which a few thousand objects nested inside one another
 * would use up; how deep a writer can go is bounded by the C stack, which
 * is far larger, and what was written has to be readable.
 *
 * PROTECT() is still the thing to use for an object that no read_item()
 * happens under, and costs less.
 */
static void keep(rws_reader* r, SEXP x)
{
  R_xlen_t capacity = XLENGTH(r->roots);
  if (r->n_roots == capacity) {
    PROTECT(x);
    SEXP roots = PROTECT(Rf_allocVector(VECSXP, capacity * 2));
    for (R_xlen_t i = 0; i < capacity; i++) {
      SET_VECTOR_ELT(roots, i, VECTOR_ELT(r->roots, i));

      /* see register_object() for why the old list lets go */
      SET_VECTOR_ELT(r->roots, i, R_NilValue);
    }

    SET_VECTOR_ELT(r->tables, 2, roots);
    r->roots = roots;
    UNPROTECT(2);
  }

  SET_VECTOR_ELT(r->roots, r->n_roots++, x);
}

/* Let go of the last 'n' objects kept. */
static void release(rws_reader* r, int n)
{
  for (int i = 0; i < n; i++)
    SET_VECTOR_ELT(r->roots, --r->n_roots, R_NilValue);
}

/* ---- ids ---- */

/* 'x' must be protected or kept: growing the table allocates. */
static void register_object(rws_reader* r, SEXP x)
{
  R_xlen_t capacity = XLENGTH(r->objects);
  if (r->n_objects == capacity) {
    SEXP objects = PROTECT(Rf_allocVector(VECSXP, capacity * 2));
    for (R_xlen_t i = 0; i < capacity; i++) {
      SET_VECTOR_ELT(objects, i, VECTOR_ELT(r->objects, i));

      /* R does not drop the old table's references when it collects the
         table, and an object that seems to be referenced twice would be
         copied the first time it is modified */
      SET_VECTOR_ELT(r->objects, i, R_NilValue);
    }

    SET_VECTOR_ELT(r->tables, 0, objects);
    r->objects = objects;
    UNPROTECT(1);
  }

  SET_VECTOR_ELT(r->objects, r->n_objects++, x);
}

static SEXP read_ref(rws_reader* r)
{
  uint64_t id = rws_get_varint(r);
  if (id >= (uint64_t) r->n_objects)
    rws_corrupt("reference to an unknown object");

  SEXP x = VECTOR_ELT(r->objects, (R_xlen_t) id);
  rws_mark_shared(x);

  return x;
}

/* Whether a child already defined the object being read; see write_postorder_marker(). */
static bool read_postorder_marker(rws_reader* r, uint8_t tag, SEXP* defined)
{
  if ((tag & RWS_FLAG_SHARED) == 0)
    return false;

  uint8_t marker = rws_get_u8(r);
  if (marker == RWS_MARKER_NEW)
    return false;
  if (marker != RWS_MARKER_DEFINED)
    rws_corrupt("invalid marker");

  *defined = read_ref(r);
  return true;
}

/* ---- strings ---- */

static bool is_ascii(const char* data, size_t n)
{
  size_t i = 0;

  for (; i + 8 <= n; i += 8) {
    uint64_t word;
    memcpy(&word, data + i, 8);
    if (word & UINT64_C(0x8080808080808080))
      return false;
  }

  for (; i < n; i++) {
    if ((unsigned char) data[i] & 0x80)
      return false;
  }

  return true;
}

static void* open_converter(rws_reader* r, const char* to)
{
  /* as R does it: what is called Latin-1 is Windows-1252 more often than not */
  void* converter = (void*) -1;
  if (strcmp(r->encoding, "ISO-8859-1") == 0)
    converter = Riconv_open(to, "CP1252");
  if (converter == (void*) -1)
    converter = Riconv_open(to, r->encoding);

  if (converter == (void*) -1)
    Rf_warning("rws: unsupported conversion from '%s' to '%s'", r->encoding, to);

  return converter;
}

/* The string that 'data' converts to, or NULL if it does not convert. */
static SEXP convert_string(rws_reader* r, void* converter, const char* data, size_t n, cetype_t mark)
{
  size_t capacity = n + 16;

  for (;;) {
    if (r->translated_capacity < capacity) {
      char* translated = realloc(r->translated, capacity);
      if (translated == NULL)
        Rf_error("rws: cannot allocate memory");

      r->translated = translated;
      r->translated_capacity = capacity;
    }

    const char* in = data;
    size_t in_left = n;
    char* out = r->translated;
    size_t out_left = capacity;

    /* the first call puts the converter back in its initial state */
    Riconv(converter, NULL, NULL, &out, &out_left);
    if (Riconv(converter, &in, &in_left, &out, &out_left) != (size_t) -1) {
      size_t size = capacity - out_left;
      return size <= INT_MAX ? Rf_mkCharLenCE(r->translated, (int) size, mark) : NULL;
    }

    if (errno != E2BIG)
      return NULL;
    capacity *= 2;
  }
}

/*
 * A string in the native encoding of the session that wrote it, read in a
 * session whose native encoding is another one. What R's unserialize()
 * does is done here: the string is converted to this session's encoding,
 * or to UTF-8 if it has characters that encoding lacks, and is left as it
 * is if that fails too.
 */
static SEXP read_native_string(rws_reader* r, const char* data, size_t n)
{
  if (r->to_native == NULL)
    r->to_native = open_converter(r, "");

  if (r->to_native != (void*) -1) {
    SEXP string = convert_string(r, r->to_native, data, n, r->native_mark);
    if (string != NULL)
      return string;
  }

  /* this session's encoding is UTF-8, so there is nothing else to try */
  if (r->native_mark == CE_UTF8 && r->to_native != (void*) -1)
    r->to_utf8 = (void*) -1;
  if (r->to_utf8 == NULL)
    r->to_utf8 = open_converter(r, "UTF-8");

  if (r->to_utf8 != (void*) -1) {
    SEXP string = convert_string(r, r->to_utf8, data, n, CE_UTF8);
    if (string != NULL)
      return string;
  }

  Rf_warning(
    "rws: input string '%.*s' cannot be translated to UTF-8, is it valid in '%s'?",
    (int) n,
    data,
    r->encoding
  );
  return Rf_mkCharLenCE(data, (int) n, CE_NATIVE);
}

static SEXP read_string(rws_reader* r)
{
  rws_reader_poll(r);

  uint64_t value = rws_get_varint(r);
  if (value == 0)
    return NA_STRING;

  if (value & 1) {
    uint64_t id = value >> 1;
    if (id >= (uint64_t) r->n_strings)
      rws_corrupt("reference to an unknown string");

    return r->string_ptr[id];
  }

  value = (value >> 1) - 1;
  uint64_t n = value >> 2;
  if (n > INT_MAX || n > r->input_size)
    rws_corrupt("string too long");

  cetype_t encoding;
  switch (value & 3) {
  case RWS_ENC_UTF8:
    encoding = CE_UTF8;
    break;
  case RWS_ENC_LATIN1:
    encoding = CE_LATIN1;
    break;
  case RWS_ENC_BYTES:
    encoding = CE_BYTES;
    break;
  default:
    encoding = CE_NATIVE;
    break;
  }

  const char* data = rws_get_span(r, (size_t) n);

  SEXP string;
  if (r->translate && encoding == CE_NATIVE && !is_ascii(data, (size_t) n))
    string = read_native_string(r, data, (size_t) n);
  else
    string = Rf_mkCharLenCE(data, (int) n, encoding);
  PROTECT(string);

  R_xlen_t capacity = XLENGTH(r->strings);
  if (r->n_strings == capacity) {
    SEXP strings = PROTECT(Rf_allocVector(STRSXP, capacity * 2));
    for (R_xlen_t i = 0; i < capacity; i++)
      SET_STRING_ELT(strings, i, STRING_ELT(r->strings, i));

    rws_reader_set_strings(r, strings);
    UNPROTECT(1);
  }

  SET_STRING_ELT(r->strings, r->n_strings++, string);
  UNPROTECT(1);
  return string;
}

/* ---- attributes ---- */

static void read_attributes(rws_reader* r, SEXP x)
{
  for (;;) {
    SEXP name = read_item(r);
    if (name == R_NilValue)
      return;
    if (TYPEOF(name) != SYMSXP)
      rws_corrupt("attribute name is not a symbol");

    SEXP value = PROTECT(read_item(r));
    Rf_setAttrib(x, name, value);
    UNPROTECT(1);
  }
}

/*
 * Rf_asS4() copies an object that has more than one reference, so this must
 * be called on a new object before anything that could refer back to it is
 * read.
 */
static void set_s4(SEXP x, bool s4)
{
  if (s4 == (Rf_isS4(x) != 0))
    return;

  if (Rf_asS4(x, s4 ? TRUE : FALSE, 0) != x)
    Rf_error("rws: internal error: object was copied while being read");
}

/* Give a new object its S4 bit and its id. 'x' must be protected or kept. */
static void begin(rws_reader* r, SEXP x, uint8_t tag)
{
  /* first, while the object has no more than the one reference that
     keeping it gives it; see set_s4() */
  set_s4(x, (tag & RWS_FLAG_S4) != 0);

  if (tag & RWS_FLAG_SHARED)
    register_object(r, x);
}

static void finish(rws_reader* r, SEXP x, uint8_t tag)
{
  if (tag & RWS_FLAG_ATTR)
    read_attributes(r, x);
}

/*
 * finish() for an object that nothing was read under so far, and that is
 * therefore not kept. Most vectors have no attributes, and keeping every
 * one of them shows in the time it takes to read a list of small vectors.
 */
static void finish_leaf(rws_reader* r, SEXP x, uint8_t tag)
{
  if ((tag & RWS_FLAG_ATTR) == 0)
    return;

  keep(r, x);
  read_attributes(r, x);
  release(r, 1);
}

/* ---- vectors ---- */

static SEXP read_atomic(rws_reader* r, uint8_t tag, SEXPTYPE type, size_t element_size)
{
  R_xlen_t n = rws_get_count(r, element_size);
  SEXP x = PROTECT(Rf_allocVector(type, n));
  begin(r, x, tag);

  void* data;
  switch (type) {
  case LGLSXP:
    data = LOGICAL(x);
    break;
  case INTSXP:
    data = INTEGER(x);
    break;
  case REALSXP:
    data = REAL(x);
    break;
  case CPLXSXP:
    data = COMPLEX(x);
    break;
  default:
    data = RAW(x);
    break;
  }

  if (n > 0)
    rws_get_bytes(r, data, (size_t) n * element_size);

  UNPROTECT(1);
  finish_leaf(r, x, tag);
  return x;
}

static SEXP read_character(rws_reader* r, uint8_t tag)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP x = PROTECT(Rf_allocVector(STRSXP, n));
  begin(r, x, tag);

  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(x, i, read_string(r));

  UNPROTECT(1);
  finish_leaf(r, x, tag);
  return x;
}

/* ---- lists that are shared before they are read ---- */

/*
 * A list that read_list() is reading: its elements, or its attributes.
 * These are not all the lists that a reader keeps, which also holds on to
 * ones that are read, for as long as what they belong to is being read.
 */
typedef struct rws_open_list {
  SEXP list;
  R_xlen_t first_copy; /* 'n_copies' when the list was begun */
  struct rws_open_list* outer;
} rws_open_list;

/*
 * A vector can be made from a list whose elements are still being read. A
 * wrapper around the list has them as they come. A copy has the ones read
 * so far, and is what RWS_COPY_DATA asks for, and what there is in place
 * of a wrapper where R has no wrappers for lists. The list and the copy
 * are then put in 'copies', one after the other, and the copy is given the
 * elements when the list has them all; see complete_copies().
 *
 * This is the list that a copy of 'data' has to wait for, or NULL: 'data'
 * if it is being read, or the list that 'data' is waiting for itself.
 */
static SEXP unfinished_list(const rws_reader* r, SEXP data)
{
  if (TYPEOF(data) != VECSXP)
    return NULL;

  for (const rws_open_list* open = r->open_lists; open != NULL; open = open->outer) {
    if (open->list == data)
      return data;
  }

  for (R_xlen_t i = 0; i < r->n_copies; i += 2) {
    if (VECTOR_ELT(r->copies, i + 1) == data)
      return VECTOR_ELT(r->copies, i);
  }

  return NULL;
}

/*
 * Note that 'copy' waits for the elements of 'list'. Both must be
 * protected or kept. Not before begin() has had 'copy', which is given a
 * reference here; see set_s4().
 */
static void wait_for_list(rws_reader* r, SEXP list, SEXP copy)
{
  R_xlen_t capacity = r->copies != NULL ? XLENGTH(r->copies) : 0;
  if (r->n_copies == capacity) {
    SEXP copies = PROTECT(Rf_allocVector(VECSXP, capacity > 0 ? capacity * 2 : 8));
    for (R_xlen_t i = 0; i < capacity; i++) {
      SET_VECTOR_ELT(copies, i, VECTOR_ELT(r->copies, i));

      /* see register_object() for why the old list lets go */
      SET_VECTOR_ELT(r->copies, i, R_NilValue);
    }

    SET_VECTOR_ELT(r->tables, 3, copies);
    r->copies = copies;
    UNPROTECT(1);
  }

  SET_VECTOR_ELT(r->copies, r->n_copies++, list);
  SET_VECTOR_ELT(r->copies, r->n_copies++, copy);
}

/*
 * Give the copies that wait for 'list' its elements; see unfinished_list().
 *
 * A copy waits for a list that is being read, so each of them was noted
 * after 'first', which is how many pairs there were when 'list' was begun.
 * The pairs before it are not gone through: they wait for lists around
 * this one. Nor does a pair that is taken out leave one of those behind
 * 'first': the lists inside this one were done before it, and the pair
 * that fills a gap comes from the end.
 */
static RWS_NOINLINE void complete_copies(rws_reader* r, SEXP list, R_xlen_t first)
{
  R_xlen_t n = XLENGTH(list);

  for (R_xlen_t i = first; i < r->n_copies;) {
    if (VECTOR_ELT(r->copies, i) != list) {
      i += 2;
      continue;
    }

    SEXP copy = VECTOR_ELT(r->copies, i + 1);
    for (R_xlen_t j = 0; j < n; j++) {
      SEXP element = VECTOR_ELT(list, j);
      rws_mark_shared(element);
      SET_VECTOR_ELT(copy, j, element);
    }

    /* the last pair takes the place of this one */
    r->n_copies -= 2;
    SET_VECTOR_ELT(r->copies, i, VECTOR_ELT(r->copies, r->n_copies));
    SET_VECTOR_ELT(r->copies, i + 1, VECTOR_ELT(r->copies, r->n_copies + 1));
    SET_VECTOR_ELT(r->copies, r->n_copies, R_NilValue);
    SET_VECTOR_ELT(r->copies, r->n_copies + 1, R_NilValue);
  }
}

static SEXP read_list(rws_reader* r, uint8_t tag, SEXPTYPE type)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP x = Rf_allocVector(type, n);
  keep(r, x);
  begin(r, x, tag);

  rws_open_list open = { x, r->n_copies, r->open_lists };
  r->open_lists = &open;

  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(x, i, read_item(r));

  finish(r, x, tag);

  /* not before the attributes, which can lead to another copy */
  if (RWS_UNLIKELY(r->n_copies > open.first_copy))
    complete_copies(r, x, open.first_copy);

  r->open_lists = open.outer;
  release(r, 1);
  return x;
}

/* ---- pairlists ---- */

static RWS_NOINLINE SEXP read_pairlist(rws_reader* r, uint8_t tag)
{
  R_xlen_t n = rws_get_count(r, 2);
  if (n == 0)
    rws_corrupt("empty pairlist");

  uint8_t shape = rws_get_u8(r);
  if (shape > RWS_SHAPE_DOTS)
    rws_corrupt("invalid pairlist shape");

  SEXP types = R_NilValue;
  if (shape == RWS_SHAPE_MIXED) {
    types = Rf_allocVector(RAWSXP, n);
    keep(r, types);
    rws_get_bytes(r, RAW(types), (size_t) n);

    for (R_xlen_t i = 0; i < n; i++) {
      if (RAW(types)[i] > RWS_SHAPE_DOTS || RAW(types)[i] == RWS_SHAPE_MIXED)
        rws_corrupt("invalid pairlist shape");
    }
  }

  /* The cells are created up front, last to first, so that the list has
     its id before its elements are read. */
  SEXP x = R_NilValue;
  PROTECT_INDEX index;
  PROTECT_WITH_INDEX(x, &index);
  for (R_xlen_t i = n; i-- > 0;) {
    uint8_t type = RWS_SHAPE_LIST;
    if (shape == RWS_SHAPE_MIXED)
      type = RAW(types)[i];
    else if (i == 0)
      type = shape;

    switch (type) {
    case RWS_SHAPE_CALL:
      REPROTECT(x = Rf_lcons(R_NilValue, x), index);
      break;
    case RWS_SHAPE_DOTS:
      REPROTECT(x = rws_dots_cons(x), index);
      break;
    default:
      REPROTECT(x = Rf_cons(R_NilValue, x), index);
      break;
    }
  }

  if (types != R_NilValue)
    release(r, 1);
  keep(r, x);
  UNPROTECT(1);

  SEXP last = x;
  for (SEXP cell = x; cell != R_NilValue; cell = CDR(cell)) {
    uint8_t flags = rws_get_u8(r);
    set_s4(cell, (flags & RWS_CELL_S4) != 0);

    /* after its S4 bit, as in begin(), and ahead of anything in the list
       that could refer back to it */
    if (cell == x && (tag & RWS_FLAG_SHARED))
      register_object(r, x);

    /* a tag is a symbol nearly always, but need not be: the hash tables
       of utils::hashtab() keep their keys there */
    if (flags & RWS_CELL_TAG)
      SET_TAG(cell, read_item(r));

    SETCAR(cell, read_item(r));
    if (flags & RWS_CELL_ATTR)
      read_attributes(r, cell);
    last = cell;
  }

  SEXP tail = read_item(r);
  if (tail != R_NilValue)
    SETCDR(last, tail);

  release(r, 1);
  return x;
}

/* ---- promises ---- */

static RWS_NOINLINE SEXP read_promise(rws_reader* r, uint8_t tag)
{
  uint8_t flags = rws_get_u8(r);
  bool forced = (flags & RWS_PROMISE_FORCED) != 0;
  if (flags & ~(RWS_PROMISE_FORCED | RWS_PROMISE_ENV))
    rws_corrupt("invalid promise flags");
  if ((flags & RWS_PROMISE_ENV) && !forced)
    rws_corrupt("invalid promise flags");

  /* it has its id before what is under it is read, which can lead back
     to it through the environment it is to be evaluated in */
  SEXP x = rws_new_promise();
  keep(r, x);
  begin(r, x, tag);

  rws_binding promise = { forced ? RWS_BINDING_FORCED : RWS_BINDING_DELAYED, R_NilValue, R_NilValue, R_NilValue, 0 };
  promise.code = read_item(r);
  keep(r, promise.code);
  if (forced) {
    promise.value = read_item(r);
    keep(r, promise.value);
  }
  if (!forced || (flags & RWS_PROMISE_ENV)) {
    promise.env = read_item(r);
    if (TYPEOF(promise.env) != ENVSXP)
      rws_corrupt("invalid promise environment");
  }

  rws_set_promise(x, &promise);
  release(r, forced ? 2 : 1);

  finish(r, x, tag);
  release(r, 1);
  return x;
}

/* ---- closures ---- */

static RWS_NOINLINE SEXP read_closure(rws_reader* r, uint8_t tag)
{
  uint8_t flags = rws_get_u8(r);
  if (flags & ~(RWS_CLOSURE_NOJIT | RWS_CLOSURE_MAYBEJIT))
    rws_corrupt("invalid closure flags");

  SEXP formals = read_item(r);
  keep(r, formals);
  SEXP body = read_item(r);
  keep(r, body);
  SEXP env = read_item(r);
  keep(r, env);

  if (TYPEOF(formals) != LISTSXP && formals != R_NilValue)
    rws_corrupt("invalid closure formals");
  if (TYPEOF(env) != ENVSXP)
    rws_corrupt("invalid closure environment");

  SEXP x;
  if (!read_postorder_marker(r, tag, &x)) {
    x = rws_new_closure(formals, body, env);
    keep(r, x);
    begin(r, x, tag);

    int jit = 0;
    if (flags & RWS_CLOSURE_NOJIT)
      jit |= RWS_LEVELS_NOJIT;
    if (flags & RWS_CLOSURE_MAYBEJIT)
      jit |= RWS_LEVELS_MAYBEJIT;
    if (jit != 0)
      rws_set_closure_jit(x, jit);

    finish(r, x, tag);
    release(r, 1);
  }

  release(r, 3);
  return x;
}

/* ---- environments ---- */

/* The hash table of an environment that is to come out as it was written; see write_env(). */
typedef struct hash_layout {
  uint64_t size;
  uint64_t chains; /* how many have a binding */
} hash_layout;

/*
 * Read 'n' bindings into 'env', and return their names. With a 'layout',
 * 'env' is new, and its hash table stays at its size and is left with the
 * count that R's unserialize() leaves it with, which is the number of its
 * chains in use: see rws_env_hash_move().
 */
static SEXP read_bindings(rws_reader* r, SEXP env, R_xlen_t n, const hash_layout* layout)
{
  SEXP names = Rf_allocVector(STRSXP, n);
  keep(r, names);

  /* The last bindings are added to 'env' itself, as many as its count is
     to end at, and the ones before them to 'scratch', which is emptied
     into 'env' whenever it has as many as a table takes. */
  uint64_t room = 0;
  uint64_t direct = (uint64_t) n;
  if (layout != NULL) {
    room = rws_env_hash_room(layout->size);
    direct = layout->chains < room ? layout->chains : room;
  }
  SEXP scratch = NULL;
  uint64_t count = 0;

  for (R_xlen_t i = 0; i < n; i++) {
    uint8_t flags = rws_get_u8(r);
    unsigned type = flags & RWS_BINDING_TYPE_MASK;
    int missing = (flags >> RWS_BINDING_MISSING_SHIFT) & RWS_BINDING_MISSING_MASK;
    uint8_t known = RWS_BINDING_TYPE_MASK | RWS_BINDING_LOCKED | RWS_BINDING_MISSING_MASK << RWS_BINDING_MISSING_SHIFT | RWS_BINDING_PROMISE_ENV;
    if (flags & ~known)
      rws_corrupt("invalid binding flags");
    if (missing != 0 && (type == RWS_BINDING_VALUE || type == RWS_BINDING_ACTIVE))
      rws_corrupt("invalid binding flags");
    /* see rws_binding_missing() */
    if (missing > 2)
      rws_corrupt("invalid binding flags");
    if ((flags & RWS_BINDING_PROMISE_ENV) && type != RWS_BINDING_FORCED)
      rws_corrupt("invalid binding flags");

    SEXP sym = read_item(r);
    if (TYPEOF(sym) != SYMSXP || sym == R_MissingArg)
      rws_corrupt("binding name is not a symbol");
    SET_STRING_ELT(names, i, PRINTNAME(sym));

    if (env == r->root_env)
      r->variable = CHAR(PRINTNAME(sym));

    bool is_direct = (uint64_t) (n - i) <= direct;
    if (scratch != NULL && (is_direct || count == room)) {
      rws_env_hash_move(scratch, env);
      release(r, 1);
      scratch = NULL;
    }
    if (scratch == NULL && !is_direct) {
      scratch = rws_new_env(R_EmptyEnv, true, (int) layout->size);
      keep(r, scratch);
      count = 0;
    }

    SEXP target = env;
    if (scratch != NULL) {
      /* a name moved over twice would be bound twice */
      if (rws_has_binding(sym, env))
        rws_corrupt("duplicate binding");

      target = scratch;
      count++;
    }

    switch (type) {
    case RWS_BINDING_VALUE: {
      SEXP value = PROTECT(read_item(r));
      Rf_defineVar(sym, value, target);
      UNPROTECT(1);
      break;
    }
    case RWS_BINDING_MISSING:
      Rf_defineVar(sym, R_MissingArg, target);
      break;
    case RWS_BINDING_DELAYED: {
      SEXP code = read_item(r);
      keep(r, code);
      SEXP eval_env = PROTECT(read_item(r));
      if (TYPEOF(eval_env) != ENVSXP)
        rws_corrupt("invalid promise environment");

      rws_make_delayed_binding(sym, code, eval_env, target);
      UNPROTECT(1);
      release(r, 1);
      break;
    }
    case RWS_BINDING_FORCED: {
      SEXP code = read_item(r);
      keep(r, code);
      SEXP value = read_item(r);
      keep(r, value);

      SEXP eval_env = R_NilValue;
      if (flags & RWS_BINDING_PROMISE_ENV) {
        eval_env = read_item(r);
        if (TYPEOF(eval_env) != ENVSXP)
          rws_corrupt("invalid promise environment");
      }

      PROTECT(eval_env);
      rws_make_forced_binding(sym, code, value, target);
      if (eval_env != R_NilValue)
        rws_set_promise_env(sym, target, eval_env);
      UNPROTECT(1);
      release(r, 2);
      break;
    }
    case RWS_BINDING_ACTIVE: {
      SEXP fun = PROTECT(read_item(r));
      if (!Rf_isFunction(fun))
        rws_corrupt("active binding is not a function");

      /* R refuses to turn an ordinary binding into an active one */
      if (rws_has_binding(sym, target) && !R_BindingIsActive(sym, target))
        rws_remove_binding(sym, target);

      R_MakeActiveBinding(sym, fun, target);
      UNPROTECT(1);
      break;
    }
    default:
      rws_corrupt("invalid binding type");
    }

    if (missing != 0)
      rws_set_binding_missing(sym, target, missing);
    if (flags & RWS_BINDING_LOCKED)
      R_LockBinding(sym, target);

    if (env == r->root_env)
      r->variable = NULL;
  }

  /* only if the input gave fewer chains than it has bindings for */
  if (scratch != NULL) {
    rws_env_hash_move(scratch, env);
    release(r, 1);
  }

  release(r, 1);
  return names;
}

SEXP rws_read_bindings(rws_reader* r, SEXP env)
{
  return read_bindings(r, env, rws_get_count(r, 2), NULL);
}

static RWS_NOINLINE SEXP read_env(rws_reader* r, uint8_t tag)
{
  SEXP parent = read_item(r);
  keep(r, parent);
  if (TYPEOF(parent) != ENVSXP)
    rws_corrupt("invalid parent environment");

  SEXP x;
  if (read_postorder_marker(r, tag | RWS_FLAG_SHARED, &x)) {
    release(r, 1);
    return x;
  }

  uint8_t flags = rws_get_u8(r);
  if (flags & ~(RWS_ENV_LOCKED | RWS_ENV_HASHED))
    rws_corrupt("invalid environment flags");

  hash_layout layout = { 0, 0 };
  if (flags & RWS_ENV_HASHED) {
    layout.size = rws_get_varint(r);
    layout.chains = rws_get_varint(r);
    if (layout.size == 0 || layout.size > INT_MAX || layout.chains > layout.size)
      rws_corrupt("invalid hash table");
  }

  /* a chain in use has a binding, and a binding is in a chain */
  R_xlen_t n = rws_get_count(r, 2);
  if (layout.size > 0 && (layout.chains > (uint64_t) n || (n > 0 && layout.chains == 0)))
    rws_corrupt("invalid hash table");

  /* R makes a table larger as soon as it has a binding, if it has no room for one */
  bool fitted = layout.size > 0 && rws_env_hash_room(layout.size) == 0;

  /* An environment can have a table far larger than its bindings need,
     and far larger than the input, if it was made that way or has been
     emptied. One that corrupt input could ask for at no cost is where
     the line is drawn: past it, the table is made to fit as well. */
  uint64_t limit = r->raw_size > ((uint64_t) 1 << 20) ? r->raw_size : ((uint64_t) 1 << 20);
  if (layout.size > limit) {
    layout.size = (uint64_t) n + 1 < limit ? (uint64_t) n + 1 : limit;
    fitted = true;
  }

  x = rws_new_env(parent, layout.size > 0, (int) layout.size);
  keep(r, x);
  begin(r, x, tag | RWS_FLAG_SHARED);

  read_bindings(r, x, n, layout.size > 0 && !fitted ? &layout : NULL);
  if (flags & RWS_ENV_LOCKED)
    R_LockEnvironment(x, FALSE);

  finish(r, x, tag);
  release(r, 2);
  return x;
}

static RWS_NOINLINE SEXP read_namespace(rws_reader* r)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP spec = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(spec, i, read_string(r));

  /* What R's unserialize() calls, and not R_FindNamespace(): this one
     gives the global environment for a namespace that cannot be loaded,
     with a warning if it knows which variable was being read. */
  SEXP variable = PROTECT(Rf_mkString(r->variable != NULL ? r->variable : "<unknown>"));
  SEXP call = PROTECT(Rf_lang3(Rf_install("..getNamespace"), spec, variable));
  SEXP x = PROTECT(Rf_eval(call, R_BaseEnv));
  if (TYPEOF(x) != ENVSXP)
    Rf_error("rws: cannot find a namespace");

  register_object(r, x);
  UNPROTECT(4);
  return x;
}

static RWS_NOINLINE SEXP read_package_env(rws_reader* r)
{
  SEXP name = PROTECT(Rf_ScalarString(read_string(r)));

  /* what R's own unserialization calls to find an attached package */
  SEXP call = PROTECT(Rf_lang2(Rf_install("findPackageEnv"), name));
  SEXP x = PROTECT(Rf_eval(call, R_BaseEnv));
  if (TYPEOF(x) != ENVSXP)
    Rf_error("rws: cannot find a package environment");

  register_object(r, x);
  UNPROTECT(3);
  return x;
}

/* ---- other objects with identity ---- */

static RWS_NOINLINE SEXP read_extptr(rws_reader* r, uint8_t tag)
{
  /* an address means nothing outside the process that saved it */
  SEXP x = R_MakeExternalPtr(NULL, R_NilValue, R_NilValue);
  keep(r, x);
  begin(r, x, tag | RWS_FLAG_SHARED);

  R_SetExternalPtrTag(x, read_item(r));
  R_SetExternalPtrProtected(x, read_item(r));

  finish(r, x, tag);
  release(r, 1);
  return x;
}

static RWS_NOINLINE SEXP read_weakref(rws_reader* r, uint8_t tag)
{
  SEXP x = R_MakeWeakRef(R_NilValue, R_NilValue, R_NilValue, FALSE);
  keep(r, x);
  begin(r, x, tag | RWS_FLAG_SHARED);

  finish(r, x, tag);
  release(r, 1);
  return x;
}

static RWS_NOINLINE SEXP read_bare_object(rws_reader* r, uint8_t tag)
{
  SEXP x = Rf_allocS4Object();
  keep(r, x);
  begin(r, x, tag);

  finish(r, x, tag);
  release(r, 1);
  return x;
}

static RWS_NOINLINE SEXP read_wrapper(rws_reader* r, uint8_t tag)
{
  uint8_t flags = rws_get_u8(r);
  unsigned sorted = flags & RWS_WRAP_SORTED_MASK;
  if ((flags & ~(RWS_WRAP_SORTED_MASK | RWS_WRAP_NO_NA)) || sorted > 2 + RWS_WRAP_SORTED_BIAS)
    rws_corrupt("invalid wrapper flags");

  SEXP wrapped = read_item(r);
  keep(r, wrapped);
  switch (TYPEOF(wrapped)) {
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
    break;
  default:
    rws_corrupt("wrapped object is not a vector");
  }

  SEXP x;
  if (!read_postorder_marker(r, tag, &x)) {
    x = rws_wrap(wrapped);
    SEXP list = ALTREP(x) ? NULL : unfinished_list(r, wrapped);
    keep(r, x);
    begin(r, x, tag);
    if (list != NULL)
      wait_for_list(r, list, x);

    /* a new wrapper has metadata of its own, which says that nothing is known */
    int* metadata = rws_wrapper_metadata(x);
    if (metadata != NULL && flags != 0) {
      if (sorted != 0)
        metadata[0] = (int) sorted - RWS_WRAP_SORTED_BIAS;
      if (flags & RWS_WRAP_NO_NA)
        metadata[1] = 1;
    }

    finish(r, x, tag);
    release(r, 1);
  }

  release(r, 1);
  return x;
}

/*
 * A vector that shares the data of one read earlier, or has a copy of it
 * if 'copy'; see RWS_SAME_DATA.
 */
static RWS_NOINLINE SEXP read_same_data(rws_reader* r, uint8_t tag, bool copy)
{
  SEXP data = read_ref(r);
  switch (TYPEOF(data)) {
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
    break;
  default:
    rws_corrupt("invalid shared data");
  }

  SEXP x;
  if (copy) {
    /* what the object has of attributes by now is not the vector's */
    x = PROTECT(Rf_shallow_duplicate(data));
    rws_clear_attributes(x);
    UNPROTECT(1);
  } else {
    x = rws_wrap(data);
  }

  /* a wrapper has the elements of a list as they come */
  SEXP list = ALTREP(x) ? NULL : unfinished_list(r, data);
  keep(r, x);
  begin(r, x, tag);
  if (list != NULL)
    wait_for_list(r, list, x);

  finish(r, x, tag);
  release(r, 1);
  return x;
}

/* ---- objects written with R's own serialization ---- */

typedef struct native_input {
  rws_reader* r;
  uint64_t remaining;
  SEXP hooks;
} native_input;

static void native_get_bytes(R_inpstream_t stream, void* data, int n)
{
  native_input* in = stream->data;
  if (n < 0 || (uint64_t) n > in->remaining)
    rws_corrupt("embedded serialization overruns its size");

  rws_get_bytes(in->r, data, (size_t) n);
  in->remaining -= (uint64_t) n;
}

static int native_get_char(R_inpstream_t stream)
{
  unsigned char byte;
  native_get_bytes(stream, &byte, 1);
  return byte;
}

/* The inverse of native_persistent_name(). */
static SEXP native_persistent_object(SEXP name, SEXP handle)
{
  native_input* in = R_ExternalPtrAddr(handle);
  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1)
    rws_corrupt("invalid persistent name");

  char* end;
  const char* text = CHAR(STRING_ELT(name, 0));
  unsigned long long index = strtoull(text, &end, 10);
  if (end == text || *end != '\0' || index >= (unsigned long long) XLENGTH(in->hooks))
    rws_corrupt("invalid persistent name");

  return VECTOR_ELT(in->hooks, (R_xlen_t) index);
}

static RWS_NOINLINE SEXP read_native(rws_reader* r)
{
  native_input in = { r, 0, R_NilValue };

  R_xlen_t n = rws_get_count(r, 1);
  in.hooks = Rf_allocVector(VECSXP, n);
  keep(r, in.hooks);
  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(in.hooks, i, read_item(r));

  SEXP x;
  if (read_postorder_marker(r, RWS_FLAG_SHARED, &x)) {
    release(r, 1);
    return x;
  }

  in.remaining = rws_get_varint(r);
  SEXP handle = PROTECT(R_MakeExternalPtr(&in, R_NilValue, R_NilValue));

  struct R_inpstream_st stream;
  R_InitInPStream(
    &stream,
    (R_pstream_data_t) &in,
    R_pstream_any_format,
    native_get_char,
    native_get_bytes,
    native_persistent_object,
    handle
  );

  x = PROTECT(R_Unserialize(&stream));
  if (in.remaining != 0)
    rws_corrupt("embedded serialization is shorter than its size");

  register_object(r, x);
  UNPROTECT(2);
  release(r, 1);
  return x;
}

/* ---- items ---- */

static SEXP read_symbol(rws_reader* r)
{
  SEXP name = read_string(r);
  if (name == NA_STRING || LENGTH(name) == 0)
    rws_corrupt("invalid symbol name");

  /* a symbol is never collected, so it needs no protection */
  SEXP x = Rf_installTrChar(name);
  register_object(r, x);
  return x;
}

/*
 * The readers of kinds that are not read in great numbers are RWS_NOINLINE.
 * As parts of this function, each made its frame as large as the largest
 * of them needs, read_native() above all, and that frame is there once or
 * twice for each level that items are nested to: closures nested as deep
 * as a writer had the stack to write them could not be read.
 */
static SEXP read_item(rws_reader* r)
{
  rws_reader_poll(r);

  uint8_t tag = rws_get_u8(r);

  switch (tag & RWS_KIND_MASK) {
  case RWS_NULL:
    return R_NilValue;
  case RWS_REF:
    return read_ref(r);
  case RWS_MISSING_ARG:
    return R_MissingArg;
  case RWS_GLOBAL_ENV:
    return R_GlobalEnv;
  case RWS_BASE_ENV:
    return R_BaseEnv;
  case RWS_EMPTY_ENV:
    return R_EmptyEnv;
  case RWS_ROOT_ENV:
    if (r->root_env == NULL)
      rws_corrupt("no environment is being loaded into");
    return r->root_env;
  case RWS_CHAR:
    return read_string(r);
  default:
    break;
  }

  R_CheckStack();

  switch (tag & RWS_KIND_MASK) {
  case RWS_SYMBOL:
    return read_symbol(r);
  case RWS_LGL:
    return read_atomic(r, tag, LGLSXP, sizeof(int));
  case RWS_INT:
    return read_atomic(r, tag, INTSXP, sizeof(int));
  case RWS_REAL:
    return read_atomic(r, tag, REALSXP, sizeof(double));
  case RWS_CPLX:
    return read_atomic(r, tag, CPLXSXP, sizeof(Rcomplex));
  case RWS_RAW:
    return read_atomic(r, tag, RAWSXP, 1);
  case RWS_STR:
    return read_character(r, tag);
  case RWS_LIST:
    return read_list(r, tag, VECSXP);
  case RWS_EXPR:
    return read_list(r, tag, EXPRSXP);
  case RWS_PAIRLIST:
    return read_pairlist(r, tag);
  case RWS_PROMISE:
    return read_promise(r, tag);
  case RWS_CLOSURE:
    return read_closure(r, tag);
  case RWS_ENV:
    return read_env(r, tag);
  case RWS_NAMESPACE:
    return read_namespace(r);
  case RWS_PACKAGE_ENV:
    return read_package_env(r);
  case RWS_EXTPTR:
    return read_extptr(r, tag);
  case RWS_WEAKREF:
    return read_weakref(r, tag);
  case RWS_OBJECT:
    return read_bare_object(r, tag);
  case RWS_WRAP:
    return read_wrapper(r, tag);
  case RWS_SAME_DATA:
    return read_same_data(r, tag, false);
  case RWS_COPY_DATA:
    return read_same_data(r, tag, true);
  case RWS_NATIVE:
    return read_native(r);
  default:
    rws_corrupt("unknown item kind");
  }
}

/* ---- entry points ---- */

static bool same_name(const char* a, const char* b)
{
  for (; *a != '\0' && *b != '\0'; a++, b++) {
    char x = *a >= 'a' && *a <= 'z' ? (char) (*a - 'a' + 'A') : *a;
    char y = *b >= 'a' && *b <= 'z' ? (char) (*b - 'a' + 'A') : *b;
    if (x != y)
      return false;
  }

  return *a == *b;
}

/* Whether native strings need converting, and what mark a converted one gets. */
static void set_translation(rws_reader* r)
{
  char native[RWS_ENCODING_MAX + 1];
  rws_native_encoding(native, sizeof(native));

  r->translate = native[0] != '\0' && strcmp(native, r->encoding) != 0;

  /* R marks a string that it converts if this session's encoding is one
     that it has a mark for, and goes by these names to tell */
  r->native_mark = CE_NATIVE;
  if (same_name(native, "UTF-8"))
    r->native_mark = CE_UTF8;
  else if (same_name(native, "ISO-8859-1") || same_name(native, "ISO8859-1") || same_name(native, "CP1252"))
    r->native_mark = CE_LATIN1;
}

uint8_t rws_read_header(rws_reader* r)
{
  uint8_t header[RWS_MAGIC_SIZE + 6];
  rws_get_bytes(r, header, sizeof(header));
  if (memcmp(header, RWS_MAGIC, RWS_MAGIC_SIZE) != 0)
    Rf_error("rws: input was not written by rws");

  uint32_t version;
  memcpy(&version, header + RWS_MAGIC_SIZE + 1, sizeof(version));
  if (version != RWS_FORMAT_VERSION) {
    Rf_error(
      "rws: input has format version %u, but this version of rws reads version %u",
      (unsigned) version,
      (unsigned) RWS_FORMAT_VERSION
    );
  }

  uint8_t flags = header[RWS_MAGIC_SIZE + 5];
  if (flags & ~(RWS_HEADER_BLOCKS | RWS_HEADER_ENCODING))
    Rf_error("rws: input uses features that this version of rws does not know");

  if (flags & RWS_HEADER_ENCODING) {
    size_t size = rws_get_u8(r);
    if (size == 0 || size > RWS_ENCODING_MAX)
      rws_corrupt("invalid encoding name");

    rws_get_bytes(r, r->encoding, size);
    r->encoding[size] = '\0';
    if (!is_ascii(r->encoding, size) || strlen(r->encoding) != size)
      rws_corrupt("invalid encoding name");

    set_translation(r);
  }

  if (flags & RWS_HEADER_BLOCKS)
    rws_reader_start_blocks(r);

  return header[RWS_MAGIC_SIZE];
}

SEXP rws_read_object(rws_reader* r)
{
  return read_item(r);
}

void rws_read_end(rws_reader* r)
{
  if (rws_get_u8(r) != RWS_END)
    rws_corrupt("missing end marker");

  /* see register_object() for why the references are dropped */
  for (R_xlen_t i = 0; i < r->n_objects; i++)
    SET_VECTOR_ELT(r->objects, i, R_NilValue);

  /* a copy waits for a list that is being read, and none is by now */
  if (r->n_copies != 0)
    Rf_error("rws: internal error: a copy was left without its elements");
}
