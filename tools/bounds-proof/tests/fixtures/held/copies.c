/* a copy of whole elements keeps a bound that the source has */
RWS_TAKES(to, n) RWS_TAKES_BELOW(to, below) RWS_TAKES(from, n) RWS_TAKES_BELOW(from, below) RWS_REQUIRES(n <= 1000)
void copy_same(uint32_t* to, const uint32_t* from, size_t n, size_t below)
{
  memcpy(to, from, n * sizeof(uint32_t));
  memmove(to, from, n * sizeof(uint32_t));
}

RWS_TAKES(to, n) RWS_TAKES_BELOW(to, below) RWS_TAKES(from, n) RWS_TAKES_BELOW(from, more) RWS_REQUIRES(n <= 1000)
void copy_more(uint32_t* to, const uint32_t* from, size_t n, size_t below, size_t more)
{
  if (more <= below)
    memcpy(to, from, n * sizeof(uint32_t));
  memcpy(to, from, n * sizeof(uint32_t)); //!
}

RWS_TAKES(to, n) RWS_TAKES_BELOW(to, below) RWS_TAKES(from, n) RWS_REQUIRES(n <= 1000)
void copy_any(uint32_t* to, const uint32_t* from, size_t n, size_t below)
{
  memcpy(to, from, n * sizeof(uint32_t)); //!
}

/* bytes of one element over bytes of another can make a larger number */
RWS_TAKES(to, n) RWS_TAKES_BELOW(to, below) RWS_TAKES(from, n) RWS_TAKES_BELOW(from, below) RWS_REQUIRES(n >= 1)
void copy_part(uint32_t* to, const uint32_t* from, size_t n, size_t below)
{
  memcpy(to, from, 3); //!
}

RWS_TAKES(to, n) RWS_TAKES_BELOW(to, below) RWS_TAKES(from, n) RWS_TAKES_BELOW(from, below) RWS_REQUIRES(n >= 2)
void copy_between(uint32_t* to, const uint32_t* from, size_t n, size_t below)
{
  memcpy((uint8_t*) to + 2, from, 4); //!
}

RWS_TAKES(to, n) RWS_TAKES_BELOW(to, 256) RWS_TAKES(from, 2 * n) RWS_TAKES_BELOW(from, 256) RWS_REQUIRES(n <= 1000)
void copy_narrow(uint16_t* to, const uint8_t* from, size_t n)
{
  memcpy(to, from, 2 * n); //!
}

/* what is copied out of an array with a bound has none */
RWS_TAKES(to, n) RWS_TAKES(from, n) RWS_TAKES_BELOW(from, 4) RWS_REQUIRES(n <= 1000 && n >= 1)
void copy_out(uint32_t* to, const uint32_t* from, size_t n)
{
  uint8_t seen[4] = { 0 };
  memcpy(to, from, n * sizeof(uint32_t));
  seen[from[0]] = 1;
  seen[to[0]] = 1; //!
  sink(seen);
}

/* scratch that a loop fills under a note, then copied back */
RWS_TAKES(order, n) RWS_TAKES_BELOW(order, below) RWS_TAKES(spare, n) RWS_REQUIRES(n <= 1000 && below >= 1)
void reverse(uint32_t* order, size_t n, size_t below, uint32_t* spare)
{
  RWS_EACH_BELOW(spare, below);
  for (size_t i = 0; i < n; i++)
    spare[i] = order[n - 1 - i];
  memcpy(order, spare, n * sizeof(uint32_t));
}

/* a bound of zero is one that nothing was set under */
RWS_TAKES(order, n) RWS_TAKES_BELOW(order, below) RWS_TAKES(spare, n) RWS_REQUIRES(n <= 1000)
void reverse_none(uint32_t* order, size_t n, size_t below, uint32_t* spare)
{
  RWS_EACH_BELOW(spare, below);
  memcpy(order, spare, n * sizeof(uint32_t)); //!
}

RWS_TAKES(order, n) RWS_TAKES_BELOW(order, below) RWS_TAKES(spare, n) RWS_REQUIRES(n <= 1000 && below < 1000)
void reverse_more(uint32_t* order, size_t n, size_t below, uint32_t* spare)
{
  RWS_EACH_BELOW(spare, below + 1);
  for (size_t i = 0; i < n; i++)
    spare[i] = order[n - 1 - i];
  memcpy(order, spare, n * sizeof(uint32_t)); //!
}

RWS_TAKES(order, n) RWS_TAKES_BELOW(order, below) RWS_TAKES(spare, n) RWS_REQUIRES(n <= 1000)
void reverse_early(uint32_t* order, size_t n, size_t below, uint32_t* spare)
{
  memcpy(order, spare, n * sizeof(uint32_t)); //!
  RWS_EACH_BELOW(spare, below);
}

/* from and to the array of a field */
typedef struct rows {
  size_t n RWS_AT_MOST(1000);
  size_t below;
  uint32_t* at RWS_HAS(n) RWS_ELEMENTS_BELOW(below);
} rows;

RWS_TAKES(from, s->n) RWS_TAKES_BELOW(from, s->below)
void rows_set(rows* s, const uint32_t* from)
{
  memcpy(s->at, from, s->n * sizeof(uint32_t));
}

void rows_copy(rows* s, const rows* t)
{
  if (t->n != s->n)
    return;
  if (t->below <= s->below)
    memcpy(s->at, t->at, s->n * sizeof(uint32_t));
  memcpy(s->at, t->at, s->n * sizeof(uint32_t)); //!
}

/* the other field may have let its array go since */
void rows_stale(rows* s, rows* t)
{
  const uint32_t* from = t->at;
  if (t->n != s->n || t->below > s->below)
    return;
  sink(t);
  memcpy(s->at, from, s->n * sizeof(uint32_t)); //!
}

/* an array that is given back or let go is no longer written */
void rows_free(rows* s)
{
  free(s->at);
  s->at = NULL;
}
