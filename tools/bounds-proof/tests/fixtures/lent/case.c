
typedef struct buffer { size_t room; uint8_t* data RWS_HAS(room); size_t used; } buffer;
typedef struct reader { size_t n; size_t m; buffer* held; } reader;
typedef struct shape { size_t rows; size_t coded; } shape;
static buffer* of(reader* r) { return r->held; }
static void* grow(void* data, size_t* room, size_t needed) { if (needed <= *room) return data; void* grown = realloc(data, needed); if (grown == NULL) abort(); *room = needed; return grown; }
static void* half(void* data, size_t* room, size_t needed) { if (needed <= *room) return data; void* grown = realloc(data, needed / 2); if (grown == NULL) abort(); *room = needed; return grown; }
void a1(reader* r, const shape* s) { sink(r); buffer* h = of(r); uint8_t* out = grow(h->data, &h->room, s->coded); h->data = out; r->n += s->rows; }
void a2(reader* r, buffer* h, size_t n) { uint8_t* out = grow(h->data, &h->room, n); h->data = out; h->used = r->n; }
void b1(reader* r, size_t n) { buffer* h = of(r); uint8_t* out = half(h->data, &h->room, n); h->data = out; r->n += r->m; } //!
void b2(reader* r, size_t n) { buffer* h = of(r); uint8_t* out = grow(h->data, &h->room, n); h->room = n + 1; h->data = out; r->n += r->m; } //!
void b3(reader* r, buffer* o, size_t n) { buffer* h = of(r); uint8_t* out = grow(h->data, &o->room, n); h->data = out; r->n += r->m; } //!
