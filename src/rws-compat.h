#ifndef RWS_COMPAT_H
#define RWS_COMPAT_H

/*
 * One interface over the parts of R that changed between R 3.6 and R 4.6,
 * and over the parts that are not in its API at all.
 *
 * The library is built once and runs under any of those versions, so
 * nothing here may depend on the version of R that it was built for: it
 * is built without R's headers, and with declarations of its own for what
 * every one of those versions has. See rws-r.h.
 *
 * No entry point of R is linked against. All are looked up by name in the
 * running R when the library is initialized, and called through 'rws_r'.
 * Those of rws-r.h are in R's API and in every one of those versions, and
 * are called by R's names for them. For the others, initializing chooses
 * how each thing that differs between versions is done: with the
 * documented entry point where the running R has one, and otherwise with
 * the accessors that older versions rely on (ATTRIB, ENCLOS, FORMALS, ...)
 * and newer ones no longer export. How it chooses is in rws-compat.c.
 *
 * What R's own serialization keeps and its API cannot reach is reached
 * through R's internals: see "R internals" below. A version of R that
 * takes one of those away makes initializing fail, with an error that
 * names what is missing, rather than keeping the program that uses this
 * library from starting.
 *
 * R's headers define some of R's entry points as macros, and not the same
 * ones in every version (MAYBE_SHARED, for one). The glue of the R package
 * includes this file after R's headers, so an entry point that is not in
 * rws-r.h is never referred to by R's name for it, only by the name of
 * its place in 'rws_r'.
 */

#include <stdbool.h>
#include <stdint.h>

#include "rws-r.h"

/* As R_Version() of Rversion.h, which is left out so that the version of
   the headers is not mistaken for the version of R that is running. */
#define RWS_R_VERSION(major, minor, patch) (((major) << 16) + ((minor) << 8) + (patch))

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

/* R's R_varloc_t, which no header that packages see has ever declared. */
typedef struct rws_varloc {
  SEXP cell;
} rws_varloc;

/*
 * What initializing found out about the running R. Each function is either
 * R's entry point of that name or a stand-in for it from rws-compat.c,
 * and none is NULL once the library is initialized.
 */
typedef struct rws_runtime {
  /* RWS_R_VERSION() of the running R, and zero until the library is initialized */
  int version;

  /* what every version has: see rws-r.h */
  RWS_R_FUNCTIONS(RWS_R_FUNCTION_MEMBER)
  RWS_R_VARIABLES(RWS_R_VARIABLE_MEMBER)

  /* R 4.0 and later; see rws_maybe_shared() */
  bool counts_references;

  /* R internals: none is in R's API, and R 3.6 to 4.6 all export them */
  int (*levels)(SEXP x);
  int (*setlevels)(SEXP x, int v);
  void (*set_object)(SEXP x, int v);
  SEXP (*hashtab)(SEXP x);
  SEXP (*frame)(SEXP x);
  SEXP (*new_environment)(SEXP names, SEXP values, SEXP parent);
  SEXP (*prcode)(SEXP x);
  SEXP (*prenv)(SEXP x);
  SEXP (*prvalue)(SEXP x);
  void (*set_prcode)(SEXP x, SEXP v);
  void (*set_prenv)(SEXP x, SEXP v);
  void (*set_prvalue)(SEXP x, SEXP v);
  void (*set_attrib)(SEXP x, SEXP v);
  SEXP (*alloc_sexp)(SEXPTYPE type);
  rws_varloc (*find_var_loc_in_frame)(SEXP env, SEXP sym);

  /* R's 'utf8locale', and NULL under an R that does not export it; see
     rws_utf8_locale() */
  const unsigned char* utf8_locale;

  /* R's API, by version: after each is the version whose entry point it is */
  int (*maybe_shared)(SEXP x);                                    /* 4.5 */
  SEXP (*registered_namespace)(const char* name);                 /* 4.6 */
  SEXP (*new_env)(SEXP parent, int hash, int size);               /* 4.1 */
  SEXP (*parent_env)(SEXP env);                                   /* 4.5 */
  SEXP (*closure_formals)(SEXP closure);                          /* 4.5 */
  SEXP (*closure_body)(SEXP closure);                             /* 4.5 */
  SEXP (*closure_env)(SEXP closure);                              /* 4.5 */
  SEXP (*mk_closure)(SEXP formals, SEXP body, SEXP env);          /* 4.5 */
  int (*any_attrib)(SEXP x);                                      /* 4.5 */
  SEXP (*map_attrib)(SEXP x, rws_attribute_fn fn, void* data);    /* 4.6 */
  void (*clear_attrib)(SEXP x);                                   /* 4.5 */
  SEXP (*altrep_class_name)(SEXP x);                              /* 4.6 */
  SEXP (*altrep_class_package)(SEXP x);                           /* 4.6 */
  Rboolean (*exists_var_in_frame)(SEXP env, SEXP sym);            /* 4.2 */
  void (*remove_var_from_frame)(SEXP sym, SEXP env);              /* 4.0 */
  SEXP (*active_binding_function)(SEXP sym, SEXP env);            /* 4.0 */
  void (*make_delayed_binding)(SEXP sym, SEXP code, SEXP eval_env, SEXP env); /* 4.6 */
  void (*make_forced_binding)(SEXP sym, SEXP code, SEXP value, SEXP env);     /* 4.6 */

  /* see rws_get_binding(); R 4.6 has entry points that it can be made of */
  void (*describe_binding)(SEXP sym, SEXP env, rws_binding* binding);
} rws_runtime;

/*
 * Nearly every call into R reads this, so it is kept out of the symbols
 * that a shared library exports: a reference to one of those goes through
 * a table of the linker's, for the sake of a program that defines the
 * symbol itself.
 */
#if defined(__GNUC__) && !defined(_WIN32)
# define RWS_HIDDEN __attribute__((visibility("hidden")))
#else
# define RWS_HIDDEN
#endif

RWS_HIDDEN extern rws_runtime rws_r;

/* Signal the R error of a library that is not initialized; see rws-compat.c. */
RWS_NORETURN void rws_not_initialized(void);

/* Called by every entry point of the library, before anything uses 'rws_r'. */
static inline void rws_require_init(void)
{
  if (rws_r.version == 0)
    rws_not_initialized();
}

/* ---- R internals ---- */

/*
 * Whether R takes the session's encoding to be UTF-8, in which case the
 * name that its serialization gives the encoding is "UTF-8": R sets the
 * two together, when it starts and each time Sys.setlocale() is called,
 * and sets neither anywhere else. See R_check_locale() in R's platform.c.
 * False where that cannot be told, and for every other encoding, none of
 * which R keeps anything of that can be seen from here.
 *
 * The locale of the C library does not say: R goes by the locale that it
 * last looked at, which a program that embeds R or a library may have
 * changed since without R.
 *
 * The variable is an Rboolean, which is as wide as an int. One byte of it
 * is read, the lowest on the platforms this library builds for, so that a
 * version of R that makes it a bool is read right as well.
 */
static inline bool rws_utf8_locale(void)
{
  return rws_r.utf8_locale != NULL && *rws_r.utf8_locale != 0;
}

/* The flags that LEVELS() returns, as R's Defn.h has them. */
#define RWS_LEVELS_LOCKED (1 << 14)       /* of a binding cell */
#define RWS_LEVELS_ACTIVE (1 << 15)
#define RWS_LEVELS_MISSING 0x0f           /* of a frame cell, or of an argument: see rws_cell_note() */
#define RWS_LEVELS_S4 (1 << 4)            /* of any object: what Rf_isS4() returns */
#define RWS_LEVELS_GROWABLE (1 << 5)      /* of a vector */
#define RWS_LEVELS_NOJIT (1 << 5)         /* of a closure */
#define RWS_LEVELS_MAYBEJIT (1 << 6)

/* PackFlags() in R's serialize.c clears the growable bit from R 4.6 on. */
static inline bool rws_serializes_growable(void)
{
  return rws_r.version < RWS_R_VERSION(4, 6, 0);
}

/* The cell of the frame of 'env' that holds the binding of 'sym', or NULL. */
static inline SEXP rws_binding_cell(SEXP sym, SEXP env)
{
  SEXP cell = rws_r.find_var_loc_in_frame(env, sym).cell;

  /* in the base environment, a symbol is its own cell */
  if (cell == NULL || TYPEOF(cell) != LISTSXP)
    return NULL;

  return cell;
}

/*
 * What R has noted on a pairlist cell, in the bits that it keeps such notes
 * in. On the cell of a frame it is whether the argument was given: see
 * rws_binding_missing(). On an argument in a call it is how R matched the
 * argument to a name, which on.exit(), substitute() and UseMethod() do
 * where the arguments are in the call, and leave there. Nothing reads the
 * second kind once the call is done, but R's serialization writes it.
 */
static inline int rws_cell_note(SEXP cell)
{
  return rws_r.levels(cell) & RWS_LEVELS_MISSING;
}

static inline void rws_set_cell_note(SEXP cell, int note)
{
  rws_r.setlevels(cell, (rws_r.levels(cell) & ~RWS_LEVELS_MISSING) | (note & RWS_LEVELS_MISSING));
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
  return cell != NULL ? rws_cell_note(cell) : 0;
}

/* Assigning to a variable clears the note, so this comes after the binding is made. */
static inline void rws_set_binding_missing(SEXP sym, SEXP env, int missing)
{
  SEXP cell = rws_binding_cell(sym, env);
  if (cell != NULL)
    rws_set_cell_note(cell, missing);
}

/* The flags that say whether R's JIT compiler may still compile a closure. */
static inline int rws_closure_jit(SEXP closure)
{
  return rws_r.levels(closure) & (RWS_LEVELS_NOJIT | RWS_LEVELS_MAYBEJIT);
}

static inline void rws_set_closure_jit(SEXP closure, int jit)
{
  int mask = RWS_LEVELS_NOJIT | RWS_LEVELS_MAYBEJIT;
  rws_r.setlevels(closure, (rws_r.levels(closure) & ~mask) | (jit & mask));
}

/* The size of the hash table of 'env', or 0 if its frame is a plain list. */
static inline int rws_env_hash_size(SEXP env)
{
  SEXP table = rws_r.hashtab(env);
  return table == R_NilValue ? 0 : LENGTH(table);
}

/* The number of chains of the hash table of 'env' that have a binding. */
static inline R_xlen_t rws_env_hash_chains(SEXP env)
{
  SEXP table = rws_r.hashtab(env);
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
  SEXP source = rws_r.hashtab(from);
  SEXP target = rws_r.hashtab(to);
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
 * Whether R's own bookkeeping says that 'x' has more than one reference.
 * Before R 4.0 that is NAMED, which follows bindings to variables only.
 */
static inline bool rws_known_shared(SEXP x)
{
  return rws_r.maybe_shared(x) != 0;
}

/*
 * Whether 'x' may be reachable along more than one path. Before R 4.0 there
 * are no reference counts to tell: NAMED follows bindings to variables only,
 * so a body that two closures share can look like it has a single owner.
 */
static inline bool rws_maybe_shared(SEXP x)
{
  return !rws_r.counts_references || rws_r.maybe_shared(x) != 0;
}

/*
 * Record that 'x' has gained a reference. R 4.0 and later count references
 * themselves. Before that, whoever shares an object has to say so, or R
 * modifies it in place under its other owners.
 */
static inline void rws_mark_shared(SEXP x)
{
  if (!rws_r.counts_references)
    MARK_NOT_MUTABLE(x);
}

/* A new environment, whose hash table if it has one is of 'size' chains. */
static inline SEXP rws_new_env(SEXP parent, bool hash, int size)
{
  return rws_r.new_env(parent, hash ? 1 : 0, size);
}

static inline SEXP rws_env_parent(SEXP env)
{
  return rws_r.parent_env(env);
}

static inline SEXP rws_closure_formals(SEXP closure)
{
  return rws_r.closure_formals(closure);
}

/* The stored body, which is a bytecode object for a compiled closure. */
static inline SEXP rws_closure_body(SEXP closure)
{
  return rws_r.closure_body(closure);
}

/* What compiled code refers to, the first of which is the expression
   that it was compiled from. */
static inline SEXP rws_bytecode_constants(SEXP code)
{
  return CDR(code);
}

static inline SEXP rws_closure_env(SEXP closure)
{
  return rws_r.closure_env(closure);
}

static inline SEXP rws_new_closure(SEXP formals, SEXP body, SEXP env)
{
  return rws_r.mk_closure(formals, body, env);
}

/*
 * Whether 'x' has stored attributes. R_getAttribCount() is not a substitute:
 * it counts the tags of a pairlist as a 'names' attribute, and walks the
 * whole list to look for them.
 */
static inline bool rws_has_attributes(SEXP x)
{
  return rws_r.any_attrib(x) != 0;
}

/*
 * Call 'fn' with each attribute of 'x' as stored, without the conversions
 * Rf_getAttrib() applies (such as expanding compact row names). Stop at
 * the first non-NULL result and return it, or return NULL if none.
 */
static inline SEXP rws_map_attributes(SEXP x, rws_attribute_fn fn, void* data)
{
  return rws_r.map_attrib(x, fn, data);
}

static inline void rws_clear_attributes(SEXP x)
{
  rws_r.clear_attrib(x);
}

static inline SEXP rws_altrep_class_name(SEXP x)
{
  return rws_r.altrep_class_name(x);
}

static inline SEXP rws_altrep_class_package(SEXP x)
{
  return rws_r.altrep_class_package(x);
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

/*
 * Return a new vector with the contents of 'x' and no attributes, holding
 * nothing of 'x' but what its contents hold: a wrapper becomes another
 * around the same vector, and other vectors are copied.
 */
static inline SEXP rws_copy_contents(SEXP x)
{
  SEXP copy = PROTECT(Rf_shallow_duplicate(x));
  rws_clear_attributes(copy);
  UNPROTECT(1);

  return copy;
}

/* Whether 'sym' is bound in the frame of 'env'. */
static inline bool rws_has_binding(SEXP sym, SEXP env)
{
  return rws_r.exists_var_in_frame(env, sym) != 0;
}

static inline void rws_remove_binding(SEXP sym, SEXP env)
{
  rws_r.remove_var_from_frame(sym, env);
}

/* The function of an active binding, which the caller knows 'sym' to have. */
static inline SEXP rws_active_binding_function(SEXP sym, SEXP env)
{
  return rws_r.active_binding_function(sym, env);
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

/* From R 4.6.2, WRAPPER_DATA_LOCK in altclasses.c uses PRSEEN,
   the gp field of the metadata. Once locked, the wrapper keeps its
   data pointer and can require that it be the only owner. */
static inline bool rws_wrapper_data_locked(SEXP x)
{
  return rws_r.version >= RWS_R_VERSION(4, 6, 2) && rws_r.levels(R_altrep_data2(x)) > 0;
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
  binding->code = rws_r.prcode(promise);
  binding->env = rws_r.prenv(promise);
  if (rws_r.prvalue(promise) == R_UnboundValue) {
    binding->type = RWS_BINDING_DELAYED;
  } else {
    binding->type = RWS_BINDING_FORCED;
    binding->value = rws_r.prvalue(promise);
  }
}

/* R's PRSEEN is the gp field itself. forcePromise() sets it to 1
   during evaluation, and a jump out of the evaluation leaves it at 2. */
static inline int rws_promise_seen(SEXP promise)
{
  int seen = rws_r.levels(promise);
  return seen == 1 || seen == 2 ? seen : 0;
}

/* A promise that has nothing in it yet, to be given what
   rws_promise_binding() describes. */
static inline SEXP rws_new_promise(void)
{
  SEXP promise = PROTECT(rws_r.alloc_sexp(PROMSXP));
  rws_r.set_prvalue(promise, R_UnboundValue);
  UNPROTECT(1);

  return promise;
}

static inline void rws_set_promise(SEXP promise, const rws_binding* binding)
{
  rws_r.set_prcode(promise, binding->code);
  rws_r.set_prenv(promise, binding->env);
  if (binding->type == RWS_BINDING_FORCED)
    rws_r.set_prvalue(promise, binding->value);
}

/* The first cell of a '...' list, ahead of the cells in 'rest'. */
static inline SEXP rws_dots_cons(SEXP rest)
{
  SEXP cell = PROTECT(rws_r.alloc_sexp(DOTSXP));
  SETCDR(cell, rest);
  UNPROTECT(1);

  return cell;
}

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

  rws_r.describe_binding(sym, env, binding);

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
  rws_r.make_delayed_binding(sym, code, eval_env, env);
}

static inline void rws_make_forced_binding(SEXP sym, SEXP code, SEXP value, SEXP env)
{
  rws_r.make_forced_binding(sym, code, value, env);
}

/*
 * The promise of a delayed or forced binding, or NULL where there is none
 * to be had: in the base environment a binding is in its symbol, and R 4.6
 * hands out what is in a promise there but not the promise.
 */
static inline SEXP rws_binding_promise(SEXP sym, SEXP env)
{
  SEXP cell = rws_binding_cell(sym, env);
  if (cell == NULL || TYPEOF(CAR(cell)) != PROMSXP)
    return NULL;

  return CAR(cell);
}

/* Give the promise of a forced binding back the environment it had along with its value. */
static inline void rws_set_promise_env(SEXP sym, SEXP env, SEXP eval_env)
{
  SEXP promise = rws_binding_promise(sym, env);
  if (promise == NULL)
    Rf_error("rws: internal error: a forced binding has no promise");

  rws_r.set_prenv(promise, eval_env);
}

#endif /* RWS_COMPAT_H */
