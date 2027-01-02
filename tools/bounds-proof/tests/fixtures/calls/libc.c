int k1(size_t n) { uint32_t* p = calloc(n, 4); if (!p) return 0; int t = n ? p[n - 1] : 0; free(p); return t; }
int k2(size_t n) { uint32_t* p = calloc(n, 4); if (!p) return 0; int t = p[n]; free(p); return t; } //!
RWS_TAKES(q, 16) int k4(size_t n, const uint8_t* q) { uint8_t* p = malloc(n); if (!p) return q[n >> 57]; sink(p); return 0; } //!
RWS_TAKES(q, 16) int k5(size_t n, const uint8_t* q) { uint8_t* p = malloc(n); if (!p) return 0; int t = q[n >> 57]; sink(p); return t; }
RWS_TAKES(q, 16) int k6(size_t n, const uint8_t* q) { uint32_t* p = calloc(n, 4); if (!p) return q[n >> 57]; sink(p); return 0; } //!
RWS_TAKES(a, n) RWS_TAKES(b, n) int m1(const uint8_t* a, const uint8_t* b, size_t n) { return memcmp(a, b, n); }
RWS_TAKES(a, n) int m2(const uint8_t* a, const uint8_t* b, size_t n) { return memcmp(a, b, n); } //!
RWS_TAKES(a, n) int m3(const uint8_t* a, size_t n) { return n >= 5 && memcmp(a, "wrap_", 5) == 0; }
RWS_TAKES(a, n) int m4(const uint8_t* a, size_t n) { return n >= 4 && memcmp(a, "wrap_", 5) == 0; } //!
RWS_TAKES(a, n) int m5(const uint8_t* a, size_t n) { return n >= 7 && memcmp(a, "wrap_", 7) == 0; } //!
