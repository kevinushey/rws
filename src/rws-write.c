#include <R_ext/Utils.h>

#include "rws-internal.h"

static void write_item(rws_writer* w, SEXP x, bool force_shared);

/* ---- ids ---- */

/*
 * Only objects that are still reachable when writing ends may be given an
 * id: the table is keyed by address, and the address of a temporary can be
 * reused by a different object once the temporary is collected.
 */
static void register_object(rws_writer* w, SEXP x)
{
  if (w->n_objects == UINT32_MAX)
    Rf_error("rws: too many shared objects");

  bool inserted;
  uint32_t* id = rws_table_insert(&w->table, x, &inserted);
  if (!inserted)
    Rf_error("rws: internal error: object registered twice");

  *id = w->n_objects++;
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

  rws_put_u8(w, RWS_MARKER_NEW);
  register_object(w, x);
  return false;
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
static void write_string(rws_writer* w, SEXP string)
{
  if (string == NA_STRING) {
    rws_put_varint(w, 0);
    return;
  }

  bool inserted;
  uint32_t* id = rws_table_insert(&w->table, string, &inserted);
  if (!inserted) {
    rws_put_varint(w, ((uint64_t) *id << 1) | 1);
    return;
  }

  if (w->n_strings == UINT32_MAX)
    Rf_error("rws: too many distinct strings");
  *id = w->n_strings++;

  const void* vmax = vmaxget();
  const char* data = CHAR(string);
  size_t n = (size_t) LENGTH(string);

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
    if (is_ascii(data, n)) {
      encoding = RWS_ENC_NATIVE;
    } else {
      /* what the native encoding is depends on the session reading the file */
      data = Rf_translateCharUTF8(string);
      n = strlen(data);
      encoding = RWS_ENC_UTF8;
    }
    break;
  }

  rws_put_varint(w, ((((uint64_t) n << 2) | encoding) + 1) << 1);
  rws_put_bytes(w, data, n);
  vmaxset(vmax);
}

/* ---- attributes ---- */

typedef struct attribute_writer {
  rws_writer* w;
  SEXP dimnames;
} attribute_writer;

static SEXP write_attribute(SEXP name, SEXP value, void* data)
{
  attribute_writer* state = data;

  if (name == R_DimNamesSymbol) {
    state->dimnames = value;
    return NULL;
  }

  write_item(state->w, name, false);
  write_item(state->w, value, false);
  return NULL;
}

static void write_attributes(rws_writer* w, SEXP x)
{
  attribute_writer state = { w, NULL };
  rws_map_attributes(x, write_attribute, &state);

  /* a reader restores attributes in order with Rf_setAttrib(), which
     rejects 'dimnames' on an object that has no 'dim' yet */
  if (state.dimnames != NULL) {
    write_item(w, R_DimNamesSymbol, false);
    write_item(w, state.dimnames, false);
  }

  rws_put_u8(w, RWS_NULL);
}

/* ---- vectors ---- */

static void write_atomic(rws_writer* w, SEXP x, uint8_t tag, size_t element_size)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(x);
  rws_put_varint(w, (uint64_t) n);
  rws_put_bytes(w, DATAPTR_RO(x), (size_t) n * element_size);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

static void write_character(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(x);
  rws_put_varint(w, (uint64_t) n);

  const SEXP* strings = STRING_PTR_RO(x);
  for (R_xlen_t i = 0; i < n; i++)
    write_string(w, strings[i]);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

static void write_list(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(x);
  rws_put_varint(w, (uint64_t) n);
  for (R_xlen_t i = 0; i < n; i++)
    write_item(w, VECTOR_ELT(x, i), false);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* ---- pairlists ---- */

static bool is_cell(SEXP x)
{
  return TYPEOF(x) == LISTSXP || TYPEOF(x) == LANGSXP;
}

/*
 * A pairlist is written cell by cell rather than as nested items, so that a
 * long one does not recurse. Only its first cell can be shared.
 */
static void write_pairlist(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = 0;
  bool mixed = false;
  SEXP tail = x;
  for (; is_cell(tail); tail = CDR(tail)) {
    if (n > 0 && TYPEOF(tail) == LANGSXP)
      mixed = true;
    n++;
  }

  rws_put_varint(w, (uint64_t) n);
  if (mixed) {
    rws_put_u8(w, RWS_SHAPE_MIXED);
    for (SEXP cell = x; cell != tail; cell = CDR(cell))
      rws_put_u8(w, TYPEOF(cell) == LANGSXP);
  } else {
    rws_put_u8(w, TYPEOF(x) == LANGSXP ? RWS_SHAPE_CALL : RWS_SHAPE_LIST);
  }

  for (SEXP cell = x; cell != tail; cell = CDR(cell)) {
    uint8_t flags = 0;
    if (TAG(cell) != R_NilValue)
      flags |= RWS_CELL_TAG;
    if (rws_has_attributes(cell))
      flags |= RWS_CELL_ATTR;
    if (Rf_isS4(cell))
      flags |= RWS_CELL_S4;

    rws_put_u8(w, flags);
    if (flags & RWS_CELL_TAG)
      write_item(w, TAG(cell), false);
    write_item(w, CAR(cell), false);
    if (flags & RWS_CELL_ATTR)
      write_attributes(w, cell);
  }

  write_item(w, tail, false);
}

/* ---- closures ---- */

static void write_closure(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  write_item(w, rws_closure_formals(x), false);

  /* Compiled code is not written; R compiles the closure again when it is
     used. Copies of a compiled closure share the bytecode object rather
     than the expression inside it, so that is where sharing shows. */
  SEXP body = rws_closure_body(x);
  SEXP expr = R_ClosureExpr(x);
  write_item(w, expr, expr != body && rws_maybe_shared(body));

  write_item(w, rws_closure_env(x), false);
  if (write_postorder_marker(w, x, tag & RWS_FLAG_SHARED))
    return;

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* ---- environments ---- */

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

void rws_write_bindings(rws_writer* w, SEXP env)
{
  SEXP names = PROTECT(R_lsInternal3(env, TRUE, FALSE));
  R_xlen_t n = XLENGTH(names);
  rws_put_varint(w, (uint64_t) n);

  for (R_xlen_t i = 0; i < n; i++) {
    SEXP sym = Rf_installTrChar(STRING_ELT(names, i));

    rws_binding binding;
    rws_get_binding(sym, env, &binding);
    if (binding.type == RWS_BINDING_UNBOUND)
      Rf_error("rws: no binding for '%s'", CHAR(PRINTNAME(sym)));

    uint8_t flags = (uint8_t) binding.type;
    if (R_BindingIsLocked(sym, env))
      flags |= RWS_BINDING_LOCKED;

    rws_put_u8(w, flags);
    write_item(w, sym, false);

    switch (binding.type) {
    case RWS_BINDING_VALUE:
    case RWS_BINDING_ACTIVE:
      write_item(w, binding.value, false);
      break;
    case RWS_BINDING_DELAYED:
      write_item(w, binding.expr, false);
      write_item(w, binding.env, false);
      break;
    case RWS_BINDING_FORCED:
      write_item(w, binding.expr, false);

      /* One promise can be bound in several environments, and the
         reference counts that reveal it belong to the promise rather
         than to its value. */
      write_item(w, binding.value, true);
      break;
    default:
      break;
    }
  }

  UNPROTECT(1);
}

static void write_env(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  write_item(w, rws_env_parent(x), false);
  if (write_postorder_marker(w, x, true))
    return;

  rws_put_u8(w, R_EnvironmentIsLocked(x) ? 1 : 0);
  rws_write_bindings(w, x);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

static void write_namespace(rws_writer* w, SEXP x)
{
  rws_put_u8(w, RWS_NAMESPACE | RWS_FLAG_SHARED);
  register_object(w, x);

  SEXP spec = PROTECT(R_NamespaceEnvSpec(x));
  R_xlen_t n = XLENGTH(spec);
  rws_put_varint(w, (uint64_t) n);
  for (R_xlen_t i = 0; i < n; i++)
    write_string(w, STRING_ELT(spec, i));

  UNPROTECT(1);
}

static void write_package_env(rws_writer* w, SEXP x)
{
  rws_put_u8(w, RWS_PACKAGE_ENV | RWS_FLAG_SHARED);
  register_object(w, x);
  write_string(w, STRING_ELT(R_PackageEnvName(x), 0));
}

/* ---- ALTREP wrappers ---- */

/*
 * R wraps a vector, rather than copying it, when a shared vector's
 * attributes are changed: the wrapper has attributes of its own and shares
 * the wrapped vector's data. R's own serialization writes the two as
 * unrelated vectors.
 */
static bool is_wrapper(SEXP x)
{
  if (rws_altrep_class_package(x) != Rf_install("base"))
    return false;

  if (strncmp(CHAR(PRINTNAME(rws_altrep_class_name(x))), "wrap_", 5) != 0)
    return false;

  SEXP wrapped = R_altrep_data1(x);
  return TYPEOF(wrapped) == TYPEOF(x) && XLENGTH(wrapped) == XLENGTH(x);
}

static void write_wrapper(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  write_item(w, R_altrep_data1(x), false);
  if (write_postorder_marker(w, x, tag & RWS_FLAG_SHARED))
    return;

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* ---- objects written with R's own serialization ---- */

typedef struct native_output {
  SEXP bytes;
  PROTECT_INDEX bytes_index;
  size_t size;

  SEXP hooks;
  PROTECT_INDEX hooks_index;
  R_xlen_t n_hooks;
} native_output;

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

static void native_put_bytes(R_outpstream_t stream, void* data, int n)
{
  native_append(stream->data, data, (size_t) n);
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
 * Promises, '...' lists, bytecode, builtins and ALTREP objects other than
 * wrappers have no faithful representation in terms of R's API, so R's own
 * serialization is embedded for them. Vectors inside such an object are
 * not shared with the rest of the file.
 */
static void write_native(rws_writer* w, SEXP x)
{
  native_output out = { 0 };
  PROTECT_WITH_INDEX(out.bytes = Rf_allocVector(RAWSXP, 256), &out.bytes_index);
  PROTECT_WITH_INDEX(out.hooks = Rf_allocVector(VECSXP, 4), &out.hooks_index);
  SEXP handle = PROTECT(R_MakeExternalPtr(&out, R_NilValue, R_NilValue));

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
  R_Serialize(x, &stream);

  rws_put_u8(w, RWS_NATIVE | RWS_FLAG_SHARED);
  rws_put_varint(w, (uint64_t) out.n_hooks);
  for (R_xlen_t i = 0; i < out.n_hooks; i++)
    write_item(w, VECTOR_ELT(out.hooks, i), false);

  if (!write_postorder_marker(w, x, true)) {
    rws_put_varint(w, out.size);
    rws_put_bytes(w, RAW(out.bytes), out.size);
  }

  UNPROTECT(3);
}

/* ---- items ---- */

static uint8_t classify(SEXP x)
{
  switch (TYPEOF(x)) {
  case SYMSXP:
    return RWS_SYMBOL;
  case LISTSXP:
  case LANGSXP:
    return RWS_PAIRLIST;
  case CLOSXP:
    return RWS_CLOSURE;
  case ENVSXP:
    if (R_IsNamespaceEnv(x))
      return RWS_NAMESPACE;
    if (R_IsPackageEnv(x))
      return RWS_PACKAGE_ENV;
    return RWS_ENV;
  case EXTPTRSXP:
    return RWS_EXTPTR;
  case WEAKREFSXP:
    return RWS_WEAKREF;
  case OBJSXP:
    return RWS_OBJECT;
  case PROMSXP:
  case DOTSXP:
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
    Rf_error("rws: cannot serialize an object of type '%s'", Rf_type2char(TYPEOF(x)));
  }

  if (ALTREP(x))
    return is_wrapper(x) ? RWS_WRAP : RWS_NATIVE;

  switch (TYPEOF(x)) {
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

/* Kinds with identity, or whose ids are what keeps the file small. */
static bool always_shared(uint8_t kind)
{
  switch (kind) {
  case RWS_SYMBOL:
  case RWS_NAMESPACE:
  case RWS_PACKAGE_ENV:
  case RWS_ENV:
  case RWS_EXTPTR:
  case RWS_WEAKREF:
  case RWS_NATIVE:
    return true;
  default:
    return false;
  }
}

static void write_item(rws_writer* w, SEXP x, bool force_shared)
{
  switch (TYPEOF(x)) {
  case NILSXP:
    rws_put_u8(w, RWS_NULL);
    return;
  case CHARSXP:
    rws_put_u8(w, RWS_CHAR);
    write_string(w, x);
    return;
  case SYMSXP:
    if (x == R_MissingArg) {
      rws_put_u8(w, RWS_MISSING_ARG);
      return;
    }
    break;
  case ENVSXP:
    if (write_special_env(w, x))
      return;
    break;
  default:
    break;
  }

  uint8_t kind = classify(x);

  /* An object with at most one reference is reachable along one path
     only, so it is written inline, and costs no table entry or id. */
  bool shared = force_shared || always_shared(kind) || rws_maybe_shared(x);
  if (shared) {
    uint32_t id;
    if (rws_table_get(&w->table, x, &id)) {
      rws_put_u8(w, RWS_REF);
      rws_put_varint(w, id);
      return;
    }
  }

  R_CheckStack();

  uint8_t tag = kind;
  if (shared)
    tag |= RWS_FLAG_SHARED;
  if (rws_has_attributes(x))
    tag |= RWS_FLAG_ATTR;
  if (Rf_isS4(x))
    tag |= RWS_FLAG_S4;

  switch (kind) {
  case RWS_SYMBOL:
    rws_put_u8(w, RWS_SYMBOL | RWS_FLAG_SHARED);
    register_object(w, x);
    write_string(w, PRINTNAME(x));
    break;
  case RWS_LGL:
  case RWS_INT:
    write_atomic(w, x, tag, sizeof(int));
    break;
  case RWS_REAL:
    write_atomic(w, x, tag, sizeof(double));
    break;
  case RWS_CPLX:
    write_atomic(w, x, tag, sizeof(Rcomplex));
    break;
  case RWS_RAW:
    write_atomic(w, x, tag, 1);
    break;
  case RWS_STR:
    write_character(w, x, tag);
    break;
  case RWS_LIST:
  case RWS_EXPR:
    write_list(w, x, tag);
    break;
  case RWS_PAIRLIST:
    /* attributes and the S4 bit are recorded for each cell */
    write_pairlist(w, x, tag & (RWS_KIND_MASK | RWS_FLAG_SHARED));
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
}

/* ---- entry points ---- */

void rws_write_header(rws_writer* w, uint8_t content)
{
  uint8_t header[RWS_MAGIC_SIZE + 5];
  memcpy(header, RWS_MAGIC, RWS_MAGIC_SIZE);
  header[RWS_MAGIC_SIZE] = content;

  uint32_t version = RWS_FORMAT_VERSION;
  memcpy(header + RWS_MAGIC_SIZE + 1, &version, sizeof(version));

  rws_put_bytes(w, header, sizeof(header));
}

void rws_write_object(rws_writer* w, SEXP object)
{
  /* The caller's reference is not one R counts, so a cycle can lead back
     to the object even when it looks unshared. */
  write_item(w, object, true);
}
