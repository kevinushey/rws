"""Tests of bounds.py and its provers. Run from the repository root, with
clang on PATH.

Each case has one or more C sources. Only lines that end in '//!' should be
reported. Then each test that was put in is made one that can fail. All
have to be reported, since a missing one would be "proved" only because
the checker takes it that nothing comes there. CLANG can name another clang.
"""

import argparse
import functools
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

import bounds
import bounds_proof

PRELUDE = """
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "rws-bounds.h"
extern void sink(void*);
"""

CASES = {
    "what clang proves, and what nothing can": """
typedef struct buf { size_t n; double* data RWS_HAS(n); uint8_t fixed[16]; unsigned bits RWS_AT_MOST(16); } buf;
double ok1(const buf* b) { double t = 0; for (size_t i = 0; i < b->n; i++) t += b->data[i]; return t; }
double bad1(const buf* b) { double t = 0; for (size_t i = 0; i <= b->n; i++) t += b->data[i]; return t; } //!
int ok2(buf* b, unsigned i) { return i < 16 ? b->fixed[i] : 0; }
int bad2(buf* b, unsigned i) { return i <= 16 ? b->fixed[i] : 0; } //!
int bad3(buf* b, int i) { return i < 16 ? b->fixed[i] : 0; } //!
int ok3(const buf* b) { int t = 0; for (unsigned i = 0; i < b->bits; i++) t += b->fixed[i]; return t; }
void ok4(size_t n) { char* p = malloc(n); if (p && n > 3) p[3] = 1; free(p); }
void bad4(size_t n) { char* p = malloc(n); if (p) p[3] = 1; free(p); } //!
static void fill(char* p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = 0; }
void ok5(void) { char a[32]; fill(a, sizeof(a)); sink(a); }
static void over(char* p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = 0; } //!
void bad5(void) { char a[32]; over(a, 33); sink(a); }
void ok6(void) { char a[32]; memset(a, 0, sizeof(a)); memcpy(a + 8, a, 8); sink(a); }
void bad6(size_t n) { char a[32]; if (n > 32) return; memset(a + 1, 0, n); sink(a); } //!
void bad7(const char* p) { sink((void*) (size_t) p[1]); } //!
static const int table[4] = { 1, 2, 3, 4 };
int ok8(unsigned i) { return table[i & 3]; }
int bad8(unsigned i) { return table[i & 7]; } //!
int ok9(buf* b) { return b->fixed[0]; }
int bad9(buf* b, size_t i) { return b[i].fixed[0]; } //!
int bad10(void) { int a[4] = { 0 }; int* p = a; for (int i = 0; i < 5; i++) p++; return *p; } //!
int ok11(const uint8_t* p, unsigned k) { uint8_t a[8]; if (k >= 8) return 0; memset(a, 1, 8); return a[k]; }
RWS_TAKES(p, n) int ok12(const int* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i++) t += p[i]; return t; }
RWS_TAKES(p, n) int bad12(const int* p, size_t n) { return p[n]; } //!
int bad13(int i) { int a[4] = { 0 }; if (i > 3) return 0; return a[i]; } //!
int bad14(const buf* b, size_t i) { if (i + 1 > b->n) return 0; return (int) b->data[i]; } //!
""",
    "the loops that the library has": """
RWS_TAKES(p, rows*columns) double m(const double* p, size_t rows, size_t columns) { double t = 0;
  for (size_t j = 0; j < columns; j++) for (size_t i = 0; i < rows; i++) t += p[j * rows + i]; return t; }
RWS_TAKES(p, n) double u(const double* p, size_t n) { size_t i = 0; double t = 0;
  for (; i + 4 <= n; i += 4) t += p[i] + p[i + 3]; return t; }
RWS_TAKES(p, n*width) void w(uint8_t* p, size_t n, unsigned width) { for (size_t i = 0; i < n; i++) memset(p + i * width, 0, width); }
RWS_TAKES(p, n) double e(const double* p, size_t n) { const double* end = p + n; double t = 0; for (; p != end; p++) t += *p; return t; }
""",
    "what the notes say": """
typedef struct in { const uint8_t* cur RWS_UNTIL(end); const uint8_t* end; size_t room; uint8_t* work RWS_HAS(room); unsigned bits RWS_AT_MOST(32); } in;
RWS_TAKES(p, n) int sum(const int* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i++) t += p[i]; return t; }
int c1(void) { int a[4] = { 0 }; return sum(a, 4); }
int c2(void) { int a[4] = { 0 }; return sum(a, 5); } //!
int c3(const int* p, size_t n) { return sum(p, n); } //!
RWS_TAKES(p, 2 * n) int c4(const int* p, size_t n) { return sum(p + n, n); }
RWS_TAKES(p, 2 * n) int c5(const int* p, size_t n) { return sum(p + n, n + 1); } //!
RWS_ENSURES_IF_TRUE(r->end - r->cur >= n) bool fill(in* r, size_t n) { return n <= (size_t) (r->end - r->cur); }
RWS_ENSURES_IF_TRUE(r->end - r->cur >= n) bool lies(in* r, size_t n) { return n <= (size_t) (r->end - r->cur) + 1; } //!
int c6(in* r) { return fill(r, 3) ? r->cur[2] : 0; }
int c7(in* r) { return fill(r, 3) ? r->cur[3] : 0; } //!
void c8(in* r) { if (r->cur != r->end) r->cur++; }
void c9(in* r) { r->cur++; } //!
void c10(in* r, size_t n) { uint8_t* p = malloc(n); r->room = n; r->work = p; }
void c11(in* r, size_t n) { uint8_t* p = malloc(n); r->room = n + 1; r->work = p; } //!
void c12(in* r, unsigned b) { if (b <= 32) r->bits = b; }
void c13(in* r, unsigned b) { r->bits = b; } //!
void c14(in* r) { if (r->room > 2) r->room -= 2; }
void c15(in* r) { r->room += 2; } //!
RWS_RETURNS(4 * n) uint8_t* make(size_t n) { return n < 1000 ? malloc(4 * n) : NULL; }
RWS_RETURNS(4 * n) uint8_t* fake(size_t n) { return n < 1000 ? malloc(3 * n) : NULL; } //!
void c16(size_t n) { uint8_t* p = make(n); if (p && n) p[3] = 1; }
void c17(size_t n) { uint8_t* p = make(n); if (p && n) p[4] = 1; } //!
RWS_TAKES(p, n) void c18(in* r, const uint8_t* p, size_t n) { r->cur = p; r->end = p + n; }
RWS_TAKES(p, n) void c19(in* r, const uint8_t* p, size_t n) { r->cur = p; r->end = p + n + 1; } //!
void c20(in* r) { int s = 0; for (unsigned i = 0; i < r->bits; i++) s++; uint8_t a[32]; memset(a, 0, r->bits); r->work[0] = a[0]; } //!
""",
    "a struct that a call leaves as it is": """
typedef struct room { size_t n RWS_FIXED; uint8_t* at RWS_HAS(n); size_t used; } room;
typedef struct head { size_t size RWS_AT_MOST(64); } head;
void other(uint8_t* p);
void change(room* r);
int f1(room* r) { if (r->n < 4) return 0; change(r); return r->at ? r->at[3] : 0; }
int f2(room* r) { if (r->n < 4) return 0; change(r); return r->at ? r->at[4] : 0; } //!
void f3(room* r) { r->n = 2; } //!
RWS_TAKES(p, 8) int f4(room* r, uint8_t* p) { if (r->used >= 8) return 0; other(p); return p[r->used]; }
RWS_TAKES(p, 8) int f5(room* r, uint8_t* p) { if (r->used >= 8) return 0; change(r); return p[r->used]; } //!
RWS_TAKES(p, 64) RWS_STEADY(h) void f6(room* r, const head* h, uint8_t* p) { change(r); memset(p, 0, h->size); }
RWS_TAKES(p, 64) void f7(room* r, const head* h, uint8_t* p) { change(r); memset(p, 1, h->size + 1); } //!
int f8(size_t n) { room r; if (n < 4) return 0; r.n = n; r.at = malloc(n); other(r.at); return r.at ? r.at[3] : 0; }
int f9(size_t n) { room r; r.used = 9; other(NULL); int a[4] = { 0 }; return n < 5 ? a[n] : (int) r.used; } //!
""",
    "a field fixed once it has been set": """
typedef struct space { size_t room RWS_FIXED; size_t extra RWS_FIXED; uint8_t* data RWS_HAS(room); } space;
RWS_INITIALIZES(s, room) RWS_ENSURES(s->room == 8)
void start(space* s) { s->room = 8; s->data = malloc(8); }
RWS_INITIALIZES(s, room)
void short_space(space* s) { s->room = 8;
  s->data = malloc(7); } //!
void overwrite(space* s) { s->room = 8; s->data = NULL; } //!
RWS_INITIALIZES(s, room)
void twice(space* s) { s->room = 8; s->data = NULL;
  s->room = 4; } //!
RWS_INITIALIZES(s, room) void other_field(space* s) { s->extra = 1; } //!
RWS_INITIALIZES(s, room) void other_object(space* s, space* t) { t->room = 8; t->data = NULL; } //!
void changed(space* s);
void kept(space* s) { if (s->room != 8) return; changed(s); RWS_BOUND(s->room == 8); }
RWS_INITIALIZES(s, room) void forward(space* s) { start(s); RWS_BOUND(s->room == 8); }
RWS_REQUIRES(s->room == 0) void undeclared(space* s) { start(s); } //!
void fresh(void) { space s = { 0 }; start(&s); RWS_BOUND(s.room == 8); }
void again(void) { space s = { 0 }; start(&s); start(&s); } //!
static space make_space(void) { space s = { 0 }; start(&s); return s; }
void returned(void) { space s = make_space(); RWS_BOUND(s.room == 8); }
void wrong_return(void) { space s = make_space(); RWS_BOUND(s.room == 0); } //!
""",
    "functions of the same name in different sources": {
        "first.c": """
typedef struct counter { unsigned used RWS_AT_MOST(8); } counter;
static __attribute__((noinline)) void reset(counter* p) { p->used = 0; }
void changed(counter* p) { if (p->used == 1) { reset(p); RWS_BOUND(p->used == 1); } } //!
RWS_REQUIRES(n == 1) static unsigned scale(unsigned n) { return n; }
unsigned one(void) { return scale(1); }
unsigned wrong(void) { return scale(2); } //!
RWS_REQUIRES(n == 3) unsigned shared(unsigned n) { return n; }
""",
        "second.c": """
static __attribute__((noinline)) unsigned reset(const unsigned* p) { return *p; }
unsigned read_value(const unsigned* p) { return reset(p); }
static unsigned scale(unsigned n) { return 2 * n; }
unsigned two(void) { return scale(2); }
extern unsigned shared(unsigned n);
unsigned three(void) { return shared(3); }
unsigned four(void) { return shared(4); } //!
""",
    },
    "paired assignments have to be to the same struct": """
typedef struct span { size_t n; size_t used; uint8_t* data RWS_HAS(n); } span;
typedef struct window { size_t limit; size_t used RWS_AT_MOST(limit); } window;
typedef struct input { const uint8_t* cur RWS_UNTIL(end); const uint8_t* end; } input;
void first(window* a, window* b) { a->limit = 0; b->used = 0; } //!
void second(window* a, span* b) { a->limit = 0; b->used = 0; } //!
void together(window* a) { window* alias = a; a->limit = 0; alias->used = 0; }
void grow(span* a, span* b) { a->n += 1; b->data = NULL; } //!
void advance(input* a, input* b) { a->cur++; b->end = b->cur; } //!
""",
    "what clang writes that is easy to misread": """
typedef struct pair { int a; int b; } pair;
int g1(unsigned i) { pair few[3]; pair* p = i < 3 ? (few[i].a = 1, few) : NULL; return p ? p[0].a : 0; }
int g2(unsigned i) { pair few[3]; pair* p = i < 3 ? (few[i].a = 1, few) : NULL; return p ? p[i + 1].a : 0; } //!
extern inline __attribute__((gnu_inline, always_inline)) int twice(int x) { return 2 * x; }
int g3(int x) { return twice(x); }
RWS_TAKES(p, n) int g4(const int* p, size_t n, size_t i) { if (__builtin_expect(i >= n, 0)) return 0; return p[i]; }
RWS_TAKES(p, n * k) int g5(const int* p, size_t n, size_t k, size_t i) { if (__builtin_expect(i > n * k, 0)) return 0; return p[i]; } //!
""",
    "what takes more than one fact": """
typedef struct in { const uint8_t* cur RWS_UNTIL(end); const uint8_t* end; } in;
RWS_ENSURES_IF_TRUE(r->end - r->cur >= n) bool fill(in* r, size_t n) { return n <= (size_t) (r->end - r->cur); }
RWS_REQUIRES(n >= 1) int h1(in* r, size_t n) { return fill(r, n) ? r->cur[0] : 0; }
RWS_REQUIRES(n >= 1) int h2(in* r, size_t n) { return fill(r, n) ? r->cur[1] : 0; } //!
RWS_TAKES(p, n) RWS_REQUIRES(kind == 0 || n >= used + 8) void h3(uint8_t* p, size_t n, size_t used, unsigned kind) { switch (kind) { case 2: sink(p); break; case 7: case 8: memset(p + used, 0, 8); break; case 9: sink(NULL); } }
RWS_TAKES(p, n) RWS_REQUIRES(kind == 7 || n >= used + 8) void h4(uint8_t* p, size_t n, size_t used, unsigned kind) { switch (kind) { case 2: sink(p); break; case 7: case 8: memset(p + used, 0, 8); break; case 9: sink(NULL); } } //!
""",
    "each element of an array, and what a call only reads": """
typedef struct in { const uint8_t* cur RWS_UNTIL(end); const uint8_t* end; size_t room; uint8_t* work RWS_HAS(room); } in;
typedef struct block { size_t size RWS_AT_MOST(64); uint8_t kind; size_t packed; } block;
void change(in* r);
void header(block* b);
RWS_TAKES(p, n) __attribute__((noinline)) void dump(const in* r, uint8_t* p, size_t n) { memset(p, (int) r->room, n); sink(p); }
RWS_TAKES(p, 2 * n) void i1(uint16_t* p, size_t n, uint8_t* to, const uint8_t* from) { uint8_t a[64]; uint16_t* at = p; RWS_EACH_BELOW(at, 64); for (size_t i = 0; i < n; i++) if (i < 64) at[i] = (uint16_t) i; for (size_t i = 0; i < n; i++) a[at[i]] = 1; sink(a); }
RWS_TAKES(p, 2 * n) void i2(uint16_t* p, size_t n) { uint8_t a[63]; uint16_t* at = p; RWS_EACH_BELOW(at, 64); for (size_t i = 0; i < n; i++) a[at[i]] = 1; sink(a); } //!
RWS_TAKES(p, 2 * n) void i3(uint16_t* p, size_t n) { uint16_t* at = p; RWS_EACH_BELOW(at, 64); for (size_t i = 0; i < n; i++) if (i <= 64) at[i] = (uint16_t) i; } //!
RWS_TAKES(p, 2 * n) void i4(uint16_t* p, size_t n) { uint16_t* at = p; RWS_EACH_BELOW(at, 64); RWS_EACH_BELOW(at, 63); if (n) at[0] = 0; } //!
RWS_TAKES(p, 4) int i5(const uint8_t* p) { return p ? p[3] : 0; }
int i6(void) { return i5(NULL); }
int i7(size_t n) { return i5(malloc(n < 4 ? 4 : n)); }
int i8(size_t n) { return i5(malloc(n)); } //!
RWS_TAKES(p, 64) RWS_STEADY(b) void i9(in* r, const block* b, uint8_t* p) { size_t n = b->packed; change(r); if (b->packed == n && n <= 64) memset(p, b->kind, b->packed); }
RWS_TAKES(p, 64) RWS_STEADY(b) void i10(in* r, const block* b, uint8_t* p) { size_t n = b->packed; change(r); if (b->packed == n && n <= 65) memset(p, b->kind, b->packed); } //!
RWS_TAKES(p, 8) void i11(in* r, uint8_t* p) { if (r->end - r->cur < 3) return; dump(r, p, 8); r->cur += 3; }
RWS_TAKES(p, 8) void i12(in* r, uint8_t* p) { if (r->end - r->cur < 3) return; dump(r, p, 8); r->cur += 4; } //!
void i13(in* r) { if (r->end - r->cur < 3) return; change(r); r->cur += 3; } //!
void i14(void) { uint8_t a[64]; block b; header(&b); size_t n = b.size; header(&b); memset(a, 0, n); sink(a); }
void i15(void) { uint8_t a[63]; block b; header(&b); size_t n = b.size; header(&b); memset(a, 0, n); sink(a); } //!
""",
    "what a block within a block takes": """
RWS_TAKES(p, n) RWS_REQUIRES(width == 4 || width == 8) void j1(uint8_t* p, size_t n, unsigned width) { for (size_t i = 0; i < n / width; i++) if (width == 8) memset(p + i * 8, 0, 8); else memset(p + i * 4, 0, 4); }
RWS_TAKES(p, n) RWS_REQUIRES(width == 4 || width == 8) void j2(uint8_t* p, size_t n, unsigned width) { for (size_t i = 0; i < n / width; i++) if (width == 4) memset(p + i * 8, 0, 8); else memset(p + i * 4, 0, 4); } //!
void j3(uint8_t* p, unsigned width) { if (width == 4 || width == 8) j1(NULL, 0, width); }
void j4(uint8_t* p, unsigned width) { if (width == 4 || width == 6) j1(NULL, 0, width); } //!
RWS_TAKES(p, n) RWS_TAKES(q, m) void j5(uint8_t* p, size_t n, const uint8_t* q, size_t m) { size_t at = 0; for (size_t i = 0; i < m; i++) { bool k = q[i] & 1; size_t size = k ? 38 : 34; if (n - at < size) return; if (k) memset(p + at, 0, 38); else memset(p + at, 1, 34); at += size; } }
RWS_TAKES(p, n) RWS_TAKES(q, m) void j6(uint8_t* p, size_t n, const uint8_t* q, size_t m) { size_t at = 0; for (size_t i = 0; i < m; i++) { bool k = q[i] & 1; size_t size = k ? 38 : 34; if (n - at < size) return; if (!k) memset(p + at, 0, 38); else memset(p + at, 1, 34); at += size; } } //!
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) RWS_REQUIRES(width == 4 || width == 8) void j7(uint8_t* p, size_t n, size_t size, unsigned width) { size_t runs = size / 4; if (size % 4 || runs > n / width / 3) return; memset(p + 2 * size, 0, runs * width); }
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) RWS_REQUIRES(width == 4 || width == 8) void j8(uint8_t* p, size_t n, size_t size, unsigned width) { size_t runs = size / 4; if (size % 4 || runs > n / width / 2) return; memset(p + 2 * size, 0, runs * width); } //!
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) void j9(uint8_t* p, size_t n, size_t size) { size_t rows = size / 4; if (size != n || size % 4) return; memset(p, 0, rows * 4); if (rows) memset(p + size - 4, 0, 4); }
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) void j10(uint8_t* p, size_t n, size_t size) { size_t rows = size / 4; if (size != n || size % 2) return; memset(p, 0, rows * 4 + size % 4); if (rows) memset(p + rows * 4, 0, 1); } //!
RWS_TAKES(p, n) RWS_TAKES(q, n) RWS_REQUIRES(stride > 0) void j11(const uint8_t* p, size_t n, unsigned stride, uint8_t* q) { size_t rows = n / stride, rest = n % stride; for (size_t j = 0; j < stride; j++) { const uint8_t* plane = p + j * rows + (j < rest ? j : rest); for (size_t i = 0; i < rows; i++) q[i * stride + j] = plane[i]; } }
RWS_TAKES(p, n) RWS_TAKES(q, n) RWS_REQUIRES(stride > 0) void j12(const uint8_t* p, size_t n, unsigned stride, uint8_t* q) { size_t rows = n / stride, rest = n % stride; for (size_t j = 0; j < stride; j++) { const uint8_t* plane = p + j * rows + (j < rest ? j : rest) + 1; for (size_t i = 0; i < rows; i++) q[i * stride + j] = plane[i]; } } //!
static bool fits(size_t size, unsigned kind, size_t room) { return kind <= 2 && (kind == 0 || size > 1) && size + 8 <= room; }
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) void j13(uint8_t* p, size_t n, size_t size, unsigned kind) { uint8_t a[3]; if (size > n || !fits(size, kind, n)) return; memset(p + size, 0, 8); a[kind] = 1; sink(a); }
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) void j14(uint8_t* p, size_t n, size_t size, unsigned kind) { uint8_t a[2]; if (size > n || !fits(size, kind, n)) return; memset(p + size, 0, 8); a[kind] = 1; sink(a); } //!
RWS_TAKES(p, n) RWS_REQUIRES(n <= 65536) void j15(uint8_t* p, size_t n, size_t size, unsigned kind) { if (size > n || !fits(size, kind, n)) return; memset(p + size, 0, 9); } //!
RWS_TAKES(p, n) RWS_TAKES(q, 6) void j16(uint8_t* p, size_t n, const uint8_t* q) { size_t total = 0; for (unsigned i = 0; i < 6; i++) { size_t size = q[i]; if (!size) continue; uint8_t* to = NULL; if (i) { if (size > n - total) return; to = p + total; total += size; } sink(to); if (to) memset(to, 0, size); } }
RWS_TAKES(p, n) RWS_TAKES(q, 6) void j17(uint8_t* p, size_t n, const uint8_t* q) { size_t total = 0; for (unsigned i = 0; i < 6; i++) { size_t size = q[i]; if (!size) continue; uint8_t* to = NULL; if (i) { if (size > n - total) return; to = p + total; } total += size; sink(to); if (to) memset(to, 0, size); } } //!
RWS_TAKES(p, n) void j18(uint8_t* p, size_t n, size_t k) { if (k < n) memset(p + 1, 0, n - k - 1); }
RWS_TAKES(p, n) void j19(uint8_t* p, size_t n, size_t k) { if (k <= n) memset(p + 1, 0, n - k - 1); } //!
RWS_TAKES(p, n) void j20(uint8_t* p, size_t n, unsigned width) { if (width == 8) for (size_t i = 0; i < n / width; i++) memset(p + i * 8, 0, 8); }
RWS_TAKES(p, n) void j21(uint8_t* p, size_t n, unsigned width) { if (width == 8) for (size_t i = 0; i < n / 8; i++) { memset(p + i * width, 0, 8); width++; } } //!
""",
    "what a statement says, and pointers in an array": """
typedef struct buf { size_t n; uint8_t* data RWS_HAS(n); } buf;
RWS_TAKES(p, n) RWS_TAKES(q, m) void s1(uint8_t* p, size_t n, const uint32_t* q, size_t m) { size_t left = n / 8; for (size_t i = 0; i < m; i++) { RWS_BOUND(RWS_ROOM(p) >= left * 8); uint32_t k = q[i]; if (k > left) return; left -= k; for (size_t j = 0; j < k; j++, p += 8) { RWS_BOUND(RWS_ROOM(p) >= (left + k - j) * 8); memset(p, 0, 8); } } }
RWS_TAKES(p, n) RWS_TAKES(q, m) void s2(uint8_t* p, size_t n, const uint32_t* q, size_t m) { size_t left = n / 8; for (size_t i = 0; i < m; i++) { RWS_BOUND(RWS_ROOM(p) >= left * 8); uint32_t k = q[i]; if (k > left) return; for (size_t j = 0; j < k; j++, p += 8) { RWS_BOUND(RWS_ROOM(p) >= (left - j) * 8); memset(p, 0, 8); } } } //!
RWS_TAKES(p, n) int s3(const uint8_t* p, size_t n) { if (n < 4) return 0; RWS_BOUND(n >= 4); return p[3]; }
RWS_TAKES(p, n) int s4(const uint8_t* p, size_t n) { RWS_BOUND(n >= 4); return p[3]; } //!
int s5(const uint8_t* p) { RWS_TRUSTED_BOUND(RWS_ROOM(p) >= 4, "a reason"); return p[3]; }
int s6(const uint8_t* p) { RWS_TRUSTED_BOUND(RWS_ROOM(p) >= 4, "a reason"); return p[4]; } //!
RWS_TAKES(p, n) int s7(const uint8_t* p, size_t n) { const uint8_t* a[3] = { NULL }; if (n < 4) return 0; a[0] = p; a[2] = p + 2; return a[0][3] + a[2][1]; }
RWS_TAKES(p, n) int s8(const uint8_t* p, size_t n) { const uint8_t* a[3] = { NULL }; if (n < 4) return 0; a[0] = p; a[2] = p + 2; return a[2][2]; } //!
RWS_TAKES(p, n) int s9(const uint8_t* p, size_t n, unsigned i) { const uint8_t* a[3] = { NULL }; if (n < 4 || i > 2) return 0; for (unsigned j = 0; j < 2; j++) a[j] = p + j; return a[i][1]; } //!
RWS_TAKES(p, n) int s10(const uint8_t* p, size_t n) { const uint8_t* a[2] = { NULL }; if (n < 4) return 0; a[1] = p; sink(a); return a[1][0]; } //!
RWS_TAKES(p, n) int s11(const uint8_t* p, size_t n, const uint8_t* const* q) { const uint8_t* a[2] = { NULL }; if (n < 4) return 0; a[1] = p; memcpy(a + 1, q, sizeof(*a)); return a[1][0]; } //!
RWS_STEADY(b) __attribute__((noinline)) void look(buf* b) { sink(b->data); }
__attribute__((noinline)) void change(buf* b) { sink(b); }
int s12(buf* b) { if (b->n < 4) return 0; look(b); return b->data[3]; }
int s13(buf* b) { if (b->n < 4) return 0; change(b); return b->data[3]; } //!
RWS_TAKES(p, n) RWS_TAKES(q, n) void s14(const uint8_t* p, size_t n, unsigned stride, uint8_t* q) { size_t at = 0; if (stride < 2) return; for (size_t j = 0; j < stride; j++) for (size_t i = j; i < n; i += stride) { RWS_TRUSTED_BOUND(!stride || at < n, "a reason"); q[i] = p[at++]; } }
RWS_TAKES(p, n) RWS_TAKES(q, n) void s15(const uint8_t* p, size_t n, unsigned stride, uint8_t* q) { size_t at = 0; for (size_t j = 0; j <= stride; j++) for (size_t i = j; i < n; i += stride) { RWS_TRUSTED_BOUND(!stride || at < n, "a reason"); q[i] = p[at++]; } } //!
""",
}


# Lines that clang writes for the library, and for none of the cases above: what the prover is to make of them.
READINGS = {
    "phi ptr [ inttoptr (i64 32 to ptr), %a ], [ null, %\"b c\" ]": ("phi", "", "ptr", (("inttoptr (i64 32 to ptr)", "a"), ("null", '"b c"'))),
}


# Keep these in IR so that clang cannot simplify away the cases we want
# to exercise. The prover should leave test 1 open in both functions.
PROOFS = {
    "a comma inside a range attribute": r"""define void @range(i64 %x) {
entry:
  %y = call i64 @llvm.umin.i64(i64 range(i64 1024, 4503599627370497) %x, i64 65536)
  %ok = icmp ugt i64 %y, 1024
  br i1 %ok, label %fail, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}""",
    # Python retains the original alternatives when a pass settles no
    # group. The unrelated branch still needs to be reported in this case.
    "alternatives when no group was settled": r"""define void @alternatives(i64 %x, i1 %other) {
entry:
  %two = icmp uge i64 %x, 2
  call void @llvm.assume(i1 %two)
  %zero = icmp eq i64 %x, 0
  %one = icmp eq i64 %x, 1
  %small = or i1 %zero, %one
  call void @llvm.assume(i1 %small)
  br i1 %other, label %fail, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}""",
}


def look(clang, path, file, notes, known, reach, prove):
    checks, left, _, bodies = bounds.test((clang, path, file, notes, known, reach, False))
    return checks, set().union(*(prove((body, left, float("inf"))) for body in bodies))


def run(case, *, prove):
    name, sources = case
    if isinstance(sources, str):
        sources = {"case.c": sources}
    root = Path(__file__).resolve().parent.parent
    clang = os.environ.get("CLANG", "clang")
    problems, wrong = [], 0
    with TemporaryDirectory() as directory:
        prelude = Path(directory) / "prelude.h"
        prelude.write_text(PRELUDE, encoding="utf-8")
        flags = ["-std=gnu99", f"-I{root / 'src'}", "-include", str(prelude)]
        paths = {}
        for file, code in sources.items():
            source = Path(directory) / file
            source.write_text(code, encoding="utf-8")
            paths[file] = str(source.with_suffix(".ll"))
            bounds.compile_source((clang, source, flags, paths[file]))
        notes, known = bounds.collect(bounds.look((path, file)) for file, path in paths.items())
        for file, path in paths.items():
            checks, left = look(clang, path, file, notes, known, False, prove)
            all_, reached = look(clang, path, file, notes, known, True, prove)
            lines = sources[file].split("\n")
            expected = {i for i, line in enumerate(lines, 1) if line.endswith("//!")}
            wrong += len(expected)
            found = {checks[i][1] for i in left if checks[i][0] == file}
            problems += [f"{file}:{i}: not reported: {lines[i - 1]}" for i in sorted(expected - found)]
            problems += [f"{file}:{i}: reported: {lines[i - 1]}" for i in sorted(found - expected)]
            for i, (where, line, _, _) in enumerate(all_):
                if i not in reached and where == file:
                    problems.append(f"{file}:{line}: taken to be never come to: {lines[line - 1]}")
    return name, problems, wrong


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    bounds.add_prover_option(parser)
    options = parser.parse_args()
    prove = bounds.make_prover(options.prover)
    failed = 0
    for line, expected in READINGS.items():
        found = bounds_proof.Proof.read(line)
        failed += found != expected
        print(f"{'ok' if found == expected else 'FAILED'}: reading {line}")
        if found != expected:
            print(f"  {found}")
    for name, body in PROOFS.items():
        found = prove((body, {1}, float("inf")))
        failed += found != {1}
        print(f"{'ok' if found == {1} else 'FAILED'}: {name}")
    with ThreadPoolExecutor(4) as pool:
        for name, problems, wrong in pool.map(functools.partial(run, prove=prove), CASES.items()):
            failed += bool(problems)
            print(f"{'FAILED' if problems else 'ok'}: {name}, {wrong} mistakes")
            for problem in problems:
                print(f"  {problem}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
