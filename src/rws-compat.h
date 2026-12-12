#ifndef RWS_COMPAT_H
#define RWS_COMPAT_H

/*
 * One interface over the parts of R that changed between R 3.6 and R 4.6,
 * and over the parts that are not in its API at all.
 *
 * Entry points that are stable across that whole range are called directly
 * elsewhere; only the ones below need a version switch. Newer versions of R
 * use the documented replacements where there are any, because the
 * accessors older versions rely on (ATTRIB, ENCLOS, FORMALS, ...) are no
 * longer declared there.
 *
 * What R's own serialization keeps and its API cannot reach is reached
 * through R's internals: see "R internals" below. Those are all in this
 * file, so that a version of R that takes one away breaks the build here
 * and nowhere else.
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
  SEXP code;  /* promise code, for delayed and forced bindings: an expression or bytecode */
  SEXP env;   /* promise environment: for delayed bindings, and for forced ones whose promise still has one */
  int missing; /* see rws_binding_missing() */
} rws_binding;

typedef SEXP (*rws_attribute_fn)(SEXP name, SEXP value, void* data);

/* ---- R internals ---- */

/*
 * None of these is in R's API. All are exported by R 3.6 to 4.6, and the
 * headers of some of those versions declare some of them; the declarations
 * here are the same as R's own.
 */
int (LEVELS)(SEXP x);
int (SETLEVELS)(SEXP x, int v);
SEXP (HASHTAB)(SEXP x);
SEXP (PRCODE)(SEXP x);
SEXP (PRENV)(SEXP x);
SEXP (PRVALUE)(SEXP x);
void (SET_PRCODE)(SEXP x, SEXP v);
void (SET_PRENV)(SEXP x, SEXP v);
void (SET_PRVALUE)(SEXP x, SEXP v);
SEXP R_tryWrap(SEXP x);
SEXP Rf_allocSExp(SEXPTYPE type);

/* R's R_varloc_t, which no header that packages see has ever declared. */
typedef struct rws_varloc {
  SEXP cell;
} rws_varloc;

rws_varloc R_findVarLocInFrame(SEXP env, SEXP sym);

/* The flags that LEVELS() returns, as R's Defn.h has them. */
#define RWS_LEVELS_MISSING 0x0f           /* of a frame cell */
#define RWS_LEVELS_NOJIT (1 << 5)         /* of a closure */
#define RWS_LEVELS_MAYBEJIT (1 << 6)

/* The cell of the frame of 'env' that holds the binding of 'sym', or NULL. */
static inline SEXP rws_binding_cell(SEXP sym, SEXP env)
{
  SEXP cell = R_findVarLocInFrame(env, sym).cell;

  /* in the base environment, a symbol is its own cell */
  if (cell == NULL || TYPEOF(cell) != LISTSXP)
    return NULL;

  return cell;
}

/*
 * What R noted about an argument when the function whose frame 'env' is
 * was called: 0 if the argument was given, 1 if it was not, and 2 if it
 * was not and its default stands in for it. missing() goes by this, and
 * for an argument with a default it is all that missing() has to go by.
 */
static inline int rws_binding_missing(SEXP sym, SEXP env)
{
  SEXP cell = rws_binding_cell(sym, env);
  return cell != NULL ? LEVELS(cell) & RWS_LEVELS_MISSING : 0;
}

/* Assigning to a variable clears the note, so this comes after the binding is made. */
static inline void rws_set_binding_missing(SEXP sym, SEXP env, int missing)
{
  SEXP cell = rws_binding_cell(sym, env);
  if (cell != NULL)
    SETLEVELS(cell, (LEVELS(cell) & ~RWS_LEVELS_MISSING) | (missing & RWS_LEVELS_MISSING));
}

/* The flags that say whether R's JIT compiler may still compile a closure. */
static inline int rws_closure_jit(SEXP closure)
{
  return LEVELS(closure) & (RWS_LEVELS_NOJIT | RWS_LEVELS_MAYBEJIT);
}

static inline void rws_set_closure_jit(SEXP closure, int jit)
{
  int mask = RWS_LEVELS_NOJIT | RWS_LEVELS_MAYBEJIT;
  SETLEVELS(closure, (LEVELS(closure) & ~mask) | (jit & mask));
}

/* The size of the hash table of 'env', or 0 if its frame is a plain list. */
static inline int rws_env_hash_size(SEXP env)
{
  SEXP table = HASHTAB(env);
  return table == R_NilValue ? 0 : LENGTH(table);
}

/* The number of chains of the hash table of 'env' that have a binding. */
static inline R_xlen_t rws_env_hash_chains(SEXP env)
{
  SEXP table = HASHTAB(env);
  if (table == R_NilValue)
    return 0;

  R_xlen_t n = XLENGTH(table);
  R_xlen_t count = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    if (VECTOR_ELT(table, i) != R_NilValue)
      count++;
  }

  return count;
}

/*
 * R keeps a count with a hash table, and makes the table larger when a
 * binding is added and the count is then more than RWS_HASH_LOAD times
 * the table's size. Whenever R sets the count afresh it is the number of
 * chains in use, but it goes up with every binding added, so adding to a
 * new table what was in an old one of the same size can make the new one
 * grow. The count is kept with the table, out of reach, and R.dll does
 * not export what would give an environment another table. So bindings
 * that the count has no room for are added to an environment that is
 * thrown away, whose table has the same size, and so the same chain for
 * each name: rws_env_hash_move() then moves its chains over.
 */
#define RWS_HASH_LOAD 0.85

/* How many bindings a new table of this size takes before R makes it larger. */
static inline uint64_t rws_env_hash_room(uint64_t size)
{
  return (uint64_t) ((double) size * RWS_HASH_LOAD);
}

/* Put what 'from' holds ahead of what 'to' holds, as if it had been added to 'to' later. */
static inline void rws_env_hash_move(SEXP from, SEXP to)
{
  SEXP source = HASHTAB(from);
  SEXP target = HASHTAB(to);
  if (TYPEOF(source) != VECSXP || TYPEOF(target) != VECSXP || XLENGTH(source) != XLENGTH(target))
    Rf_error("rws: the hash table of an environment is not as R is known to make it");

  R_xlen_t n = XLENGTH(source);
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP chain = VECTOR_ELT(source, i);
    if (chain == R_NilValue)
      continue;

    SEXP last = chain;
    while (CDR(last) != R_NilValue)
      last = CDR(last);

    SETCDR(last, VECTOR_ELT(target, i));
    SET_VECTOR_ELT(target, i, chain);
    SET_VECTOR_ELT(source, i, R_NilValue);
  }
}

/* ---- R's API, by version ---- */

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

/* A new environment, whose hash table if it has one is of 'size' chains. */
static inline SEXP rws_new_env(SEXP parent, bool hash, int size)
{
#if RWS_HAVE_R_4_1
  return R_NewEnv(parent, hash ? TRUE : FALSE, size);
#else
  SEXP call = PROTECT(
    Rf_lang4(
      Rf_install("new.env"),
      Rf_ScalarLogical(hash ? TRUE : FALSE),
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

/* What compiled code refers to, the first of which is the expression
   that it was compiled from. */
static inline SEXP rws_bytecode_constants(SEXP code)
{
  return CDR(code);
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
  SEXP wrapper = R_tryWrap(x);
  if (wrapper == x)
    wrapper = Rf_shallow_duplicate(x);

  PROTECT(wrapper);
  rws_clear_attributes(wrapper);
  UNPROTECT(1);

  return wrapper;
}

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
 * What a wrapper knows about the vector it wraps: R's two integers, which
 * are whether the vector is sorted (and which way, and where its missing
 * values are) and whether it is known to have no missing values. NULL if
 * 'x' is not a wrapper that has them.
 */
static inline int* rws_wrapper_metadata(SEXP x)
{
  if (!ALTREP(x))
    return NULL;

  SEXP metadata = R_altrep_data2(x);
  if (TYPEOF(metadata) != INTSXP || XLENGTH(metadata) < 2)
    return NULL;

  return INTEGER(metadata);
}

/*
 * Describe a promise as it is, which is how R's serialization writes
 * it: a promise can have another one as its code, can have compiled code,
 * and can have been given a value without being forced, which leaves it
 * its environment. R's API sees through all three, and forces a promise
 * whose code is a forced one.
 */
static inline void rws_promise_binding(SEXP promise, rws_binding* binding)
{
  binding->code = PRCODE(promise);
  binding->env = PRENV(promise);
  if (PRVALUE(promise) == R_UnboundValue) {
    binding->type = RWS_BINDING_DELAYED;
  } else {
    binding->type = RWS_BINDING_FORCED;
    binding->value = PRVALUE(promise);
  }
}

/* A promise that has nothing in it yet, to be given what
   rws_promise_binding() describes. */
static inline SEXP rws_new_promise(void)
{
  SEXP promise = PROTECT(Rf_allocSExp(PROMSXP));
  SET_PRVALUE(promise, R_UnboundValue);
  UNPROTECT(1);

  return promise;
}

static inline void rws_set_promise(SEXP promise, const rws_binding* binding)
{
  SET_PRCODE(promise, binding->code);
  SET_PRENV(promise, binding->env);
  if (binding->type == RWS_BINDING_FORCED)
    SET_PRVALUE(promise, binding->value);
}

/* The first cell of a '...' list, ahead of the cells in 'rest'. */
static inline SEXP rws_dots_cons(SEXP rest)
{
  SEXP cell = PROTECT(Rf_allocSExp(DOTSXP));
  SETCDR(cell, rest);
  UNPROTECT(1);

  return cell;
}

#if RWS_HAVE_R_4_6
/*
 * Describe a promise bound in the base environment, where a binding is in
 * its symbol and there is no cell to find the promise in. That leaves R's
 * API, which sees through what rws_promise_binding() keeps; the promises
 * of a lazy-load database, which are the ones found there, have none of it.
 */
static inline void rws_base_promise_binding(SEXP sym, SEXP env, rws_binding* binding)
{
  if (R_GetBindingType(sym, env) == R_BindingTypeDelayed) {
    binding->type = RWS_BINDING_DELAYED;
    binding->code = R_DelayedBindingExpression(sym, env);
    binding->env = R_DelayedBindingEnvironment(sym, env);
  } else {
    binding->type = RWS_BINDING_FORCED;
    binding->code = R_ForcedBindingExpression(sym, env);
    binding->value = R_getVar(sym, env, FALSE);
  }
}
#endif

/*
 * Describe the binding of 'sym' in the frame of 'env' without forcing a
 * promise or calling an active binding function.
 */
static inline void rws_get_binding(SEXP sym, SEXP env, rws_binding* binding)
{
  binding->value = R_NilValue;
  binding->code = R_NilValue;
  binding->env = R_NilValue;
  binding->missing = 0;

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
  case R_BindingTypeForced: {
    SEXP cell = rws_binding_cell(sym, env);
    if (cell == NULL) {
      rws_base_promise_binding(sym, env, binding);
      break;
    }

    if (TYPEOF(CAR(cell)) != PROMSXP)
      Rf_error("rws: internal error: '%s' is not bound to a promise", CHAR(PRINTNAME(sym)));

    rws_promise_binding(CAR(cell), binding);
    break;
  }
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
    rws_promise_binding(value, binding);
  } else {
    binding->type = RWS_BINDING_VALUE;
    binding->value = value;
  }
#endif

  /* R clears the note when a variable is assigned to, so only what a
     call put there can still have it */
  switch (binding->type) {
  case RWS_BINDING_MISSING:
  case RWS_BINDING_DELAYED:
  case RWS_BINDING_FORCED:
    binding->missing = rws_binding_missing(sym, env);
    break;
  default:
    break;
  }
}

/* 'code' is an expression or bytecode, here and in rws_make_forced_binding(). */
static inline void rws_make_delayed_binding(SEXP sym, SEXP code, SEXP eval_env, SEXP env)
{
#if RWS_HAVE_R_4_6
  R_MakeDelayedBinding(sym, code, eval_env, env);
#else
  SEXP promise = PROTECT(Rf_allocSExp(PROMSXP));
  SET_PRCODE(promise, code);
  SET_PRENV(promise, eval_env);
  SET_PRVALUE(promise, R_UnboundValue);
  Rf_defineVar(sym, promise, env);
  UNPROTECT(1);
#endif
}

static inline void rws_make_forced_binding(SEXP sym, SEXP code, SEXP value, SEXP env)
{
#if RWS_HAVE_R_4_6
  R_MakeForcedBinding(sym, code, value, env);
#else
  SEXP promise = PROTECT(Rf_allocSExp(PROMSXP));
  SET_PRCODE(promise, code);
  SET_PRENV(promise, R_NilValue);
  SET_PRVALUE(promise, value);
  Rf_defineVar(sym, promise, env);
  UNPROTECT(1);
#endif
}

/* Give the promise of a forced binding back the environment it had along with its value. */
static inline void rws_set_promise_env(SEXP sym, SEXP env, SEXP eval_env)
{
  SEXP cell = rws_binding_cell(sym, env);
  if (cell == NULL || TYPEOF(CAR(cell)) != PROMSXP)
    Rf_error("rws: internal error: a forced binding has no promise");

  SET_PRENV(CAR(cell), eval_env);
}

#endif /* RWS_COMPAT_H */
