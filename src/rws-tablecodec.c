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

static void arena_init(TC* t, const rws_tc_host* host)
{
  memset(t, 0, sizeof *t);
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

    i32 u = 0;
    for (i32 i = 0; i < nd; i++)
      if (i == 0 || d[i] != d[i - 1])
        d[u++] = d[i];
    if (u > (1 << 24))
      tc_fail(t);
    g->ndict[j] = u;
    g->dict[j] = d;

    for (i32 i = 0; i < n; i++) {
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

bool rws_tc_encode(
  const rws_tc_host* host,
  const rws_tc_column* columns,
  size_t ncol,
  size_t nrow,
  rws_tc_output* out
)
{
  if (!shape_is_coded(ncol, nrow))
    return false;

  TC arena;
  arena_init(&arena, host);
  if (setjmp(arena.jb)) {
    tc_done(&arena);
    return false;
  }
  tc_init_tables();

  Eng g;
  engine_init(&g, &arena, ncol, nrow);
  g.nic = (i32) ncol;
  fit_columns(&g, columns);

  Planner P;
  memset(&P, 0, sizeof P);
  P.g = &g;
  P.t = &arena;
  P.n = g.n;
  P.meta = (Meta*) tc_array(&arena, (size_t) g.maxic, sizeof(Meta));
  P.avail = (u8*) tc_array(&arena, (size_t) g.maxic, 1);
  P.pend = (Op*) tc_array(&arena, (size_t) g.maxic * 2, sizeof(Op));
  P.dep = (u8*) tc_array(&arena, (size_t) g.maxic * g.maxic, 1);
  P.mins = (i32*) tc_array(&arena, ncol + 1, sizeof(i32));
  P.cs_b = (i32*) tc_array(&arena, ncol + 1, sizeof(i32));
  P.cs_r = (i32*) tc_array(&arena, ncol + 1, sizeof(i32));
  for (i32 j = 0; j < g.ncol; j++) {
    P.meta[j].origin = j;
    P.meta[j].mask = P.meta[j].active = -1;
    P.meta[j].label = columns[j].labels > 0;
  }
  rc_enc_init(&g.rc, &arena);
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
  rc_enc_init(&g.rc, &arena);
  io_plan(&g);
  for (i32 k = 0; k < g.nop; k++)
    run_op(&g, &g.op[k]);
  rc_enc_flush(&g.rc);

  /* What was decoded along the way has to be the table, or it is not written. */
  for (i32 j = 0; j < g.ncol; j++) {
    if (!g.def[j] || memcmp(g.D[j], g.S[j], (size_t) g.n * sizeof(i32)) != 0)
      tc_fail(&arena);
  }
  for (i32 i = 0; i < g.n; i++)
    if ((g.outrow ? g.origpos[g.outrow[i]] : g.origpos[i]) != i)
      tc_fail(&arena);

  out->size = 0;
  bool written = rws_tc_reserve(host, out, g.rc.len);
  if (written) {
    memcpy(out->bytes, g.rc.buf, g.rc.len);
    out->size = g.rc.len;
  }
  tc_done(&arena);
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
  if (!shape_is_coded(ncol, nrow))
    return false;

  TC arena;
  arena_init(&arena, host);
  if (setjmp(arena.jb)) {
    tc_done(&arena);
    return false;
  }
  tc_init_tables();

  Eng g;
  engine_init(&g, &arena, ncol, nrow);
  rc_dec_init(&g.rc, &arena, bytes, size);
  io_plan(&g);
  for (i32 k = 0; k < g.nop; k++)
    run_op(&g, &g.op[k]);

  for (i32 j = 0; j < g.ncol; j++) {
    if (!g.def[j])
      tc_fail(&arena);
    const i32* d = g.D[j];
    for (i32 i = 0; i < g.n; i++) {
      i32 v = d[g.outrow ? g.outrow[i] : i];
      if (v == NA)
        columns[j].values[i] = RWS_TC_MISSING;
      else if (g.ndict[j])
        columns[j].values[i] = g.dict[j][idx(v, g.ndict[j])];
      else
        columns[j].values[i] = (i64) v + g.offset[j];
    }
  }
  tc_done(&arena);
  return true;
}
