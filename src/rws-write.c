#include "rws-internal.h"

/*
 * How many elements ahead of the one being written to prefetch for. From
 * 8 to 32 there is nothing to choose between them, and less than 8 does
 * less for a table that has outgrown the cache.
 */
#define RWS_PREFETCH_AHEAD 8

static bool write_item(rws_writer* w, SEXP x, bool force_shared);
static void write_code(rws_writer* w, SEXP code);

/* ---- ids ---- */

/* Objects in a constant can have different environment references.
   Strings still use the same table and the same sequence of ids. */
static inline rws_table* object_table(rws_writer* w)
{
  return w->in_constant ? &w->constant_ids : &w->table;
}

/*
 * Only objects that are still reachable when writing ends may be given an
 * id: the table is keyed by address, and the address of a temporary can be
 * reused by a different object once the temporary is collected. See
 * write_native() for the objects that the writer has to hold for that.
 */
static void register_object(rws_writer* w, SEXP x)
{
  if (w->n_objects == UINT32_MAX)
    Rf_error("rws: too many shared objects");

  bool inserted;
  uint32_t* id = rws_table_insert(object_table(w), x, &inserted);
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
  if (rws_table_get(object_table(w), x, &id)) {
    rws_put_u8(w, RWS_MARKER_DEFINED);
    rws_put_varint(w, id);
    return true;
  }

  rws_put_u8(w, RWS_MARKER_NEW);
  register_object(w, x);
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

/* Write a string that rws_table_insert() has just added, with 'id' where
   the table keeps its id. */
static void write_new_string(rws_writer* w, SEXP string, uint32_t* id)
{
  if (w->n_strings == UINT32_MAX)
    Rf_error("rws: too many distinct strings");
  *id = w->n_strings++;

  const char* data = CHAR(string);
  size_t n = (size_t) LENGTH(string);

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

  rws_put_varint(w, ((((uint64_t) n << 2) | encoding) + 1) << 1);
  rws_put_bytes(w, data, n);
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

typedef struct attribute_writer {
  rws_writer* w;
  bool has_dim;  /* or needs none: see write_attributes() */
  SEXP dimnames; /* held back until 'dim' is written, or NULL */
} attribute_writer;

/*
 * Attributes are written in the order R has them in, which is the order a
 * reader gives them back in. The one exception is a 'dimnames' that comes
 * before the 'dim' of an object with elements, which only C code can bring
 * about: a reader sets the attributes of such an object with
 * Rf_setAttrib(), which rejects 'dimnames' on one that has no 'dim' yet.
 */
static SEXP write_attribute(SEXP name, SEXP value, void* data)
{
  attribute_writer* state = data;

  if (name == R_DimNamesSymbol && !state->has_dim) {
    state->dimnames = value;
    return NULL;
  }

  write_item(state->w, name, false);
  write_item(state->w, value, false);

  if (name == R_DimSymbol) {
    state->has_dim = true;
    if (state->dimnames != NULL) {
      write_item(state->w, R_DimNamesSymbol, false);
      write_item(state->w, state->dimnames, false);
      state->dimnames = NULL;
    }
  }

  return NULL;
}

static void write_attributes(rws_writer* w, SEXP x)
{
  /* a slot of that name is not held back: see rws_has_elements() */
  attribute_writer state = { w, !rws_has_elements(x), NULL };
  rws_map_attributes(x, write_attribute, &state);

  if (state.dimnames != NULL) {
    write_item(w, R_DimNamesSymbol, false);
    write_item(w, state.dimnames, false);
  }

  rws_put_u8(w, RWS_NULL);
}

/* ---- vectors ---- */

/* 'width' says what an element is made of, for compression; see rws_put_payload(). */
/*
 * 'elements' is 'x', or the vector inside 'x' if 'x' is a wrapper: asking a
 * wrapper for its data makes it copy the data it shares, as of R 4.6.2.
 */
static void write_atomic(rws_writer* w, SEXP x, SEXP elements, uint8_t tag, size_t element_size, unsigned width)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(elements);
  rws_put_varint(w, (uint64_t) n);
  rws_put_payload(w, DATAPTR_RO(elements), (size_t) n * element_size, width);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* 'elements' as for write_atomic() */
static void write_character(rws_writer* w, SEXP x, SEXP elements, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  R_xlen_t n = XLENGTH(elements);
  rws_put_varint(w, (uint64_t) n);

  /*
   * What follows is write_string() for each element, with where the next
   * byte goes kept here rather than in the writer. A column of labels is
   * all strings that were written before, each a byte or two, and going
   * to the writer for every one of them is most of what writing it takes.
   * The writer is told where its buffer ends before anything else gets
   * to write to it, and asked again after.
   */
  const SEXP* strings = STRING_PTR_RO(elements);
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
      out = rws_encode_varint(out, ((uint64_t) *id << 1) | 1);
      continue;
    }

    w->size = (size_t) (out - w->buffer);
    write_new_string(w, string, id);
    out = w->buffer + w->size;
    end = w->buffer + w->capacity;
  }

  w->size = (size_t) (out - w->buffer);

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
}

/* 'elements' as for write_atomic() */
static void write_list(rws_writer* w, SEXP x, SEXP elements, uint8_t tag)
{
  rws_put_u8(w, tag);
  if (tag & RWS_FLAG_SHARED)
    register_object(w, x);

  /* The elements of a list are mostly of a kind: where one was looked
     up, the ones after it probably are too. */
  bool looked_up = false;

  R_xlen_t n = XLENGTH(elements);
  rws_put_varint(w, (uint64_t) n);

  /* through a pointer, so that looking ahead is not a second call into R
     for each element */
  const SEXP* items = DATAPTR_RO(elements);
  for (R_xlen_t i = 0; i < n; i++) {
    if (i + RWS_PREFETCH_AHEAD < n) {
      SEXP ahead = items[i + RWS_PREFETCH_AHEAD];
      if (looked_up)
        RWS_PREFETCH(rws_table_first_slot(object_table(w), ahead));

      /* Not into the first-level cache: writing the elements in between
         can take long, when they are lists themselves, and an Apple M4
         then writes a list of small lists a quarter slower. */
      RWS_PREFETCH_L2(ahead);
    }

    looked_up = write_item(w, items[i], false);
  }

  if (tag & RWS_FLAG_ATTR)
    write_attributes(w, x);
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
    if (n > 0 && TYPEOF(tail) != LISTSXP)
      mixed = true;
    n++;
  }

  rws_put_varint(w, (uint64_t) n);
  if (mixed) {
    rws_put_u8(w, RWS_SHAPE_MIXED);
    for (SEXP cell = x; cell != tail; cell = CDR(cell))
      rws_put_u8(w, cell_shape(cell));
  } else {
    rws_put_u8(w, cell_shape(x));
  }

  for (SEXP cell = x; cell != tail; cell = CDR(cell)) {
    uint8_t flags = 0;
    if (TAG(cell) != R_NilValue)
      flags |= RWS_CELL_TAG;
    if (rws_has_attributes(cell))
      flags |= RWS_CELL_ATTR;
    /* asked for once: a list of code is mostly cells */
    int levels = rws_r.levels(cell);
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

  write_item(w, tail, false);
}

/* ---- promises ---- */

/*
 * A promise that is an object in what is written: the code of another
 * promise, an argument in a '...' list, or what a variable is bound to
 * when something else may hold the promise as well. Any other binding to
 * a promise is written without one; see write_bindings().
 */
static void write_promise(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  register_object(w, x);

  rws_binding promise;
  rws_promise_binding(x, &promise);

  uint8_t flags = 0;
  if (promise.type == RWS_BINDING_FORCED) {
    flags |= RWS_PROMISE_FORCED;
    if (promise.env != R_NilValue)
      flags |= RWS_PROMISE_ENV;
  }
  rws_put_u8(w, flags);

  write_code(w, promise.code);
  if (flags & RWS_PROMISE_FORCED) {
    /* as for a binding: see write_bindings() */
    write_item(w, promise.value, true);
    if (flags & RWS_PROMISE_ENV)
      write_item(w, promise.env, false);
  } else {
    write_item(w, promise.env, false);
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
  write_item(w, rws_closure_env(x), false);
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

/*
 * What R_IsNamespaceEnv() tells, by what it goes by: a namespace has an
 * environment as its '.__NAMESPACE__.', which has a character vector as its
 * 'spec'. R looks the two up by their value, which calls the function of
 * an active binding of either name; a namespace has none, so one is left
 * alone here and the answer is no.
 */
static bool is_namespace(SEXP env)
{
  if (env == R_BaseNamespace)
    return true;

  SEXP info = bound_value(R_NamespaceEnvSymbol, env);
  if (info == NULL || TYPEOF(info) != ENVSXP)
    return false;

  SEXP spec = bound_value(R_SpecSymbol, info);
  return spec != NULL && TYPEOF(spec) == STRSXP && LENGTH(spec) > 0;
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
  if (env == w->root_env && !w->in_constant)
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
 * The promise of a binding that is to be written as an object, which is how
 * it stays one promise for everything that holds it: two environments that
 * hold a promise without its value would otherwise each evaluate it. A
 * reader takes it for the value of an ordinary binding, and binds it.
 *
 * Such a binding has nowhere to keep what rws_binding_missing() returns,
 * so the promise of an argument that was not given is not written this way.
 */
static SEXP promise_to_share(SEXP sym, SEXP env, const rws_binding* binding)
{
  if (binding->type != RWS_BINDING_DELAYED && binding->type != RWS_BINDING_FORCED)
    return NULL;
  if (binding->missing != 0)
    return NULL;

  SEXP promise = rws_binding_promise(sym, env);
  if (promise == NULL || !rws_maybe_shared(promise))
    return NULL;

  return promise;
}

/* Write the bindings of 'env' that 'names' lists, last to first if 'reverse'. */
static void write_bindings(rws_writer* w, SEXP env, SEXP names, bool reverse)
{
  R_xlen_t n = XLENGTH(names);
  rws_put_varint(w, (uint64_t) n);

  for (R_xlen_t i = 0; i < n; i++) {
    SEXP sym = Rf_installTrChar(STRING_ELT(names, reverse ? n - 1 - i : i));

    rws_binding binding;
    rws_get_binding(sym, env, &binding);
    if (binding.type == RWS_BINDING_UNBOUND)
      Rf_error("rws: no binding for '%s'", CHAR(PRINTNAME(sym)));

    SEXP promise = promise_to_share(sym, env, &binding);
    if (promise != NULL) {
      binding.type = RWS_BINDING_VALUE;
      binding.value = promise;
    }

    uint8_t flags = (uint8_t) binding.type;
    if (R_BindingIsLocked(sym, env))
      flags |= RWS_BINDING_LOCKED;
    flags |= (uint8_t) ((binding.missing & RWS_BINDING_MISSING_MASK) << RWS_BINDING_MISSING_SHIFT);
    if (binding.type == RWS_BINDING_FORCED && binding.env != R_NilValue)
      flags |= RWS_BINDING_PROMISE_ENV;

    rws_put_u8(w, flags);
    write_item(w, sym, false);

    switch (binding.type) {
    case RWS_BINDING_VALUE:
    case RWS_BINDING_ACTIVE:
      write_item(w, binding.value, false);
      break;
    case RWS_BINDING_DELAYED:
      write_code(w, binding.code);
      write_item(w, binding.env, false);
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
  }
}

/* In the order of their names, which is the order load() returns them in. */
void rws_write_workspace(rws_writer* w, SEXP env)
{
  SEXP names = PROTECT(R_lsInternal3(env, TRUE, TRUE));
  write_bindings(w, env, names, false);
  UNPROTECT(1);
}

static void write_env(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  write_item(w, rws_env_parent(x), false);
  if (write_postorder_marker(w, x, true))
    return;

  int hash_size = rws_env_hash_size(x);
  uint8_t flags = 0;
  if (R_EnvironmentIsLocked(x))
    flags |= RWS_ENV_LOCKED;
  if (hash_size > 0)
    flags |= RWS_ENV_HASHED;

  rws_put_u8(w, flags);
  if (hash_size > 0) {
    rws_put_varint(w, (uint64_t) hash_size);
    rws_put_varint(w, (uint64_t) rws_env_hash_chains(x));
  }

  /* R lists the bindings in the order they have in the frame or in the
     chains of the hash table, and puts a new binding in front of the
     others. A reader that defines them last to first therefore ends up
     with what was written, in a table of the same size: names(), as.list()
     and the like go through an environment in that order. */
  SEXP names = PROTECT(R_lsInternal3(x, TRUE, FALSE));
  write_bindings(w, x, names, true);
  UNPROTECT(1);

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

/* A wrapper serialized as the underlying data with only the visible
   attributes. R itself has done this since 4.1.1. */
static bool inline_wrapper(SEXP x)
{
  return wrapper_flags(x) == 0 && !ALTREP(R_altrep_data1(x));
}

static void write_wrapper(rws_writer* w, SEXP x, uint8_t tag)
{
  rws_put_u8(w, tag);
  rws_put_u8(w, wrapper_flags(x));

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
 * The environments that R's serialization writes by name, without asking
 * native_persistent_name() about them.
 */
static bool is_named_by_r(SEXP env)
{
  return env == R_GlobalEnv
    || env == R_BaseEnv
    || is_namespace(env)
    || R_IsPackageEnv(env);
}

/* What R can encounter before asking native_persistent_name(). Stop at
   environments, since the hook takes care of their contents. */
enum {
  REF_ROOT = 1,
  REF_ACTIVE = 2
};

static unsigned environment_references(rws_writer* w, SEXP env)
{
  unsigned found = env == w->root_env ? REF_ROOT : 0;

  /* R skips these before asking whether it has a namespace. */
  if (env != R_NilValue && env != R_GlobalEnv && env != R_BaseEnv &&
      env != R_EmptyEnv && env != R_BaseNamespace && namespace_check_evaluates(env))
    found |= REF_ACTIVE;

  return found;
}

typedef struct reference_search {
  rws_writer* w;
  unsigned found;
} reference_search;

static unsigned code_references(rws_writer* w, SEXP x);

static SEXP attribute_references(SEXP name, SEXP value, void* data)
{
  reference_search* search = data;
  search->found |= code_references(search->w, value);
  return NULL;
}

static unsigned search_code(rws_writer* w, SEXP x)
{
  R_CheckStack();
  unsigned found = 0;

  /* a loop for the cells of a list, of which there can be many */
  for (;;) {
    switch (TYPEOF(x)) {
    case ENVSXP:
      return found | environment_references(w, x);
    case NILSXP:
    case SYMSXP:
    case CHARSXP:
    case SPECIALSXP:
    case BUILTINSXP:
    case EXTPTRSXP:
    case WEAKREFSXP:
      return found;
    default:
      break;
    }

    if (rws_has_attributes(x)) {
      reference_search search = { w, 0 };
      rws_map_attributes(x, attribute_references, &search);
      found |= search.found;
    }

    /* Match what R will serialize. For a wrapper that loses the hidden
       attributes, only the elements of the underlying vector remain. */
    if (ALTREP(x) && is_wrapper(x)) {
      if (rws_r.version < RWS_R_VERSION(4, 1, 1) || !inline_wrapper(x))
        return found | code_references(w, R_altrep_data1(x));
      x = R_altrep_data1(x);
    }

    SEXP rest;
    switch (TYPEOF(x)) {
    case LISTSXP:
    case LANGSXP:
    case DOTSXP:
      found |= code_references(w, CAR(x));
      rest = CDR(x);
      break;
    case BCODESXP:
      rest = rws_bytecode_constants(x);
      break;
    case CLOSXP:
      found |= environment_references(w, rws_closure_env(x));
      found |= code_references(w, rws_closure_formals(x));
      rest = rws_closure_body(x);
      break;
    case PROMSXP: {
      rws_binding promise;
      rws_promise_binding(x, &promise);
      found |= environment_references(w, promise.env);
      if (promise.type == RWS_BINDING_FORCED)
        found |= code_references(w, promise.value);
      rest = promise.code;
      break;
    }
    case VECSXP:
    case EXPRSXP:
      /* An ALTREP class supplies its own state, which need not be its
         elements. Asking for them can materialize the entire vector. */
      if (!ALTREP(x)) {
        for (R_xlen_t i = 0; i < XLENGTH(x); i++)
          found |= code_references(w, VECTOR_ELT(x, i));
      }
      return found;
    default:
      return found;
    }

    if (rws_known_shared(rest))
      return found | code_references(w, rest);

    x = rest;
  }
}

/* An object with more than one reference can be reached along a great
   many paths. Keep what was found for it for as long as the writer lives. */
static unsigned code_references(rws_writer* w, SEXP x)
{
  if (!rws_known_shared(x) || TYPEOF(x) == ENVSXP)
    return search_code(w, x);

  uint32_t known;
  if (rws_table_get(&w->searched, x, &known))
    return known;

  unsigned found = search_code(w, x);
  bool inserted;
  *rws_table_insert(&w->searched, x, &inserted) = found;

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
  if (TYPEOF(code) == BCODESXP && w->root_env != NULL && !w->in_constant &&
      (is_named_by_r(w->root_env) || namespace_check_evaluates(w->root_env)) &&
      (code_references(w, code) & REF_ROOT)) {
    write_item(w, R_BytecodeExpr(code), rws_maybe_shared(code));
    return;
  }

  write_item(w, code, false);
}

/* ---- ALTREP attributes and bytecode constants ---- */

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
 */
typedef struct twin_maker {
  SEXP twin;
  SEXP handle;
  bool is_object;
} twin_maker;

static bool is_stand_in(SEXP object, SEXP handle)
{
  return TYPEOF(object) == EXTPTRSXP && R_ExternalPtrTag(object) == handle;
}

/* The original object still holds this attribute or constant. */
static SEXP take_stand_in(SEXP pointer)
{
  SEXP value = R_ExternalPtrProtected(pointer);
  R_SetExternalPtrProtected(pointer, R_NilValue);

  return value;
}

static SEXP add_stand_in(SEXP name, SEXP value, void* data)
{
  twin_maker* maker = data;

  /* the one name under which R_do_slot_assign() does not store what it is given */
  static SEXP data_part = NULL;
  if (data_part == NULL)
    data_part = Rf_install(".Data");

  /* R notes that an object has a class where it is given one, and the
     attribute is then where it is to be */
  if (name == R_ClassSymbol && maker->is_object)
    Rf_setAttrib(maker->twin, name, R_BlankScalarString);

  SEXP pointer = PROTECT(R_MakeExternalPtr(NULL, maker->handle, value));
  if (name == data_part)
    Rf_setAttrib(maker->twin, name, pointer);
  else
    R_do_slot_assign(maker->twin, name, pointer);
  UNPROTECT(1);

  return NULL;
}

static SEXP drop_stand_in(SEXP name, SEXP value, void* data)
{
  if (is_stand_in(value, data))
    take_stand_in(value);

  return NULL;
}

/*
 * R tests for a namespace before calling its persistence hook. If that
 * would run a getter, give R the same instructions with stand-ins for
 * the affected constants. R reads each constant through the hook, so
 * even standalone bytecode stays bytecode. Never edit the live code.
 */
static SEXP bytecode_twin(rws_writer* w, SEXP x, SEXP handle)
{
  SEXP constants = rws_bytecode_constants(x);
  R_xlen_t n = XLENGTH(constants);
  SEXP copy = PROTECT(Rf_allocVector(VECSXP, n));
  SEXP twin = PROTECT(rws_r.alloc_sexp(BCODESXP));
  SETCAR(twin, CAR(x));
  SETCDR(twin, copy);

  for (R_xlen_t i = 0; i < n; i++) {
    SEXP value = VECTOR_ELT(constants, i);
    if (code_references(w, value) & REF_ACTIVE)
      value = R_MakeExternalPtr(NULL, handle, value);
    SET_VECTOR_ELT(copy, i, value);
  }

  UNPROTECT(2);
  return twin;
}

/* Temporary references must not leave the original data looking shared. */
static void release_twin(SEXP twin)
{
  if (TYPEOF(twin) == BCODESXP) {
    SEXP constants = rws_bytecode_constants(twin);
    for (R_xlen_t i = 0; i < XLENGTH(constants); i++)
      SET_VECTOR_ELT(constants, i, R_NilValue);
    SETCAR(twin, R_NilValue);
  } else {
    R_set_altrep_data1(twin, R_NilValue);
    R_set_altrep_data2(twin, R_NilValue);
  }
}

static SEXP native_subject(rws_writer* w, SEXP x, SEXP handle)
{
  SEXP twin;
  if (TYPEOF(x) == BCODESXP && (code_references(w, x) & REF_ACTIVE)) {
    twin = PROTECT(bytecode_twin(w, x, handle));
  } else if (ALTREP(x) && rws_has_attributes(x)) {
    R_altrep_class_t class = R_SUBTYPE_INIT(ALTREP_CLASS(x));
    twin = PROTECT(R_new_altrep(class, R_altrep_data1(x), R_altrep_data2(x)));
  } else {
    return x;
  }

  twin_maker maker = { twin, handle, Rf_isObject(x) != 0 };
  rws_map_attributes(x, add_stand_in, &maker);
  rws_r.setlevels(twin, rws_r.levels(x));

  if ((Rf_isObject(twin) != 0) != maker.is_object) {
    rws_map_attributes(twin, drop_stand_in, handle);
    release_twin(twin);
    twin = x;
  }

  UNPROTECT(1);
  return twin;
}

/*
 * Bytecode, builtins and ALTREP objects other than wrappers are written
 * with R's own serialization. The attributes and constants represented
 * by stand-ins are written by rws and can be shared with other objects.
 */
static void write_native(rws_writer* w, SEXP x)
{
  native_output out = { 0 };
  PROTECT_WITH_INDEX(out.bytes = Rf_allocVector(RAWSXP, 256), &out.bytes_index);
  PROTECT_WITH_INDEX(out.hooks = Rf_allocVector(VECSXP, 4), &out.hooks_index);
  SEXP handle = PROTECT(R_MakeExternalPtr(&out, R_NilValue, R_NilValue));
  SEXP subject = PROTECT(native_subject(w, x, handle));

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
  R_Serialize(subject, &stream);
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

    /* A constant or attribute that leads back to 'x' can be reached
       again before 'x' has its id. Give it an id of its own. */
    bool previous = w->in_constant;
    if (stand_in && TYPEOF(x) == BCODESXP && w->root_env != NULL && is_named_by_r(w->root_env))
      w->in_constant = true;
    write_item(w, object, stand_in);
    w->in_constant = previous;
  }

  if (!write_postorder_marker(w, x, true)) {
    rws_put_varint(w, out.size);
    rws_put_bytes(w, RAW(out.bytes), out.size);
  }

  /* An ALTREP object says what R's serialization is to write of it, and
     may make that up on the spot. Nothing but 'out.hooks' then holds what
     was found in it, which is given ids and borrowed from like anything
     else, so the writer holds 'out.hooks' for as long as that matters.
     Attributes and constants are held by the object. */
  if (found_inside)
    rws_writer_keep(w, out.hooks);

  UNPROTECT(4);
}

/* ---- the native encoding ---- */

typedef struct header_capture {
  unsigned char bytes[18 + RWS_ENCODING_MAX];
  size_t size;
} header_capture;

static void capture_bytes(R_outpstream_t stream, void* data, int n)
{
  header_capture* capture = stream->data;

  size_t room = sizeof(capture->bytes) - capture->size;
  size_t take = (size_t) n < room ? (size_t) n : room;
  memcpy(capture->bytes + capture->size, data, take);
  capture->size += take;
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

static uint8_t vector_kind(SEXPTYPE type);

static uint8_t classify(SEXP x)
{
  switch (TYPEOF(x)) {
  case SYMSXP:
    return RWS_SYMBOL;
  case LISTSXP:
  case LANGSXP:
  case DOTSXP:
    return RWS_PAIRLIST;
  case CLOSXP:
    return RWS_CLOSURE;
  case ENVSXP:
    if (is_namespace(x))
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
    Rf_error("rws: cannot serialize an object of type '%s'", Rf_type2char(TYPEOF(x)));
  }

  if (ALTREP(x))
    return is_wrapper(x) ? RWS_WRAP : RWS_NATIVE;

  return vector_kind(TYPEOF(x));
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
  case RWS_PROMISE:
    return true;
  default:
    return false;
  }
}

/* Returns whether 'x' was looked up, by its address or as a string. */
static bool write_item(rws_writer* w, SEXP x, bool force_shared)
{
  /* R hands these objects to the persistence hook even inside bytecode.
     Their identity and contents belong to the workspace as usual. */
  if (w->in_constant && x != w->root_env &&
      (TYPEOF(x) == ENVSXP || TYPEOF(x) == EXTPTRSXP || TYPEOF(x) == WEAKREFSXP)) {
    w->in_constant = false;
    bool looked_up = write_item(w, x, force_shared);
    w->in_constant = true;
    return looked_up;
  }

  switch (TYPEOF(x)) {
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
    break;
  case ENVSXP:
    if (write_special_env(w, x))
      return false;
    break;
  default:
    break;
  }

  uint8_t kind = classify(x);

  /* R writes a wrapper that knows nothing about the vector inside it, if
     that is not ALTREP too, as a vector with the wrapper's attributes. The
     attributes of the vector inside, which can be large and are out of
     sight, are left out (R's PR#18142). */
  SEXP wrapped = NULL;
  if (kind == RWS_WRAP && inline_wrapper(x)) {
    wrapped = R_altrep_data1(x);
    kind = vector_kind(TYPEOF(x));
  }

  /* An object with at most one reference is reachable along one path
     only, so it is written inline, and costs no table entry or id. The
     object that was asked for can be the exception: see
     rws_write_object(). */
  bool shared = force_shared || always_shared(kind) || rws_maybe_shared(x) || x == w->root_object;

  /* The other exception is an element of a list that is gone through
     twice, as the list and as a wrapper around it, where one of the two is
     reached from inside the other: see below. Nothing tells of that
     beforehand but the list having a second reference, which most lists
     have without a wrapper, so the element is written twice. That costs
     its bytes, and what is read no longer shares it; giving every element
     of every such list an id costs more. An element that is given an id
     whatever its references, as a wrapper that shares its data is below,
     must be found the second time. */
  bool shares_data = wrapped != NULL && rws_maybe_shared(wrapped);
  bool looked_up = shared || shares_data;
  if (looked_up) {
    uint32_t id;
    if (rws_table_get(object_table(w), x, &id)) {
      rws_put_u8(w, RWS_REF);
      rws_put_varint(w, id);
      return true;
    }
  }

  /* Such a wrapper and the vector inside it keep sharing their data, which
     is written with whichever of the two comes first. The other is then
     RWS_SAME_DATA, so the attributes of the vector inside are written only
     if it is reached itself. */
  rws_table* data_written = w->in_constant ? &w->constant_data : &w->data_written;
  uint32_t data_id;
  bool same_data = false;
  if (shares_data) {
    /* A list has to be all written first, which is when it is put with
       the data that is written. A reader whose R has no wrappers for
       lists copies the list, and would have the elements read so far. */
    same_data = (kind != RWS_LIST && rws_table_get(object_table(w), wrapped, &data_id))
      || rws_table_get(data_written, wrapped, &data_id);
  } else if (shared && data_written->count > 0 && is_wrapped_kind(kind)) {
    same_data = rws_table_get(data_written, x, &data_id);
  }

  uint8_t tag = kind;
  if (same_data)
    tag = RWS_SAME_DATA;

  /* the vector inside may be reached later */
  bool lend_data = shares_data && !same_data;
  if (lend_data)
    shared = true;

  R_CheckStack();

  if (shared)
    tag |= RWS_FLAG_SHARED;
  if (rws_has_attributes(x))
    tag |= RWS_FLAG_ATTR;
  if (Rf_isS4(x))
    tag |= RWS_FLAG_S4;

  if (same_data) {
    rws_put_u8(w, tag);
    rws_put_varint(w, data_id);
    if (shared)
      register_object(w, x);
    if (tag & RWS_FLAG_ATTR)
      write_attributes(w, x);
    return looked_up;
  }

  SEXP elements = wrapped != NULL ? wrapped : x;

  switch (kind) {
  case RWS_SYMBOL:
    rws_put_u8(w, RWS_SYMBOL | RWS_FLAG_SHARED);
    register_object(w, x);
    write_string(w, PRINTNAME(x));
    break;
  case RWS_LGL:
  case RWS_INT:
    write_atomic(w, x, elements, tag, sizeof(int), sizeof(int));
    break;
  case RWS_REAL:
    write_atomic(w, x, elements, tag, sizeof(double), sizeof(double));
    break;
  case RWS_CPLX:
    /* a complex number is two doubles */
    write_atomic(w, x, elements, tag, sizeof(Rcomplex), sizeof(double));
    break;
  case RWS_RAW:
    write_atomic(w, x, elements, tag, 1, 1);
    break;
  case RWS_STR:
    write_character(w, x, elements, tag);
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

  /* Not before everything under the wrapper is written. Its own
     attributes can lead to the vector inside, which would then be read
     as a wrapper around the vector it is an attribute of. R makes no
     such loop, and its .Internal(inspect()) does not come back from
     one. That vector is written whole instead. */
  SEXP written = lend_data ? wrapped : NULL;

  /* a list that is all written is there for a wrapper around it */
  if (kind == RWS_LIST && wrapped == NULL && shared)
    written = x;

  if (written != NULL) {
    uint32_t id;
    if (!rws_table_get(object_table(w), x, &id))
      Rf_error("rws: internal error: a vector was written without an id");

    bool inserted;
    *rws_table_insert(data_written, written, &inserted) = id;
  }

  return looked_up;
}

/* ---- entry points ---- */

void rws_write_header(rws_writer* w, uint8_t content, bool compress)
{
  uint8_t header[RWS_HEADER_SIZE];
  memcpy(header, RWS_MAGIC, RWS_MAGIC_SIZE);
  header[RWS_MAGIC_SIZE] = content;

  uint32_t version = RWS_FORMAT_VERSION;
  memcpy(header + RWS_MAGIC_SIZE + 1, &version, sizeof(version));

  char encoding[RWS_ENCODING_MAX + 1];
  rws_native_encoding(encoding, sizeof(encoding));
  size_t encoding_size = strlen(encoding);

  uint8_t flags = 0;
  if (compress)
    flags |= RWS_HEADER_BLOCKS;
  if (encoding_size > 0)
    flags |= RWS_HEADER_ENCODING;
  header[RWS_MAGIC_SIZE + 5] = flags;

  rws_put_bytes(w, header, sizeof(header));
  if (encoding_size > 0) {
    rws_put_u8(w, (uint8_t) encoding_size);
    rws_put_bytes(w, encoding, encoding_size);
  }

  if (compress)
    rws_writer_start_blocks(w);
}

void rws_write_object(rws_writer* w, SEXP object)
{
  /* The caller's reference is not one R counts, so a cycle can lead back
     to the object even when it looks unshared. */
  w->root_object = object;
  write_item(w, object, true);
}
