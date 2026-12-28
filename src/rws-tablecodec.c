#include <string.h>

#include "rws-tablecodec.h"

/*
 * The model of a table. A planner (rws-tablecodec-plan.h, the writer's
 * side only) looks for the structure of the columns: clock times and dates,
 * sums and whole-number combinations, the key that the rows are grouped
 * by, the order that they were sorted in, and for each column the context
 * that tells most about it. It writes what it found as a list of
 * operations at the head of the stream. The models (rws-tablecodec-model.h)
 * follow that list on both sides, with integers only, so that a reader
 * needs nothing but the stream and comes out the same on every platform.
 */
#include "rws-tablecodec-plan.h"

bool rws_tc_reserve(const rws_tc_host* host, rws_tc_output* out, size_t n)
{
  if (out->capacity - out->size >= n)
    return true;

  size_t capacity = out->capacity < 4096 ? 4096 : 2 * out->capacity;
  if (capacity - out->size < n)
    capacity = out->size + n;

  uint8_t* bytes = host->allocate(host->self, capacity);
  if (bytes == NULL)
    return false;

  if (out->size != 0)
    memcpy(bytes, out->bytes, out->size);
  if (out->bytes != NULL)
    host->release(host->self, out->bytes);
  out->bytes = bytes;
  out->capacity = capacity;
  return true;
}

static bool shape_is_coded(size_t ncol, size_t nrow)
{
  return ncol >= 1 && ncol <= 512 && nrow >= 256 && nrow <= ((size_t) 1 << 28);
}

/*
 * Whether a table is one to plan. The planner tries the contexts of each
 * column against the others on up to 80,000 rows, so its time grows with
 * the columns times the columns it can try: about a minute for 64 columns
 * of 4,096 rows, three for 128, twelve for 22 columns of 128,598 rows, and
 * 96 columns of 83,652 were not done in fourteen. A table is declined
 * here where tables like those measured would use up plan_work_limit(),
 * so that it is not declined there after half an hour of work.
 */
static bool shape_is_planned(size_t ncol, size_t nrow)
{
  uint64_t rows = nrow < 80000 ? nrow : 80000;
  return ncol * rows * (32 + ncol) / 32 <= 8000000;
}

/*
 * What a reader may compute for a table, in the units of tc_work(): 4,096
 * for each value. The plans that a planner makes have been seen to take
 * 180 at most, and that of flights (336,776 rows, 19 columns) 100.
 */
static uint64_t decode_work_limit(size_t ncol, size_t nrow)
{
  return UINT64_C(100000000) + (uint64_t) ncol * nrow * 4096;
}

/*
 * What a writer may compute for a table: besides what a reader may, the
 * trials of the planner, which are of 80,000 rows at most. A core does
 * about sixty million units a second, and flights takes 1.7e10 in four
 * minutes; past the limit, which is half an hour or so, the table is
 * declined.
 */
static uint64_t plan_work_limit(size_t ncol, size_t nrow)
{
  return UINT64_C(100000000000) + decode_work_limit(ncol, nrow);
}

/* See rws_tc_test_work(). */
static uint64_t test_plan_work, test_decode_work;

void rws_tc_test_work(uint64_t plan, uint64_t decode, uint64_t before[2])
{
  before[0] = test_plan_work;
  before[1] = test_decode_work;
  test_plan_work = plan;
  test_decode_work = decode;
}

static uint64_t within(uint64_t limit, uint64_t test)
{
  return test != 0 && test < limit ? test : limit;
}

static void arena_init(TC* t, const rws_tc_host* host)
{
  memset(t, 0, sizeof *t);
  t->work_limit = UINT64_MAX;
  t->allocate = host->allocate;
  t->release = host->release;
  t->poll = host->poll;
  t->self = host->self;
}

static void engine_init(Eng* g, TC* t, size_t ncol, size_t nrow)
{
  memset(g, 0, sizeof *g);
  g->tc = t;
  g->n = (i32) nrow;
  g->ncol = (i32) ncol;
  g->maxic = (i32) ncol * 6 + 64;
  g->S = (i32**) tc_array(t, (size_t) g->maxic, sizeof(i32*));
  g->D = (i32**) tc_array(t, (size_t) g->maxic, sizeof(i32*));
  g->def = (u8*) tc_array(t, (size_t) g->maxic, 1);
  g->offset = (i64*) tc_array(t, ncol + 1, sizeof(i64));
  g->ndict = (i32*) tc_array(t, ncol + 1, sizeof(i32));
  g->dict = (i64**) tc_array(t, ncol + 1, sizeof(i64*));
}

static int compare_values(const void* a, const void* b)
{
  i64 x = *(const i64*) a, y = *(const i64*) b;
  return x < y ? -1 : x > y;
}

/* Each column as 32-bit numbers: as it is, less its minimum, or as the ranks of its values. */
static void fit_columns(Eng* g, const rws_tc_column* columns)
{
  TC* t = g->tc;
  i32 n = g->n;

  for (i32 j = 0; j < g->ncol; j++) {
    const i64* v = columns[j].values;
    i64 lo = INT64_MAX, hi = INT64_MIN;
    tc_scan(t, 2 * (u64) n);
    for (i32 i = 0; i < n; i++) {
      if (v[i] == RWS_TC_MISSING)
        continue;
      if (v[i] < lo)
        lo = v[i];
      if (v[i] > hi)
        hi = v[i];
    }
    if (lo > hi)
      lo = hi = 0;

    i32* x = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
    g->S[j] = x;
    if (lo > INT32_MIN / 2 && hi < INT32_MAX / 2) {
      for (i32 i = 0; i < n; i++)
        x[i] = v[i] == RWS_TC_MISSING ? NA : (i32) v[i];
      continue;
    }
    if ((u64) hi - (u64) lo < (u64) INT32_MAX / 2) {
      g->offset[j] = lo;
      for (i32 i = 0; i < n; i++)
        x[i] = v[i] == RWS_TC_MISSING ? NA : (i32) (v[i] - lo);
      continue;
    }

    i64* d = (i64*) tc_array(t, (size_t) n + 1, sizeof(i64));
    i32 nd = 0;
    for (i32 i = 0; i < n; i++)
      if (v[i] != RWS_TC_MISSING)
        d[nd++] = v[i];
    qsort(d, (size_t) nd, sizeof(i64), compare_values);
    // a sort is counted once it is done: there is no stopping it before
    tc_scan(t, (u64) n + (u64) nd * (u64) (ilog2((u32) nd) + 1));

    i32 u = 0;
    for (i32 i = 0; i < nd; i++)
      if (i == 0 || d[i] != d[i - 1])
        d[u++] = d[i];
    if (u > (1 << 24))
      tc_fail(t);
    g->ndict[j] = u;
    g->dict[j] = d;

    u64 steps = (u64) ilog2((u32) u) + 1;
    for (i32 i = 0; i < n; i++) {
      // a search for each row, counted and stopped as the rows go by
      if ((i & 0xFFFF) == 0)
        tc_scan(t, (u64) (n - i < 0x10000 ? n - i : 0x10000) * steps);
      if (v[i] == RWS_TC_MISSING) {
        x[i] = NA;
        continue;
      }
      i32 a = 0, b = u - 1;
      while (a < b) {
        i32 m = (a + b) / 2;
        if (d[m] < v[i])
          a = m + 1;
        else
          b = m;
      }
      x[i] = a;
    }
  }
}

/* What a decoded number stands for in its column. */
static i64 column_value(const Eng* g, i32 j, i32 v)
{
  if (v == NA)
    return RWS_TC_MISSING;
  if (g->ndict[j]) {
    /* a rank that the stream made up names no value of the column */
    if (v < 0 || v >= g->ndict[j])
      tc_fail(g->tc);
    return g->dict[j][v];
  }

  /* an offset that the stream made up may carry the sum past 64 bits */
  return (i64) ((u64) (i64) v + (u64) g->offset[j]);
}

/*
 * Decodes the bytes into 'columns'; or, given the columns 'expected'
 * instead, tells whether the bytes decode to them.
 *
 * What a reader may be made to hold and to do is bounded by the shape of
 * the table and not by the bytes. With n rows and c columns, the memory is
 * at most
 *
 *   4 n (6 c + 64)   the columns of the plan, 32 bits a value
 *   + 8 n c          the values of columns that needed more than 32 bits
 *   + 2,144 n        the orders of the rows, and the keys of the model at work
 *   + 800 MiB        the tables of the model at work, which do not grow with n
 *
 * bytes, which is n (32 c + 2,400) + 800 MiB, and far less for the plans a
 * planner makes: flights (336,776 rows, 19 columns) takes 382 MiB, most of
 * it the tables of its choice of labels. The time is that of at most
 * 6 c + 73 operations, each a pass over the rows, which among them look
 * up no more contexts and statistics and rank no more labels than
 * decode_work_limit() allows: some twenty times what a planner asks for.
 * Besides, the choices
 * of labels look at no more than CHOICE_MAX_STEPS labels in all, and the
 * order of the rows moves a row past no more than 64 others on average.
 */
static bool decode_in(
  TC* arena,
  const uint8_t* bytes,
  size_t size,
  rws_tc_column* columns,
  const rws_tc_column* expected,
  size_t ncol,
  size_t nrow
)
{
  /* The arena is the caller's, which frees what it holds after a jump back
     to here: one of this function's own, changed since setjmp(), would
     have no value to go by then. */
  if (setjmp(arena->jb))
    return false;
  tc_init_tables();

  Eng g;
  engine_init(&g, arena, ncol, nrow);
  rc_dec_init(&g.rc, arena, bytes, size);
  io_plan(&g);
  for (i32 k = 0; k < g.nop; k++)
    run_op(&g, &g.op[k]);
  if (g.rc.pos != g.rc.len || g.rc.code != 0)
    tc_fail(arena);

  for (i32 j = 0; j < g.ncol; j++) {
    if (!g.def[j])
      tc_fail(arena);

    const i32* d = g.D[j];
    for (i32 i = 0; i < g.n; i++) {
      tc_poll(arena);
      i64 value = column_value(&g, j, d[g.outrow ? g.outrow[i] : i]);
      if (expected == NULL)
        columns[j].values[i] = value;
      else if (expected[j].values[i] != value)
        tc_fail(arena);
    }
  }
  return true;
}

static bool decode_table(
  const rws_tc_host* host,
  const uint8_t* bytes,
  size_t size,
  rws_tc_column* columns,
  const rws_tc_column* expected,
  size_t ncol,
  size_t nrow
)
{
  if (!shape_is_coded(ncol, nrow))
    return false;

  TC arena;
  arena_init(&arena, host);
  arena.work_limit = within(decode_work_limit(ncol, nrow), test_decode_work);
  bool decoded = decode_in(&arena, bytes, size, columns, expected, ncol, nrow);
  tc_done(&arena);
  return decoded;
}

/* As decode_in() has it, the arena is the caller's. */
static bool encode_in(
  TC* arena,
  const rws_tc_host* host,
  const rws_tc_column* columns,
  size_t ncol,
  size_t nrow,
  rws_tc_output* out
)
{
  if (setjmp(arena->jb))
    return false;
  tc_init_tables();

  Eng g;
  engine_init(&g, arena, ncol, nrow);
  g.nic = (i32) ncol;
  fit_columns(&g, columns);

  Planner P;
  memset(&P, 0, sizeof P);
  P.g = &g;
  P.t = arena;
  P.n = g.n;
  P.meta = (Meta*) tc_array(arena, (size_t) g.maxic, sizeof(Meta));
  P.avail = (u8*) tc_array(arena, (size_t) g.maxic, 1);
  P.pend = (Op*) tc_array(arena, (size_t) g.maxic * 2, sizeof(Op));
  P.dep = (u8*) tc_array(arena, (size_t) g.maxic * g.maxic, 1);
  P.mins = (i32*) tc_array(arena, ncol + 1, sizeof(i32));
  P.cs_a = (i32*) tc_array(arena, ncol + 1, sizeof(i32));
  P.cs_b = (i32*) tc_array(arena, ncol + 1, sizeof(i32));
  P.cs_r = (i32*) tc_array(arena, ncol + 1, sizeof(i32));
  for (i32 j = 0; j < g.ncol; j++) {
    P.meta[j].origin = j;
    P.meta[j].mask = P.meta[j].active = -1;
    P.meta[j].label = columns[j].labels > 0;
  }
  rc_enc_init(&g.rc, arena);
  g.rc.enc = 2;
  plan_table(&P);

  /* Encode as a reader will decode: from nothing but the plan. */
  for (i32 c = 0; c < g.maxic; c++) {
    g.D[c] = NULL;
    g.def[c] = 0;
  }
  for (int k = 0; k < MAXTRAV; k++)
    g.trav[k] = NULL;
  g.outrow = NULL;
  g.choice_steps = 0;
  rc_enc_init(&g.rc, arena);
  io_plan(&g);
  for (i32 k = 0; k < g.nop; k++)
    run_op(&g, &g.op[k]);
  rc_enc_flush(&g.rc);

  /* What was decoded along the way has to be the table, or it is not written. */
  for (i32 j = 0; j < g.ncol; j++) {
    if (!g.def[j] || memcmp(g.D[j], g.S[j], (size_t) g.n * sizeof(i32)) != 0)
      tc_fail(arena);
  }
  for (i32 i = 0; i < g.n; i++)
    if ((g.outrow ? g.origpos[g.outrow[i]] : g.origpos[i]) != i)
      tc_fail(arena);

  out->size = 0;
  bool written = rws_tc_reserve(host, out, g.rc.len);
  if (written) {
    memcpy(out->bytes, g.rc.buf, g.rc.len);
    out->size = g.rc.len;
  }
  return written;
}

bool rws_tc_plans(size_t ncol, size_t nrow)
{
  return shape_is_coded(ncol, nrow) && shape_is_planned(ncol, nrow);
}

bool rws_tc_encode(
  const rws_tc_host* host,
  const rws_tc_column* columns,
  size_t ncol,
  size_t nrow,
  rws_tc_output* out
)
{
  if (!rws_tc_plans(ncol, nrow))
    return false;

  TC arena;
  arena_init(&arena, host);
  arena.work_limit = within(plan_work_limit(ncol, nrow), test_plan_work);
  bool written = encode_in(&arena, host, columns, ncol, nrow, out);
  tc_done(&arena);

  /*
   * The check above trusts the planner's own copy of the table and the
   * models to read no more of it than a reader has. Reading the bytes back
   * trusts neither: it costs about what a load does, a small part of what
   * the planning did.
   */
  if (written && !decode_table(host, out->bytes, out->size, NULL, columns, ncol, nrow)) {
    out->size = 0;
    written = false;
  }
  return written;
}

bool rws_tc_decode(
  const rws_tc_host* host,
  const uint8_t* bytes,
  size_t size,
  rws_tc_column* columns,
  size_t ncol,
  size_t nrow
)
{
  return decode_table(host, bytes, size, columns, NULL, ncol, nrow);
}
