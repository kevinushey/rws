/* Glue between the rws library and the R package; not part of the library. */

#include <locale.h>
#include <stdlib.h>

#include <Rinternals.h>
#include <R_ext/Altrep.h>
#include <R_ext/Rdynload.h>

#include "rws.h"
#include "rws-internal.h"

static const char* as_path(SEXP path)
{
  if (TYPEOF(path) != STRSXP || XLENGTH(path) != 1 || STRING_ELT(path, 0) == NA_STRING)
    Rf_error("'file' must be a single string");

  return Rf_translateChar(STRING_ELT(path, 0));
}

static rws_compression as_compression(SEXP compress)
{
  if (TYPEOF(compress) == LGLSXP && XLENGTH(compress) == 1 && LOGICAL(compress)[0] != NA_LOGICAL)
    return LOGICAL(compress)[0] ? RWS_BALANCED : RWS_NONE;

  if (TYPEOF(compress) == STRSXP && XLENGTH(compress) == 1 && STRING_ELT(compress, 0) != NA_STRING) {
    const char* mode = CHAR(STRING_ELT(compress, 0));
    if (strcmp(mode, "none") == 0)
      return RWS_NONE;
    if (strcmp(mode, "fast") == 0)
      return RWS_FAST;
    if (strcmp(mode, "balanced") == 0)
      return RWS_BALANCED;
    if (strcmp(mode, "compact") == 0)
      return RWS_COMPACT;
  }

  Rf_error("'compress' must be TRUE or FALSE or one of 'none', 'fast', 'balanced', 'compact'");
}

static SEXP r_rws_save(SEXP env, SEXP path, SEXP compress)
{
  return rws_write_to(env, as_path(path), RWS_CONTENT_WORKSPACE, as_compression(compress));
}

static SEXP r_rws_load(SEXP path, SEXP env)
{
  return rws_load(as_path(path), env);
}

static SEXP r_rws_write(SEXP object, SEXP path, SEXP compress)
{
  return rws_write_to(object, as_path(path), RWS_CONTENT_OBJECT, as_compression(compress));
}

static SEXP r_rws_read(SEXP path)
{
  return rws_read(as_path(path));
}

static SEXP r_rws_serialize(SEXP object, SEXP compress)
{
  return rws_write_to(object, NULL, RWS_CONTENT_OBJECT, as_compression(compress));
}

static SEXP r_rws_unserialize(SEXP bytes)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");

  return rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes));
}

/* ---- helpers for the package's tests ---- */

static SEXP r_rws_same_object(SEXP x, SEXP y)
{
  return Rf_ScalarLogical(x == y);
}

static SEXP r_rws_maybe_shared(SEXP x)
{
  return Rf_ScalarLogical(rws_known_shared(x));
}

/* Whether 'name' is bound to a promise in 'x' and to that same promise in 'y'. */
static SEXP r_rws_same_promise(SEXP name, SEXP x, SEXP y)
{
  SEXP sym = Rf_installTrChar(STRING_ELT(name, 0));
  SEXP promise = rws_binding_promise(sym, x);

  return Rf_ScalarLogical(promise != NULL && promise == rws_binding_promise(sym, y));
}

static SEXP r_rws_is_altrep(SEXP x)
{
  return Rf_ScalarLogical(ALTREP(x));
}

static SEXP r_rws_altrep_data1(SEXP x)
{
  return ALTREP(x) ? R_altrep_data1(x) : R_NilValue;
}

static SEXP r_rws_new_extptr(SEXP tag, SEXP prot)
{
  static int target;
  return R_MakeExternalPtr(&target, tag, prot);
}

static SEXP r_rws_extptr_is_null(SEXP x)
{
  return Rf_ScalarLogical(R_ExternalPtrAddr(x) == NULL);
}

static SEXP r_rws_new_weakref(SEXP key, SEXP value)
{
  return R_MakeWeakRef(key, value, R_NilValue, FALSE);
}

static SEXP r_rws_cons(SEXP car, SEXP cdr, SEXP call)
{
  return Rf_asLogical(call) ? Rf_lcons(car, cdr) : Rf_cons(car, cdr);
}

static SEXP r_rws_cdr(SEXP x)
{
  return CDR(x);
}

/* Whether this build packs doubles as decimals, and reads those that are. */
static SEXP r_rws_exact_division(void)
{
  return Rf_ScalarLogical(RWS_EXACT_DIVISION);
}

/* An object of type "object" without the S4 bit, as S7 creates. */
static SEXP r_rws_bare_object(void)
{
  return Rf_asS4(Rf_allocS4Object(), FALSE, 0);
}

/*
 * An ALTREP integer vector that has R's serialization write an environment
 * with a copy of its elements in it. Both are made each time they are asked
 * for, and nothing refers to them once they have been written.
 */
static R_altrep_class_t fresh_state_class;

static SEXP fresh_state_serialized_state(SEXP x)
{
  SEXP env = PROTECT(rws_new_env(R_EmptyEnv, false, 0));
  SEXP value = PROTECT(Rf_duplicate(R_altrep_data1(x)));
  Rf_defineVar(Rf_install("value"), value, env);
  UNPROTECT(2);

  return env;
}

static SEXP fresh_state_unserialize(SEXP class, SEXP state)
{
  rws_binding binding;
  rws_get_binding(Rf_install("value"), state, &binding);

  return R_new_altrep(fresh_state_class, binding.value, R_NilValue);
}

static R_xlen_t fresh_state_length(SEXP x)
{
  return XLENGTH(R_altrep_data1(x));
}

static void* fresh_state_dataptr(SEXP x, Rboolean writeable)
{
  return INTEGER(R_altrep_data1(x));
}

static const void* fresh_state_dataptr_or_null(SEXP x)
{
  return INTEGER(R_altrep_data1(x));
}

static int fresh_state_elt(SEXP x, R_xlen_t i)
{
  return INTEGER(R_altrep_data1(x))[i];
}

static void init_fresh_state_class(DllInfo* dll)
{
  fresh_state_class = R_make_altinteger_class("fresh_state", "rws", dll);

  R_set_altrep_Serialized_state_method(fresh_state_class, fresh_state_serialized_state);
  R_set_altrep_Unserialize_method(fresh_state_class, fresh_state_unserialize);
  R_set_altrep_Length_method(fresh_state_class, fresh_state_length);
  R_set_altvec_Dataptr_method(fresh_state_class, fresh_state_dataptr);
  R_set_altvec_Dataptr_or_null_method(fresh_state_class, fresh_state_dataptr_or_null);
  R_set_altinteger_Elt_method(fresh_state_class, fresh_state_elt);
}

static SEXP r_rws_fresh_state(SEXP x)
{
  if (TYPEOF(x) != INTSXP)
    Rf_error("'x' must be an integer vector");

  return R_new_altrep(fresh_state_class, x, R_NilValue);
}

typedef struct borrowed_call {
  rws_writer writer;
  SEXP object;
  double size;
} borrowed_call;

static SEXP borrowed_body(void* data)
{
  borrowed_call* call = data;
  rws_writer* w = &call->writer;

  rws_writer_open_memory(w);
  rws_write_header(w, RWS_CONTENT_OBJECT);
  rws_write_object(w, call->object);
  call->size = (double) w->borrowed_size;
  if (w->stats != NULL) {
    rws_put_u8(w, RWS_END);
    rws_writer_flush(w, 1);
  }

  return R_NilValue;
}

static void borrowed_cleanup(void* data, Rboolean jump)
{
  borrowed_call* call = data;
  rws_writer_close(&call->writer);
}

/* How many of the bytes that rws_serialize() makes of an object it leaves
   in the object's vectors until the end; see rws_put_payload(). */
static SEXP r_rws_borrowed_size(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  call.writer.compression = as_compression(compress);

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  return Rf_ScalarReal(call.size);
}

/* A separate, untimed run of the compressed memory writer. */
static SEXP r_rws_diagnostics(SEXP object)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  rws_diagnostics stats = { 0 };
  call.writer.stats = &stats;
  call.object = object;
  call.writer.compression = RWS_BALANCED;
  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);

  static const char* names[] = {
    "metadata",
    "numeric",
    "character",
    "native",
    "raw",
    "mixed",
    "stored_bytes",
    "plain_bytes",
    "shuffled_bytes",
    "packed_bytes",
    "repacked_bytes",
    "palette_bytes",
    "xor64_bytes",
    "delta_bytes",
    "patches_bytes",
    "predict_bytes",
    "column_bytes",
    "stored_blocks",
    "plain_blocks",
    "shuffled_blocks",
    "packed_blocks",
    "repacked_blocks",
    "palette_blocks",
    "xor64_blocks",
    "delta_blocks",
    "patches_blocks",
    "predict_blocks",
    "column_blocks",
    "grouped",
    "linear",
    "radix",
    "adjacent",
    "stride",
    "difference",
    "lookup",
    "pack_width",
    "pack_precision",
    "pack_exceptions",
    "pack_skipped",
    "pack_lost",
    "decimal_plans",
    "dict_short",
    "dict_periodic",
    "dict_limit",
    "dict_single",
    "dict_cost",
    "dict_used",
    "dict_chunked",
    "dict_index_estimate",
    "dict_reference_estimate",
  };
  SEXP result = PROTECT(Rf_allocVector(REALSXP, RWS_STAT_COUNT));
  SEXP labels = PROTECT(Rf_allocVector(STRSXP, RWS_STAT_COUNT));
  for (int i = 0; i < RWS_STAT_COUNT; i++) {
    REAL(result)[i] = stats.values[i];
    SET_STRING_ELT(labels, i, Rf_mkChar(names[i]));
  }
  Rf_setAttrib(result, R_NamesSymbol, labels);
  UNPROTECT(2);
  return result;
}

/*
 * The bytes of 'bytes' from 'source_offset' on, shuffled as elements of
 * 'width' bytes, or put back from that. They are written 'dest_offset'
 * bytes into the result, so that a test chooses how what is read and what
 * is written are aligned, and the result has RWS_TEST_GUARD more bytes
 * after them: what surrounds them tells whether anything else was written.
 */
#define RWS_TEST_GUARD 16

static SEXP r_rws_shuffle(SEXP bytes, SEXP source_offset, SEXP dest_offset, SEXP width, SEXP unshuffle)
{
  size_t skipped = (size_t) Rf_asInteger(source_offset);
  size_t before = (size_t) Rf_asInteger(dest_offset);
  size_t n = (size_t) XLENGTH(bytes) - skipped;

  SEXP result = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) (before + n + RWS_TEST_GUARD)));
  memset(RAW(result), 0xa5, (size_t) XLENGTH(result));

  if (Rf_asLogical(unshuffle))
    rws_unshuffle(RAW(bytes) + skipped, RAW(result) + before, n, (unsigned) Rf_asInteger(width));
  else
    rws_shuffle(RAW(bytes) + skipped, RAW(result) + before, n, (unsigned) Rf_asInteger(width));

  UNPROTECT(1);
  return result;
}

/* How the library packs the integers of 'x', which it has to be able to. */
static rws_packing integer_packing(SEXP x)
{
  if (TYPEOF(x) != INTSXP)
    Rf_error("'x' must be an integer vector");

  rws_packing packing;
  if (!rws_pack_plan(INTEGER(x), 4 * (size_t) XLENGTH(x), 4, &packing, NULL))
    Rf_error("'x' cannot be packed");

  return packing;
}

/*
 * The integers of 'x', packed. As with r_rws_shuffle(), the bytes are
 * written 'dest_offset' bytes into the result and have RWS_TEST_GUARD more
 * after them.
 */
static SEXP r_rws_pack(SEXP x, SEXP dest_offset)
{
  rws_packing packing = integer_packing(x);
  size_t count = (size_t) XLENGTH(x);
  size_t before = (size_t) Rf_asInteger(dest_offset);
  size_t size = rws_packed_size(count, packing.bits);

  SEXP result = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) (before + size + RWS_TEST_GUARD)));
  memset(RAW(result), 0xa5, (size_t) XLENGTH(result));

  uint32_t* codes = (uint32_t*) R_alloc(count + 1, sizeof(uint32_t));
  rws_pack(INTEGER(x), 4 * count, 4, &packing, NULL, codes, RAW(result) + before);

  UNPROTECT(1);
  return result;
}

/*
 * The integers that 'packed' holds if it was packed the way 'like' would
 * be, which also says how many there are. The bytes are read from
 * 'source_offset' bytes into an allocation, and what an unpacker may read
 * after them is not zero, as nothing may depend on it.
 */
static SEXP r_rws_unpack(SEXP packed, SEXP like, SEXP source_offset)
{
  rws_packing packing = integer_packing(like);
  size_t count = (size_t) XLENGTH(like);
  size_t skipped = (size_t) Rf_asInteger(source_offset);
  size_t size = rws_packed_size(count, packing.bits);

  if (TYPEOF(packed) != RAWSXP || (size_t) XLENGTH(packed) != size)
    Rf_error("'packed' is not what 'like' packs into");

  uint8_t* source = (uint8_t*) R_alloc(skipped + size + RWS_PACK_SLACK, 1);
  memset(source, 0xa5, skipped + size + RWS_PACK_SLACK);
  memcpy(source + skipped, RAW(packed), size);

  SEXP result = PROTECT(Rf_allocVector(INTSXP, (R_xlen_t) count));
  uint32_t* codes = (uint32_t*) R_alloc(count + 1, sizeof(uint32_t));
  rws_unpack(source + skipped, 4 * count, 4, &packing, codes, (uint8_t*) INTEGER(result));

  UNPROTECT(1);
  return result;
}

/* The name of the native encoding as the library gives it to a caller with
   room for 'size' bytes. */
static SEXP r_rws_native_encoding(SEXP size)
{
  int room = Rf_asInteger(size);
  if (room < 1 || room > RWS_ENCODING_MAX + 1)
    Rf_error("'size' must be from 1 to %d", RWS_ENCODING_MAX + 1);

  char name[RWS_ENCODING_MAX + 1];
  rws_native_encoding(name, (size_t) room);

  return Rf_mkString(name);
}

/*
 * Change the locale that says what characters are the way a C library or
 * a program that embeds R does: R is not told, and goes by the locale
 * before until Sys.setlocale() is next called. Returns whether there is
 * such a locale.
 */
static SEXP r_rws_c_setlocale(SEXP name)
{
  return Rf_ScalarLogical(setlocale(LC_CTYPE, CHAR(STRING_ELT(name, 0))) != NULL);
}

/*
 * The frame that Zstandard makes of 'bytes', or the frame that holds them
 * as they are if 'raw' says so, which is no bytes where the library writes
 * no such frame.
 */
static SEXP r_rws_zstd_frame(SEXP bytes, SEXP raw)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");

  size_t n = (size_t) XLENGTH(bytes);
  size_t bound = rws_zstd_bound(n);
  uint8_t* frame = (uint8_t*) R_alloc(bound, 1);

  size_t size;
  if (Rf_asLogical(raw)) {
    size = rws_zstd_raw_frame(RAW(bytes), n, frame, bound);
  } else {
    rws_zstd_encoder* encoder = rws_zstd_encoder_create();
    if (encoder == NULL)
      Rf_error("rws: cannot allocate memory");

    size = rws_zstd_compress(encoder, RAW(bytes), n, frame, bound);
    rws_zstd_encoder_free(encoder);
  }

  SEXP result = Rf_allocVector(RAWSXP, (R_xlen_t) size);
  memcpy(RAW(result), frame, size);
  return result;
}

/* The writer indexes native addresses because xml2 can give the same
   node several external pointers. The reader indexes saved positions.
   Neither key becomes a permanent R symbol. */
static uint64_t xml_key(SEXP key)
{
  if (TYPEOF(key) == EXTPTRSXP)
    return (uintptr_t) R_ExternalPtrAddr(key);

  if ((TYPEOF(key) == INTSXP || TYPEOF(key) == REALSXP) && XLENGTH(key) == 1) {
    double pos = Rf_asReal(key);
    if (pos > 0 && pos <= R_XLEN_T_MAX && pos == (R_xlen_t) pos)
      return (uint64_t) pos;
  }
  Rf_error("rws: invalid xml2 index key");
}

static R_xlen_t xml_slot(SEXP slots, SEXP key)
{
  uint64_t id = xml_key(key);
  R_xlen_t n = XLENGTH(slots);
  uint64_t hash = id * UINT64_C(0x9E3779B97F4A7C15);
  R_xlen_t i = (R_xlen_t) ((hash >> 16) % n);
  for (R_xlen_t count = 0; count < n; count++) {
    SEXP entry = VECTOR_ELT(slots, i);
    if (entry == R_NilValue)
      return i;
    if (TYPEOF(entry) != LISTSXP)
      Rf_error("rws: invalid xml2 entry");
    if (xml_key(CAR(entry)) == id)
      return i;
    if (++i == n)
      i = 0;
  }
  Rf_error("rws: full xml2 index");
}

/* The private two-element list holds the slots and the entry count.
   NULL looks up an entry. A non-NULL value supplies a missing entry. */
static SEXP r_rws_xml_lookup(SEXP index, SEXP key, SEXP value)
{
  if (TYPEOF(index) != VECSXP || XLENGTH(index) != 2)
    Rf_error("rws: invalid xml2 index");
  SEXP slots = VECTOR_ELT(index, 0);
  if (TYPEOF(slots) != VECSXP || XLENGTH(slots) == 0)
    Rf_error("rws: invalid xml2 index");

  R_xlen_t pos = xml_slot(slots, key);
  SEXP entry = VECTOR_ELT(slots, pos);
  if (entry != R_NilValue)
    return CDR(entry);
  if (value == R_NilValue)
    return R_NilValue;

  R_xlen_t n = XLENGTH(slots);
  double used = Rf_asReal(VECTOR_ELT(index, 1));
  if (used * 2 >= n) {
    SEXP grown = PROTECT(Rf_allocVector(VECSXP, 2 * n));
    for (R_xlen_t i = 0; i < n; i++) {
      SEXP old = VECTOR_ELT(slots, i);
      if (old != R_NilValue)
        SET_VECTOR_ELT(grown, xml_slot(grown, CAR(old)), old);
    }
    SET_VECTOR_ELT(index, 0, grown);
    UNPROTECT(1);
    slots = grown;
    pos = xml_slot(slots, key);
  }

  SET_VECTOR_ELT(slots, pos, Rf_cons(key, value));
  SET_VECTOR_ELT(index, 1, Rf_ScalarReal(used + 1));
  return value;
}

/* xml2 keeps the node and its owner in a pair of external pointers.
   The destination is a fresh node made by our reader. Replacing its
   fields keeps all earlier references to that list in sync. */
static SEXP r_rws_link_xml_node(SEXP dest, SEXP src)
{
  if (TYPEOF(dest) != VECSXP || XLENGTH(dest) != 2 ||
      TYPEOF(src) != VECSXP || XLENGTH(src) != 2 ||
      !Rf_inherits(dest, "xml_node") || !Rf_inherits(src, "xml_node"))
    Rf_error("rws: unexpected xml2 node representation");

  for (int i = 0; i < 2; i++) {
    if (TYPEOF(VECTOR_ELT(dest, i)) != EXTPTRSXP || TYPEOF(VECTOR_ELT(src, i)) != EXTPTRSXP)
      Rf_error("rws: unexpected xml2 node handle");
  }
  SET_VECTOR_ELT(dest, 0, VECTOR_ELT(src, 0));
  SET_VECTOR_ELT(dest, 1, VECTOR_ELT(src, 1));
  return R_NilValue;
}

static const R_CallMethodDef call_methods[] = {
  { "r_rws_xml_lookup", (DL_FUNC) &r_rws_xml_lookup, 3 },
  { "r_rws_link_xml_node", (DL_FUNC) &r_rws_link_xml_node, 2 },
  { "r_rws_save", (DL_FUNC) &r_rws_save, 3 },
  { "r_rws_load", (DL_FUNC) &r_rws_load, 2 },
  { "r_rws_write", (DL_FUNC) &r_rws_write, 3 },
  { "r_rws_read", (DL_FUNC) &r_rws_read, 1 },
  { "r_rws_serialize", (DL_FUNC) &r_rws_serialize, 2 },
  { "r_rws_unserialize", (DL_FUNC) &r_rws_unserialize, 1 },
  { "r_rws_same_object", (DL_FUNC) &r_rws_same_object, 2 },
  { "r_rws_maybe_shared", (DL_FUNC) &r_rws_maybe_shared, 1 },
  { "r_rws_same_promise", (DL_FUNC) &r_rws_same_promise, 3 },
  { "r_rws_is_altrep", (DL_FUNC) &r_rws_is_altrep, 1 },
  { "r_rws_altrep_data1", (DL_FUNC) &r_rws_altrep_data1, 1 },
  { "r_rws_new_extptr", (DL_FUNC) &r_rws_new_extptr, 2 },
  { "r_rws_extptr_is_null", (DL_FUNC) &r_rws_extptr_is_null, 1 },
  { "r_rws_new_weakref", (DL_FUNC) &r_rws_new_weakref, 2 },
  { "r_rws_cons", (DL_FUNC) &r_rws_cons, 3 },
  { "r_rws_cdr", (DL_FUNC) &r_rws_cdr, 1 },
  { "r_rws_exact_division", (DL_FUNC) &r_rws_exact_division, 0 },
  { "r_rws_bare_object", (DL_FUNC) &r_rws_bare_object, 0 },
  { "r_rws_fresh_state", (DL_FUNC) &r_rws_fresh_state, 1 },
  { "r_rws_diagnostics", (DL_FUNC) &r_rws_diagnostics, 1 },
  { "r_rws_borrowed_size", (DL_FUNC) &r_rws_borrowed_size, 2 },
  { "r_rws_shuffle", (DL_FUNC) &r_rws_shuffle, 5 },
  { "r_rws_pack", (DL_FUNC) &r_rws_pack, 2 },
  { "r_rws_unpack", (DL_FUNC) &r_rws_unpack, 3 },
  { "r_rws_zstd_frame", (DL_FUNC) &r_rws_zstd_frame, 2 },
  { "r_rws_native_encoding", (DL_FUNC) &r_rws_native_encoding, 1 },
  { "r_rws_c_setlocale", (DL_FUNC) &r_rws_c_setlocale, 1 },
  { NULL, NULL, 0 }
};

void R_init_rws(DllInfo* dll)
{
  R_registerRoutines(dll, NULL, call_methods, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);

  rws_init();
  init_fresh_state_class(dll);
}
