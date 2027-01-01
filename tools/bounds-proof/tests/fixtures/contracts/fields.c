typedef struct space {
  size_t capacity;
  size_t size;
  unsigned tag
    RWS_WHERE(tag != 7 || size >= 4)
    RWS_WHERE(tag != 8 || size >= 3)
    RWS_WHERE(tag != 9 || size >= 2)
    RWS_WHERE(tag != 10 || size >= 1);
  bool blocks;
  void* file;
} space;

typedef struct small {
  size_t size;
  uint8_t tag RWS_WHERE(tag != 255 || size >= 2);
} small;

void byte_tag(small* s)
{
  s->tag = 255; //!
}

void set_tag(space* s)
{
  s->tag = 7; //!
}

void resize(space* s)
{
  s->size = 3; //!
}

void observe(const space* s);
void interrupted(space* s)
{
  s->size = 0; //!
  observe(s);
  s->tag = 0;
}

void valid_tag(space* s)
{
  s->size = 4;
  s->tag = 7;
}

void reset_tag(space* s)
{
  s->size = 0;
  s->tag = 0;
}

void reset_alias(space* s)
{
  space* alias = s;
  s->size = 0;
  alias->tag = 0;
}

void wrong_object(space* s, space* other)
{
  s->size = 0; //!
  other->tag = 0;
}

void bad_pair(space* s)
{
  s->size = 0;
  s->tag = 7; //!
}

unsigned read_between(space* s)
{
  s->size = 0; //!
  unsigned old = s->tag;
  s->tag = 0;
  return old;
}

void check_tag(const space* s)
{
  if (s->tag == 7) {
    RWS_BOUND(s->size >= 4);
    RWS_BOUND(s->size >= 5); //!
  }
}

RWS_PRESERVES(s, capacity)
void flush(space* s)
{
  s->tag = 0;
  s->size = 0;
}

RWS_PRESERVES(s, capacity)
void shrink(space* s)
{
  if (s->size)
    s->capacity--;
} //!

RWS_REQUIRES((s->file == 0 && s->blocks == 0) || n <= s->capacity)
void reserve(space* s, size_t n)
{
  if (s->file != NULL || s->blocks) {
    RWS_BOUND(n <= s->capacity);
    flush(s);
    RWS_BOUND(n <= s->capacity);
    RWS_BOUND(n < s->capacity); //!
  }
}

void unknown(space* s);
void forget(space* s)
{
  size_t before = s->capacity;
  unknown(s);
  RWS_BOUND(before == s->capacity); //!
}

RWS_RETURNS_ZERO_OR_AT_LEAST(4)
uint8_t trial(bool accept)
{
  return accept ? 4 : 0;
}

RWS_RETURNS_ZERO_OR_AT_LEAST(4)
size_t too_short(bool accept)
{
  return accept ? 3 : 0; //!
}

void choose(space* s, bool accept)
{
  size_t n = trial(accept);
  if (n) {
    s->size = n;
    s->tag = 7;
    RWS_BOUND(n > 4); //!
  }
  RWS_BOUND(n >= 4); //!
}
