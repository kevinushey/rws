enum { SMALL = 3 };
#define CAPACITY (SMALL < 4 ? 4 : SMALL)
RWS_CONSTANT(CAPACITY)

RWS_TAKES(p, RWS_VALUE(CAPACITY))
void header(uint8_t* p)
{
  p[CAPACITY - 1] = 0;
}

RWS_TAKES(p, RWS_VALUE(CAPACITY))
void past_header(uint8_t* p)
{
  p[CAPACITY] = 0; //!
}

void write_header(void)
{
  uint8_t data[CAPACITY];
  header(data);
  header(data + 1); //!
}

RWS_RETURNS_AT_MOST(n)
size_t length(size_t n, size_t want)
{
  return want < n ? want : n;
}

RWS_RETURNS_AT_MOST(7)
unsigned slot(unsigned i)
{
  return i & 7;
}

RWS_RETURNS_AT_MOST(4294967295)
unsigned last_slot(void)
{
  return (unsigned) -1;
}

RWS_RETURNS_AT_MOST(7)
unsigned wrong_slot(void)
{
  return (unsigned) -1; //!
}

RWS_RETURNS_AT_MOST(n)
size_t wrong_length(size_t n)
{
  return n + 1; //!
}

void use_length(size_t want)
{
  uint8_t data[8];
  memset(data, 0, length(8, want));
  data[length(8, want)] = 0; //!
}

void use_slot(unsigned i)
{
  uint8_t data[8];
  data[slot(i)] = 0;
  data[slot(i) + 1] = 0; //!
}
