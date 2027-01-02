
typedef struct model { size_t count; size_t used; size_t seen; uint8_t* at; } model;
typedef struct regions { size_t capacity; size_t used; } regions;
typedef struct writer { model* model RWS_HAS(1); regions regions; void* data; size_t n; void (*hook)(struct writer*); model* spare RWS_HAS(1); } writer;
typedef struct holder { size_t* count; } holder;
void idle(uint8_t* p) { (void) p; }
void quiet(writer* w) { w->n++; }
void fail(writer* w) { if (w->n == 0) return; w->model->count = 100; abort(); }
void recount(writer* w) { w->model->count = 100; }
void maybe(writer* w) { if (w->n) w->model->count = 100; }
void resize(writer* w) { w->regions.capacity = 100; }
void set(size_t* out) { *out = 100; }
RWS_TAKES(p, 8) void wipe(void* p) { memset(p, 1, 8); }
void deep(writer* w) { wipe(w->model); }
void clear(model* m) { memset(m, 1, sizeof(*m)); }
void swap(writer* w) { w->model = w->spare; }
void call_hook(writer* w) { w->hook(w); }
void run(void (*fn)(writer*), writer* w) { fn(w); }
void copy_regions(writer* w, const regions* from) { w->regions = *from; }
void keep_used(holder* h, model* m) { h->count = &m->used; }
void bump(holder* h) { *h->count = 100; }
