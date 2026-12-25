/*
 * A libFuzzer target for the reader: rws_unserialize() for an input whose
 * header says that it holds an object, and rws_load() for one that says
 * it holds a workspace. .clusterfuzzlite/build.sh builds it, and "Fuzz
 * the reader" in vignettes/development.Rmd says how to run it.
 *
 * An R error is a clean rejection of the input. A crash, a hang, a
 * sanitizer report or a leak is a finding, and so is
 *
 * - an object returned, or bound by a workspace, that contains itself
 *   other than through an environment, external pointer or weak
 *   reference, which R's own functions recurse into without end (#318,
 *   #339), and
 * - reaching the limit on cons cells set below.
 */

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rws.h"
#include "rws-format.h"

#include <Rembedded.h>
#include <Rinternals.h>
#define R_INTERFACE_PTRS
#include <Rinterface.h>

#include "mutator.h"

/* Not in R's API, but R exports them, and rws looks them up itself:
   see choose_internals() in src/rws-compat.c. */
SEXP (ATTRIB)(SEXP x);
SEXP (FRAME)(SEXP x);
SEXP (HASHTAB)(SEXP x);
SEXP (PRCODE)(SEXP x);
SEXP (PRENV)(SEXP x);
SEXP (PRVALUE)(SEXP x);

/* ---- R ---- */

/* R is copied next to the fuzzer, which is all there is of it where
   ClusterFuzzLite runs the fuzzer. */
static void set_r_home(void)
{
  if (getenv("R_HOME") != NULL)
    return;

  char exe[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (n <= 0)
    return;
  exe[n] = '\0';

  char* slash = strrchr(exe, '/');
  if (slash == NULL)
    return;
  *slash = '\0';

  char home[PATH_MAX];
  snprintf(home, sizeof(home), "%s/R/lib/R", exe);
  setenv("R_HOME", home, 1);
}

static void discard(const char* text, int length, int stream)
{
  (void) text;
  (void) length;
  (void) stream;
}

/*
 * R uses about 500,000 cons cells with every base package attached. A
 * stream can describe millions more only through megabytes of decoded
 * items, which mutation rarely builds; reaching the limit more likely
 * means that the reader allocated cells before reading them, as in #340.
 * A vector is different: by design a stream may ask for one 65536 times
 * its size (#317), and R_MAX_VSIZE below makes that a clean rejection.
 */
#define CONS_LIMIT "4e6"
#define CONS_LIMIT_ERROR "cons memory limit"

static void setup(void* unused)
{
  (void) unused;
  rws_init();
  R_ParseEvalString("options(warn = -1)", R_GlobalEnv);
  R_ParseEvalString("invisible(mem.maxNSize(" CONS_LIMIT "))", R_GlobalEnv);
  /* The format 1 fixtures use a session wrapper for v1_square. */
  R_ParseEvalString(
    "options(rws = list(wrappers = list(v1_square = list(wrap = identity, unwrap = identity))))",
    R_GlobalEnv
  );
}

/* Makes an empty file, puts its name in 'name', which has room for
   PATH_MAX bytes, and returns its descriptor. */
static int temporary_file(char* name)
{
  const char* directory = getenv("TMPDIR");
  if (directory == NULL || directory[0] == '\0')
    directory = "/tmp";

  snprintf(name, PATH_MAX, "%s/rws-fuzz-XXXXXX", directory);
  int file = mkstemp(name);
  if (file < 0) {
    fprintf(stderr, "rws-fuzz: cannot make a file at '%s'\n", name);
    abort();
  }
  return file;
}

/*
 * rws.h loads a workspace from a file and from nothing else, so one that
 * an input holds is written to this file first. It has no name of its own
 * to leave behind when the fuzzer stops at a finding: it is opened again
 * through its descriptor.
 */
static int workspace_file = -1;
static char workspace_path[32];

static void open_workspace_file(void)
{
  char name[PATH_MAX];
  workspace_file = temporary_file(name);
  unlink(name);
  snprintf(workspace_path, sizeof(workspace_path), "/dev/fd/%d", workspace_file);
}

static void check_workspaces_load(void);

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
  (void) argc;
  (void) argv;

  set_r_home();
  open_workspace_file();

  /* By design a stream may ask for a vector 65536 times its own size
     (#317). A cap makes the largest of those a clean rejection rather
     than the fuzzer's out-of-memory report. */
  setenv("R_MAX_VSIZE", "256Mb", 0);

  /* R's handlers would hide a crash from the sanitizers and wait for an
     answer to "Selection:". */
  R_SignalHandlers = 0;

  char* args[] = { "rws-fuzz", "--vanilla", "--quiet", "--no-echo" };
  Rf_initEmbeddedR(sizeof(args) / sizeof(args[0]), args);

  /* An input can name any package, and R reports each one it fails to
     attach, which slows the fuzzer and buries its own output. The
     sanitizers and this file write to stderr directly. */
  R_Outputfile = NULL;
  R_Consolefile = NULL;
  ptr_R_WriteConsole = NULL;
  ptr_R_WriteConsoleEx = discard;

  if (!R_ToplevelExec(setup, NULL)) {
    fprintf(stderr, "rws-fuzz: cannot initialize rws\n");
    abort();
  }
  check_workspaces_load();

  return 0;
}

/* ---- objects that contain themselves ---- */

/*
 * A depth-first walk of what the reader returned, in colours: an object
 * on the path from the root is grey, and one whose children have all
 * been walked is black. Reaching a grey object again is a cycle.
 * References (environments, external pointers and weak references) are
 * not on the path: R's own walkers do not go through them, and the reader
 * lets a cycle pass through one (#335). Their children are walked as roots
 * of their own once the walk from the object is done.
 */

enum { WHITE, GREY, BLACK };

typedef struct entry {
  SEXP key;
  uint32_t generation;
  uint8_t colour;
} entry;

/* Entries of earlier inputs are free, so nothing is cleared between them. */
static entry* table;
static size_t table_size;
static size_t table_used;
static uint32_t generation;

typedef struct step {
  SEXP x;
  R_xlen_t next;
} step;

static step* path;
static size_t path_size;
static size_t path_used;

static SEXP* pending;
static size_t pending_size;
static size_t pending_used;

static void* grow(void* data, size_t* size, size_t element)
{
  size_t n = *size ? 2 * *size : 1024;
  data = realloc(data, n * element);
  if (data == NULL) {
    fprintf(stderr, "rws-fuzz: out of memory\n");
    abort();
  }
  *size = n;
  return data;
}

static size_t slot_of(SEXP x, size_t size)
{
  uintptr_t h = (uintptr_t) x;
  h ^= h >> 17;
  h *= (uintptr_t) UINT64_C(0x9e3779b97f4a7c15);
  return (size_t) (h >> 7) & (size - 1);
}

static entry* find_entry(SEXP x)
{
  size_t i = slot_of(x, table_size);
  while (table[i].generation == generation && table[i].key != x)
    i = (i + 1) & (table_size - 1);
  return &table[i];
}

static void rehash(void)
{
  entry* old = table;
  size_t old_size = table_size;
  table_size = old_size ? 2 * old_size : 1 << 16;
  table = calloc(table_size, sizeof(entry));
  if (table == NULL) {
    fprintf(stderr, "rws-fuzz: out of memory\n");
    abort();
  }

  for (size_t i = 0; i < old_size; i++) {
    if (old[i].generation == generation)
      *find_entry(old[i].key) = old[i];
  }
  free(old);
}

static uint8_t colour_of(SEXP x)
{
  entry* e = find_entry(x);
  return e->generation == generation ? e->colour : WHITE;
}

static void set_colour(SEXP x, uint8_t colour)
{
  entry* e = find_entry(x);
  if (e->generation != generation) {
    if (2 * (table_used + 1) > table_size) {
      rehash();
      e = find_entry(x);
    }
    table_used++;
    e->key = x;
    e->generation = generation;
  }
  e->colour = colour;
}

/* Whether an object can lead anywhere: as R's own walkers do, this
   leaves out what a symbol or a string refers to, which is R's. */
static int has_children(SEXP x)
{
  switch (TYPEOF(x)) {
  case NILSXP:
  case SYMSXP:
  case CHARSXP:
  case SPECIALSXP:
  case BUILTINSXP:
    return 0;
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
    return ATTRIB(x) != R_NilValue;
  default:
    return 1;
  }
}

static int is_reference(SEXP x)
{
  return TYPEOF(x) == ENVSXP || TYPEOF(x) == EXTPTRSXP || TYPEOF(x) == WEAKREFSXP;
}

/* The child of 'x' at 'i', or NULL past the last one. */
static SEXP child(SEXP x, R_xlen_t i)
{
  if (i == 0)
    return ATTRIB(x);
  i--;

  switch (TYPEOF(x)) {
  case ENVSXP:
    return i == 0 ? R_ParentEnv(x) : i == 1 ? FRAME(x) : i == 2 ? HASHTAB(x) : NULL;
  case LISTSXP:
  case LANGSXP:
  case DOTSXP:
  case BCODESXP:
    return i == 0 ? TAG(x) : i == 1 ? CAR(x) : i == 2 ? CDR(x) : NULL;
  case CLOSXP:
    return i == 0 ? R_ClosureFormals(x) : i == 1 ? R_ClosureBody(x) : i == 2 ? R_ClosureEnv(x) : NULL;
  case PROMSXP:
    return i == 0 ? PRCODE(x) : i == 1 ? PRVALUE(x) : i == 2 ? PRENV(x) : NULL;
  case EXTPTRSXP:
    return i == 0 ? R_ExternalPtrTag(x) : i == 1 ? R_ExternalPtrProtected(x) : NULL;
  case WEAKREFSXP:
    return i == 0 ? R_WeakRefKey(x) : i == 1 ? R_WeakRefValue(x) : NULL;
  case VECSXP:
  case EXPRSXP:
    return i < XLENGTH(x) ? VECTOR_ELT(x, i) : NULL;
  default:
    return NULL;
  }
}

static SEXP find_cell(SEXP cells, SEXP sym)
{
  for (; cells != R_NilValue; cells = CDR(cells)) {
    if (TAG(cells) == sym)
      return cells;
  }
  return NULL;
}

/* What a binding holds, as it is: a promise is not forced. NULL if the
   symbol is unbound or the binding is active. */
static SEXP plain_value(SEXP sym, SEXP env)
{
  SEXP cell = NULL;
  SEXP chains = HASHTAB(env);
  if (chains == R_NilValue) {
    cell = find_cell(FRAME(env), sym);
  } else {
    for (R_xlen_t i = 0; cell == NULL && i < XLENGTH(chains); i++)
      cell = find_cell(VECTOR_ELT(chains, i), sym);
  }

  if (cell == NULL || R_BindingIsActive(sym, env))
    return NULL;
  return CAR(cell);
}

/*
 * R_IsNamespaceEnv() looks up '.__NAMESPACE__.' and its 'spec' by value,
 * which calls the function of an active binding of either name: here, R
 * code from the input, run outside any R context; so would forcing a
 * promise. A namespace has neither. As is_namespace() in src/rws-write.c.
 */
static int is_namespace(SEXP env)
{
  SEXP info = plain_value(R_NamespaceEnvSymbol, env);
  if (info == NULL || TYPEOF(info) != ENVSXP)
    return 0;

  SEXP spec = plain_value(R_SpecSymbol, info);
  return spec != NULL && TYPEOF(spec) == STRSXP && XLENGTH(spec) > 0;
}

static void keep_reference(SEXP x)
{
  set_colour(x, BLACK);
  if (pending_used == pending_size)
    pending = grow(pending, &pending_size, sizeof(SEXP));
  pending[pending_used++] = x;
}

/* R's own environments are left out: their contents are not the input's. */
static void note_reference(SEXP x)
{
  if (colour_of(x) != WHITE)
    return;
  if (TYPEOF(x) == ENVSXP &&
      (x == R_GlobalEnv || x == R_BaseEnv || x == R_EmptyEnv || x == R_BaseNamespace ||
       is_namespace(x) || R_IsPackageEnv(x)))
    return;

  keep_reference(x);
}

static void report_cycle(SEXP x)
{
  fprintf(
    stderr,
    "rws-fuzz: the reader made an object that contains itself: "
    "a %s is reached again from inside itself\n",
    Rf_type2char(TYPEOF(x))
  );
  abort();
}

static void walk(SEXP root)
{
  if (is_reference(root)) {
    note_reference(root);
    return;
  }
  if (!has_children(root) || colour_of(root) != WHITE)
    return;

  set_colour(root, GREY);
  path_used = 0;
  if (path_size == 0)
    path = grow(path, &path_size, sizeof(step));
  path[path_used++] = (step) { root, 0 };

  while (path_used > 0) {
    step* top = &path[path_used - 1];
    SEXP x = child(top->x, top->next++);
    if (x == NULL) {
      set_colour(top->x, BLACK);
      path_used--;
      continue;
    }

    if (is_reference(x)) {
      note_reference(x);
      continue;
    }
    if (!has_children(x))
      continue;

    uint8_t colour = colour_of(x);
    if (colour == GREY)
      report_cycle(x);
    if (colour == BLACK)
      continue;

    set_colour(x, GREY);
    if (path_used == path_size)
      path = grow(path, &path_size, sizeof(step));
    path[path_used++] = (step) { x, 0 };
  }
}

static void start_walks(void)
{
  if (++generation == 0) {
    memset(table, 0, table_size * sizeof(entry));
    generation = 1;
  }
  table_used = 0;
  if (table == NULL)
    rehash();
  pending_used = 0;
}

static void walk_references(void)
{
  while (pending_used > 0) {
    SEXP next = pending[--pending_used];
    SEXP c;
    for (R_xlen_t i = 0; (c = child(next, i)) != NULL; i++)
      walk(c);
  }
}

static void check_result(SEXP x)
{
  start_walks();
  walk(x);
  walk_references();
}

/* The environment that a workspace was loaded into is the input's, even
   with the bindings that make it look like a namespace to
   note_reference(). */
static void check_loaded(SEXP env)
{
  start_walks();
  keep_reference(env);
  walk_references();
}

/* ---- inputs ---- */

typedef struct input {
  const uint8_t* data;
  size_t size;
  SEXP env; /* where a workspace is loaded */
} input;

/* An input that names an object needs a hook to be read past its header.
   What it finds is not the input's: see note_reference(). */
static SEXP find_named(SEXP name, void* data)
{
  (void) name;
  (void) data;
  return R_GlobalEnv;
}

static const rws_read_options hooked = {
  .size = sizeof(rws_read_options),
  .refhook = find_named
};

static SEXP read_input(void* data)
{
  input* in = data;
  return rws_unserialize(in->data, in->size, &hooked);
}

static SEXP new_environment(void* data)
{
  (void) data;
  return R_NewEnv(R_GlobalEnv, TRUE, 29);
}

static SEXP load_input(void* data)
{
  input* in = data;
  return rws_load(workspace_path, in->env, &hooked);
}

/* R returns this through a closure, so it has to be an R object. */
static SEXP reject(SEXP condition, void* data)
{
  const char* message = "";
  if (TYPEOF(condition) == VECSXP && XLENGTH(condition) > 0) {
    SEXP text = VECTOR_ELT(condition, 0);
    if (TYPEOF(text) == STRSXP && XLENGTH(text) > 0)
      message = CHAR(STRING_ELT(text, 0));
  }

  if (strncmp(message, CONS_LIMIT_ERROR, strlen(CONS_LIMIT_ERROR)) == 0) {
    fprintf(stderr, "rws-fuzz: reading the input reached the limit on cons cells: %s\n", message);
    abort();
  }

  *(int*) data = 1;
  return R_NilValue;
}

/* Either reader starts with the header, and rejects whatever else is
   wrong with it in the same way. */
static int holds_workspace(const uint8_t* data, size_t size)
{
  return size > RWS_CONTENT_OFFSET && data[RWS_CONTENT_OFFSET] == RWS_CONTENT_WORKSPACE;
}

static void write_workspace(const uint8_t* data, size_t size)
{
  if (ftruncate(workspace_file, 0) != 0 || pwrite(workspace_file, data, size, 0) != (ssize_t) size ||
      lseek(workspace_file, 0, SEEK_SET) != 0) {
    fprintf(stderr, "rws-fuzz: cannot write the input to the file for workspaces\n");
    abort();
  }
}

/*
 * Loads the workspace into a new environment, and then once more into
 * what that left there: the first load only ever adds a binding, and the
 * second has to put each one in place of another of its name, which a
 * lock, an active binding or a shadowed binding can stand in the way of.
 * Returns how many of the two loads were not rejected.
 */
static int load_workspace(const uint8_t* data, size_t size)
{
  input in = { data, size, R_NilValue };
  int rejected = 0;
  in.env = PROTECT(R_tryCatchError(new_environment, NULL, reject, &rejected));
  if (rejected) {
    UNPROTECT(1);
    return 0;
  }

  write_workspace(data, size);
  R_tryCatchError(load_input, &in, reject, &rejected);
  if (rejected) {
    UNPROTECT(1);
    return 0;
  }

  /* before the second load puts other objects in their place */
  check_loaded(in.env);

  int again = 0;
  R_tryCatchError(load_input, &in, reject, &again);
  check_loaded(in.env);
  UNPROTECT(1);
  return again ? 1 : 2;
}

static SEXP save_sample(void* data)
{
  SEXP env = PROTECT(R_NewEnv(R_GlobalEnv, TRUE, 29));
  Rf_defineVar(Rf_install("x"), Rf_ScalarInteger(1), env);
  rws_save(env, data, NULL);
  UNPROTECT(1);
  return R_NilValue;
}

/*
 * A workspace that is rejected is not a finding, so nothing else would
 * show that none is ever loaded: not if the file for workspaces cannot be
 * opened by its path here, and not if no input is taken for a workspace.
 * So one that rws writes has to be taken for one and loaded both times.
 */
static void check_workspaces_load(void)
{
  char name[PATH_MAX];
  close(temporary_file(name));
  int failed = 0;
  R_tryCatchError(save_sample, name, reject, &failed);

  static uint8_t bytes[4096];
  FILE* file = failed ? NULL : fopen(name, "rb");
  size_t size = file != NULL ? fread(bytes, 1, sizeof(bytes), file) : 0;
  if (file != NULL)
    fclose(file);
  unlink(name);

  if (size == sizeof(bytes) || !holds_workspace(bytes, size) || load_workspace(bytes, size) != 2) {
    fprintf(stderr, "rws-fuzz: a workspace that rws wrote was not loaded twice\n");
    abort();
  }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
  if (holds_workspace(data, size)) {
    load_workspace(data, size);
    return 0;
  }

  input in = { data, size, R_NilValue };
  int rejected = 0;
  SEXP result = PROTECT(R_tryCatchError(read_input, &in, reject, &rejected));
  if (!rejected)
    check_result(result);
  UNPROTECT(1);
  return 0;
}

/*
 * R loses some of what it allocates with R_Calloc() when an error unwinds
 * past it: when the input ends inside a long string, ReadItem() in R's
 * serialize.c, which read_native() calls, leaves the string's buffer:
 * https://bugs.r-project.org/show_bug.cgi?id=19157. rws never calls
 * R_Calloc(), so a leak through it is R's.
 */
const char* __lsan_default_suppressions(void)
{
  return "leak:R_chk_calloc\n";
}

size_t LLVMFuzzerCustomMutator(uint8_t* data, size_t size, size_t max_size, unsigned int seed)
{
  return rws_fuzz_mutate(data, size, max_size, seed);
}
