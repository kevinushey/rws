"""Tests of bounds.py and bounds_proof.py. Run from the repository root, with
clang on PATH.

Each case is some C. A line that ends in '//!' has to be reported, and no
other may be. Then each test that was put in is made one that can fail, and
all have to be reported: one that is not would be "proved" only because
the checker takes it that nothing comes there. CLANG can name another clang.
"""

import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

import bounds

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
}


def look(path, reach, clang, directory):
    notes, known = bounds.look((path, "case.c"))
    checks, _, left, _ = bounds.prove((clang, path, "case.c", notes, known, reach, False))
    return checks, left


def run(case):
    name, code = case
    root = Path(__file__).resolve().parent.parent
    clang = os.environ.get("CLANG", "clang")
    with TemporaryDirectory() as directory:
        prelude = Path(directory) / "prelude.h"
        prelude.write_text(PRELUDE, encoding="utf-8")
        source = Path(directory) / "case.c"
        source.write_text(code, encoding="utf-8")
        path = os.path.join(directory, "case.ll")
        bounds.compile_source((clang, source, ["-std=gnu99", f"-I{root / 'src'}", "-include", str(prelude)], path))
        checks, left = look(path, False, clang, directory)
        all_, reached = look(path, True, clang, directory)
    lines = code.split("\n")
    expected = {i for i, line in enumerate(lines, 1) if line.endswith("//!")}
    found = {checks[i][1] for i in left if checks[i][0] == "case.c"}
    problems = [f"not reported: {lines[i - 1]}" for i in sorted(expected - found)]
    problems += [f"reported: {lines[i - 1]}" for i in sorted(found - expected)]
    problems += [f"taken to be never come to: {lines[all_[i][1] - 1]}" for i in range(len(all_)) if i not in reached and all_[i][0] == "case.c"]
    return name, problems, len(expected), len(lines) - len(expected)


def main():
    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for name, problems, wrong, _ in pool.map(run, CASES.items()):
            failed += bool(problems)
            print(f"{'FAILED' if problems else 'ok'}: {name}, {wrong} mistakes")
            for problem in problems:
                print(f"  {problem}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
