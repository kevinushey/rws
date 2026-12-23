#include "rws-internal.h"

/*
 * Both getOption("rws") and a package's private .rws binding can have a
 * 'wrappers' list named by class. Each entry is a pair of functions, wrap
 * and unwrap. See ?rws_wrappers. The writer takes the first wrapper for
 * each class, looking in the option, loaded namespaces and built-ins in
 * that order. None of these lookups requires the rws R package.
 *
 * The reader uses only the source recorded in the file. As before, the
 * package name is empty for a session wrapper and "rws" for a built-in.
 * Two wrappers for the same class may use different representations.
 */

static const struct {
  const char* class;
  const char* package; /* whose wrap() and unwrap() are used */
} provided[] = {
  { "SpatRaster", "terra" },
  { "SpatVector", "terra" },
  { "SpatExtent", "terra" },
  { "SpatRasterDataset", "terra" },
  { "SpatRasterCollection", "terra" },
};

#define N_PROVIDED (sizeof(provided) / sizeof(provided[0]))

/* The package whose functions rws uses for 'class', or NULL. */
static const char* provided_by(const char* class)
{
  for (size_t i = 0; i < N_PROVIDED; i++)
    if (strcmp(provided[i].class, class) == 0)
      return provided[i].package;

  return NULL;
}

/* What 'env' binds 'name' to, or R_NilValue. */
static SEXP value_in(SEXP env, const char* name)
{
  SEXP sym = Rf_install(name);
  return rws_has_binding(sym, env) ? Rf_eval(sym, env) : R_NilValue;
}

/* Look up an exact name without dispatching a method on the list.
   Compare class names as R compares strings, whatever their encodings. */
static SEXP entry_for(SEXP list, SEXP name)
{
  if (TYPEOF(list) != VECSXP)
    return R_NilValue;

  SEXP names = PROTECT(Rf_getAttrib(list, R_NamesSymbol));
  SEXP entry = R_NilValue;
  if (TYPEOF(names) == STRSXP) {
    for (R_xlen_t i = 0; i < XLENGTH(names); i++) {
      if (R_compute_identical(STRING_ELT(names, i), name, 0)) {
        entry = VECTOR_ELT(list, i);
        break;
      }
    }
  }
  UNPROTECT(1);
  return entry;
}

static SEXP wrappers_in(SEXP config)
{
  return entry_for(config, PRINTNAME(Rf_install("wrappers")));
}

static SEXP function_in(SEXP pair, const char* name)
{
  SEXP value = entry_for(pair, PRINTNAME(Rf_install(name)));
  return Rf_isFunction(value) ? value : R_NilValue;
}

SEXP rws_user_wrappers(void)
{
  SEXP config = PROTECT(Rf_GetOption1(Rf_install("rws")));
  SEXP wrappers = wrappers_in(config);
  UNPROTECT(1);
  return wrappers;
}

typedef struct lookup {
  SEXP sym;
  SEXP env;
} lookup;

static SEXP evaluate(void* data)
{
  lookup* call = data;
  return Rf_eval(call->sym, call->env);
}

/* The writer scans every loaded namespace. Ignore a broken declaration
   there so unrelated objects can still be saved. The reader asks for a
   specific package and needs the original error if lazy loading fails. */
static SEXP declared_in(SEXP ns, const char* package)
{
  SEXP sym = Rf_install(".rws");
  if (!rws_has_binding(sym, ns))
    return R_NilValue;
  if (R_BindingIsActive(sym, ns)) {
    if (package != NULL)
      rws_error("rws: '.rws' in package '%s' is an active binding and must be a list", package);
    return R_NilValue;
  }

  lookup call = { sym, ns };
  bool failed = false;
  SEXP config = PROTECT(package == NULL ? rws_try(evaluate, &call, &failed) : evaluate(&call));
  SEXP wrappers = failed ? R_NilValue : wrappers_in(config);
  UNPROTECT(1);
  return wrappers;
}

/* ---- for the writer ---- */

SEXP rws_loaded_namespaces(void)
{
  SEXP call = PROTECT(Rf_lang1(Rf_install("loadedNamespaces")));
  SEXP names = Rf_eval(call, R_BaseEnv);
  UNPROTECT(1);
  return names;
}

typedef struct wrapper_list {
  SEXP names;
  SEXP wrappers;
  R_xlen_t count;
  R_xlen_t capacity;
  PROTECT_INDEX names_index;
  PROTECT_INDEX wrappers_index;
} wrapper_list;

static void resize(wrapper_list* list, R_xlen_t n)
{
  SEXP names = PROTECT(Rf_allocVector(STRSXP, n));
  SEXP wrappers = PROTECT(Rf_allocVector(VECSXP, n));
  for (R_xlen_t i = 0; i < list->count; i++) {
    SET_STRING_ELT(names, i, STRING_ELT(list->names, i));
    SET_VECTOR_ELT(wrappers, i, VECTOR_ELT(list->wrappers, i));
  }
  UNPROTECT(2);

  R_Reprotect(list->names = names, list->names_index);
  R_Reprotect(list->wrappers = wrappers, list->wrappers_index);
  list->capacity = n;
}

static bool has_wrapper(const wrapper_list* list, SEXP class)
{
  for (R_xlen_t i = 0; i < list->count; i++)
    if (R_compute_identical(STRING_ELT(list->names, i), class, 0))
      return true;

  return false;
}

/* The first wrapper added for a class is the one that is used. */
static void add_wrapper(wrapper_list* list, SEXP class, SEXP wrapper)
{
  if (list->count == list->capacity)
    resize(list, 2 * list->count + 8);

  SET_STRING_ELT(list->names, list->count, class);
  SET_VECTOR_ELT(list->wrappers, list->count, wrapper);
  list->count++;
}

/* Keep the package name and the two methods together for the writer. */
static SEXP new_wrapper(SEXP package, SEXP wrap, SEXP unwrap)
{
  SEXP wrapper = PROTECT(Rf_allocVector(VECSXP, 3));
  SET_VECTOR_ELT(wrapper, RWS_WRAPPER_PACKAGE, Rf_ScalarString(package));
  SET_VECTOR_ELT(wrapper, RWS_WRAPPER_WRAP, wrap);
  SET_VECTOR_ELT(wrapper, RWS_WRAPPER_UNWRAP, unwrap);
  UNPROTECT(1);
  return wrapper;
}

static void add_declared(wrapper_list* list, SEXP package, SEXP declared)
{
  SEXP names = PROTECT(TYPEOF(declared) == VECSXP ? Rf_getAttrib(declared, R_NamesSymbol) : R_NilValue);
  if (TYPEOF(names) == STRSXP) {
    for (R_xlen_t i = 0; i < XLENGTH(declared); i++) {
      /* a file with no name for the class could not be read */
      SEXP class = STRING_ELT(names, i);
      if (class == NA_STRING || CHAR(class)[0] == '\0' || has_wrapper(list, class))
        continue;

      /* one without its functions fails when an object needs it */
      SEXP methods = VECTOR_ELT(declared, i);
      SEXP wrapper = new_wrapper(package, function_in(methods, "wrap"), function_in(methods, "unwrap"));
      PROTECT(wrapper);
      add_wrapper(list, class, wrapper);
      UNPROTECT(1);
    }
  }
  UNPROTECT(1);
}

/* The call 'package:::name', to use where a function can be. */
static SEXP function_of(const char* package, const char* name)
{
  return Rf_lang3(Rf_install(":::"), Rf_install(package), Rf_install(name));
}

/* These are not evaluated until an object needs one. */
static void add_provided(wrapper_list* list)
{
  for (size_t i = 0; i < N_PROVIDED; i++) {
    if (rws_r.registered_namespace(provided[i].package) == R_NilValue)
      continue;

    SEXP class = PROTECT(Rf_mkCharLenCE(provided[i].class, (int) strlen(provided[i].class), CE_NATIVE));
    if (!has_wrapper(list, class)) {
      SEXP package = PROTECT(Rf_mkCharLenCE("rws", 3, CE_NATIVE));
      SEXP wrap = PROTECT(function_of(provided[i].package, "wrap"));
      SEXP unwrap = PROTECT(function_of(provided[i].package, "unwrap"));
      SEXP wrapper = PROTECT(new_wrapper(package, wrap, unwrap));
      add_wrapper(list, class, wrapper);
      UNPROTECT(4);
    }
    UNPROTECT(1);
  }
}

SEXP rws_collect_wrappers(SEXP previous, SEXP user, SEXP namespaces)
{
  wrapper_list list = { R_NilValue, R_NilValue, 0, 0, 0, 0 };
  R_ProtectWithIndex(list.names, &list.names_index);
  R_ProtectWithIndex(list.wrappers, &list.wrappers_index);

  /* Keep the indices and methods already in use for this write. */
  if (previous != R_NilValue) {
    SEXP names = PROTECT(Rf_getAttrib(previous, R_NamesSymbol));
    for (R_xlen_t i = 0; i < XLENGTH(previous); i++)
      add_wrapper(&list, STRING_ELT(names, i), VECTOR_ELT(previous, i));
    UNPROTECT(1);
  }

  add_declared(&list, STRING_ELT(R_BlankScalarString, 0), user);
  for (R_xlen_t i = 0; i < XLENGTH(namespaces); i++) {
    SEXP name = STRING_ELT(namespaces, i);
    SEXP ns = rws_r.registered_namespace(Rf_translateChar(name));
    if (ns != R_NilValue) {
      SEXP declared = PROTECT(declared_in(ns, NULL));
      add_declared(&list, name, declared);
      UNPROTECT(1);
    }
  }
  add_provided(&list);

  SEXP wrappers = R_NilValue;
  if (list.count != 0) {
    resize(&list, list.count);
    Rf_setAttrib(list.wrappers, R_NamesSymbol, list.names);
    wrappers = list.wrappers;
  }
  UNPROTECT(2);
  return wrappers;
}

/* ---- for the reader ---- */

static SEXP load_namespace(const char* name)
{
  SEXP ns = rws_r.registered_namespace(name);
  if (ns != R_NilValue)
    return ns;

  SEXP package = PROTECT(Rf_mkString(name));
  SEXP call = PROTECT(Rf_lang2(Rf_install("loadNamespace"), package));
  ns = Rf_eval(call, R_BaseEnv);
  UNPROTECT(2);
  return ns;
}

SEXP rws_find_unwrap(SEXP class, SEXP package)
{
  /* A built-in still reads its own files after a user override. */
  const char* provider = strcmp(CHAR(package), "rws") == 0 ? provided_by(CHAR(class)) : NULL;
  if (provider != NULL) {
    SEXP unwrap = value_in(load_namespace(provider), "unwrap");
    if (!Rf_isFunction(unwrap))
      rws_error("rws: package '%s' has no function 'unwrap'", provider);
    return unwrap;
  }

  const char* from = CHAR(package);
  SEXP ns = PROTECT(*from ? load_namespace(Rf_translateChar(package)) : R_NilValue);
  SEXP wrappers = PROTECT(*from ? declared_in(ns, from) : rws_user_wrappers());
  SEXP pair = PROTECT(entry_for(wrappers, class));
  SEXP unwrap = function_in(pair, "unwrap");
  if (unwrap == R_NilValue) {
    if (!*from)
      rws_error("rws: no wrapper for class '%s' in the 'rws' option", CHAR(class));
    rws_error("rws: no wrapper for class '%s' in package '%s'", CHAR(class), CHAR(package));
  }
  UNPROTECT(3);
  return unwrap;
}
