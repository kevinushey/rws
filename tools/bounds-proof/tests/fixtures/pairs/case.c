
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

// Until the pointer is set, the count is of memory that is not there yet.
RWS_TAKES(q, m)
void between(span* s, uint8_t* q, size_t m)
{
  if (m == 0)
    return;
  s->n = m; //!
  s->data[m - 1] = 0;
  s->data = q;
}

void seen(span* s);

RWS_TAKES(q, m)
void handed(span* s, uint8_t* q, size_t m)
{
  s->n = m; //!
  seen(s);
  s->data = q; //!
}

typedef struct other { size_t n; } other;
void elsewhere(other* o);
RWS_RETURNS(n) uint8_t* fresh(size_t n) { return n < 1000 ? malloc(n) : NULL; }

// A call that is handed nothing of the struct does not see it.
void around(span* s, other* o, size_t m)
{
  s->n = m;
  elsewhere(o);
  s->data = fresh(m);
}

static size_t peek(span* s) { return s->used; }
size_t (*looked)(span*) = peek;

// One that can come to a function that names the struct may.
void through(span* s, size_t m, size_t (*look)(span*))
{
  s->n = m; //!
  look(NULL);
  s->data = fresh(m);
}

RWS_TAKES(q, m)
void apart(span* s, uint8_t* q, size_t m)
{
  size_t used = m / 2;
  s->n = m;
  s->used = used;
  s->data = q;
}

