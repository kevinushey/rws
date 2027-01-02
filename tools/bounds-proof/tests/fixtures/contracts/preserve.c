typedef struct buffer {
  size_t used;
  size_t capacity;
  size_t* records;
} buffer;

typedef struct search {
  buffer* writer;
  size_t next;
} search;

static void clear(search* s)
{
  s->writer->used = 0;
  if (s->writer->records)
    *s->writer->records = 0;
}

RWS_PRESERVES(w, capacity)
void finish(buffer* w)
{
  search s = { 0 };
  s.writer = w;
  clear(&s);
}

static void shorten(search* s)
{
  buffer* out = s->writer;
  if (out->used)
    out->capacity = 0;
}

RWS_PRESERVES(w, capacity)
void changed(buffer* w)
{
  search s = { w, 0 };
  clear(&s);
  w->used = 1;
  shorten(&s);
} //!

void change_count(size_t*);
RWS_PRESERVES(w, capacity)
void pass_member(buffer* w)
{
  change_count(&w->capacity);
} //!

RWS_PRESERVES(w, capacity)
void callback(buffer* w, void (*notify)(buffer*))
{
  notify(w);
} //!

RWS_PRESERVES(w, capacity)
void reset(buffer* w)
{
  memset(w, 0, sizeof(*w));
} //!

RWS_PRESERVES(w, capacity)
void restore(buffer* w, void (*notify)(buffer*))
{
  size_t saved = w->capacity;
  notify(w);
  w->capacity = saved;
}

void check_finish(buffer* w)
{
  size_t before = w->capacity;
  finish(w);
  RWS_BOUND(before == w->capacity);
  RWS_BOUND(w->used == 0); //!
}

void replace(void*);
RWS_PRESERVES(w, capacity)
void overwrite(buffer* w)
{
  /* An untyped call can use the address of the first member as the
     address of the whole object. */
  replace(&w->used);
} //!

RWS_PRESERVES(w, capacity)
void unknown_holder(buffer* w)
{
  search s = { w, 0 };
  replace(&s);
} //!
