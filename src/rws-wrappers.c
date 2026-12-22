#include "rws-internal.h"

/*
 * A wrapper is a pair of R functions for a class: 'wrap' makes something
 * that can be serialized of an object that cannot, and 'unwrap' makes the
 * object of it again. The writer takes the first that there is of
 *
 *  - those registered with rws_register_wrapper(), in the R package,
 *    unless by a package that also declares one for the class;
 *  - those that a loaded package declares in its namespace, in a list
 *    named '.rws_wrappers';
 *  - those below, for packages that have such functions and declare none.
 *
 * Only the first need the rws R package. A program that embeds the library
 * has the others without it, and without code of its own.
 *
 * The file names the class and the package that the wrapper is from, which
 * is rws for those below. The reader looks there and nowhere else, since
 * what another package makes of the same class can be quite different. Nor
 * can the file say which of two wrappers of one package it was, so there
 * the declared one is always used.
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

bool rws_provides_wrapper(SEXP class)
{
  return provided_by(CHAR(class)) != NULL;
}

/* What 'env' binds 'name' to, or R_NilValue. */
static SEXP value_in(SEXP env, const char* name)
{
  SEXP sym = Rf_install(name);
  return rws_has_binding(sym, env) ? Rf_eval(sym, env) : R_NilValue;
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

/* What the package 'ns' declares, or R_NilValue if evaluating it fails, as
   lazy loading does once the package was installed again. The writer looks
   at every loaded package, whatever it writes, and one of them must not
   keep the objects of others from being saved. Do not ask first whether it
   is a promise: that takes internals of R which plain data does without. */
static SEXP declared_in(SEXP ns)
{
  SEXP sym = Rf_install(".rws_wrappers");
  if (!rws_has_binding(sym, ns))
    return R_NilValue;

  lookup call = { sym, ns };
  bool failed;
  SEXP value = rws_try(evaluate, &call, &failed);
  return failed ? R_NilValue : value;
}

/* The function called 'name' in a list of them, or R_NilValue. */
static SEXP function_in(SEXP list, const char* name)
{
  if (TYPEOF(list) != VECSXP)
    return R_NilValue;

  SEXP names = Rf_getAttrib(list, R_NamesSymbol);
  if (TYPEOF(names) != STRSXP)
    return R_NilValue;

  for (R_xlen_t i = 0; i < XLENGTH(names); i++)
    if (strcmp(CHAR(STRING_ELT(names, i)), name) == 0)
      return Rf_isFunction(VECTOR_ELT(list, i)) ? VECTOR_ELT(list, i) : R_NilValue;

  return R_NilValue;
}

/* Names are compared as R compares strings, whatever their encodings. */
static bool same_string(SEXP x, SEXP y)
{
  return R_compute_identical(x, y, 0);
}

/* What a list has for 'class', or R_NilValue: the value of a package's
   '.rws_wrappers', where anything but a named list declares nothing, or the
   R package's registry. */
static SEXP entry_for(SEXP wrappers, SEXP class)
{
  if (TYPEOF(wrappers) != VECSXP)
    return R_NilValue;

  SEXP names = PROTECT(Rf_getAttrib(wrappers, R_NamesSymbol));
  SEXP entry = R_NilValue;
  if (TYPEOF(names) == STRSXP) {
    for (R_xlen_t i = 0; i < XLENGTH(names); i++) {
      if (same_string(STRING_ELT(names, i), class)) {
        entry = VECTOR_ELT(wrappers, i);
        break;
      }
    }
  }
  UNPROTECT(1);
  return entry;
}

/* ---- for the writer ---- */

SEXP rws_registered_wrappers(void)
{
  SEXP ns = rws_r.registered_namespace("rws");
  if (ns == R_NilValue)
    return R_NilValue;

  SEXP registry = PROTECT(value_in(ns, "wrapper_registry"));
  SEXP registered = TYPEOF(registry) == ENVSXP ? value_in(registry, "registered") : R_NilValue;
  UNPROTECT(1);
  return registered;
}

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

/* Leaves two objects for the caller to UNPROTECT(). */
static void start_list(wrapper_list* list)
{
  list->names = R_NilValue;
  list->wrappers = R_NilValue;
  list->count = 0;
  list->capacity = 0;
  R_ProtectWithIndex(list->names, &list->names_index);
  R_ProtectWithIndex(list->wrappers, &list->wrappers_index);
}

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

static SEXP package_of(SEXP wrapper)
{
  return STRING_ELT(VECTOR_ELT(wrapper, RWS_WRAPPER_PACKAGE), 0);
}

/* Whether there is a wrapper for the class, of 'package' unless it is NULL. */
static bool has_wrapper(const wrapper_list* list, SEXP class, SEXP package)
{
  for (R_xlen_t i = 0; i < list->count; i++)
    if (same_string(STRING_ELT(list->names, i), class) &&
        (package == NULL || same_string(package_of(VECTOR_ELT(list->wrappers, i)), package)))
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

/* Those of a list named by class, but for the ones whose package has one in
   'declared', if that is not NULL. */
static void add_wrappers(wrapper_list* list, SEXP wrappers, const wrapper_list* declared)
{
  if (TYPEOF(wrappers) != VECSXP || XLENGTH(wrappers) == 0)
    return;

  SEXP names = PROTECT(Rf_getAttrib(wrappers, R_NamesSymbol));
  for (R_xlen_t i = 0; i < XLENGTH(wrappers); i++) {
    SEXP class = STRING_ELT(names, i);
    SEXP wrapper = VECTOR_ELT(wrappers, i);
    if (!has_wrapper(list, class, NULL) && (declared == NULL || !has_wrapper(declared, class, package_of(wrapper))))
      add_wrapper(list, class, wrapper);
  }
  UNPROTECT(1);
}

/* As in the R package's registry: a list of the package and the methods. */
static SEXP new_wrapper(SEXP package, SEXP wrap, SEXP unwrap)
{
  SEXP wrapper = PROTECT(Rf_allocVector(VECSXP, 3));
  SET_VECTOR_ELT(wrapper, RWS_WRAPPER_PACKAGE, Rf_ScalarString(package));
  SET_VECTOR_ELT(wrapper, RWS_WRAPPER_WRAP, wrap);
  SET_VECTOR_ELT(wrapper, RWS_WRAPPER_UNWRAP, unwrap);
  UNPROTECT(1);
  return wrapper;
}

static void add_declared(wrapper_list* list, SEXP package, SEXP ns)
{
  SEXP declared = PROTECT(declared_in(ns));
  SEXP names = PROTECT(TYPEOF(declared) == VECSXP ? Rf_getAttrib(declared, R_NamesSymbol) : R_NilValue);
  if (TYPEOF(names) == STRSXP) {
    for (R_xlen_t i = 0; i < XLENGTH(declared); i++) {
      /* a file with no name for the class could not be read */
      SEXP class = STRING_ELT(names, i);
      if (class == NA_STRING || CHAR(class)[0] == '\0' || has_wrapper(list, class, package))
        continue;

      /* one without its functions fails when an object needs it */
      SEXP methods = VECTOR_ELT(declared, i);
      SEXP wrapper = new_wrapper(package, function_in(methods, "wrap"), function_in(methods, "unwrap"));
      PROTECT(wrapper);
      add_wrapper(list, class, wrapper);
      UNPROTECT(1);
    }
  }
  UNPROTECT(2);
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
    if (!has_wrapper(list, class, NULL)) {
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

SEXP rws_collect_wrappers(SEXP previous, SEXP registered, SEXP namespaces)
{
  /* first, and each once: evaluating one can have another result each time */
  wrapper_list declared;
  start_list(&declared);
  for (R_xlen_t i = 0; i < XLENGTH(namespaces); i++) {
    SEXP name = STRING_ELT(namespaces, i);
    SEXP ns = rws_r.registered_namespace(Rf_translateChar(name));
    if (ns != R_NilValue)
      add_declared(&declared, name, ns);
  }

  wrapper_list list;
  start_list(&list);
  add_wrappers(&list, previous, NULL);
  add_wrappers(&list, registered, &declared);
  for (R_xlen_t i = 0; i < declared.count; i++)
    if (!has_wrapper(&list, STRING_ELT(declared.names, i), NULL))
      add_wrapper(&list, STRING_ELT(declared.names, i), VECTOR_ELT(declared.wrappers, i));
  add_provided(&list);

  SEXP wrappers = R_NilValue;
  if (list.count != 0) {
    resize(&list, list.count);
    Rf_setAttrib(list.wrappers, R_NamesSymbol, list.names);
    wrappers = list.wrappers;
  }
  UNPROTECT(4);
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

/* What 'package' registered to unwrap 'class' with, or R_NilValue. */
static SEXP registered_unwrap(SEXP class, SEXP package)
{
  SEXP registered = PROTECT(rws_registered_wrappers());
  SEXP wrapper = entry_for(registered, class);
  SEXP unwrap = R_NilValue;
  if (wrapper != R_NilValue && same_string(package_of(wrapper), package))
    unwrap = VECTOR_ELT(wrapper, RWS_WRAPPER_UNWRAP);
  UNPROTECT(1);
  return unwrap;
}

SEXP rws_find_unwrap(SEXP class, SEXP package)
{
  /* A file written with one of ours needs it still, whatever has been
     registered or declared for the class since. */
  const char* provider = strcmp(CHAR(package), "rws") == 0 ? provided_by(CHAR(class)) : NULL;
  if (provider != NULL) {
    SEXP unwrap = value_in(load_namespace(provider), "unwrap");
    if (!Rf_isFunction(unwrap))
      Rf_error("rws: package '%s' has no function 'unwrap'", provider);
    return unwrap;
  }

  /* loading a package is also when it registers its wrappers */
  const char* from = CHAR(package);
  SEXP ns = PROTECT(*from != '\0' ? load_namespace(Rf_translateChar(package)) : R_NilValue);

  /* Once, and with its own error if it cannot be evaluated. Do not go on
     to what the package registered then, as the writer does: the file does
     not say which of the two the object was written with, and the other
     one's method would make something else of it without a word. */
  SEXP declared = PROTECT(ns != R_NilValue ? value_in(ns, ".rws_wrappers") : R_NilValue);
  SEXP unwrap = function_in(entry_for(declared, class), "unwrap");
  if (unwrap == R_NilValue)
    unwrap = registered_unwrap(class, package);

  if (unwrap == R_NilValue) {
    Rf_error(
      "rws: no wrapper registered for class '%s'%s%s%s",
      CHAR(class),
      *from != '\0' ? " from package '" : "",
      from,
      *from != '\0' ? "'" : ""
    );
  }
  UNPROTECT(2);
  return unwrap;
}
