RWS_TAKES(p, n) RWS_REQUIRES(n % 8 == 0) int e1(const uint8_t* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i += 8) t += p[i + 7]; return t; }
int e2(const uint8_t* p) { uint8_t a[16] = { 0 }; return e1(a, 16); }
int e3(const uint8_t* p) { uint8_t a[16] = { 0 }; return e1(a, 12); } //!
RWS_TAKES(p, n) RWS_REQUIRES(n % k == 0) int e4(const uint8_t* p, size_t n, size_t k) { return n > 9 ? p[9] : 0; }
RWS_TAKES(p, n) RWS_REQUIRES(n % k == 0) int e5(const uint8_t* p, size_t n, size_t k) { return n ? p[k - 1] : 0; } //!
int e6(const uint8_t* p) { uint8_t a[16] = { 0 }; return e4(a, 16, 0); }
RWS_TAKES(p, n) RWS_REQUIRES((n & 7) == 0) int e7(const uint8_t* p, size_t n) { return n ? p[7] : 0; }
int e8(void) { uint8_t a[16] = { 0 }; return e7(a, 16) + e7(a, 0); }
int e9(void) { uint8_t a[16] = { 0 }; return e7(a, 9); } //!
RWS_TAKES(p, n * sizeof(double)) RWS_TAKES(q, n * sizeof(uint16_t)) double e10(const uint8_t* p, const uint8_t* q, size_t n) { return n ? p[8 * n - 1] + q[2 * n - 1] : 0; }
RWS_TAKES(p, n * sizeof(uint16_t)) double e11(const uint8_t* p, size_t n) { return n ? p[2 * n] : 0; } //!
RWS_REQUIRES(p == NULL || n >= 2) RWS_TAKES(p, n) int e12(const uint8_t* p, size_t n) { return p ? p[1] : 0; }
RWS_REQUIRES(p == NULL || n >= 2) RWS_TAKES(p, n) int e13(const uint8_t* p, size_t n) { return p[1]; } //!
int e14(void) { uint8_t a[1] = { 0 }; return e12(NULL, 0) + e12(a, 1); } //!
RWS_TAKES(p, n * (wide ? 8 : 4)) int e15(const uint8_t* p, size_t n, bool wide) { return n ? p[3] : 0; }
RWS_TAKES(p, n * (wide ? 8 : 4)) int e16(const uint8_t* p, size_t n, bool wide) { return n ? p[4] : 0; } //!
int e17(void) { uint8_t a[16] = { 0 }; return e15(a, 2, 1) + e15(a, 4, 0); }
int e18(void) { uint8_t a[16] = { 0 }; return e15(a, 4, 1); } //!
RWS_REQUIRES(!flag || n > 2) RWS_TAKES(p, n) int e19(const uint8_t* p, size_t n, int flag) { return flag ? p[2] : 0; }
RWS_REQUIRES(!flag || n > 2) RWS_TAKES(p, n) int e20(const uint8_t* p, size_t n, int flag) { return p[2]; } //!
RWS_REQUIRES(n && p) RWS_TAKES(p, n) int e21(const uint8_t* p, size_t n) { return p[0]; }
int e22(void) { uint8_t a[4] = { 0 }; return e21(a, 0); } //!
typedef struct pair { uint32_t a; uint32_t b; double c; } pair;
RWS_TAKES(p, n * sizeof(pair)) int e23(const uint8_t* p, size_t n) { pair x = { 0 }; return n ? p[15] + x.a : 0; }
RWS_TAKES(p, n * sizeof(pair)) int e24(const uint8_t* p, size_t n) { pair x = { 0 }; return n ? p[16] + x.a : 0; } //!
RWS_TAKES(p, n | 1) int e25(const uint8_t* p, size_t n) { return p[0]; } //!
int e26(const uint8_t* p, size_t n) { uint8_t a[4] = { 0 }; return a[3]; }
