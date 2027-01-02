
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
typedef struct cut { size_t n; size_t by; uint8_t* at RWS_HAS(n / by); } cut;
int c21(const cut* c) { return c->by && c->n / c->by > 3 && c->at ? c->at[3] : 0; }
int c22(const cut* c, const uint8_t* p) { if (c->by != 0) return 0; return c->at ? p[7] : 0; } //!
typedef struct span { const uint8_t* at RWS_HAS(n); size_t n; unsigned kind; unsigned width RWS_WHERE(width == 4 || width == 8); } span;
extern void take(const span*);
RWS_TAKES(p, n) void c23(const uint8_t* p, size_t n) { span s = { p, n, 0, 4 }; take(&s); }
RWS_TAKES(p, n) void c24(const uint8_t* p, size_t n) { span s = { p, n + 1, 0, 4 }; take(&s); } //!
RWS_TAKES(p, n) void c25(const uint8_t* p, size_t n, int wide) { span s = { p, n, 0, wide ? 8 : 4 }; take(&s); }
RWS_TAKES(p, n) void c26(const uint8_t* p, size_t n, unsigned w) { span s = { p, n, 0, w }; take(&s); } //!
RWS_TAKES(p, n) void c27(span* out, const uint8_t* p, size_t n) { *out = (span) { p, n + 1, 0, 4 }; } //!
RWS_TAKES(p, n) void c28(span* out, const uint8_t* p, size_t n) { if (n) *out = (span) { p + 1, n - 1, 0, 4 }; }
RWS_TAKES(p, n) int c29(const uint8_t* p, size_t n) { span s; s.at = p; return n ? s.at[0] : 0; } //!
RWS_TAKES(p, 8) void c30(const uint8_t* p) { for (size_t i = 0; i < 4; i++) { span s = { p + i, 8 - i, 0, 4 }; take(&s); } }
RWS_TAKES(p, 8) void c31(const uint8_t* p) { for (size_t i = 0; i < 4; i++) { span s = { p + i, 9 - i, 0, 4 }; take(&s); } } //!
RWS_TAKES(p, n) void c32(const uint8_t* p, size_t n) { span s; s.width = 4; s.kind = 0; s.n = n; s.at = p; take(&s); }
RWS_TAKES(p, n) void c33(const uint8_t* p, size_t n) { span s; s.width = 4; s.kind = 0; s.n = n + 1; s.at = p; take(&s); } //!
RWS_TAKES(p, 8) RWS_TAKES(out, 4) void c34(span* out, const uint8_t* p) { for (size_t i = 0; i < 4; i++) out[i] = (span) { p + i, 8 - i, 0, 4 }; }
RWS_TAKES(p, 8) RWS_TAKES(out, 4) void c35(span* out, const uint8_t* p) { for (size_t i = 0; i < 4; i++) out[i] = (span) { p + i, 9 - i, 0, 4 }; } //!
int peek(const span* s) { return s->n ? s->at[0] : 0; }
RWS_TAKES(p, n) int c36(const uint8_t* p, size_t n) { span s; s.at = p; return peek(&s); } //!
RWS_TAKES(p, n) void c37(span* out, const uint8_t* p, size_t n) { span s; s.at = p; s.width = 4; *out = s; } //!
