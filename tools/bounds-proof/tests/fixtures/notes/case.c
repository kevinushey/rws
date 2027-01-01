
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
