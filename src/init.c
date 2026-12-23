/* Glue between the rws library and the R package; not part of the library. */

#include <locale.h>
#include <stdlib.h>

#include <Rinternals.h>
#include <R_ext/Altrep.h>
#include <R_ext/Rdynload.h>
#include <R_ext/Visibility.h>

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

static bool as_flag(SEXP value, const char* name)
{
  if (TYPEOF(value) != LGLSXP || XLENGTH(value) != 1 || LOGICAL(value)[0] == NA_LOGICAL)
    Rf_error("'%s' must be TRUE or FALSE", name);

  return LOGICAL(value)[0] != 0;
}

static unsigned write_flags(SEXP wrap)
{
  return as_flag(wrap, "wrap") ? 0 : RWS_NO_WRAP;
}

static rws_read_options read_options(SEXP unwrap)
{
  rws_read_options options = RWS_READ_OPTIONS_INIT;
  options.flags = as_flag(unwrap, "unwrap") ? 0 : RWS_NO_UNWRAP;
  return options;
}

static SEXP r_rws_save(SEXP env, SEXP path, SEXP compress, SEXP force, SEXP wrap)
{
  bool evaluate = as_flag(force, "force");
  rws_save_to(env, as_path(path), as_compression(compress), true, evaluate, write_flags(wrap), NULL);
  return R_NilValue;
}

static SEXP r_rws_load(SEXP path, SEXP env, SEXP unwrap)
{
  rws_read_options options = read_options(unwrap);
  return rws_load(as_path(path), env, &options);
}

static SEXP r_rws_write(SEXP object, SEXP path, SEXP compress, SEXP wrap)
{
  return rws_write_to(object, as_path(path), as_compression(compress), true, write_flags(wrap), NULL);
}

static SEXP r_rws_read(SEXP path, SEXP unwrap)
{
  rws_read_options options = read_options(unwrap);
  return rws_read(as_path(path), &options);
}

static SEXP r_rws_serialize(SEXP object, SEXP compress, SEXP wrap)
{
  return rws_write_to(object, NULL, as_compression(compress), false, write_flags(wrap), NULL);
}

/* The versions are integers here: rws_info() in R gives them R's classes. */
static SEXP r_rws_info(SEXP path)
{
  rws_file_info info = RWS_FILE_INFO_INIT;
  rws_info(as_path(path), &info);

  const char* names[] = { "content", "format", "compressed", "rws_version", "r_version", "encoding", "" };
  SEXP result = PROTECT(Rf_mkNamed(VECSXP, names));
  SET_VECTOR_ELT(result, 0, Rf_mkString(info.content == RWS_INFO_WORKSPACE ? "workspace" : "object"));
  SET_VECTOR_ELT(result, 1, Rf_ScalarInteger(info.format));
  SET_VECTOR_ELT(result, 2, Rf_ScalarLogical(info.compressed != 0));

  SEXP rws_version = Rf_allocVector(INTSXP, 3);
  SET_VECTOR_ELT(result, 3, rws_version);
  SEXP r_version = Rf_allocVector(INTSXP, 3);
  SET_VECTOR_ELT(result, 4, r_version);
  for (int i = 0; i < 3; i++) {
    INTEGER(rws_version)[i] = info.rws_version[i];
    INTEGER(r_version)[i] = info.r_version[i];
  }

  SET_VECTOR_ELT(result, 5, info.encoding[0] != '\0' ? Rf_mkString(info.encoding) : Rf_ScalarString(NA_STRING));

  UNPROTECT(1);
  return result;
}

static SEXP r_rws_unserialize(SEXP bytes, SEXP unwrap)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");

  rws_read_options options = read_options(unwrap);
  return rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), &options);
}

/* ---- wrappers: see R/wrappers.R ---- */

static SEXP r_rws_wrappers(void)
{
  SEXP user = PROTECT(rws_user_wrappers());
  SEXP namespaces = PROTECT(rws_loaded_namespaces());
  SEXP wrappers = rws_collect_wrappers(R_NilValue, user, namespaces);
  UNPROTECT(2);

  /* rws 0.3.0 asks for the length, which NULL has none of in C */
  return wrappers != R_NilValue ? wrappers : Rf_allocVector(VECSXP, 0);
}

static SEXP r_rws_find_unwrap(SEXP class, SEXP package)
{
  return rws_find_unwrap(STRING_ELT(class, 0), STRING_ELT(package, 0));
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

static SEXP r_rws_car(SEXP x)
{
  return TYPEOF(x) == LISTSXP ? CAR(x) : R_NilValue;
}

static SEXP r_rws_force_strings(SEXP x)
{
  if (TYPEOF(x) != STRSXP)
    Rf_error("'x' must be a character vector");

  (void) DATAPTR_RO(x);
  return R_NilValue;
}

static SEXP r_rws_cdr(SEXP x)
{
  return CDR(x);
}

/* The compatibility suite compares these bits with the union of the
   required features in the frozen version 1 files. */
static SEXP r_rws_format_features(void)
{
  rws_features features = RWS_KNOWN_FEATURES;
  SEXP bytes = Rf_allocVector(RAWSXP, RWS_BITMAP_BYTES);
  memcpy(RAW(bytes), &features, RWS_BITMAP_BYTES);
  return bytes;
}

/* The digest that a stream of these bytes would end with, so that tests can
   change a stream, or make one, and still reach the decoder. The header
   ends after the bitmap whose length the bytes give. */
static SEXP r_rws_digest(SEXP bytes)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");

  size_t size = (size_t) XLENGTH(bytes);
  size_t header_size = size > RWS_LENGTH_OFFSET ? (size_t) RWS_BITMAP_OFFSET + RAW(bytes)[RWS_LENGTH_OFFSET] : size;
  if (header_size > size)
    header_size = size;

  uint64_t digest = rws_hash_stream(RAW(bytes), size, header_size);
  SEXP out = Rf_allocVector(RAWSXP, sizeof(digest));
  memcpy(RAW(out), &digest, sizeof(digest));
  return out;
}

/* The hash that ends a replayed QR matrix of these doubles, so that tests
   can make one: see src/rws-qr.c. */
static SEXP r_rws_qr_hash(SEXP x)
{
  if (TYPEOF(x) != REALSXP)
    Rf_error("'x' must be a double vector");

  uint64_t hash = rws_hash_bytes(REAL(x), (size_t) XLENGTH(x) * sizeof(double));
  SEXP out = Rf_allocVector(RAWSXP, sizeof(hash));
  memcpy(RAW(out), &hash, sizeof(hash));
  return out;
}

/* Whether this build packs doubles as decimals, and reads those that are. */
static SEXP r_rws_exact_division(void)
{
  return Rf_ScalarLogical(RWS_EXACT_DIVISION);
}

/* Whether this build replays QR matrices whose steps round twice, and
   those whose steps round once, and reads those that are. */
static SEXP r_rws_qr_exact(void)
{
  SEXP exact = Rf_allocVector(LGLSXP, 2);
  LOGICAL(exact)[0] = rws_qr_exact(false);
  LOGICAL(exact)[1] = rws_qr_exact(true);
  return exact;
}

/* Sets the machine that the fused steps of a replay are computed as on: 0
   this one, 1 one whose processor has no FMA instructions, 2 one whose
   fma() rounds twice, 3 one whose loops of four steps round the other way.
   Returns what it was. */
static SEXP r_rws_qr_test_machine(SEXP machine)
{
  int value = Rf_asInteger(machine);
  if (value < RWS_QR_THIS_MACHINE || value > RWS_QR_FOUR_ROUND_OTHERWISE)
    Rf_error("'machine' must be 0, 1, 2 or 3");

  return Rf_ScalarInteger((int) rws_qr_test_machine((rws_qr_machine) value));
}

/* fma(x, y, z) of each element, as the fused steps of a replay compute it. */
static SEXP r_rws_qr_fma(SEXP x, SEXP y, SEXP z)
{
  if (TYPEOF(x) != REALSXP || TYPEOF(y) != REALSXP || TYPEOF(z) != REALSXP ||
      XLENGTH(y) != XLENGTH(x) || XLENGTH(z) != XLENGTH(x))
    Rf_error("'x', 'y' and 'z' must be double vectors of one length");

  SEXP out = PROTECT(Rf_allocVector(REALSXP, XLENGTH(x)));
  rws_qr_fma(REAL(x), REAL(y), REAL(z), REAL(out), (size_t) XLENGTH(x));
  UNPROTECT(1);
  return out;
}

/* The names of the internals of R's that rws can do without. */
static SEXP r_rws_optional_internals(void)
{
  R_xlen_t n = 0;
  while (rws_optional_internal((size_t) n) != NULL)
    n++;

  SEXP names = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(names, i, Rf_mkChar(rws_optional_internal((size_t) i)));

  UNPROTECT(1);
  return names;
}

/* Hide each internal of 'names' from rws; which of them rws can do
   without under this R. */
static SEXP r_rws_hide_internals(SEXP names)
{
  R_xlen_t n = XLENGTH(names);
  SEXP hidden = PROTECT(Rf_allocVector(LGLSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    LOGICAL(hidden)[i] = rws_hide_internal(CHAR(STRING_ELT(names, i)));

  UNPROTECT(1);
  return hidden;
}

/* Give each internal of 'names' that r_rws_hide_internals() hid back to
   rws. */
static SEXP r_rws_restore_internals(SEXP names)
{
  for (R_xlen_t i = 0; i < XLENGTH(names); i++)
    rws_restore_internal(CHAR(STRING_ELT(names, i)));

  return R_NilValue;
}

typedef struct interrupted_call {
  SEXP object;
  SEXP compress;
  unsigned char suspended;
} interrupted_call;

static SEXP interrupted_body(void* data)
{
  interrupted_call* call = data;
  return rws_write_to(call->object, NULL, as_compression(call->compress), false, 0, NULL);
}

static void interrupted_cleanup(void* data, Rboolean jump)
{
  interrupted_call* call = data;
  *rws_r.interrupts_suspended = call->suspended;
  if (jump) {
    *rws_r.interrupts_pending = 0;
#ifdef _WIN32
    *rws_r.user_break = 0;
#endif
  }
}

/* rws_serialize() with an interrupt noted where front ends note one on
   this platform, and with R's interrupts suspended if 'suspend'. Returns
   the bytes and whether an interrupt is still noted, which it then
   clears, so that R takes none later. */
static SEXP r_rws_serialize_interrupted(SEXP object, SEXP compress, SEXP suspend)
{
#ifdef _WIN32
  volatile unsigned char* noted = rws_r.user_break;
#else
  volatile unsigned char* noted = rws_r.interrupts_pending;
#endif
  if (noted == NULL || rws_r.interrupts_pending == NULL || rws_r.interrupts_suspended == NULL)
    Rf_error("rws: R's interrupt flags are not known");

  interrupted_call call = { object, compress, *rws_r.interrupts_suspended };
  if (Rf_asLogical(suspend) == TRUE)
    *rws_r.interrupts_suspended = 1;
  *noted = 1;
  SEXP bytes = PROTECT(R_UnwindProtect(interrupted_body, &call, interrupted_cleanup, &call, NULL));

  bool left = *noted != 0 || *rws_r.interrupts_pending != 0;
  *noted = 0;
  *rws_r.interrupts_pending = 0;

  SEXP result = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(result, 0, bytes);
  SET_VECTOR_ELT(result, 1, Rf_ScalarLogical(left));
  UNPROTECT(2);
  return result;
}

/* Fails as an allocation in C does, for a wrapper method to call. */
static SEXP r_rws_no_memory(void)
{
  rws_no_memory("rws: cannot allocate %s", "memory for a test");
}

/* An object of type "object" without the S4 bit, as S7 creates. */
static SEXP r_rws_bare_object(void)
{
  return Rf_asS4(Rf_allocS4Object(), FALSE, 0);
}

/*
 * R's R_ObjectTable, the functions that find the variables of a
 * user-defined database. R_ext/Callbacks.h declares it up to R 4.5, and
 * R_ext/ObjectTable.h does from then on.
 */
typedef struct database_table database_table;
struct database_table {
  int type;
  char** cached_names;
  Rboolean active;
  Rboolean (*exists)(const char* name, Rboolean* can_cache, database_table* table);
  SEXP (*get)(const char* name, Rboolean* can_cache, database_table* table);
  int (*remove)(const char* name, database_table* table);
  SEXP (*assign)(const char* name, SEXP value, database_table* table);
  SEXP (*objects)(database_table* table);
  Rboolean (*can_cache)(const char* name, database_table* table);
  void (*on_detach)(database_table* table);
  void (*on_attach)(database_table* table);
  void* private_data;
};

static Rboolean database_exists(const char* name, Rboolean* can_cache, database_table* table)
{
  return FALSE;
}

static SEXP database_get(const char* name, Rboolean* can_cache, database_table* table)
{
  return rws_r.r_R_UnboundValue;
}

static int database_remove(const char* name, database_table* table)
{
  return 0;
}

static SEXP database_assign(const char* name, SEXP value, database_table* table)
{
  return value;
}

/* How often the database was asked for its variables, which attach() and
   detach() do, and a save that is refused does not. */
static int database_listings;

static SEXP database_objects(database_table* table)
{
  database_listings++;
  return Rf_allocVector(STRSXP, 0);
}

static SEXP r_rws_database_listings(void)
{
  return Rf_ScalarInteger(database_listings);
}

static Rboolean database_can_cache(const char* name, database_table* table)
{
  return FALSE;
}

/* What attach() makes a user-defined database of: one with no variables. */
static SEXP r_rws_database(void)
{
  static database_table table = {
    0,
    NULL,
    TRUE,
    database_exists,
    database_get,
    database_remove,
    database_assign,
    database_objects,
    database_can_cache,
    NULL,
    NULL,
    NULL
  };

  SEXP pointer = PROTECT(R_MakeExternalPtr(&table, R_NilValue, R_NilValue));
  Rf_setAttrib(pointer, R_ClassSymbol, Rf_mkString("UserDefinedDatabase"));
  UNPROTECT(1);
  return pointer;
}

/* Leave the variable 'name' of 'env' with a cell that holds no value, as
   only C code can. */
static SEXP r_rws_unbind_cell(SEXP env, SEXP name)
{
  SEXP sym = Rf_installTrChar(STRING_ELT(name, 0));
  SEXP cell = rws_binding_cell(sym, env, RWS_USE_FRAME_CELLS);
  if (cell == NULL)
    Rf_error("'%s' has no cell in 'env'", CHAR(PRINTNAME(sym)));

  SETCAR(cell, rws_r.r_R_UnboundValue);
  return R_NilValue;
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

/*
 * An ALTREP integer vector of no elements whose state is an environment.
 * Its Unserialize method sets element 100 of the doubles in the variable
 * 'value' to -1: what a package's method could do to a vector that a load
 * has made and hands to it.
 */
static R_altrep_class_t changing_state_class;

static SEXP changing_state_serialized_state(SEXP x)
{
  return R_altrep_data1(x);
}

static SEXP changing_state_unserialize(SEXP class, SEXP state)
{
  rws_binding binding;
  rws_get_binding(Rf_install("value"), state, &binding);
  if (TYPEOF(binding.value) != REALSXP || XLENGTH(binding.value) < 100)
    Rf_error("'value' must be at least 100 doubles");

  REAL(binding.value)[99] = -1;

  return R_new_altrep(changing_state_class, state, R_NilValue);
}

static R_xlen_t changing_state_length(SEXP x)
{
  return 0;
}

static void* changing_state_dataptr(SEXP x, Rboolean writeable)
{
  static int none;
  return &none;
}

static void init_changing_state_class(DllInfo* dll)
{
  changing_state_class = R_make_altinteger_class("changing_state", "rws", dll);

  R_set_altrep_Serialized_state_method(changing_state_class, changing_state_serialized_state);
  R_set_altrep_Unserialize_method(changing_state_class, changing_state_unserialize);
  R_set_altrep_Length_method(changing_state_class, changing_state_length);
  R_set_altvec_Dataptr_method(changing_state_class, changing_state_dataptr);
}

static SEXP r_rws_changing_state(SEXP env)
{
  if (TYPEOF(env) != ENVSXP)
    Rf_error("'env' must be an environment");

  return R_new_altrep(changing_state_class, env, R_NilValue);
}

typedef struct borrowed_call {
  rws_writer writer;
  SEXP object;
  double size;
  double copied;
  double tables[3];
} borrowed_call;

static SEXP borrowed_body(void* data)
{
  borrowed_call* call = data;
  rws_writer* w = &call->writer;

  rws_writer_open_memory(w);
  rws_write_header(w, RWS_CONTENT_OBJECT);
  rws_write_object(w, call->object);
  call->size = (double) w->borrowed_size;
  call->copied = (double) w->histories.copied;
  call->tables[0] = (double) w->table.count;
  call->tables[1] = (double) w->table.capacity;
  call->tables[2] = (double) w->pinned_strings.pins.capacity;
  if (w->stats != NULL) {
    rws_put_u8(w, RWS_END);
    rws_writer_flush(w, 1);
    w->stats->values[RWS_STAT_metadata] += RWS_DIGEST_SIZE;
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
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  return Rf_ScalarReal(call.size);
}

typedef struct replay_call {
  rws_writer writer;
  SEXP object;
} replay_call;

static SEXP replay_body(void* data)
{
  replay_call* call = data;
  rws_writer* w = &call->writer;

  rws_writer_open_memory(w);
  rws_write_header(w, RWS_CONTENT_OBJECT);
  rws_write_object(w, call->object);
  rws_put_u8(w, RWS_END);

  SEXP result = PROTECT(Rf_allocVector(VECSXP, 3));
  SET_VECTOR_ELT(result, 0, rws_writer_commit_memory(w));
  SET_VECTOR_ELT(result, 1, Rf_ScalarReal((double) w->measured.replayed));
  SET_VECTOR_ELT(result, 2, Rf_ScalarReal((double) w->unpolled));
  UNPROTECT(1);
  return result;
}

static void replay_cleanup(void* data, Rboolean jump)
{
  replay_call* call = data;
  rws_writer_close(&call->writer);
}

/* What rws_serialize() makes of an object, how many bytes of its vectors
   it wrote as the blocks that measuring them had made, and how many bytes
   it has written since it was last due to look for an interrupt. It keeps
   at most 'limit' bytes of blocks for a vector, or as many as
   rws_serialize() does if that is 0. A header takes more than one byte,
   so with a limit of 1 it makes every block again. */
static SEXP r_rws_replayed(SEXP object, SEXP compress, SEXP limit)
{
  replay_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  call.writer.measured.limit = (size_t) Rf_asReal(limit);
  rws_set_policy(&call.writer, as_compression(compress));
  return R_UnwindProtect(replay_body, &call, replay_cleanup, &call, NULL);
}

/* How many bytes of an object's vectors rws_serialize() copies to compare
   later vectors with, rather than leave them where they are until it is
   done; see rws_histories. */
static SEXP r_rws_history_copies(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  return Rf_ScalarReal(call.copied);
}

/* How many objects and strings have ids once an object is written, the
   slots of their table, and the room in the list of new strings. */
static SEXP r_rws_table_sizes(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  SEXP sizes = Rf_allocVector(REALSXP, 3);
  memcpy(REAL(sizes), call.tables, sizeof(call.tables));
  return sizes;
}

/* How many of 'keys' are in the vector they were read into. Each has a
   place of its own in 'lenders', taken by that vector; every other key is
   a copy. */
static double count_lent(const rws_source* keys, unsigned kept, SEXP lenders, bool* taken)
{
  double lent = 0;
  for (unsigned i = 0; i < kept; i++) {
    const rws_source* key = &keys[i];
    if (!key->lender) {
      if (key->copy == NULL)
        Rf_error("a key is neither a copy nor in a vector that is held");
      continue;
    }

    if (key->copy != NULL || key->lender > Rf_xlength(lenders) || taken[key->lender - 1])
      Rf_error("a key does not have a place of its own");
    taken[key->lender - 1] = true;

    SEXP vector = VECTOR_ELT(lenders, key->lender - 1);
    if (vector == R_NilValue || key->data != DATAPTR_RO(vector))
      Rf_error("a key points into a vector other than the one held for it");
    lent++;
  }

  return lent;
}

/* How many keys of the prediction history are still to be made from the
   vector they were read into, each with a place of its own as above. */
static double count_unconverted(const rws_key_history* history, SEXP lenders, bool* taken)
{
  double lent = 0;
  for (unsigned i = 0; i < RWS_KEY_COLUMNS; i++) {
    const rws_keys* key = &history->keys[i];
    if (!key->lender) {
      if (key->source != NULL)
        Rf_error("a prediction key is neither converted nor in a vector that is held");
      continue;
    }

    if (key->source == NULL || key->lender > Rf_xlength(lenders) || taken[key->lender - 1])
      Rf_error("a prediction key does not have a place of its own");
    taken[key->lender - 1] = true;

    SEXP vector = VECTOR_ELT(lenders, key->lender - 1);
    if (vector == R_NilValue || key->source != DATAPTR_RO(vector))
      Rf_error("a prediction key points into a vector other than the one held for it");
    lent++;
  }

  return lent;
}

typedef struct read_copies_call {
  rws_reader reader;
  SEXP bytes;
  double copied;
  double held;
} read_copies_call;

static SEXP read_copies_body(void* data)
{
  read_copies_call* call = data;
  rws_reader* r = &call->reader;

  rws_reader_open_memory(r, RAW(call->bytes), (size_t) XLENGTH(call->bytes));
  r->tables = PROTECT(Rf_allocVector(VECSXP, RWS_READER_TABLES));
  rws_reader_init_tables(r);
  if (rws_read_header(r) != RWS_CONTENT_OBJECT)
    Rf_error("'bytes' must hold a single object");

  PROTECT(rws_read_object(r));

  /* Before rws_read_end() lets go of them, and in the list itself: the
     reader forgets the list once it copies its keys. */
  SEXP lenders = VECTOR_ELT(r->tables, 4);
  bool taken[RWS_LENDERS] = { false };
  const rws_derived* h = r->histories.derived;
  if (h != NULL) {
    call->held += count_lent(h->keys, h->kept, lenders, taken);
    call->held += count_lent(h->mapped, h->mapped_kept, lenders, taken);
  }
  call->held += count_unconverted(&r->histories.lookup, lenders, taken);

  for (R_xlen_t i = 0; i < Rf_xlength(lenders); i++) {
    if ((VECTOR_ELT(lenders, i) != R_NilValue) != taken[i])
      Rf_error("a vector is held that no key points into");
  }

  rws_read_end(r);
  call->copied = (double) r->histories.copied;
  UNPROTECT(2);

  return R_NilValue;
}

static void read_copies_cleanup(void* data, Rboolean jump)
{
  read_copies_call* call = data;
  rws_reader_close(&call->reader);
}

/* How many bytes of the vectors it makes rws_unserialize() copies to decode
   later vectors with, rather than leave them where they are, and how many
   vectors it holds at the end because a key points into them, which
   count_lent() checks one by one; see rws_histories. */
static SEXP r_rws_read_copies(SEXP bytes)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");

  read_copies_call call;
  memset(&call, 0, sizeof(call));
  call.bytes = bytes;

  R_UnwindProtect(read_copies_body, &call, read_copies_cleanup, &call, NULL);

  SEXP result = Rf_allocVector(REALSXP, 2);
  REAL(result)[0] = call.copied;
  REAL(result)[1] = call.held;
  return result;
}

/* A separate, untimed run of the compressed memory writer. */
static void collect_diagnostics(SEXP object, rws_compression compression, rws_diagnostics* stats)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.writer.stats = stats;
  call.object = object;
  rws_set_policy(&call.writer, compression);
  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
}

typedef struct diagnostic {
  const char* name;
  double value;
} diagnostic;

static SEXP named_diagnostics(const diagnostic* entries, size_t count)
{
  SEXP result = PROTECT(Rf_allocVector(REALSXP, count));
  SEXP labels = PROTECT(Rf_allocVector(STRSXP, count));
  for (size_t i = 0; i < count; i++) {
    REAL(result)[i] = entries[i].value;
    SET_STRING_ELT(labels, i, Rf_mkChar(entries[i].name));
  }
  Rf_setAttrib(result, R_NamesSymbol, labels);
  UNPROTECT(2);
  return result;
}

static SEXP r_rws_compact_trials(SEXP object)
{
  rws_diagnostics stats = { 0 };
  collect_diagnostics(object, RWS_COMPACT, &stats);
  const diagnostic trials[] = {
    { "plain_trials", (double) stats.plain_trials },
    { "whole_trials", (double) stats.whole_trials },
    { "text_trials", (double) stats.text_trials },
    { "decimal_conversions", (double) stats.decimal_conversions },
    { "context_allowance", (double) stats.context_allowance },
    { "dominant_bytes", stats.values[RWS_STAT_dominant_bytes] },
    { "dominant_blocks", stats.values[RWS_STAT_dominant_blocks] },
    { "rle_bytes", stats.values[RWS_STAT_rle_bytes] },
    { "rle_blocks", stats.values[RWS_STAT_rle_blocks] },
    { "single_key_trials", (double) stats.single_key_trials }
  };
  return named_diagnostics(trials, sizeof(trials) / sizeof(trials[0]));
}

static SEXP r_rws_diagnostics(SEXP object)
{
  rws_diagnostics stats = { 0 };
  collect_diagnostics(object, RWS_BALANCED, &stats);

#define RWS_STAT_ENTRY(name) { #name, stats.values[RWS_STAT_##name] },
  const diagnostic entries[] = { RWS_DIAGNOSTICS(RWS_STAT_ENTRY) };
#undef RWS_STAT_ENTRY
  return named_diagnostics(entries, RWS_STAT_COUNT);
}

/*
 * What the numbers 'symbols', from zero and in order of first use, are
 * range-coded to as a column of 'distinct' values with 'model' as the
 * model byte; see src/rws-contexts.c. 'levels' is the number of contexts,
 * each the row before, or a list of them, each NULL for the row before or
 * an integer vector of a key's ids, one for each symbol. Tests build
 * streams from them.
 */
static SEXP r_rws_context_bytes(SEXP symbols, SEXP distinct, SEXP model, SEXP levels)
{
  if (TYPEOF(symbols) != INTSXP)
    Rf_error("'symbols' must be an integer vector");
  int count = Rf_asInteger(distinct);
  int byte = Rf_asInteger(model);
  int depth = TYPEOF(levels) == VECSXP ? (int) XLENGTH(levels) : Rf_asInteger(levels);
  if (count < 1 || byte < 0 || byte > 255 || depth < 0 || depth > RWS_CONTEXT_LEVELS)
    Rf_error("invalid 'distinct', 'model' or 'levels'");

  const int* values = INTEGER(symbols);
  R_xlen_t n = XLENGTH(symbols);
  const uint32_t* ids[RWS_CONTEXT_LEVELS] = { NULL };
  for (int j = 0; TYPEOF(levels) == VECSXP && j < depth; j++) {
    SEXP key = VECTOR_ELT(levels, j);
    if (key == R_NilValue)
      continue;
    if (TYPEOF(key) != INTSXP || XLENGTH(key) != n)
      Rf_error("a key of 'levels' must be an integer vector as long as 'symbols'");
    ids[j] = (const uint32_t*) INTEGER(key);
  }
  int next = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    if (values[i] < 0 || values[i] > next || values[i] >= count)
      Rf_error("'symbols' must count up from zero in order of first use, below 'distinct'");
    if (values[i] == next)
      next++;
  }

  size_t size;
  uint8_t* coded = rws_context_bytes((const uint32_t*) values, (size_t) n, (size_t) count, (unsigned) byte,
                                     (unsigned) depth, ids, &size);
  SEXP result = Rf_allocVector(RAWSXP, (R_xlen_t) size);
  memcpy(RAW(result), coded, size);
  free(coded);
  return result;
}

/*
 * The first 'count' ids whose contexts at the first level of a key start
 * in the first 1/256 of a context table, with the seed as it is.
 */
static SEXP r_rws_clustered_context_ids(SEXP count)
{
  int n = Rf_asInteger(count);
  if (n == NA_INTEGER || n < 0)
    Rf_error("'count' must be a count");

  SEXP result = PROTECT(Rf_allocVector(INTSXP, n));
  rws_context_clustered_ids((uint32_t*) INTEGER(result), (size_t) n);
  UNPROTECT(1);
  return result;
}

/*
 * The seed of the tables of values, as eight bytes, set to 'seed' unless
 * that is NULL. Between calls only: a table keeps its entries where the
 * seed put them.
 */
static SEXP r_rws_hash_seed(SEXP seed)
{
  SEXP result = Rf_allocVector(RAWSXP, sizeof(rws_hash_seed));
  memcpy(RAW(result), &rws_hash_seed, sizeof(rws_hash_seed));
  if (seed == R_NilValue)
    return result;

  if (TYPEOF(seed) != RAWSXP || XLENGTH(seed) != (R_xlen_t) sizeof(rws_hash_seed))
    Rf_error("'seed' must be NULL or eight bytes");
  memcpy(&rws_hash_seed, RAW(seed), sizeof(rws_hash_seed));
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

/* An NA or negative offset would wrap to a size_t far past any allocation. */
static size_t test_offset(SEXP offset, const char* name)
{
  int value = Rf_asInteger(offset);
  if (value == NA_INTEGER || value < 0)
    Rf_error("'%s' must be a count", name);

  return (size_t) value;
}

static SEXP r_rws_shuffle(SEXP bytes, SEXP source_offset, SEXP dest_offset, SEXP width, SEXP unshuffle)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");
  size_t skipped = test_offset(source_offset, "source_offset");
  size_t before = test_offset(dest_offset, "dest_offset");
  if (skipped > (size_t) XLENGTH(bytes))
    Rf_error("'source_offset' is past the end of 'bytes'");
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
  size_t before = test_offset(dest_offset, "dest_offset");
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
  size_t skipped = test_offset(source_offset, "source_offset");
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
      rws_no_memory("rws: cannot allocate memory");

    size = rws_zstd_compress(encoder, RAW(bytes), n, frame, bound);
    rws_zstd_encoder_free(encoder);
  }

  SEXP result = Rf_allocVector(RAWSXP, (R_xlen_t) size);
  memcpy(RAW(result), frame, size);
  return result;
}

static const R_CallMethodDef call_methods[] = {
  { "r_rws_save", (DL_FUNC) &r_rws_save, 5 },
  { "r_rws_load", (DL_FUNC) &r_rws_load, 3 },
  { "r_rws_write", (DL_FUNC) &r_rws_write, 4 },
  { "r_rws_read", (DL_FUNC) &r_rws_read, 2 },
  { "r_rws_serialize", (DL_FUNC) &r_rws_serialize, 3 },
  { "r_rws_unserialize", (DL_FUNC) &r_rws_unserialize, 2 },
  { "r_rws_info", (DL_FUNC) &r_rws_info, 1 },
  { "r_rws_wrappers", (DL_FUNC) &r_rws_wrappers, 0 },
  { "r_rws_find_unwrap", (DL_FUNC) &r_rws_find_unwrap, 2 },
  { "r_rws_same_object", (DL_FUNC) &r_rws_same_object, 2 },
  { "r_rws_maybe_shared", (DL_FUNC) &r_rws_maybe_shared, 1 },
  { "r_rws_same_promise", (DL_FUNC) &r_rws_same_promise, 3 },
  { "r_rws_is_altrep", (DL_FUNC) &r_rws_is_altrep, 1 },
  { "r_rws_altrep_data1", (DL_FUNC) &r_rws_altrep_data1, 1 },
  { "r_rws_new_extptr", (DL_FUNC) &r_rws_new_extptr, 2 },
  { "r_rws_extptr_is_null", (DL_FUNC) &r_rws_extptr_is_null, 1 },
  { "r_rws_new_weakref", (DL_FUNC) &r_rws_new_weakref, 2 },
  { "r_rws_cons", (DL_FUNC) &r_rws_cons, 3 },
  { "r_rws_car", (DL_FUNC) &r_rws_car, 1 },
  { "r_rws_force_strings", (DL_FUNC) &r_rws_force_strings, 1 },
  { "r_rws_cdr", (DL_FUNC) &r_rws_cdr, 1 },
  { "r_rws_format_features", (DL_FUNC) &r_rws_format_features, 0 },
  { "r_rws_digest", (DL_FUNC) &r_rws_digest, 1 },
  { "r_rws_qr_hash", (DL_FUNC) &r_rws_qr_hash, 1 },
  { "r_rws_exact_division", (DL_FUNC) &r_rws_exact_division, 0 },
  { "r_rws_qr_exact", (DL_FUNC) &r_rws_qr_exact, 0 },
  { "r_rws_qr_test_machine", (DL_FUNC) &r_rws_qr_test_machine, 1 },
  { "r_rws_qr_fma", (DL_FUNC) &r_rws_qr_fma, 3 },
  { "r_rws_optional_internals", (DL_FUNC) &r_rws_optional_internals, 0 },
  { "r_rws_hide_internals", (DL_FUNC) &r_rws_hide_internals, 1 },
  { "r_rws_restore_internals", (DL_FUNC) &r_rws_restore_internals, 1 },
  { "r_rws_serialize_interrupted", (DL_FUNC) &r_rws_serialize_interrupted, 3 },
  { "r_rws_no_memory", (DL_FUNC) &r_rws_no_memory, 0 },
  { "r_rws_bare_object", (DL_FUNC) &r_rws_bare_object, 0 },
  { "r_rws_database", (DL_FUNC) &r_rws_database, 0 },
  { "r_rws_database_listings", (DL_FUNC) &r_rws_database_listings, 0 },
  { "r_rws_unbind_cell", (DL_FUNC) &r_rws_unbind_cell, 2 },
  { "r_rws_fresh_state", (DL_FUNC) &r_rws_fresh_state, 1 },
  { "r_rws_changing_state", (DL_FUNC) &r_rws_changing_state, 1 },
  { "r_rws_diagnostics", (DL_FUNC) &r_rws_diagnostics, 1 },
  { "r_rws_compact_trials", (DL_FUNC) &r_rws_compact_trials, 1 },
  { "r_rws_borrowed_size", (DL_FUNC) &r_rws_borrowed_size, 2 },
  { "r_rws_replayed", (DL_FUNC) &r_rws_replayed, 3 },
  { "r_rws_history_copies", (DL_FUNC) &r_rws_history_copies, 2 },
  { "r_rws_table_sizes", (DL_FUNC) &r_rws_table_sizes, 2 },
  { "r_rws_read_copies", (DL_FUNC) &r_rws_read_copies, 1 },
  { "r_rws_shuffle", (DL_FUNC) &r_rws_shuffle, 5 },
  { "r_rws_pack", (DL_FUNC) &r_rws_pack, 2 },
  { "r_rws_unpack", (DL_FUNC) &r_rws_unpack, 3 },
  { "r_rws_zstd_frame", (DL_FUNC) &r_rws_zstd_frame, 2 },
  { "r_rws_context_bytes", (DL_FUNC) &r_rws_context_bytes, 4 },
  { "r_rws_clustered_context_ids", (DL_FUNC) &r_rws_clustered_context_ids, 1 },
  { "r_rws_hash_seed", (DL_FUNC) &r_rws_hash_seed, 1 },
  { "r_rws_native_encoding", (DL_FUNC) &r_rws_native_encoding, 1 },
  { "r_rws_c_setlocale", (DL_FUNC) &r_rws_c_setlocale, 1 },
  { NULL, NULL, 0 }
};

/* What R looks up by name when it loads the package: see src/Makevars. */
attribute_visible void R_init_rws(DllInfo* dll)
{
  R_registerRoutines(dll, NULL, call_methods, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);

  rws_init();
  init_fresh_state_class(dll);
  init_changing_state_class(dll);
}
