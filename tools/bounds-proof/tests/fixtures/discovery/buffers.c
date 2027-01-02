typedef struct samples {
  size_t count;
  size_t values_room;
  uint32_t* values;
} samples;

uint32_t last(const samples* s)
{
  return s->count ? s->values[s->count - 1] : 0;
}

typedef struct entry {
  uint32_t value;
} entry;

typedef struct table {
  size_t capacity;
  entry* slots;
} table;

uint32_t lookup(const table* t, size_t i)
{
  return i < t->capacity ? t->slots[i].value : 0;
}

void fill(uint8_t* dest, size_t n)
{
  for (size_t i = 0; i < n; i++)
    dest[i] = 1;
}

uint8_t* allocate(size_t bytes)
{
  return malloc(bytes);
}

void use(size_t n)
{
  uint8_t* p = allocate(n);
  if (p && n)
    p[n - 1] = 0;
  sink(p);
}

RWS_TAKES(p, n)
void prefix(uint8_t* p, size_t n, size_t count)
{
  p[n] = 1;
}

RWS_TAKES(p, 8)
void chain(uint8_t* p, size_t i)
{
  RWS_BOUND(i < 8);
  RWS_BOUND(i < 9);
  p[i] = 0;
}

void row(uint8_t* p, size_t i, size_t stride)
{
  p[i * stride + 1] = 0;
}

uint8_t* unchecked(size_t bytes);

void via_wrapper(size_t n)
{
  uint8_t* p = unchecked(n);
  if (p && n)
    p[n - 1] = 0;
  sink(p);
}
