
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
