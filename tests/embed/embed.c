/*
 * Checks that the library works when linked into a program that embeds R,
 * the way a CMake project would use it: build a workspace, save it, load it
 * into another environment, and compare the two.
 *
 * The program is also run under versions of R other than the one it was
 * built with, so the workspace has in it something for each thing that
 * rws_init() chooses how to do: see src/rws-compat.c.
 */

#include <fenv.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef RWS_TEST_WRAP_FSYNC
#include <sys/stat.h>
#include <sys/types.h>
#endif

/* Ahead of R's headers, which MSVC would otherwise not take as C. */
#include "rws.h"

#include <Rembedded.h>
#include <Rinternals.h>
#include <R_ext/Altrep.h>
#ifndef _WIN32
#define R_INTERFACE_PTRS
#include <Rinterface.h>
#include <R_ext/GraphicsEngine.h> /* R_interrupts_pending */
#endif
#include <R_ext/Parse.h>

static SEXP evaluate(const char* code, SEXP env)
{
  ParseStatus status;
  SEXP text = PROTECT(Rf_mkString(code));
  SEXP exprs = PROTECT(R_ParseVector(text, -1, &status, R_NilValue));
  if (status != PARSE_OK)
    Rf_error("cannot parse '%s'", code);

  SEXP result = R_NilValue;
  for (R_xlen_t i = 0; i < XLENGTH(exprs); i++)
    result = Rf_eval(VECTOR_ELT(exprs, i), env);

  UNPROTECT(2);
  return result;
}

/* Sets one of the library's switches, or removes it where 'value' is NULL.
   The library reads its switches from the environment of the C library it
   was built with, which is this program's and need not be R's: R for
   Windows before 4.2 uses msvcrt.dll, and each C library there keeps a
   copy of the environment of its own. The switch is set in R's too, which
   is where the R package reads it when the test compares with that. */
static void set_switch(const char* name, const char* value)
{
  char code[128];
  if (value != NULL)
    snprintf(code, sizeof(code), "Sys.setenv(%s = '%s')", name, value);
  else
    snprintf(code, sizeof(code), "Sys.unsetenv('%s')", name);
  evaluate(code, R_BaseEnv);

#ifdef _WIN32
  char setting[128];
  snprintf(setting, sizeof(setting), "%s=%s", name, value != NULL ? value : "");
  if (_putenv(setting) != 0)
    Rf_error("cannot set '%s' in the environment of this program", name);
#endif
}

#if defined(FE_DOWNWARD) && defined(FE_TONEAREST)
#if defined(__x86_64__) && defined(__GNUC__)
#include <xmmintrin.h>
#endif

/* The rounding mode that arithmetic on doubles goes by, which on x86-64
   is the one in MXCSR. fesetround() sets it there and in the x87 control
   word, and the fegetround() of mingw-w64 and of glibc reads the control
   word alone. R for Windows resets that word at each eval(), with the
   fninit in src/main/eval.c, so there fegetround() says to nearest of a
   mode that is still directed. This is what musl's fegetround() does:
   the two bits sit three places higher in MXCSR. */
static int rounding_mode(void)
{
#if defined(__x86_64__) && defined(__GNUC__)
  return (int) (_mm_getcsr() >> 3) & (FE_TONEAREST | FE_DOWNWARD | FE_UPWARD | FE_TOWARDZERO);
#else
  return fegetround();
#endif
}

typedef struct rounded_read {
  SEXP bytes;
  int mode; /* that the read left, or -1 if it failed */
} rounded_read;

/* R_tryCatchError() leaves even a body that returns by a longjmp(), which
   on x86-64 macOS puts back the rounding mode of the setjmp(). So the mode
   that a read leaves is taken here, and not after the call. */
static SEXP read_and_note_mode(void* data)
{
  rounded_read* read = data;
  read->mode = -1;
  SEXP x = rws_unserialize(RAW(read->bytes), (size_t) XLENGTH(read->bytes), NULL);
  read->mode = rounding_mode();
  return x;
}
#endif

static SEXP note_error(SEXP condition, void* data);
static SEXP note_message(SEXP condition, void* data);

typedef struct class_check {
  const char* class;
  int caught;
  int inherited;
} class_check;

/* The handler of an error that is to be of a class, and an rws_error. */
static SEXP check_class(SEXP condition, void* data)
{
  class_check* check = data;
  check->caught = 1;
  check->inherited = Rf_inherits(condition, check->class) && Rf_inherits(condition, "rws_error");
  return R_NilValue;
}

typedef struct file_call {
  SEXP env;
  const char* path;
  int committed;
} file_call;

static rws_write_options writing(int compress, unsigned flags, int* committed)
{
  rws_write_options options = RWS_WRITE_OPTIONS_INIT;
  options.compress = compress;
  options.flags = flags;
  options.committed = committed;
  return options;
}

static rws_read_options reading(unsigned flags)
{
  rws_read_options options = RWS_READ_OPTIONS_INIT;
  options.flags = flags;
  return options;
}

#ifdef RWS_TEST_WRAP_FSYNC
static SEXP new_workspace(void);
static int fail_sync_call;
static int sync_calls;
static const char* sync_path;
static dev_t old_device;
static ino_t old_inode;
static dev_t new_device;
static ino_t new_inode;
static int sync_stage;
static int sync_order_ok;
int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
  sync_calls++;
  if (sync_path != NULL) {
    struct stat synced, destination;
    if (fstat(fd, &synced) != 0 || stat(sync_path, &destination) != 0) {
      sync_order_ok = 0;
    } else if (S_ISREG(synced.st_mode)) {
      if (sync_stage != 0 || destination.st_dev != old_device ||
          destination.st_ino != old_inode || synced.st_ino == old_inode)
        sync_order_ok = 0;
      new_device = synced.st_dev;
      new_inode = synced.st_ino;
      sync_stage = 1;
    } else if (S_ISDIR(synced.st_mode)) {
      if (sync_stage != 1 || destination.st_dev != new_device ||
          destination.st_ino != new_inode)
        sync_order_ok = 0;
      sync_stage = 2;
    } else {
      sync_order_ok = 0;
    }
  }
  if (sync_calls == fail_sync_call) {
    errno = EIO;
    return -1;
  }
  return __real_fsync(fd);
}

static SEXP write_with_sync_failure(void* data)
{
  file_call* call = data;
  SEXP value = Rf_eval(Rf_install("value"), call->env);
  int compress = Rf_asLogical(Rf_eval(Rf_install("compressed"), call->env));
  rws_write_options options = writing(compress ? RWS_COMPRESS_BALANCED : RWS_COMPRESS_NONE, 0, &call->committed);
  rws_write(value, call->path, &options);
  return R_NilValue;
}

static int sync_failure_fails(void)
{
  SEXP env = PROTECT(new_workspace());
  evaluate("path <- tempfile(); value <- 'after'; old <- options(warn = 2)", env);
  SEXP path = Rf_eval(Rf_install("path"), env);
  SEXP old_value = PROTECT(Rf_mkString("before"));
  SEXP new_value = Rf_eval(Rf_install("value"), env);
  file_call call = { env, CHAR(STRING_ELT(path, 0)), -1 };

  int failed = 0;
  for (int mode = 0; mode < 2; mode++) {
    Rf_defineVar(Rf_install("compressed"), Rf_ScalarLogical(mode), env);

    /* A file sync error leaves the old file in place. A directory sync
       error comes after replacement, even when the warning is fatal. */
    for (int failure = 0; failure <= 2; failure++) {
      rws_write(old_value, call.path, NULL);
      struct stat previous;
      if (stat(call.path, &previous) != 0)
        Rf_error("cannot stat the saved file");
      old_device = previous.st_dev;
      old_inode = previous.st_ino;
      sync_calls = 0;
      sync_stage = 0;
      sync_order_ok = 1;
      sync_path = call.path;
      fail_sync_call = failure;
      call.committed = -1;
      class_check sync = { "rws_io_error", 0, 0 };
      R_tryCatchError(write_with_sync_failure, &call, check_class, &sync);
      int caught = sync.caught;
      fail_sync_call = 0;
      sync_path = NULL;

      int replaced = failure != 1;
      int calls = replaced ? 2 : 1;
      SEXP written = PROTECT(rws_read(call.path, NULL));
      /* the warning about a directory is R's error once warn = 2 makes it one */
      if (caught != (failure != 0) || sync.inherited != (failure == 1) || call.committed != replaced ||
          sync_calls != calls || sync_stage != calls || !sync_order_ok ||
          !R_compute_identical(written, replaced ? new_value : old_value, 0))
        failed = 1;
      UNPROTECT(1);
    }
  }
  evaluate("options(old)", env);
  SEXP no_temps = PROTECT(evaluate(
    "length(list.files(dirname(path), pattern = paste0('^', basename(path), '[.]'))) == 0L",
    env
  ));
  if (Rf_asLogical(no_temps) != TRUE)
    failed = 1;
  evaluate("unlink(path)", env);
  if (failed)
    printf("FAILED: file and directory sync order or failed-sync cleanup\n");
  UNPROTECT(3);
  return failed;
}
#endif

/* The first 64 feature bits in the output of this writer. */
static uint64_t header_features(SEXP bytes)
{
  if (XLENGTH(bytes) < 15 || RAW(bytes)[9] != RWS_FORMAT_VERSION || RAW(bytes)[10] < 4)
    Rf_error("unexpected rws header");

  size_t length = RAW(bytes)[10] < 8 ? RAW(bytes)[10] : 8;
  if ((size_t) XLENGTH(bytes) < 11 + length)
    Rf_error("unexpected rws header");
  uint64_t features = 0;
  memcpy(&features, RAW(bytes) + 11, length);
  return features;
}

static SEXP new_workspace(void)
{
  return evaluate("new.env(parent = globalenv())", R_BaseEnv);
}

static const char* const workspace =
  "x <- runif(1000);"
  "y <- x;"
  "df <- data.frame(a = 1:3, b = letters[1:3]);"
  "f <- function(n) x[seq_len(n)];"
  "compiled <- compiler::cmpfun(function(n) n + 1);"
  "note <- x;"
  "attr(note, 'note') <- 'a copy with an attribute, which R makes a wrapper';"
  "nested <- new.env(hash = TRUE, size = 29L);"
  "nested$x <- x;"
  "delayedAssign('delayed', x[[1]] + 1);"
  "delayedAssign('forced', 6 * 7);"
  "forced;"
  "makeActiveBinding('active', function() 42, environment());"
  "frame <- (function(a, b = 2, ...) environment())(1 + 1, , x)";

/* Each is evaluated where 'saved' and 'loaded' are the two workspaces and
   'names' is what rws_load() returned, and is to give TRUE. */
static const char* const checks[] = {
  "setequal(names, ls(saved, all.names = TRUE))",
  "setequal(names, ls(loaded, all.names = TRUE))",
  "identical(loaded$x, saved$x)",
  "identical(loaded$df, saved$df)",
  "identical(loaded$f(3), saved$x[1:3])",
  "identical(environment(loaded$f), loaded)",
  "identical(loaded$compiled(1), 2)",
  "identical(parent.env(loaded$nested), loaded)",
  "identical(loaded$nested$x, saved$x)",
  "identical(eval(quote(substitute(delayed)), loaded), quote(x[[1]] + 1))",
  "identical(loaded$delayed, saved$x[[1]] + 1)",
  "identical(eval(quote(substitute(forced)), loaded), quote(6 * 7))",
  "identical(loaded$forced, 42)",
  "bindingIsActive('active', loaded)",
  "identical(loaded$active, 42)",
  "identical(eval(quote(substitute(a)), loaded$frame), quote(1 + 1))",
  "identical(eval(quote(c(missing(a), missing(b))), loaded$frame), c(FALSE, TRUE))",
  "identical(loaded$frame$b, 2)",
  "identical(eval(quote(list(...)), loaded$frame), list(saved$x))",
  "identical(loaded$note, saved$note)"
};

/* Whether the R that is running is the R whose home this is, going by a
   file of that installation. A program that loaded the library of the R
   it was built with under every R would pass all of the checks above. */
static const char* const runs_the_r_at_home =
  "identical("
  "  as.character(getRversion()),"
  "  unname(read.dcf(file.path(R.home('library'), 'base', 'DESCRIPTION'), 'Version')[1, 1])"
  ")";

/* Whether changing 'x' in 'untouched', a workspace that nothing has looked
   into since it was loaded, leaves 'y' there as it was. Before R 4.0 that
   takes the reader's having said that the two are one vector, and looking
   at either says so as well. */
static const char* const changing_one_leaves_the_other =
  "{ evalq(x[[1]] <- -1, untouched); identical(untouched$y, saved$y) }";

/* Save 'saved', load it into a new environment, and compare the two. */
static int round_trip_fails(SEXP saved, const rws_write_options* options)
{
  /* a file of this process's own: several of these may run at once */
  SEXP file = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  const char* path = CHAR(STRING_ELT(file, 0));
  rws_save(saved, path, options);

  /* a variable in the way of the active binding, which has to go first */
  SEXP loaded = PROTECT(new_workspace());
  evaluate("active <- 'in the way'", loaded);

  SEXP names = PROTECT(rws_load(path, loaded, NULL));
  SEXP untouched = PROTECT(new_workspace());
  rws_load(path, untouched, NULL);
  remove(path);

  /* 'x' and 'y' were one vector when saved, and must be one vector again */
  SEXP x = Rf_eval(Rf_install("x"), loaded);
  SEXP y = Rf_eval(Rf_install("y"), loaded);
  int failed = x != y;
  if (failed)
    printf("FAILED: 'x' and 'y' are no longer one vector\n");

  Rf_defineVar(Rf_install("saved"), saved, R_GlobalEnv);
  Rf_defineVar(Rf_install("loaded"), loaded, R_GlobalEnv);
  Rf_defineVar(Rf_install("names"), names, R_GlobalEnv);
  Rf_defineVar(Rf_install("untouched"), untouched, R_GlobalEnv);

  if (Rf_asLogical(evaluate(changing_one_leaves_the_other, R_GlobalEnv)) != TRUE) {
    printf("FAILED: changing 'x' changed 'y'\n");
    failed = 1;
  }

  for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
    if (Rf_asLogical(evaluate(checks[i], R_GlobalEnv)) == TRUE)
      continue;

    printf("FAILED: %s\n", checks[i]);
    failed = 1;
  }

  UNPROTECT(4);
  return failed;
}

static const rws_write_options compact = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_COMPACT };

static const struct {
  int value;
  const char* name; /* of the same mode in R */
} compression_modes[] = {
  { RWS_COMPRESS_NONE, "none" },
  { RWS_COMPRESS_BALANCED, "balanced" },
  { RWS_COMPRESS_FAST, "fast" },
  { RWS_COMPRESS_COMPACT, "compact" },
};

/* In the flags byte, bit 0 marks compression and bit 5 payload reuse.
   'balanced' and 'fast' give the flags expected for those modes. Where the
   R package is there to compare with, each mode must also write what
   the R function writes in the same mode. */
static int compression_case_fails(SEXP object, int balanced, int fast)
{
  const uint64_t expected[] = { 0x00, balanced, fast, 0x21 };
  SEXP env = PROTECT(new_workspace());
  Rf_defineVar(Rf_install("object"), object, env);
  int compare = getenv("RWS_TEST_PACKAGE") != NULL;
  if (compare)
    evaluate("loadNamespace('rws', lib.loc = Sys.getenv('RWS_TEST_PACKAGE'))", env);

  R_xlen_t last = XLENGTH(object) - 1;
  int failed = 0;
  for (size_t i = 0; i < sizeof(compression_modes) / sizeof(compression_modes[0]); i++) {
    rws_write_options options = { .size = sizeof(rws_write_options), .compress = compression_modes[i].value };
    SEXP bytes = PROTECT(rws_serialize(object, &options));
    SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
    if ((header_features(bytes) & 0x21) != expected[i] || !R_compute_identical(object, out, 0) ||
        VECTOR_ELT(out, 0) == VECTOR_ELT(out, last)) {
      printf("FAILED: compression mode %d did not write as %s mode\n", options.compress,
             compression_modes[i].name);
      failed = 1;
    }

    if (compare) {
      char code[64];
      snprintf(code, sizeof(code), "rws::rws_serialize(object, compress = '%s')", compression_modes[i].name);
      SEXP written = PROTECT(evaluate(code, env));
      if (!R_compute_identical(bytes, written, 0)) {
        printf("FAILED: compression mode %d did not write what R writes in %s mode\n",
               options.compress, compression_modes[i].name);
        failed = 1;
      }
      UNPROTECT(1);
    }
    UNPROTECT(2);
  }

  rws_write_options none = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_NONE };
  SEXP plain = PROTECT(rws_serialize(object, &none));
  SEXP defaults = PROTECT(rws_serialize(object, NULL));
  if (!R_compute_identical(plain, defaults, 0)) {
    printf("FAILED: no options did not write as no compression\n");
    failed = 1;
  }

  UNPROTECT(3);
  return failed;
}

typedef struct mode_call {
  int mode;
  int refused; /* with the error that names the mode */
} mode_call;

static SEXP serialize_in_mode(void* data)
{
  rws_write_options options = { .size = sizeof(rws_write_options), .compress = ((mode_call*) data)->mode };
  return rws_serialize(R_NilValue, &options);
}

static SEXP mode_error(SEXP condition, void* data)
{
  mode_call* call = data;
  char expected[64];
  snprintf(expected, sizeof(expected), "rws: %d is not a compression mode", call->mode);

  SEXP code = PROTECT(Rf_lang2(Rf_install("conditionMessage"), condition));
  SEXP message = PROTECT(Rf_eval(code, R_BaseEnv));
  call->refused = !strcmp(CHAR(STRING_ELT(message, 0)), expected) &&
    Rf_inherits(condition, "rws_unsupported_error");
  UNPROTECT(2);
  return R_NilValue;
}

/* A value that names no mode is an error, not a guess at one. */
static int unknown_mode_fails(void)
{
  const int modes[] = { -1, 4 };
  int failed = 0;
  for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
    mode_call call = { modes[i], 0 };
    R_tryCatchError(serialize_in_mode, &call, mode_error, &call);
    if (!call.refused) {
      printf("FAILED: compression mode %d was not refused\n", modes[i]);
      failed = 1;
    }
  }
  return failed;
}

static SEXP save_with_status(void* data)
{
  file_call* call = data;
  rws_write_options options = writing(RWS_COMPRESS_NONE, 0, &call->committed);
  options.force = 1;
  rws_save(call->env, call->path, &options);
  return R_NilValue;
}

/* An error on either side of replacement must leave the caller able to
   distinguish a failed save from a completed one. */
static int commit_status_fails(void)
{
  SEXP file = PROTECT(evaluate("tempfile()", R_BaseEnv));
  SEXP env = PROTECT(new_workspace());
  file_call call = { env, CHAR(STRING_ELT(file, 0)), -1 };
  int caught = 0;

  evaluate("old <- options(warn = 2); delayedAssign('x', stop('pending'))", env);
  R_tryCatchError(save_with_status, &call, note_error, &caught);
  evaluate("options(old)", env);
  int failed = !caught || call.committed != 1;
  if (!failed) {
    SEXP loaded = PROTECT(new_workspace());
    rws_load(call.path, loaded, NULL);
    failed = !Rf_asLogical(evaluate("exists('x', inherits = FALSE)", loaded));
    UNPROTECT(1);
  }

  call.env = R_NilValue;
  caught = 0;
  R_tryCatchError(save_with_status, &call, note_error, &caught);
  if (!caught || call.committed != 0)
    failed = 1;
  rws_write_options plain = writing(RWS_COMPRESS_NONE, 0, &call.committed);
  rws_write(R_NilValue, call.path, &plain);
  if (call.committed != 1)
    failed = 1;

  /* there is no file to replace */
  call.committed = -1;
  rws_serialize(R_NilValue, &plain);
  if (call.committed != -1)
    failed = 1;
  if (failed)
    printf("FAILED: incorrect status after writing a file\n");
  remove(call.path);
  UNPROTECT(2);
  return failed;
}

/* One of the operations, by what it is given: 'bytes' to read, 'path'
   to write a file, and neither to write to memory. */
typedef struct options_call {
  const void* options;
  SEXP bytes;
  const char* path;
} options_call;

static SEXP use_options(void* data)
{
  options_call* call = data;
  if (call->bytes != NULL)
    return rws_unserialize(RAW(call->bytes), (size_t) XLENGTH(call->bytes), call->options);

  if (call->path == NULL)
    return rws_serialize(R_NilValue, call->options);

  rws_write(R_NilValue, call->path, call->options);
  return R_NilValue;
}

/* 'expected' is the message of the error that the call is to end with,
   or "" if it is to succeed. Options without a size, or with one that no
   structure has, are a mistake of the caller's; any other error is of a
   request that the library lacks. */
static int options_message_fails(const void* options, SEXP bytes, const char* path, const char* expected)
{
  options_call call = { options, bytes, path };
  char message[256] = "";
  R_tryCatchError(use_options, &call, note_message, message);
  if (strcmp(message, expected)) {
    printf("FAILED: options gave '%s', not '%s'\n", message, expected);
    return 1;
  }
  if (expected[0] == '\0')
    return 0;

  int mistaken = strstr(expected, "is not set") != NULL || strstr(expected, "inside a field") != NULL;
  class_check any = { "rws_error", 0, 0 };
  class_check lacking = { "rws_unsupported_error", 0, 0 };
  R_tryCatchError(use_options, &call, check_class, &any);
  R_tryCatchError(use_options, &call, check_class, &lacking);
  if (any.inherited && lacking.inherited == !mistaken)
    return 0;

  printf("FAILED: the error '%s' is not of the class for it\n", expected);
  return 1;
}

/* What a caller compiled with a later header could have: the structures
   of this one, and a field after each that this library has not got. */
typedef struct later_write_options {
  rws_write_options known;
  size_t limit;
} later_write_options;

typedef struct later_read_options {
  rws_read_options known;
  unsigned limit;
  unsigned other;
} later_read_options;

/* A caller and a library can be compiled with options of different sizes:
   see "Options" in rws.h. */
static int option_sizes_fail(void)
{
  SEXP bytes = PROTECT(rws_serialize(R_NilValue, NULL));
  SEXP file = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  const char* path = CHAR(STRING_ELT(file, 0));
  const char* unsized_write = "rws: the size of the write options is not set: see \"Options\" in rws.h";
  const char* unsized_read = "rws: the size of the read options is not set: see \"Options\" in rws.h";
  char unsupported_write[256];
  char unsupported_read[256];
  const char* unsupported = "rws: the %s options ask for something that rws %d.%d.%d does not have";
  snprintf(unsupported_write, 256, unsupported, "write", RWS_VERSION_MAJOR, RWS_VERSION_MINOR, RWS_VERSION_PATCH);
  snprintf(unsupported_read, 256, unsupported, "read", RWS_VERSION_MAJOR, RWS_VERSION_MINOR, RWS_VERSION_PATCH);
  int failed = 0;

  /* A structure of zeros has no size, and nor has one that was
     initialized by position, as rws_options once was. */
  rws_write_options zeros = { 0 };
  rws_write_options positional = { RWS_COMPRESS_COMPACT };
  rws_read_options unread = { 0 };
  failed |= options_message_fails(&zeros, NULL, NULL, unsized_write);
  failed |= options_message_fails(&positional, NULL, NULL, unsized_write);
  failed |= options_message_fails(&unread, bytes, NULL, unsized_read);

  /* A caller compiled with an earlier header has a shorter structure.
     What lies after it is not the library's to read: here, a mode that
     is none, and somewhere to report to that must be left alone. */
  int committed = -1;
  rws_write_options shorter = writing(99, RWS_NO_UNWRAP, &committed);
  shorter.size = offsetof(rws_write_options, flags);
  failed |= options_message_fails(&shorter, NULL, path, "");
  shorter.size = offsetof(rws_write_options, compress);
  failed |= options_message_fails(&shorter, NULL, path, "rws: unknown write flags");
  shorter.flags = RWS_NO_WRAP;
  failed |= options_message_fails(&shorter, NULL, path, "");
  shorter.size = offsetof(rws_write_options, force);
  failed |= options_message_fails(&shorter, NULL, path, "rws: 99 is not a compression mode");
  if (committed != -1) {
    printf("FAILED: a field past the size of the options was used\n");
    failed = 1;
  }

  rws_read_options unflagged = reading(RWS_NO_WRAP);
  unflagged.size = offsetof(rws_read_options, flags);
  failed |= options_message_fails(&unflagged, bytes, NULL, "");

  /* A size that ends inside a field is no structure's, and part of a
     field is not a value: the library would write through the half of
     'committed' that it was given. */
  const char* inside_write = "rws: the size of the write options ends inside a field: see \"Options\" in rws.h";
  const char* inside_read = "rws: the size of the read options ends inside a field: see \"Options\" in rws.h";
  const size_t inside[] = {
    offsetof(rws_write_options, flags) + 1,
    offsetof(rws_write_options, compress) + 2,
    offsetof(rws_write_options, force) + 3,
    offsetof(rws_write_options, committed) + 1,
    offsetof(rws_write_options, committed) + sizeof(int*) / 2,
    offsetof(rws_write_options, progress) + 1,
    offsetof(rws_write_options, refhook) + sizeof(rws_refhook_fn) / 2,
    sizeof(rws_write_options) - 1
  };
  committed = -1;
  rws_write_options partial = writing(RWS_COMPRESS_NONE, 0, &committed);
  for (size_t i = 0; i < sizeof(inside) / sizeof(inside[0]); i++) {
    partial.size = (unsigned) inside[i];
    failed |= options_message_fails(&partial, NULL, path, inside_write);
    failed |= options_message_fails(&partial, NULL, NULL, inside_write);
  }
  if (committed != -1) {
    printf("FAILED: a field that the size of the options ends inside was used\n");
    failed = 1;
  }
  partial.size = offsetof(rws_write_options, committed);
  failed |= options_message_fails(&partial, NULL, path, "");
  unflagged.size = offsetof(rws_read_options, flags) + 1;
  failed |= options_message_fails(&unflagged, bytes, NULL, inside_read);
  unflagged.size = offsetof(rws_read_options, refhook) + 1;
  failed |= options_message_fails(&unflagged, bytes, NULL, inside_read);

  /* With nothing after them at all, a read past the size that the caller
     gave is one that AddressSanitizer reports. */
  unsigned* sized = malloc(sizeof(unsigned));
  unsigned* flagged = malloc(2 * sizeof(unsigned));
  if (sized == NULL || flagged == NULL) {
    printf("FAILED: no memory for the shortest options\n");
    failed = 1;
  } else {
    sized[0] = (unsigned) sizeof(unsigned);
    flagged[0] = (unsigned) (2 * sizeof(unsigned));
    flagged[1] = 0;
    failed |= options_message_fails(sized, NULL, NULL, "");
    failed |= options_message_fails(sized, bytes, NULL, "");
    failed |= options_message_fails(flagged, NULL, NULL, "");
  }
  free(sized);
  free(flagged);

  /* A caller compiled with a later header has a longer one, which is
     fine as long as it asks for nothing in the rest of it. */
  later_write_options later_write;
  later_write.known = writing(RWS_COMPRESS_BALANCED, 0, &committed);
  later_write.known.size = sizeof(later_write);
  later_write.limit = 0;
  failed |= options_message_fails(&later_write, NULL, path, "");
  if (committed != 1) {
    printf("FAILED: the fields of longer options were not used\n");
    failed = 1;
  }
  later_write.known.compress = 99;
  failed |= options_message_fails(&later_write, NULL, path, "rws: 99 is not a compression mode");

  /* The caller is told that nothing was replaced, too. */
  remove(path);
  committed = -1;
  later_write.known.compress = RWS_COMPRESS_BALANCED;
  later_write.limit = 1;
  failed |= options_message_fails(&later_write, NULL, path, unsupported_write);
  FILE* written = fopen(path, "rb");
  if (committed != 0 || written != NULL) {
    printf("FAILED: options that the library cannot honor were not refused before writing\n");
    failed = 1;
  }
  if (written != NULL)
    fclose(written);

  later_read_options later_read;
  later_read.known = reading(RWS_NO_UNWRAP);
  later_read.known.size = sizeof(later_read);
  later_read.limit = 0;
  later_read.other = 0;
  failed |= options_message_fails(&later_read, bytes, NULL, "");
  later_read.known.flags = RWS_NO_WRAP;
  failed |= options_message_fails(&later_read, bytes, NULL, "rws: unknown read flags");
  later_read.other = 1;
  failed |= options_message_fails(&later_read, bytes, NULL, unsupported_read);

  remove(path);
  UNPROTECT(2);
  return failed;
}

typedef struct naming_state {
  SEXP object; /* the one to name */
  int asked;   /* calls of the hook of a write */
  int found;   /* and of a read */
} naming_state;

typedef struct progress_state {
  int reports; /* calls of the hook */
  int stop;    /* the one that stops the write */
  unsigned long long written;
} progress_state;

static SEXP name_object(SEXP x, void* data)
{
  naming_state* state = data;
  state->asked++;
  return x == state->object ? Rf_mkString("the object") : R_NilValue;
}

static SEXP find_object(SEXP name, void* data)
{
  naming_state* state = data;
  state->found++;
  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1 || strcmp(CHAR(STRING_ELT(name, 0)), "the object") != 0)
    Rf_error("an unknown name");
  return state->object;
}

static int count_reports(unsigned long long written, void* data)
{
  progress_state* state = data;
  state->written = written;
  return ++state->reports == state->stop;
}

/* As options_message_fails(), for one call, and an error of no other class
   than "rws_error". */
static SEXP note_hook_error(SEXP condition, void* data)
{
  if (Rf_inherits(condition, "rws_error") && !Rf_inherits(condition, "rws_unsupported_error"))
    note_message(condition, data);
  return R_NilValue;
}

static int hook_message_fails(const void* options, SEXP bytes, const char* path, const char* expected)
{
  options_call call = { options, bytes, path };
  char message[256] = "";
  R_tryCatchError(use_options, &call, note_hook_error, message);
  if (strcmp(message, expected) == 0)
    return 0;

  printf("FAILED: hooks gave '%s', not '%s'\n", message, expected);
  return 1;
}

/* The hooks of a write and of a read: see "Hooks" in rws.h. */
static int hooks_fail(void)
{
  SEXP file = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  const char* path = CHAR(STRING_ELT(file, 0));
  SEXP env = PROTECT(new_workspace());
  evaluate("named <- new.env(); other <- new.env(parent = named); x <- list(named, other, named)", env);
  SEXP x = Rf_eval(Rf_install("x"), env);

  naming_state state = { VECTOR_ELT(x, 0), 0, 0 };
  progress_state progress = { 0, 0, 0 };
  int committed = -1;
  rws_write_options writing_hooked = writing(RWS_COMPRESS_BALANCED, 0, &committed);
  writing_hooked.progress = count_reports;
  writing_hooked.progress_data = &progress;
  writing_hooked.refhook = name_object;
  writing_hooked.refhook_data = &state;
  rws_read_options reading_hooked = reading(0);
  reading_hooked.refhook = find_object;
  reading_hooked.refhook_data = &state;

  int failed = 0;
  SEXP bytes = PROTECT(rws_serialize(x, &writing_hooked));
  if (state.asked != 2 || progress.reports != 1 || progress.written != (unsigned long long) XLENGTH(bytes)) {
    printf("FAILED: rws_serialize() did not call its hooks as rws.h says\n");
    failed = 1;
  }

  for (int i = 0; i < 2; i++) {
    SEXP read;
    state.found = 0;
    if (i == 0) {
      read = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), &reading_hooked));
    } else {
      rws_write(x, path, &writing_hooked);
      read = PROTECT(rws_read(path, &reading_hooked));
    }
    if (state.found != 1 || VECTOR_ELT(read, 0) != state.object || VECTOR_ELT(read, 2) != state.object ||
        VECTOR_ELT(read, 1) == VECTOR_ELT(x, 1)) {
      printf("FAILED: the hook of a read did not find the object that was named\n");
      failed = 1;
    }
    UNPROTECT(1);
  }

  /* a workspace too, whose own environment has no name */
  state.asked = 0;
  rws_save(env, path, &writing_hooked);
  SEXP loaded = PROTECT(new_workspace());
  rws_load(path, loaded, &reading_hooked);
  if (state.asked != 2 || Rf_eval(Rf_install("named"), loaded) != state.object) {
    printf("FAILED: rws_save() and rws_load() did not use their hooks\n");
    failed = 1;
  }

  /* The last report is ahead of the move to 'path', so the write can
     still be stopped there. */
  const char* stopped = "rws: the write was stopped by its progress hook";
  remove(path);
  progress.reports = 0;
  progress.stop = 1;
  failed |= hook_message_fails(&writing_hooked, NULL, path, stopped);
  FILE* written = fopen(path, "rb");
  if (committed != 0 || written != NULL) {
    printf("FAILED: a write that was stopped put its file in place\n");
    failed = 1;
  }
  if (written != NULL)
    fclose(written);

  /* What a caller compiled with an earlier header has after its structure
     is no hook. */
  progress.reports = state.asked = 0;
  writing_hooked.size = offsetof(rws_write_options, progress);
  failed |= options_message_fails(&writing_hooked, NULL, path, "");
  if (committed != 1) {
    printf("FAILED: options without hooks did not write a file\n");
    failed = 1;
  }
  reading_hooked.size = offsetof(rws_read_options, refhook);
  failed |= hook_message_fails(
    &reading_hooked,
    bytes,
    NULL,
    "rws: input refers to objects that only a reference hook can find, and there is none"
  );
  if (progress.reports != 0 || state.asked != 0) {
    printf("FAILED: a hook past the size of the options was called\n");
    failed = 1;
  }

  remove(path);
  UNPROTECT(4);
  return failed;
}

/* A promise is evaluated before it is saved where the options say so, and only there. */
static int force_fails(void)
{
  const rws_write_options plain = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_NONE };
  const rws_write_options force = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_NONE, .force = 1 };
  /* as from a caller whose structure ends before the field */
  const rws_write_options outside = { .size = offsetof(rws_write_options, force), .force = 1 };
  const rws_write_options* const options[] = { NULL, &plain, &outside, &force };

  SEXP file = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  const char* path = CHAR(STRING_ELT(file, 0));
  SEXP saved = PROTECT(new_workspace());
  evaluate("evaluated <- FALSE; delayedAssign('x', { evaluated <- TRUE; 42 })", saved);

  int failed = 0;
  for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
    rws_save(saved, path, options[i]);
    SEXP loaded = PROTECT(new_workspace());
    rws_load(path, loaded, NULL);

    int evaluated = Rf_asLogical(Rf_eval(Rf_install("evaluated"), loaded));
    if (evaluated != (options[i] == &force) || Rf_asReal(evaluate("x", loaded)) != 42) {
      printf("FAILED: a promise was not saved as options %d say\n", (int) i);
      failed = 1;
    }
    UNPROTECT(1);
  }

  remove(path);
  UNPROTECT(2);
  return failed;
}

/* Both searches find adjacent copies. Only the full search looks
   past a vector that matches the sample but differs elsewhere. */
static int compression_fails(void)
{
  SEXP cases = PROTECT(evaluate(
    "local({ set.seed(135); x <- cumsum(sample.int(8L, 65536L, TRUE)); "
    "list(list(x, x[]), list(x, replace(x, 100L, -1L), x[])) })",
    R_BaseEnv
  ));
  int failed = compression_case_fails(VECTOR_ELT(cases, 0), 0x21, 0x21)
    || compression_case_fails(VECTOR_ELT(cases, 1), 0x01, 0x01);
  /* Only balanced mode can switch from the sample to the full search. */
  set_switch("RWS_DEDUP_PAYLOADS", "1");
  failed |= compression_case_fails(VECTOR_ELT(cases, 1), 0x21, 0x01);
  set_switch("RWS_DEDUP_PAYLOADS", NULL);
  UNPROTECT(1);
  return failed;
}

/* A character vector whose element or length method changes an
   unsampled integer in an earlier vector, held in data1 or data2. */
static R_xlen_t metadata_length(SEXP x)
{
  if (R_altrep_data2(x) != R_NilValue)
    INTEGER(R_altrep_data2(x))[99] = 1;
  return 1;
}

static SEXP metadata_element(SEXP x, R_xlen_t i)
{
  if (R_altrep_data1(x) != R_NilValue)
    INTEGER(R_altrep_data1(x))[99] = 1;
  return Rf_mkChar("stats");
}

/* Looking up the class of a list runs before writing its elements. */
static int class_lookup_fails(R_altrep_class_t cls)
{
  SEXP object = PROTECT(evaluate(
    "local({ x <- integer(65536L); list(x, list(replace(x, 100L, 1L))) })",
    R_BaseEnv
  ));
  SEXP x = VECTOR_ELT(object, 0);
  SEXP classes = PROTECT(R_new_altrep(cls, x, R_NilValue));
  Rf_setAttrib(VECTOR_ELT(object, 1), R_ClassSymbol, classes);
  INTEGER(x)[99] = 0;

  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  SEXP bytes = PROTECT(rws_serialize(object, &balanced));
  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = INTEGER(x)[99] != 1 || INTEGER(VECTOR_ELT(out, 0))[99] != 0 ||
    INTEGER(VECTOR_ELT(VECTOR_ELT(out, 1), 0))[99] != 1;
  if (failed)
    printf("FAILED: class lookup changed an independent vector\n");

  UNPROTECT(4);
  return failed;
}

/* The class of an atomic object is first inspected while writing
   its attributes. The first two vectors already share file bytes. */
static int class_length_fails(R_altrep_class_t cls)
{
  SEXP object = PROTECT(evaluate(
    "local({ set.seed(136); bytes <- as.raw(sample.int(256L, 2^18, TRUE) - 1L); "
    "x <- readBin(bytes, 'integer', 65536L); "
    "x[100L] <- 0L; list(x, x[], integer(1L)) })",
    R_BaseEnv
  ));
  SEXP x = VECTOR_ELT(object, 0);
  SEXP classes = PROTECT(R_new_altrep(cls, R_NilValue, x));
  Rf_setAttrib(VECTOR_ELT(object, 2), R_ClassSymbol, classes);
  INTEGER(x)[99] = 0;

  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  SEXP bytes = PROTECT(rws_serialize(object, &balanced));
  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !(header_features(bytes) & 0x20) || INTEGER(x)[99] != 1 ||
    INTEGER(VECTOR_ELT(out, 0))[99] != 0 || INTEGER(VECTOR_ELT(out, 1))[99] != 0;
  if (failed)
    printf("FAILED: class length changed an earlier payload reference\n");

  UNPROTECT(4);
  return failed;
}

/* A namespace spec can change a compressed vector before a later
   independent vector is compared with it. */
static int namespace_length_fails(R_altrep_class_t cls)
{
  SEXP object = PROTECT(evaluate(
    "local({ x <- integer(65536L); list(x, new.env(), replace(x, 100L, 1L)) })",
    R_BaseEnv
  ));
  SEXP x = VECTOR_ELT(object, 0);
  SEXP info = PROTECT(new_workspace());
  SEXP spec = PROTECT(R_new_altrep(cls, R_NilValue, x));
  Rf_defineVar(Rf_install("spec"), spec, info);
  Rf_defineVar(Rf_install(".__NAMESPACE__."), info, VECTOR_ELT(object, 1));

  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  SEXP bytes = PROTECT(rws_serialize(object, &balanced));
  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = INTEGER(x)[99] != 1 || INTEGER(VECTOR_ELT(out, 0))[99] != 0 ||
    INTEGER(VECTOR_ELT(out, 2))[99] != 1;
  if (failed)
    printf("FAILED: namespace length changed an independent vector\n");

  UNPROTECT(5);
  return failed;
}

/* Inspecting an environment's ALTREP name can change a borrowed vector
   before an uncompressed memory stream commits its pending bytes. */
static int package_name_fails(R_altrep_class_t cls)
{
  SEXP object = PROTECT(evaluate(
    "local({ x <- integer(65536L); list(x, new.env(), replace(x, 100L, 1L)) })",
    R_BaseEnv
  ));
  SEXP x = VECTOR_ELT(object, 0);
  SEXP name = PROTECT(R_new_altrep(cls, x, R_NilValue));
  Rf_setAttrib(VECTOR_ELT(object, 1), Rf_install("name"), name);

  SEXP bytes = PROTECT(rws_serialize(object, NULL));
  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = INTEGER(x)[99] != 1 || INTEGER(VECTOR_ELT(out, 0))[99] != 0 ||
    INTEGER(VECTOR_ELT(out, 2))[99] != 1;
  if (failed)
    printf("FAILED: package name changed an uncompressed borrowed vector\n");

  UNPROTECT(4);
  return failed;
}

/* A name whose length drops the only binding of an environment written
   before it, which a collection then frees unless the writer holds it.
   R collects nothing while an element method runs. */
static int victim_dropped;
static int victim_collected;

static void note_victim_collected(SEXP victim)
{
  victim_collected = 1;
}

static R_xlen_t dropping_length(SEXP x)
{
  if (!victim_dropped) {
    victim_dropped = 1;
    /* gc() runs the finalizers of what it collects */
    SEXP drop = PROTECT(evaluate(
      "function(e) { rm(list = 'victim', envir = e); invisible(gc()) }",
      R_BaseEnv
    ));
    SEXP call = PROTECT(Rf_lang2(drop, R_altrep_data1(x)));
    Rf_eval(call, R_BaseEnv);
    UNPROTECT(2);
  }
  return 1;
}

static SEXP dropping_element(SEXP x, R_xlen_t i)
{
  return Rf_mkChar("dropping");
}

/* An uncompressed stream with no borrowed bytes still holds the
   environment, and lets it go when it is done. */
static int package_name_drop_fails(void)
{
  R_altrep_class_t cls = R_make_altstring_class("dropping", "rws.embed", R_getEmbeddingDllInfo());
  R_set_altrep_Length_method(cls, dropping_length);
  R_set_altstring_Elt_method(cls, dropping_element);

  SEXP holder = PROTECT(evaluate("new.env(parent = emptyenv())", R_BaseEnv));
  SEXP victim = PROTECT(evaluate("new.env(parent = emptyenv())", R_BaseEnv));
  Rf_defineVar(Rf_install("victim"), victim, holder);
  R_RegisterCFinalizer(victim, note_victim_collected);
  UNPROTECT(1);

  SEXP named = PROTECT(evaluate("new.env(parent = emptyenv())", R_BaseEnv));
  SEXP name = PROTECT(R_new_altrep(cls, holder, R_NilValue));
  Rf_setAttrib(named, Rf_install("name"), name);
  SEXP object = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(object, 0, holder);
  SET_VECTOR_ELT(object, 1, named);

  victim_dropped = victim_collected = 0;
  rws_serialize(object, NULL);
  int failed = !victim_dropped || victim_collected;
  if (failed)
    printf("FAILED: an environment dropped by an ALTREP name was collected during the write\n");

  evaluate("invisible(gc())", R_BaseEnv);
  if (!victim_collected) {
    printf("FAILED: the writer kept an environment after the write\n");
    failed = 1;
  }

  UNPROTECT(4);
  return failed;
}

static int metadata_fails(void)
{
  R_altrep_class_t cls = R_make_altstring_class("metadata", "rws.embed", R_getEmbeddingDllInfo());
  R_set_altrep_Length_method(cls, metadata_length);
  R_set_altstring_Elt_method(cls, metadata_element);

  int failed = class_lookup_fails(cls);
  failed |= class_length_fails(cls);
  failed |= namespace_length_fails(cls);
  failed |= package_name_fails(cls);
  failed |= package_name_drop_fails();
  return failed;
}

#ifndef _WIN32
static SEXP event_target;
static int event_called;
static int event_integer;

/*
 * A writer looks for an interrupt once 16 MiB have gone through it. With
 * R's interrupt flags at hand, a look runs R code only if it finds one: R
 * code that handles an interrupt can resume what it interrupted. A reader,
 * and a writer without the flags, run R's event handlers at every look, as
 * R_CheckUserInterrupt() does. These tests run C code as R code that
 * handles an interrupt, from the interrupt option that poll_fails() sets,
 * at the first look after an interrupt is noted.
 */
static void (*interrupt_hook)(void);

static SEXP handle_interrupt(void)
{
  if (interrupt_hook != NULL)
    interrupt_hook();
  return R_NilValue;
}

static int looked;

static void note_look(void)
{
  looked = 1;
}

/* R itself looks every thousand or so evaluations, and would look first
   if it came to that before rws does. So it is made to look now, and its
   next look is then too far off for what little R code runs before
   rws's. */
static void have_r_look(void)
{
  void (*old_events)(void) = ptr_R_ProcessEvents;
  ptr_R_ProcessEvents = note_look;
  looked = 0;
  for (int i = 0; i < 2000 && !looked; i++)
    Rf_eval(R_NilValue, R_BaseEnv);
  ptr_R_ProcessEvents = old_events;
}

static void note_interrupt(void)
{
  /* R handles a pending interrupt at the end of a collection, which would
     count as a look by the writer. Collect what earlier tests left, so
     that the write is not what brings one on (seen under R 4.0 to 4.3). */
  R_gc();
  have_r_look();
  R_interrupts_pending = 1;
}

static void start_hook(void (*hook)(void))
{
  interrupt_hook = hook;
  note_interrupt();
}

/* Right after the call that was to find the interrupt, which another
   look would find if that call did not. */
static void stop_hook(void)
{
  R_interrupts_pending = 0;
  interrupt_hook = NULL;
}

static void update_during_poll(void)
{
  if (event_target != R_NilValue && !event_called) {
    event_called = 1;
    if (event_integer)
      INTEGER(event_target)[99] = 1;
    else
      RAW(event_target)[99] = 1;
  }
}

/* Repeated payloads reach the writer's interrupt threshold.
   The hook changes an unsampled value in the first vector. */
static int interrupt_poll_fails(void)
{
  SEXP object = PROTECT(evaluate(
    "local({ set.seed(137); x <- as.raw(sample.int(256L, 2^20, TRUE) - 1L); "
    "x[100L] <- as.raw(0); "
    "c(list(x), lapply(1:32, function(i) x[]), "
    "list(replace(x, 100L, as.raw(1)))) })",
    R_BaseEnv
  ));
  event_target = VECTOR_ELT(object, 0);
  event_called = 0;
  event_integer = 0;
  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  start_hook(update_during_poll);
  SEXP bytes = PROTECT(rws_serialize(object, &balanced));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !event_called || RAW(VECTOR_ELT(out, 0))[99] != 0 ||
    RAW(VECTOR_ELT(out, 33))[99] != 1;
  if (failed)
    printf("FAILED: an interrupt event changed a borrowed payload\n");

  UNPROTECT(3);
  return failed;
}

static void change_ends(void)
{
  event_called = 1;
  RAW(event_target)[0] = 1;
  RAW(event_target)[XLENGTH(event_target) - 1] = 1;
}

/* The padding puts the next poll between the first and last blocks of
   the raw vector. */
static int fast_poll_fails(void)
{
  SEXP input = PROTECT(evaluate(
    "local({ set.seed(141); x <- as.raw(sample.int(256L, 2^20, TRUE) - 1L); "
    "x[c(1L, length(x))] <- as.raw(0); "
    "list(raw(2^24 - 2^19), x) })",
    R_BaseEnv
  ));
  event_target = VECTOR_ELT(input, 1);
  event_called = 0;
  rws_write_options fast = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_FAST };
  start_hook(change_ends);
  SEXP bytes = PROTECT(rws_serialize(input, &fast));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  SEXP x = VECTOR_ELT(out, 1);
  int failed = !event_called || RAW(x)[0] != 0 || RAW(x)[XLENGTH(x) - 1] != 0;
  if (failed)
    printf("FAILED: fast interrupt event changed a borrowed vector\n");
  UNPROTECT(3);
  return failed;
}

/* A fast file write can poll between blocks of an oversized vector,
   but must finish a reusable vector and its history before the hook.
   The hook changes both ends so we can tell when the poll ran. */
static int fast_file_poll_fails(int oversized)
{
  SEXP env = PROTECT(new_workspace());
  evaluate("path <- tempfile(fileext = '.rws')", env);
  const char* path = CHAR(STRING_ELT(Rf_eval(Rf_install("path"), env), 0));
  SEXP input = PROTECT(evaluate(oversized ?
    "list(raw(2^24 + 2^20))" :
    "local({ x <- raw(2^20); list(raw(2^24 - 2^19), x, x[]) })", env));
  int index = oversized ? 0 : 1;
  event_target = VECTOR_ELT(input, index);
  event_called = 0;
  rws_write_options fast = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_FAST };
  start_hook(change_ends);
  rws_write(input, path, &fast);
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_read(path, NULL));
  SEXP header = PROTECT(evaluate("readBin(path, 'raw', 32L)", env));
  evaluate("unlink(path)", env);
  SEXP x = VECTOR_ELT(out, index);
  int failed = !event_called || RAW(x)[0] != 0 || RAW(x)[XLENGTH(x) - 1] != oversized;
  if (!oversized) {
    SEXP copy = VECTOR_ELT(out, 2);
    failed |= !(header_features(header) & 0x20) || x == copy || !R_compute_identical(x, copy, 0);
  }
  if (failed)
    printf("FAILED: fast file poll for a %s vector\n", oversized ? "large" : "reusable");
  UNPROTECT(4);
  return failed;
}

static SEXP drop_env;

static void drop_value(void)
{
  if (event_called)
    return;

  event_called = 1;
  evaluate(
    "rm('value', envir = holder); invisible(gc());"
    "filler <- lapply(1:8, function(i) as.raw(rep_len(c(7, 9), 2^20)))",
    drop_env
  );
}

/* Without payload reuse a fast file writer polls between blocks, so R code
   can drop the last reference to it while the rest is still to be read.
   The padding puts the poll there, as in fast_poll_fails(). */
static int fast_drop_fails(void)
{
  SEXP env = PROTECT(new_workspace());
  evaluate(
    "make <- function() {"
    "  set.seed(337);"
    "  list(raw(2^24 - 2^19), as.raw(sample.int(256L, 2^20, TRUE) - 1L))"
    "};"
    "holder <- new.env(); holder$value <- make(); path <- tempfile(fileext = '.rws')",
    env
  );
  SEXP holder = Rf_eval(Rf_install("holder"), env);
  const char* path = CHAR(STRING_ELT(Rf_eval(Rf_install("path"), env), 0));
  drop_env = env;
  event_called = 0;
  rws_write_options fast = { .size = sizeof(rws_write_options), .compress = RWS_COMPRESS_FAST };
  start_hook(drop_value);
  rws_write(holder, path, &fast);
  stop_hook();
  drop_env = R_NilValue;

  SEXP read = PROTECT(rws_read(path, NULL));
  Rf_defineVar(Rf_install("read"), read, env);
  SEXP intact = PROTECT(evaluate(
    "unlink(path);"
    "!exists('value', envir = holder, inherits = FALSE) && identical(read$value, make())",
    env
  ));
  int failed = !event_called || !LOGICAL(intact)[0];
  if (failed)
    printf("FAILED: a vector dropped by an interrupt event was written wrong\n");
  UNPROTECT(3);
  return failed;
}

/* An interrupt during a compact literal must wait until its encoding and
   prediction histories are complete. Later references use saved bytes. */
static int compact_poll_fails(void)
{
  SEXP object = PROTECT(evaluate(
    "local({ set.seed(138); "
    "padding <- as.raw(sample.int(256L, 31L * 2^19, TRUE) - 1L); "
    "table <- structure(list(a = raw(2^18)), class = 'data.table'); "
    "x <- raw(2^18); list(padding, table, x, x[]) })",
    R_BaseEnv
  ));
  event_target = VECTOR_ELT(object, 2);
  event_called = 0;
  event_integer = 0;
  start_hook(update_during_poll);
  SEXP bytes = PROTECT(rws_serialize(object, &compact));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !event_called || RAW(VECTOR_ELT(out, 2))[99] != 0 ||
    RAW(VECTOR_ELT(out, 3))[99] != 0;
  if (failed)
    printf("FAILED: compact interrupt event changed a payload\n");

  UNPROTECT(3);
  return failed;
}

/* A poll while x is split into blocks can freeze an early block
   before the writer records x for derived columns. */
static int dependent_poll_fails(void)
{
  SEXP object = PROTECT(evaluate(
    "local({ set.seed(139); "
    "padding <- as.raw(sample.int(256L, 30L * 2^19, TRUE) - 1L); "
    "x <- readBin(as.raw(sample.int(256L, 2^21, TRUE) - 1L), "
    "'integer', 2^19); x[100L] <- 0L; "
    "list(padding, x, x %% 10L) })",
    R_BaseEnv
  ));
  event_target = VECTOR_ELT(object, 1);
  event_called = 0;
  event_integer = 1;
  start_hook(update_during_poll);
  SEXP bytes = PROTECT(rws_serialize(object, &compact));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !event_called || INTEGER(VECTOR_ELT(out, 1))[99] != 0 ||
    !R_compute_identical(VECTOR_ELT(out, 2), VECTOR_ELT(object, 2), 0);
  if (failed)
    printf("FAILED: interrupt changed the source of a dependent column\n");

  UNPROTECT(3);
  return failed;
}

/* The literal trial reaches the poll threshold. A direct interrupt
   check during the row sort would let the hook change the matrix
   before the writer emits the chosen layout. */
static int matrix_poll_fails(void)
{
  SEXP x = PROTECT(evaluate(
    "local({ set.seed(140); "
    "rows <- matrix(sample.int(1000000L, 128L * 64L, TRUE), ncol = 64L); "
    "x <- rows[sample.int(128L, 65536L, TRUE), ]; x[100L] <- 0L; x })",
    R_BaseEnv
  ));
  event_target = x;
  event_called = 0;
  event_integer = 1;
  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  start_hook(update_during_poll);
  SEXP bytes = PROTECT(rws_serialize(x, &balanced));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !event_called || INTEGER(out)[99] != 0;
  if (failed)
    printf("FAILED: interrupt changed a matrix during row sorting\n");

  UNPROTECT(3);
  return failed;
}

static int check_matrix_poll(SEXP object, SEXP matrix, int expect_event, int expect_wide)
{
  event_target = matrix;
  event_called = 0;
  event_integer = 1;
  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  start_hook(update_during_poll);
  SEXP bytes = PROTECT(rws_serialize(object, &balanced));
  stop_hook();
  event_target = R_NilValue;

  int wide = (header_features(bytes) & (UINT64_C(1) << 39)) != 0;
  int failed = event_called != expect_event || wide != expect_wide;
  if (failed)
    printf("FAILED: expected event %d and wide layout %d, got %d and %d\n",
           expect_event, expect_wide, event_called, wide);
  UNPROTECT(1);
  return failed;
}

static int discarded_matrix_poll_fails(void)
{
  /* Counting this 8 MiB binary matrix twice would reach the 16 MiB poll. */
  SEXP tall = PROTECT(evaluate(
    "local({ set.seed(262); matrix(sample(0:1, 65536L * 32L, TRUE), ncol = 32L) })",
    R_BaseEnv
  ));
  int failed = check_matrix_poll(tall, tall, 0, 0);

  /* An equal-length key makes the ordinary predictor request a poll.
     Only an ordinary layout should deliver that deferred callback. */
  SEXP object = PROTECT(evaluate(
    "local({ set.seed(262); m <- matrix(sample.int(8L, 65536L, TRUE), 2L) + c(0L, 1000L); "
    "list(sample.int(32L, length(m), TRUE), m) })",
    R_BaseEnv
  ));
  SEXP matrix = VECTOR_ELT(object, 1);
  set_switch("RWS_PREDICT", "1");
  set_switch("RWS_MATRIX_ROWS", "1");
  failed |= check_matrix_poll(object, matrix, 0, 1);
  set_switch("RWS_MATRIX_ROWS", "0");
  failed |= check_matrix_poll(object, matrix, 1, 0);
  set_switch("RWS_PREDICT", NULL);
  set_switch("RWS_MATRIX_ROWS", NULL);

  UNPROTECT(2);
  return failed;
}

static void change_label(void)
{
  event_called = 1;
  SET_STRING_ELT(event_target, 1, NA_STRING);
}

/* Turn an escaped singleton into a label that already has an index. */
static void replace_escape(void)
{
  event_called = 1;
  SET_STRING_ELT(event_target, 1, STRING_ELT(event_target, XLENGTH(event_target) - 1));
}

/* Strings written as the numbers in them: see RWS_VERSION_DIGITS. */
#define DIGITS (UINT64_C(1) << 54)

static int check_dictionary_poll(const char* input, void (*hook)(void), uint64_t expected)
{
  SEXP object = PROTECT(evaluate(input, R_BaseEnv));
  event_target = VECTOR_ELT(object, 1);
  SEXP original = PROTECT(Rf_duplicate(event_target));
  event_called = 0;
  start_hook(hook);
  SEXP bytes = PROTECT(rws_serialize(object, &compact));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  uint64_t flags = header_features(bytes) & (DIGITS | 0x14);
  int failed = !event_called || flags != expected || !R_compute_identical(VECTOR_ELT(out, 1), original, 0);
  if (failed)
    printf("FAILED: dictionary poll (event %d, flags %llx) for %s\n", event_called, (unsigned long long) flags, input);
  UNPROTECT(4);
  return failed;
}

static int dictionary_poll_fails(void)
{
  /* Strings written as their numbers have no dictionary and no chunks. */
  set_switch("RWS_DIGITS", NULL);
  int failed = check_dictionary_poll(
    "list(raw(2^24 - 2^14), rep(sprintf('label-%05d', 1:8192), 8L))",
    change_label,
    DIGITS
  );
  set_switch("RWS_DIGITS", "0");

  /* Exceed 16 MiB of pointers while collecting the ordinary dictionary. */
  failed |= check_dictionary_poll(
    "list(NULL, rep(sprintf('label-%05d', 1:128), 2^17 / .Machine$sizeof.pointer + 1))",
    change_label,
    0x04
  );

  /* Leave 64 KiB to the next poll. The first chunk's labels cross it. */
  failed |= check_dictionary_poll(
    "list(raw(2^24 - 2^16), rep(sprintf('label-%05d', 1:8192), 8L))",
    change_label,
    0x14
  );

  /* Just 128 frequent labels fit here. Flushing the indices crosses the
     threshold before the writer emits the 16384 singletons as escapes. */
  failed |= check_dictionary_poll(
    "list(raw(2^24 - 2^16), c(sprintf('once-%05d', 1:16384), "
    "rep(sprintf('label-%05d', 1:128), 384L)))",
    replace_escape,
    0x14
  );
  set_switch("RWS_DIGITS", NULL);
  return failed;
}

static int poll_cases_fail(void)
{
  int failed = interrupt_poll_fails();
  failed |= compact_poll_fails();
  failed |= dependent_poll_fails();
  failed |= matrix_poll_fails();
  failed |= discarded_matrix_poll_fails();
  return failed;
}

static int poll_kinds_fail(void)
{
  if (dictionary_poll_fails() || poll_cases_fail())
    return 1;

  /* Disabling payload reuse leaves borrowing and prediction enabled. */
  set_switch("RWS_DEDUP_PAYLOADS", "0");
  int failed = poll_cases_fail() || fast_drop_fails();
  set_switch("RWS_DEDUP_PAYLOADS", NULL);
  return failed || fast_poll_fails() || fast_file_poll_fails(0) || fast_file_poll_fails(1);
}

static void change_double(void)
{
  if (!event_called) {
    event_called = 1;
    REAL(event_target)[99] += 1;
  }
}

/* The trial of a QR matrix ends when it sees an interrupt, and leaves it
   to be taken once the matrix is written: R code that ran in the trial
   could change the matrix under the columns found so far. A matrix this
   small does not bring the write to look by itself, so without the trial's
   look the interrupt is not taken at all. */
static int qr_poll_fails(void)
{
  SEXP x = PROTECT(evaluate(
    "local({ k <- seq_len(4000L); qr(cbind(1, k %% 2L, k %% 3L, (k %% 1000L) / 100))$qr })",
    R_BaseEnv
  ));
  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  SEXP replayed = PROTECT(rws_serialize(x, &balanced));
  /* a machine whose steps do not round as they should runs no trial */
  if (!(header_features(replayed) >> 42 & 1)) {
    UNPROTECT(2);
    return 0;
  }

  double before = REAL(x)[99];
  event_target = x;
  event_called = 0;
  start_hook(change_double);
  SEXP bytes = PROTECT(rws_serialize(x, &balanced));
  stop_hook();
  event_target = R_NilValue;

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !event_called || REAL(out)[99] != before || (header_features(bytes) >> 42 & 1);
  if (failed)
    printf("FAILED: an interrupt was not left until a QR matrix was written without its trial\n");

  UNPROTECT(4);
  return failed;
}

/* The trial of a fit ends when it sees an interrupt as well, and the fit
   is written without a replay. With the trial of its QR matrix off,
   nothing else brings the write of a fit this small to look. */
static int fit_poll_fails(void)
{
  set_switch("RWS_QR", "0");
  SEXP x = PROTECT(evaluate(
    "local({ k <- seq_len(4000L); y <- (k %% 97L) / 8; "
    "c(stats::lm.fit(cbind(1, k %% 2L, k %% 3L, (k %% 1000L) / 100), y), list(y = y)) })",
    R_BaseEnv
  ));
  SEXP replayed = PROTECT(rws_serialize(x, &compact));
  /* a machine whose steps do not round as they should runs no trial */
  if (!(header_features(replayed) >> 51 & 1)) {
    set_switch("RWS_QR", NULL);
    UNPROTECT(2);
    return 0;
  }

  SEXP effects = VECTOR_ELT(x, 2);
  event_target = effects;
  event_called = 0;
  start_hook(change_double);
  SEXP bytes = PROTECT(rws_serialize(x, &compact));
  stop_hook();
  event_target = R_NilValue;
  set_switch("RWS_QR", NULL);

  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !event_called || (header_features(bytes) >> 51 & 1) ||
    memcmp(REAL(VECTOR_ELT(out, 2)), REAL(effects), (size_t) XLENGTH(effects) * sizeof(double)) != 0;
  if (failed)
    printf("FAILED: an interrupt was not taken where it ended the trial of a fit\n");

  UNPROTECT(4);
  return failed;
}

#if defined(FE_DOWNWARD) && defined(FE_TONEAREST)
static void round_down_at_look(void)
{
  event_called = 1;
  if (fesetround(FE_DOWNWARD))
    Rf_error("cannot set the rounding mode");
}

/* fesetround() sets two modes on x86-64, and fegetround() need not read the
   one that rounding_mode() does. R for Windows resets the other. */
static int modes_disagree(void)
{
#ifdef _WIN32
  return 0;
#else
  return fegetround() != rounding_mode();
#endif
}

static int looks_disagreed;

static void round_up_at_look(void)
{
  event_called = 1;
  looks_disagreed |= modes_disagree();
  if (fesetround(FE_UPWARD))
    Rf_error("cannot set the rounding mode");
}

/* The handler of an error of a read: 1 if it refuses arithmetic that is
   not exact, and 2 if it is any other, such as that of a result which
   does not match its hash. */
static SEXP note_refusal(SEXP condition, void* data)
{
  SEXP call = PROTECT(Rf_lang2(Rf_install("conditionMessage"), condition));
  SEXP message = PROTECT(Rf_eval(call, R_BaseEnv));
  int refusal = Rf_inherits(condition, "rws_unsupported_error") &&
    strstr(CHAR(STRING_ELT(message, 0)), "cannot be read exactly") != NULL;
  *(int*) data = refusal ? 1 : 2;
  UNPROTECT(2);
  return R_NilValue;
}

/* Whether a read of 'bytes' during which an event handler sets the
   rounding mode downward gives something other than 'x', or leaves
   another mode than the handler's. It may refuse the arithmetic where
   that is not exact in any mode, which '*refused' then says, and nothing
   else. test-arithmetic.R looks at the mode after a read that fails. */
static int rounded_down_read_differs(SEXP x, SEXP bytes, int* refused)
{
  int compare_bits = 3; /* num.eq = FALSE, single.NA = FALSE, including on R 3.6 */
  void (*old_events)(void) = ptr_R_ProcessEvents;
  ptr_R_ProcessEvents = round_down_at_look;
  event_called = 0;
  int caught = 0;
  rounded_read read = { bytes, -1 };
  SEXP y = PROTECT(R_tryCatchError(read_and_note_mode, &read, note_refusal, &caught));
  ptr_R_ProcessEvents = old_events;
  if (fesetround(FE_TONEAREST))
    Rf_error("cannot restore the rounding mode");

  int differs = !event_called || caught == 2 ||
    (!caught && (read.mode != FE_DOWNWARD || !R_compute_identical(x, y, compare_bits)));
  *refused = caught == 1;
  UNPROTECT(1);
  return differs;
}

/* A replayed QR matrix is steps that round to nearest. Its 20 MB take a
   reader past a look, and a reader runs R's event handlers at every look.
   One that changes the rounding mode leaves columns still to be replayed,
   for which the reader goes back to nearest. A writer runs nothing before
   the matrix is written; see begin_literal() in src/rws-write.c. */
static int qr_rounding_fails(void)
{
  if (rounding_mode() != FE_TONEAREST)
    return 0;

  set_switch("RWS_QR", NULL);
  SEXP x = PROTECT(evaluate(
    "local({ k <- seq_len(250000L); "
    "qr(cbind(1, k %% 2L, k %% 3L, k %% 5L, k %% 7L, k %% 11L, k %% 13L, "
    "k %% 17L, k %% 19L, (k %% 1000L) / 100))$qr })",
    R_BaseEnv
  ));
  SEXP bytes = PROTECT(rws_serialize(x, &compact));
  int failed = 0;
  int replayed = header_features(bytes) >> 42 & 1;
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0 && !defined(__FAST_MATH__)
  if (!replayed) {
    printf("FAILED: a QR matrix was not replayed\n");
    failed = 1;
  }
#endif

  int refused;
  if (rounded_down_read_differs(x, bytes, &refused)) {
    printf("FAILED: a change of rounding mode during a read changed a replayed QR matrix\n");
    failed = 1;
  }
  if (replayed && refused) {
    printf("FAILED: a QR matrix was refused after the rounding mode changed\n");
    failed = 1;
  }

  /* The reader leaves the mode that it was called in, then the handler's,
     and puts back the first. */
  if (replayed) {
    void (*old_events)(void) = ptr_R_ProcessEvents;
    ptr_R_ProcessEvents = round_up_at_look;
    event_called = 0;
    looks_disagreed = 0;
    if (fesetround(FE_DOWNWARD))
      Rf_error("cannot set the rounding mode");
    SEXP y = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
    int restored = rounding_mode() == FE_DOWNWARD && !modes_disagree();
    ptr_R_ProcessEvents = old_events;
    if (fesetround(FE_TONEAREST))
      Rf_error("cannot restore the rounding mode");

    if (!event_called || looks_disagreed || !restored || !R_compute_identical(x, y, 3)) {
      printf("FAILED: a read under another rounding mode did not leave and put back all of it\n");
      failed = 1;
    }
    UNPROTECT(1);
  }

  UNPROTECT(2);
  return failed;
}

/* A matrix product is such steps too. Its operands are 12 MB, which bring
   a reader to no look, and its 15 million steps do, with two thirds of its
   bands still to be computed. The product is made in R arithmetic, whose
   steps round twice everywhere, so it is replayed whatever BLAS R has. */
static int product_rounding_fails(void)
{
  if (rounding_mode() != FE_TONEAREST)
    return 0;

  set_switch("RWS_PRODUCTS", NULL);
  SEXP x = PROTECT(evaluate(
    "local({ k <- seq_len(150000L); "
    "x <- cbind(k %% 2L, k %% 3L, k %% 5L, k %% 7L, k %% 11L, k %% 13L, "
    "k %% 17L, k %% 19L, k %% 23L, (k %% 1000L) / 100); "
    "factor <- matrix(((1:100 * 37L) %% 101L - 50) / 7, 10L); "
    "out <- matrix(0, nrow(x), 10L); "
    "for (l in 1:10) for (j in 1:10) out[, j] <- out[, j] + factor[l, j] * x[, l]; "
    "list(x, factor, out) })",
    R_BaseEnv
  ));
  SEXP bytes = PROTECT(rws_serialize(x, &compact));
  int failed = 0;
  int replayed = header_features(bytes) >> 53 & 1;
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0 && !defined(__FAST_MATH__)
  if (!replayed) {
    printf("FAILED: a matrix product was not replayed\n");
    failed = 1;
  }
#endif

  SEXP operands = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(operands, 0, VECTOR_ELT(x, 0));
  SET_VECTOR_ELT(operands, 1, VECTOR_ELT(x, 1));
  SEXP before = PROTECT(rws_serialize(operands, &compact));
  have_r_look();
  void (*old_events)(void) = ptr_R_ProcessEvents;
  ptr_R_ProcessEvents = note_look;
  looked = 0;
  rws_unserialize(RAW(before), (size_t) XLENGTH(before), NULL);
  ptr_R_ProcessEvents = old_events;
  if (looked) {
    printf("FAILED: the operands of a matrix product brought a look before it\n");
    failed = 1;
  }

  have_r_look();
  int refused;
  if (rounded_down_read_differs(x, bytes, &refused)) {
    printf("FAILED: a change of rounding mode during a read changed a matrix product\n");
    failed = 1;
  }
  if (replayed && refused) {
    printf("FAILED: a matrix product was refused after the rounding mode changed\n");
    failed = 1;
  }

  UNPROTECT(4);
  return failed;
}
#else
static int qr_rounding_fails(void)
{
  return 0;
}

static int product_rounding_fails(void)
{
  return 0;
}
#endif

/* A column of 2^21 doubles coded from their contexts takes a reader as
   far toward its next look for an interrupt as the 16 MiB of blocks it
   would otherwise be, though its numbers are half of that. A collection
   takes a pending interrupt, so looks are counted here, by R's event
   handlers, which only a look runs. */
static int coded_read_poll_fails(void)
{
  SEXP x = PROTECT(evaluate(
    "local({ n <- 2^21; set.seed(476); "
    "jump <- c(TRUE, stats::runif(n - 1) < 0.05); run <- cumsum(jump); first <- which(jump); "
    "start <- sample.int(40L, length(first), TRUE); "
    "s <- (start[run] + seq_len(n) - first[run]) %% 40L; "
    "data.frame(a = s * 1.25 + 0.1, b = seq_len(n)) })",
    R_BaseEnv
  ));
  SEXP bytes = PROTECT(rws_serialize(x, &compact));
  int failed = 0;
  if (!(header_features(bytes) >> 43 & 1)) {
    printf("FAILED: a column of doubles was not coded from its contexts\n");
    failed = 1;
  }

  have_r_look();
  void (*old_events)(void) = ptr_R_ProcessEvents;
  ptr_R_ProcessEvents = note_look;
  looked = 0;
  SEXP y = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  ptr_R_ProcessEvents = old_events;
  if (!looked || !R_compute_identical(x, y, 16)) {
    printf("FAILED: a read of a coded column of doubles did not look for an interrupt\n");
    failed = 1;
  }

  UNPROTECT(3);
  return failed;
}

static int poll_fails(void)
{
  SEXP native = Rf_install("native symbol");
  SEXP handle = PROTECT(R_MakeExternalPtrFn((DL_FUNC) handle_interrupt, native, R_NilValue));
  Rf_defineVar(Rf_install("handle_interrupt"), handle, R_GlobalEnv);
  evaluate(
    "old_options <- options(interrupt = function() {"
    "  .Call(handle_interrupt);"
    "  invokeRestart('resume')"
    "})",
    R_GlobalEnv
  );

  int failed = poll_kinds_fail();
  failed |= qr_rounding_fails();
  failed |= product_rounding_fails();
  failed |= coded_read_poll_fails();
  failed |= qr_poll_fails();
  failed |= fit_poll_fails();

  evaluate("options(old_options); rm(old_options, handle_interrupt)", R_GlobalEnv);
  UNPROTECT(1);
  return failed;
}
#else
static int poll_fails(void)
{
  return 0;
}
#endif

/* PROTECT() does not count as a reference. The only one R counts to
   the object being saved is from the tail of the list in the environment. */
static int pairlist_root_fails(void)
{
  SEXP env = PROTECT(new_workspace());
  SEXP root = PROTECT(Rf_cons(env, R_NilValue));
  SEXP binding = PROTECT(Rf_cons(R_NilValue, root));
  SEXP name = Rf_install("binding");
  Rf_defineVar(name, binding, env);

  SEXP bytes = PROTECT(rws_serialize(root, NULL));
  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = CDR(Rf_eval(name, CAR(out))) != out;
  if (failed)
    printf("FAILED: a pairlist tail no longer refers to the root\n");

  UNPROTECT(5);
  return failed;
}

/* NULL selects memory internally, but is never a file name. */
static SEXP null_path(void* data)
{
  switch (*(int*) data) {
  case 0: rws_save(R_GlobalEnv, NULL, NULL); break;
  case 1: rws_save(R_GlobalEnv, NULL, &compact); break;
  case 2: rws_write(R_NilValue, NULL, NULL); break;
  case 3: rws_write(R_NilValue, NULL, &compact); break;
  case 4: return rws_load(NULL, R_GlobalEnv, NULL);
  case 5: return rws_read(NULL, NULL);
  }
  return R_NilValue;
}

static SEXP path_error(SEXP condition, void* data)
{
  SEXP call = PROTECT(Rf_lang2(Rf_install("conditionMessage"), condition));
  SEXP message = PROTECT(Rf_eval(call, R_BaseEnv));
  *(int*) data = !strcmp(CHAR(STRING_ELT(message, 0)), "rws: path must not be NULL");
  UNPROTECT(2);
  return R_NilValue;
}

static int null_path_fails(void)
{
  int failed = 0;
  for (int i = 0; i < 6; i++) {
    int caught = 0;
    R_tryCatchError(null_path, &i, path_error, &caught);
    if (!caught) {
      printf("FAILED: missing path error in file operation %d\n", i);
      failed = 1;
    }
  }
  return failed;
}

/* A failure of each class that rws.h has for a caller to tell apart,
   and one that is only an rws_error. */
static const char* const error_classes[] = {
  "rws_corrupt_error",
  "rws_unsupported_error",
  "rws_unsupported_error",
  "rws_io_error",
  "rws_error"
};

static SEXP fail_as_class(void* data)
{
  static const char other[] = "bytes that rws did not write, and more of them than its header has";
  rws_write_options write_flags = RWS_WRITE_OPTIONS_INIT;
  write_flags.flags = RWS_NO_UNWRAP;
  rws_read_options read_flags = RWS_READ_OPTIONS_INIT;
  read_flags.flags = RWS_NO_WRAP;

  switch (*(int*) data) {
  case 0: return rws_unserialize(other, sizeof(other), NULL);
  case 1: return rws_serialize(R_NilValue, &write_flags);
  case 2: return rws_unserialize(other, sizeof(other), &read_flags);
  case 3: return rws_read("rws-embed-no-such-directory/object.rws", NULL);
  case 4: rws_save(R_NilValue, "rws-embed-not-written.rws", NULL); break;
  }
  return R_NilValue;
}

static int error_classes_fail(void)
{
  int failed = 0;
  for (int i = 0; i < (int) (sizeof(error_classes) / sizeof(error_classes[0])); i++) {
    class_check check = { error_classes[i], 0, 0 };
    R_tryCatchError(fail_as_class, &i, check_class, &check);
    if (!check.inherited) {
      printf("FAILED: an error that is not an %s\n", check.class);
      failed = 1;
    }
  }
  return failed;
}

/* Called before rws_init() is, which is to be an R error. 'data' is
   the options to write with. */
static SEXP use_uninitialized(void* data)
{
  return rws_serialize(R_NilValue, data);
}

/* The handler of that error, with where to note that there was one. */
static SEXP note_error(SEXP condition, void* data)
{
  (void) condition;
  *(int*) data = 1;
  return R_NilValue;
}

#if defined(FE_DOWNWARD) && defined(FE_TONEAREST)
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
static SEXP initialize(void* data)
{
  (void) data;
  rws_init();
  return R_NilValue;
}

/* A failed decoder check must leave the library uninitialized. The
   ordinary calls to rws_init() below then retry with rounding restored. */
static int initialization_fails(void)
{
  if (rounding_mode() != FE_TONEAREST || fesetround(FE_DOWNWARD))
    return 0;
  int caught = 0;
  R_tryCatchError(initialize, NULL, note_error, &caught);
  if (fesetround(FE_TONEAREST))
    Rf_error("cannot restore the rounding mode");
  int refused = 0;
  R_tryCatchError(use_uninitialized, NULL, note_error, &refused);
  if (!caught || !refused)
    printf("FAILED: initialization succeeded under downward rounding\n");
  return !caught || !refused;
}
#endif

#if (defined(__aarch64__) || defined(__x86_64__)) && (defined(__GNUC__) || defined(__clang__))
#define FLUSHES_SUBNORMALS 1
#ifdef __x86_64__
#include <xmmintrin.h>
#endif

/* Treat subnormals as zero, in comparisons and arithmetic, as a program
   that embeds R can. Returns the setting to restore. */
static uint64_t flush_subnormals(void)
{
#ifdef __aarch64__
  uint64_t fpcr;
  __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
  __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr | (UINT64_C(1) << 24)));
  return fpcr;
#else
  unsigned csr = _mm_getcsr();
  _mm_setcsr(csr | 0x8040); /* flush to zero, and denormals are zero */
  return csr;
#endif
}

static void restore_subnormals(uint64_t setting)
{
#ifdef __aarch64__
  __asm__ __volatile__("msr fpcr, %0" : : "r"(setting));
#else
  _mm_setcsr((unsigned) setting);
#endif
}

/* A column with a subnormal is not one of whole numbers, which a writer
   that sees it as zero could code from its steps, or from its differences
   from it, without it (#486). */
static int flushed_subnormals_fail(void)
{
  SEXP x = PROTECT(evaluate(
    "local({ set.seed(1); k <- sample(c(-3, -1, 1, 3), 32768L, TRUE); start <- 1e6 + cumsum(k); "
    "end <- start + sample(c(60, 120, 180), 32768L, TRUE); "
    "start[c(100, 200)] <- c(2^-1074, 2^-1073); end[200] <- 0; data.frame(start, end) })",
    R_BaseEnv
  ));
  uint64_t setting = flush_subnormals();
  SEXP bytes = PROTECT(rws_serialize(x, &compact));
  restore_subnormals(setting);

  SEXP y = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  int failed = !R_compute_identical(x, y, 3);
  if (failed)
    printf("FAILED: subnormals treated as zero changed a table's doubles\n");
  UNPROTECT(3);
  return failed;
}

/* A subnormal key gives no quotient, so its row takes the block's fill,
   whether or not the writer or the reader sees the key as zero (#652). */
static int flushed_subnormal_keys_fail(void)
{
  SEXP x = PROTECT(evaluate(
    "local({ set.seed(2); key <- as.double(sample.int(1e6L, 32768L, TRUE)); "
    "key[c(100, 200, 300)] <- c(2^-1074, -2^-1074, -0); "
    "target <- key %/% 100; target[c(100, 200)] <- NA; list(key, target) })",
    R_BaseEnv
  ));
  set_switch("RWS_DERIVED", NULL);
  set_switch("RWS_MISSING_TERMS", NULL);

  int failed = 0;
  for (int flushed_writer = 0; flushed_writer < 2; flushed_writer++) {
    uint64_t setting = flush_subnormals();
    if (!flushed_writer)
      restore_subnormals(setting);
    SEXP bytes = PROTECT(rws_serialize(x, &compact));
    restore_subnormals(setting);

    if (!(header_features(bytes) >> 56 & 1)) {
      printf("FAILED: a quotient of subnormal keys was written without a fill\n");
      failed = 1;
    }

    for (int flushed_reader = 0; flushed_reader < 2; flushed_reader++) {
      setting = flush_subnormals();
      if (!flushed_reader)
        restore_subnormals(setting);
      SEXP y = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
      restore_subnormals(setting);

      if (!R_compute_identical(x, y, 3)) {
        printf("FAILED: a fill changed with subnormals %s by the writer and %s by the reader\n",
               flushed_writer ? "flushed" : "kept", flushed_reader ? "flushed" : "kept");
        failed = 1;
      }
      UNPROTECT(1);
    }
    UNPROTECT(1);
  }
  UNPROTECT(1);
  return failed;
}
#endif

/* A class lookup changes the mode partway through a write. */
static R_xlen_t round_down(SEXP x)
{
  (void) x;
  if (fesetround(FE_DOWNWARD))
    Rf_error("cannot set the rounding mode");
  return 1;
}

/* Native code can change the rounding mode between saving and loading.
   A reader rounds to nearest all the same, and leaves the mode as it was.
   Where arithmetic is not exact in any mode it can refuse a block, but
   must never return different bits. */
static int rounding_fails(void)
{
  if (rounding_mode() != FE_TONEAREST || fesetround(FE_DOWNWARD))
    return 0;
  if (fesetround(FE_TONEAREST))
    Rf_error("cannot restore the rounding mode");

  const char* const switches[] = {
    "RWS_GRID", "RWS_PATCHES", "RWS_SCALES", "RWS_DELTA", "RWS_LINEAR", "RWS_DERIVED",
    "RWS_CONTEXTS", "RWS_CONTEXT_STEPS",
  };
  for (size_t i = 0; i < sizeof(switches) / sizeof(switches[0]); i++)
    set_switch(switches[i], NULL);

  SEXP cases = PROTECT(evaluate(
    "local({ set.seed(203); k <- sample.int(10000L, 32768L, TRUE); "
    "list(rep(c(0.1, 0.3), 10000), k / 3, "
    "replace(k / 3, c(1, 7000, 15000, 22000), c(NA_real_, NaN, Inf, -Inf)), "
    "signif(stats::rlnorm(32768L, 0, 4), 3), "
    "(1e11 + cumsum(sample.int(8L, 32768L, TRUE))) / 100, "
    "list(k, (3 * k + sample(-2:2, length(k), TRUE)) / 100), "
    "local({ y <- stats::rnorm(32768L); r <- stats::rnorm(32768L); list(y, r, y + r) }), "
    "local({ m <- matrix(stats::rnorm(32768L), 4096L, 8L); list(m, scale(m)) }), "
    "local({ set.seed(1); k <- sample(c(-3, -1, 1, 3), 32768L, TRUE); start <- cumsum(k); "
    "data.frame(start = start, end = start + sample(c(1, 2, 3), 32768L, TRUE)) }), "
    "rep(c(-1, 0, 1), 10000)) })", R_BaseEnv
  ));
  /* Ordinary decimals, grids, patches, scales, deltas, a linear column,
     the sum of two columns, a matrix less one recycled table and over
     another, coded steps and differences that come to zero, and whole
     numbers that must retain positive zero. The last two need no exact
     arithmetic. */
  uint64_t flags[] = {
    0, 1u << 15, 1u << 16, 1u << 21, 1u << 18, 1u << 24, 1u << 26,
    UINT64_C(1) << 32, UINT64_C(1) << 45, 0
  };
  int compare_bits = 3; /* num.eq = FALSE, single.NA = FALSE, including on R 3.6 */
  int modes[] = {
    FE_DOWNWARD,
#ifdef FE_UPWARD
    FE_UPWARD,
#endif
  };
  int failed = 0;
  for (R_xlen_t i = 0; i < XLENGTH(cases); i++) {
    SEXP x = VECTOR_ELT(cases, i);
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
    int readable = 1;
#else
    int readable = i >= XLENGTH(cases) - 2;
#endif
    SEXP bytes = PROTECT(rws_serialize(x, &compact));
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0 && !defined(__FAST_MATH__)
    if ((header_features(bytes) & flags[i]) != flags[i]) {
      printf("FAILED: decimal fixture %d did not select its encoding\n", (int) i);
      failed = 1;
    }
#endif
    for (size_t j = 0; j < sizeof(modes) / sizeof(modes[0]); j++) {
      if (fesetround(modes[j]))
        continue;
      class_check refusal = { "rws_unsupported_error", 0, 0 };
      rounded_read read = { bytes, -1 };
      SEXP y = PROTECT(R_tryCatchError(read_and_note_mode, &read, check_class, &refusal));
      int caught = refusal.caught;
      if ((!caught && read.mode != modes[j]) || rounding_mode() != modes[j])
        failed = 1;
      SEXP directed = PROTECT(rws_serialize(x, &compact));
      if (rounding_mode() != modes[j])
        failed = 1;
      if (fesetround(FE_TONEAREST))
        Rf_error("cannot restore the rounding mode");
      SEXP out = PROTECT(rws_unserialize(RAW(directed), (size_t) XLENGTH(directed), NULL));
      if ((!caught && !R_compute_identical(x, y, compare_bits)) || (caught && readable) ||
          (caught && !refusal.inherited) || !R_compute_identical(x, out, compare_bits))
        failed = 1;
      UNPROTECT(3);
    }
    UNPROTECT(1);
  }

  /* The next double below 0.1 is what a downward division of 1 by 10
     gives. A writer must not encode it as that division. */
  SEXP object = PROTECT(evaluate("list(list(), numeric(10000))", R_BaseEnv));
  SEXP smaller = VECTOR_ELT(object, 1);
  for (R_xlen_t i = 0; i < XLENGTH(smaller); i++)
    REAL(smaller)[i] = 0.09999999999999999;
  R_altrep_class_t cls = R_make_altstring_class("round", "rws.embed", R_getEmbeddingDllInfo());
  R_set_altrep_Length_method(cls, round_down);
  R_set_altstring_Elt_method(cls, metadata_element);
  SEXP classes = PROTECT(R_new_altrep(cls, R_NilValue, R_NilValue));
  Rf_setAttrib(VECTOR_ELT(object, 0), R_ClassSymbol, classes);
  if (fesetround(FE_TONEAREST))
    Rf_error("cannot restore the rounding mode");
  rws_write_options balanced = { .size = sizeof(rws_write_options), .compress = 1 };
  SEXP bytes = PROTECT(rws_serialize(object, &balanced));
  if (rounding_mode() != FE_DOWNWARD)
    failed = 1;
  if (fesetround(FE_TONEAREST))
    Rf_error("cannot restore the rounding mode");
  SEXP restored = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL));
  if (!R_compute_identical(smaller, VECTOR_ELT(restored, 1), compare_bits))
    failed = 1;
  if (failed)
    printf("FAILED: a change of rounding mode changed packed doubles\n");
  UNPROTECT(5);
  return failed;
}
#endif

/* This copy of the library writes the outer file. A wrapper calls the
   copy in the R package, then another fails after the outer writer has
   flushed at least one buffer. */
static SEXP outer_write(void* data)
{
  SEXP env = data;
  SEXP file = Rf_eval(Rf_install("path"), env);
  SEXP x = PROTECT(evaluate("list(item(1), raw(2^20), item(2))", env));
  rws_write(x, CHAR(STRING_ELT(file, 0)), NULL);
  UNPROTECT(1);
  return R_NilValue;
}

static SEXP write_with_package_wrappers(void* data)
{
  file_call* call = data;
  SEXP value = Rf_eval(Rf_install("value"), call->env);
  rws_write_options options = writing(RWS_COMPRESS_NONE, RWS_PACKAGE_WRAPPERS_ONLY, &call->committed);
  rws_write(value, call->path, &options);
  return R_NilValue;
}

static SEXP save_with_package_wrappers(void* data)
{
  file_call* call = data;
  rws_write_options options = writing(RWS_COMPRESS_NONE, RWS_PACKAGE_WRAPPERS_ONLY, &call->committed);
  rws_save(call->env, call->path, &options);
  return R_NilValue;
}

/* The session wrapper for rws_nested matters only when used.
   A package method that discards the class makes it clear that the writer
   used the method rather than saving the object as it was. */
static int package_wrappers_fail(SEXP env)
{
  SEXP saved = PROTECT(new_workspace());
  SEXP file = Rf_eval(Rf_install("path"), env);
  file_call call = { saved, CHAR(STRING_ELT(file, 0)), -1 };
  evaluate(
    "local({"
    "  ns <- new.env(parent = baseenv());"
    "  ns$.rws <- list(wrappers = list(rws_owned = list(wrap = unclass, unwrap = identity)));"
    "  .Internal(registerNamespace('rwsowned', ns))"
    "});"
    "value <- structure(42, class = 'rws_owned')",
    saved
  );

  write_with_package_wrappers(&call);
  SEXP restored = PROTECT(rws_read(call.path, NULL));
  SEXP expected = PROTECT(Rf_ScalarReal(42));
  int failed = call.committed != 1 || !R_compute_identical(restored, expected, 0);

  call.committed = -1;
  save_with_package_wrappers(&call);
  SEXP loaded = PROTECT(new_workspace());
  rws_load(call.path, loaded, NULL);
  SEXP value = Rf_eval(Rf_install("value"), loaded);
  if (call.committed != 1 || !R_compute_identical(value, expected, 0))
    failed = 1;
  evaluate(".Internal(unregisterNamespace('rwsowned')); unlink(path)", env);

  /* Both entry points must reject the matching wrapper before it can
     write the inner file. An unrelated error must not pass the test. */
  evaluate("value <- list(structure(1, class = 'rws_nested'))", saved);
  SEXP (*writers[])(void*) = { write_with_package_wrappers, save_with_package_wrappers };
  for (int i = 0; i < 2; i++) {
    char message[256] = "";
    call.committed = -1;
    R_tryCatchError(writers[i], &call, note_message, message);
    if (strcmp(message, "rws: wrapper for class 'rws_nested' comes from the 'rws' option") ||
        call.committed != 0 || Rf_asLogical(evaluate("file.exists(path)", env)))
      failed = 1;
  }
  UNPROTECT(4);
  if (failed)
    printf("FAILED: selection of package wrappers for a portable write\n");
  return failed;
}

static SEXP invalid_write_flags(void* data)
{
  rws_write_options options = writing(RWS_COMPRESS_NONE, RWS_NO_UNWRAP, NULL);
  return rws_serialize(R_NilValue, &options);
}

static SEXP invalid_read_flags(void* data)
{
  rws_read_options options = reading(RWS_NO_WRAP);
  return rws_unserialize(NULL, 0, &options);
}

/* The reader can return the packed values even when the methods are
   available. A write with RWS_NO_WRAP needs no methods on read. */
static int wrapper_flags_fail(file_call* call, SEXP loaded)
{
  SEXP nested = Rf_eval(Rf_install("nested"), call->env);
  SEXP packed = PROTECT(evaluate("list('a', 'b')", R_BaseEnv));
  rws_read_options no_unwrap = reading(RWS_NO_UNWRAP);
  rws_write_options no_wrap = writing(RWS_COMPRESS_NONE, RWS_NO_WRAP, &call->committed);
  rws_write_options neither = writing(RWS_COMPRESS_NONE, RWS_NO_WRAP | RWS_PACKAGE_WRAPPERS_ONLY, &call->committed);
  int failed = 0;

  rws_save(call->env, call->path, NULL);
  rws_load(call->path, loaded, &no_unwrap);
  if (!R_compute_identical(Rf_eval(Rf_install("nested"), loaded), packed, 0))
    failed = 1;
  rws_save(call->env, call->path, &no_wrap);
  rws_load(call->path, loaded, NULL);
  if (call->committed != 1 || !R_compute_identical(Rf_eval(Rf_install("nested"), loaded), nested, 0))
    failed = 1;

  rws_write(nested, call->path, NULL);
  SEXP value = PROTECT(rws_read(call->path, &no_unwrap));
  if (!R_compute_identical(value, packed, 0))
    failed = 1;
  rws_write(nested, call->path, &neither);
  SEXP plain = PROTECT(rws_read(call->path, NULL));
  if (call->committed != 1 || !R_compute_identical(plain, nested, 0))
    failed = 1;
  remove(call->path);

  SEXP bytes = PROTECT(rws_serialize(nested, NULL));
  SEXP read = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), &no_unwrap));
  if (!R_compute_identical(read, packed, 0))
    failed = 1;
  SEXP raw = PROTECT(rws_serialize(nested, &no_wrap));
  SEXP back = PROTECT(rws_unserialize(RAW(raw), (size_t) XLENGTH(raw), NULL));
  if (!R_compute_identical(back, nested, 0))
    failed = 1;
  UNPROTECT(7);

  char message[256] = "";
  R_tryCatchError(invalid_write_flags, NULL, note_message, message);
  if (strcmp(message, "rws: unknown write flags"))
    failed = 1;
  R_tryCatchError(invalid_read_flags, NULL, note_message, message);
  if (strcmp(message, "rws: unknown read flags"))
    failed = 1;
  if (failed)
    printf("FAILED: per-call wrap and unwrap flags\n");
  return failed;
}

/* A program needs neither the rws R package nor code of its own for the
   wrappers that rws has for terra, and those that a package declares. The
   namespaces here stand in for terra and such a package. */
static int packageless_wrappers_fail(void)
{
  SEXP saved = PROTECT(new_workspace());
  evaluate(
    /* promises, as lazy loading leaves them */
    "register <- function(name, values) {"
    "  ns <- new.env(parent = baseenv());"
    "  lapply(names(values), function(name)"
    "    delayedAssign(name, values[[name]], environment(), ns));"
    "  info <- new.env(parent = baseenv());"
    "  info$spec <- c(name = name, version = '1.0');"
    "  ns$.__NAMESPACE__. <- info;"
    "  .Internal(registerNamespace(name, ns))"
    "};"
    "wrap <- function(x) unclass(x)[[1L]];"
    "register('terra', list(wrap = wrap, unwrap = function(x) c('terra', x)));"
    "pair <- list(wrap = wrap, unwrap = function(x) c('declared', x));"
    "register('rwsembed', list(.rws = list(wrappers = list(rws_declared = pair))));"
    "rm(register, wrap, pair);"
    "raster <- structure(list('a'), class = 'SpatRaster');"
    "nested <- list(raster, structure(list('b'), class = 'rws_declared'))",
    saved
  );

  SEXP file = PROTECT(evaluate("tempfile()", R_BaseEnv));
  file_call call = { saved, CHAR(STRING_ELT(file, 0)), -1 };
  save_with_package_wrappers(&call);
  SEXP loaded = PROTECT(new_workspace());
  rws_load(call.path, loaded, NULL);
  remove(call.path);

  SEXP right = evaluate(
    "!'rws' %in% loadedNamespaces() &&"
    "  identical(raster, c('terra', 'a')) &&"
    "  identical(nested, list(c('terra', 'a'), c('declared', 'b')))",
    loaded
  );
  int failed = call.committed != 1 || Rf_asLogical(right) != TRUE;

  /* The standalone library can also use a session override. */
  evaluate(
    "pair <- list(wrap = function(x) x[[1L]], unwrap = function(x) c('option', x));"
    "old <- options(rws = list(wrappers = list(rws_declared = pair)))",
    loaded
  );
  failed |= wrapper_flags_fail(&call, loaded);
  rws_save(saved, call.path, NULL);
  rws_load(call.path, loaded, NULL);
  remove(call.path);
  right = evaluate(
    "options(old);"
    "!'rws' %in% loadedNamespaces() &&"
    "  identical(nested, list(c('terra', 'a'), c('option', 'b')))",
    loaded
  );
  if (Rf_asLogical(right) != TRUE)
    failed = 1;
  evaluate(".Internal(unregisterNamespace('terra')); .Internal(unregisterNamespace('rwsembed'))", loaded);
  UNPROTECT(3);
  if (failed)
    printf("FAILED: wrappers without the rws R package\n");
  return failed;
}

static int nested_write_fails(void)
{
  /* The standalone tests also run without the R package installed. */
  if (getenv("RWS_TEST_PACKAGE") == NULL)
    return 0;

  SEXP env = PROTECT(new_workspace());
  evaluate(
    "loadNamespace('rws', lib.loc = Sys.getenv('RWS_TEST_PACKAGE'));"
    "path <- tempfile();"
    "item <- function(x) structure(x, class = 'rws_nested');"
    "wrap <- function(x) {"
    "  if (x == 2) stop('outer failed');"
    "  rws::rws_write('inner', path);"
    "  NULL"
    "};"
    "old <- options(rws = list(wrappers = list(rws_nested = list(wrap = wrap, unwrap = identity))))",
    env
  );
  int failed = package_wrappers_fail(env);

  /* An ordinary write can still use the session wrapper. */
  int caught = 0;
  R_tryCatchError(outer_write, env, note_error, &caught);
  int intact = Rf_asLogical(evaluate(
    "options(old);"
    "identical(try(rws::rws_read(path), silent = TRUE), 'inner')",
    env
  ));
  evaluate("unlink(path)", env);
  UNPROTECT(1);
  if (!caught || intact != TRUE)
    printf("FAILED: a nested write did not survive an outer failure\n");
  return failed || !caught || intact != TRUE;
}

/* ---- calls made without R's headers ---- */

/* Defined in no-r-headers.c, which is built without R's headers. */
void embed_init_without(const char* hidden);
SEXP embed_write_and_read(SEXP object, const char* path, int* committed);

/* Whether an object that the code built without R's headers writes and
   reads comes back as it was, with the file reported as in place. */
static int no_r_headers_fail(void)
{
  /* plain data, which no run that leaves an internal of R's out refuses */
  SEXP object = PROTECT(evaluate("list(1:3, c(0.5, NA), letters)", R_BaseEnv));
  SEXP path = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));

  int committed = -1;
  SEXP copy = PROTECT(embed_write_and_read(object, CHAR(STRING_ELT(path, 0)), &committed));
  remove(CHAR(STRING_ELT(path, 0)));

  int fails = committed != 1 || !R_compute_identical(copy, object, 0);
  if (fails)
    printf("FAILED: an object written and read without R's headers\n");

  UNPROTECT(3);
  return fails;
}

/* ---- an R without some of its internals ---- */

/* The internal of R's that a run acts as if R did not have. */
static const char* hidden;

/* An object that needs the internal a run leaves out: the note that 'b'
   was left to its default needs every internal of R's that it names. */
#define EMBED_MISSING_ARGUMENT "f <- function(a, b = 2) environment(); environment(f) <- baseenv(); f(1)"

/* The internals that a run can leave out: R code for whether the running
   R is to have it for rws to start, and for an object that writing or
   reading needs it for, if there is one. */
static const struct {
  const char* name;
  const char* required;
  const char* object;
} internals[] = {
  { "SETLEVELS", "FALSE", EMBED_MISSING_ARGUMENT },
  { "HASHTAB", "FALSE", "new.env(parent = emptyenv())" },
  { "R_tryWrap", "FALSE", NULL },
  /* the growable bit, which R's serialization writes before 4.6 */
  { "LEVELS", "getRversion() < '4.6.0'", "quote(f(x))" },
  /* the stand-ins for R_MakeDelayedBinding() and R_MakeForcedBinding() before 4.6 */
  { "Rf_allocSExp", "getRversion() < '4.6.0'", "f <- function(...) { list(...); environment() }; environment(f) <- baseenv(); f(1 + 1)" },
  /* the stand-in for R_existsVarInFrame() before 4.2 */
  { "R_findVarLocInFrame", "getRversion() < '4.2.0'", EMBED_MISSING_ARGUMENT },
  /* the stand-in for CLEAR_ATTRIB() before 4.5; a name used twice, which R's own serialization keeps */
  {
    "SET_ATTRIB",
    "getRversion() < '4.5.0'",
    "local({"
    "  bytes <- serialize(structure(1L, NOTE = 1, note = 2), NULL);"
    "  at <- grepRaw('NOTE', bytes, fixed = TRUE);"
    "  bytes[at + 0:3] <- charToRaw('note');"
    "  unserialize(bytes)"
    "})"
  },
  /* the stand-in for CLEAR_ATTRIB() before 4.5; with SET_ATTRIB, no object needs it */
  { "SET_OBJECT", "getRversion() < '4.5.0'", NULL }
};

static SEXP init_without(void* data)
{
  (void) data;
  embed_init_without(hidden);
  return R_NilValue;
}

static SEXP write_and_read(void* data)
{
  SEXP bytes = PROTECT(rws_serialize(data, NULL));
  SEXP object = rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes), NULL);
  UNPROTECT(1);
  return object;
}

static SEXP note_message(SEXP condition, void* data)
{
  SEXP message = TYPEOF(condition) == VECSXP && XLENGTH(condition) > 0 ? VECTOR_ELT(condition, 0) : R_NilValue;
  if (TYPEOF(message) == STRSXP && XLENGTH(message) == 1)
    snprintf(data, 256, "%s", CHAR(STRING_ELT(message, 0)));
  else
    snprintf(data, 256, "an error without a message");
  return R_NilValue;
}

/* Whether plain data, saved and loaded, comes back as it was. */
static int plain_data_fails(void)
{
  SEXP saved = PROTECT(new_workspace());
  evaluate(
    "df <- data.frame(a = 1:3, b = letters[1:3], c = c(0.5, NA, 2));"
    "f <- factor(c('low', 'high', NA));"
    "l <- list(1L, 'a', NULL, list(TRUE));"
    "m <- matrix(1:6, 2, dimnames = list(c('a', 'b'), NULL));"
    "methods::setClass('RwsEmbedPoint', methods::representation(x = 'numeric'), where = globalenv());"
    "s4 <- methods::new('RwsEmbedPoint', x = c(1, 2))",
    saved
  );

  SEXP df = Rf_eval(Rf_install("df"), saved);
  SEXP copy = PROTECT(write_and_read(df));
  int fails = !R_compute_identical(copy, df, 0);

  SEXP path = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  rws_save(saved, CHAR(STRING_ELT(path, 0)), NULL);
  SEXP loaded = PROTECT(new_workspace());
  rws_load(CHAR(STRING_ELT(path, 0)), loaded, NULL);
  remove(CHAR(STRING_ELT(path, 0)));
  Rf_defineVar(Rf_install("saved"), saved, loaded);
  SEXP same = evaluate("identical(mget(ls(saved), environment()), mget(ls(saved), saved))", loaded);
  if (Rf_asLogical(same) != TRUE)
    fails = 1;

  UNPROTECT(4);
  return fails;
}

/*
 * Run under an R that acts as if it did not have the internal 'hidden'.
 * Initializing fails, naming it, if the running R is to have it. If not,
 * plain data is saved and loaded as ever, and an object that needs the
 * internal fails with an R error that names it.
 */
static void run_without(void* data)
{
  int* failed = data;
  *failed = 0;

  size_t i = 0;
  while (i < sizeof(internals) / sizeof(internals[0]) && strcmp(internals[i].name, hidden) != 0)
    i++;
  if (i == sizeof(internals) / sizeof(internals[0])) {
    printf("FAILED: no test leaves out %s\n", hidden);
    *failed = 1;
    return;
  }

  int required = Rf_asLogical(evaluate(internals[i].required, R_BaseEnv)) == TRUE;
  char message[256] = "";
  R_tryCatchError(init_without, NULL, note_message, message);
  if (required) {
    /* naming it once, though more than one choice can need it */
    const char* lacks = "does not have what rws needs of it: ";
    const char* named = strstr(message, lacks);
    *failed = named == NULL || strcmp(named + strlen(lacks), hidden) != 0;
    if (*failed)
      printf("FAILED: initializing without %s: '%s', where an error naming it was expected\n", hidden, message);
  } else if (message[0] != '\0') {
    printf("FAILED: initializing without %s: '%s'\n", hidden, message);
    *failed = 1;
  } else {
    if (plain_data_fails() || packageless_wrappers_fail() || no_r_headers_fail()) {
      printf("FAILED: plain data without %s\n", hidden);
      *failed = 1;
    }

    if (internals[i].object != NULL) {
      SEXP object = PROTECT(evaluate(internals[i].object, R_GlobalEnv));
      R_tryCatchError(write_and_read, object, note_message, message);
      class_check lacking = { "rws_unsupported_error", 0, 0 };
      R_tryCatchError(write_and_read, object, check_class, &lacking);
      UNPROTECT(1);

      char expected[128];
      snprintf(expected, sizeof(expected), "does not have %s, which rws needs for", hidden);
      if (strstr(message, expected) == NULL) {
        printf("FAILED: without %s: '%s', where an error naming it was expected\n", hidden, message);
        *failed = 1;
      }

      if (!lacking.inherited) {
        printf("FAILED: without %s: an error that is not an rws_unsupported_error\n", hidden);
        *failed = 1;
      }
    }
  }

  SEXP version = evaluate("R.version.string", R_BaseEnv);
  printf(
    "%s: without %s, which rws %s: %s\n",
    *failed ? "FAILED" : "ok",
    hidden,
    required ? "needs to start" : "can start without",
    CHAR(STRING_ELT(version, 0))
  );
}

/* ---- rws_info() ---- */

typedef struct info_call {
  const char* path;
  rws_file_info* info;
} info_call;

static SEXP describe(void* data)
{
  info_call* call = data;
  rws_info(call->path, call->info);
  return R_NilValue;
}

/* Whether describing the file at 'path' in 'info' is anything but an R
   error of class 'class', with 'expected' in its message, that leaves
   'info' as it was. */
static int info_error_fails(const char* path, rws_file_info* info, const char* expected, const char* class)
{
  rws_file_info before;
  if (info != NULL)
    before = *info;

  info_call call = { path, info };
  char message[256] = "";
  R_tryCatchError(describe, &call, note_message, message);
  class_check check = { class, 0, 0 };
  R_tryCatchError(describe, &call, check_class, &check);

  int changed = info != NULL && memcmp(&before, info, sizeof(before)) != 0;
  int failed = strstr(message, expected) == NULL || !check.inherited || changed;
  if (failed)
    printf("FAILED: rws_info() gave '%s', where '%s' of class %s was expected\n", message, expected, class);
  return failed;
}

/* What the header of the file at 'path' has after its bitmap, read without
   the library: the version of R that wrote it, and the name of its
   encoding. */
static const char* const header_fields =
  "local({"
  "  bytes <- readBin(path, 'raw', 1024L);"
  "  end <- 11L + as.integer(bytes[11L]);"
  "  version <- as.integer(bytes[end + 5:7]);"
  "  end <- end + 1L + as.integer(bytes[end + 1L]);"
  "  named <- bitwAnd(as.integer(bytes[12L]), 2L) != 0L;"
  "  size <- if (named) as.integer(bytes[end + 1L]) else 0L;"
  "  list(version, rawToChar(bytes[end + 1L + seq_len(size)]))"
  "})";

static int info_fails(void)
{
  SEXP file = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  const char* path = CHAR(STRING_ELT(file, 0));
  SEXP saved = PROTECT(new_workspace());
  evaluate("x <- runif(100)", saved);

  rws_save(saved, path, &compact);
  rws_file_info info = RWS_FILE_INFO_INIT;
  rws_info(path, &info);

  Rf_defineVar(Rf_install("path"), file, R_GlobalEnv);
  SEXP fields = PROTECT(evaluate(header_fields, R_GlobalEnv));
  SEXP running = PROTECT(evaluate("as.integer(unlist(getRversion()))", R_BaseEnv));
  const int rws_version[3] = { RWS_VERSION_MAJOR, RWS_VERSION_MINOR, RWS_VERSION_PATCH };

  int failed = info.size != sizeof(info) || info.format != RWS_FORMAT_VERSION ||
               info.content != RWS_INFO_WORKSPACE || info.compressed != 1 ||
               memcmp(info.rws_version, rws_version, sizeof(rws_version)) != 0 ||
               memcmp(info.r_version, INTEGER(running), sizeof(info.r_version)) != 0 ||
               memcmp(info.r_version, INTEGER(VECTOR_ELT(fields, 0)), sizeof(info.r_version)) != 0 ||
               strcmp(info.encoding, CHAR(STRING_ELT(VECTOR_ELT(fields, 1), 0))) != 0;
  if (failed)
    printf("FAILED: rws_info() of a compressed workspace\n");

  rws_write(R_NilValue, path, NULL);
  rws_file_info object = RWS_FILE_INFO_INIT;
  rws_info(path, &object);
  if (object.content != RWS_INFO_OBJECT || object.compressed != 0) {
    printf("FAILED: rws_info() of an object written without compression\n");
    failed = 1;
  }

  /* A caller compiled with a shorter structure gets the fields it has
     room for, and nothing is written after them. */
  size_t prefix = offsetof(rws_file_info, compressed);
  rws_file_info untouched;
  memset(&untouched, 0x55, sizeof(untouched));
  rws_file_info shorter = untouched;
  shorter.size = (unsigned) prefix;
  rws_info(path, &shorter);
  if (shorter.size != prefix || shorter.format != RWS_FORMAT_VERSION || shorter.content != RWS_INFO_OBJECT ||
      memcmp((char*) &shorter + prefix, (char*) &untouched + prefix, sizeof(shorter) - prefix) != 0) {
    printf("FAILED: rws_info() with a shorter structure\n");
    failed = 1;
  }

  /* One compiled with a longer structure gets zeros in what this library
     does not have. */
  struct {
    rws_file_info info;
    int later[2];
  } longer;
  memset(&longer, 0x55, sizeof(longer));
  longer.info.size = sizeof(longer);
  rws_info(path, &longer.info);
  object.size = sizeof(longer);
  if (memcmp(&longer.info, &object, sizeof(object)) != 0 || longer.later[0] != 0 || longer.later[1] != 0) {
    printf("FAILED: rws_info() with a longer structure\n");
    failed = 1;
  }

  rws_file_info unsized = info;
  unsized.size = 0;
  failed |= info_error_fails(NULL, &info, "rws: path must not be NULL", "rws_error");
  failed |= info_error_fails(path, NULL, "rws: info must not be NULL", "rws_error");
  failed |= info_error_fails(path, &unsized, "rws: the size of the file info is not set", "rws_error");
  remove(path);
  failed |= info_error_fails(path, &info, "rws: cannot open", "rws_io_error");

  UNPROTECT(4);
  return failed;
}

/* Run under R_ToplevelExec(), which is where an R error from the library ends up. */
static void run(void* data)
{
  int* failed = data;

  /* The error is caught here and not left to R_ToplevelExec(): under R
     4.4 and later on Windows, an error that gets that far in a program
     like this one crashes it now and then, whatever raised it. */
  /* A mode that names none, which takes R's error function to say so:
     the library has yet to look it up. */
  rws_write_options unknown = { .size = sizeof(rws_write_options), .compress = -1 };
  int refused = 0;
  R_tryCatchError(use_uninitialized, &unknown, note_error, &refused);
  if (!refused)
    printf("FAILED: no R error from a call made before rws_init()\n");

#if defined(FE_DOWNWARD) && defined(FE_TONEAREST) && defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
  if (initialization_fails())
    return;
#endif

  /* a second call is to change nothing */
  rws_init();
  rws_init();

  int wrong_r = Rf_asLogical(evaluate(runs_the_r_at_home, R_BaseEnv)) != TRUE;
  if (wrong_r)
    printf("FAILED: the R that is running is not the R whose home this is\n");

  SEXP saved = PROTECT(new_workspace());
  evaluate(workspace, saved);

  /* Check the default searches even when running diagnostics. */
  set_switch("RWS_DEDUP_PAYLOADS", NULL);
  set_switch("RWS_LARGE_DICTIONARIES", NULL);
  rws_write_options compressed = { .size = sizeof(rws_write_options), .compress = 1 };
  /* the one without the R package is before those that load it */
  *failed = !refused || wrong_r || null_path_fails() || error_classes_fail() || packageless_wrappers_fail()
    || round_trip_fails(saved, NULL)
    || round_trip_fails(saved, &compressed) || compression_fails() || unknown_mode_fails()
    || force_fails() || commit_status_fails() || option_sizes_fail() || hooks_fail() || info_fails() || metadata_fails()
#if defined(FE_DOWNWARD) && defined(FE_TONEAREST)
    || rounding_fails()
#endif
#ifdef FLUSHES_SUBNORMALS
    || flushed_subnormals_fail()
    || flushed_subnormal_keys_fail()
#endif
    || poll_fails() || pairlist_root_fails() || nested_write_fails() || no_r_headers_fail();
#ifdef RWS_TEST_WRAP_FSYNC
  *failed = *failed || sync_failure_fails();
#endif

  /* which R this was shows in the test's output, as it need not be the one built with */
  SEXP version = evaluate("R.version.string", R_BaseEnv);
  printf("%s: %s\n", *failed ? "FAILED" : "ok", CHAR(STRING_ELT(version, 0)));

  UNPROTECT(1);
}

/* What the library says of itself is what the header that it was built
   from says. Neither function needs R, which has yet to start. */
static int versions_fail(void)
{
  int version = RWS_VERSION_MAJOR * 10000 + RWS_VERSION_MINOR * 100 + RWS_VERSION_PATCH;
  if (RWS_VERSION != version) {
    printf("FAILED: RWS_VERSION is %d, and its three parts make %d\n", RWS_VERSION, version);
    return 1;
  }

  if (rws_version() != RWS_VERSION) {
    printf("FAILED: rws_version() is %d, and the header's version is %d\n", rws_version(), RWS_VERSION);
    return 1;
  }

  if (rws_format_version() != RWS_FORMAT_VERSION) {
    printf("FAILED: rws_format_version() is %d, and the header's is %d\n", rws_format_version(), RWS_FORMAT_VERSION);
    return 1;
  }

  return 0;
}

int main(int argc, char** argv)
{
  if (argc == 2 && !strcmp(argv[1], "--early-init")) {
    rws_init();
    return EXIT_SUCCESS;
  }

  if (argc == 2 && !strcmp(argv[1], "--early-read")) {
    rws_read(NULL, NULL);
    return EXIT_SUCCESS;
  }

  void (*body)(void*) = run;
  if (argc == 3 && !strcmp(argv[1], "--without")) {
    hidden = argv[2];
    body = run_without;
  }

  if (versions_fail())
    return EXIT_FAILURE;

  /* "-s" rather than "--no-echo", which R 3.6 does not know */
  char* args[] = { "rws-embed", "--vanilla", "--quiet", "-s" };
  Rf_initEmbeddedR(sizeof(args) / sizeof(args[0]), args);

  int failed = 1;
  if (!R_ToplevelExec(body, &failed)) {
    printf("FAILED: an R error\n");
    failed = 1;
  }

  Rf_endEmbeddedR(0);

  return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
