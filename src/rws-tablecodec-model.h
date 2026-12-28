// Table codec: the models. Each function here runs the same way when
// encoding and decoding: it reads the columns decoded so far (g->D) and the
// true values (g->S) only at the point where a value is coded.
#ifndef TC_MODEL_H
#define TC_MODEL_H
#include "rws-tablecodec-base.h"

static const int zero[3] = {0, 0, 0};
// a / b rounded down, for b above zero. Not by the sign of a % b: where b is
// a constant power of two, MSVC 19.44 at /O2 takes the sign of a for it,
// and a multiple of b below zero then comes out one less.
static inline i64 floor_div(i64 a, i64 b)
{
  i64 q = a / b;
  return q * b > a ? q - 1 : q;
}
typedef struct {
  i32 ic, base, div;
} Atom;
typedef struct {
  i32 natom;
  i32 atom[3];
  i32 rate;
} StatSpec;
enum { T_ATOM, T_MEAN, T_LAST, T_EXACT };
typedef struct {
  i32 nterm;
  i32 kind[3];
  i32 idx[3];
} CtxSpec;

#define CS_MAXATOM 64
#define CS_MAXSTAT 64
typedef struct {
  i32 dst, active, trav;
  i32 nbits, rbase, cyc, vmin, scale;
  int steady;
  i32 has_center, center_kind, center_rate, fallback;
  StatSpec cstat;
  i32 clip_lo, clip_hi;
  i32 natom;
  Atom* atom;
  i32 nstat;
  StatSpec* stat;
  i32 nctx;
  CtxSpec* ctx;
  CtxSpec msel[2];
  i32 msize[2];
  i32 skip; // experiments only: not coded at all
} CodeSpec;

#define W_MAXE 6
#define W_MAXA 8
typedef struct {
  i32 ne;
  struct {
    i32 ic, label, bits, min;
  } e[W_MAXE];
  i32 tic, tmin, tbits, period;
  i32 na;
  struct {
    i32 ic, label, cyc, bits, min;
    i32 ncen;
    i32 cen[2]; // key of the mean used in a new group: 0..ne-1 key columns, then earlier attributes
  } a[W_MAXA];
  i32 gid;
} WSpec;

typedef struct {
  i32 dst, active, trav;
  i32 nlab, lbits;
  i32 part, npart;
  i32 a1, n1;
  i32 a2, n2;
  i32 gid, ngroup;
  i32 t1, t2, t2min, t2span;
  i32 t3; // what is added to t2 to give when the row really happened, or -1
  i32 ncls;
  i32* cls;
} ChoiceSpec;

typedef struct {
  i32 nkey;
  struct {
    i32 ic, grouped, na_last;
  } key[4];
  i32 ngv;
  i32* gv;
  i32 a1, a2, u, gid; // columns that tell which of two rows in a tie comes first
} PermSpec;

enum { OP_CONST, OP_W, OP_CODE, OP_CHOICE, OP_TRAV, OP_HHMM, OP_YMD, OP_ADDMOD, OP_LIN, OP_DIV, OP_MOD, OP_NEED, OP_COALESCE, OP_PERM, OP_CLASS_RUNS, OP_KINDS };
#define OP_MAXARG 12
typedef struct {
  i32 kind;
  i32 a[OP_MAXARG];
  void* spec;
#ifdef TC_STATS
  const char* label;
  double bits[8];
#endif
} Op;

#define MAXTRAV 8
typedef struct Eng Eng;
struct Eng {
  TC* tc;
  Coder rc;
  i32 n;
  i32 ncol, nic, maxic;
  i32** S; // true values (encoder), in working order
  i32** D; // decoded values
  u8* def;
  i32* trav[MAXTRAV];
  i32* origpos; // encoder: where each working row was
  i32* outrow;  // the working row of each original row; NULL when the order was kept
  i32 nop, capop;
  Op* op;
  // column fit
  i64* offset;
  i32* ndict;
  i64** dict;
  // planner hooks
  void (*probe)(Eng* g, const CodeSpec* s, i32 row, i64 resid, const i32* av, Ew* const* es);
  void* probe_arg;
  i32 trial_rows; // a planner's trial: stop after so many
  i64 choice_steps; // labels looked at by the choices of the table, so far
};

static i32* col_use(Eng* g, i32 ic)
{
  if (ic < 0 || ic >= g->nic || !g->def[ic])
    tc_fail(g->tc);
  return g->D[ic];
}
static i32* col_new(Eng* g, i32 ic)
{
  if (ic < 0 || ic >= g->nic || g->def[ic])
    tc_fail(g->tc);
  if (!g->D[ic]) {
    g->D[ic] = (i32*) tc_array(g->tc, (size_t) g->n + 1, sizeof(i32));
    tc_pin(g->D[ic]);
  }
  g->def[ic] = 1;
  return g->D[ic];
}
static inline i32 idx(i32 v, i32 n)
{
  return v >= 0 && v < n ? v : 0;
}
static inline i32 to_i32(i64 v)
{
  return v > INT32_MAX ? INT32_MAX : v <= INT32_MIN ? INT32_MIN + 1 : (i32) v;
}

// ---------------------------------------------------------------- sorting rows
// the keys of a grouping at most, and the date that a planner sorts by after them
typedef struct {
  int nk;
  const i32* col[W_MAXE + 1];
  const i32* rank[W_MAXE + 1]; // optional map applied through a lookup done by the caller
} SortKey;
static inline int row_cmp(const SortKey* k, i32 x, i32 y)
{
  for (int j = 0; j < k->nk; j++) {
    i32 u = k->col[j][x], v = k->col[j][y];
    if (u != v) {
      // missing values last
      if (u == NA)
        return 1;
      if (v == NA)
        return -1;
      return u < v ? -1 : 1;
    }
  }
  return 0;
}
// stable merge sort of row indexes
static void sort_rows(TC* t, i32* a, i32 n, const SortKey* k)
{
  i32* tmp = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
  for (i32 w = 1; w < n; w *= 2) {
    for (i32 lo = 0; lo < n; lo += 2 * w) {
      i32 mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
      i32 i = lo, j = mid, o = lo;
      // a reader sorts the rows of a table too, and can be stopped as
      // it does: the last merges are of all the rows
      while (i < mid && j < hi) {
        tc_poll(t);
        tmp[o++] = row_cmp(k, a[j], a[i]) < 0 ? a[j++] : a[i++];
      }
      while (i < mid)
        tmp[o++] = a[i++];
      while (j < hi)
        tmp[o++] = a[j++];
    }
    memcpy(a, tmp, (size_t) n * sizeof(i32));
    if (w > n / 2)
      break;
  }
  tc_free(t, tmp);
}

// ---------------------------------------------------------------- one column, with chosen contexts
static inline i32 atom_value(const Eng* g, const Atom* a, i32 row)
{
  i32 v = g->D[a->ic][row];
  if (v == NA)
    return 0;
  // div below zero: how far from the base, exactly up to -div and by its size past that
  if (a->div < 0)
    return 1024 + fbucket((i32) clip64((i64) v - a->base, -(1 << 30), 1 << 30), -a->div);
  i64 q = ((i64) v - a->base) / a->div;
  return 1 + (i32) clip64(q, 0, 1 << 22);
}
static inline u64 term_value(const CtxSpec* c, int j, const i32* av, Ew* const* es)
{
  i32 k = c->idx[j];
  switch (c->kind[j]) {
  case T_ATOM:
    return (u64) av[k];
  case T_MEAN:
    return es[k]->n ? (u64) (fbucket(ew_mean(es[k]), 8) + 256) : 0;
  case T_LAST:
    return es[k]->last == NA ? 0 : (u64) (fbucket(es[k]->last, 4) + 256);
  default:
    return es[k]->last == NA ? 0 : (u64) (u32) es[k]->last + 1;
  }
}
static inline u64 ctx_hash(const CtxSpec* c, int which, const i32* av, Ew* const* es)
{
  u64 h = (u64) which + 1;
  for (int j = 0; j < c->nterm; j++)
    h = hmix(h, term_value(c, j, av, es));
  return h;
}
static inline u64 stat_key(const StatSpec* s, int which, const i32* av)
{
  u64 h = (u64) which + 77;
  for (int j = 0; j < s->natom; j++)
    h = hmix(h, (u64) av[s->atom[j]]);
  return h;
}
static int msel_value(const CtxSpec* c, i32 size, const i32* av, Ew* const* es)
{
  if (c->nterm < 1 || size <= 1)
    return 0;
  if (c->kind[0] == T_ATOM)
    return clip(av[c->idx[0]], 0, size - 1);
  Ew* e = es[c->idx[0]];
  return e->n ? clip(lbucket(ew_mean(e)) + 12, 0, size - 1) : 0;
}
// The keys that the statistics of one column may hold: a few for each row.
static size_t stats_room(i32 rows)
{
  return (size_t) rows * 4 + 65536;
}
#ifndef TC_TABLE_BITS
#define TC_TABLE_BITS 19
#endif
static int table_bits(i64 rows, int nbits)
{
  i64 nodes = rows * nbits;
  int b = 10;
  while (b < TC_TABLE_BITS && ((i64) 1 << b) < nodes)
    b++;
  return b;
}

static void code_column(Eng* g, const CodeSpec* s)
{
#ifdef TC_MAIN
  if (s->skip) {
    i32* d = col_new(g, s->dst);
    memcpy(d, g->S[s->dst], (size_t) g->n * sizeof(i32));
    return;
  }
#endif
  TC* t = g->tc;
  Coder* c = &g->rc;
  size_t mark = tc_mark(t);
  i32 n = g->n;
  // A planner's probes and trials count what the column takes and keep
  // none of it: a column of every row would be made, and cleared, for
  // the few thousand rows of each.
  i32* dst = g->probe || g->trial_rows ? NULL : col_new(g, s->dst);
  const i32* active = s->active >= 0 ? col_use(g, s->active) : NULL;
  if (s->trav < 0 || s->trav >= MAXTRAV || !g->trav[s->trav])
    tc_fail(t);
  const i32* trav = g->trav[s->trav];
  for (int k = 0; k < s->natom; k++)
    col_use(g, s->atom[k].ic);

  BM m;
  int msize[3] = {1, s->msize[0], s->msize[1]};
  if (c->enc != 2)
    bm_init(t, &m, s->nctx, table_bits(g->trial_rows && g->trial_rows < n ? g->trial_rows : n, s->nbits), s->nbits, 3, msize, 0);
  if (c->enc != 2 && s->steady)
    m.visits = (u8*) tc_array(t, (size_t) m.nctx << m.bits, 1);
  i32 coded = 0, passed = 0;
  Stats st, cst;
  stats_init(t, &st);
  stats_init(t, &cst);
  stats_limit(&st, stats_room(n));
  i32* av = (i32*) tc_array(t, (size_t) s->natom + 1, sizeof(i32));
  Ew** es = (Ew**) tc_array(t, (size_t) s->nstat + 1, sizeof(Ew*));
  u64 cx[BM_MAXC];
  i64 glast = s->fallback;
  const i32* src = c->enc ? g->S[s->dst] : NULL;

  for (i32 q = 0; q < n; q++) {
    i32 i = trav[q];
    // A trial of a few rows may pass over all those that have no value
    // to reach them, and a planner makes many trials.
    tc_poll(t);
    if (active && active[i] != 0) {
      if (dst)
        dst[i] = NA;
      passed++;
      continue;
    }
    if (g->trial_rows && coded++ >= g->trial_rows)
      break;
    // a statistic is looked up as a context is, whatever codes the row
    tc_work(t, (u64) s->nstat + 1);
    for (int k = 0; k < s->natom; k++)
      av[k] = atom_value(g, &s->atom[k], i);
    for (int k = 0; k < s->nstat; k++)
      es[k] = stats_at(&st, stat_key(&s->stat[k], k, av));
    i64 center = s->fallback;
    Ew* ce = NULL;
    if (s->has_center) {
      ce = stats_at(&cst, stat_key(&s->cstat, 0, av));
      if (s->center_kind == 0)
        center = ce->n ? (i64) ew_mean(ce) + s->fallback : glast;
      else
        center = ce->last != NA ? ce->last : glast;
    }
    for (int k = 0; k < s->nctx; k++)
      cx[k] = ctx_hash(&s->ctx[k], k, av, es);
    int ms[3] = {0, msel_value(&s->msel[0], s->msize[0], av, es), msel_value(&s->msel[1], s->msize[1], av, es)};

    i64 r = 0;
    if (c->enc) {
      r = (i64) src[i] - center;
      if (s->cyc > 0)
        r = wrap(r + s->cyc / 2, s->cyc) - s->cyc / 2;
    }
    if (c->enc == 2) {
      if (g->probe)
        g->probe(g, s, i, r, av, es);
    } else {
      u32 sym = bm_tree(&m, c, cx, ms, s->nbits, (u32) (r - s->rbase));
      r = (i64) sym + s->rbase;
    }
    i64 v = center + r;
    if (s->cyc > 0)
      v = (i64) s->vmin + wrap(v - s->vmin, s->cyc);
    i32 value = to_i32(v);
    if (value == NA)
      value = NA + 1;
    if (dst)
      dst[i] = value;

    i32 x = (i32) clip64(r, s->clip_lo, s->clip_hi) * s->scale;
    for (int k = 0; k < s->nstat; k++)
      ew_update(es[k], x, s->stat[k].rate);
    if (ce) {
      ew_update(ce, (i32) clip64((i64) value - s->fallback, -(1 << 22), 1 << 22), s->center_rate);
      ce->last = value;
    }
    glast = value;
  }
  tc_scan(t, (u64) passed);
  tc_release(t, mark);
}

// ---------------------------------------------------------------- candidates
#define NOCAND INT32_MAX
static int cand_sig(const i32* cand, int k, int* usable)
{
  int sig = 0;
  for (int j = 0; j < k; j++) {
    usable[j] = cand[j] != NOCAND;
    for (int i = 0; i < j && usable[j]; i++)
      if (cand[i] == cand[j])
        usable[j] = 0;
    sig |= usable[j] << j;
  }
  return sig;
}
static int cand_symbol(const i32* cand, const int* usable, int k, i32 v)
{
  for (int j = 0; j < k; j++)
    if (usable[j] && cand[j] == v)
      return j;
  return k;
}

// ---------------------------------------------------------------- rows grouped by a key, in order of time
// The working order sorts rows by key columns, then time. A row either
// continues the group of the row before or starts one; attributes mostly
// repeat a value seen in the group before.
#define W_NCAND 5
// How far a value is above the least of its column, within the bits the
// column was given: a stream can make no more of it than that.
static inline i32 above(i32 v, i32 min, int bits)
{
  return (i32) clip64((i64) v - min, 0, ((i64) 1 << bits) - 1);
}
// The symbol for a true value: what the encoder takes from the source.
static inline u32 symbol_of(i32 truth, i32 base)
{
  return (u32) truth - (u32) base;
}
static void code_wstage(Eng* g, const WSpec* w, double* acct)
{
  TC* t = g->tc;
  Coder* c = &g->rc;
  size_t mark = tc_mark(t);
  i32 n = g->n;
  (void) acct;
  i32* E[W_MAXE];
  i32* A[W_MAXA];
  for (int j = 0; j < w->ne; j++)
    E[j] = col_new(g, w->e[j].ic);
  i32* T = w->tic >= 0 ? col_new(g, w->tic) : NULL;
  for (int a = 0; a < w->na; a++)
    A[a] = col_new(g, w->a[a].ic);
  i32* gid = col_new(g, w->gid);

  int one[1] = {1};
  BM mSame, mE[W_MAXE], mT0, mGap, mF[W_MAXA], mR[W_MAXA], mN[W_MAXA], mM[W_MAXA];
  int ebits[W_MAXE], abits[W_MAXA];
  int dry = c->enc == 2;
  if (!dry)
    bm_init(t, &mSame, 8, table_bits(n, 1), 1, 1, one, 0);
  for (int j = 0; j < w->ne; j++) {
    ebits[j] = w->e[j].bits;
    if (!dry)
      bm_init(t, &mE[j], 6, table_bits(n / 8 + 1024, ebits[j]), ebits[j], 1, one, 0);
  }
  int gsel[1 + 1] = {1, 8};
  if (T && !dry) {
    bm_init(t, &mT0, 3, table_bits(n / 8 + 1024, w->tbits), w->tbits, 1, one, 0);
    bm_init(t, &mGap, 12, table_bits(n, w->tbits), w->tbits, 2, gsel, 0);
  }
  for (int a = 0; a < w->na; a++) {
    // a difference needs one more bit than a value
    abits[a] = w->a[a].label || w->a[a].cyc ? w->a[a].bits : w->a[a].bits + 1;
    if (dry)
      continue;
    bm_init(t, &mF[a], 12, table_bits(n, 3), 3, 1, one, 0);
    bm_init(t, &mR[a], 6, table_bits(n / 4 + 1024, abits[a]), abits[a], 1, one, 0);
    bm_init(t, &mN[a], 6, table_bits(n / 8 + 1024, w->a[a].bits), w->a[a].bits, 1, one, 0);
    bm_init(t, &mM[a], 5, table_bits(n / 8 + 1024, abits[a]), abits[a], 1, one, 0);
  }
  Stats means;
  stats_init(t, &means);
  Map byphase, byprev;
  map_init(t, &byphase, 16);
  map_init(t, &byprev, 16);

  i32 tspan = T ? (i32) (((i64) 1 << w->tbits) - 1) : 0;
  i32 gaps[8] = {0};
  i32 fl[W_MAXA][3], dv[W_MAXA][3], pgv[W_MAXA];
  for (int a = 0; a < W_MAXA; a++) {
    pgv[a] = 0;
    for (int k = 0; k < 3; k++)
      fl[a][k] = 7, dv[a][k] = NOCAND;
  }
  i32 run = 0, group = -1;

  for (i32 i = 0; i < n; i++) {
    tc_poll(t);
    i32 p = i - 1;
    i32 e0q = 0;
    // ---- the group of the row before?
    int same = 0;
#ifdef TC_STATS
    c->acct = &acct[0];
#endif
    if (i > 0) {
      i32 L = T ? above(T[p], w->tmin, w->tbits) : 0;
      i32 room = tspan - L;
      i32 gp = gaps[0];
      i32 pe = above(E[0][p], w->e[0].min, ebits[0]) >> (ebits[0] > 6 ? ebits[0] - 6 : 0);
      u64 cx[8] = {
        H2(1, 0),
        H3(2, (u64) (room < 16 ? room : 16), (u64) (gp < 8 ? gp : 8)),
        H2(3, (u64) L),
        H3(4, (u64) L, (u64) pe),
        H3(5, (u64) (run < 8 ? run : 8 + ilog2((u32) run)), (u64) (gp < 8 ? gp : 8)),
        H4(6, (u64) gaps[0], (u64) gaps[1], (u64) gaps[2]),
        H3(7, (u64) pe, (u64) (room < 8 ? room : 8)),
        H3(8, (u64) (gp > room), (u64) ((i64) gaps[0] + gaps[1] > room)),
      };
      int truth = 0;
      if (c->enc) {
        truth = 1;
        for (int j = 0; j < w->ne; j++)
          truth &= g->S[w->e[j].ic][i] == g->S[w->e[j].ic][p];
      }
      same = bm_code(&mSame, c, cx, zero, 0, truth);
    }
    if (same) {
      for (int j = 0; j < w->ne; j++)
        E[j][i] = E[j][p];
      run++;
    } else {
      int sp = i > 0;
      for (int j = 0; j < w->ne; j++) {
        i32 pv = i > 0 ? E[j][p] : w->e[j].min;
        i32 pvq = above(pv, w->e[j].min, ebits[j]) >> (ebits[j] > 6 ? ebits[j] - 6 : 0);
        i32 first = j > 0 ? E[0][i] : 0, before = j > 0 ? E[j - 1][i] : 0;
        u64 cx[6] = {
          H2(1, (u64) sp),
          H3(2, (u64) sp, (u64) (u32) first),
          H3(3, (u64) sp, (u64) (u32) before),
          H3(4, (u64) sp, (u64) pvq),
          H3(5, (u64) (u32) first, (u64) (u32) before),
          H3(6, (u64) sp, (u64) (run < 4 ? run : 4)),
        };
        // within the same prefix a number can only grow
        int delta = sp && !w->e[j].label;
        i32 base = delta ? pv : w->e[j].min;
        u32 sym = bm_tree(&mE[j], c, cx, zero, ebits[j], c->enc ? symbol_of(g->S[w->e[j].ic][i], base) : 0);
        E[j][i] = to_i32((i64) base + sym);
        sp = sp && E[j][i] == pv;
      }
      run = 0;
      group++;
      memset(gaps, 0, sizeof gaps);
      for (int a = 0; a < w->na; a++) {
        if (i > 0)
          pgv[a] = above(A[a][p], w->a[a].min, w->a[a].bits);
        for (int k = 0; k < 3; k++)
          fl[a][k] = 7, dv[a][k] = NOCAND;
      }
    }
    gid[i] = group;
    e0q = above(E[0][i], w->e[0].min, ebits[0]) >> (ebits[0] > 6 ? ebits[0] - 6 : 0);
    i32 elast = E[w->ne - 1][i];

    // ---- time
#ifdef TC_STATS
    c->acct = &acct[1];
#endif
    i32 gap = 0, L = 0, phase = 0;
    if (T) {
      if (!same) {
        u64 cx[3] = {H2(1, 0), H2(2, (u64) e0q), H2(3, (u64) (u32) elast)};
        u32 sym = bm_tree(&mT0, c, cx, zero, w->tbits, c->enc ? symbol_of(g->S[w->tic][i], w->tmin) : 0);
        T[i] = to_i32((i64) w->tmin + sym);
      } else {
        i32 Lp = above(T[p], w->tmin, w->tbits);
        i32 ph = w->period ? wrap(T[p], w->period) : 0;
        u64 h7 = 7;
        for (int k = 0; k < 7; k++)
          h7 = hmix(h7, (u64) gaps[k]);
        i64 s6 = (i64) gaps[0] + gaps[1] + gaps[2] + gaps[3] + gaps[4] + gaps[5];
        u64 cx[12] = {
          H2(1, 0),
          H2(2, (u64) gaps[0]),
          H3(3, (u64) gaps[0], (u64) gaps[1]),
          H4(4, (u64) gaps[0], (u64) gaps[1], (u64) gaps[2]),
          H5(5, (u64) gaps[0], (u64) gaps[1], (u64) gaps[2], (u64) gaps[3]),
          h7,
          H3(8, (u64) ph, (u64) gaps[0]),
          H3(9, (u64) ph, (u64) e0q),
          H2(10, (u64) Lp),
          H3(11, (u64) Lp, (u64) gaps[0]),
          H3(12, (u64) Lp, (u64) e0q),
          H3(13, (u64) s6, (u64) gaps[0]),
        };
        int ms[2] = {0, gaps[0] < 7 ? gaps[0] : 7};
        gap = (i32) bm_tree(&mGap, c, cx, ms, w->tbits, c->enc ? symbol_of(g->S[w->tic][i], T[p]) : 0);
        T[i] = to_i32((i64) T[p] + gap);
        for (int k = 7; k > 0; k--)
          gaps[k] = gaps[k - 1];
        gaps[0] = gap;
      }
      L = above(T[i], w->tmin, w->tbits);
      phase = w->period ? wrap(T[i], w->period) : 0;
    }

    // ---- attributes
    i32 fprev = 7, rprev = 0;
    for (int a = 0; a < w->na; a++) {
#ifdef TC_STATS
      c->acct = &acct[2 + (a < 5 ? a : 5)];
#endif
      i32 min = w->a[a].min, cyc = w->a[a].cyc;
      i32 lim = (i32) (((i64) 1 << w->a[a].bits) - 1);
      i32 truth = c->enc ? (i32) symbol_of(g->S[w->a[a].ic][i], min) : 0;
      i32 before = a > 0 ? A[a - 1][i] : 0;
      u64 kphase = H4(11, (u64) a, (u64) group, (u64) phase), kprev = H4(12, (u64) a, (u64) group, (u64) (u32) before);
      // the mean under a key, for the first row of a group
      Ew* mu = NULL;
      if (!w->a[a].label && w->a[a].ncen > 0) {
        u64 k = (u64) a + 5;
        for (int j = 0; j < w->a[a].ncen; j++) {
          i32 which = w->a[a].cen[j];
          k = hmix(k, (u64) (u32) (which < w->ne ? E[which][i] : A[which - w->ne][i]));
        }
        mu = stats_at(&means, k);
      }
      i32 v;
      if (same) {
        i32 prev = above(A[a][p], min, w->a[a].bits);
        i32* q = a > 0 ? map_find(&byprev, kprev) : NULL;
        i32* r = w->period ? map_find(&byphase, kphase) : NULL;
        i32 cand[W_NCAND] = {q ? *q : NOCAND, prev, r ? *r : NOCAND, dv[a][1], dv[a][2]};
        int usable[W_NCAND];
        int sig = cand_sig(cand, W_NCAND, usable);
        u64 fx[12] = {
          H2(1, (u64) sig),
          H3(2, (u64) sig, (u64) phase),
          H3(3, (u64) sig, (u64) fl[a][0]),
          H4(4, (u64) sig, (u64) fl[a][0], (u64) fl[a][1]),
          H3(5, (u64) sig, (u64) gap),
          H3(6, (u64) sig, (u64) L),
          H4(7, (u64) sig, (u64) L, (u64) e0q),
          H5(8, (u64) sig, (u64) fl[a][0], (u64) fl[a][1], (u64) fl[a][2]),
          H5(9, (u64) sig, (u64) gap, (u64) gaps[1], (u64) fl[a][0]),
          H4(10, (u64) sig, (u64) phase, (u64) fl[a][0]),
          H3(11, (u64) sig, (u64) fprev),
          H4(12, (u64) sig, (u64) fprev, (u64) fl[a][0]),
        };
        int f = (int) bm_tree(&mF[a], c, fx, zero, 3, c->enc ? (u32) cand_symbol(cand, usable, W_NCAND, truth) : 0);
        i32 rr = 0;
        if (f < W_NCAND && usable[f])
          v = cand[f];
        else {
          f = W_NCAND;
          u64 cx[6] = {
            H2(1, 0),
            H2(2, (u64) e0q),
            H2(3, (u64) L),
            H3(4, (u64) L, (u64) e0q),
            H2(5, (u64) phase),
            H2(6, (u64) (u32) rprev),
          };
          if (w->a[a].label) {
            cx[5] = H2(6, (u64) (u32) prev);
            v = (i32) bm_tree(&mR[a], c, cx, zero, abits[a], (u32) truth);
          } else if (cyc) {
            rr = (i32) bm_tree(&mR[a], c, cx, zero, abits[a], c->enc ? (u32) wrap((i64) truth - prev + cyc / 2, cyc) : 0);
            v = wrap((i64) prev + rr - cyc / 2, cyc);
          } else {
            rr = (i32) bm_tree(&mR[a], c, cx, zero, abits[a], c->enc ? (u32) ((i64) truth - prev + lim + 1) : 0);
            v = (i32) clip64((i64) prev + rr - lim - 1, 0, lim);
          }
        }
        fl[a][2] = fl[a][1];
        fl[a][1] = fl[a][0];
        fl[a][0] = f;
        fprev = f;
        rprev = rr;
      } else {
        i32 pa = a > 0 ? A[a - 1][i] : 0;
        if (mu && mu->n > 0) {
          i32 mean = ew_mean(mu);
          u64 cx[5] = {H2(1, 0), H2(2, (u64) e0q), H2(3, (u64) (mu->n < 8 ? mu->n : 8)), H2(4, (u64) (u32) pa), H2(5, (u64) (u32) elast)};
          if (cyc) {
            i32 rr = (i32) bm_tree(&mM[a], c, cx, zero, abits[a], c->enc ? (u32) wrap((i64) truth - mean + cyc / 2, cyc) : 0);
            v = wrap((i64) mean + rr - cyc / 2, cyc);
          } else {
            i32 rr = (i32) bm_tree(&mM[a], c, cx, zero, abits[a], c->enc ? (u32) ((i64) truth - mean + lim + 1) : 0);
            v = (i32) clip64((i64) mean + rr - lim - 1, 0, lim);
          }
        } else {
          u64 cx[6] = {
            H2(1, 0),
            H2(2, (u64) e0q),
            H2(3, (u64) (u32) pgv[a]),
            H2(4, (u64) (u32) pa),
            H2(5, (u64) (u32) elast),
            H3(6, (u64) (u32) elast, (u64) (u32) pa),
          };
          v = (i32) bm_tree(&mN[a], c, cx, zero, w->a[a].bits, (u32) truth);
        }
        fprev = 7;
        rprev = 0;
      }
      v = clip(v, 0, lim);
      A[a][i] = to_i32((i64) v + min);
      if (mu)
        ew_update(mu, clip(v, 0, 1 << 22), 64);
      int found;
      *map_at(&byprev, kprev, &found) = v;
      *map_at(&byphase, kphase, &found) = v;
      int k = 0;
      while (k < 2 && dv[a][k] != v)
        k++;
      for (; k > 0; k--)
        dv[a][k] = dv[a][k - 1];
      dv[a][0] = v;
    }
  }
#ifdef TC_STATS
  c->acct = NULL;
#endif
  tc_release(t, mark);
}

// ---------------------------------------------------------------- a label chosen among those of its partition
// A label column whose values mostly belong to one value of another column
// (its partition). Each label seen in the partition is scored from bucketed
// statistics with shared weights, learned as rows go by; the ranked labels
// are then asked about one by one.
static inline int ratio_bucket(u32 num, u32 den, int n)
{
  int r = lgq(num * 16 + 4) - lgq(den * 16 + 4);
  return clip((r + 6 * 16) * 3 / 32, 0, n - 1);
}
static inline int gap_bucket(i64 gap)
{
  if (gap < 0)
    return 0;
  if (gap < 600)
    return 1 + (int) gap / 15;
  if (gap < 1440)
    return 41 + (int) (gap - 600) / 60;
  if (gap < 4320)
    return 55 + (int) (gap - 1440) / 180;
  i64 d = gap / 1440;
  return d < 8 ? 71 + (int) (d - 3) : d < 30 ? 76 + (int) (d - 8) / 8 : 79;
}
#define NGB 80
#define NRB 24
#define NFEAT 18
#define NHR 8
// What the choices of a table may ask for, whatever the stream says: so
// many cells of tables for the labels, partitions and classes of each, and
// so many steps over the labels of a partition in all. A planner that keeps
// to choice_fits(), and to CHOICE_MAX_STEPS for the rows times labels of
// the partitions of its choices together, is never refused here.
#define CHOICE_MAX_CELLS 30000000
#define CHOICE_MAX_STEPS 2000000000
static int choice_fits(i64 V, i64 N1, i64 N2, i64 NP, i64 NC, int runs)
{
  if (V < 1 || V > (1 << 20) || N1 < 1 || N1 > 1024 || N2 < 1 || N2 > 64 || NP < 1 || NP > 1024 || NC < 1 || NC > 4096)
    return 0;

  i64 labels = V * (N1 + N2 + NHR);
  i64 parts = NP * (N1 * (NGB + N1) + N1 + N2 + 3 * NGB + 8 * NRB + 256);
  i64 classes = NC * (N1 + 1);
  if (runs) {
    parts += NP * (NRB + 12 * 2 + 8 * 8 + 2 * NGB);
    classes += NC * N2;
  }
  return labels + parts + classes <= CHOICE_MAX_CELLS;
}
typedef struct {
  i32 n, cap;
  i32* a;
} IVec;
static void ivec_push(TC* t, IVec* v, i32 x)
{
  if (v->n == v->cap) {
    i32 cap = v->cap ? v->cap * 2 : 8;
    i32* a = (i32*) tc_array(t, (size_t) cap, sizeof(i32));
    if (v->n)
      memcpy(a, v->a, (size_t) v->n * sizeof(i32));
    tc_free(t, v->a);
    v->a = a;
    v->cap = cap;
  }
  v->a[v->n++] = x;
}

// The labels of a partition from the likeliest down: a heap of their
// places, by weight, and by place where the weights are the same.
static inline int ranks_before(const u32* u, i32 a, i32 b)
{
  return u[a] > u[b] || (u[a] == u[b] && a < b);
}
static void rank_sift(i32* heap, i32 n, i32 at, const u32* u)
{
  for (;;) {
    i32 left = 2 * at + 1, right = left + 1, top = at;
    if (left < n && ranks_before(u, heap[left], heap[top]))
      top = left;
    if (right < n && ranks_before(u, heap[right], heap[top]))
      top = right;
    if (top == at)
      return;

    i32 moved = heap[at];
    heap[at] = heap[top];
    heap[top] = moved;
    at = top;
  }
}

#ifdef TC_STATS
#define TC_ACCT(k) (c->acct = acct0 ? acct0 + (k) : NULL)
#else
#define TC_ACCT(k) ((void) 0)
#endif
static void code_choice(Eng* g, ChoiceSpec* s, int runs)
{
  TC* t = g->tc;
  Coder* c = &g->rc;
#ifdef TC_STATS
  double* acct0 = c->acct;
#endif
  size_t mark = tc_mark(t);
  i32 n = g->n;
  i32 V = s->nlab, N1 = s->n1, N2 = s->n2, NP = s->npart, NG = s->ngroup, NC = s->ncls;
  if (!choice_fits(V, N1, N2, NP, NC, runs) || NG < 1 || NG > n + 1 || s->t2span < 1 || s->lbits < 1 || s->lbits > 20)
    tc_fail(t);
  i32* dst = col_new(g, s->dst);
  const i32* active = s->active >= 0 ? col_use(g, s->active) : NULL;
  if (s->trav < 0 || s->trav >= MAXTRAV || !g->trav[s->trav])
    tc_fail(t);
  const i32* trav = g->trav[s->trav];
  const i32* Pc = col_use(g, s->part);
  const i32* A1 = col_use(g, s->a1);
  const i32* A2 = s->a2 >= 0 ? col_use(g, s->a2) : NULL;
  const i32* G = col_use(g, s->gid);
  const i32* T1 = col_use(g, s->t1);
  const i32* T2 = s->t2 >= 0 ? col_use(g, s->t2) : NULL;
  const i32* T3 = s->t3 >= 0 ? col_use(g, s->t3) : NULL;
  const i32* src = c->enc ? g->S[s->dst] : NULL;
  int one[1] = {1};
  int dry = c->enc == 2;

  // ---- the class of each label, as side information: a planner has
  // them with its plan, and a reader for as long as this choice takes
  i32* read = NULL;
  if (!s->cls)
    s->cls = read = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  {
    int cb = 1;
    while ((1 << cb) < NC)
      cb++;
    BM mc;
    if (!dry)
      bm_init(t, &mc, 3, 14, cb, 1, one, 0);
    i32 p1 = 0, p2 = 0;
    for (i32 y = 0; y < V; y++) {
      // as many labels as a column may have, before the first row
      tc_poll(t);
      u64 cx[3] = {H2(1, 0), H2(2, (u64) p1), H3(3, (u64) p1, (u64) p2)};
      // a class that the stream made up is none of the choice's
      u32 cl = bm_tree(&mc, c, cx, zero, cb, (u32) s->cls[y]);
      if (cl >= (u32) NC)
        tc_fail(t);
      s->cls[y] = (i32) cl;
      p2 = p1;
      p1 = s->cls[y];
    }
  }

  BM mnew, mnewv, rk;
  int rsel[2] = {1, 32};
  int NRC = 20;
  // tables that a table of few rows could not fill are made smaller for it
  int rows_log2 = ilog2((u32) n);
  if (!dry) {
    bm_init(t, &mnew, 6, clip(rows_log2 + 2, 10, 18), 1, 1, one, 0);
    bm_init(t, &mnewv, 3, clip(rows_log2 + 2, 10, 18), s->lbits, 1, one, 0);
    bm_init(t, &rk, NRC, clip(rows_log2 + 4, 10, 22), 1, 2, rsel, 1);
    // the mixers start from the probability the scores give
    for (size_t q = 0; q < (size_t) rk.nin; q++)
      rk.w[0][q] = q == (size_t) 2 * NRC ? 1 << WSH : 0;
    for (size_t q = 0; q < (size_t) 32 * rk.nin; q++)
      rk.w[1][q] = q % rk.nin == (size_t) 2 * NRC ? 1 << WSH : 0;
    rk.lr = 4;
  }
  const int lrw = 2000;
  const i32 wlim = 1 << 30;

  i32* part = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* lrow = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i64* ltime = (i64*) tc_array(t, (size_t) V, sizeof(i64));
  i32* lent = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* ny = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* dayc = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* dday = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  u16* cnt1 = (u16*) tc_array(t, (size_t) V * N1, sizeof(u16));
  u16* cnt2 = (u16*) tc_array(t, (size_t) V * N2, sizeof(u16));
  u16* cntH = (u16*) tc_array(t, (size_t) V * NHR, sizeof(u16));
  for (i32 y = 0; y < V; y++)
    part[y] = -1, dday[y] = NA;
  IVec* fleet = (IVec*) tc_array(t, (size_t) NP, sizeof(IVec));
  i32* par1 = (i32*) tc_array(t, (size_t) NP * N1, sizeof(i32));
  i32* par2 = (i32*) tc_array(t, (size_t) NP * N2, sizeof(i32));
  i32* parH = (i32*) tc_array(t, (size_t) NP * NHR, sizeof(i32));
  i32* parN = (i32*) tc_array(t, (size_t) NP, sizeof(i32));
  i32* lastnew = (i32*) tc_array(t, (size_t) NP, sizeof(i32));
  i32* entN = (i32*) tc_array(t, (size_t) NG, sizeof(i32));
  i32* entOut = (i32*) tc_array(t, (size_t) NG, sizeof(i32));
  i32* entLast = (i32*) tc_array(t, (size_t) NG, sizeof(i32));
  i32* classRun = runs ? (i32*) tc_array(t, (size_t) NG, sizeof(i32)) : NULL;
  for (i32 e = 0; e < NG; e++)
    entLast[e] = -1;
  for (i32 q = 0; q < NP; q++)
    lastnew[q] = -1;
  Map entLab, entLabDay, trans, entCls;
  map_init(t, &entLab, 16);
  map_init(t, &entLabDay, 16);
  map_init(t, &trans, 16);
  map_init(t, &entCls, 14);
  i32* clsN = (i32*) tc_array(t, (size_t) NC, sizeof(i32));

  // What the maps hold for the group of the row being coded, by label,
  // by the group that a label was last in, and by class: filled in from
  // the keys that the group has in each map before the labels of the
  // partition are scored, and cleared after, so that scoring a label
  // looks nothing up in a map.
  IVec* groupLabels = (IVec*) tc_array(t, (size_t) NG, sizeof(IVec));
  IVec* groupSources = (IVec*) tc_array(t, (size_t) NG, sizeof(IVec));
  IVec* groupClasses = (IVec*) tc_array(t, (size_t) NG, sizeof(IVec));
  i32* rowLab = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* rowLabDay = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* rowTrans = (i32*) tc_array(t, (size_t) NG, sizeof(i32));
  i32* rowCls = (i32*) tc_array(t, (size_t) NC, sizeof(i32));
  i32* cls1 = (i32*) tc_array(t, (size_t) NC * N1, sizeof(i32));
  i32* cls2 = runs ? (i32*) tc_array(t, (size_t) NC * N2, sizeof(i32)) : NULL;

  // OP_CHOICE used just the first fourteen features. OP_CLASS_RUNS
  // also uses the second key by class, runs and counts of the class
  // in this group, and the gap since the same value of the first key.
  int nfeat = runs ? NFEAT : 14;
  int fsize[NFEAT] = {
    NGB, N1 * NGB, N1 * N1, 2 * NGB, NRB, NRB, 12 * 2, 8 * 8, 4 * 20, NRB, 16, NRB, NRB, NRB,
    NRB, 12 * 2, 8 * 8, 2 * NGB
  };
  i32* W[NFEAT];
  for (int f = 0; f < nfeat; f++)
    W[f] = (i32*) tc_array(t, (size_t) NP * fsize[f], sizeof(i32));
  i32 fcap = 256;
  i32* fidx = (i32*) tc_array(t, (size_t) fcap * NFEAT, sizeof(i32));
  i32* score = (i32*) tc_array(t, (size_t) fcap, sizeof(i32));
  u32* u = (u32*) tc_array(t, (size_t) fcap, sizeof(u32));
  i32* heap = (i32*) tc_array(t, (size_t) fcap, sizeof(i32));

  for (i32 q = 0; q < n; q++) {
    i32 i = trav[q];
    tc_poll(t);
    if (active && active[i] != 0) {
      dst[i] = NA;
      continue;
    }
    i32 car = idx(Pc[i], NP), a1 = idx(A1[i], N1), a2 = A2 ? idx(A2[i], N2) : 0, e = idx(G[i], NG);
    i32 day = T1[i] == NA ? 0 : T1[i];
    i32 t2 = T2 && T2[i] != NA ? (i32) clip64(((i64) T2[i] - s->t2min) * 1440 / s->t2span, 0, 1439) : 0;
    i64 now = (i64) day * 1440 + t2;
    if (T3 && T3[i] != NA)
      now += clip64((i64) T3[i] * 1440 / s->t2span, -(1 << 20), 1 << 20);
    i32 hr = t2 * NHR / 1440;
    IVec* fl = &fleet[car];
    i32 truth = c->enc ? idx(src[i], V) : 0;

    // ---- a label new to the partition?
    u64 wx[6] = {
      H2(1, (u64) car),
      H3(2, (u64) car, (u64) (fl->n < 16 ? fl->n : 16 + ilog2((u32) fl->n))),
      H3(3, (u64) car, (u64) clip(parN[car] / (fl->n + 1), 0, 40)),
      H3(4, (u64) car, (u64) (u32) day),
      H3(5, (u64) car, (u64) a1),
      H3(6, (u64) car, (u64) (entN[e] < 4 ? entN[e] : 4)),
    };
    TC_ACCT(1);
    int isnew = fl->n == 0 ? 1 : bm_code(&mnew, c, wx, zero, 0, c->enc ? part[truth] != car : 0);
    i32 y;
    if (isnew) {
      u64 vx[3] = {H2(1, (u64) car), H2(2, 0), H3(3, (u64) car, (u64) (u32) lastnew[car])};
      TC_ACCT(2);
      // and a label that it made up is none of the column's
      u32 label = bm_tree(&mnewv, c, vx, zero, s->lbits, (u32) truth);
      if (label >= (u32) V)
        tc_fail(t);
      y = (i32) label;
      lastnew[car] = y;
      if (part[y] < 0) {
        part[y] = car;
        ivec_push(t, fl, y);
      }
    } else {
      i32 nf = fl->n;
      if (nf > fcap) {
        while (fcap < nf)
          fcap *= 2;
        tc_free(t, fidx);
        tc_free(t, score);
        tc_free(t, u);
        tc_free(t, heap);
        fidx = (i32*) tc_array(t, (size_t) fcap * NFEAT, sizeof(i32));
        score = (i32*) tc_array(t, (size_t) fcap, sizeof(i32));
        u = (u32*) tc_array(t, (size_t) fcap, sizeof(u32));
        heap = (i32*) tc_array(t, (size_t) fcap, sizeof(i32));
      }
      // so many for the table that is written: the trials of a planner
      // count towards its work alone
      g->choice_steps += nf;
      tc_work(t, (u64) nf);

      const IVec* labels = &groupLabels[e];
      const IVec* sources = &groupSources[e];
      const IVec* classes = &groupClasses[e];
      // a group can have had more labels than the partition has
      tc_work(t, (u64) labels->n + (u64) sources->n + (u64) classes->n);
      for (i32 j = 0; j < labels->n; j++) {
        i32 z = labels->a[j];
        rowLab[z] = *map_find(&entLab, H2((u64) e, (u64) z));
        rowLabDay[z] = *map_find(&entLabDay, H2((u64) e, (u64) z));
      }
      for (i32 j = 0; j < sources->n; j++)
        rowTrans[sources->a[j]] = *map_find(&trans, H2((u64) sources->a[j], (u64) e));
      for (i32 j = 0; j < classes->n; j++)
        rowCls[classes->a[j]] = *map_find(&entCls, H2((u64) e, (u64) classes->a[j]));

      // each of them is scored, and most are ranked: a row of thousands
      // of labels is not to wait for a thousand rows like it
      tc_poll_rows(t, (u32) nf / 16);
      if (g->choice_steps > CHOICE_MAX_STEPS && c->enc < 2)
        tc_fail(t);
      i32 smax = INT32_MIN;
      for (i32 k = 0; k < nf; k++) {
        i32 z = fl->a[k];
        i32* fi = fidx + (size_t) k * NFEAT;
        i32 r = lrow[z];
        i64 gap = now - ltime[z];
        int gb = gap_bucket(gap);
        i32 p1 = idx(A1[r], N1), p2 = A2 ? idx(A2[r], N2) : 0;
        fi[0] = gb;
        fi[1] = p1 * NGB + gb;
        fi[2] = p1 * N1 + a1;
        fi[3] = (p2 == a2) * NGB + gb;
        fi[4] = ratio_bucket(cnt1[(size_t) z * N1 + a1], (u32) ((u64) ny[z] * (u32) par1[(size_t) car * N1 + a1] / ((u32) parN[car] + 1)), NRB);
        i32 ecnt = rowLab[z];
        fi[5] = ratio_bucket((u32) ecnt, (u32) ((u64) ny[z] * (u32) entN[e] / ((u32) parN[car] + 1)), NRB);
        int since = 0;
        if (ecnt) {
          i64 dd = (i64) day - rowLabDay[z];
          since = dd == 0 ? 11 : dd < 0 ? 10 : dd <= 7 ? (int) dd : dd <= 14 ? 8 : dd <= 28 ? 9 : 10;
        }
        fi[6] = since * 2 + (entLast[e] == z);
        i32 le = lent[z];
        i32 tcnt = rowTrans[le];
        fi[7] = clip(tcnt < 4 ? tcnt : 3 + ilog2((u32) tcnt) - 1, 0, 7) * 8 + clip(ilog2((u32) entOut[le] + 1), 0, 7);
        i32 tc2 = dday[z] == day ? dayc[z] : 0;
        fi[8] = clip(tc2, 0, 3) * 20 + (int) clip64(gap < 600 ? gap / 40 : 15 + (gap - 600) / 300, 0, 19);
        fi[9] = ratio_bucket(cnt2[(size_t) z * N2 + a2], (u32) ((u64) ny[z] * (u32) par2[(size_t) car * N2 + a2] / ((u32) parN[car] + 1)), NRB);
        fi[10] = clip(ilog2((u32) ny[z]), 0, 15);
        fi[11] = ratio_bucket(cntH[(size_t) z * NHR + hr], (u32) ((u64) ny[z] * (u32) parH[(size_t) car * NHR + hr] / ((u32) parN[car] + 1)), NRB);
        i32 cl = s->cls[z];
        fi[12] = ratio_bucket((u32) cls1[(size_t) cl * N1 + a1], (u32) ((u64) clsN[cl] * (u32) par1[(size_t) car * N1 + a1] / ((u32) parN[car] + 1)), NRB);
        i32 ccnt = rowCls[cl];
        fi[13] = ratio_bucket((u32) ccnt, (u32) ((u64) clsN[cl] * (u32) entN[e] / ((u32) parN[car] + 1)), NRB);
        if (runs) {
          fi[14] = ratio_bucket((u32) cls2[(size_t) cl * N2 + a2], (u32) ((u64) clsN[cl] * (u32) par2[(size_t) car * N2 + a2] / ((u32) parN[car] + 1)), NRB);
          fi[15] = clip(classRun[e], 0, 11) * 2 + (entLast[e] >= 0 && s->cls[entLast[e]] == cl);
          fi[16] = clip(ilog2(1 + (u32) ccnt), 0, 7) * 8 + clip(ilog2(1 + (u32) entN[e]), 0, 7);
          fi[17] = (p1 == a1) * NGB + gb;
        }
        i64 sc = 0;
        for (int f = 0; f < nfeat; f++)
          sc += W[f][(size_t) car * fsize[f] + fi[f]];
        score[k] = (i32) clip64(floor_div(sc, 256), -(1 << 28), 1 << 28);
        if (score[k] > smax)
          smax = score[k];
      }
      u64 total = 0;
      for (i32 k = 0; k < nf; k++) {
        i32 d = smax - score[k];
        u[k] = d < EXP_N ? exp_tab[d] : 1;
        total += u[k];
      }
      // ---- ask about the labels from the likeliest down
      i32 hit = -1;
      if (dry) {
        for (i32 k = 0; k < nf; k++)
          if (fl->a[k] == truth)
            hit = k;
        if (hit < 0)
          tc_fail(t);
      } else {
        for (i32 k = 0; k < nf; k++)
          heap[k] = k;
        for (i32 k = nf / 2 - 1; k >= 0; k--)
          rank_sift(heap, nf, k, u);
        u64 rest = total;
        for (i32 rank = 0; rank < nf; rank++) {
          i32 best = heap[0];
          heap[0] = heap[nf - 1 - rank];
          rank_sift(heap, nf - 1 - rank, 0, u);
          if (rank == nf - 1) {
            hit = best;
            break;
          }
          int p = clip((int) (((u64) u[best] << 16) / rest), 1, 65535);
          int stp = stretch(p);
          i32* fi = fidx + (size_t) best * NFEAT;
          int rb = rank < 8 ? rank : 8 + ilog2((u32) rank) - 2;
          u64 pb = (u64) ((stp + ST_LIM) / 96);
          u64 h[20] = {
            H4(11, (u64) car, (u64) fi[1], (u64) (rank < 3 ? rank : 3)),
            H4(12, (u64) fi[7], (u64) fi[0], (u64) car),
            H4(13, (u64) fi[5], (u64) fi[6], (u64) car),
            H4(14, (u64) fi[4], (u64) fi[0], (u64) car),
            H4(15, (u64) fi[7], (u64) fi[6], (u64) fi[8]),
            H4(16, (u64) car, (u64) fi[2], (u64) (fi[0] / 4)),
            H4(17, (u64) fi[3], (u64) fi[8], (u64) car),
            H4(18, (u64) fi[5], (u64) fi[4], (u64) fi[7]),
            H4(19, pb / 2, (u64) fi[1], (u64) car),
            H4(20, pb / 2, (u64) fi[7], (u64) fi[6]),
            H2(1, pb),
            H3(2, pb, (u64) car),
            H3(3, pb, (u64) rb),
            H3(4, pb, (u64) fi[6]),
            H3(5, pb, (u64) fi[0]),
            H3(6, pb / 4, (u64) fi[7]),
            H4(7, pb / 4, (u64) fi[5], (u64) car),
            H4(8, pb / 4, (u64) rb, (u64) car),
            H3(9, pb / 2, (u64) fi[8]),
            H4(10, pb / 4, (u64) fi[4], (u64) fi[9]),
          };
          int ms[2] = {0, clip(rb, 0, 15) * 2 + (rank == 0 && fi[6] % 2)};
          rk.ext[0] = stp;
          TC_ACCT(3);
          int bit = bm_code(&rk, c, h, ms, 0, c->enc ? fl->a[best] == truth : 0);
          if (bit) {
            hit = best;
            break;
          }
          rest -= u[best];
          if (rest < 1)
            rest = 1;
        }
      }
      y = fl->a[hit];
      // ---- learn
      for (i32 k = 0; k < nf; k++) {
        int p = (int) (((u64) u[k] << 16) / total);
        int gr = (k == hit ? 65536 : 0) - p;
        if (gr > -64 && gr < 64)
          continue;
        i32* fi = fidx + (size_t) k * NFEAT;
        i32 dw = (i32) floor_div((i64) gr * lrw, 65536);
        for (int f = 0; f < nfeat; f++) {
          i32* weight = &W[f][(size_t) car * fsize[f] + fi[f]];
          *weight = (i32) clip64((i64) *weight + dw, -wlim, wlim);
        }
      }

      for (i32 j = 0; j < labels->n; j++)
        rowLab[labels->a[j]] = 0;
      for (i32 j = 0; j < sources->n; j++)
        rowTrans[sources->a[j]] = 0;
      for (i32 j = 0; j < classes->n; j++)
        rowCls[classes->a[j]] = 0;
    }
    dst[i] = y;
    // ---- state
    if (part[y] == car) {
      int found;
      if (ny[y] > 0) {
        ++*map_at(&trans, H2((u64) lent[y], (u64) e), &found);
        if (!found)
          ivec_push(t, &groupSources[e], lent[y]);
        entOut[lent[y]]++;
      }
      ++*map_at(&entLab, H2((u64) e, (u64) y), &found);
      if (!found)
        ivec_push(t, &groupLabels[e], y);
      *map_at(&entLabDay, H2((u64) e, (u64) y), &found) = day;
      lrow[y] = i;
      ltime[y] = now;
      lent[y] = e;
      ny[y]++;
      if (dday[y] != day) {
        dday[y] = day;
        dayc[y] = 0;
      }
      dayc[y]++;
      if (cnt1[(size_t) y * N1 + a1] < 65535)
        cnt1[(size_t) y * N1 + a1]++;
      if (cnt2[(size_t) y * N2 + a2] < 65535)
        cnt2[(size_t) y * N2 + a2]++;
      if (cntH[(size_t) y * NHR + hr] < 65535)
        cntH[(size_t) y * NHR + hr]++;
      i32 cl = s->cls[y];
      clsN[cl]++;
      if (runs)
        cls2[(size_t) cl * N2 + a2]++;
      cls1[(size_t) cl * N1 + a1]++;
      ++*map_at(&entCls, H2((u64) e, (u64) cl), &found);
      if (!found)
        ivec_push(t, &groupClasses[e], cl);
    }
    if (runs)
      classRun[e] = entLast[e] >= 0 && s->cls[entLast[e]] == s->cls[y] ? classRun[e] + 1 : 1;
    entLast[e] = y;
    entN[e]++;
    parN[car]++;
    par1[(size_t) car * N1 + a1]++;
    par2[(size_t) car * N2 + a2]++;
    parH[(size_t) car * NHR + hr]++;
  }
  if (read)
    s->cls = NULL;
  tc_release(t, mark);
}

// ---------------------------------------------------------------- the order the rows were in
// Rows are sorted by the key the table was sorted by; rows equal in it are
// put in by insertion, each comparison coded from the two rows.
#define PERM_MAX_STEPS(rows) ((i64) (rows) * 64 + 65536)
static void code_perm(Eng* g, const PermSpec* s)
{
  TC* t = g->tc;
  Coder* c = &g->rc;
  size_t mark = tc_mark(t);
  i32 n = g->n;
  // one order of the rows for a table
  if (s->nkey < 1 || s->nkey > 4 || g->outrow)
    tc_fail(t);
  SortKey sk;
  memset(&sk, 0, sizeof sk);
  i32* rank0 = NULL;
  for (int j = 0; j < s->nkey; j++) {
    const i32* col = col_use(g, s->key[j].ic);
    if (s->key[j].grouped) {
      // the order in which the values first appeared
      Map m;
      map_init(t, &m, 8);
      int found;
      for (i32 k = 0; k < s->ngv; k++)
        *map_at(&m, (u64) (u32) s->gv[k] + 1, &found) = k;
      rank0 = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
      for (i32 i = 0; i < n; i++) {
        i32* r = map_find(&m, (u64) (u32) col[i] + 1);
        rank0[i] = r ? *r : s->ngv;
      }
      col = rank0;
    } else if (!s->key[j].na_last) {
      // missing values first: as the smallest number
      i32* shifted = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
      for (i32 i = 0; i < n; i++)
        shifted[i] = col[i] == NA ? NA + 1 : col[i];
      col = shifted;
    }
    sk.col[sk.nk++] = col;
  }
  int nkey = sk.nk;
  const i32* A1 = s->a1 >= 0 ? col_use(g, s->a1) : NULL;
  const i32* A2 = s->a2 >= 0 ? col_use(g, s->a2) : NULL;
  const i32* U = s->u >= 0 ? col_use(g, s->u) : NULL;
  const i32* G = s->gid >= 0 ? col_use(g, s->gid) : NULL;
  if (A1)
    sk.col[sk.nk++] = A1;
  if (U)
    sk.col[sk.nk++] = U;
  i32* order = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
  for (i32 i = 0; i < n; i++)
    order[i] = i;
  sort_rows(t, order, n, &sk);
  sk.nk = nkey;

  g->outrow = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
  tc_pin(g->outrow);
  BM m;
  int msize[3] = {1, 32, 64};
  int dry = c->enc == 2;
  if (!dry)
    bm_init(t, &m, 9, clip(ilog2((u32) n) + 2, 10, 20), 1, 3, msize, 0);
  i32* list = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
  const i32* K1 = sk.col[0];
  // Putting a row among those equal to it is a step for each row it passes.
  i64 steps = 0;
  i32 i = 0;
  while (i < n) {
    i32 j = i, len = 0;
    while (j < n && row_cmp(&sk, order[i], order[j]) == 0) {
      tc_poll(t);
      i32 r = order[j++];
      i32 at = len;
      while (at > 0) {
        i32 q = list[at - 1];
        u64 aq = A1 ? (u64) (u32) A1[q] : 0, ar = A1 ? (u64) (u32) A1[r] : 0;
        u64 uq = U ? (u64) (u32) U[q] : 0, ur = U ? (u64) (u32) U[r] : 0;
        int same = aq == ar, up = uq < ur, end = at == len, big = len > 6;
        int same2 = A2 ? A2[q] == A2[r] : 0;
        u64 k1 = (u64) (u32) K1[r];
        u64 cx[9] = {
          H4(1, aq, ar, (u64) up),
          H5(2, aq, ar, k1, (u64) up),
          H4(3, (u64) same, (u64) up, (u64) same2),
          H4(4, ar, k1, (u64) end),
          H5(5, aq, ar, (u64) (up * 4 + big * 2 + end), 0),
          H5(6, (u64) same, uq, ur, k1),
          H4(7, G ? (u64) (u32) G[q] : 0, ar, k1),
          H5(8, G ? (u64) (u32) G[r] : 0, aq, k1, (u64) up),
          H5(9, aq, ar, uq >> 7, hmix(ur >> 7, k1)),
        };
        int ms[3] = {0, same * 16 + (at < 15 ? at : 15), (int) (k1 & 63)};
        int before = bm_code(&m, c, cx, ms, 0, c->enc ? g->origpos[r] < g->origpos[q] : 0);
        if (!before)
          break;
        at--;
      }
      steps += len - at + 1;
      if (steps > PERM_MAX_STEPS(n))
        tc_fail(t);
      // a row that passed many is not to wait for a thousand like it
      tc_poll_rows(t, (u32) (len - at) / 16);
      memmove(list + at + 1, list + at, (size_t) (len - at) * sizeof(i32));
      list[at] = r;
      len++;
    }
    memcpy(g->outrow + i, list, (size_t) len * sizeof(i32));
    i = j;
  }
  tc_release(t, mark);
}

// ---------------------------------------------------------------- derived columns
static i64 days_from_civil(i64 y, i64 m, i64 d)
{
  y -= m <= 2;
  i64 era = (y >= 0 ? y : y - 399) / 400;
  i64 yoe = y - era * 400;
  i64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  i64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}
static void civil_from_days(i64 z, i64* y, i64* m, i64* d)
{
  z += 719468;
  i64 era = (z >= 0 ? z : z - 146096) / 146097;
  i64 doe = z - era * 146097;
  i64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  i64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  i64 mp = (5 * doy + 2) / 153;
  *d = doy - (153 * mp + 2) / 5 + 1;
  *m = mp < 10 ? mp + 3 : mp - 9;
  *y = yoe + era * 400 + (*m <= 2);
}

// Each is a pass over the rows that looks nothing up, so no work is
// counted for it; a reader of a table of many rows can still be stopped
// in the middle of one.
static void run_derive(Eng* g, const Op* o)
{
  TC* t = g->tc;
  i32 n = g->n;
  const i32* a = o->a;
  switch (o->kind) {
  case OP_CONST: {
    i32* d = col_new(g, a[0]);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      d[i] = a[1];
    }
    break;
  }
  case OP_HHMM: {
    // minutes of the day as hours * 100 + minutes; a[2]: midnight is 2400
    const i32* m = col_use(g, a[1]);
    i32* d = col_new(g, a[0]);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      if (m[i] == NA) {
        d[i] = NA;
        continue;
      }
      i32 v = wrap(m[i], 1440);
      d[i] = v / 60 * 100 + v % 60;
      if (d[i] == 0 && a[2])
        d[i] = 2400;
    }
    break;
  }
  case OP_YMD: {
    // a[3]: day number; a[0..2]: year, month, day (any may be -1)
    const i32* z = col_use(g, a[3]);
    i32* y = a[0] >= 0 ? col_new(g, a[0]) : NULL;
    i32* m = a[1] >= 0 ? col_new(g, a[1]) : NULL;
    i32* d = a[2] >= 0 ? col_new(g, a[2]) : NULL;
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      i64 yy = 0, mm = 0, dd = 0;
      if (z[i] != NA)
        civil_from_days(z[i], &yy, &mm, &dd);
      if (y)
        y[i] = z[i] == NA ? NA : (i32) yy;
      if (m)
        m[i] = z[i] == NA ? NA : (i32) mm;
      if (d)
        d[i] = z[i] == NA ? NA : (i32) dd;
    }
    break;
  }
  case OP_ADDMOD: {
    // a[0] = (a[1] + a[2]) mod a[3]; a[3] == 0: no modulus
    const i32* x = col_use(g, a[1]);
    const i32* y = col_use(g, a[2]);
    i32* d = col_new(g, a[0]);
    if (a[3] < 0)
      tc_fail(t);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      d[i] = x[i] == NA || y[i] == NA ? NA : a[3] ? wrap((i64) x[i] + y[i], a[3]) : to_i32((i64) x[i] + y[i]);
    }
    break;
  }
  case OP_LIN: {
    // a[0] = a[1] + sum of a[3 + 2j] * column a[4 + 2j], for j below a[2]; a missing term counts as zero
    const i32* r = col_use(g, a[1]);
    i32 nk = a[2], sh = a[11];
    if (nk < 0 || nk > 4 || sh < 0 || sh > 16)
      tc_fail(t);
    const i32* x[4];
    for (i32 j = 0; j < nk; j++)
      x[j] = col_use(g, a[4 + 2 * j]);
    i32* d = col_new(g, a[0]);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      if (r[i] == NA) {
        d[i] = NA;
        continue;
      }
      // a sum that a stream makes too large for 64 bits stops short of that
      i64 v = 0;
      for (i32 j = 0; j < nk; j++)
        if (x[j][i] != NA)
          v = clip64(v + (i64) a[3 + 2 * j] * x[j][i], -((i64) 1 << 60), (i64) 1 << 60);
      // a[11]: the sum is in units of 1 / 2^a[11], rounded down after adding a half
      if (sh)
        v = ((v + ((i64) 1 << (sh - 1))) - (((v + ((i64) 1 << (sh - 1))) % ((i64) 1 << sh) + ((i64) 1 << sh)) % ((i64) 1 << sh))) / ((i64) 1 << sh);
      d[i] = to_i32(v + r[i]);
    }
    break;
  }
  case OP_DIV:
  case OP_MOD: {
    const i32* x = col_use(g, a[1]);
    i32* d = col_new(g, a[0]);
    if (a[2] < 1)
      tc_fail(t);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      if (x[i] == NA)
        d[i] = NA;
      else {
        i64 q = floor_div(x[i], a[2]);
        d[i] = o->kind == OP_DIV ? (i32) q : (i32) (x[i] - q * a[2]);
      }
    }
    break;
  }
  case OP_NEED: {
    // a[0]: 0 where a value must still be coded: not masked by a[1], and not given by a[2]
    const i32* m = a[1] >= 0 ? col_use(g, a[1]) : NULL;
    const i32* x = col_use(g, a[2]);
    i32* d = col_new(g, a[0]);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      d[i] = (m && m[i] != 0) || x[i] != NA;
    }
    break;
  }
  case OP_COALESCE: {
    // a[0] = a[1] where it has a value, else a[2]; missing where a[3] masks
    const i32* x = col_use(g, a[1]);
    const i32* y = col_use(g, a[2]);
    const i32* m = a[3] >= 0 ? col_use(g, a[3]) : NULL;
    i32* d = col_new(g, a[0]);
    for (i32 i = 0; i < n; i++) {
      tc_poll(t);
      d[i] = m && m[i] != 0 ? NA : x[i] != NA ? x[i] : y[i];
    }
    break;
  }
  default:
    tc_fail(t);
  }
}

static void run_trav(Eng* g, const Op* o)
{
  // a[0]: which; a[1]: number of keys; then the key columns
  TC* t = g->tc;
  i32 id = o->a[0], nk = o->a[1];
  if (id < 0 || id >= MAXTRAV || g->trav[id] || nk < 0 || nk > 4)
    tc_fail(t);
  SortKey sk;
  memset(&sk, 0, sizeof sk);
  for (i32 j = 0; j < nk; j++)
    sk.col[sk.nk++] = col_use(g, o->a[2 + j]);
  i32* order = (i32*) tc_array(t, (size_t) g->n + 1, sizeof(i32));
  for (i32 i = 0; i < g->n; i++)
    order[i] = i;
  if (nk > 0)
    sort_rows(t, order, g->n, &sk);
  tc_pin(order);
  g->trav[id] = order;
}

static void run_op(Eng* g, Op* o)
{
#ifdef TC_STATS
  g->rc.acct = &o->bits[0];
#endif
  switch (o->kind) {
  case OP_W:
#ifdef TC_STATS
    code_wstage(g, (const WSpec*) o->spec, o->bits);
#else
    code_wstage(g, (const WSpec*) o->spec, NULL);
#endif
    break;
  case OP_CODE:
    code_column(g, (const CodeSpec*) o->spec);
    break;
  case OP_CHOICE:
  case OP_CLASS_RUNS:
    code_choice(g, (ChoiceSpec*) o->spec, o->kind == OP_CLASS_RUNS);
    break;
  case OP_PERM:
    code_perm(g, (const PermSpec*) o->spec);
    break;
  case OP_TRAV:
    run_trav(g, o);
    break;
  default:
    run_derive(g, o);
  }
#ifdef TC_STATS
  g->rc.acct = NULL;
#endif
}

// ---------------------------------------------------------------- the plan in the stream
static void io_bits(Eng* g, i32* x, int nbits)
{
  *x = (i32) rc_raw(&g->rc, nbits, (u32) *x);
}
// a number in [0, hi]
static void io_u(Eng* g, i32* x, i32 hi)
{
  int nb = 0;
  while (nb < 31 && ((i64) 1 << nb) <= hi)
    nb++;
  if (g->rc.enc && (*x < 0 || *x > hi))
    tc_fail(g->tc);
  io_bits(g, x, nb);
  if (*x > hi)
    tc_fail(g->tc);
}
// any number: its length, then its bits
static void io_s(Eng* g, i32* x)
{
  u32 z = ((u32) *x << 1) ^ (u32) (*x >> 31);
  i32 len = 0;
  while (len < 32 && (z >> len) != 0)
    len++;
  io_u(g, &len, 32);
  u32 lo = len > 1 ? rc_raw(&g->rc, len - 1, z) : 0;
  z = len == 0 ? 0 : ((u32) 1 << (len - 1)) | (len > 1 ? lo & (((u32) 1 << (len - 1)) - 1) : 0);
  *x = (i32) ((z >> 1) ^ (0 - (z & 1)));
}
static void io_s64(Eng* g, i64* x)
{
  i32 hi = (i32) (*x >> 32), lo = (i32) (u32) *x;
  io_s(g, &hi);
  io_s(g, &lo);
  *x = (i64) (((u64) (u32) hi << 32) | (u32) lo);
}
// a column, or -1
static void io_ic(Eng* g, i32* x)
{
  i32 v = *x + 1;
  io_u(g, &v, g->nic);
  *x = v - 1;
}
static void io_stat(Eng* g, StatSpec* s, i32 natom)
{
  io_u(g, &s->natom, 3);
  for (int j = 0; j < s->natom; j++)
    io_u(g, &s->atom[j], natom - 1);
  io_u(g, &s->rate, 1 << 20);
  if (s->rate < 1)
    tc_fail(g->tc);
}
static void io_ctx(Eng* g, CtxSpec* c, i32 natom, i32 nstat)
{
  io_u(g, &c->nterm, 3);
  for (int j = 0; j < c->nterm; j++) {
    io_u(g, &c->kind[j], 3);
    i32 lim = c->kind[j] == T_ATOM ? natom : nstat;
    if (lim < 1)
      tc_fail(g->tc);
    io_u(g, &c->idx[j], lim - 1);
  }
}
static void io_code(Eng* g, CodeSpec* s)
{
  TC* t = g->tc;
  io_ic(g, &s->dst);
#ifdef TC_MAIN
  if (s->skip)
    return;
#endif
  io_ic(g, &s->active);
  io_u(g, &s->trav, MAXTRAV - 1);
  // Widths 33..63 signal a separate visit count for widths 1..31.
  i32 width = s->nbits + (s->steady ? 32 : 0);
  io_u(g, &width, 63);
  s->steady = width > 32;
  s->nbits = s->steady ? width - 32 : width;
  io_s(g, &s->rbase);
  io_s(g, &s->cyc);
  io_s(g, &s->vmin);
  io_u(g, &s->scale, 256);
  io_u(g, &s->has_center, 1);
  io_s(g, &s->fallback);
  io_u(g, &s->natom, CS_MAXATOM);
  if (!g->rc.enc)
    s->atom = (Atom*) tc_array(t, (size_t) s->natom + 1, sizeof(Atom));
  for (int k = 0; k < s->natom; k++) {
    io_ic(g, &s->atom[k].ic);
    io_s(g, &s->atom[k].base);
    io_s(g, &s->atom[k].div);
    if (s->atom[k].ic < 0 || s->atom[k].div == 0 || s->atom[k].div < -64)
      tc_fail(t);
  }
  if (s->has_center) {
    io_u(g, &s->center_kind, 1);
    io_u(g, &s->center_rate, 1 << 20);
    io_stat(g, &s->cstat, s->natom);
    if (s->center_rate < 1)
      tc_fail(t);
  }
  io_s(g, &s->clip_lo);
  io_s(g, &s->clip_hi);
  io_u(g, &s->nstat, CS_MAXSTAT);
  if (!g->rc.enc)
    s->stat = (StatSpec*) tc_array(t, (size_t) s->nstat + 1, sizeof(StatSpec));
  for (int k = 0; k < s->nstat; k++)
    io_stat(g, &s->stat[k], s->natom);
  io_u(g, &s->nctx, BM_MAXC);
  if (!g->rc.enc)
    s->ctx = (CtxSpec*) tc_array(t, (size_t) s->nctx + 1, sizeof(CtxSpec));
  for (int k = 0; k < s->nctx; k++)
    io_ctx(g, &s->ctx[k], s->natom, s->nstat);
  for (int k = 0; k < 2; k++) {
    io_ctx(g, &s->msel[k], s->natom, s->nstat);
    i32 m1 = s->msize[k] - 1;
    io_u(g, &m1, 4095);
    s->msize[k] = m1 + 1;
  }
  // what the coder relies on
  i64 lim = ((i64) 1 << 22) / (s->scale > 0 ? s->scale : 1);
  if (s->nbits < 1 || s->scale < 1 || s->clip_lo < -lim || s->clip_hi > lim || s->clip_lo > s->clip_hi || s->cyc < 0 || s->nctx < 1)
    tc_fail(t);
}
static void io_wspec(Eng* g, WSpec* w)
{
  TC* t = g->tc;
  io_u(g, &w->ne, W_MAXE);
  if (w->ne < 1)
    tc_fail(t);
  for (int j = 0; j < w->ne; j++) {
    io_ic(g, &w->e[j].ic);
    io_u(g, &w->e[j].label, 1);
    io_u(g, &w->e[j].bits, 31);
    io_s(g, &w->e[j].min);
    if (w->e[j].bits < 1)
      tc_fail(t);
  }
  io_ic(g, &w->tic);
  io_s(g, &w->tmin);
  io_u(g, &w->tbits, 31);
  io_u(g, &w->period, 1 << 20);
  if (w->tic >= 0 && w->tbits < 1)
    tc_fail(t);
  io_u(g, &w->na, W_MAXA);
  for (int a = 0; a < w->na; a++) {
    io_ic(g, &w->a[a].ic);
    io_u(g, &w->a[a].label, 1);
    io_u(g, &w->a[a].cyc, 1 << 22);
    io_u(g, &w->a[a].bits, 22);
    io_s(g, &w->a[a].min);
    io_u(g, &w->a[a].ncen, 2);
    for (int j = 0; j < w->a[a].ncen; j++)
      io_u(g, &w->a[a].cen[j], w->ne + a - 1 >= 0 ? w->ne + a - 1 : 0);
    if (w->a[a].bits < 1 || (w->a[a].cyc && ((i64) 1 << w->a[a].bits) < w->a[a].cyc))
      tc_fail(t);
  }
  io_ic(g, &w->gid);
}
static void io_choice(Eng* g, ChoiceSpec* s)
{
  io_ic(g, &s->dst);
  io_ic(g, &s->active);
  io_u(g, &s->trav, MAXTRAV - 1);
  io_u(g, &s->nlab, 1 << 20);
  io_u(g, &s->lbits, 20);
  io_ic(g, &s->part);
  io_u(g, &s->npart, 1024);
  io_ic(g, &s->a1);
  io_u(g, &s->n1, 1024);
  io_ic(g, &s->a2);
  io_u(g, &s->n2, 64);
  io_ic(g, &s->gid);
  io_s(g, &s->ngroup);
  io_ic(g, &s->t1);
  io_ic(g, &s->t2);
  io_s(g, &s->t2min);
  io_s(g, &s->t2span);
  io_ic(g, &s->t3);
  io_u(g, &s->ncls, 4096);
  if (s->lbits < 1 || ((i64) 1 << s->lbits) < s->nlab || s->ngroup > g->n + 1)
    tc_fail(g->tc);
}
static void io_perm(Eng* g, PermSpec* s)
{
  io_u(g, &s->nkey, 4);
  for (int j = 0; j < s->nkey; j++) {
    io_ic(g, &s->key[j].ic);
    io_u(g, &s->key[j].grouped, 1);
    io_u(g, &s->key[j].na_last, 1);
  }
  io_u(g, &s->ngv, 1 << 16);
  if (!g->rc.enc)
    s->gv = (i32*) tc_array(g->tc, (size_t) s->ngv + 1, sizeof(i32));
  for (int k = 0; k < s->ngv; k++)
    io_s(g, &s->gv[k]);
  io_ic(g, &s->a1);
  io_ic(g, &s->a2);
  io_ic(g, &s->u);
  io_ic(g, &s->gid);
}
static const int op_nargs[OP_KINDS] = {2, 0, 0, 0, 6, 3, 4, 4, 12, 3, 3, 3, 4, 0, 0};

static void io_plan(Eng* g)
{
  TC* t = g->tc;
  int enc = g->rc.enc;
  // how each column fits 32 bits
  for (i32 j = 0; j < g->ncol; j++) {
    io_s64(g, &g->offset[j]);
    io_u(g, &g->ndict[j], 1 << 24);
    // the values of a column are no more than its rows
    if (g->ndict[j] > g->n)
      tc_fail(t);
    if (g->ndict[j]) {
      if (!enc)
        g->dict[j] = (i64*) tc_array(t, (size_t) g->ndict[j], sizeof(i64));
      i64 prev = 0;
      for (i32 k = 0; k < g->ndict[j]; k++) {
        // as many values as there are rows, at most, each of many bits
        tc_poll(t);
        i64 d = (i64) ((u64) g->dict[j][k] - (u64) prev);
        io_s64(g, &d);
        g->dict[j][k] = (i64) ((u64) prev + (u64) d);
        prev = g->dict[j][k];
      }
    }
  }
  io_u(g, &g->nic, g->maxic);
  if (g->nic < g->ncol)
    tc_fail(t);
  io_u(g, &g->nop, 1 << 16);
  // every operation but an order gives a column that was not there
  if (g->nop > g->nic + MAXTRAV + 1)
    tc_fail(t);
  i32 norder = 0, nperm = 0;
  if (!enc) {
    g->op = (Op*) tc_array(t, (size_t) g->nop + 1, sizeof(Op));
    g->capop = g->nop;
  }
  for (i32 k = 0; k < g->nop; k++) {
    Op* o = &g->op[k];
    io_u(g, &o->kind, OP_KINDS - 1);
    if ((o->kind == OP_TRAV && ++norder > MAXTRAV) || (o->kind == OP_PERM && ++nperm > 1))
      tc_fail(t);
    switch (o->kind) {
    case OP_W:
      if (!enc)
        o->spec = tc_alloc(t, sizeof(WSpec));
      io_wspec(g, (WSpec*) o->spec);
      break;
    case OP_CODE:
      if (!enc)
        o->spec = tc_alloc(t, sizeof(CodeSpec));
      io_code(g, (CodeSpec*) o->spec);
      break;
    case OP_CHOICE:
    case OP_CLASS_RUNS:
      if (!enc)
        o->spec = tc_alloc(t, sizeof(ChoiceSpec));
      io_choice(g, (ChoiceSpec*) o->spec);
      break;
    case OP_PERM:
      if (!enc)
        o->spec = tc_alloc(t, sizeof(PermSpec));
      io_perm(g, (PermSpec*) o->spec);
      break;
    default:
      for (int j = 0; j < op_nargs[o->kind]; j++)
        io_s(g, &o->a[j]);
    }
  }
}
#endif
