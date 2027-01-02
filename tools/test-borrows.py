"""Tests of borrows.py. Run from the repository root, with clang on PATH.

Each case is some C. A line that is to be reported ends in a comment that
starts with '!' and has a part of the message, and nothing else may be
reported. ANYWHERE has what is reported of no line. CLANG can name another
clang, and BORROWS_FLAGS has more flags for it.
"""

import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

from borrows import check, read_effects

PRELUDE = """
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "rws-borrows.h"

typedef struct SEXPREC* SEXP;
struct binding { SEXP value; };
typedef struct rws_runtime {
  int version;
  SEXP (*r_Rf_eval)(SEXP, SEXP);
  SEXP (*r_CAR)(SEXP);
  SEXP (*r_R_UnwindProtect)(SEXP (*)(void*), void*, void (*)(void*, int), void*, SEXP);
  SEXP (*r_R_novelty)(SEXP);
  int (*r_ALTREP)(SEXP);
  int (*r_TYPEOF)(SEXP);
  long long (*r_XLENGTH)(SEXP);
  SEXP (*r_STRING_ELT)(SEXP, long long);
  const SEXP* (*r_STRING_PTR_RO)(SEXP);
  SEXP (*r_Rf_allocVector)(int, long long);
  SEXP (*r_Rf_protect)(SEXP);
  SEXP (*r_R_altrep_data1)(SEXP);
  int (*r_R_IsPackageEnv)(SEXP);
  SEXP r_R_NilValue;
  int (*any_attrib)(SEXP);
  void (*describe_binding)(SEXP, SEXP, struct binding*);
} rws_runtime;
extern rws_runtime rws_r;
#define Rf_eval rws_r.r_Rf_eval
#define CAR rws_r.r_CAR
#define R_UnwindProtect rws_r.r_R_UnwindProtect
#define ALTREP rws_r.r_ALTREP
#define TYPEOF rws_r.r_TYPEOF
#define XLENGTH rws_r.r_XLENGTH
#define STRING_ELT rws_r.r_STRING_ELT
#define STRING_PTR_RO rws_r.r_STRING_PTR_RO
#define Rf_allocVector rws_r.r_Rf_allocVector
#define PROTECT rws_r.r_Rf_protect
#define R_altrep_data1 rws_r.r_R_altrep_data1
#define R_IsPackageEnv rws_r.r_R_IsPackageEnv
#define R_NilValue rws_r.r_R_NilValue

typedef struct table { int* keys RWS_OWNED; int* ids RWS_POINTS_INTO(keys); int size; } table;
typedef struct rws_writer {
  char* scratch RWS_OWNED;
  char* aside RWS_OWNED;
  char* buffer RWS_OWNED;
  const char* last RWS_ADDRESS_ONLY;
  char* note;
  table table;
  table other;
  const void* lent;
} rws_writer;
typedef struct rws_reader { char* buffer RWS_OWNED; const char* cur RWS_POINTS_INTO(buffer); int blocks; } rws_reader;

/* so that each of the fields is freed somewhere */
static void close_all(rws_writer* w, rws_reader* r)
{
  free(w->scratch);
  free(w->aside);
  free(w->buffer);
  free(w->table.keys);
  free(w->other.keys);
  free(r->buffer);
}
void keep_close_all(rws_writer* w, rws_reader* r) { close_all(w, r); }

static char* scratch(rws_writer* w, size_t n)
{
  free(w->scratch);
  w->scratch = malloc(n);
  return w->scratch;
}
static void grow_table(table* t)
{
  t->keys = realloc(t->keys, 2 * t->size * sizeof(int));
  t->ids = t->keys + t->size;
}
static int* insert(table* t, int key)
{
  if (key == t->size)
    grow_table(t);
  return &t->ids[key];
}
RWS_LENDS_TO(w) static void lend(rws_writer* w, const void* data) { w->lent = data; }
RWS_SETTLES(w) static void settle(rws_writer* w) { w->lent = NULL; }
"""

CASES = {
    "a pointer is of no use after the memory moved": """
void f(rws_writer* w) {
  char* p = scratch(w, 8);
  p[0] = 1;
  char* q = scratch(w, 9);
  q[0] = 1;
  p[0] = 1; //! rws_writer.scratch, taken on line 3, after scratch() on line 5
}
""",
    "only on the path where it moved": """
void f(rws_writer* w, int again) {
  char* p = scratch(w, 8);
  if (again)
    p = scratch(w, 9);
  p[0] = 1;
}
""",
    "from one pass of a loop to the next": """
void f(rws_writer* w, int n) {
  char* p = scratch(w, 8);
  for (int i = 0; i < n; i++) {
    p[i] = 1; //! writes through a pointer into rws_writer.scratch
    scratch(w, 9);
  }
}
""",
    "an array starts over with each pass": """
void f(rws_writer* w, int n) {
  for (int i = 0; i < n; i++) {
    int* row[2];
    int at = *insert(&w->table, i);
    for (int j = 0; j < 2; j++)
      row[j] = at == j ? NULL : &w->table.keys[j];
    for (int j = 0; j < 2; j++)
      if (row[j] != NULL)
        *row[j] = 1;
  }
}
""",
    "one table is not another": """
int f(rws_writer* w) {
  int* id = insert(&w->table, 1);
  insert(&w->other, 2);
  *id = 1;
  insert(&w->table, 2);
  return *id; //! reads through a pointer into rws_writer.table.keys
}
""",
    "a function that is handed a pointer and then moves the memory": """
static void careless(rws_writer* w, char* p) { scratch(w, 9); p[0] = 1; }
static void careful(rws_writer* w, char* p) { p[0] = 1; scratch(w, 9); }
void f(rws_writer* w) {
  careful(w, scratch(w, 8));
  careless(w, scratch(w, 8)); //! which uses it after freeing or moving that
}
""",
    "memory that is freed through where it is kept": """
static void grow(char** space, size_t n) { *space = realloc(*space, n); }
void f(rws_writer* w) {
  char* p = w->buffer;
  grow(&w->buffer, 8);
  p[0] = 1; //! rws_writer.buffer, taken on line 4, after grow()
}
""",
    "a field that still has what was freed": """
void f(rws_writer* w) {
  free(w->buffer);
  w->buffer[0] = 1; //! rws_writer.buffer, taken on line 4, after free()
  w->buffer = NULL;
}
static void drop(rws_writer* w) { free(w->buffer); }
void g(rws_writer* w) {
  drop(w);
  w->buffer[0] = 1; //! after drop()
}
void h(rws_writer* w) {
  drop(w);
  w->buffer = malloc(8);
  w->buffer[0] = 1;
}
""",
    "memory that is taken out of its field first": """
char* f(rws_writer* w) {
  char* p = w->buffer;
  w->buffer = NULL;
  free(w->buffer);
  p[0] = 1;
  return p;
}
""",
    "two replacements of the same field": """
void f(rws_writer* w) {
  char* first = w->buffer;
  w->buffer = malloc(8);
  char* second = w->buffer;
  w->buffer = malloc(16);
  free(first);
  second[0] = 1;
  free(second);
  w->buffer[0] = 2;
  second[0] = 3; //! writes through a pointer into rws_writer.buffer
}
""",
    "a table that frees the old keys after publishing the new ones": """
static void replace_keys(table* t) {
  int* keys = t->keys;
  int* ids = t->ids;
  t->keys = malloc(16 * sizeof(int));
  t->ids = t->keys + 8;
  int* fresh = t->ids;
  fresh[0] = ids[0];
  free(keys);
  fresh[1] = 1;
  ids[0] = 2; //! writes through a pointer into table.keys
}
void f(rws_writer* w) {
  int* old = insert(&w->table, 1);
  int* other = insert(&w->other, 1);
  replace_keys(&w->table);
  other[0] = 1;
  old[0] = 2; //! after replace_keys()
}
""",
    "a function that returns what it freed": """
char* f(rws_writer* w) {
  char* p = w->buffer;
  free(w->buffer);
  w->buffer = NULL;
  return p; //! returns a pointer into rws_writer.buffer
}
""",
    "two buffers that change places": """
RWS_SWAPS(w->scratch, w->aside) static void swap(rws_writer* w) {
  char* p = w->scratch;
  w->scratch = w->aside;
  w->aside = p;
}
void f(rws_writer* w) {
  char* p = scratch(w, 8);
  swap(w);
  scratch(w, 9);
  swap(w);
  p[0] = 1;
  scratch(w, 9);
  p[0] = 1; //! rws_writer.scratch
}
void g(rws_writer* w, int apart) {
  char* p = scratch(w, 8);
  if (apart)
    swap(w);
  scratch(w, 9);
  if (apart)
    swap(w);
  p[0] = 1; //! rws_writer.scratch
}
""",
    "fields that point into what others own": """
void f(table* t) {
  int* id = t->ids;
  grow_table(t);
  id[0] = 1; //! table.keys
  t->ids[0] = 1;
}
void g(rws_writer* w) {
  w->note = w->buffer; //! rws_writer.note keeps a pointer into rws_writer.buffer
}
static void remember(rws_writer* w, char* p) { w->note = p; }
void h(rws_writer* w) {
  remember(w, w->buffer); //! remember() leaves a pointer into rws_writer.buffer in rws_writer.note
}
""",
    "arrays in the same memory as their struct": """
typedef struct plan { int n; int* values RWS_POINTS_INSIDE; } plan;
static plan* plan_at(void* space) {
  plan* p = space;
  p->values = (int*) (p + 1);
  return p;
}
void f(rws_writer* w) {
  plan* p = plan_at(scratch(w, 64));
  int* values = p->values;
  values[0] = 1;
  scratch(w, 65);
  values[0] = 1; //! rws_writer.scratch
}
""",
    "an address that is only compared": """
bool f(rws_writer* w, const char* data) {
  bool same = w->last == data;
  w->last = scratch(w, 8);
  return same;
}
char g(rws_writer* w) {
  return *w->last; //! only an address to compare
}
""",
    "what a function gives is the caller's": """
RWS_GIVES static char* hold(rws_writer* w) { return w->buffer; }
void f(rws_writer* w) {
  char* p = hold(w);
  free(w->buffer);
  w->buffer = NULL;
  p[0] = 1;
}
""",
    "memory that is filled again where it is": """
RWS_MOVES(r->buffer) static void fill(rws_reader* r) { memmove(r->buffer, r->cur, 4); r->cur = r->buffer; }
char f(rws_reader* r) {
  const char* p = r->cur;
  fill(r);
  return *p; //! rws_reader.buffer, taken on line 4, after fill()
}
char g(rws_reader* r) {
  rws_reader inner = { 0 };
  const char* p = r->cur;
  fill(&inner);
  return *p;
}
""",
    "a struct that a function starts over": """
typedef struct work { char* a; char* b; } work;
static void lay_out(work* k, rws_writer* w) {
  *k = (work) { 0 };
  k->a = scratch(w, 8);
}
void f(rws_writer* w) {
  work k;
  lay_out(&k, w);
  scratch(w, 9);
  lay_out(&k, w);
  k.a[0] = 1;
  scratch(w, 9);
  k.a[0] = 1; //! rws_writer.scratch
}
""",
    "R code while something is lent": """
void f(rws_writer* w, SEXP x) {
  Rf_eval(x, x);
  lend(w, x);
  CAR(x);
  Rf_eval(x, x); //! runs R code through Rf_eval
  settle(w);
  Rf_eval(x, x);
}
void g(rws_writer* w, SEXP x, int careful) {
  lend(w, x);
  if (careful)
    settle(w);
  Rf_eval(x, x); //! runs R code through Rf_eval
}
""",
    "R code further down": """
static void deeper(SEXP x) {
  Rf_eval(x, x); //! runs R code through Rf_eval
}
void f(rws_writer* w, SEXP x) { lend(w, x); deeper(x); }
void g(SEXP x) { deeper(x); }
""",
    "what is lent to a reader is no concern of a writer": """
typedef struct histories { const void* data; } histories;
typedef struct holder { rws_reader reader; histories histories; } holder;
RWS_LENDS_TO(h) static void remember(histories* h, const void* data) { h->data = data; }
static void read(rws_reader* r, SEXP x) { Rf_eval(x, x); r->blocks = 1; }
void f(rws_reader* r, SEXP x) { read(r, x); }
""",
    "an error does not return": """
__attribute__((noreturn)) static void fail(SEXP x) { Rf_eval(x, x); abort(); }
void f(rws_writer* w, SEXP x, int bad) {
  lend(w, x);
  if (bad)
    fail(x);
}
""",
    "R runs what it is handed, in order": """
typedef struct call { rws_writer writer; SEXP x; } call;
static SEXP body(void* data) { call* c = data; lend(&c->writer, c->x); return c->x; }
static void cleanup(void* data, int jump) { call* c = data; settle(&c->writer); }
static void nothing(void* data, int jump) { }
void f(call* c) {
  R_UnwindProtect(body, c, cleanup, c, NULL);
  Rf_eval(c->x, c->x);
  R_UnwindProtect(body, c, nothing, c, NULL);
  Rf_eval(c->x, c->x); //! runs R code through Rf_eval
}
""",
    "a function that a struct has": """
typedef struct job { SEXP (*run)(rws_writer*, SEXP); } job;
static SEXP one(rws_writer* w, SEXP x) {
  return Rf_eval(x, x); //! runs R code through Rf_eval
}
static SEXP unrelated(rws_writer* w, SEXP x) { return Rf_eval(x, x); }
SEXP (*volatile elsewhere)(rws_writer*, SEXP) = unrelated;
SEXP f(rws_writer* w, SEXP x) {
  job j = { one };
  lend(w, x);
  return j.run(w, x);
}
""",
    "an object that may be ALTREP": """
void f(rws_writer* w, SEXP x) {
  XLENGTH(x);
  lend(w, x);
  XLENGTH(x); //! asked through XLENGTH()
  if (!ALTREP(x))
    XLENGTH(x);
  settle(w);
  XLENGTH(x);
}
""",
    "a writer that is readied for one": """
static void ready(rws_writer* w, SEXP x) {
  if (ALTREP(x))
    settle(w);
}
void f(rws_writer* w, SEXP x, SEXP y) {
  lend(w, x);
  ready(w, x);
  XLENGTH(x);
  XLENGTH(y); //! asked through XLENGTH()
  lend(w, x);
  XLENGTH(x); //! asked through XLENGTH()
}
""",
    "objects that cannot be, and what comes of them": """
void f(rws_writer* w, SEXP x, SEXP y) {
  SEXP made = PROTECT(Rf_allocVector(13, 2));
  SEXP none = R_NilValue;
  lend(w, x);
  XLENGTH(made);
  XLENGTH(none);
  if (TYPEOF(x) == 9)
    XLENGTH(x);
  switch (TYPEOF(y)) {
  case 1:
  case 4:
    XLENGTH(y);
    break;
  case 13:
    XLENGTH(y); //! asked through XLENGTH()
    break;
  }
}
""",
    "a function that finds out": """
static bool ordinary(SEXP x) { return TYPEOF(x) == 13 && !ALTREP(x) && !rws_r.any_attrib(x); }
static SEXP inside(SEXP x) {
  if (!ALTREP(x))
    return x;
  SEXP data = R_altrep_data1(x);
  if (ALTREP(data))
    return NULL;
  return R_altrep_data1(x);
}
void f(rws_writer* w, SEXP x, SEXP y) {
  lend(w, x);
  if (ordinary(x))
    XLENGTH(x);
  SEXP data = inside(y);
  if (data != NULL)
    XLENGTH(data);
  XLENGTH(y); //! asked through XLENGTH()
}
""",
    "a function that asks what it is handed": """
static long long size(SEXP x) { return XLENGTH(x); }
static long long sizes(SEXP x) { return size(x) + 1; }
void f(rws_writer* w, SEXP x) { //! what a caller gives f() may be an ALTREP object
  lend(w, x);
  sizes(x);
  sizes(CAR(x)); //! hands over what may be an ALTREP object
  if (!ALTREP(x))
    sizes(x);
}
""",
    "the strings of a vector": """
static long long first(const SEXP* strings) { return XLENGTH(strings[0]); }
void f(rws_writer* w, SEXP x, const SEXP* items) { //! what a caller gives f() may be an ALTREP object
  const SEXP* strings = STRING_PTR_RO(x);
  lend(w, x);
  first(strings);
  first(strings + 1);
  first(items);
}
""",
    "a variable that is given something else": """
void f(rws_writer* w, SEXP x, SEXP y, int n) {
  SEXP at = NULL;
  lend(w, x);
  if (n)
    at = y;
  if (at != NULL)
    XLENGTH(at); //! asked through XLENGTH()
  for (int i = 0; i < n; i++) {
    SEXP z = STRING_ELT(R_NilValue, i);
    XLENGTH(z);
  }
  SEXP same = x;
  if (ALTREP(x))
    return;
  XLENGTH(same);
}
""",
    "a list that is asked again after something is lent": """
static void note(rws_writer* w, SEXP x) { lend(w, x); }
void f(rws_writer* w, SEXP list, int again) {
  SEXP x = CAR(list);
  lend(w, x);
  if (ALTREP(x))
    settle(w);
  for (int i = 0; i < XLENGTH(x); i++) //! asked through XLENGTH()
    note(w, STRING_ELT(x, i)); //! asked through STRING_ELT()
  for (int i = 0;; i++) {
    if (ALTREP(x))
      settle(w);
    if (i >= XLENGTH(x))
      break;
    note(w, STRING_ELT(x, i));
  }
}
""",
    "a struct that R fills in": """
void f(rws_writer* w, SEXP x) {
  struct binding b = { R_NilValue };
  lend(w, x);
  XLENGTH(b.value);
  rws_r.describe_binding(x, x, &b);
  XLENGTH(b.value); //! asked through XLENGTH()
}
""",
    "fields that never have one": """
typedef struct plan { SEXP names RWS_PLAIN; const SEXP* strings RWS_PLAIN; } plan;
void f(rws_writer* w, plan* p, SEXP x, SEXP y) {
  lend(w, x);
  XLENGTH(p->names);
  XLENGTH(p->strings[2]);
  if (!ALTREP(x))
    p->names = x;
  p->names = y; //! kept in plan.names, which is marked RWS_PLAIN
  p->strings = STRING_PTR_RO(R_NilValue);
}
RWS_PLAIN static SEXP given(SEXP x) { return ALTREP(x) ? NULL : x; }
RWS_PLAIN static SEXP wrong(SEXP x) {
  return CAR(x); //! returned by wrong(), which is marked RWS_PLAIN
}
void g(rws_writer* w, SEXP x) { lend(w, x); XLENGTH(given(x)); wrong(R_NilValue); }
""",
    "what one object asks another": """
void f(rws_writer* w, SEXP x, SEXP y, SEXP env) {
  lend(w, x);
  SEXP data = R_altrep_data1(x);
  if (ALTREP(data))
    return;
  RWS_ASKS_ONLY(x, data, "a wrapper asks what is in it");
  XLENGTH(x);
  RWS_ASKS_ONLY(y, R_altrep_data1(y), "a wrapper too"); //! nothing here needs to be trusted
  XLENGTH(y); //! asked through XLENGTH()
  R_IsPackageEnv(env); //! asked through R_IsPackageEnv()
  if (!rws_r.any_attrib(env))
    R_IsPackageEnv(env);
  RWS_ATTRIBUTES_ASK(env, R_NilValue, "it has no name");
  R_IsPackageEnv(env);
}
""",
    "what the checker has to know, or is told": """
void f(rws_writer* w, SEXP x, SEXP y, const SEXP* items) {
  lend(w, x);
  RWS_KNOWN_PLAIN(x); //! said to be known not to be
  RWS_KNOWN_PLAIN(STRING_ELT(R_NilValue, 0));
  RWS_TRUSTED_PLAIN(y, "the caller says so");
  RWS_KNOWN_PLAIN(y);
  RWS_TRUSTED_PLAIN(items, "all of them");
  XLENGTH(items[3]);
  RWS_TRUSTED_PLAIN(y, "again"); //! nothing here needs to be trusted
}
""",
    "what is trusted, and what need not be": """
void f(rws_writer* w, SEXP x) {
  lend(w, x);
  RWS_TRUSTED("x is a constant");
  Rf_eval(x, x);
  Rf_eval(x, x); //! runs R code through Rf_eval
}
void g(SEXP x) {
  RWS_TRUSTED("nothing is lent"); //! nothing here needs to be trusted: "nothing is lent"
  Rf_eval(x, x);
}
void h(rws_writer* w) {
  char* p = scratch(w, 8);
  scratch(w, 4);
  RWS_TRUSTED("a smaller one does not move it");
  p[0] = 1;
}
""",
    "what the checker has not been told": """
void f(SEXP x) {
  rws_r.r_R_novelty(x); //! calls R's R_novelty, whose effects are not listed
}
typedef struct loose { char* bytes; } loose;
void g(loose* l) {
  free(l->bytes); //! frees loose.bytes, which is not marked RWS_OWNED
}
typedef struct hook { int (*call)(int, double, int); } hook;
int h(hook* k) {
  return k->call(1, 2, 3); //! calls through a pointer that nothing was found for
}
typedef struct idle { char* bytes RWS_OWNED; } idle;
char i(idle* x) { return x->bytes[0]; }
""",
    "what it cannot read": """
char* f(size_t at) {
  char* p = (char*) at; //! f() has what this does not read: inttoptr
  __asm__ volatile("" : : "r" (p)); //! f() has what this does not read: call void asm
  __asm__ volatile("" : : "r" (at));
  return __atomic_exchange_n(&p, NULL, __ATOMIC_SEQ_CST); //! f() has what this does not read: atomicrmw xchg
}
""",
    "a function of no one's": """
void novelty(char* p, int n);
void count(int n);
void f(rws_writer* w) {
  char* p = scratch(w, 8);
  count(p[0]);
  novelty(p, 8); //! calls novelty(), which is neither of the library nor listed
  memset(p, 0, 8);
}
""",
    "a small struct that is handed over whole": """
typedef struct pair { char* first; char* second; } pair;
typedef struct only { char* it; } only;
static pair both(rws_writer* w) { return (pair) { scratch(w, 8), w->aside }; }
static only one(rws_writer* w) { return (only) { scratch(w, 8) }; }
static char take(pair p, only q) { return p.first[0] + q.it[0]; }
void f(rws_writer* w) {
  pair p = both(w);
  p.first[0] = p.second[0] = 1;
  only q = one(w); // the first has moved
  q.it[0] = 1;
  p.first[0] = 1; //! writes through a pointer into rws_writer.scratch
}
char g(rws_writer* w) {
  pair p = both(w);
  only q = { w->aside };
  return take(p, q);
}
""",
    "a pointer that is out of date, in a struct that is passed on": """
typedef struct view { const char* bytes; size_t n; } view;
static char first(const view* v) { return v->bytes[0]; }
static char through(const view* v) { return v->n ? first(v) : 0; }
static size_t length(const view* v) { return v->n; }
static char fresh(view* v, rws_writer* w) { v->bytes = scratch(w, 8); return v->bytes[0]; }
static char moves(const view* v, rws_writer* w) { scratch(w, 9); return v->bytes[0]; }
char f(rws_writer* w) {
  view v = { scratch(w, 8), 8 };
  through(&v);
  moves(&v, w); //! passes to moves(), which uses it, a pointer into rws_writer.scratch
  length(&v);
  first(&v); //! passes to first(), which uses it, a pointer into rws_writer.scratch
  through(&v); //! passes to through(), which uses it, a pointer into rws_writer.scratch
  fresh(&v, w);
  return first(&v);
}
""",
    "a slice returned through a local layout and kept by the caller": """
typedef struct layout { char* base; char* other; } layout;
typedef struct view { char* data; } view;
static char* slice(const layout* l) { return l->base + 1; }
static char* carve(const layout* l) { return slice(l); }
static void divide(view* v, char* base, char* other) {
  layout l = { base, other };
  v->data = carve(&l);
}
void f(rws_writer* w) {
  view v;
  divide(&v, scratch(w, 8), w->aside);
  free(w->aside);
  v.data[0] = 1;
  scratch(w, 9);
  v.data[0] = 2; //! writes through a pointer into rws_writer.scratch
}
""",
    "a pointer that is out of date once the function that gave it is done": """
typedef struct view { const char* bytes; size_t n; } view;
static void late(view* v, rws_writer* w) { v->bytes = scratch(w, 8); scratch(w, 9); }
static void kept(view* v, rws_writer* w, const char* p) { v->bytes = p; scratch(w, 9); }
static void again(view* v, rws_writer* w) { late(v, w); v->bytes = scratch(w, 8); }
static const char* same(rws_writer* w, const char* p) { scratch(w, 9); return p; }
char f(rws_writer* w) {
  view v;
  again(&v, w);
  char c = v.bytes[0];
  late(&v, w);
  c += v.bytes[0]; //! reads through a pointer into rws_writer.scratch
  kept(&v, w, w->aside);
  c += v.bytes[0];
  kept(&v, w, scratch(w, 8));
  c += v.bytes[0]; //! reads through a pointer into rws_writer.scratch
  return c + *same(w, w->aside) + *same(w, scratch(w, 8)); //! reads through a pointer into rws_writer.scratch
}
""",
    "a call that is trusted to free nothing in use": """
static void maybe(rws_writer* w, int grow) { if (grow) scratch(w, 9); }
void f(rws_writer* w) {
  char* p = scratch(w, 8);
  RWS_TRUSTED("it only grows if told to");
  maybe(w, 0);
  p[0] = 1;
  maybe(w, 1);
  p[0] = 1; //! writes through a pointer into rws_writer.scratch
}
void g(rws_writer* w) {
  RWS_TRUSTED("nothing is in use"); //! nothing here needs to be trusted
  maybe(w, 0);
}
char h(rws_writer* w) {
  RWS_TRUSTED("the same, of a statement with braces in it");
  struct { char* p; int n; } v = {
    scratch(w, 8),
    (maybe(w, 0), 1)
  };
  return v.p[0];
}
""",
    "what was settled is tested again": """
static bool runs(SEXP x) { return TYPEOF(x) == 4; }
void f(rws_writer* w, SEXP x) {
  lend(w, x);
  bool code = runs(x);
  if (code)
    settle(w);
  if (!code) {
    Rf_eval(x, x); //! runs R code through Rf_eval
  } else {
    Rf_eval(x, x);
  }
  code = runs(x);
  if (code)
    Rf_eval(x, x); //! runs R code through Rf_eval
}
""",
    "notes on what is not there": """
typedef struct stray { char* bytes RWS_OWNED; int* at RWS_POINTS_INTO(missing); } stray;
RWS_OWNED static void f(stray* s) { free(s->bytes); s->at[0] = 1; }
void g(stray* s) { f(s); }
""",
}

# what is reported of no line of the case
ANYWHERE = {
    "what the checker has not been told": ["idle.bytes is marked RWS_OWNED, but nothing frees it"],
    "notes on what is not there": ["the note 'owned' on f is none for a function", "stray.at is said to point into stray.missing, which there is none of"],
}


def run(case):
    name, code = case
    root = Path(__file__).resolve().parent.parent
    with TemporaryDirectory() as directory:
        prelude = Path(directory) / "prelude.h"
        prelude.write_text(PRELUDE, encoding="utf-8")
        source = Path(directory) / "case.c"
        source.write_text(code, encoding="utf-8")
        effects = read_effects(root / "tools" / "borrows-r.txt")
        flags = ["-std=gnu99", f"-I{root / 'src'}", "-include", str(prelude), *os.environ.get("BORROWS_FLAGS", "").split()]
        reports = check([source], flags, effects, os.environ.get("CLANG", "clang"))
    expected = {i: line.split("//!", 1)[1].strip() for i, line in enumerate(code.split("\n"), 1) if "//!" in line}
    problems, met, anywhere = [], set(), list(ANYWHERE.get(name, ()))
    for file, line, message in reports:
        if file == "case.c" and line in expected and expected[line] in message:
            met.add(line)
        elif any(text in message for text in anywhere):
            anywhere = [text for text in anywhere if text not in message]
        else:
            problems.append(f"{file}:{line}: not expected: {message}")
    problems += [f"case.c:{line}: missing: {text}" for line, text in expected.items() if line not in met]
    problems += [f"missing: {text}" for text in anywhere]
    return name, problems


def main():
    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for name, problems in pool.map(run, CASES.items()):
            if problems:
                failed += 1
                print(f"FAILED: {name}")
                for problem in problems:
                    print(f"  {problem}")
    print(f"{len(CASES) - failed} of {len(CASES)} cases as expected")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
