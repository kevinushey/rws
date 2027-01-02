typedef struct buf { size_t n; uint8_t* at RWS_HAS(n); } buf;
RWS_ENSURES_IF_TRUE(b->n >= 4) size_t r1(const buf* b) { return b->n >= 4 ? b->n : 0; }
RWS_ENSURES_IF_TRUE(b->n >= 4) size_t r2(const buf* b) { return b->n >= 3 ? b->n : 0; } //!
int r3(const buf* b) { return r1(b) && b->at ? b->at[3] : 0; }
int r4(const buf* b) { return r1(b) && b->at ? b->at[4] : 0; } //!
RWS_ENSURES(result == (n * bits + 7) / 8) size_t packed0(size_t n, unsigned bits) { return n <= 1000 ? (n * bits + 7) / 8 : 0; } //!
RWS_REQUIRES(n <= 1000) RWS_ENSURES(result == (n * bits + 7) / 8) size_t packed(size_t n, unsigned bits) { return (n * bits + 7) / 8; }
RWS_ENSURES(result == (n * bits + 7) / 8) size_t packed2(size_t n, unsigned bits) { return (n * bits + 8) / 8; } //!
RWS_REQUIRES(n <= 1000) RWS_TAKES(p, (n * 12 + 7) / 8) int r5(const uint8_t* p, size_t n) { size_t k = packed(n, 12); return k ? p[k - 1] : 0; }
RWS_REQUIRES(n <= 1000) RWS_TAKES(p, (n * 12 + 7) / 8) int r6(const uint8_t* p, size_t n) { size_t k = packed(n, 12); return p[k]; } //!
RWS_ENSURES(result >= n) size_t atleast(size_t n) { if (n < 100) return n + 1; return n; }
RWS_ENSURES(result >= n) size_t atleast2(size_t n) { return n - 1; } //!
RWS_TAKES(p, n) int r16(const uint8_t* p, size_t n) { size_t k = atleast(n); return n ? p[n - 1] + (k > 0) : 0; }
RWS_ENSURES(result == 0 || b->n <= n) int keyed(const buf* b, size_t n) { if (b->n > n) return 0; return 1; }
RWS_ENSURES(result == 0 || b->n <= n) int keyed2(const buf* b, size_t n) { if (b->n > n) return 1; return 1; } //!
RWS_ENSURES(result != 0 || b->n > 2) int zero(const buf* b) { return b->n > 2 ? 0 : 7; }
int r7(const buf* b) { return zero(b) == 0 && b->at ? b->at[2] : 0; }
int r8(const buf* b) { return zero(b) != 0 && b->at ? b->at[2] : 0; } //!
RWS_RETURNS_GIVEN(p) RWS_TAKES(p, 4) void* hold(void* p) { ((uint8_t*) p)[0]++; return p; }
RWS_RETURNS_GIVEN(p) void* hold2(void* p, void* q) { return q; } //!
int r9(void) { uint8_t a[8] = { 0 }; uint8_t* q = hold(a); return q[7]; }
int r10(void) { uint8_t a[8] = { 0 }; uint8_t* q = hold(a); return q[8]; } //!
RWS_ENSURES(result == 0 || result->n >= 2) buf* two(buf* b) { return b && b->n >= 2 ? b : NULL; } //!
RWS_REQUIRES(x < 2) int dbl(double x) { return 0; } //!
int after(const buf* b) { return b->n > 3 && b->at ? b->at[3] : 0; }
RWS_ENSURES_IF_TRUE(b->n > 0) double real(const buf* b) { return b->n ? 1.0 : 0.0; } //!
RWS_ENSURES_IF_TRUE(b->n > 2) const uint8_t* ptr(const buf* b) { return b->n > 2 ? b->at : NULL; }
RWS_ENSURES_IF_TRUE(b->n > 2) const uint8_t* ptr2(const buf* b) { return b->n > 1 ? b->at : NULL; } //!
int r14(const buf* b) { return ptr(b) ? b->at[2] : 0; }
int r15(const buf* b) { return ptr(b) ? b->at[3] : 0; } //!
RWS_ENSURES(result == 3) int three(void) { return 3; }
RWS_ENSURES(result < 3) int signs(int x) { return x < 0 ? -1 : 0; } //!
RWS_ENSURES(result == 0) void nothing(void) { } //!
