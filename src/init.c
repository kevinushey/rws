/* Glue between the rws library and the R package; not part of the library. */

#include <limits.h>
#include <stdlib.h>

#include <Rinternals.h>
#include <R_ext/Altrep.h>
#include <R_ext/Rdynload.h>
#include <R_ext/Visibility.h>

#include "rws.h"
#include "rws-internal.h"

static SEXP as_string(SEXP value, const char* name)
{
  if (TYPEOF(value) != STRSXP || XLENGTH(value) != 1 || STRING_ELT(value, 0) == NA_STRING)
    Rf_error("'%s' must be a single string", name);

  return STRING_ELT(value, 0);
}

static const char* as_path(SEXP path)
{
  return Rf_translateChar(as_string(path, "file"));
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
  return rws_find_unwrap(as_string(class, "class"), as_string(package, "package"));
}

/* ---- helpers for the package's tests ---- */

/* An installed package has these too, and any R code can call them. Each
   checks what it is given: the library's functions trust their callers. */

static SEXP as_environment(SEXP value, const char* name)
{
  if (TYPEOF(value) != ENVSXP)
    Rf_error("'%s' must be an environment", name);

  return value;
}

/* A negative count would wrap to a size_t far past any allocation. */
static size_t as_count(SEXP value, const char* name)
{
  double count = Rf_asReal(value);
  if (!(count >= 0 && count <= INT_MAX)) /* an NA compares as neither */
    Rf_error("'%s' must be a count", name);

  return (size_t) count;
}

static SEXP r_rws_maybe_shared(SEXP x)
{
  return Rf_ScalarLogical(rws_known_shared(x));
}

/* Whether 'name' is bound to a promise in 'x' and to that same promise in 'y'. */
static SEXP r_rws_same_promise(SEXP name, SEXP x, SEXP y)
{
  SEXP sym = Rf_installTrChar(as_string(name, "name"));
  SEXP other = as_environment(y, "y");
  SEXP promise = rws_binding_promise(sym, as_environment(x, "x"));

  return Rf_ScalarLogical(promise != NULL && promise == rws_binding_promise(sym, other));
}

/* The compatibility suite compares these bits with the union of the
   required features in the frozen version 2 files. */
static SEXP r_rws_format_features(void)
{
  rws_features features = rws_known_features();
  SEXP bytes = Rf_allocVector(RAWSXP, RWS_BITMAP_BYTES);
  memcpy(RAW(bytes), features.words, RWS_BITMAP_BYTES);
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
   fma() rounds twice, 3 one whose loops of four steps round the other way,
   4 one that has no steps that round once. Returns what it was. */
static SEXP r_rws_qr_test_machine(SEXP machine)
{
  int value = Rf_asInteger(machine);
  if (value < RWS_QR_THIS_MACHINE || value > RWS_QR_NEVER_ROUNDS_ONCE)
    Rf_error("'machine' must be from 0 to 4");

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

/* exp() of each element as a reader of a glm() fit computes it: see
   src/rws-exp.c. */
static SEXP r_rws_exp(SEXP x)
{
  if (TYPEOF(x) != REALSXP)
    Rf_error("'x' must be a double vector");

  SEXP out = PROTECT(Rf_allocVector(REALSXP, XLENGTH(x)));
  for (R_xlen_t i = 0; i < XLENGTH(x); i++)
    REAL(out)[i] = rws_exp(REAL(x)[i]);
  UNPROTECT(1);
  return out;
}

/* Whether this build computes that exp() exactly now, and so writes and
   reads the vectors of a fit that need it. */
static SEXP r_rws_exp_exact(void)
{
  return Rf_ScalarLogical(rws_exp_exact());
}

/* The logarithm of each element as a derived block predicts it, by one of
   RWS_LOG_*: see src/rws-log.c. */
static SEXP r_rws_logarithms(SEXP x, SEXP function)
{
  if (TYPEOF(x) != REALSXP || TYPEOF(function) != INTSXP || XLENGTH(function) != 1)
    Rf_error("'x' must be a double vector and 'function' an integer");
  if (INTEGER(function)[0] < RWS_LOG_NATURAL || INTEGER(function)[0] > RWS_LOG_10)
    Rf_error("'function' must be from %d to %d", RWS_LOG_NATURAL, RWS_LOG_10);

  SEXP out = PROTECT(Rf_allocVector(REALSXP, XLENGTH(x)));
  rws_logarithms((unsigned) INTEGER(function)[0], REAL(x), REAL(out), (size_t) XLENGTH(x));
  UNPROTECT(1);
  return out;
}

/* Whether this build computes those exactly now, and so writes and reads
   the blocks that need them. */
static SEXP r_rws_logarithms_exact(void)
{
  return Rf_ScalarLogical(rws_logarithms_exact());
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
  if (TYPEOF(names) != STRSXP)
    Rf_error("'names' must be a character vector");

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
  if (TYPEOF(names) != STRSXP)
    Rf_error("'names' must be a character vector");

  for (R_xlen_t i = 0; i < XLENGTH(names); i++)
    rws_restore_internal(CHAR(STRING_ELT(names, i)));

  return R_NilValue;
}

typedef struct polled_call {
  rws_writer writer; /* first, for count_poll() */
  SEXP object;
  const char* path; /* NULL to serialize to memory */
  double at;
  bool suspend;
  unsigned char suspended;
  double polls;
  double held;
  double counted;
  double kept;
  bool left;
  SEXP bytes;
} polled_call;

/* Where front ends note an interrupt on this platform. */
static void note_interrupt(void)
{
#ifdef _WIN32
  *rws_r.user_break = 1;
#else
  *rws_r.interrupts_pending = 1;
#endif
}

static void count_poll(rws_writer* w)
{
  polled_call* call = (polled_call*) w;
  call->polls++;
  call->held += *rws_r.interrupts_suspended != 0;
  if (call->polls == call->at)
    note_interrupt();
}

static SEXP polled_body(void* data)
{
  polled_call* call = data;
  rws_writer* w = &call->writer;

  if (call->suspend)
    *rws_r.interrupts_suspended = 1;
  if (call->path != NULL)
    rws_writer_open_file(w, call->path, w->policy.mode != RWS_NONE);
  else
    rws_writer_open_memory(w);

  w->on_poll = count_poll;
  rws_write_header(w, RWS_CONTENT_OBJECT);
  if (call->at == 0)
    note_interrupt();
  rws_write_object(w, call->object);
  rws_put_u8(w, RWS_END);
  if (call->path != NULL)
    rws_writer_commit_file(w, NULL);
  else
    call->bytes = rws_writer_commit_memory(w);

  call->counted = (double) w->unpolled;
  call->kept = (double) w->kept_at_result;
  call->left = *rws_r.interrupts_pending != 0;
#ifdef _WIN32
  call->left |= *rws_r.user_break != 0;
#endif
  return R_NilValue;
}

static void polled_cleanup(void* data, Rboolean jump)
{
  polled_call* call = data;
  rws_writer_close(&call->writer);
  *rws_r.interrupts_suspended = call->suspended;
  *rws_r.interrupts_pending = 0;
#ifdef _WIN32
  *rws_r.user_break = 0;
#endif
}

/*
 * What rws_serialize() makes of an object, or NULL once it is written to
 * 'path', with an interrupt noted at the 'at'-th time that the writer looks
 * for one, right after the header if that is 0, or never if it is NA, and
 * with R's interrupts suspended if 'suspend'. Also returns how often the
 * writer looked, how many of those times R had its interrupts suspended,
 * how many bytes the writer counted as written, and whether the interrupt
 * is still noted at the end. It is then cleared, so that R takes none later.
 * Last, the most that the output held past what was left to copy into the
 * raw result; see rws_writer_commit_memory().
 */
static SEXP r_rws_polled(SEXP object, SEXP path, SEXP compress, SEXP at, SEXP suspend)
{
#ifdef _WIN32
  if (rws_r.user_break == NULL)
    Rf_error("rws: R's interrupt flags are not known");
#endif
  if (rws_r.interrupts_pending == NULL || rws_r.interrupts_suspended == NULL)
    Rf_error("rws: R's interrupt flags are not known");

  polled_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  call.path = path == R_NilValue ? NULL : as_path(path);
  call.at = Rf_asReal(at);
  call.suspend = Rf_asLogical(suspend) == TRUE;
  call.suspended = *rws_r.interrupts_suspended;
  call.bytes = R_NilValue;
  rws_set_policy(&call.writer, as_compression(compress));

  /* nothing allocates between the last of the write and this */
  R_UnwindProtect(polled_body, &call, polled_cleanup, &call, NULL);
  PROTECT(call.bytes);

  SEXP result = PROTECT(Rf_allocVector(VECSXP, 6));
  SET_VECTOR_ELT(result, 0, call.bytes);
  SET_VECTOR_ELT(result, 1, Rf_ScalarReal(call.polls));
  SET_VECTOR_ELT(result, 2, Rf_ScalarReal(call.held));
  SET_VECTOR_ELT(result, 3, Rf_ScalarReal(call.counted));
  SET_VECTOR_ELT(result, 4, Rf_ScalarLogical(call.left));
  SET_VECTOR_ELT(result, 5, Rf_ScalarReal(call.kept));
  UNPROTECT(2);
  return result;
}

/* Whether R has its interrupts suspended, for R code that a write runs. */
static SEXP r_rws_interrupts_suspended(void)
{
  if (rws_r.interrupts_suspended == NULL)
    Rf_error("rws: R's interrupt flags are not known");
  return Rf_ScalarLogical(*rws_r.interrupts_suspended != 0);
}

/* Fails as an allocation in C does, for a wrapper method to call. */
static SEXP r_rws_no_memory(void)
{
  rws_no_memory("rws: cannot allocate %s", "memory for a test");
}

/* Leave the variable 'name' of 'env' with a cell that holds no value, as
   only C code can. */
static SEXP r_rws_unbind_cell(SEXP env, SEXP name)
{
  SEXP sym = Rf_installTrChar(as_string(name, "name"));
  SEXP cell = rws_binding_cell(sym, as_environment(env, "env"), RWS_USE_FRAME_CELLS);
  if (cell == NULL)
    Rf_error("'%s' has no cell in 'env'", CHAR(PRINTNAME(sym)));

  SETCAR(cell, rws_r.r_R_UnboundValue);
  return R_NilValue;
}

/*
 * An environment, a closure, or a promise of 'code' that is yet to be
 * evaluated, with R_NilValue where its environment goes. Rf_allocSExp()
 * leaves them so, and R code cannot make them.
 */
static SEXP r_rws_without_environment(SEXP type, SEXP code)
{
  SEXPTYPE made = Rf_str2type(CHAR(as_string(type, "type")));
  if (made == ENVSXP)
    return rws_alloc_sexp(ENVSXP, RWS_USE_ENVIRONMENTS);
  if (made == CLOSXP)
    return rws_alloc_sexp(CLOSXP, RWS_USE_CLOSURES);
  if (made != PROMSXP)
    Rf_error("'type' must be \"environment\", \"closure\" or \"promise\"");

  SEXP promise = PROTECT(rws_new_promise());
  rws_set_prcode(promise, code);
  UNPROTECT(1);

  return promise;
}

typedef struct borrowed_call {
  rws_writer writer;
  SEXP object;
  double size;
  double copied;
  double key_copies;
  double tables[4];
  double work[6];
  double contexts[3];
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
  const rws_derived* h = w->histories.derived;
  for (unsigned j = 0; h != NULL && j < h->kept; j++)
    call->key_copies += (double) rws_copy_bytes(h->keys[j].copy);
  call->tables[0] = (double) w->table.count;
  call->tables[1] = (double) w->table.capacity;
  call->tables[2] = (double) w->pinned_strings.pins.capacity;
  call->tables[3] = (double) w->dictionary.capacity;
  for (int i = 0; i < 3; i++)
    call->work[i] = (double) w->work_released[i];
  call->work[3] = (double) w->scratch_capacity;
  call->work[4] = (double) w->scratch_aside_capacity;
  call->work[5] = (double) w->plan_capacity;
  size_t released, held;
  bool counts;
  rws_context_space(w->histories.contexts, &released, &held, &counts);
  call->contexts[0] = (double) released;
  call->contexts[1] = (double) held;
  call->contexts[2] = counts;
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

  SEXP result = PROTECT(Rf_allocVector(VECSXP, 8));
  size_t slots = w->table.capacity;
  w->table_at_result = SIZE_MAX;
  SET_VECTOR_ELT(result, 0, rws_writer_commit_memory(w));
  SET_VECTOR_ELT(result, 1, Rf_ScalarReal((double) w->measured.replayed));
  SET_VECTOR_ELT(result, 2, Rf_ScalarReal((double) w->unpolled));
  SET_VECTOR_ELT(result, 3, Rf_ScalarReal((double) slots));
  SET_VECTOR_ELT(result, 4, Rf_ScalarReal((double) w->table_at_result));
  SET_VECTOR_ELT(result, 5, Rf_ScalarReal((double) w->parts.replayed));
  SET_VECTOR_ELT(result, 6, Rf_ScalarReal((double) w->parts.most));
  SET_VECTOR_ELT(result, 7, Rf_ScalarReal((double) (w->coded_values[0].replayed + w->coded_values[1].replayed)));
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
   it counted as written. Also the slots in the object table after writing
   the object and when allocating the result, how many bytes of wide
   matrices, row dictionaries and masked columns it wrote as the blocks
   that measuring their parts had made, the most bytes of such blocks that
   it kept at a time, and how many bytes of the distinct values of coded
   vectors it wrote as the blocks that measuring them had made. It keeps at
   most 'limit' bytes of blocks for a vector, or as many as rws_serialize()
   does if that is 0. A header takes more than one byte, so with a limit of
   1 it makes every block again. */
static SEXP r_rws_replayed(SEXP object, SEXP compress, SEXP limit)
{
  replay_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  call.writer.measured.limit = as_count(limit, "limit");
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

/* How many bytes the copies take that the keys of derived columns hold
   once an object is written. A key can share the copy of a whole column
   that a row map selects from, and refers to less of it. */
static SEXP r_rws_key_copies(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  return Rf_ScalarReal(call.key_copies);
}

/* How many objects and strings have ids once an object is written, the
   slots of their table, the room in the list of new strings and the
   slots left in the temporary string dictionary. */
static SEXP r_rws_table_sizes(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  SEXP sizes = Rf_allocVector(REALSXP, 4);
  memcpy(REAL(sizes), call.tables, sizeof(call.tables));
  return sizes;
}

/* How many bytes the writer of an object gave back between two of its
   objects, and then how many it holds at the end, of each of the working
   space, the one put aside and the plan; see rws_writer_trim_work(). */
static SEXP r_rws_work_space(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  SEXP sizes = Rf_allocVector(REALSXP, 6);
  memcpy(REAL(sizes), call.work, sizeof(call.work));
  return sizes;
}

/* How many bytes the trials of the context model gave back while the
   object was written, how many they hold at the end, and then whether they
   have the counts of a sample; see rws_trim_contexts(). */
static SEXP r_rws_context_space(SEXP object, SEXP compress)
{
  borrowed_call call;
  memset(&call, 0, sizeof(call));
  call.object = object;
  rws_set_policy(&call.writer, as_compression(compress));

  R_UnwindProtect(borrowed_body, &call, borrowed_cleanup, &call, NULL);
  SEXP sizes = Rf_allocVector(REALSXP, 3);
  memcpy(REAL(sizes), call.contexts, sizeof(call.contexts));
  return sizes;
}

/* A history entry either owns its data or points into the vector held
   for it alone. Count the latter. */
static double count_lender(unsigned lender, const void* data, SEXP lenders, bool* taken)
{
  if (!lender) {
    if (data != NULL)
      Rf_error("a history points into a vector it does not hold");
    return 0;
  }

  if (lender > Rf_xlength(lenders) || taken[lender - 1])
    Rf_error("a history entry does not have a place of its own");
  taken[lender - 1] = true;

  SEXP vector = VECTOR_ELT(lenders, lender - 1);
  if (vector == R_NilValue || data != DATAPTR_RO(vector))
    Rf_error("a history points into a vector other than the one held for it");
  return 1;
}

static double count_lent(const rws_source* keys, unsigned kept, SEXP lenders, bool* taken)
{
  double lent = 0;
  for (unsigned i = 0; i < kept; i++) {
    const rws_source* key = &keys[i];
    if (!key->lender && !key->copy)
      Rf_error("a key is neither a copy nor in a vector that is held");
    lent += count_lender(key->lender, key->copy ? NULL : key->data, lenders, taken);
  }
  return lent;
}

typedef struct read_copies_call {
  rws_reader reader;
  SEXP bytes;
  double copied;
  double held;
  double contexts;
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
    call->held += count_lent(h->sources, h->sources_kept, lenders, taken);
    call->held += count_lent(h->mapped, h->mapped_kept, lenders, taken);
    call->held += count_lent(h->strings, h->strings_kept, lenders, taken);
  }
  for (unsigned i = 0; i < RWS_KEY_COLUMNS; i++) {
    const rws_keys* key = &r->histories.lookup.keys[i];
    call->held += count_lender(key->lender, key->shared ? NULL : key->source, lenders, taken);
  }
  for (unsigned i = 0; i < RWS_COLUMN_KEYS; i++) {
    const void* lent = NULL;
    unsigned lender = rws_column_lender(r->histories.columns, i, &lent);
    call->held += count_lender(lender, lent, lenders, taken);
  }
  for (unsigned i = 0; i < RWS_CONTEXT_KEYS; i++) {
    const void* lent = NULL;
    unsigned lender = rws_context_lender(r->histories.contexts, i, &lent);
    call->held += count_lender(lender, lent, lenders, taken);
  }
  const rws_payload* slots = r->histories.payloads.slots;
  if (slots != NULL) {
    for (unsigned i = 0; i < RWS_PAYLOAD_SLOTS; i++) {
      const rws_payload* entry = &slots[i];
      const void* lent = entry->snapshot ? NULL : entry->data;
      call->held += count_lender(entry->lender, lent, lenders, taken);
    }
  }

  for (R_xlen_t i = 0; i < Rf_xlength(lenders); i++) {
    if ((VECTOR_ELT(lenders, i) != R_NilValue) != taken[i])
      Rf_error("a vector is held that no key points into");
  }

  size_t released, arrays;
  bool counts;
  rws_context_space(r->histories.contexts, &released, &arrays, &counts);
  call->contexts = (double) arrays;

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
   later vectors with, rather than leave them where they are, how many
   vectors it holds at the end because a key points into them, which
   count_lent() checks one by one, and how many bytes it still has of the
   arrays that it decodes coded columns in; see rws_histories. */
static SEXP r_rws_read_copies(SEXP bytes)
{
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");

  read_copies_call call;
  memset(&call, 0, sizeof(call));
  call.bytes = bytes;

  R_UnwindProtect(read_copies_body, &call, read_copies_cleanup, &call, NULL);

  SEXP result = Rf_allocVector(REALSXP, 3);
  REAL(result)[0] = call.copied;
  REAL(result)[1] = call.held;
  REAL(result)[2] = call.contexts;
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
    { "plain_skipped", (double) stats.plain_skipped },
    { "whole_trials", (double) stats.whole_trials },
    { "difference_trials", (double) stats.difference_trials },
    { "ordered_trials", (double) stats.ordered_trials },
    { "text_trials", (double) stats.text_trials },
    { "prefix_trials", (double) stats.prefix_trials },
    { "ordinary_trials", (double) stats.ordinary_trials },
    { "matcher_starts", (double) stats.matcher_starts },
    { "decimal_conversions", (double) stats.decimal_conversions },
    { "dict_planned_rows", stats.values[RWS_STAT_dict_planned_rows] },
    { "dict_trial_rows", stats.values[RWS_STAT_dict_trial_rows] },
    { "context_allowance", (double) stats.context_allowance },
    { "context_samples", (double) stats.context_samples },
    { "dominant_bytes", stats.values[RWS_STAT_dominant_bytes] },
    { "dominant_blocks", stats.values[RWS_STAT_dominant_blocks] },
    { "rle_bytes", stats.values[RWS_STAT_rle_bytes] },
    { "rle_blocks", stats.values[RWS_STAT_rle_blocks] },
    { "fit_effects", stats.values[RWS_STAT_fit_effects] },
    { "fit_residuals", stats.values[RWS_STAT_fit_residuals] },
    { "fit_corrections", stats.values[RWS_STAT_fit_corrections] },
    { "glm_product", stats.values[RWS_STAT_glm_product] },
    { "glm_weights", stats.values[RWS_STAT_glm_weights] },
    { "glm_fitted", stats.values[RWS_STAT_glm_fitted] },
    { "glm_residuals", stats.values[RWS_STAT_glm_residuals] },
    { "glm_corrections", stats.values[RWS_STAT_glm_corrections] },
    { "single_key_trials", (double) stats.single_key_trials },
    { "transform_rows", (double) stats.transform_rows },
    { "transform_trials", (double) stats.transform_trials },
    { "scale_trials", (double) stats.scale_trials },
    { "aligned_trials", (double) stats.aligned_trials },
    { "measured_blocks", (double) stats.measured_blocks },
    { "qr_steps", stats.values[RWS_STAT_qr_steps] },
    { "qr_lookups", stats.values[RWS_STAT_qr_lookups] }
  };
  return named_diagnostics(trials, sizeof(trials) / sizeof(trials[0]));
}

static SEXP r_rws_diagnostics(SEXP object)
{
  rws_diagnostics stats = { 0 };
  collect_diagnostics(object, RWS_BALANCED, &stats);

#define RWS_STAT_ENTRY(name) { #name, stats.values[RWS_STAT_##name] },
  const diagnostic entries[] = {
    RWS_DIAGNOSTICS(RWS_STAT_ENTRY)
    /* not one of the '_blocks' that add up to those of the stream */
    { "blocks_measured", (double) stats.measured_blocks }
  };
#undef RWS_STAT_ENTRY
  return named_diagnostics(entries, RWS_STAT_COUNT + 1);
}

/* The number of contexts of 'levels', once the arguments that the two
   routines below share are checked, and the ids of each in 'ids'. */
static unsigned context_levels(SEXP symbols, SEXP distinct, SEXP model, SEXP levels, const uint32_t** ids)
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
  return (unsigned) depth;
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
  const uint32_t* ids[RWS_CONTEXT_LEVELS] = { NULL };
  unsigned depth = context_levels(symbols, distinct, model, levels, ids);

  size_t size;
  uint8_t* coded = rws_context_bytes((const uint32_t*) INTEGER(symbols), (size_t) XLENGTH(symbols),
                                     (size_t) Rf_asInteger(distinct), (unsigned) Rf_asInteger(model), depth, ids,
                                     &size);
  SEXP result = Rf_allocVector(RAWSXP, (R_xlen_t) size);
  memcpy(RAW(result), coded, size);
  free(coded);
  return result;
}

/*
 * The bits that the same numbers are counted to, or Inf past 'limit', in
 * the three ways of rws_context_bits().
 */
static SEXP r_rws_context_bits(SEXP symbols, SEXP distinct, SEXP model, SEXP levels, SEXP limit)
{
  const uint32_t* ids[RWS_CONTEXT_LEVELS] = { NULL };
  unsigned depth = context_levels(symbols, distinct, model, levels, ids);

  SEXP result = PROTECT(Rf_allocVector(REALSXP, 3));
  rws_context_bits((const uint32_t*) INTEGER(symbols), (size_t) XLENGTH(symbols), (size_t) Rf_asInteger(distinct),
                   (unsigned) Rf_asInteger(model), depth, ids, Rf_asReal(limit), REAL(result));
  UNPROTECT(1);
  return result;
}

/*
 * The first 'count' ids whose contexts at the first level of a key start
 * in the first 1/256 of a context table, with the seed as it is.
 */
static SEXP r_rws_clustered_context_ids(SEXP count)
{
  size_t n = as_count(count, "count");
  SEXP result = PROTECT(Rf_allocVector(INTSXP, (R_xlen_t) n));
  rws_context_clustered_ids((uint32_t*) INTEGER(result), n);
  UNPROTECT(1);
  return result;
}

/*
 * How many steps from slot to slot a reader takes in all to look up
 * 'numbers', the integers or doubles of a column of strings of digits that
 * repeat, with the seed as it is.
 */
static SEXP r_rws_digits_steps(SEXP numbers)
{
  bool real = TYPEOF(numbers) == REALSXP;
  if (!real && TYPEOF(numbers) != INTSXP)
    Rf_error("'numbers' must be an integer or double vector");
  const uint8_t* data = real ? (const uint8_t*) REAL(numbers) : (const uint8_t*) INTEGER(numbers);
  return Rf_ScalarReal(rws_digits_steps(data, (size_t) XLENGTH(numbers), real));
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

/* The size of a frame of 'block' with a copy of itself as its prefix, or NA
   if that does not give the block back. */
static double match_copy(rws_text_history* text, rws_zstd_decoder* decoder, SEXP block, uint8_t* frame, uint8_t* decoded)
{
  const uint8_t* data = RAW(block);
  size_t n = (size_t) XLENGTH(block);
  rws_end_text(text);
  rws_keep_text(text, data, n);
  rws_keep_text(text, data, n);

  size_t size = rws_match_text(text, n, n, frame, n);
  bool same = size != 0 && rws_zstd_unprefix(decoder, frame, size, data, n, decoded, n) && memcmp(decoded, data, n) == 0;
  return same ? (double) size : NA_REAL;
}

/*
 * What match_copy() gives before and after 'count' more copies of 'block'
 * that each start a text of their own, so that no prefix is tried on them.
 * A writer has to be given gigabytes for as many.
 */
static SEXP r_rws_match_after(SEXP block, SEXP count)
{
  if (TYPEOF(block) != RAWSXP || XLENGTH(block) < (R_xlen_t) RWS_PREFIX_MIN_SIZE || XLENGTH(block) > RWS_BLOCK_SIZE)
    Rf_error("'block' must be the bytes of a block of text");

  size_t n = (size_t) XLENGTH(block);
  size_t copies = as_count(count, "count");
  uint8_t* frame = (uint8_t*) R_alloc(n, 1);
  uint8_t* decoded = (uint8_t*) R_alloc(n, 1);
  SEXP result = PROTECT(Rf_allocVector(REALSXP, 2));
  rws_text_history text = { 0 };
  rws_zstd_decoder* decoder = rws_zstd_decoder_create();
  if (decoder == NULL)
    Rf_error("cannot allocate a decoder");

  REAL(result)[0] = match_copy(&text, decoder, block, frame, decoded);
  for (size_t i = 0; i < copies; i++) {
    rws_end_text(&text);
    rws_keep_text(&text, RAW(block), n);
  }
  REAL(result)[1] = match_copy(&text, decoder, block, frame, decoded);

  rws_free_text(&text);
  rws_zstd_decoder_free(decoder);
  UNPROTECT(1);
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
  if (TYPEOF(bytes) != RAWSXP)
    Rf_error("'bytes' must be a raw vector");
  size_t skipped = as_count(source_offset, "source_offset");
  size_t before = as_count(dest_offset, "dest_offset");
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

/* How the library packs the integers of 'x', which it has to be able to.
   It packs a block at a time, and does not check that the size of more
   fits in a size_t. */
static rws_packing integer_packing(SEXP x)
{
  if (TYPEOF(x) != INTSXP || (size_t) XLENGTH(x) > RWS_BLOCK_SIZE / 4)
    Rf_error("'x' must be an integer vector of at most a block");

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
  size_t before = as_count(dest_offset, "dest_offset");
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
  size_t skipped = as_count(source_offset, "source_offset");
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
  { "r_rws_maybe_shared", (DL_FUNC) &r_rws_maybe_shared, 1 },
  { "r_rws_same_promise", (DL_FUNC) &r_rws_same_promise, 3 },
  { "r_rws_format_features", (DL_FUNC) &r_rws_format_features, 0 },
  { "r_rws_digest", (DL_FUNC) &r_rws_digest, 1 },
  { "r_rws_qr_hash", (DL_FUNC) &r_rws_qr_hash, 1 },
  { "r_rws_exact_division", (DL_FUNC) &r_rws_exact_division, 0 },
  { "r_rws_qr_exact", (DL_FUNC) &r_rws_qr_exact, 0 },
  { "r_rws_qr_test_machine", (DL_FUNC) &r_rws_qr_test_machine, 1 },
  { "r_rws_qr_fma", (DL_FUNC) &r_rws_qr_fma, 3 },
  { "r_rws_exp", (DL_FUNC) &r_rws_exp, 1 },
  { "r_rws_exp_exact", (DL_FUNC) &r_rws_exp_exact, 0 },
  { "r_rws_logarithms", (DL_FUNC) &r_rws_logarithms, 2 },
  { "r_rws_logarithms_exact", (DL_FUNC) &r_rws_logarithms_exact, 0 },
  { "r_rws_optional_internals", (DL_FUNC) &r_rws_optional_internals, 0 },
  { "r_rws_hide_internals", (DL_FUNC) &r_rws_hide_internals, 1 },
  { "r_rws_restore_internals", (DL_FUNC) &r_rws_restore_internals, 1 },
  { "r_rws_polled", (DL_FUNC) &r_rws_polled, 5 },
  { "r_rws_interrupts_suspended", (DL_FUNC) &r_rws_interrupts_suspended, 0 },
  { "r_rws_no_memory", (DL_FUNC) &r_rws_no_memory, 0 },
  { "r_rws_unbind_cell", (DL_FUNC) &r_rws_unbind_cell, 2 },
  { "r_rws_without_environment", (DL_FUNC) &r_rws_without_environment, 2 },
  { "r_rws_diagnostics", (DL_FUNC) &r_rws_diagnostics, 1 },
  { "r_rws_compact_trials", (DL_FUNC) &r_rws_compact_trials, 1 },
  { "r_rws_borrowed_size", (DL_FUNC) &r_rws_borrowed_size, 2 },
  { "r_rws_replayed", (DL_FUNC) &r_rws_replayed, 3 },
  { "r_rws_history_copies", (DL_FUNC) &r_rws_history_copies, 2 },
  { "r_rws_key_copies", (DL_FUNC) &r_rws_key_copies, 2 },
  { "r_rws_table_sizes", (DL_FUNC) &r_rws_table_sizes, 2 },
  { "r_rws_work_space", (DL_FUNC) &r_rws_work_space, 2 },
  { "r_rws_context_space", (DL_FUNC) &r_rws_context_space, 2 },
  { "r_rws_read_copies", (DL_FUNC) &r_rws_read_copies, 1 },
  { "r_rws_shuffle", (DL_FUNC) &r_rws_shuffle, 5 },
  { "r_rws_pack", (DL_FUNC) &r_rws_pack, 2 },
  { "r_rws_unpack", (DL_FUNC) &r_rws_unpack, 3 },
  { "r_rws_zstd_frame", (DL_FUNC) &r_rws_zstd_frame, 2 },
  { "r_rws_context_bytes", (DL_FUNC) &r_rws_context_bytes, 4 },
  { "r_rws_context_bits", (DL_FUNC) &r_rws_context_bits, 5 },
  { "r_rws_clustered_context_ids", (DL_FUNC) &r_rws_clustered_context_ids, 1 },
  { "r_rws_digits_steps", (DL_FUNC) &r_rws_digits_steps, 1 },
  { "r_rws_hash_seed", (DL_FUNC) &r_rws_hash_seed, 1 },
  { "r_rws_native_encoding", (DL_FUNC) &r_rws_native_encoding, 1 },
  { "r_rws_match_after", (DL_FUNC) &r_rws_match_after, 2 },
  { NULL, NULL, 0 }
};

/* What R looks up by name when it loads the package: see src/Makevars. */
attribute_visible void R_init_rws(DllInfo* dll)
{
  R_registerRoutines(dll, NULL, call_methods, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);

  rws_init();
}
