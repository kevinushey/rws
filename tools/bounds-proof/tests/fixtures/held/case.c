typedef struct ids {
  size_t room RWS_AT_MOST(1000);
  size_t below;
  uint32_t* at RWS_HAS(room) RWS_ELEMENTS_BELOW(below);
  size_t n_kinds RWS_AT_MOST(1000);
  uint8_t* kinds RWS_HAS(n_kinds) RWS_ELEMENTS_BELOW(4);
  size_t n_other RWS_AT_MOST(1000);
  uint32_t* other RWS_HAS(n_other);
} ids;

void opaque(ids* s);
RWS_RETURNS_NEW RWS_RETURNS(n) uint32_t* fresh(size_t n) { return n < 1000 ? malloc(n * sizeof(uint32_t)) : NULL; }
RWS_RETURNS(n) uint32_t* found(size_t n) { return n < 1000 ? malloc(n * sizeof(uint32_t)) : NULL; }

/* what is read through the field is below the bound as it is now */
void read(const ids* s, size_t i)
{
  uint8_t seen[4];
  if (i >= s->room || i >= s->n_kinds || i >= s->n_other || s->below > 4)
    return;
  seen[s->kinds[i]] = 1;
  seen[s->at[i]] = 1;
  seen[s->other[i]] = 1; //!
  sink(seen);
}

void read_wider(const ids* s, size_t i)
{
  uint8_t seen[4];
  if (i >= s->room || s->below > 5)
    return;
  seen[s->at[i]] = 1; //!
  sink(seen);
}

/* what is set through the field is looked at */
void set(ids* s, size_t i, uint32_t x)
{
  if (i >= s->room || i >= s->n_kinds)
    return;
  if (x < s->below)
    s->at[i] = x;
  s->at[i] = x; //!
  s->kinds[i] = 3;
  s->kinds[i] = 4; //!
}

/* and through a local pointer that was read from the field */
void set_local(ids* s, size_t i, uint32_t x)
{
  uint32_t* at = s->at;
  if (i >= s->room)
    return;
  if (x < s->below)
    at[i] = x;
  at[i] = x; //!
}

/* the bound can go up, and not down */
void more(ids* s)
{
  s->below++; //!
}

void more_checked(ids* s)
{
  if (s->below < 100)
    s->below++;
}

void fewer(ids* s)
{
  if (s->below > 0)
    s->below--; //!
}

/* unless the field holds nothing */
void emptied(ids* s)
{
  free(s->at);
  s->at = NULL;
  s->below = 0;
}

void not_emptied(ids* s)
{
  free(s->at);
  s->other = NULL;
  s->below = 0; //!
}

/* a local pointer does not keep the bound of before */
void stale(ids* s, size_t i)
{
  uint8_t seen[4];
  uint32_t* at = s->at;
  if (i >= s->room || s->below != 4)
    return;
  seen[at[i]] = 1;
  s->below = 8;
  s->at[i] = 7;
  seen[at[i]] = 1; //!
  sink(seen);
}

/* and the bound of now says nothing of an array that the field has let go */
void let_go(ids* s, size_t i)
{
  uint8_t seen[4];
  uint32_t* at = s->at;
  if (i >= s->room || s->below != 8)
    return;
  s->at = NULL;
  s->below = 4;
  seen[at[i]] = 1; //!
  sink(seen);
}

/* a call that is given the struct can raise the bound, and keeps the note */
void across(ids* s, size_t i)
{
  uint8_t seen[4];
  uint32_t* at = s->at;
  if (i >= s->room)
    return;
  opaque(s);
  if (s->below <= 4 && s->at == at)
    seen[at[i]] = 1;
  if (s->below <= 4)
    seen[at[i]] = 1; //!
  sink(seen);
}

/* what the field is set to: nothing, new memory, what it had */
void make(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  s->room = n;
  s->below = n;
  s->n_kinds = n;
  s->at = malloc(n * sizeof(uint32_t));
  s->kinds = malloc(n);
}

void make_zeroed(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  s->room = n;
  s->below = n + 1;
  s->n_kinds = n;
  s->at = calloc(n, sizeof(uint32_t));
  s->kinds = calloc(n, 1);
}

void make_zeroed_none(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  s->room = n;
  s->at = calloc(n, sizeof(uint32_t)); //!
}

void make_noted(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  s->room = n;
  s->below = n;
  s->at = fresh(n);
}

void make_found(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  s->room = n;
  s->below = n;
  s->at = found(n); //!
}

void grow(ids* s, size_t n)
{
  if (n <= s->room || n > 1000)
    return;
  uint32_t* at = realloc(s->at, n * sizeof(uint32_t));
  if (at == NULL)
    return;
  s->room = n;
  s->at = at;
}

void grow_other(ids* s, ids* t, size_t n)
{
  if (n <= s->room || n > 1000)
    return;
  uint32_t* at = realloc(t->at, n * sizeof(uint32_t));
  if (at == NULL)
    return;
  s->room = n;
  s->at = at; //!
}

/* new memory that was written to is not new */
void make_filled(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  uint32_t* at = malloc(n * sizeof(uint32_t));
  if (at == NULL)
    return;
  for (size_t i = 0; i < n; i++)
    at[i] = (uint32_t) i + 1;
  s->room = n;
  s->below = n;
  s->at = at; //!
}

/* unless under a note of its own that says no more */
void make_filled_noted(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  uint32_t* at = malloc(n * sizeof(uint32_t));
  if (at == NULL)
    return;
  RWS_EACH_BELOW(at, n);
  for (size_t i = 0; i < n; i++)
    at[i] = (uint32_t) i;
  s->room = n;
  s->below = n;
  s->at = at;
}

void make_filled_more(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  uint32_t* at = malloc(n * sizeof(uint32_t));
  if (at == NULL)
    return;
  RWS_EACH_BELOW(at, n + 1);
  s->room = n;
  s->below = n;
  s->at = at; //!
}

/* the local is done with the array once the field has it */
void make_filled_then(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  uint32_t* at = malloc(n * sizeof(uint32_t));
  if (at == NULL || n == 0)
    return;
  RWS_EACH_BELOW(at, n);
  at[0] = 0;
  s->room = n;
  s->below = n;
  s->at = at;
  at[0] = 0; //!
}

/* an array that exists has what nothing here has looked at */
RWS_TAKES(p, n) RWS_REQUIRES(n <= 1000)
void adopt(ids* s, uint32_t* p, size_t n)
{
  memset(s, 0, sizeof(*s));
  s->room = n;
  s->below = n;
  s->at = p; //!
}

void adopt_other(ids* s)
{
  if (s->room <= s->n_other)
    s->at = s->other; //!
}

RWS_TAKES(p, n) RWS_TAKES_BELOW(p, n) RWS_REQUIRES(n <= 1000)
void adopt_noted(ids* s, uint32_t* p, size_t n)
{
  memset(s, 0, sizeof(*s));
  s->room = n;
  s->below = n;
  s->at = p; //!
}

/* the array goes nowhere that it could be written */
void lose(ids* s, uint32_t** out)
{
  *out = s->at; //!
}

void hand(ids* s)
{
  sink(s->at); //!
}

uint32_t* give(ids* s)
{
  return s->at; //!
}

void bytes(ids* s)
{
  if (s->room)
    ((uint8_t*) s->at)[3] = 1; //!
}

void move(ids* s, ids* t)
{
  if (t->n_other <= s->room)
    t->other = s->at; //!
}

void copy(ids* s, const ids* t)
{
  *s = *t; //!
}

void fill(ids* s)
{
  memset(s->at, 255, s->room * sizeof(uint32_t)); //!
}

void clear(ids* s)
{
  if (s->below > 0)
    memset(s->at, 0, s->room * sizeof(uint32_t));
  memset(s->kinds, 0, s->n_kinds);
  memset(s->at, 0, s->room * sizeof(uint32_t)); //!
}

/* a local struct: the bound before the array */
void local(size_t n)
{
  ids s;
  if (n > 1000)
    return;
  s.room = n;
  s.below = n;
  s.at = malloc(n * sizeof(uint32_t));
  s.kinds = NULL;
  s.other = NULL;
  if (s.at != NULL && n > 1) {
    s.at[0] = 1;
    s.at[1] = (uint32_t) n; //!
  }
  free(s.at);
}

void local_late(size_t n)
{
  ids s;
  if (n > 1000)
    return;
  s.room = n;
  s.at = calloc(n, sizeof(uint32_t)); //!
  s.below = n; //!
  s.kinds = NULL;
  s.other = NULL;
  free(s.at);
}

/* a helper takes the bound as it is, and leaves it so */
RWS_TAKES(p, n) RWS_TAKES_BELOW(p, below)
static void put(uint32_t* p, size_t n, size_t below)
{
  if (n > 0 && below > 0)
    p[0] = 0;
}

RWS_TAKES(p, n) RWS_TAKES_BELOW(p, below)
static uint32_t get(const uint32_t* p, size_t n, size_t below)
{
  return n > 0 ? p[0] : 0;
}

RWS_TAKES(p, s->room) RWS_TAKES_BELOW(p, s->below)
void put_more(ids* s, uint32_t* p)
{
  if (s->room > 0 && s->below > 0)
    p[0] = 0;
  if (s->below < 100)
    s->below++;
}

void lend(ids* s)
{
  put(s->at, s->room, s->below);
  get(s->at, s->room, s->below);
  if (s->below < 1000)
    get(s->at, s->room, 1000);
}

void lend_more(ids* s)
{
  put(s->at, s->room, s->below + 1); //!
}

void lend_fewer(ids* s)
{
  get(s->at, s->room, s->below - 1); //!
}

/* the bound goes down before the array goes */
void emptied_late(ids* s)
{
  free(s->at);
  s->below = 0; //!
  s->at = NULL;
}

/* one of two arrays */
void either(ids* s, ids* t, bool which, size_t i)
{
  uint32_t* at = which ? s->at : t->at;
  if (i < s->room && i < t->room)
    at[i] = 0; //!
}

/* a zero is not below a bound of zero */
void make_cleared(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  uint32_t* at = malloc(n * sizeof(uint32_t));
  if (at == NULL)
    return;
  RWS_EACH_BELOW(at, n);
  memset(at, 0, n * sizeof(uint32_t));
  s->room = n;
  s->below = n;
  s->at = at; //!
}

void make_cleared_some(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000 || n == 0)
    return;
  uint32_t* at = malloc(n * sizeof(uint32_t));
  if (at == NULL)
    return;
  RWS_EACH_BELOW(at, n);
  memset(at, 0, n * sizeof(uint32_t));
  s->room = n;
  s->below = n;
  s->at = at;
}

/* new memory that two fields would share */
void make_two(ids* s, ids* t, bool both)
{
  uint32_t* at = malloc(sizeof(uint32_t));
  if (s->room > 1 || t->room > 1)
    return;
  if (both)
    s->at = at; //!
  t->at = at; //!
}

void make_kept(ids* s, ids* t)
{
  uint32_t* at = malloc(sizeof(uint32_t));
  if (s->room <= 1 && t->n_other <= 1) {
    s->at = at; //!
    t->other = at;
  }
}

void lend_with(ids* s)
{
  put_more(s, s->at); //!
}

/* the address of the field, or of what bounds it, goes nowhere either */
void through(ids* s, size_t i)
{
  uint32_t** at = &s->at; //!
  if (i < s->room)
    (*at)[i] = 1000;
}

void count(size_t* n);

void counted(ids* s)
{
  count(&s->below); //!
  count(&s->n_other);
}

typedef struct pair { ids first; ids second; } pair;

void copy_member(pair* p)
{
  p->first = p->second; //!
}

void copy_element(ids* s, size_t i, const ids* t)
{
  s[i] = *t; //!
}

/* a copy of the struct would share the array under a bound of its own */
void copy_local(ids* s)
{
  ids mine = *s; //!
  if (mine.below < 100)
    mine.below++;
  if (mine.room > 0 && mine.below > 0)
    mine.at[0] = (uint32_t) mine.below - 1;
}

void copy_bytes(ids* s, void* to)
{
  memcpy(to, s, sizeof(*s)); //!
}

void by_value(ids s);

void pass(ids* s)
{
  by_value(*s); //!
}

typedef struct small {
  size_t below;
  uint32_t* at RWS_HAS(1) RWS_ELEMENTS_BELOW(below);
} small;

void small_by_value(small s);

void small_set(small* s, uint32_t x)
{
  if (x < s->below)
    s->at[0] = x;
}

void small_pass(small* s)
{
  small_by_value(*s); //!
}

small small_give(small* s)
{
  return *s; //!
}

/* zeros over part of the struct lower the bound and keep the array */
void clear_part(ids* s)
{
  memset(s, 0, 16); //!
}

void clear_all(ids* s)
{
  memset(s, 0, sizeof(*s));
}

/* new memory or nothing, by a condition */
void make_some(ids* s, size_t n)
{
  memset(s, 0, sizeof(*s));
  if (n > 1000)
    return;
  s->room = n;
  s->below = n;
  s->at = n ? malloc(n * sizeof(uint32_t)) : NULL;
}

void make_either(ids* s, ids* t, size_t n)
{
  if (s->room != 1 || t->room != 1)
    return;
  s->at = n ? malloc(sizeof(uint32_t)) : t->at; //!
}

/* what realloc() returns may be the array that the field still holds */
void grow_loose(ids* s)
{
  if (s->room < 1)
    return;
  uint32_t* at = realloc(s->at, s->room * sizeof(uint32_t));
  if (at != NULL && s->below > 0)
    at[0] = 0;
  if (at != NULL)
    at[0] = 1000000; //!
}
