/*
 * What the tests need of C that takes R's API and nothing of rws, in a
 * library of their own that helper.R builds and loads when a test first
 * asks for one of its routines. The package's library has none of it.
 *
 * R looks for the ALTREP class that a stream names under the package that
 * the stream names with it, and loads that package to find it. A class that
 * the package registered would have its Unserialize method run on what any
 * R with the package installed reads. The classes here are registered under
 * a name that no package can have, so that only a process that has loaded
 * this library finds them, and one under the name of R's own as well.
 */

/* Rinternals.h otherwise makes cons() below another name for Rf_cons(). */
#define R_NO_REMAP

#include <fenv.h>
#include <locale.h>
#include <stdint.h>
#include <string.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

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
 * 'value' to -1, or that of strings to the first of them: what a package's
 * method could do to a vector that a load has made and hands to it. The
 * class is also registered under the package 'base', which is that of R's
 * own classes, and which R lets any library name, and under the name of one
 * of those.
 */
static struct {
  const char* name;
  const char* package;
  R_altrep_class_t class;
} changing_state_classes[] = {
  { .name = "changing_state", .package = CLASS_PACKAGE },
  { .name = "changing_state", .package = "base" },
  { .name = "deferred_string", .package = CLASS_PACKAGE },
};

#define CHANGING_STATE_CLASSES (sizeof(changing_state_classes) / sizeof(changing_state_classes[0]))

static SEXP changing_state_serialized_state(SEXP x)
{
  return R_altrep_data1(x);
}

static SEXP changing_state_unserialize(SEXP class, SEXP state)
{
  SEXP value = value_in(state);
  if ((TYPEOF(value) != REALSXP && TYPEOF(value) != STRSXP) || XLENGTH(value) < 100)
    Rf_error("'value' must be at least 100 doubles or strings");

  if (TYPEOF(value) == STRSXP)
    SET_STRING_ELT(value, 99, STRING_ELT(value, 0));
  else
    REAL(value)[99] = -1;

  R_altrep_class_t same = R_SUBTYPE_INIT(class);
  return R_new_altrep(same, state, R_NilValue);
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

static void init_changing_state_classes(DllInfo* dll)
{
  for (size_t i = 0; i < CHANGING_STATE_CLASSES; i++) {
    R_altrep_class_t class =
      R_make_altinteger_class(changing_state_classes[i].name, changing_state_classes[i].package, dll);

    R_set_altrep_Serialized_state_method(class, changing_state_serialized_state);
    R_set_altrep_Unserialize_method(class, changing_state_unserialize);
    R_set_altrep_Length_method(class, changing_state_length);
    R_set_altvec_Dataptr_method(class, changing_state_dataptr);
    changing_state_classes[i].class = class;
  }
}

static SEXP changing_state(SEXP env, SEXP name, SEXP package)
{
  if (TYPEOF(env) != ENVSXP)
    Rf_error("'env' must be an environment");

  for (size_t i = 0; i < CHANGING_STATE_CLASSES; i++) {
    if (strcmp(changing_state_classes[i].name, CHAR(Rf_asChar(name))) == 0 &&
        strcmp(changing_state_classes[i].package, CHAR(Rf_asChar(package))) == 0)
      return R_new_altrep(changing_state_classes[i].class, env, R_NilValue);
  }

  Rf_error("no such class");
}

/*
 * An ALTREP integer vector of no elements that holds doubles, integers
 * or strings.
 * Its Serialized_state method changes element 100, or the last element of
 * a shorter vector. A package's method could change a vector a save has
 * yet to write, or has compared with another, and a second one could undo
 * the change. Its state is a number, so a load hands nothing that it has
 * read to the Unserialize method.
 */
static R_altrep_class_t changing_when_written_class;

static SEXP changing_when_written_serialized_state(SEXP x)
{
  SEXP value = R_altrep_data1(x), to = R_altrep_data2(x);
  R_xlen_t at = XLENGTH(value) < 100 ? XLENGTH(value) - 1 : 99;
  if (at < 0)
    Rf_error("empty vector");
  if (TYPEOF(value) == STRSXP)
    SET_STRING_ELT(value, at, STRING_ELT(to, 0));
  else if (TYPEOF(value) == INTSXP)
    INTEGER(value)[at] = INTEGER(to)[0];
  else
    REAL(value)[at] = REAL(to)[0];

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
  if ((TYPEOF(value) != REALSXP && TYPEOF(value) != INTSXP && TYPEOF(value) != STRSXP) || XLENGTH(value) < 1)
    Rf_error("'value' must be a nonempty double, integer or character vector");
  if (TYPEOF(to) != TYPEOF(value) || XLENGTH(to) != 1)
    Rf_error("'to' must be an element for 'value'");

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

/*
 * An ALTREP list of the elements of another, which counts the calls of its
 * Length method: what a save runs of a package's code when it asks such a
 * list how long it is. R has had these lists since 4.3.
 */
#if R_VERSION >= R_Version(4, 3, 0)
static R_altrep_class_t counting_list_class;

static R_xlen_t counting_list_length(SEXP x)
{
  INTEGER(R_altrep_data2(x))[0]++;
  return XLENGTH(R_altrep_data1(x));
}

static SEXP counting_list_elt(SEXP x, R_xlen_t i)
{
  return VECTOR_ELT(R_altrep_data1(x), i);
}

static void init_counting_list_class(DllInfo* dll)
{
  counting_list_class = R_make_altlist_class("counting_list", CLASS_PACKAGE, dll);

  R_set_altrep_Length_method(counting_list_class, counting_list_length);
  R_set_altlist_Elt_method(counting_list_class, counting_list_elt);
}
#endif

/* NULL from an R that has no such lists. */
static SEXP counting_list(SEXP list, SEXP class)
{
#if R_VERSION >= R_Version(4, 3, 0)
  if (TYPEOF(list) != VECSXP || TYPEOF(class) != STRSXP)
    Rf_error("'list' must be a list and 'class' a character vector");

  SEXP calls = PROTECT(Rf_ScalarInteger(0));
  SEXP x = PROTECT(R_new_altrep(counting_list_class, list, calls));
  Rf_setAttrib(x, R_ClassSymbol, class);
  UNPROTECT(2);

  return x;
#else
  return R_NilValue;
#endif
}

/*
 * An ALTREP list that lets go of its first element once it has given it, the
 * next time that it is asked for its length, and makes its second where the
 * first one was. Whatever goes by the address of an object then takes one for
 * the other, unless it holds what it was given. A method for an element would
 * not do, as R collects no garbage while one runs. The list keeps both until
 * start_forgetting(), as R's compiler looks at them too.
 */
#if R_VERSION >= R_Version(4, 3, 0)
static R_altrep_class_t forgetful_list_class;

enum { KEEPS, WAITS, GAVE, FORGOT };

static R_xlen_t forgetful_list_length(SEXP x)
{
  int* stage = INTEGER(R_altrep_data2(x));
  if (*stage != GAVE)
    return 2;

  *stage = FORGOT;
  SEXP elements = R_altrep_data1(x);
  uintptr_t first = (uintptr_t) VECTOR_ELT(elements, 0);
  SET_VECTOR_ELT(elements, 0, R_NilValue);
  R_gc();

  SEXP cells = PROTECT(Rf_cons(R_NilValue, R_NilValue));
  for (int i = 0; i < 200000; i++) {
    SETCDR(cells, Rf_cons(R_NilValue, CDR(cells)));
    if ((uintptr_t) CDR(cells) == first)
      break;
  }

  SEXP second = CDR(cells);
  SETCDR(second, R_NilValue);
  SETCAR(second, CAR(VECTOR_ELT(elements, 1)));
  SET_VECTOR_ELT(elements, 1, second);
  UNPROTECT(1);
  return 2;
}

static SEXP forgetful_list_elt(SEXP x, R_xlen_t i)
{
  int* stage = INTEGER(R_altrep_data2(x));
  if (i == 0 && *stage == WAITS)
    *stage = GAVE;
  return VECTOR_ELT(R_altrep_data1(x), i);
}

static void init_forgetful_list_class(DllInfo* dll)
{
  forgetful_list_class = R_make_altlist_class("forgetful_list", CLASS_PACKAGE, dll);

  R_set_altrep_Length_method(forgetful_list_class, forgetful_list_length);
  R_set_altlist_Elt_method(forgetful_list_class, forgetful_list_elt);
}
#endif

/* A list of an external pointer and of a cell with 'value', or NULL from an R that has no such lists. */
static SEXP forgetful_list(SEXP value)
{
#if R_VERSION >= R_Version(4, 3, 0)
  SEXP elements = PROTECT(Rf_allocVector(VECSXP, 2));
  SET_VECTOR_ELT(elements, 0, R_MakeExternalPtr(NULL, R_NilValue, R_NilValue));
  SET_VECTOR_ELT(elements, 1, Rf_cons(value, R_NilValue));
  SEXP stage = PROTECT(Rf_ScalarInteger(KEEPS));
  SEXP x = R_new_altrep(forgetful_list_class, elements, stage);
  UNPROTECT(2);

  return x;
#else
  return R_NilValue;
#endif
}

static SEXP start_forgetting(SEXP x)
{
#if R_VERSION >= R_Version(4, 3, 0)
  INTEGER(R_altrep_data2(x))[0] = WAITS;
#endif
  return R_NilValue;
}

/*
 * An ALTREP integer vector that has R's serialization write what format()
 * makes of it, and so what the class attribute of the vector says: its
 * elements in base 16 for the class "hexmode", which is what its
 * Unserialize method takes them for. A package's method can call R code
 * that dispatches on the class in the same way. It can read any other
 * attribute too, and is an error here unless it finds names.
 */
static R_altrep_class_t formatted_state_class;

static SEXP formatted_state_serialized_state(SEXP x)
{
  if (TYPEOF(Rf_getAttrib(x, R_NamesSymbol)) != STRSXP)
    Rf_error("the class was not shown the names of the vector");

  SEXP call = PROTECT(Rf_lang2(Rf_install("format"), x));
  SEXP state = Rf_eval(call, R_BaseEnv);
  UNPROTECT(1);

  return state;
}

static SEXP formatted_state_unserialize(SEXP class, SEXP state)
{
  SEXP base = PROTECT(Rf_ScalarInteger(16));
  SEXP call = PROTECT(Rf_lang3(Rf_install("strtoi"), state, base));
  SEXP value = PROTECT(Rf_eval(call, R_BaseEnv));
  SEXP x = R_new_altrep(formatted_state_class, value, R_NilValue);
  UNPROTECT(3);

  return x;
}

static void init_formatted_state_class(DllInfo* dll)
{
  formatted_state_class = R_make_altinteger_class("formatted_state", CLASS_PACKAGE, dll);

  R_set_altrep_Serialized_state_method(formatted_state_class, formatted_state_serialized_state);
  R_set_altrep_Unserialize_method(formatted_state_class, formatted_state_unserialize);
  R_set_altrep_Length_method(formatted_state_class, fresh_state_length);
  R_set_altvec_Dataptr_method(formatted_state_class, fresh_state_dataptr);
  R_set_altvec_Dataptr_or_null_method(formatted_state_class, fresh_state_dataptr_or_null);
  R_set_altinteger_Elt_method(formatted_state_class, fresh_state_elt);
}

static SEXP formatted_state(SEXP x, SEXP s4, SEXP class)
{
  if (TYPEOF(x) != INTSXP)
    Rf_error("'x' must be an integer vector");

  /* R 3.6 copies the vector if R code sets these */
  SEXP result = PROTECT(R_new_altrep(formatted_state_class, x, R_NilValue));
  Rf_setAttrib(result, R_NamesSymbol, PROTECT(Rf_coerceVector(x, STRSXP)));
  Rf_setAttrib(result, R_ClassSymbol, class);
  if (Rf_asLogical(s4))
    result = Rf_asS4(result, TRUE, 0);
  UNPROTECT(2);

  return result;
}

/* ---- objects that R code cannot make, or cannot tell apart ---- */

static SEXP same_object(SEXP x, SEXP y)
{
  return Rf_ScalarLogical(x == y);
}

static SEXP is_altrep(SEXP x)
{
  return Rf_ScalarLogical(ALTREP(x));
}

static SEXP altrep_data1(SEXP x)
{
  return ALTREP(x) ? R_altrep_data1(x) : R_NilValue;
}

static SEXP altrep_data2(SEXP x)
{
  return ALTREP(x) ? R_altrep_data2(x) : R_NilValue;
}

static SEXP new_extptr(SEXP tag, SEXP prot)
{
  static int target;
  return R_MakeExternalPtr(&target, tag, prot);
}

static SEXP extptr_is_null(SEXP x)
{
  return Rf_ScalarLogical(R_ExternalPtrAddr(x) == NULL);
}

static SEXP new_weakref(SEXP key, SEXP value)
{
  return R_MakeWeakRef(key, value, R_NilValue, FALSE);
}

static SEXP cons(SEXP car, SEXP cdr, SEXP call)
{
  return Rf_asLogical(call) ? Rf_lcons(car, cdr) : Rf_cons(car, cdr);
}

static SEXP set_tag(SEXP x, SEXP tag)
{
  SET_TAG(x, tag);
  return x;
}

static SEXP car(SEXP x)
{
  return TYPEOF(x) == LISTSXP ? CAR(x) : R_NilValue;
}

static SEXP cdr(SEXP x)
{
  return CDR(x);
}

static SEXP force_strings(SEXP x)
{
  if (TYPEOF(x) != STRSXP)
    Rf_error("'x' must be a character vector");

  (void) DATAPTR_RO(x);
  return R_NilValue;
}

/* An object of type "object" without the S4 bit, as S7 creates. */
static SEXP bare_object(void)
{
  return Rf_asS4(Rf_allocS4Object(), FALSE, 0);
}

/* ---- a user-defined database ---- */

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
  return R_UnboundValue;
}

static int database_remove(const char* name, database_table* table)
{
  return 0;
}

static int assignments;

static SEXP database_assign(const char* name, SEXP value, database_table* table)
{
  assignments++;
  if (strcmp(name, "b") == 0)
    Rf_error("database assignment failed");
  return value;
}

static SEXP database_assignments(void)
{
  return Rf_ScalarInteger(assignments);
}

/* How often the database was asked for its variables, which attach() and
   detach() do, and a save that is refused does not. */
static int listings;

static SEXP database_objects(database_table* table)
{
  listings++;
  return Rf_allocVector(STRSXP, 0);
}

static SEXP database_listings(void)
{
  return Rf_ScalarInteger(listings);
}

static Rboolean database_can_cache(const char* name, database_table* table)
{
  return FALSE;
}

/* What attach() makes a user-defined database of: one with no variables. */
static SEXP database(void)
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

/* ---- the locale ---- */

/*
 * Change the locale that says what characters are the way a C library or
 * a program that embeds R does: R is not told, and goes by the locale
 * before until Sys.setlocale() is next called. Returns whether there is
 * such a locale.
 */
static SEXP c_setlocale(SEXP name)
{
  return Rf_ScalarLogical(setlocale(LC_CTYPE, CHAR(STRING_ELT(name, 0))) != NULL);
}

/* Has arithmetic on doubles treat subnormals as zero, or no longer. Does
   nothing on a platform that it does not know. */
static SEXP flush_subnormals(SEXP on)
{
#if defined(__SSE2__)
  const unsigned int bits = 0x8040; /* flush to zero, and denormals are zero */
  unsigned int kept = _mm_getcsr() & ~bits;
  _mm_setcsr(Rf_asLogical(on) ? kept | bits : kept);
#elif defined(__aarch64__) && defined(__GNUC__)
  const uint64_t bit = UINT64_C(1) << 24;
  uint64_t kept;
  __asm__ __volatile__("mrs %0, fpcr" : "=r"(kept));
  kept &= ~bit;
  __asm__ __volatile__("msr fpcr, %0" : : "r"(Rf_asLogical(on) ? kept | bit : kept));
#endif
  return R_NilValue;
}

/* Has arithmetic round down, or to nearest again. */
static SEXP round_down(SEXP on)
{
#ifdef FE_DOWNWARD
  fesetround(Rf_asLogical(on) ? FE_DOWNWARD : FE_TONEAREST);
#endif
  return R_NilValue;
}

static const R_CallMethodDef call_methods[] = {
  { "fresh_state", (DL_FUNC) &fresh_state, 1 },
  { "changing_state", (DL_FUNC) &changing_state, 3 },
  { "changing_when_written", (DL_FUNC) &changing_when_written, 2 },
  { "replacing_when_written", (DL_FUNC) &replacing_when_written, 3 },
  { "counting_list", (DL_FUNC) &counting_list, 2 },
  { "forgetful_list", (DL_FUNC) &forgetful_list, 1 },
  { "start_forgetting", (DL_FUNC) &start_forgetting, 1 },
  { "formatted_state", (DL_FUNC) &formatted_state, 3 },
  { "same_object", (DL_FUNC) &same_object, 2 },
  { "is_altrep", (DL_FUNC) &is_altrep, 1 },
  { "altrep_data1", (DL_FUNC) &altrep_data1, 1 },
  { "altrep_data2", (DL_FUNC) &altrep_data2, 1 },
  { "new_extptr", (DL_FUNC) &new_extptr, 2 },
  { "extptr_is_null", (DL_FUNC) &extptr_is_null, 1 },
  { "new_weakref", (DL_FUNC) &new_weakref, 2 },
  { "cons", (DL_FUNC) &cons, 3 },
  { "set_tag", (DL_FUNC) &set_tag, 2 },
  { "car", (DL_FUNC) &car, 1 },
  { "cdr", (DL_FUNC) &cdr, 1 },
  { "force_strings", (DL_FUNC) &force_strings, 1 },
  { "bare_object", (DL_FUNC) &bare_object, 0 },
  { "database", (DL_FUNC) &database, 0 },
  { "database_listings", (DL_FUNC) &database_listings, 0 },
  { "database_assignments", (DL_FUNC) &database_assignments, 0 },
  { "c_setlocale", (DL_FUNC) &c_setlocale, 1 },
  { "flush_subnormals", (DL_FUNC) &flush_subnormals, 1 },
  { "round_down", (DL_FUNC) &round_down, 1 },
  { NULL, NULL, 0 }
};

/* What R looks up by the name of the library when it loads it, whatever
   the compiler was told to hide: helper.R builds this file as 'rwstests'. */
attribute_visible void R_init_rwstests(DllInfo* dll)
{
  R_registerRoutines(dll, NULL, call_methods, NULL, NULL);
  R_useDynamicSymbols(dll, FALSE);

  init_fresh_state_class(dll);
  init_changing_state_classes(dll);
  init_changing_when_written_class(dll);
  init_replacing_when_written_class(dll);
  init_formatted_state_class(dll);
#if R_VERSION >= R_Version(4, 3, 0)
  init_counting_list_class(dll);
  init_forgetful_list_class(dll);
#endif
}
