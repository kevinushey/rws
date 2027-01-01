/*
 * Finding out what the running R is and has, and the stand-ins for the
 * entry points that it lacks; see rws-compat.h.
 */

#ifdef _WIN32
# include <windows.h>
#else
# ifndef _GNU_SOURCE
#  define _GNU_SOURCE /* for dladdr() */
# endif
# include <dlfcn.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rws-internal.h"

rws_runtime rws_r;
uint64_t rws_hash_seed;

/* ---- looking up R's entry points ---- */

/*
 * A handle on the library that R itself is in, given the address of
 * something in it. Entry points are looked up there and not in the whole
 * process, where a name as plain as NAMED or LEVELS could be someone
 * else's.
 */
#ifdef _WIN32

static void* r_library(const void* address)
{
  HMODULE module;
  DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
  if (!GetModuleHandleExA(flags, (LPCSTR) address, &module))
    return NULL;

  return module;
}

static void* library_symbol(const char* name, void* library)
{
  if (library == NULL)
    return NULL;

  return (void*) GetProcAddress((HMODULE) library, name);
}

static void release_library(void* library)
{
  /* nothing to give back: the handle was taken without a reference */
  (void) library;
}

/* An entry point of the R that the process has loaded, if it has. */
static void* process_symbol(const char* name)
{
  return library_symbol(name, GetModuleHandleA("R.dll"));
}

#else

static void* r_library(const void* address)
{
# ifdef RTLD_NOLOAD
  Dl_info info;
  if (dladdr(address, &info) != 0 && info.dli_fname != NULL)
    return dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
# endif

  return NULL;
}

static void* library_symbol(const char* name, void* library)
{
  /* An address does not always lead to a library that can be opened: a
     program that was not built to be relocated has a copy of each of R's
     variables that it refers to, and that copy is what the address of one
     is. Whatever the process has loaded for all to see is searched in
     that case. */
  return dlsym(library != NULL ? library : RTLD_DEFAULT, name);
}

/* What was looked up stays good: R's library is loaded for as long as R
   is running in the process, with or without this reference to it. */
static void release_library(void* library)
{
  if (library != NULL)
    dlclose(library);
}

/* An entry point of the R that the process has loaded for all to see, if
   it has. */
static void* process_symbol(const char* name)
{
  return dlsym(RTLD_DEFAULT, name);
}

#endif

/* Function pointers are filled in from data pointers. */
typedef char rws_assert_pointer_sizes[sizeof(void*) == sizeof(void (*)(void)) ? 1 : -1];

typedef struct lookup {
  rws_lookup_fn fn;
  void* data;
  char missing[256]; /* the names that were needed and not found, separated by commas */
} lookup;

static void note_missing(lookup* l, const char* name)
{
  size_t used = strlen(l->missing);
  snprintf(l->missing + used, sizeof(l->missing) - used, "%s%s", used > 0 ? ", " : "", name);
}

/*
 * Set the pointer to a function that 'slot' is the address of to R's
 * entry point of the given name, or to NULL if the running R has none.
 * Nothing checks that the function is of the type that the pointer says.
 */
static bool find(lookup* l, void* slot, const char* name)
{
  void* address = l->fn(name, l->data);
  memcpy(slot, &address, sizeof(address));

  return address != NULL;
}

/* As find(), for an entry point that there is no doing without. */
static void need(lookup* l, void* slot, const char* name)
{
  if (!find(l, slot, name))
    note_missing(l, name);
}

/* Set what 'slot' is the address of to the value of R's variable of the
   given name, which there is no doing without. */
static void need_value(lookup* l, void* slot, size_t size, const char* name)
{
  const void* address = l->fn(name, l->data);
  RWS_TRUSTED_BOUND(
    RWS_ROOM(address) >= size,
    "the variable that R has under this name is of the type that the slot was declared with; no room is used if R has none"
  );
  if (address != NULL)
    memcpy(slot, address, size);
  else
    note_missing(l, name);
}

/* ---- without R ---- */

#if defined(__GNUC__) || defined(__clang__)
# define RWS_TRAP() __builtin_trap()
#else
# define RWS_TRAP() abort()
#endif

/* Until R creates its NULL object, even Rf_error() cannot be called.
   Only an embedding application can reach this before R starts. */
static RWS_NORETURN void no_running_r(void)
{
#ifdef RWS_R_PACKAGE
  RWS_TRAP();
#else
  fputs("rws: R has not been initialized\n", stderr);
  exit(EXIT_FAILURE);
#endif
}

/*
 * Signal an R error from where 'rws_r' may not have R's entry point for
 * that: from a library that is not initialized, or that the entry point
 * was not found for. The R that the process has loaded is then asked for
 * it. A process that has none loaded where it can be found is stopped:
 * there is nobody to signal an error to, and no other way out of a
 * function that returns nothing.
 */
static RWS_NORETURN void fail(const char* format, const char* detail)
{
  if (R_NilValue == NULL) {
    const SEXP* nil = process_symbol("R_NilValue");
    RWS_TRUSTED_BOUND(
      RWS_ROOM(nil) >= sizeof(*nil),
      "the variable that R has under this name is a SEXP; no room is used if the process has none"
    );
    if (nil == NULL || *nil == NULL)
      no_running_r();
  }

  void (*error)(const char*, ...) = rws_r.r_Rf_error;
  if (error == NULL) {
    void* address = process_symbol("Rf_error");
    memcpy(&error, &address, sizeof(address));
  }

  if (error != NULL)
    error(format, detail);

  RWS_TRAP();
}

void rws_not_initialized(void)
{
  fail("rws: %s", "the library has not been initialized, or initializing it failed");
}

RWS_REQUIRES(use <= RWS_VALUE(RWS_USE_OBJECT_BIT))
void rws_lacks_internal(const char* name, rws_use use)
{
  static const char* const uses[] = {
    [RWS_USE_GROWABLE] = "the growable bit of vectors",
    [RWS_USE_WRAPPERS] = "ALTREP wrappers",
    [RWS_USE_CELLS] = "calls and pairlists",
    [RWS_USE_CLOSURES] = "closures",
    [RWS_USE_PROMISES] = "promises",
    [RWS_USE_DOTS] = "'...' lists",
    [RWS_USE_MISSING] = "missing arguments",
    [RWS_USE_SHADOWED] = "shadowed bindings",
    [RWS_USE_ENVIRONMENTS] = "environments",
    [RWS_USE_FRAME_CELLS] = "environments saved cell by cell",
    [RWS_USE_ATTRIBUTES] = "repeated or NULL attributes",
    [RWS_USE_OBJECT_BIT] = "an object bit without a class"
  };

  rws_unsupported(
    "rws: R %d.%d.%d does not have %s, which rws needs for %s",
    rws_r.version >> 16,
    (rws_r.version >> 8) & 0xff,
    rws_r.version & 0xff,
    name,
    uses[use]
  );
}

/* ---- stand-ins ---- */

/*
 * What the stand-ins are made of: entry points that rws_init() looks up
 * only if it chose a stand-in that calls them, so that most are NULL
 * under any one version of R. Nothing else may call them.
 */
static struct {
  int (*refcnt)(SEXP x);
  int (*named)(SEXP x);
  void (*set_formals)(SEXP closure, SEXP v);
  void (*set_body)(SEXP closure, SEXP v);
  void (*set_cloenv)(SEXP closure, SEXP v);
  SEXP (*attrib)(SEXP x);
  void (*unset_s4_object)(SEXP x);
  SEXP namespace_registry;
  SEXP (*symvalue)(SEXP sym);
  SEXP (*find_var_in_frame3)(SEXP env, SEXP sym, Rboolean get);
  SEXP (*new_hashed_env_old)(SEXP parent, SEXP size);

  /* R 4.6: what describe_binding_by_type() and force_binding_by_api() are made of */
  int (*get_binding_type)(SEXP sym, SEXP env);
  SEXP (*get_var)(SEXP sym, SEXP env, Rboolean inherits);
  SEXP (*get_var_ex)(SEXP sym, SEXP env, Rboolean inherits, SEXP if_not_found);
  SEXP (*delayed_binding_expression)(SEXP sym, SEXP env);
  SEXP (*delayed_binding_environment)(SEXP sym, SEXP env);
  SEXP (*forced_binding_expression)(SEXP sym, SEXP env);
} parts;

/* R 4.0 to 4.4, where MAYBE_SHARED() is a macro that R's headers define as this. */
static int maybe_shared_by_refcnt(SEXP x)
{
  return parts.refcnt(x) > 1;
}

/* R 3.6, likewise. */
static int maybe_shared_by_named(SEXP x)
{
  return parts.named(x) > 1;
}

static SEXP registered_namespace_by_name(const char* name)
{
  SEXP sym = Rf_install(name);
  if (!rws_has_binding(sym, parts.namespace_registry))
    return R_NilValue;

  return Rf_eval(sym, parts.namespace_registry);
}

/* Before R_NewEnv was exported, R_NewHashedEnv took an R integer
   for its size. Keep that ABI separate from the newer int argument. */
static SEXP new_env_by_old_api(SEXP parent, int hash, int size)
{
  if (!hash)
    return rws_r.new_environment(R_NilValue, R_NilValue, parent);

  SEXP size_arg = PROTECT(Rf_ScalarInteger(size));
  SEXP env = parts.new_hashed_env_old(parent, size_arg);
  UNPROTECT(1);
  return env;
}

static SEXP new_env_by_call(SEXP parent, int hash, int size)
{
  SEXP hash_arg = PROTECT(Rf_ScalarLogical(hash));
  SEXP size_arg = PROTECT(Rf_ScalarInteger(size));
  SEXP call = PROTECT(
    Rf_lang4(
      Rf_install("new.env"),
      hash_arg,
      parent,
      size_arg
    )
  );

  SEXP env = Rf_eval(call, R_BaseEnv);
  UNPROTECT(3);

  return env;
}

static SEXP mk_closure_of_parts(SEXP formals, SEXP body, SEXP env)
{
  SEXP closure = PROTECT(rws_r.alloc_sexp(CLOSXP));
  parts.set_formals(closure, formals);
  parts.set_body(closure, body);
  parts.set_cloenv(closure, env);
  UNPROTECT(1);

  return closure;
}

static int any_attrib_of_list(SEXP x)
{
  return parts.attrib(x) != R_NilValue;
}

/* As R_mapAttrib() does, stop at the first call that returns other than
   NULL, and protect the cell and the value: 'fn' can run R code that
   removes the attribute, and only the cell leads on to the rest. */
static SEXP map_attrib_of_list(SEXP x, rws_attribute_fn fn, void* data)
{
  PROTECT_INDEX index;
  SEXP a = parts.attrib(x);
  PROTECT_WITH_INDEX(a, &index);

  SEXP result = NULL;
  for (; a != R_NilValue; REPROTECT(a = CDR(a), index)) {
    SEXP value = PROTECT(CAR(a));
    result = fn(TAG(a), value, data);
    UNPROTECT(1);
    if (result != NULL)
      break;
  }

  UNPROTECT(1);
  return result;
}

static void clear_attrib_of_list(SEXP x)
{
  rws_r.set_attrib(x, R_NilValue);
  rws_r.set_object(x, 0);
  parts.unset_s4_object(x);
}

static SEXP altrep_class_name_of_list(SEXP x)
{
  return CAR(parts.attrib(ALTREP_CLASS(x)));
}

static SEXP altrep_class_package_of_list(SEXP x)
{
  return CADR(parts.attrib(ALTREP_CLASS(x)));
}

/* R before 4.2, which needs R_findVarLocInFrame for this: see choose_bindings(). */
static Rboolean exists_var_by_cell(SEXP env, SEXP sym)
{
  /* not Rf_findVarInFrame3(), which calls the function of an active binding
     even when asked only whether there is one */
  return rws_r.find_var_loc_in_frame(env, sym).cell != NULL ? TRUE : FALSE;
}

static void remove_var_by_call(SEXP sym, SEXP env)
{
  SEXP name = PROTECT(Rf_ScalarString(PRINTNAME(sym)));
  SEXP call = PROTECT(Rf_lang3(Rf_install("rm"), name, env));
  SET_TAG(CDR(call), Rf_install("list"));
  SET_TAG(CDDR(call), Rf_install("envir"));

  Rf_eval(call, R_BaseEnv);
  UNPROTECT(2);
}

static SEXP active_binding_function_of_cell(SEXP sym, SEXP env)
{
  /* Nothing in R 3.6 hands the function over without calling it, so it is
     taken from where R keeps it, as R_ActiveBindingFunction() does: the
     symbol for a binding in base, and the binding cell otherwise. */
  if (env == R_BaseEnv || env == R_BaseNamespace)
    return parts.symvalue(sym);

  return CAR(rws_binding_cell(sym, env, RWS_USE_ENVIRONMENTS));
}

static void make_delayed_binding_of_promise(SEXP sym, SEXP code, SEXP eval_env, SEXP env)
{
  SEXP promise = PROTECT(rws_r.alloc_sexp(PROMSXP));
  rws_r.set_prcode(promise, code);
  rws_r.set_prenv(promise, eval_env);
  rws_r.set_prvalue(promise, R_UnboundValue);
  Rf_defineVar(sym, promise, env);
  UNPROTECT(1);
}

static void make_forced_binding_of_promise(SEXP sym, SEXP code, SEXP value, SEXP env)
{
  SEXP promise = PROTECT(rws_r.alloc_sexp(PROMSXP));
  rws_r.set_prcode(promise, code);
  rws_r.set_prenv(promise, R_NilValue);
  rws_r.set_prvalue(promise, value);
  Rf_defineVar(sym, promise, env);
  UNPROTECT(1);
}

/* ---- describing a binding ---- */

/* R's R_BindingType_t, which only the headers of R 4.6 and later have. */
enum {
  BINDING_TYPE_VALUE = 1,
  BINDING_TYPE_MISSING = 2,
  BINDING_TYPE_DELAYED = 3,
  BINDING_TYPE_FORCED = 4,
  BINDING_TYPE_ACTIVE = 5
};

/*
 * Describe a promise bound in the base environment, where a binding is in
 * its symbol and there is no cell to find the promise in. That leaves R's
 * API, which sees through what rws_promise_binding() keeps; the promises
 * of a lazy-load database, which are the ones found there, have none of it.
 */
static void describe_base_promise(SEXP sym, SEXP env, int type, rws_binding* binding)
{
  if (type == BINDING_TYPE_DELAYED) {
    binding->type = RWS_BINDING_DELAYED;
    binding->code = parts.delayed_binding_expression(sym, env);
    binding->env = parts.delayed_binding_environment(sym, env);
  } else {
    binding->type = RWS_BINDING_FORCED;
    binding->code = parts.forced_binding_expression(sym, env);
    binding->value = parts.get_var(sym, env, FALSE);
  }
}

/* R 4.6 and later, which say what kind of binding a variable has. */
static void describe_binding_by_type(SEXP sym, SEXP env, rws_binding* binding)
{
  int type = parts.get_binding_type(sym, env);

  switch (type) {
  case BINDING_TYPE_VALUE: {
    /* C code can leave a cell that holds R_UnboundValue. R says of one
       that it has a value, and then that there is no such object. */
    SEXP value = parts.get_var_ex(sym, env, FALSE, R_UnboundValue);
    if (value == R_UnboundValue) {
      binding->type = RWS_BINDING_UNBOUND;
      break;
    }

    binding->type = RWS_BINDING_VALUE;
    binding->value = value;
    break;
  }
  case BINDING_TYPE_MISSING:
    binding->type = RWS_BINDING_MISSING;
    break;
  case BINDING_TYPE_DELAYED:
  case BINDING_TYPE_FORCED: {
    SEXP cell = rws_binding_cell(sym, env, RWS_USE_PROMISES);
    if (cell == NULL) {
      describe_base_promise(sym, env, type, binding);
      break;
    }

    if (TYPEOF(CAR(cell)) != PROMSXP)
      rws_error("rws: internal error: '%s' is not bound to a promise", CHAR(PRINTNAME(sym)));

    rws_promise_binding(CAR(cell), binding);
    break;
  }
  case BINDING_TYPE_ACTIVE:
    binding->type = RWS_BINDING_ACTIVE;
    binding->value = rws_r.active_binding_function(sym, env);
    break;
  default:
    binding->type = RWS_BINDING_UNBOUND;
    break;
  }
}

/* Earlier versions, where the kind of binding shows in what a variable is bound to. */
static void describe_binding_by_value(SEXP sym, SEXP env, rws_binding* binding)
{
  if (R_BindingIsActive(sym, env)) {
    binding->type = RWS_BINDING_ACTIVE;
    binding->value = rws_r.active_binding_function(sym, env);
    return;
  }

  SEXP value = parts.find_var_in_frame3(env, sym, TRUE);
  if (value == R_UnboundValue) {
    binding->type = RWS_BINDING_UNBOUND;
  } else if (value == R_MissingArg) {
    binding->type = RWS_BINDING_MISSING;
  } else if (TYPEOF(value) == PROMSXP) {
    rws_promise_binding(value, binding);
  } else {
    binding->type = RWS_BINDING_VALUE;
    binding->value = value;
  }
}

/* ---- evaluating a promise ---- */

static void force_binding_by_api(SEXP sym, SEXP env)
{
  parts.get_var(sym, env, FALSE);
}

static void force_binding_by_value(SEXP sym, SEXP env)
{
  SEXP promise = PROTECT(parts.find_var_in_frame3(env, sym, TRUE));
  Rf_eval(promise, env);
  UNPROTECT(1);
}

/* ---- attributes without SET_ATTRIB or SET_OBJECT ---- */

RWS_GHOST(enum { CELL_BYTES = sizeof(SEXP) };)
RWS_CONSTANT(CELL_BYTES)

/* Follow the cells of a pairlist along the attributes of an object: what
   is left of the list, or NULL from the first attribute that differs. */
RWS_TAKES(data, RWS_VALUE(CELL_BYTES))
static SEXP follow_attribute(SEXP name, SEXP value, void* data)
{
  SEXP* cell = data;
  if (*cell == R_NilValue || TAG(*cell) != name || CAR(*cell) != value) {
    *cell = NULL;
    return R_NilValue;
  }

  *cell = CDR(*cell);
  return NULL;
}

/* Whether 'x' has the attributes of the cells of 'attributes', in their order. */
static bool has_attributes(SEXP x, SEXP attributes)
{
  SEXP cell = attributes;
  rws_map_attributes(x, follow_attribute, &cell);
  return cell == R_NilValue;
}

static SEXP class_value(SEXP name, SEXP value, void* data)
{
  (void) data;
  return name == R_ClassSymbol ? value : NULL;
}

/*
 * Without SET_OBJECT, R sets the object bit where it gives an object a
 * class. SET_ATTRIB then puts the attributes as written in the place of
 * that class.
 *
 * Without SET_ATTRIB, each attribute goes through R_do_slot_assign(),
 * which stores the value it is given under any name but .Data, and
 * Rf_setAttrib() stores it there; Rf_setAttrib() would check and rewrite
 * names, dim, dimnames, class, tsp, comment and row.names. Neither sets
 * the object bit. What they cannot attach as written is a name that came
 * before, whose value they replace, and a NULL value, which they drop or
 * store as a symbol of their own: the comparison after finds both.
 *
 * Without either, the first class is given a value R takes and then its
 * own back. Nothing in R's API then sets the bit of an object without a
 * class.
 */
void rws_attach_without_internals(SEXP x, SEXP attributes, bool object)
{
  static SEXP data_part = NULL;
  if (data_part == NULL)
    data_part = Rf_install(".Data");

  if (rws_r.set_attrib != NULL) {
    if (object && !Rf_isObject(x)) {
      RWS_TRUSTED("a class asks its value, which is R's own");
      Rf_setAttrib(x, R_ClassSymbol, R_BlankScalarString);
    }
    rws_r.set_attrib(x, attributes);
  } else {
    for (SEXP cell = attributes; cell != R_NilValue; cell = CDR(cell)) {
      if (TAG(cell) == data_part) {
        RWS_TRUSTED("a writer attaches stand-ins, which are external pointers");
        Rf_setAttrib(x, TAG(cell), CAR(cell));
      } else {
        RWS_TRUSTED("it runs R code only for .Data");
        R_do_slot_assign(x, TAG(cell), CAR(cell));
      }
    }

    if (!has_attributes(x, attributes))
      rws_lacks_internal("SET_ATTRIB", RWS_USE_ATTRIBUTES);

    /* The attributes hold the values in cells of their own. Held by these
       as well, a value would look shared to a writer. */
    for (SEXP cell = attributes; cell != R_NilValue; cell = CDR(cell))
      SETCAR(cell, R_NilValue);
  }

  if (object == (Rf_isObject(x) != 0))
    return;

  if (rws_r.set_object != NULL) {
    rws_r.set_object(x, object);
    return;
  }

  SEXP klass = rws_map_attributes(x, class_value, NULL);
  if (!object || klass == NULL || klass == R_NilValue)
    rws_lacks_internal("SET_OBJECT", RWS_USE_OBJECT_BIT);

  PROTECT(klass);
  RWS_TRUSTED("a class asks its value, which is R's own");
  Rf_setAttrib(x, R_ClassSymbol, R_BlankScalarString);
  RWS_TRUSTED("it runs R code only for .Data");
  R_do_slot_assign(x, R_ClassSymbol, klass);
  if (rws_map_attributes(x, class_value, NULL) != klass || !Rf_isObject(x))
    rws_lacks_internal("SET_OBJECT", RWS_USE_OBJECT_BIT);
  UNPROTECT(1);
}

/* ---- choosing ---- */

static int running_version(void)
{
  SEXP call = PROTECT(Rf_lang1(Rf_install("getRversion")));
  SEXP version = PROTECT(Rf_eval(call, R_BaseEnv));

  /* a list of one vector of integers, under its class */
  SEXP numbers = TYPEOF(version) == VECSXP && XLENGTH(version) == 1 ? VECTOR_ELT(version, 0) : R_NilValue;
  if (TYPEOF(numbers) != INTSXP || XLENGTH(numbers) < 3)
    rws_init_error("rws: cannot tell which version of R is running");

  const int* n = INTEGER(numbers);
  int result = RWS_R_VERSION(n[0], n[1], n[2]);
  UNPROTECT(2);

  return result;
}

/*
 * R's internals that rws can do without until an object needs one, each
 * NULL in 'rws_r' under an R that does not have it. Some have a stand-in
 * as well: R_tryWrap (see rws_wrap()), utf8locale (R is then asked for
 * the name of the encoding; see rws_native_encoding()) and the flags of
 * an interrupt (see rws_hold_interrupts()). R_withCallingErrorHandler is
 * no internal, but R has it only from 4.0 on, and writes do without it.
 * What needs each one is in vignettes/implementation.Rmd.
 */
static const struct {
  const char* name;
  size_t offset;
} optional_internals[] = {
  { "SET_ATTRIB", offsetof(rws_runtime, set_attrib) },
  { "SET_OBJECT", offsetof(rws_runtime, set_object) },
  { "LEVELS", offsetof(rws_runtime, levels) },
  { "SETLEVELS", offsetof(rws_runtime, setlevels) },
  { "HASHTAB", offsetof(rws_runtime, hashtab) },
  { "FRAME", offsetof(rws_runtime, frame) },
  { "Rf_NewEnvironment", offsetof(rws_runtime, new_environment) },
  { "PRCODE", offsetof(rws_runtime, prcode) },
  { "PRENV", offsetof(rws_runtime, prenv) },
  { "PRVALUE", offsetof(rws_runtime, prvalue) },
  { "SET_PRCODE", offsetof(rws_runtime, set_prcode) },
  { "SET_PRENV", offsetof(rws_runtime, set_prenv) },
  { "SET_PRVALUE", offsetof(rws_runtime, set_prvalue) },
  { "Rf_allocSExp", offsetof(rws_runtime, alloc_sexp) },
  { "R_findVarLocInFrame", offsetof(rws_runtime, find_var_loc_in_frame) },
  { "R_tryWrap", offsetof(rws_runtime, try_wrap) },
  { "utf8locale", offsetof(rws_runtime, utf8_locale) },
  { "R_interrupts_pending", offsetof(rws_runtime, interrupts_pending) },
  { "R_interrupts_suspended", offsetof(rws_runtime, interrupts_suspended) },
#ifdef _WIN32
  { "UserBreak", offsetof(rws_runtime, user_break) },
#endif
  { "R_withCallingErrorHandler", offsetof(rws_runtime, with_error_handler) },
};

#define RWS_OPTIONAL_INTERNALS (sizeof(optional_internals) / sizeof(optional_internals[0]))

/* Which of them the running R is to have after all; see require_internal(). */
static bool required_internals[RWS_OPTIONAL_INTERNALS];

static void* optional_slot(size_t i)
{
  return (char*) &rws_r + optional_internals[i].offset;
}

static size_t optional_index(const char* name)
{
  size_t i = 0;
  while (i < RWS_OPTIONAL_INTERNALS && strcmp(optional_internals[i].name, name) != 0)
    i++;

  return i;
}

/* Have initializing fail without this internal, which rws can do without
   under other versions of R but not under this one: one that every object
   can need, or that a stand-in chosen for this R is made of. R versions
   that need a stand-in are released ones, which all have their internals. */
static void require_internal(lookup* l, const char* name)
{
  size_t i = optional_index(name);
  RWS_TRUSTED_BOUND(
    i < RWS_OPTIONAL_INTERNALS,
    "each caller gives the name of an internal as a literal that 'optional_internals' has"
  );
  if (required_internals[i])
    return;
  required_internals[i] = true;

  void* address;
  memcpy(&address, optional_slot(i), sizeof(address));
  if (address == NULL)
    note_missing(l, name);
}

static void choose_internals(lookup* l, int version)
{
  memset(required_internals, 0, sizeof(required_internals));
  for (size_t i = 0; i < RWS_OPTIONAL_INTERNALS; i++)
    find(l, optional_slot(i), optional_internals[i].name);

  /* R's serialization writes the growable bit of every vector before 4.6 */
  if (version < RWS_R_VERSION(4, 6, 0))
    require_internal(l, "LEVELS");
}

const char* rws_optional_internal(size_t i)
{
  return i < RWS_OPTIONAL_INTERNALS ? optional_internals[i].name : NULL;
}

/* What rws_hide_internal() took away, for rws_restore_internal(). */
static void* hidden_internals[RWS_OPTIONAL_INTERNALS];

/* The index of 'name' among the internals that rws can do without under
   the running R, or RWS_OPTIONAL_INTERNALS. */
static size_t hideable_index(const char* name)
{
  size_t i = optional_index(name);
  if (i == RWS_OPTIONAL_INTERNALS || required_internals[i])
    return RWS_OPTIONAL_INTERNALS;

  return i;
}

bool rws_hide_internal(const char* name)
{
  size_t i = hideable_index(name);
  if (i == RWS_OPTIONAL_INTERNALS)
    return false;

  void* slot = optional_slot(i);
  void* address;
  memcpy(&address, slot, sizeof(address));
  if (address != NULL)
    hidden_internals[i] = address;

  address = NULL;
  memcpy(slot, &address, sizeof(address));
  return true;
}

void rws_restore_internal(const char* name)
{
  size_t i = hideable_index(name);
  if (i != RWS_OPTIONAL_INTERNALS && hidden_internals[i] != NULL)
    memcpy(optional_slot(i), &hidden_internals[i], sizeof(hidden_internals[i]));
}

/* ---- interrupts ---- */

static bool has_interrupt_flags(void)
{
#ifdef _WIN32
  if (rws_r.user_break == NULL)
    return false;
#endif

  return rws_r.interrupts_pending != NULL && rws_r.interrupts_suspended != NULL;
}

/* The innermost hold, which is on the stack of the write that has it. */
static rws_interrupt_hold* innermost;

void rws_hold_interrupts(rws_interrupt_hold* hold)
{
  if (hold->active || !has_interrupt_flags())
    return;

  hold->active = true;
  hold->suspended = *rws_r.interrupts_suspended;
  hold->outer = innermost;
  innermost = hold;
  *rws_r.interrupts_suspended = 1;
}

void rws_release_interrupts(rws_interrupt_hold* hold)
{
  if (!hold->active)
    return;

  *rws_r.interrupts_suspended = hold->suspended;
  innermost = hold->outer;
  hold->active = false;
}

void rws_allow_interrupts(void)
{
  if (innermost != NULL)
    *rws_r.interrupts_suspended = innermost->suspended;
}

bool rws_interrupt_held(const rws_interrupt_hold* hold)
{
  if (!hold->active || hold->suspended != 0)
    return false;

#ifdef _WIN32
  /* where R for Windows notes Ctrl-C, and where front ends do */
  if (*rws_r.user_break != 0)
    return true;
#endif

  return *rws_r.interrupts_pending != 0;
}

void rws_take_interrupt(void)
{
#ifdef _WIN32
  /* as R_ProcessEvents() does on Windows before Rf_onintr() */
  *rws_r.user_break = 0;
#endif
  Rf_onintr();
}

static void choose_references(lookup* l)
{
  if (find(l, &rws_r.maybe_shared, "MAYBE_SHARED"))
    return;

  if (rws_r.counts_references) {
    need(l, &parts.refcnt, "REFCNT");
    rws_r.maybe_shared = maybe_shared_by_refcnt;
  } else {
    need(l, &parts.named, "NAMED");
    rws_r.maybe_shared = maybe_shared_by_named;
  }
}

static void choose_environments(lookup* l, int version)
{
  if (!find(l, &rws_r.registered_namespace, "R_getRegisteredNamespace")) {
    need_value(l, &parts.namespace_registry, sizeof(SEXP), "R_NamespaceRegistry");
    rws_r.registered_namespace = registered_namespace_by_name;
  }

  if (!find(l, &rws_r.new_env, "R_NewEnv")) {
    if (version < RWS_R_VERSION(4, 1, 0) &&
        find(l, &parts.new_hashed_env_old, "R_NewHashedEnv")) {
      require_internal(l, "Rf_NewEnvironment");
      rws_r.new_env = new_env_by_old_api;
    } else
      rws_r.new_env = new_env_by_call;
  }

  if (!find(l, &rws_r.parent_env, "R_ParentEnv"))
    need(l, &rws_r.parent_env, "ENCLOS");
}

static void choose_closures(lookup* l)
{
  if (!find(l, &rws_r.closure_formals, "R_ClosureFormals"))
    need(l, &rws_r.closure_formals, "FORMALS");

  if (!find(l, &rws_r.closure_body, "R_ClosureBody"))
    need(l, &rws_r.closure_body, "BODY");

  if (!find(l, &rws_r.closure_env, "R_ClosureEnv"))
    need(l, &rws_r.closure_env, "CLOENV");

  if (!find(l, &rws_r.mk_closure, "R_mkClosure")) {
    need(l, &parts.set_formals, "SET_FORMALS");
    need(l, &parts.set_body, "SET_BODY");
    need(l, &parts.set_cloenv, "SET_CLOENV");
    require_internal(l, "Rf_allocSExp");
    rws_r.mk_closure = mk_closure_of_parts;
  }
}

static void choose_attributes(lookup* l)
{
  /* the stand-ins all read the list of attributes */
  bool any = find(l, &rws_r.any_attrib, "ANY_ATTRIB");
  bool map = find(l, &rws_r.map_attrib, "R_mapAttrib");
  bool name = find(l, &rws_r.altrep_class_name, "R_altrep_class_name");
  bool package = find(l, &rws_r.altrep_class_package, "R_altrep_class_package");
  if (!any || !map || !name || !package)
    need(l, &parts.attrib, "ATTRIB");

  if (!any)
    rws_r.any_attrib = any_attrib_of_list;
  if (!map)
    rws_r.map_attrib = map_attrib_of_list;
  if (!name)
    rws_r.altrep_class_name = altrep_class_name_of_list;
  if (!package)
    rws_r.altrep_class_package = altrep_class_package_of_list;

  if (!find(l, &rws_r.clear_attrib, "CLEAR_ATTRIB")) {
    need(l, &parts.unset_s4_object, "UNSET_S4_OBJECT");
    require_internal(l, "SET_ATTRIB");
    require_internal(l, "SET_OBJECT");
    rws_r.clear_attrib = clear_attrib_of_list;
  }
}

static void choose_bindings(lookup* l)
{
  /* every binding read or written is looked for with it */
  if (!find(l, &rws_r.exists_var_in_frame, "R_existsVarInFrame")) {
    require_internal(l, "R_findVarLocInFrame");
    rws_r.exists_var_in_frame = exists_var_by_cell;
  }

  if (!find(l, &rws_r.remove_var_from_frame, "R_removeVarFromFrame"))
    rws_r.remove_var_from_frame = remove_var_by_call;

  if (!find(l, &rws_r.active_binding_function, "R_ActiveBindingFunction")) {
    need(l, &parts.symvalue, "SYMVALUE");
    require_internal(l, "R_findVarLocInFrame");
    rws_r.active_binding_function = active_binding_function_of_cell;
  }

  bool delayed = find(l, &rws_r.make_delayed_binding, "R_MakeDelayedBinding");
  bool forced = find(l, &rws_r.make_forced_binding, "R_MakeForcedBinding");
  if (!delayed || !forced) {
    require_internal(l, "Rf_allocSExp");
    require_internal(l, "SET_PRCODE");
    require_internal(l, "SET_PRENV");
    require_internal(l, "SET_PRVALUE");
  }
  if (!delayed)
    rws_r.make_delayed_binding = make_delayed_binding_of_promise;
  if (!forced)
    rws_r.make_forced_binding = make_forced_binding_of_promise;

  if (find(l, &parts.get_binding_type, "R_GetBindingType")) {
    need(l, &parts.get_var, "R_getVar");
    need(l, &parts.get_var_ex, "R_getVarEx");
    need(l, &parts.delayed_binding_expression, "R_DelayedBindingExpression");
    need(l, &parts.delayed_binding_environment, "R_DelayedBindingEnvironment");
    need(l, &parts.forced_binding_expression, "R_ForcedBindingExpression");
    rws_r.describe_binding = describe_binding_by_type;
    rws_r.force_binding = force_binding_by_api;
  } else {
    need(l, &parts.find_var_in_frame3, "Rf_findVarInFrame3");
    rws_r.describe_binding = describe_binding_by_value;
    rws_r.force_binding = force_binding_by_value;
  }
}

/*
 * Find everything in the running R, and return its version. Whatever was
 * needed and not found is named in 'l', and the version is then zero if
 * so little was found that R could not be asked for it.
 */
static int choose(lookup* l)
{
#define RWS_NEED_FUNCTION(type, name, parameters) need(l, &rws_r.r_##name, #name);
#define RWS_NEED_VARIABLE(type, name) need_value(l, &rws_r.r_##name, sizeof(rws_r.r_##name), #name);
  RWS_R_FUNCTIONS(RWS_NEED_FUNCTION)
  RWS_R_VARIABLES(RWS_NEED_VARIABLE)
#undef RWS_NEED_FUNCTION
#undef RWS_NEED_VARIABLE

  if (l->missing[0] != '\0')
    return 0;

  if (R_NilValue == NULL)
    no_running_r();

  int version = running_version();
  rws_r.counts_references = version >= RWS_R_VERSION(4, 0, 0);

  choose_internals(l, version);
  choose_references(l);
  choose_environments(l, version);
  choose_closures(l);
  choose_attributes(l);
  choose_bindings(l);

  return version;
}

/*
 * Something that a file cannot be made for in advance: when the library
 * was initialized, and where the system put this call's stack, the
 * library and R's objects, which most systems move from run to run.
 */
static uint64_t choose_hash_seed(void)
{
  uint64_t sources[5];
  sources[0] = (uint64_t) time(NULL);
  sources[1] = (uint64_t) clock();
  sources[2] = (uint64_t) (uintptr_t) &sources;
  sources[3] = (uint64_t) (uintptr_t) &rws_hash_seed;
  sources[4] = (uint64_t) (uintptr_t) R_NilValue;
  return rws_hash_bytes(sources, sizeof(sources));
}

/* Signal what choose() did not find, or else take the library to be initialized. */
static void finish(const lookup* l, int version)
{
  if (l->missing[0] != '\0' && version == 0)
    fail("rws: R does not have what rws needs of it: %s", l->missing);

  if (l->missing[0] != '\0') {
    rws_init_error(
      "rws: R %d.%d.%d does not have what rws needs of it: %s",
      version >> 16,
      (version >> 8) & 0xff,
      version & 0xff,
      l->missing
    );
  }

  rws_check_decimal_decoder();
  rws_hash_seed = choose_hash_seed();
  rws_r.version = version;
}

void rws_init_with(rws_lookup_fn fn, void* data)
{
  if (rws_r.version != 0)
    return;

  lookup l;
  l.fn = fn;
  l.data = data;
  l.missing[0] = '\0';

  int version = choose(&l);
  finish(&l, version);
}

void rws_init_from(const void* address)
{
  if (rws_r.version != 0)
    return;

  lookup l;
  l.fn = library_symbol;
  l.data = r_library(address);
  l.missing[0] = '\0';

  int version = choose(&l);
  release_library(l.data);
  finish(&l, version);
}
