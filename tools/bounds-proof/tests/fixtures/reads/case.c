
typedef struct search { size_t first; size_t n; size_t k RWS_AT_MOST(n); size_t j RWS_AT_MOST(k); double* t RWS_HAS(n); unsigned bits RWS_WHERE(bits <= 32); size_t plain; } search;
static const uint8_t table[32];
size_t all(const search* s) { return s->n + s->k + s->j + s->bits + s->plain; }
RWS_TAKES(t, s->k) double sum(const search* s, const double* t) { return s->k ? t[s->k - 1] : 0; }
double other(const search* s) { return s->plain; }
double far(const search* s);
RWS_REQUIRES(i < s->k) double c1(const search* s, size_t i) { return s->t[i]; }
RWS_REQUIRES(i < s->j) double c2(const search* s, size_t i) { return s->t[i]; }
RWS_REQUIRES(b < s->bits) int c3(const search* s, unsigned b) { return table[b]; }
double c4(const search* s) { return sum(s, s->t); }
RWS_REQUIRES(i < s->k) double c5(const search* s, size_t i) { double x = other(s); return x + s->t[i]; }
RWS_REQUIRES(i < s->k) double c6(const search* s, size_t i) { double x = far(s); return x + s->t[i]; }
double c7(const search* s) { return other(s) + sum(s, s->t); }
double d1(const search* s, size_t i) { return s->t[i]; } //!
RWS_REQUIRES(i < s->plain) double d2(const search* s, size_t i) { return s->t[i]; } //!
RWS_REQUIRES(i <= s->k) double d3(const search* s, size_t i) { return s->t[i]; } //!
RWS_REQUIRES(b <= s->bits) int d4(const search* s, unsigned b) { return table[b]; } //!
double d5(const search* s) { return sum(s, s->t + 1); } //!
double d6(const search* s, const search* o) { return sum(s, o->t); } //!
RWS_REQUIRES(i < s->k) double d7(search* s, size_t i) { s->n = other(s); return s->t[i]; } //!
double d8(size_t n, const double* t) { search s; s.n = n; return sum(&s, t); } //!
void d9(search* s, size_t j) { s->j = j; } //!
void d10(search* s) { s->n = s->j; } //!
