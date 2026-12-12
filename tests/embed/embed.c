/*
 * Checks that the library works when linked into a program that embeds R,
 * the way a CMake project would use it: build a workspace, save it, load it
 * into another environment, and compare the two.
 */

#include <stdio.h>
#include <stdlib.h>

#include <Rembedded.h>
#include <Rinternals.h>
#include <R_ext/Parse.h>

#include "rws.h"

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

/* Save 'saved', load it into a new environment, and compare the two. */
static int round_trip_fails(SEXP saved, const rws_options* options)
{
  const char* path = "rws-embed-test.rws";
  rws_save(saved, path, options);

  SEXP loaded = PROTECT(new_workspace());
  SEXP names = PROTECT(rws_load(path, loaded));
  remove(path);

  Rf_defineVar(Rf_install("saved"), saved, R_GlobalEnv);
  Rf_defineVar(Rf_install("loaded"), loaded, R_GlobalEnv);
  SEXP ok = evaluate(
    "identical(loaded$x, saved$x) &&"
    "  identical(loaded$df, saved$df) &&"
    "  identical(loaded$f(3), saved$x[1:3]) &&"
    "  identical(environment(loaded$f), loaded)",
    R_GlobalEnv
  );

  int failed = Rf_asLogical(ok) != TRUE || XLENGTH(names) != 4;

  /* 'x' and 'y' were one vector when saved, and must be one vector again */
  SEXP x = Rf_eval(Rf_install("x"), loaded);
  SEXP y = Rf_eval(Rf_install("y"), loaded);
  failed = failed || x != y;

  UNPROTECT(2);
  return failed;
}

int main(void)
{
  /* "-s" rather than "--no-echo", which R 3.6 does not know */
  char* args[] = { "rws-embed", "--vanilla", "--quiet", "-s" };
  Rf_initEmbeddedR(sizeof(args) / sizeof(args[0]), args);

  SEXP saved = PROTECT(new_workspace());
  evaluate(
    "x <- runif(1000);"
    "y <- x;"
    "df <- data.frame(a = 1:3, b = letters[1:3]);"
    "f <- function(n) x[seq_len(n)]",
    saved
  );

  rws_options compressed = { 1 };
  int failed = round_trip_fails(saved, NULL) || round_trip_fails(saved, &compressed);

  UNPROTECT(1);
  Rf_endEmbeddedR(0);

  printf("%s\n", failed ? "FAILED" : "ok");
  return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
