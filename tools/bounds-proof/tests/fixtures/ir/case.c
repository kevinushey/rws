
typedef struct pair { int a; int b; } pair;
int g1(unsigned i) { pair few[3]; pair* p = i < 3 ? (few[i].a = 1, few) : NULL; return p ? p[0].a : 0; }
int g2(unsigned i) { pair few[3]; pair* p = i < 3 ? (few[i].a = 1, few) : NULL; return p ? p[i + 1].a : 0; } //!
extern inline __attribute__((gnu_inline, always_inline)) int twice(int x) { return 2 * x; }
int g3(int x) { return twice(x); }
RWS_TAKES(p, n) int g4(const int* p, size_t n, size_t i) { if (__builtin_expect(i >= n, 0)) return 0; return p[i]; }
RWS_TAKES(p, n * k) int g5(const int* p, size_t n, size_t k, size_t i) { if (__builtin_expect(i > n * k, 0)) return 0; return p[i]; } //!
