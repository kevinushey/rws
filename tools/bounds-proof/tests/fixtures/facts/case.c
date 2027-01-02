
typedef struct in { const uint8_t* cur RWS_UNTIL(end); const uint8_t* end; } in;
RWS_ENSURES_IF_TRUE(r->end - r->cur >= n) bool fill(in* r, size_t n) { return n <= (size_t) (r->end - r->cur); }
RWS_REQUIRES(n >= 1) int h1(in* r, size_t n) { return fill(r, n) ? r->cur[0] : 0; }
RWS_REQUIRES(n >= 1) int h2(in* r, size_t n) { return fill(r, n) ? r->cur[1] : 0; } //!
RWS_TAKES(p, n) RWS_REQUIRES(kind == 0 || n >= used + 8) void h3(uint8_t* p, size_t n, size_t used, unsigned kind) { switch (kind) { case 2: sink(p); break; case 7: case 8: memset(p + used, 0, 8); break; case 9: sink(NULL); } }
RWS_TAKES(p, n) RWS_REQUIRES(kind == 7 || n >= used + 8) void h4(uint8_t* p, size_t n, size_t used, unsigned kind) { switch (kind) { case 2: sink(p); break; case 7: case 8: memset(p + used, 0, 8); break; case 9: sink(NULL); } } //!
