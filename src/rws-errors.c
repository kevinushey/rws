#include <stdarg.h>

#include "rws-internal.h"

/*
 * Every error of an initialized library is signalled here, as a condition
 * with classes that a caller can tell failures apart by: see "Errors" in
 * rws.h, which is where a class is documented before anything here gives
 * it to an error.
 */

/* What each kind of error has ahead of "rws_error". */
static const char* const subclasses[] = {
  [RWS_ERROR] = NULL,
  [RWS_CORRUPT_ERROR] = "rws_corrupt_error",
  [RWS_UNSUPPORTED_ERROR] = "rws_unsupported_error",
  [RWS_IO_ERROR] = "rws_io_error",
  [RWS_MEMORY_ERROR] = "rws_memory_error",
};

RWS_TAKES(values, n)
static SEXP strings(const char* const* values, int n)
{
  SEXP result = PROTECT(Rf_allocVector(STRSXP, n));
  for (int i = 0; i < n; i++)
    SET_STRING_ELT(result, i, Rf_mkCharLenCE(values[i], (int) strlen(values[i]), CE_NATIVE));

  UNPROTECT(1);
  return result;
}

RWS_CONSTANT(RWS_MEMORY_ERROR)
RWS_REQUIRES(class <= RWS_VALUE(RWS_MEMORY_ERROR))
static SEXP classes_of(rws_error_class class)
{
  const char* names[4];
  int n = 0;
  if (subclasses[class] != NULL)
    names[n++] = subclasses[class];
  names[n++] = "rws_error";
  names[n++] = "error";
  names[n++] = "condition";

  return strings(names, n);
}

/*
 * The call that Rf_error() would report: that of the R function that the
 * library was called from, or NULL if there is none.
 *
 * R's API has no way to ask for it, and sys.call() finds its place among
 * the calls by the function it is evaluated in, so a call to it from here
 * finds nothing. This makes that function and calls it:
 *
 *   function() if (sys.nframe() > 1L) sys.call(-1L)
 */
static SEXP calling_call(void)
{
  SEXP depth = PROTECT(Rf_lang1(Rf_install("sys.nframe")));
  SEXP nested = PROTECT(Rf_lang3(Rf_install(">"), depth, Rf_ScalarInteger(1)));
  SEXP caller = PROTECT(Rf_lang2(Rf_install("sys.call"), Rf_ScalarInteger(-1)));
  SEXP body = PROTECT(Rf_lang3(Rf_install("if"), nested, caller));
  SEXP definition = PROTECT(Rf_lang3(Rf_install("function"), R_NilValue, body));
  SEXP fn = PROTECT(Rf_eval(definition, R_BaseEnv));

  SEXP call = PROTECT(Rf_lang1(fn));
  SEXP result = Rf_eval(call, R_BaseEnv);
  UNPROTECT(7);
  return result;
}

void rws_raise(rws_error_class class, const char* format, ...)
{
  rws_allow_interrupts();

  /* as much as R keeps of the message of an error of its own */
  char message[8192];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);

  static const char* const fields[] = { "message", "call" };
  SEXP condition = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(condition, 0, Rf_mkString(message));
  SET_VECTOR_ELT(condition, 1, calling_call());
  Rf_setAttrib(condition, R_NamesSymbol, strings(fields, 2));
  Rf_setAttrib(condition, R_ClassSymbol, classes_of(class));

  SEXP stop = PROTECT(Rf_lang2(Rf_install("stop"), condition));
  Rf_eval(stop, R_BaseEnv);

  /* stop() does not return, but the compiler has to be told */
  rws_init_error("%s", message);
}

void rws_corrupt(const char* what)
{
  rws_raise(RWS_CORRUPT_ERROR, "rws: input is corrupt or truncated (%s)", what);
}
