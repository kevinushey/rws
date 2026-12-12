#include <limits.h>
#include <stdlib.h>

#include <R_ext/Utils.h>

#include "rws-internal.h"

static SEXP read_item(rws_reader* r);

/* ---- ids ---- */

/* 'x' must be protected: growing the table allocates. */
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

static SEXP read_string(rws_reader* r)
{
  uint64_t value = rws_get_varint(r);
  if (value == 0)
    return NA_STRING;

  if (value & 1) {
    uint64_t id = value >> 1;
    if (id >= (uint64_t) r->n_strings)
      rws_corrupt("reference to an unknown string");

    return STRING_ELT(r->strings, (R_xlen_t) id);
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
  SEXP string = PROTECT(Rf_mkCharLenCE(data, (int) n, encoding));

  R_xlen_t capacity = XLENGTH(r->strings);
  if (r->n_strings == capacity) {
    SEXP strings = PROTECT(Rf_allocVector(STRSXP, capacity * 2));
    for (R_xlen_t i = 0; i < capacity; i++)
      SET_STRING_ELT(strings, i, STRING_ELT(r->strings, i));

    SET_VECTOR_ELT(r->tables, 1, strings);
    r->strings = strings;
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

/* Give a new object its id and S4 bit. 'x' must be protected. */
static void begin(rws_reader* r, SEXP x, uint8_t tag)
{
  if (tag & RWS_FLAG_SHARED)
    register_object(r, x);

  set_s4(x, (tag & RWS_FLAG_S4) != 0);
}

static void finish(rws_reader* r, SEXP x, uint8_t tag)
{
  if (tag & RWS_FLAG_ATTR)
    read_attributes(r, x);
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

  finish(r, x, tag);
  UNPROTECT(1);
  return x;
}

static SEXP read_character(rws_reader* r, uint8_t tag)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP x = PROTECT(Rf_allocVector(STRSXP, n));
  begin(r, x, tag);

  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(x, i, read_string(r));

  finish(r, x, tag);
  UNPROTECT(1);
  return x;
}

static SEXP read_list(rws_reader* r, uint8_t tag, SEXPTYPE type)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP x = PROTECT(Rf_allocVector(type, n));
  begin(r, x, tag);

  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(x, i, read_item(r));

  finish(r, x, tag);
  UNPROTECT(1);
  return x;
}

/* ---- pairlists ---- */

static SEXP read_pairlist(rws_reader* r, uint8_t tag)
{
  R_xlen_t n = rws_get_count(r, 2);
  if (n == 0)
    rws_corrupt("empty pairlist");

  uint8_t shape = rws_get_u8(r);
  if (shape > RWS_SHAPE_MIXED)
    rws_corrupt("invalid pairlist shape");

  SEXP types = R_NilValue;
  if (shape == RWS_SHAPE_MIXED) {
    types = Rf_allocVector(RAWSXP, n);
    rws_get_bytes(r, RAW(types), (size_t) n);
  }
  PROTECT(types);

  /* The cells are created up front, last to first, so that the list has
     its id before its elements are read. */
  SEXP x = R_NilValue;
  PROTECT_INDEX index;
  PROTECT_WITH_INDEX(x, &index);
  for (R_xlen_t i = n; i-- > 0;) {
    bool call = shape == RWS_SHAPE_MIXED ? RAW(types)[i] != 0 : (shape == RWS_SHAPE_CALL && i == 0);
    REPROTECT(x = call ? Rf_lcons(R_NilValue, x) : Rf_cons(R_NilValue, x), index);
  }

  if (tag & RWS_FLAG_SHARED)
    register_object(r, x);

  SEXP last = x;
  for (SEXP cell = x; cell != R_NilValue; cell = CDR(cell)) {
    uint8_t flags = rws_get_u8(r);
    set_s4(cell, (flags & RWS_CELL_S4) != 0);

    if (flags & RWS_CELL_TAG) {
      SEXP name = read_item(r);
      if (TYPEOF(name) != SYMSXP)
        rws_corrupt("pairlist tag is not a symbol");
      SET_TAG(cell, name);
    }

    SETCAR(cell, read_item(r));
    if (flags & RWS_CELL_ATTR)
      read_attributes(r, cell);
    last = cell;
  }

  SEXP tail = read_item(r);
  if (tail != R_NilValue)
    SETCDR(last, tail);

  UNPROTECT(2);
  return x;
}

/* ---- closures ---- */

static SEXP read_closure(rws_reader* r, uint8_t tag)
{
  SEXP formals = PROTECT(read_item(r));
  SEXP body = PROTECT(read_item(r));
  SEXP env = PROTECT(read_item(r));

  if (TYPEOF(formals) != LISTSXP && formals != R_NilValue)
    rws_corrupt("invalid closure formals");
  if (TYPEOF(env) != ENVSXP)
    rws_corrupt("invalid closure environment");

  SEXP x;
  if (!read_postorder_marker(r, tag, &x)) {
    x = PROTECT(rws_new_closure(formals, body, env));
    begin(r, x, tag);

    finish(r, x, tag);
    UNPROTECT(1);
  }

  UNPROTECT(3);
  return x;
}

/* ---- environments ---- */

/* Read 'n' bindings into 'env', and return their names. */
static SEXP read_bindings(rws_reader* r, SEXP env, R_xlen_t n)
{
  SEXP names = PROTECT(Rf_allocVector(STRSXP, n));

  for (R_xlen_t i = 0; i < n; i++) {
    uint8_t flags = rws_get_u8(r);

    SEXP sym = read_item(r);
    if (TYPEOF(sym) != SYMSXP || sym == R_MissingArg)
      rws_corrupt("binding name is not a symbol");
    SET_STRING_ELT(names, i, PRINTNAME(sym));

    switch (flags & RWS_BINDING_TYPE_MASK) {
    case RWS_BINDING_VALUE: {
      SEXP value = PROTECT(read_item(r));
      Rf_defineVar(sym, value, env);
      UNPROTECT(1);
      break;
    }
    case RWS_BINDING_MISSING:
      Rf_defineVar(sym, R_MissingArg, env);
      break;
    case RWS_BINDING_DELAYED: {
      SEXP expr = PROTECT(read_item(r));
      SEXP eval_env = PROTECT(read_item(r));
      if (TYPEOF(eval_env) != ENVSXP)
        rws_corrupt("invalid promise environment");

      rws_make_delayed_binding(sym, expr, eval_env, env);
      UNPROTECT(2);
      break;
    }
    case RWS_BINDING_FORCED: {
      SEXP expr = PROTECT(read_item(r));
      SEXP value = PROTECT(read_item(r));
      rws_make_forced_binding(sym, expr, value, env);
      UNPROTECT(2);
      break;
    }
    case RWS_BINDING_ACTIVE: {
      SEXP fun = PROTECT(read_item(r));
      if (!Rf_isFunction(fun))
        rws_corrupt("active binding is not a function");

      /* R refuses to turn an ordinary binding into an active one */
      if (rws_has_binding(sym, env) && !R_BindingIsActive(sym, env))
        rws_remove_binding(sym, env);

      R_MakeActiveBinding(sym, fun, env);
      UNPROTECT(1);
      break;
    }
    default:
      rws_corrupt("invalid binding type");
    }

    if (flags & RWS_BINDING_LOCKED)
      R_LockBinding(sym, env);
  }

  UNPROTECT(1);
  return names;
}

SEXP rws_read_bindings(rws_reader* r, SEXP env)
{
  return read_bindings(r, env, rws_get_count(r, 2));
}

static SEXP read_env(rws_reader* r, uint8_t tag)
{
  SEXP parent = PROTECT(read_item(r));
  if (TYPEOF(parent) != ENVSXP)
    rws_corrupt("invalid parent environment");

  SEXP x;
  if (read_postorder_marker(r, tag | RWS_FLAG_SHARED, &x)) {
    UNPROTECT(1);
    return x;
  }

  uint8_t locked = rws_get_u8(r);
  R_xlen_t n = rws_get_count(r, 2);

  /* R grows an environment's hash table as bindings are added, so sizing
     it for what is read keeps the many small environments small. */
  int size = n < INT_MAX / 2 ? (int) n + 1 : INT_MAX / 2;
  x = PROTECT(rws_new_env(parent, size));
  begin(r, x, tag | RWS_FLAG_SHARED);

  read_bindings(r, x, n);
  if (locked)
    R_LockEnvironment(x, FALSE);

  finish(r, x, tag);
  UNPROTECT(2);
  return x;
}

static SEXP read_namespace(rws_reader* r)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP spec = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(spec, i, read_string(r));

  SEXP x = PROTECT(R_FindNamespace(spec));
  if (TYPEOF(x) != ENVSXP)
    Rf_error("rws: cannot find a namespace");

  register_object(r, x);
  UNPROTECT(2);
  return x;
}

static SEXP read_package_env(rws_reader* r)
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

static SEXP read_extptr(rws_reader* r, uint8_t tag)
{
  /* an address means nothing outside the process that saved it */
  SEXP x = PROTECT(R_MakeExternalPtr(NULL, R_NilValue, R_NilValue));
  begin(r, x, tag | RWS_FLAG_SHARED);

  R_SetExternalPtrTag(x, read_item(r));
  R_SetExternalPtrProtected(x, read_item(r));

  finish(r, x, tag);
  UNPROTECT(1);
  return x;
}

static SEXP read_weakref(rws_reader* r, uint8_t tag)
{
  SEXP x = PROTECT(R_MakeWeakRef(R_NilValue, R_NilValue, R_NilValue, FALSE));
  begin(r, x, tag | RWS_FLAG_SHARED);

  finish(r, x, tag);
  UNPROTECT(1);
  return x;
}

static SEXP read_bare_object(rws_reader* r, uint8_t tag)
{
  SEXP x = PROTECT(Rf_allocS4Object());
  begin(r, x, tag);

  finish(r, x, tag);
  UNPROTECT(1);
  return x;
}

static SEXP read_wrapper(rws_reader* r, uint8_t tag)
{
  SEXP wrapped = PROTECT(read_item(r));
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
    x = PROTECT(rws_wrap(wrapped));
    begin(r, x, tag);

    finish(r, x, tag);
    UNPROTECT(1);
  }

  UNPROTECT(1);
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

static SEXP read_native(rws_reader* r)
{
  native_input in = { r, 0, R_NilValue };

  R_xlen_t n = rws_get_count(r, 1);
  in.hooks = PROTECT(Rf_allocVector(VECSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(in.hooks, i, read_item(r));

  SEXP x;
  if (read_postorder_marker(r, RWS_FLAG_SHARED, &x)) {
    UNPROTECT(1);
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
  UNPROTECT(3);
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

static SEXP read_item(rws_reader* r)
{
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
  case RWS_NATIVE:
    return read_native(r);
  default:
    rws_corrupt("unknown item kind");
  }
}

/* ---- entry points ---- */

uint8_t rws_read_header(rws_reader* r)
{
  uint8_t header[RWS_MAGIC_SIZE + 5];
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
}
