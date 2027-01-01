
typedef struct span { size_t n; size_t used; uint8_t* data RWS_HAS(n); } span;
typedef struct window { size_t limit; size_t used RWS_AT_MOST(limit); } window;
typedef struct input { const uint8_t* cur RWS_UNTIL(end); const uint8_t* end; } input;
void first(window* a, window* b) { a->limit = 0; b->used = 0; } //!
void second(window* a, span* b) { a->limit = 0; b->used = 0; } //!
void together(window* a) { window* alias = a; a->limit = 0; alias->used = 0; }
void grow(span* a, span* b) { a->n += 1; b->data = NULL; } //!
void advance(input* a, input* b) { a->cur++; b->end = b->cur; } //!

RWS_TAKES(p, n)
void assign(span* s, uint8_t* p, size_t n)
{
  s->data = p;
  s->n = n;
}

RWS_TAKES(p, 2)
void too_many(span* s, uint8_t* p)
{
  s->data = p;
  s->n = 3; //!
}

RWS_TAKES(p, 2)
void different(span* s, span* other, uint8_t* p)
{
  s->data = p; //!
  other->n = 0;
}
