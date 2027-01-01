typedef struct block {
  size_t size RWS_AT_MOST(64);
  size_t filtered RWS_AT_MOST(size);
  size_t stored RWS_AT_MOST(filtered);
} block;

void set_size(block* b, size_t n)
{
  b->size = n; //!
}

void copy_block(const block* b)
{
  uint8_t dest[64];
  memset(dest, 0, b->stored);
  memset(dest, 0, b->stored + 1); //!
}

void resize_block(block* b, size_t n)
{
  b->filtered = n; //!
}

typedef struct pair {
  size_t a RWS_AT_MOST(b);
  size_t b RWS_AT_MOST(a);
} pair;

void equal_sizes(pair* p)
{
  RWS_BOUND(p->a == p->b);
  RWS_BOUND(p->a <= 64); //!
}

typedef struct buffer {
  size_t size;
  uint8_t* data RWS_HAS(size);
  size_t used;
} buffer;

extern void update(size_t* n);

void change_size(buffer* b)
{
  if (b->size >= 8) {
    update(&b->size);
    b->data[7] = 0; //!
  }
}

void change_used(buffer* b)
{
  if (b->size >= 8) {
    update(&b->used);
    b->data[7] = 0;
  }
}

typedef struct span {
  uint8_t* data RWS_HAS(n);
  size_t n;
} span;

RWS_TAKES(p, n)
void initializer(uint8_t* p, size_t n)
{
  span a = { p, n };
  sink(&a);
  span b = { p + 1, n }; //!
  sink(&b);
}

void different(span* a, span* b)
{
  uint8_t data[8];
  a->data = data; //!
  b->n = 0;
}

void optional(buffer* b, size_t* n)
{
  update(n);
  if (!b) {
    uint8_t data[8];
    data[*n] = 0; //!
  } else if (b->size) {
    b->data[0] = 0;
  }
}

typedef struct packet {
  uint64_t words[6];
} packet;

void argument_copy(packet p)
{
  RWS_BOUND(RWS_ROOM(&p) >= sizeof(packet));
  RWS_BOUND(RWS_ROOM(&p) > sizeof(packet)); //!
}

void pointer_argument(packet* p)
{
  RWS_BOUND(RWS_ROOM(p) > sizeof(packet)); //!
}
