
typedef struct room { size_t n RWS_FIXED; uint8_t* at RWS_HAS(n); size_t used; } room;
typedef struct head { size_t size RWS_AT_MOST(64); } head;
void other(uint8_t* p);
void change(room* r);
int f1(room* r) { if (r->n < 4) return 0; change(r); return r->at ? r->at[3] : 0; }
int f2(room* r) { if (r->n < 4) return 0; change(r); return r->at ? r->at[4] : 0; } //!
void f3(room* r) { r->n = 2; } //!
RWS_TAKES(p, 8) int f4(room* r, uint8_t* p) { if (r->used >= 8) return 0; other(p); return p[r->used]; }
RWS_TAKES(p, 8) int f5(room* r, uint8_t* p) { if (r->used >= 8) return 0; change(r); return p[r->used]; } //!
RWS_TAKES(p, 64) RWS_STEADY(h) void f6(room* r, const head* h, uint8_t* p) { change(r); memset(p, 0, h->size); }
RWS_TAKES(p, 64) void f7(room* r, const head* h, uint8_t* p) { change(r); memset(p, 1, h->size + 1); } //!
int f8(size_t n) { room r; if (n < 4) return 0; r.n = n; r.at = malloc(n); other(r.at); return r.at ? r.at[3] : 0; }
int f9(size_t n) { room r; r.used = 9; other(NULL); int a[4] = { 0 }; return n < 5 ? a[n] : (int) r.used; } //!
RWS_TAKES(p, 8) int f10(uint8_t* p, int which) { room r, *q = NULL; r.n = 0; r.at = NULL; r.used = 0; if (which) q = &r; if (q) change(q); return p[r.used]; } //!
RWS_TAKES(p, 8) int f11(uint8_t* p, int which) { room r, *q = NULL; r.n = 0; r.at = NULL; r.used = 0; if (which) q = &r; if (q) other(p); return p[r.used]; }
