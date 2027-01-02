
typedef struct buf { size_t n; uint8_t* data RWS_HAS(n); } buf;
RWS_TAKES(p, n) RWS_TAKES(q, m) void s1(uint8_t* p, size_t n, const uint32_t* q, size_t m) { size_t left = n / 8; for (size_t i = 0; i < m; i++) { RWS_BOUND(RWS_ROOM(p) >= left * 8); uint32_t k = q[i]; if (k > left) return; left -= k; for (size_t j = 0; j < k; j++, p += 8) { RWS_BOUND(RWS_ROOM(p) >= (left + k - j) * 8); memset(p, 0, 8); } } }
RWS_TAKES(p, n) RWS_TAKES(q, m) void s2(uint8_t* p, size_t n, const uint32_t* q, size_t m) { size_t left = n / 8; for (size_t i = 0; i < m; i++) { RWS_BOUND(RWS_ROOM(p) >= left * 8); uint32_t k = q[i]; if (k > left) return; for (size_t j = 0; j < k; j++, p += 8) { RWS_BOUND(RWS_ROOM(p) >= (left - j) * 8); memset(p, 0, 8); } } } //!
RWS_TAKES(p, n) int s3(const uint8_t* p, size_t n) { if (n < 4) return 0; RWS_BOUND(n >= 4); return p[3]; }
RWS_TAKES(p, n) int s4(const uint8_t* p, size_t n) { RWS_BOUND(n >= 4); return p[3]; } //!
int s5(const uint8_t* p) { RWS_TRUSTED_BOUND(RWS_ROOM(p) >= 4, "a reason"); return p[3]; }
int s6(const uint8_t* p) { RWS_TRUSTED_BOUND(RWS_ROOM(p) >= 4, "a reason"); return p[4]; } //!
RWS_TAKES(p, n) int s7(const uint8_t* p, size_t n) { const uint8_t* a[3] = { NULL }; if (n < 4) return 0; a[0] = p; a[2] = p + 2; return a[0][3] + a[2][1]; }
RWS_TAKES(p, n) int s8(const uint8_t* p, size_t n) { const uint8_t* a[3] = { NULL }; if (n < 4) return 0; a[0] = p; a[2] = p + 2; return a[2][2]; } //!
RWS_TAKES(p, n) int s9(const uint8_t* p, size_t n, unsigned i) { const uint8_t* a[3] = { NULL }; if (n < 4 || i > 2) return 0; for (unsigned j = 0; j < 2; j++) a[j] = p + j; return a[i][1]; } //!
RWS_TAKES(p, n) int s10(const uint8_t* p, size_t n) { const uint8_t* a[2] = { NULL }; if (n < 4) return 0; a[1] = p; sink(a); return a[1][0]; } //!
RWS_TAKES(p, n) int s11(const uint8_t* p, size_t n, const uint8_t* const* q) { const uint8_t* a[2] = { NULL }; if (n < 4) return 0; a[1] = p; memcpy(a + 1, q, sizeof(*a)); return a[1][0]; } //!
RWS_STEADY(b) __attribute__((noinline)) void look(buf* b) { sink(b->data); }
__attribute__((noinline)) void change(buf* b) { sink(b); }
int s12(buf* b) { if (b->n < 4) return 0; look(b); return b->data[3]; }
int s13(buf* b) { if (b->n < 4) return 0; change(b); return b->data[3]; } //!
RWS_TAKES(p, n) RWS_TAKES(q, n) void s14(const uint8_t* p, size_t n, unsigned stride, uint8_t* q) { size_t at = 0; if (stride < 2) return; for (size_t j = 0; j < stride; j++) for (size_t i = j; i < n; i += stride) { RWS_TRUSTED_BOUND(!stride || at < n, "a reason"); q[i] = p[at++]; } }
RWS_TAKES(p, n) RWS_TAKES(q, n) void s15(const uint8_t* p, size_t n, unsigned stride, uint8_t* q) { size_t at = 0; for (size_t j = 0; j <= stride; j++) for (size_t i = j; i < n; i += stride) { RWS_TRUSTED_BOUND(!stride || at < n, "a reason"); q[i] = p[at++]; } } //!
