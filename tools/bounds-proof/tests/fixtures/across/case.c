
typedef struct model { size_t count; size_t used; size_t seen; uint8_t* at; } model;
typedef struct regions { size_t capacity; size_t used; } regions;
typedef struct writer { model* model RWS_HAS(1); regions regions; void* data; size_t n; void (*hook)(struct writer*); model* spare RWS_HAS(1); } writer;
typedef struct holder { size_t* count; } holder;
void idle(uint8_t* p);
void quiet(writer* w);
void fail(writer* w);
void recount(writer* w);
void maybe(writer* w);
void resize(writer* w);
void set(size_t* out);
RWS_TAKES(p, 8) void wipe(void* p);
void deep(writer* w);
void clear(model* m);
void swap(writer* w);
void call_hook(writer* w);
void run(void (*fn)(writer*), writer* w);
void copy_regions(writer* w, const regions* from);
void bump(holder* h);
extern void later(void (*fn)(writer*));
static void recount_here(writer* w) { w->model->count = 100; }
RWS_TAKES(p, 8) int a1(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; quiet(w); return p[w->model->count]; }
RWS_TAKES(p, 8) int a2(writer* w, uint8_t* p) { if (w->regions.capacity >= 8) return 0; quiet(w); return p[w->regions.capacity]; }
RWS_TAKES(p, 8) int a3(void* data, uint8_t* p) { writer* w = data; if (w->model->count >= 8) return 0; quiet(w); return p[w->model->count]; }
RWS_TAKES(p, 8) int a4(writer* w, writer* v, int which, uint8_t* p) { writer* u = w; if (which) u = v; if (u->regions.capacity >= 8) return 0; quiet(w); return p[u->regions.capacity]; }
RWS_TAKES(p, 8) int a5(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; idle(p); return p[w->model->count]; }
RWS_TAKES(p, 8) int a6(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; fail(w); return p[w->model->count]; }
RWS_TAKES(p, 8) int a7(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; later(quiet); return p[w->model->count]; }
RWS_TAKES(p, 8) int a8(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; quiet(w); idle(p); quiet(w); return p[w->model->count]; }
RWS_TAKES(p, 8) int b1(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; recount(w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b2(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; set(&w->model->count); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b3(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; clear(w->model); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b4(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; wipe(w->model); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b5(writer* w, holder* h, uint8_t* p) { if (w->model->used >= 8) return 0; bump(h); return p[w->model->used]; } //!
RWS_TAKES(p, 8) int b6(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; call_hook(w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b7(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; recount_here(w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b8(writer* w, const regions* from, uint8_t* p) { if (w->regions.capacity >= 8) return 0; copy_regions(w, from); return p[w->regions.capacity]; } //!
RWS_TAKES(p, 8) int b9(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; swap(w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b10(writer* w, uint8_t* p) { if (w->regions.capacity >= 8) return 0; resize(w); return p[w->regions.capacity]; } //!
RWS_TAKES(p, 8) int b11(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; deep(w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b12(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; run(recount, w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b13(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; later(w->hook); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b14(writer* w, uint8_t* p) { if (w->model->seen >= 8) return 0; holder h = { &w->model->seen }; bump(&h); return p[w->model->seen]; } //!
RWS_TAKES(p, 8) int b15(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; maybe(w); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b16(writer* w, uint8_t* p) { if (w->model->count >= 8) return 0; later(recount); return p[w->model->count]; } //!
RWS_TAKES(p, 8) int b17(writer* w, writer* v, int which, uint8_t* p) { writer* u = w; if (which) u = v; if (u->regions.capacity >= 8) return 0; resize(w); return p[u->regions.capacity]; } //!
RWS_TAKES(p, 8) int b18(writer* w, int which, uint8_t* p) { if (which && w->model->count >= 8) return 0; quiet(w); return p[w->model->count]; } //!
