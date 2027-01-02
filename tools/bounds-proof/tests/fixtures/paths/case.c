
typedef struct table { size_t capacity; size_t count; uint32_t* ids RWS_HAS(capacity); } table;
typedef struct plan { size_t first; size_t rows; } plan;
typedef struct writer { size_t n; table regions; plan* plan; } writer;
void shrink(writer* w);
void recount(writer* w);
RWS_REQUIRES(t->capacity > 0) uint32_t first(const table* t) { return t->ids[0]; }
RWS_ENSURES(w->regions.capacity > 0) void ready(writer* w) { if (w->regions.capacity == 0) abort(); }
RWS_PRESERVES(w, regions.capacity) void count(writer* w) { w->regions.count++; }
RWS_PRESERVES(w, plan->rows) void next(writer* w) { w->n++; }
RWS_REQUIRES(w->regions.capacity > 0) uint32_t a1(const writer* w) { return w->regions.ids[0]; }
RWS_REQUIRES(w->regions.capacity > 0) uint32_t a2(const writer* w) { return first(&w->regions); }
uint32_t a3(writer* w) { ready(w); return a1(w); }
RWS_REQUIRES(w->regions.capacity > 0) uint32_t a4(writer* w) { count(w); return a1(w); }
RWS_TAKES(p, w->plan->rows) uint8_t a5(const writer* w, const uint8_t* p) { return w->plan->rows ? p[w->plan->rows - 1] : 0; }
RWS_TAKES(p, w->plan->rows) uint8_t a6(const writer* w, const uint8_t* p) { return a5(w, p); }
RWS_TAKES(p, w->plan->rows) uint8_t a7(writer* w, const uint8_t* p) { next(w); return a5(w, p); }
RWS_REQUIRES(w->regions.capacity > 2) uint32_t b1(const writer* w) { return w->regions.ids[3]; } //!
uint32_t b2(const writer* w) { return first(&w->regions); } //!
uint32_t b3(writer* w) { return a1(w); } //!
RWS_REQUIRES(w->regions.capacity > 0) uint32_t b4(writer* w) { shrink(w); return a1(w); } //!
RWS_REQUIRES(w->regions.count > 0) uint32_t b5(const writer* w) { return a1(w); } //!
RWS_ENSURES(w->regions.capacity > 0) void b6(writer* w) { w->regions.count = 1; } //!
RWS_PRESERVES(w, regions.capacity) void b7(writer* w) { w->regions.capacity++; } //!
RWS_TAKES(p, w->plan->rows) uint8_t b8(const writer* w, const uint8_t* p) { return p[w->plan->rows]; } //!
RWS_TAKES(p, w->plan->first) uint8_t b9(const writer* w, const uint8_t* p) { return a5(w, p); } //!
RWS_TAKES(p, w->plan->rows) uint8_t b10(writer* w, const uint8_t* p, plan* other) { w->plan = other; return a5(w, p); } //!
RWS_TAKES(p, w->plan->rows) uint8_t b11(writer* w, const uint8_t* p) { w->plan->rows++; return a5(w, p); } //!
RWS_TAKES(p, w->plan->rows) uint8_t b12(writer* w, const uint8_t* p) { recount(w); return a5(w, p); } //!
RWS_PRESERVES(w, plan->rows) void b13(writer* w) { w->plan->rows++; } //!
RWS_PRESERVES(w, plan->rows) void b14(writer* w, plan* other) { w->plan = other; } //!
uint32_t b15(plan* p) { writer w; w.n = 0; w.plan = p; w.regions.count = 0; return a1(&w); } //!
