/*
 * ALTREP classes for the tests, in a library of their own that helper.R
 * builds and loads when a test first asks for a vector of one.
 *
 * R looks for the class that a stream names under the package that the
 * stream names with it, and loads that package to find it. A class that
 * the package registered would have its Unserialize method run on what any
 * R with the package installed reads. These are registered under a name
 * that no package can have, so that only a process that has loaded this
 * library finds them.
 */

#include <Rinternals.h>
#include <Rversion.h>
#include <R_ext/Altrep.h>
#include <R_ext/Rdynload.h>
#include <R_ext/Visibility.h>

#define CLASS_PACKAGE "rws tests"

/* An environment without a parent or a hash table. */
static SEXP new_frame(void)
{
#if R_VERSION >= R_Version(4, 1, 0)
  return R_NewEnv(R_EmptyEnv, FALSE, 0);
#else
  SEXP call = PROTECT(Rf_lang3(Rf_install("new.env"), Rf_ScalarLogical(FALSE), R_EmptyEnv));
  SEXP env = Rf_eval(call, R_BaseEnv);
  UNPROTECT(1);

  return env;
#endif
}

/* The variable 'value' in the frame of 'env', which holds it. */
static SEXP value_in(SEXP env)
{
  SEXP call = PROTECT(Rf_lang3(R_DollarSymbol, env, Rf_install("value")));
  SEXP value = Rf_eval(call, R_BaseEnv);
  UNPROTECT(1);

  return value;
}

/*
 * An ALTREP integer vector that has R's serialization write an environment
 * with a copy of its elements in it. Both are made each time they are asked
 * for, and nothing refers to them once they have been written.
 */
static R_altrep_class_t fresh_state_class;

static SEXP fresh_state_serialized_state(SEXP x)
{
  SEXP env = PROTECT(new_frame());
  SEXP value = PROTECT(Rf_duplicate(R_altrep_data1(x)));
  Rf_defineVar(Rf_install("value"), value, env);
  UNPROTECT(2);

  return env;
}

static SEXP fresh_state_unserialize(SEXP class, SEXP state)
{
  return R_new_altrep(fresh_state_class, value_in(state), R_NilValue);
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
  fresh_state_class = R_make_altinteger_class("fresh_state", CLASS_PACKAGE, dll);

  R_set_altrep_Serialized_state_method(fresh_state_class, fresh_state_serialized_state);
  R_set_altrep_Unserialize_method(fresh_state_class, fresh_state_unserialize);
  R_set_altrep_Length_method(fresh_state_class, fresh_state_length);
  R_set_altvec_Dataptr_method(fresh_state_class, fresh_state_dataptr);
  R_set_altvec_Dataptr_or_null_method(fresh_state_class, fresh_state_dataptr_or_null);
  R_set_altinteger_Elt_method(fresh_state_class, fresh_state_elt);
}

static SEXP fresh_state(SEXP x)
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
  SEXP value = value_in(state);
  if (TYPEOF(value) != REALSXP || XLENGTH(value) < 100)
    Rf_error("'value' must be at least 100 doubles");

  REAL(value)[99] = -1;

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
  changing_state_class = R_make_altinteger_class("changing_state", CLASS_PACKAGE, dll);

  R_set_altrep_Serialized_state_method(changing_state_class, changing_state_serialized_state);
  R_set_altrep_Unserialize_method(changing_state_class, changing_state_unserialize);
  R_set_altrep_Length_method(changing_state_class, changing_state_length);
  R_set_altvec_Dataptr_method(changing_state_class, changing_state_dataptr);
}

static SEXP changing_state(SEXP env)
{
  if (TYPEOF(env) != ENVSXP)
    Rf_error("'env' must be an environment");

  return R_new_altrep(changing_state_class, env, R_NilValue);
}

/*
 * An ALTREP integer vector of no elements that holds a vector of doubles.
 * Its Serialized_state method sets element 100 of them to the number it
 * was made with: what a package's method could do to a vector that a save
 * has yet to write, or has compared with another, and what a second one
 * could undo. Its state is a number, so a load hands nothing that it has
 * read to the Unserialize method.
 */
static R_altrep_class_t changing_when_written_class;

static SEXP changing_when_written_serialized_state(SEXP x)
{
  REAL(R_altrep_data1(x))[99] = REAL(R_altrep_data2(x))[0];

  return Rf_ScalarInteger(0);
}

static SEXP changing_when_written_unserialize(SEXP class, SEXP state)
{
  return Rf_allocVector(INTSXP, 0);
}

static void init_changing_when_written_class(DllInfo* dll)
{
  changing_when_written_class = R_make_altinteger_class("changing_when_written", CLASS_PACKAGE, dll);

  R_set_altrep_Serialized_state_method(changing_when_written_class, changing_when_written_serialized_state);
  R_set_altrep_Unserialize_method(changing_when_written_class, changing_when_written_unserialize);
  R_set_altrep_Length_method(changing_when_written_class, changing_state_length);
  R_set_altvec_Dataptr_method(changing_when_written_class, changing_state_dataptr);
}

static SEXP changing_when_written(SEXP value, SEXP to)
{
  if (TYPEOF(value) != REALSXP || XLENGTH(value) < 100)
    Rf_error("'value' must be at least 100 doubles");
  if (TYPEOF(to) != REALSXP || XLENGTH(to) != 1)
    Rf_error("'to' must be a number");

  return R_new_altrep(changing_when_written_class, value, to);
}

/*
 * An ALTREP integer vector of no elements that holds a list, or an
 * environment with one as 'value', which a list that has the vector in it
 * can be. Its Serialized_state method puts another element in one
 * position of the list: what a package's method could do to a list that
 * a save has looked at and has yet to write.
 */
static R_altrep_class_t replacing_when_written_class;

static SEXP replacing_when_written_serialized_state(SEXP x)
{
  SEXP list = R_altrep_data1(x);
  if (TYPEOF(list) == ENVSXP)
    list = value_in(list);
  SEXP to = R_altrep_data2(x);
  int at = Rf_asInteger(VECTOR_ELT(to, 0));
  if (TYPEOF(list) != VECSXP || at < 1 || at > XLENGTH(list))
    Rf_error("'at' must be a position in the list");

  SET_VECTOR_ELT(list, at - 1, VECTOR_ELT(to, 1));

  return Rf_ScalarInteger(0);
}

static void init_replacing_when_written_class(DllInfo* dll)
{
  replacing_when_written_class = R_make_altinteger_class("replacing_when_written", CLASS_PACKAGE, dll);

  R_set_altrep_Serialized_state_method(replacing_when_written_class, replacing_when_written_serialized_state);
  R_set_altrep_Unserialize_method(replacing_when_written_class, changing_when_written_unserialize);
  R_set_altrep_Length_method(replacing_when_written_class, changing_state_length);
  R_set_altvec_Dataptr_method(replacing_when_written_class, changing_state_dataptr);
}

static SEXP replacing_when_written(SEXP list, SEXP at, SEXP value)
{
  if (TYPEOF(list) != VECSXP && TYPEOF(list) != ENVSXP)
    Rf_error("'list' must be a list, or an environment that has one");

  SEXP to = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(to, 0, at);
  SET_VECTOR_ELT(to, 1, value);
  SEXP x = R_new_altrep(replacing_when_written_class, list, to);
  UNPROTECT(1);
  return x;
}

static const R_CallMethodDef call_methods[] = {
  { "fresh_state", (DL_FUNC) &fresh_state, 1 },
  { "changing_state", (DL_FUNC) &changing_state, 1 },
  { "changing_when_written", (DL_FUNC) &changing_when_written, 2 },
  { "replacing_when_written", (DL_FUNC) &replacing_when_written, 3 },
  { NULL, NULL, 0 }
};

/* What R looks up by the name of the library when it loads it, whatever
   the compiler was told to hide: helper.R builds this file as 'rwstests'. */
attribute_visible void R_init_rwstests(DllInfo* dll)
{
  R_registerRoutines(dll, NULL, call_methods, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);

  init_fresh_state_class(dll);
  init_changing_state_class(dll);
  init_changing_when_written_class(dll);
  init_replacing_when_written_class(dll);
}
