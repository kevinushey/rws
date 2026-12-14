/*
 * Checks that the library works when linked into a program that embeds R,
 * the way a CMake project would use it: build a workspace, save it, load it
 * into another environment, and compare the two.
 *
 * The program is also run under versions of R other than the one it was
 * built with, so the workspace has in it something for each thing that
 * rws_init() chooses how to do: see src/rws-compat.c.
 */

#include <stdio.h>
#include <stdlib.h>

/* Ahead of R's headers, which MSVC would otherwise not take as C. */
#include "rws.h"

#include <Rembedded.h>
#include <Rinternals.h>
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
static int round_trip_fails(SEXP saved, const rws_options* options)
{
  /* a file of this process's own: several of these may run at once */
  SEXP file = PROTECT(evaluate("tempfile(fileext = '.rws')", R_BaseEnv));
  const char* path = CHAR(STRING_ELT(file, 0));
  rws_save(saved, path, options);

  /* a variable in the way of the active binding, which has to go first */
  SEXP loaded = PROTECT(new_workspace());
  evaluate("active <- 'in the way'", loaded);

  SEXP names = PROTECT(rws_load(path, loaded));
  SEXP untouched = PROTECT(new_workspace());
  rws_load(path, untouched);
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

#ifdef RWS_NO_ZSTD
static SEXP request_compression(void* options)
{
  if (options == NULL)
    return rws_serialize_compact(R_NilValue);
  return rws_serialize(R_NilValue, options);
}
#else
/* Every nonzero option selects balanced compression. Only the compact
   entry point should reuse the bytes of the second, distinct vector. */
static int compression_fails(void)
{
  SEXP object = PROTECT(evaluate(
    "local({ set.seed(135); x <- cumsum(sample.int(8L, 65536L, TRUE)); list(x, x[]) })",
    R_BaseEnv
  ));
  rws_options one = { 1 }, other = { 3 };
  SEXP balanced = PROTECT(rws_serialize(object, &one));
  SEXP again = PROTECT(rws_serialize(object, &other));
  SEXP compact = PROTECT(rws_serialize_compact(object));
  SEXP restored = PROTECT(rws_unserialize(RAW(compact), (size_t) XLENGTH(compact)));

  /* In the flags byte, bit 0 marks compression and bit 5 payload reuse. */
  int failed = 0;
  if (!R_compute_identical(balanced, again, 0) || (RAW(balanced)[13] & 0x21) != 0x01) {
    printf("FAILED: nonzero compression options did not select balanced compression\n");
    failed = 1;
  }
  if ((RAW(compact)[13] & 0x21) != 0x21 || !R_compute_identical(object, restored, 0) ||
      VECTOR_ELT(restored, 0) == VECTOR_ELT(restored, 1)) {
    printf("FAILED: compact compression did not preserve distinct vectors with equal payloads\n");
    failed = 1;
  }

  UNPROTECT(5);
  return failed;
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
  SEXP out = PROTECT(rws_unserialize(RAW(bytes), (size_t) XLENGTH(bytes)));
  int failed = CDR(Rf_eval(name, CAR(out))) != out;
  if (failed)
    printf("FAILED: a pairlist tail no longer refers to the root\n");

  UNPROTECT(5);
  return failed;
}

/* Called before rws_init() is, which is to be an R error. */
static SEXP use_uninitialized(void* data)
{
  (void) data;
  return rws_serialize(R_NilValue, NULL);
}

/* The handler of that error, with where to note that there was one. */
static SEXP note_error(SEXP condition, void* data)
{
  (void) condition;
  *(int*) data = 1;
  return R_NilValue;
}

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
    "rws::rws_register_wrapper('rws_nested', wrap, identity)",
    env
  );
  int caught = 0;
  R_tryCatchError(outer_write, env, note_error, &caught);
  int intact = Rf_asLogical(evaluate(
    "rws::rws_unregister_wrapper('rws_nested');"
    "identical(try(rws::rws_read(path), silent = TRUE), 'inner')",
    env
  ));
  evaluate("unlink(path)", env);
  UNPROTECT(1);
  if (!caught || intact != TRUE)
    printf("FAILED: a nested write did not survive an outer failure\n");
  return !caught || intact != TRUE;
}

/* Run under R_ToplevelExec(), which is where an R error from the library ends up. */
static void run(void* data)
{
  int* failed = data;

  /* The error is caught here and not left to R_ToplevelExec(): under R
     4.4 and later on Windows, an error that gets that far in a program
     like this one crashes it now and then, whatever raised it. */
  int refused = 0;
  R_tryCatchError(use_uninitialized, NULL, note_error, &refused);
  if (!refused)
    printf("FAILED: no R error from a call made before rws_init()\n");

  /* a second call is to change nothing */
  rws_init();
  rws_init();

  int wrong_r = Rf_asLogical(evaluate(runs_the_r_at_home, R_BaseEnv)) != TRUE;
  if (wrong_r)
    printf("FAILED: the R that is running is not the R whose home this is\n");

  SEXP saved = PROTECT(new_workspace());
  evaluate(workspace, saved);

  rws_options compressed = { 1 };
#ifdef RWS_NO_ZSTD
  int balanced_error = 0, compact_error = 0;
  R_tryCatchError(request_compression, &compressed, note_error, &balanced_error);
  R_tryCatchError(request_compression, NULL, note_error, &compact_error);
  int compression_failed = !balanced_error || !compact_error;
  if (compression_failed)
    printf("FAILED: compression accepted without Zstandard support\n");
#else
  int compression_failed = round_trip_fails(saved, &compressed) || compression_fails();
#endif
  *failed = !refused || wrong_r || round_trip_fails(saved, NULL)
    || compression_failed || pairlist_root_fails() || nested_write_fails();

  /* which R this was shows in the test's output, as it need not be the one built with */
  SEXP version = evaluate("R.version.string", R_BaseEnv);
  printf("%s: %s\n", *failed ? "FAILED" : "ok", CHAR(STRING_ELT(version, 0)));

  UNPROTECT(1);
}

int main(void)
{
  /* "-s" rather than "--no-echo", which R 3.6 does not know */
  char* args[] = { "rws-embed", "--vanilla", "--quiet", "-s" };
  Rf_initEmbeddedR(sizeof(args) / sizeof(args[0]), args);

  int failed = 1;
  if (!R_ToplevelExec(run, &failed))
    printf("FAILED: an R error\n");

  Rf_endEmbeddedR(0);

  return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
