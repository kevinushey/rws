#include "rws-internal.h"

/*
 * Each entry point runs its work under R_UnwindProtect(), so that the file
 * and buffers a writer or reader owns are released when R unwinds the stack
 * for an error or an interrupt.
 *
 * The work hands its result back through its call structure. R keeps a
 * reference to whatever the protected function returns, and an object read
 * from a file would be copied on its first modification if it appeared to
 * be referenced from somewhere else.
 */

typedef struct write_call {
  rws_writer writer;
  SEXP target;      /* environment or object */
  const char* path; /* NULL to write to memory */
  int* committed;   /* set when the destination is replaced */
  unsigned flags;
  uint8_t content;
  SEXP failures; /* see force_promises(), or NULL to leave promises alone */
  SEXP wrapper_failures; /* see rws_note_failure(), or NULL to signal errors */
  bool retry;   /* without compression, if there is no memory for it */
  bool retried;
  SEXP result;
} write_call;

static SEXP write_items(void* data)
{
  write_call* call = data;
  rws_writer* w = &call->writer;

  w->wrapper_flags = call->flags;
  if (call->wrapper_failures != NULL) {
    /* those of a write that ran out of memory are noted again */
    SETCAR(call->wrapper_failures, R_NilValue);
    SETCDR(call->wrapper_failures, R_NilValue);
    w->wrapper_failures = call->wrapper_failures;
  }
  rws_write_header(w, call->content);
  if (call->content == RWS_CONTENT_WORKSPACE) {
    w->root_env = call->target;
    rws_write_workspace(w, call->target);
  } else {
    rws_write_object(w, call->target);
  }
  rws_put_u8(w, RWS_END);

  /* compresses the last block, which can also run out of memory */
  if (call->path != NULL)
    rws_writer_flush(w, 1);

  return R_NilValue;
}

static SEXP return_condition(SEXP condition, void* data)
{
  return condition;
}

/* What 'fn' returns, or the condition of the error of 'class' that ends it. */
static SEXP catch_error(SEXP (*fn)(void*), void* data, const char* class)
{
  SEXP classes = PROTECT(Rf_mkString(class));
  SEXP result = R_tryCatch(fn, data, classes, return_condition, NULL, NULL, NULL);
  UNPROTECT(1);
  return result;
}

typedef struct try_call {
  SEXP (*fn)(void*);
  void* data;
  bool done;
} try_call;

/* 'fn' can return a condition that is no error of its own */
static SEXP run_try(void* data)
{
  try_call* call = data;
  SEXP value = call->fn(call->data);
  call->done = true;
  return value;
}

RWS_TAKES(failed, 1)
SEXP rws_try(SEXP (*fn)(void*), void* data, bool* failed)
{
  try_call call = { fn, data, false };
  SEXP value = catch_error(run_try, &call, "error");
  *failed = !call.done;
  return value;
}

/* The handler changes the call that an error made under it reports, so
   opening and committing the file, whose errors a user is most likely to
   see, stay outside of it. It also takes a failure of rws code that a
   wrapper runs, since what this write holds for compression is memory that
   code can have lacked. */
static void write_items_or_retry(write_call* call)
{
  call->writer.restarts = true;
  if (catch_error(write_items, call, "rws_memory_error") == R_NilValue)
    return;

  call->writer.restarts = false;
  rws_writer_restart_file(&call->writer);
  write_items(call);
  call->retried = true;
}

typedef struct force_call {
  SEXP sym;
  SEXP env;
} force_call;

static SEXP force_binding(void* data)
{
  force_call* call = data;
  rws_force_binding(call->sym, call->env);
  return R_NilValue;
}

static SEXP condition_message(void* data)
{
  SEXP condition = data;
  SEXP call = PROTECT(Rf_lang2(Rf_install("conditionMessage"), condition));
  SEXP message = Rf_eval(call, R_BaseEnv);
  UNPROTECT(1);
  return message;
}

/* Each is a character vector of the variable, the class and the message.
   The first cell has the last one as its value, as there can be many. */
SEXP rws_note_failure(SEXP failures, const char* variable, SEXP class, SEXP condition)
{
  SEXP failure = PROTECT(Rf_allocVector(STRSXP, 3));
  SET_STRING_ELT(failure, 0, STRING_ELT(PROTECT(Rf_mkString(variable != NULL ? variable : "")), 0));
  SET_STRING_ELT(failure, 1, class);
  SEXP message = PROTECT(catch_error(condition_message, condition, "error"));
  bool any = TYPEOF(message) == STRSXP && XLENGTH(message) > 0;
  SET_STRING_ELT(failure, 2, any ? STRING_ELT(message, 0) : NA_STRING);

  SEXP last = CAR(failures) != R_NilValue ? CAR(failures) : failures;
  SEXP cell = Rf_cons(failure, R_NilValue);
  SETCDR(last, cell);
  SETCAR(failures, cell);
  UNPROTECT(3);
  return failure;
}

/*
 * Evaluate the promises bound in 'env', and add those that fail after the
 * first cell of the pairlist 'failures': under the name of each, what
 * conditionMessage() gives for the error, or the error that it ends with.
 *
 * A promise can run any code, so each name is looked up when its turn comes,
 * and may be gone. The promises that evaluation adds to 'env' are left alone.
 */
static void force_promises(SEXP env, SEXP failures)
{
  SEXP names = PROTECT(rws_workspace_names(env));
  R_xlen_t n = XLENGTH(names);
  SEXP first = R_NilValue;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP sym = Rf_installTrChar(STRING_ELT(names, i));
    if (!rws_has_binding(sym, env))
      continue;

    rws_binding binding;
    rws_get_binding(sym, env, &binding);
    if (binding.type != RWS_BINDING_DELAYED)
      continue;

    /* A call frame can list a name more than once. Looking it up again
       would retry a failed promise or force its replacement. */
    if (first == R_NilValue) {
      if (n > INT_MAX)
        rws_error("rws: too many bindings");
      first = PROTECT(Rf_match(names, names, 0));
    }
    RWS_TRUSTED_BOUND(XLENGTH(first) == n, "Rf_match() gives a place for each of the names that it is asked for");
    if (INTEGER(first)[i] != i + 1)
      continue;

    force_call call = { sym, env };
    SEXP condition = PROTECT(catch_error(force_binding, &call, "error"));
    if (condition != R_NilValue) {
      SEXP message = PROTECT(catch_error(condition_message, condition, "error"));
      failures = SETCDR(failures, Rf_cons(message, R_NilValue));
      SET_TAG(failures, sym);
      UNPROTECT(1);
    }
    UNPROTECT(1);
  }

  UNPROTECT(first == R_NilValue ? 1 : 2);
}

static SEXP write_body(void* data)
{
  write_call* call = data;
  rws_writer* w = &call->writer;
  bool compress = w->policy.mode != RWS_NONE;

  RWS_TRUSTED_BOUND(
    w->size == 0,
    "run_write() left the writer empty, and R hands the call on to this function as it is"
  );
  if (call->path != NULL)
    rws_writer_open_file(w, call->path, compress);
  else
    rws_writer_open_memory(w);

  /* A promise can change the working directory, so not until opening the
     file has settled where a relative path leads. */
  if (call->failures != NULL)
    force_promises(call->target, call->failures);

  if (call->path != NULL && compress && call->retry)
    write_items_or_retry(call);
  else
    write_items(call);

  if (call->path != NULL)
    rws_writer_commit_file(w, call->committed);
  else
    call->result = rws_writer_commit_memory(w);

  return R_NilValue;
}

static void write_cleanup(void* data, Rboolean jump)
{
  write_call* call = data;
  rws_writer_close(&call->writer);
}

/* R calls this for an error that nothing inside of the write handles, and
   ahead of the handlers of the code that asked for the write, which then
   get the error: see rws_allow_interrupts(). */
static SEXP lift_hold(SEXP condition, void* data)
{
  (void) condition;
  (void) data;
  rws_allow_interrupts();
  return R_NilValue;
}

static SEXP write_and_close(void* data)
{
  write_call* call = data;
  R_UnwindProtect(write_body, call, write_cleanup, call, NULL);
  return call->result;
}

static void check_env(SEXP env)
{
  if (TYPEOF(env) != ENVSXP)
    rws_error("rws: expected an environment, not an object of type '%s'", Rf_type2char(TYPEOF(env)));
}

static SEXP run_write(write_call* call, rws_compression compression)
{
  rws_set_policy(&call->writer, compression);
  call->result = R_NilValue;

  /* nothing allocates between the work storing its result and this
     function returning it, so the result needs no protection */
  if (rws_r.with_error_handler != NULL)
    rws_r.with_error_handler(write_and_close, call, lift_hold, NULL);
  else
    write_and_close(call);
  if (call->retried)
    Rf_warning("rws: not enough memory to compress '%s', so it was saved without compression", call->path);
  return call->result;
}

/* This and rws_save_to() are shared by the R interface and the public C entry points. */
SEXP rws_write_to(
  SEXP object,
  const char* path,
  rws_compression compression,
  bool retry,
  unsigned flags,
  int* committed
)
{
  rws_require_init();

  write_call call;
  memset(&call, 0, sizeof(call));
  call.target = object;
  call.path = path;
  call.committed = committed;
  call.flags = flags;
  call.content = RWS_CONTENT_OBJECT;
  call.retry = retry;
  return run_write(&call, compression);
}

/* Translating a bytes string would turn a warning about a completed save
   or load into an error. */
static const char* message_text(SEXP message)
{
  bool usable = message != NA_STRING && Rf_getCharCE(message) != CE_BYTES;
  return usable ? Rf_translateChar(message) : "the error has no message";
}

static void warn_force_failure(SEXP sym, SEXP message)
{
  bool any = TYPEOF(message) == STRSXP && XLENGTH(message) > 0;
  Rf_warning(
    "rws: cannot evaluate '%s': %s",
    CHAR(PRINTNAME(sym)),
    message_text(any ? STRING_ELT(message, 0) : NA_STRING)
  );
}

/* A variable's object can be the one that failed, or hold it. */
static void warn_failures(SEXP failures, bool saved)
{
  for (SEXP cell = CDR(failures); cell != R_NilValue; cell = CDR(cell)) {
    SEXP failure = CAR(cell);
    const char* variable = CHAR(STRING_ELT(failure, 0));
    const char* class = CHAR(STRING_ELT(failure, 1));
    const char* message = message_text(STRING_ELT(failure, 2));
    Rf_warning(
      saved ? "rws: cannot wrap an object of class '%s' in '%s', so it was saved as it is: %s"
            : "rws: cannot unwrap an object of class '%s' in '%s', so it was loaded still wrapped: %s",
      class,
      variable,
      message
    );
  }
}

void rws_save_to(
  SEXP env,
  const char* path,
  rws_compression compression,
  bool retry,
  bool force,
  unsigned flags,
  int* committed
)
{
  rws_require_init();
  check_env(env);
  SEXP failures = PROTECT(Rf_cons(R_NilValue, R_NilValue));
  SEXP wrapper_failures = PROTECT(Rf_cons(R_NilValue, R_NilValue));

  write_call call;
  memset(&call, 0, sizeof(call));
  call.target = env;
  call.path = path;
  call.committed = committed;
  call.flags = flags;
  call.content = RWS_CONTENT_WORKSPACE;
  call.failures = force ? failures : NULL;
  call.wrapper_failures = wrapper_failures;
  call.retry = retry;
  run_write(&call, compression);

  /* only now that the file is in place, since options(warn = 2) makes
     errors of warnings */
  for (SEXP cell = CDR(failures); cell != R_NilValue; cell = CDR(cell))
    warn_force_failure(TAG(cell), CAR(cell));
  warn_failures(wrapper_failures, true);
  UNPROTECT(2);
}

/* A field added to one of these has to leave it without padding: a byte
   that belongs to no field is one that a caller need not have set, and
   that copy_options() would take for a request. */
typedef char rws_write_options_have_no_padding[
  sizeof(rws_write_options) == 2 * sizeof(unsigned) + 2 * sizeof(int) + sizeof(int*) ? 1 : -1
];
typedef char rws_read_options_have_no_padding[sizeof(rws_read_options) == 2 * sizeof(unsigned) ? 1 : -1];

/* Where each field of the options ends, the last one at the size of the
   structure: the sizes that a caller compiled with this header, or with
   an earlier one, can give. */
static const size_t write_option_ends[] = {
  offsetof(rws_write_options, flags),
  offsetof(rws_write_options, compress),
  offsetof(rws_write_options, force),
  offsetof(rws_write_options, committed),
  sizeof(rws_write_options)
};

static const size_t read_option_ends[] = {
  offsetof(rws_read_options, flags),
  sizeof(rws_read_options)
};

/*
 * Copy the options that a caller gave to 'known', a structure as this
 * library has it, with zeros for what the caller's structure is too short
 * to hold. 'ends' is where each of its 'fields' ends, in order. Returns
 * false if the caller's is the longer one and asks for something past the
 * end of 'known'. See "Options" in rws.h.
 */
static bool copy_options(void* known, const size_t* ends, size_t fields, const void* given, const char* kind)
{
  size_t known_size = ends[fields - 1];
  memset(known, 0, known_size);
  if (given == NULL)
    return true;

  unsigned size;
  RWS_TRUSTED_BOUND(
    RWS_ROOM(given) >= sizeof(size),
    "the options that a caller of the C interface gives begin with their size: see \"Options\" in rws.h"
  );
  memcpy(&size, given, sizeof(size));
  if (size < sizeof(size))
    rws_error("rws: the size of the %s options is not set: see \"Options\" in rws.h", kind);

  /* Part of a field is not a value: half of a pointer is nowhere to
     report to. */
  bool whole = size >= known_size;
  for (size_t i = 0; i < fields && !whole; i++)
    whole = size == ends[i];
  if (!whole)
    rws_error("rws: the size of the %s options ends inside a field: see \"Options\" in rws.h", kind);

  RWS_TRUSTED_BOUND(
    RWS_ROOM(given) >= size,
    "that size is the one of the caller's own structure, which only the caller knows: see \"Options\" in rws.h"
  );
  memcpy(known, given, size < known_size ? size : known_size);

  const unsigned char* bytes = given;
  for (size_t i = known_size; i < size; i++) {
    if (bytes[i] != 0)
      return false;
  }
  return true;
}

static void unsupported_options(const char* kind)
{
  rws_unsupported(
    "rws: the %s options ask for something that rws %d.%d.%d does not have",
    kind,
    RWS_VERSION_MAJOR,
    RWS_VERSION_MINOR,
    RWS_VERSION_PATCH
  );
}

typedef struct read_call {
  rws_reader reader;
  SEXP env;         /* NULL to read an object */
  const char* path; /* NULL to read from memory */
  const void* data RWS_HAS(size);
  size_t size;
  SEXP result;
} read_call;

static SEXP read_body(void* data)
{
  read_call* call = data;
  rws_reader* r = &call->reader;

  if (call->path != NULL)
    rws_reader_open_file(r, call->path);
  else
    rws_reader_open_memory(r, call->data, call->size);

  r->tables = PROTECT(Rf_allocVector(VECSXP, RWS_READER_TABLES));
  rws_reader_init_tables(r);

  RWS_TRUSTED_BOUND(
    r->work_room == 0,
    "read_from() zeroed the call that R hands on to this function, and only rws_reader_start_blocks() sets work_room, which the header calls"
  );
  uint8_t content = rws_read_header(r);
  if ((content == RWS_CONTENT_WORKSPACE) != (call->env != NULL)) {
    /* as for memory: a changed content byte is damage, not the other kind */
    rws_reader_check_ahead(r);
    if (content == RWS_CONTENT_WORKSPACE)
      rws_error("rws: input holds a workspace, not a single object");
    rws_error("rws: input holds a single object, not a workspace");
  }

  SEXP result;
  if (call->env != NULL) {
    r->root_env = call->env;
    SEXP staged = PROTECT(rws_read_workspace(r));
    rws_read_end(r);
    result = rws_assign_workspace(r, staged);
  } else {
    result = PROTECT(rws_read_object(r));
    rws_read_end(r);
  }
  UNPROTECT(2);

  call->result = result;
  return R_NilValue;
}

static void read_cleanup(void* data, Rboolean jump)
{
  read_call* call = data;
  SEXP unlocked = call->reader.unlocked;
  rws_reader_close(&call->reader);
  if (unlocked != NULL)
    R_LockBinding(unlocked, call->env);
}

RWS_TAKES(data, size)
static SEXP read_from(SEXP env, const char* path, const void* data, size_t size, const rws_read_options* given)
{
  rws_read_options options;
  size_t fields = sizeof(read_option_ends) / sizeof(read_option_ends[0]);
  if (!copy_options(&options, read_option_ends, fields, given, "read"))
    unsupported_options("read");
  if (options.flags & ~RWS_NO_UNWRAP)
    rws_unsupported("rws: unknown read flags");

  read_call call;
  memset(&call, 0, sizeof(call));
  call.reader.no_unwrap = (options.flags & RWS_NO_UNWRAP) != 0;
  call.env = env;
  call.path = path;
  call.data = data;
  call.size = size;
  call.result = R_NilValue;

  SEXP failures = PROTECT(env != NULL ? Rf_cons(R_NilValue, R_NilValue) : R_NilValue);
  call.reader.wrapper_failures = env != NULL ? failures : NULL;
  R_UnwindProtect(read_body, &call, read_cleanup, &call, NULL);

  if (env != NULL) {
    PROTECT(call.result);
    warn_failures(failures, false);
    UNPROTECT(1);
  }
  UNPROTECT(1);
  return call.result;
}

/* The public values are not the internal ones: 1 meant balanced before
   the C API had other modes, and has to keep meaning it. */
static rws_compression compression_mode(int compress)
{
  static const rws_compression modes[] = {
    [RWS_COMPRESS_NONE] = RWS_NONE,
    [RWS_COMPRESS_BALANCED] = RWS_BALANCED,
    [RWS_COMPRESS_FAST] = RWS_FAST,
    [RWS_COMPRESS_COMPACT] = RWS_COMPACT,
  };

  if (compress < 0 || (size_t) compress >= sizeof(modes) / sizeof(modes[0]))
    rws_unsupported("rws: %d is not a compression mode", compress);

  return modes[compress];
}

/* Only the in-memory entry points may pass a NULL path to the helpers. */
static void check_path(const char* path)
{
  if (path == NULL)
    rws_error("rws: path must not be NULL");
}

/* What the caller asked for, checked. A caller that writes a file learns
   that nothing was replaced even from a call that fails for its other
   options. */
static rws_write_options write_options(const rws_write_options* given, bool to_file)
{
  rws_require_init();

  rws_write_options options;
  size_t fields = sizeof(write_option_ends) / sizeof(write_option_ends[0]);
  bool supported = copy_options(&options, write_option_ends, fields, given, "write");
  if (!to_file)
    options.committed = NULL;
  if (options.committed != NULL)
    *options.committed = 0;

  if (!supported)
    unsupported_options("write");
  if (options.flags & ~(RWS_PACKAGE_WRAPPERS_ONLY | RWS_NO_WRAP))
    rws_unsupported("rws: unknown write flags");

  return options;
}

/* Minor and patch versions each have two decimal digits of RWS_VERSION. */
typedef char rws_version_fits[RWS_VERSION_MINOR < 100 && RWS_VERSION_PATCH < 100 ? 1 : -1];

/* These two are called before the library is initialized, and before R
   is: they can use nothing of R's. */
int rws_version(void)
{
  return RWS_VERSION;
}

int rws_format_version(void)
{
  return RWS_FORMAT_VERSION;
}

void rws_save(SEXP env, const char* path, const rws_write_options* given)
{
  rws_write_options options = write_options(given, true);
  check_path(path);
  rws_save_to(
    env,
    path,
    compression_mode(options.compress),
    false,
    options.force != 0,
    options.flags,
    options.committed
  );
}

SEXP rws_load(const char* path, SEXP env, const rws_read_options* options)
{
  rws_require_init();
  check_path(path);
  check_env(env);
  /* A database's assignment callback can fail after earlier bindings
     have been committed, even on R versions with native binding APIs. */
  if (rws_env_is_database(env) || Rf_inherits(env, "UserDefinedDatabase"))
    rws_error("rws: cannot load into a user-defined database environment");
  return read_from(env, path, NULL, 0, options);
}

void rws_write(SEXP object, const char* path, const rws_write_options* given)
{
  rws_write_options options = write_options(given, true);
  check_path(path);
  rws_write_to(object, path, compression_mode(options.compress), false, options.flags, options.committed);
}

SEXP rws_read(const char* path, const rws_read_options* options)
{
  rws_require_init();
  check_path(path);
  return read_from(NULL, path, NULL, 0, options);
}

SEXP rws_serialize(SEXP object, const rws_write_options* given)
{
  rws_write_options options = write_options(given, false);
  return rws_write_to(object, NULL, compression_mode(options.compress), false, options.flags, NULL);
}

RWS_TAKES(data, size)
SEXP rws_unserialize(const void* data, size_t size, const rws_read_options* options)
{
  rws_require_init();
  return read_from(NULL, NULL, data, size, options);
}

/* A field added to rws_file_info has to leave it without padding: a caller
   with a shorter structure is given a prefix of this one, byte for byte. */
typedef char rws_file_info_has_no_padding[
  sizeof(rws_file_info) == sizeof(unsigned) + 9 * sizeof(int) + RWS_ENCODING_MAX + 1 ? 1 : -1
];

typedef struct info_call {
  rws_reader reader;
  const char* path;
  rws_file_info info;
} info_call;

static SEXP info_body(void* data)
{
  info_call* call = data;
  rws_reader* r = &call->reader;
  rws_file_info* info = &call->info;

  rws_reader_open_file(r, call->path);

  /* without judging whether this build has the features: what is
     reported is the file's, whoever asks */
  uint8_t content;
  unsigned beyond;
  uint8_t flags = rws_feature_flags(rws_scan_header(r, &content, &beyond));
  uint8_t versions[RWS_WRITER_BYTES];
  rws_read_writer(r, flags, versions);

  /* rws_scan_header() stops at any other */
  info->format = RWS_FORMAT_VERSION;
  info->content = content == RWS_CONTENT_WORKSPACE ? RWS_INFO_WORKSPACE : RWS_INFO_OBJECT;
  info->compressed = (flags & RWS_HEADER_BLOCKS) != 0;
  for (int i = 0; i < 3; i++) {
    info->rws_version[i] = versions[i];
    info->r_version[i] = versions[3 + i];
  }
  memcpy(info->encoding, r->encoding, sizeof(info->encoding));

  return R_NilValue;
}

static void info_cleanup(void* data, Rboolean jump)
{
  info_call* call = data;
  rws_reader_close(&call->reader);
}

void rws_info(const char* path, rws_file_info* info)
{
  rws_require_init();
  check_path(path);
  if (info == NULL)
    rws_error("rws: info must not be NULL");

  unsigned size = info->size;
  if (size < sizeof(size))
    rws_error("rws: the size of the file info is not set: see rws_file_info in rws.h");
  RWS_TRUSTED_BOUND(
    RWS_ROOM(info) >= size,
    "that size is the one of the caller's own structure, which only the caller knows: see rws_file_info in rws.h"
  );

  info_call call;
  memset(&call, 0, sizeof(call));
  call.path = path;
  R_UnwindProtect(info_body, &call, info_cleanup, &call, NULL);

  /* zeros in what a longer structure has past the end of this one */
  call.info.size = size;
  memset(info, 0, size);
  memcpy(info, &call.info, size < sizeof(call.info) ? size : sizeof(call.info));
}
