typedef struct span {
  uint64_t offset;
  uint8_t* data;
  uint64_t length;
} span;

typedef struct writer {
  span* spans RWS_HAS(capacity);
  size_t capacity;
  bool streaming;
} writer;

RWS_TAKES(p, n)
void send_spans(span* p, size_t n)
{
  if (n)
    p[n - 1].offset = 0;
}

RWS_TAKES(p, n)
void past(span* p, size_t n)
{
  p[n].offset = 0; //!
}

void append(writer* w, size_t i)
{
  span s = { 0 };
  if (i < w->capacity)
    w->spans[i] = s;
  w->spans[i] = s; //!
}

void lengths(void)
{
  span items[2];
  send_spans(items, 2);
  send_spans(items, 3); //!
}

void wrapped_call(void)
{
  span items[2];
  send_spans(items, (size_t) 1 << 61); //!
}

void wrapped_field(void)
{
  span items[2];
  writer w = { items, (size_t) 1 << 61, false }; //!
  sink(&w);
}

RWS_RETURNS(1 << 61)
RWS_TAKES(p, 1) span* oversized(span* p)
{
  return p; //!
}

RWS_REQUIRES(w->streaming == 0 || n <= w->capacity)
void reserve(writer* w, size_t n)
{
  if (w->streaming && n)
    w->spans[n - 1].offset = 0;
}

void write_spans(writer* w, size_t n)
{
  if (!w->streaming || n <= w->capacity)
    reserve(w, n);
  reserve(w, n); //!
}

void other_bits(uint8_t flags, size_t i)
{
  uint8_t bytes[2];
  if ((flags & 1) && i >= 2)
    return;
  if (flags & 2)
    bytes[i] = 0; //!
  sink(bytes);
}

typedef struct encoding {
  unsigned filter;
  size_t size;
  const uint8_t* data RWS_HAS(size);
} encoding;

RWS_REQUIRES((e->filter != 14 && e->filter != 15) || e->size >= 4)
unsigned method(const encoding* e)
{
  if (e->filter == 14 || e->filter == 15)
    return e->data[3];
  return 0;
}

void methods(const encoding* e)
{
  if (e->size >= 4 || e->filter < 14 || e->filter > 15)
    method(e);
  if (e->size >= 3)
    method(e); //!
}

RWS_TAKES(out, total)
RWS_REQUIRES(end <= total && left <= total - end)
void borrowed_tail(uint8_t* out, size_t total, size_t end, size_t left, size_t offset, size_t n)
{
  if (offset > end || n > left)
    return;
  memmove(out + offset + left, out + offset, end - offset);
  left -= n;
  memset(out + offset + left, 0, n);
  memset(out + offset + left, 0, n + 1); //!
}
