typedef struct matrix {
  size_t rows;
  size_t columns RWS_AT_MOST(256);
  size_t used;
  size_t counts[2];
  double* data RWS_HAS(rows * columns);
} matrix;

void use_count(size_t n);
void resize(matrix* m);

static void advance(matrix* m)
{
  if (m->data)
    use_count(m->rows);
  size_t local[2];
  memcpy(local, m->counts, sizeof(local));
  m->used += m->counts[m->used % 2] + local[0];
}

void step(matrix* m)
{
  matrix* local = m;
  advance(local);
}

void dimensions(matrix* m)
{
  size_t rows = m->rows, columns = m->columns, used = m->used;
  step(m);
  RWS_BOUND(rows == m->rows);
  RWS_BOUND(columns == m->columns);
  RWS_BOUND(used == m->used); //!
}

void change_rows(matrix* m)
{
  matrix* local = m;
  local->rows = 0;
}

void changed_rows(matrix* m)
{
  size_t rows = m->rows;
  change_rows(m);
  RWS_BOUND(rows == m->rows); //!
}

void borrow(matrix* m, size_t* out)
{
  *out = m->used;
}

void borrowed(matrix* m)
{
  size_t rows = m->rows;
  borrow(m, &m->rows);
  RWS_BOUND(rows == m->rows); //!
}

void delegate(matrix* m, void (*f)(matrix*))
{
  f(m);
}

void callback_rows(matrix* m)
{
  size_t rows = m->rows;
  delegate(m, resize);
  RWS_BOUND(rows == m->rows); //!
}

void clear_matrix(matrix* m)
{
  memset(m, 0, sizeof(*m));
}

void cleared(matrix* m)
{
  size_t rows = m->rows;
  clear_matrix(m);
  RWS_BOUND(rows == m->rows); //!
}

void change_second(matrix* first, matrix* second)
{
  first->used++;
  second->rows = 0;
}

void both(matrix* m)
{
  size_t rows = m->rows;
  change_second(m, m);
  RWS_BOUND(rows == m->rows); //!
}

RWS_TAKES(values, 1)
void overwrite(matrix* m, size_t* values)
{
  memcpy(&m->rows, values, sizeof(size_t));
}

RWS_TAKES(values, 1)
void overwritten(matrix* m, size_t* values)
{
  size_t rows = m->rows;
  overwrite(m, values);
  RWS_BOUND(rows == m->rows); //!
}

typedef struct sample {
  size_t room;
  size_t n RWS_AT_MOST(room);
  size_t used;
  double* column RWS_HAS(room);
} sample;

void visit(sample* s)
{
  s->used++;
}

/* A copy on just one path to the loop used to hide its capacity. */
RWS_TAKES(other, s->n)
void fill(sample* s, const double* other)
{
  size_t n = s->n;
  if (s->used && n) {
    memcpy(s->column, other, n * sizeof(double));
    visit(s);
  }
  for (size_t i = 0; i < n; i++)
    s->column[i] = 1;
  s->column[s->room] = 2; //!
}

void optional(sample* s)
{
  if (!s) {
    RWS_BOUND(s != NULL); //!
    return;
  }
  if (s->room)
    s->column[0] = 1;
}

void shorten(sample* s)
{
  s->n = 0;
  s->room = 0;
}

void after_shorten(sample* s)
{
  size_t n = s->n;
  if (n) {
    shorten(s);
    s->column[n - 1] = 1; //!
  }
}
