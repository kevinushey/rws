#ifndef RWS_COMPAT_H
#define RWS_COMPAT_H

/*
 * One interface over the parts of R's C API that changed between R 3.6 and
 * R 4.6. Entry points that are stable across that whole range are called
 * directly elsewhere; only the ones below need a version switch. Newer
 * versions of R use the documented replacements, because the accessors older
 * versions rely on (ATTRIB, ENCLOS, FORMALS, PRVALUE, ...) are no longer
 * declared there.
 */

#include <stdbool.h>

#include <Rinternals.h>
#include <Rversion.h>

/* reference counts, R_ActiveBindingFunction, R_removeVarFromFrame */
#define RWS_HAVE_R_4_0 (R_VERSION >= R_Version(4, 0, 0))

/* R_NewEnv */
#define RWS_HAVE_R_4_1 (R_VERSION >= R_Version(4, 1, 0))

/* R_existsVarInFrame */
#define RWS_HAVE_R_4_2 (R_VERSION >= R_Version(4, 2, 0))

/* R_ParentEnv, R_ClosureFormals and friends, R_mkClosure, ANY_ATTRIB, CLEAR_ATTRIB */
#define RWS_HAVE_R_4_5 (R_VERSION >= R_Version(4, 5, 0))

/* R_GetBindingType and friends, R_mapAttrib, R_altrep_class_name, R_tryWrap */
#define RWS_HAVE_R_4_6 (R_VERSION >= R_Version(4, 6, 0))

#ifndef OBJSXP
# define OBJSXP S4SXP
#endif

typedef enum rws_binding_type {
  RWS_BINDING_VALUE = 0,
  RWS_BINDING_MISSING = 1,
  RWS_BINDING_DELAYED = 2,
  RWS_BINDING_FORCED = 3,
  RWS_BINDING_ACTIVE = 4,
  RWS_BINDING_UNBOUND = 5
} rws_binding_type;

typedef struct rws_binding {
  rws_binding_type type;
  SEXP value; /* value, forced value, or active binding function */
  SEXP expr;  /* promise expression, for delayed and forced bindings */
  SEXP env;   /* promise environment, for delayed bindings */
} rws_binding;

typedef SEXP (*rws_attribute_fn)(SEXP name, SEXP value, void* data);

/*
 * Whether 'x' may be reachable along more than one path. Before R 4.0 there
 * are no reference counts to tell: NAMED follows bindings to variables only,
 * so a body that two closures share can look like it has a single owner.
 */
static inline bool rws_maybe_shared(SEXP x)
{
#if RWS_HAVE_R_4_0
  return MAYBE_SHARED(x) != 0;
#else
  (void) x;
  return true;
#endif
}

/*
 * Record that 'x' has gained a reference. R 4.0 and later count references
 * themselves. Before that, whoever shares an object has to say so, or R
 * modifies it in place under its other owners.
 */
static inline void rws_mark_shared(SEXP x)
{
#if RWS_HAVE_R_4_0
  (void) x;
#else
  MARK_NOT_MUTABLE(x);
#endif
}

/* A new hashed environment with room for 'size' bindings. */
static inline SEXP rws_new_env(SEXP parent, int size)
{
#if RWS_HAVE_R_4_1
  return R_NewEnv(parent, TRUE, size);
#else
  SEXP call = PROTECT(
    Rf_lang4(
      Rf_install("new.env"),
      Rf_ScalarLogical(TRUE),
      parent,
      Rf_ScalarInteger(size)
    )
  );

  SEXP env = Rf_eval(call, R_BaseEnv);
  UNPROTECT(1);

  return env;
#endif
}

static inline SEXP rws_env_parent(SEXP env)
{
#if RWS_HAVE_R_4_5
  return R_ParentEnv(env);
#else
  return ENCLOS(env);
#endif
}

static inline SEXP rws_closure_formals(SEXP closure)
{
#if RWS_HAVE_R_4_5
  return R_ClosureFormals(closure);
#else
  return FORMALS(closure);
#endif
}

/* The stored body, which is a bytecode object for a compiled closure. */
static inline SEXP rws_closure_body(SEXP closure)
{
#if RWS_HAVE_R_4_5
  return R_ClosureBody(closure);
#else
  return BODY(closure);
#endif
}

static inline SEXP rws_closure_env(SEXP closure)
{
#if RWS_HAVE_R_4_5
  return R_ClosureEnv(closure);
#else
  return CLOENV(closure);
#endif
}

static inline SEXP rws_new_closure(SEXP formals, SEXP body, SEXP env)
{
#if RWS_HAVE_R_4_5
  return R_mkClosure(formals, body, env);
#else
  SEXP closure = PROTECT(Rf_allocSExp(CLOSXP));
  SET_FORMALS(closure, formals);
  SET_BODY(closure, body);
  SET_CLOENV(closure, env);
  UNPROTECT(1);
  return closure;
#endif
}

/*
 * Whether 'x' has stored attributes. R_getAttribCount() is not a substitute:
 * it counts the tags of a pairlist as a 'names' attribute, and walks the
 * whole list to look for them.
 */
static inline bool rws_has_attributes(SEXP x)
{
#if RWS_HAVE_R_4_5
  return ANY_ATTRIB(x) != 0;
#else
  return ATTRIB(x) != R_NilValue;
#endif
}

/*
 * Call 'fn' with each attribute of 'x' as stored, without the conversions
 * Rf_getAttrib() applies (such as expanding compact row names).
 */
static inline void rws_map_attributes(SEXP x, rws_attribute_fn fn, void* data)
{
#if RWS_HAVE_R_4_6
  R_mapAttrib(x, fn, data);
#else
  for (SEXP a = ATTRIB(x); a != R_NilValue; a = CDR(a))
    fn(TAG(a), CAR(a), data);
#endif
}

static inline void rws_clear_attributes(SEXP x)
{
#if RWS_HAVE_R_4_5
  CLEAR_ATTRIB(x);
#else
  SET_ATTRIB(x, R_NilValue);
  SET_OBJECT(x, 0);
  UNSET_S4_OBJECT(x);
#endif
}

static inline SEXP rws_altrep_class_name(SEXP x)
{
#if RWS_HAVE_R_4_6
  return R_altrep_class_name(x);
#else
  return CAR(ATTRIB(ALTREP_CLASS(x)));
#endif
}

static inline SEXP rws_altrep_class_package(SEXP x)
{
#if RWS_HAVE_R_4_6
  return R_altrep_class_package(x);
#else
  return CADR(ATTRIB(ALTREP_CLASS(x)));
#endif
}

/*
 * Return a new vector with the contents of 'x' and no attributes, sharing
 * the data of 'x' (through an ALTREP wrapper) when R is willing to do so
 * and copying it otherwise.
 */
static inline SEXP rws_wrap(SEXP x)
{
#if RWS_HAVE_R_4_6
  SEXP wrapper = R_tryWrap(x);
  if (wrapper == x)
    wrapper = Rf_shallow_duplicate(x);
#else
  SEXP wrapper = R_shallow_duplicate_attr(x);
#endif

  PROTECT(wrapper);
  rws_clear_attributes(wrapper);
  UNPROTECT(1);

  return wrapper;
}

#if !RWS_HAVE_R_4_2
/* What R_existsVarInFrame() and R_ActiveBindingFunction() are built on. R
   exports it from these versions without declaring it for packages. The
   cell is NULL when there is no binding. */
typedef struct rws_varloc {
  SEXP cell;
} rws_varloc;

rws_varloc R_findVarLocInFrame(SEXP env, SEXP sym);
#endif

/* Whether 'sym' is bound in the frame of 'env'. */
static inline bool rws_has_binding(SEXP sym, SEXP env)
{
#if RWS_HAVE_R_4_2
  return R_existsVarInFrame(env, sym) != 0;
#else
  /* not Rf_findVarInFrame3(), which calls the function of an active binding
     even when asked only whether there is one */
  return R_findVarLocInFrame(env, sym).cell != NULL;
#endif
}

static inline void rws_remove_binding(SEXP sym, SEXP env)
{
#if RWS_HAVE_R_4_0
  R_removeVarFromFrame(sym, env);
#else
  SEXP name = PROTECT(Rf_ScalarString(PRINTNAME(sym)));
  SEXP call = PROTECT(Rf_lang3(Rf_install("rm"), name, env));
  SET_TAG(CDR(call), Rf_install("list"));
  SET_TAG(CDDR(call), Rf_install("envir"));

  Rf_eval(call, R_BaseEnv);
  UNPROTECT(2);
#endif
}

/* The function of an active binding, which the caller knows 'sym' to have. */
static inline SEXP rws_active_binding_function(SEXP sym, SEXP env)
{
#if RWS_HAVE_R_4_0
  return R_ActiveBindingFunction(sym, env);
#else
  /* Nothing in R 3.6 hands the function over without calling it, so it is
     taken from where R keeps it, as R_ActiveBindingFunction() does: the
     symbol for a binding in base, and the binding cell otherwise. */
  if (env == R_BaseEnv || env == R_BaseNamespace)
    return SYMVALUE(sym);

  return CAR(R_findVarLocInFrame(env, sym).cell);
#endif
}

/*
 * Describe the binding of 'sym' in the frame of 'env' without forcing a
 * promise or calling an active binding function.
 */
static inline void rws_get_binding(SEXP sym, SEXP env, rws_binding* binding)
{
  binding->value = R_NilValue;
  binding->expr = R_NilValue;
  binding->env = R_NilValue;

#if RWS_HAVE_R_4_6
  switch (R_GetBindingType(sym, env)) {
  case R_BindingTypeValue:
    binding->type = RWS_BINDING_VALUE;
    binding->value = R_getVar(sym, env, FALSE);
    break;
  case R_BindingTypeMissing:
    binding->type = RWS_BINDING_MISSING;
    break;
  case R_BindingTypeDelayed:
    binding->type = RWS_BINDING_DELAYED;
    binding->expr = R_DelayedBindingExpression(sym, env);
    binding->env = R_DelayedBindingEnvironment(sym, env);
    break;
  case R_BindingTypeForced:
    binding->type = RWS_BINDING_FORCED;
    binding->expr = R_ForcedBindingExpression(sym, env);
    binding->value = R_getVar(sym, env, FALSE);
    break;
  case R_BindingTypeActive:
    binding->type = RWS_BINDING_ACTIVE;
    binding->value = R_ActiveBindingFunction(sym, env);
    break;
  default:
    binding->type = RWS_BINDING_UNBOUND;
    break;
  }
#else
  if (R_BindingIsActive(sym, env)) {
    binding->type = RWS_BINDING_ACTIVE;
    binding->value = rws_active_binding_function(sym, env);
    return;
  }

  SEXP value = Rf_findVarInFrame3(env, sym, TRUE);
  if (value == R_UnboundValue) {
    binding->type = RWS_BINDING_UNBOUND;
  } else if (value == R_MissingArg) {
    binding->type = RWS_BINDING_MISSING;
  } else if (TYPEOF(value) == PROMSXP) {
    /* a promise whose code is another promise stands for that promise */
    while (PRVALUE(value) == R_UnboundValue && TYPEOF(PRCODE(value)) == PROMSXP)
      value = PRCODE(value);

    binding->expr = R_PromiseExpr(value);
    if (PRVALUE(value) == R_UnboundValue) {
      binding->type = RWS_BINDING_DELAYED;
      binding->env = PRENV(value);
    } else {
      binding->type = RWS_BINDING_FORCED;
      binding->value = PRVALUE(value);
    }
  } else {
    binding->type = RWS_BINDING_VALUE;
    binding->value = value;
  }
#endif
}

static inline void rws_make_delayed_binding(SEXP sym, SEXP expr, SEXP eval_env, SEXP env)
{
#if RWS_HAVE_R_4_6
  R_MakeDelayedBinding(sym, expr, eval_env, env);
#else
  SEXP promise = PROTECT(Rf_allocSExp(PROMSXP));
  SET_PRCODE(promise, expr);
  SET_PRENV(promise, eval_env);
  SET_PRVALUE(promise, R_UnboundValue);
  Rf_defineVar(sym, promise, env);
  UNPROTECT(1);
#endif
}

static inline void rws_make_forced_binding(SEXP sym, SEXP expr, SEXP value, SEXP env)
{
#if RWS_HAVE_R_4_6
  R_MakeForcedBinding(sym, expr, value, env);
#else
  SEXP promise = PROTECT(Rf_allocSExp(PROMSXP));
  SET_PRCODE(promise, expr);
  SET_PRENV(promise, R_NilValue);
  SET_PRVALUE(promise, value);
  Rf_defineVar(sym, promise, env);
  UNPROTECT(1);
#endif
}

#endif /* RWS_COMPAT_H */
