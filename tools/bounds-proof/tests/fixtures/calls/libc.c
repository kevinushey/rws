int k1(size_t n) { uint32_t* p = calloc(n, 4); if (!p) return 0; int t = n ? p[n - 1] : 0; free(p); return t; }
int k2(size_t n) { uint32_t* p = calloc(n, 4); if (!p) return 0; int t = p[n]; free(p); return t; } //!
RWS_TAKES(q, 16) int k4(size_t n, const uint8_t* q) { uint8_t* p = malloc(n); if (!p) return q[n >> 57]; sink(p); return 0; } //!
RWS_TAKES(q, 16) int k5(size_t n, const uint8_t* q) { uint8_t* p = malloc(n); if (!p) return 0; int t = q[n >> 57]; sink(p); return t; }
RWS_TAKES(q, 16) int k6(size_t n, const uint8_t* q) { uint32_t* p = calloc(n, 4); if (!p) return q[n >> 57]; sink(p); return 0; } //!
