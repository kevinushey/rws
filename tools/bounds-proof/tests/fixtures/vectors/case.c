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
RWS_ENSURES(XLENGTH(result) == XLENGTH(x)) SEXP x20(SEXP x) { return x; }
RWS_ENSURES(XLENGTH(result) == XLENGTH(x)) SEXP x21(SEXP x, SEXP y) { return y; } //!
int x22(SEXP x) { return last(x, INTEGER(x20(x))); }
int x23(SEXP x, SEXP y) { return last(x, INTEGER(x20(y))); } //!
extern int TYPEOF(SEXP x);
extern const void* DATAPTR_RO(SEXP x);
double t1(SEXP x) { if (TYPEOF(x) != 14 || XLENGTH(x) < 3) return 0; const double* p = DATAPTR_RO(x); return p[2]; }
double t2(SEXP x) { if (XLENGTH(x) < 3) return 0; const double* p = DATAPTR_RO(x); return p[2]; } //!
int t3(SEXP x) { if (XLENGTH(x) < 3) return 0; const uint8_t* p = DATAPTR_RO(x); return p[2]; }
int t4(SEXP x) { if (XLENGTH(x) < 3) return 0; const uint8_t* p = DATAPTR_RO(x); return p[3]; } //!
int t5(SEXP x, long i) { if (i < 0 || i >= XLENGTH(x)) return 0; if (TYPEOF(x) == 13) { const int* p = DATAPTR_RO(x); return p[i]; } return 0; }
int t6(SEXP x, long i) { if (i < 0 || i >= XLENGTH(x)) return 0; if (TYPEOF(x) == 24) { const int* p = DATAPTR_RO(x); return p[i]; } return 0; } //!
RWS_REQUIRES(TYPEOF(x) == 13) RWS_REQUIRES(n <= XLENGTH(x)) int t7(SEXP x, size_t n) { const int* p = DATAPTR_RO(x); return n ? p[n - 1] : 0; }
int t8(SEXP x) { return TYPEOF(x) == 13 && XLENGTH(x) >= 4 ? t7(x, 4) : 0; }
int t9(SEXP x) { return TYPEOF(x) == 14 && XLENGTH(x) >= 4 ? t7(x, 4) : 0; } //!
RWS_RETURNS(least) const double* t10(SEXP x, uint64_t least) { if (TYPEOF(x) != 14 || (uint64_t) XLENGTH(x) < least) return 0; return DATAPTR_RO(x); }
RWS_RETURNS(least + 1) const double* t11(SEXP x, uint64_t least) { if (TYPEOF(x) != 14 || (uint64_t) XLENGTH(x) < least) return 0; return DATAPTR_RO(x); } //!
RWS_TAKES(x, n) void t12(double* x, size_t n, SEXP y) { if (XLENGTH(y) < (long) n) return; if (TYPEOF(y) == 13) { const int* p = DATAPTR_RO(y); for (size_t i = 0; i < n; i++) x[i] = p[i]; } else if (TYPEOF(y) == 14) memcpy(x, DATAPTR_RO(y), n * sizeof(double)); }
RWS_TAKES(x, n) void t13(double* x, size_t n, SEXP y) { if (XLENGTH(y) < (long) n) return; if (TYPEOF(y) == 13) memcpy(x, DATAPTR_RO(y), n * sizeof(double)); } //!
