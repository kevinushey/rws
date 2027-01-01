typedef struct sample_ids {
  uint32_t ids[3][16] RWS_ELEMENTS_BELOW(4 + 1);
  uint32_t other[16];
} sample_ids;

RWS_TAKES(ids, n) RWS_TAKES_BELOW(ids, bound)
void consume(const uint32_t* ids, size_t n, size_t bound)
{
  for (size_t i = 0; i < n; i++) {
    RWS_BOUND(ids[i] < bound);
    RWS_BOUND(ids[i] + 1ULL < bound); //!
  }
}

RWS_TAKES(ids, n) RWS_TAKES_BELOW(ids, 5)
void change_id(uint32_t* ids, size_t n, size_t i)
{
  if (i >= n)
    return;
  ids[i] = 4;
  ids[i] = 5; //!
}

void rows(sample_ids* s, size_t row, size_t i)
{
  if (row >= 3 || i >= 16)
    return;
  uint32_t* ids = s->ids[row];
  change_id(ids, 16, i);
  consume(ids + 1, 15, 6);
  uint8_t present[5];
  present[ids[i]] = 1;
  present[s->ids[row][i]] = 1;
  present[s->other[i]] = 1; //!
  sink(present);
}

void rejected(sample_ids* s, size_t i)
{
  if (i < 16)
    s->ids[1][i] = 5; //!
}

void too_small(sample_ids* s)
{
  consume(s->ids[1], 16, 4); //!
}

void no_evidence(sample_ids* s)
{
  consume(s->other, 16, 8); //!
}

void bytes(sample_ids* s)
{
  ((uint8_t*) s->ids[1])[1] = 1; //!
}

void bulk(sample_ids* s)
{
  memset(s->ids, 255, sizeof(s->ids)); //!
}

void leak(sample_ids* s)
{
  sink(s->ids); //!
}

void local(size_t i)
{
  uint32_t ids[2][16];
  RWS_EACH_BELOW(ids, 5);
  for (size_t j = 0; j < 16; j++)
    ids[1][j] = j % 5;
  consume(ids[1], 16, 5);
  if (i < 16)
    RWS_BOUND(ids[1][i] < 5);
  ids[0][0] = 5; //!
}

void wider_writer(void)
{
  uint32_t ids[16];
  RWS_EACH_BELOW(ids, 4);
  change_id(ids, 16, 5); //!
}

void narrower_writer(void)
{
  uint32_t ids[16];
  RWS_EACH_BELOW(ids, 6);
  change_id(ids, 16, 5); //!
}

void short_row(sample_ids* s)
{
  consume(s->ids[2], 16, 5);
  consume(s->ids[2], 17, 5); //!
}

void before_note(bool set)
{
  uint32_t ids[4];
  if (set)
    RWS_EACH_BELOW(ids, 5);
  consume(ids, 4, 5); //!
}

RWS_TAKES(data, n)
unsigned inspect_ids(const unsigned char* data, size_t n)
{
  return n ? data[n - 1] : 0;
}

void clear_ids(sample_ids* s)
{
  memset(s->ids, 0, sizeof(s->ids));
  inspect_ids((const unsigned char*) s->ids, sizeof(s->ids));
  RWS_BOUND(s->ids[2][0] < 5);
}

void initialized(size_t i)
{
  uint32_t ids[4] = { 0 };
  RWS_EACH_BELOW(ids, 4);
  if (i < 4) {
    ids[i] = (uint32_t) i;
    consume(ids, 4, 4);
  }
}

void mismatched_element_width(void)
{
  uint16_t data[16];
  RWS_EACH_BELOW(data, 5);
  consume((uint32_t*) data, 8, 5); //!
}

void whole(sample_ids* s)
{
  memset(s, 255, sizeof(*s)); //!
}

void local_initializer(void)
{
  sample_ids s = { .ids = { { 5 } } }; //!
  sink(&s);
}

void return_value(sample_ids* s, uint32_t** alias)
{
  *alias = s->ids[1]; //!
}

RWS_TAKES(ids, n) RWS_TAKES_BELOW(ids, 5)
void pass_on(const uint32_t* ids, size_t n)
{
  consume(ids, n, 5);
  consume(ids, n, 4); //!
}
