typedef struct SEXPREC* SEXP;
extern long XLENGTH(SEXP x);
extern int LENGTH(SEXP x);
extern int* INTEGER(SEXP x);
extern double* REAL(SEXP x);
extern SEXP other(SEXP x);
RWS_TAKES(p, XLENGTH(x)) static int last(SEXP x, const int* p) { long n = XLENGTH(x); return n ? p[n - 1] : 0; }
RWS_TAKES(p, XLENGTH(x)) int past(SEXP x, const int* p) { long n = XLENGTH(x); return p[n]; } //!
int x1(SEXP x) { return last(x, INTEGER(x)); }
int x2(SEXP x, SEXP y) { return last(x, INTEGER(y)); } //!
int x3(SEXP x) { return last(other(x), INTEGER(x)); } //!
RWS_TAKES(p, XLENGTH(x)) int x4(SEXP x, const int* p, long i) { return i >= 0 && i < XLENGTH(x) ? p[i] : 0; }
RWS_TAKES(p, XLENGTH(x)) int x5(SEXP x, SEXP y, const int* p, long i) { return i >= 0 && i < XLENGTH(y) ? p[i] : 0; } //!
RWS_REQUIRES(XLENGTH(x) >= 2) int x6(SEXP x) { return INTEGER(x)[1]; }
RWS_REQUIRES(XLENGTH(x) >= 2) int x7(SEXP x) { return INTEGER(x)[2]; } //!
int x8(SEXP x) { return XLENGTH(x) >= 2 ? x6(x) : 0; }
int x9(SEXP x) { return XLENGTH(x) >= 1 ? x6(x) : 0; } //!
RWS_TAKES(p, 2 * XLENGTH(x)) static double twice(SEXP x, const double* p) { long n = XLENGTH(x); return n ? p[2 * n - 1] : 0; }
double x10(SEXP x, SEXP y) { return XLENGTH(y) == 2 * XLENGTH(x) ? twice(x, REAL(y)) : 0; }
double x11(SEXP x, SEXP y) { return XLENGTH(y) == XLENGTH(x) ? twice(x, REAL(y)) : 0; } //!
typedef struct { SEXP names; const int* order RWS_HAS(XLENGTH(names)); } book;
int x12(const book* b, long i) { return i >= 0 && i < XLENGTH(b->names) ? b->order[i] : 0; }
int x13(const book* b, long i) { return i >= 0 && i <= XLENGTH(b->names) ? b->order[i] : 0; } //!
void x14(book* b, SEXP x) { b->names = x; b->order = INTEGER(x); }
void x15(book* b, SEXP x, SEXP y) { b->names = x; b->order = INTEGER(y); } //!
RWS_TAKES(p, TYPEOF(x)) int x16(SEXP x, const int* p) { return p[0]; } //!
RWS_ENSURES(result == XLENGTH(x)) long x17(SEXP x) { return XLENGTH(x); }
RWS_ENSURES(result == XLENGTH(x)) long x18(SEXP x) { return XLENGTH(x) + 1; } //!
int x19(SEXP x) { long n = x17(x); return n ? INTEGER(x)[n - 1] : 0; }
