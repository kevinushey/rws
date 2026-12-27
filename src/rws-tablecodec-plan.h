// Table codec: the planner (encoder only). It looks for the structure of a
// table and writes it down as a list of operations that the decoder follows.
// Floating point is used here to compare alternatives; the stream holds only
// the integers that were chosen.
#ifndef TC_PLAN_H
#define TC_PLAN_H
#include "rws-tablecodec-model.h"
#include <math.h>
#include <stdio.h>

enum { ST_FREE, ST_DERIVED, ST_HELPER };
typedef struct {
  i32 min, max, card, nna;
  u8 label, state, coded, ismask;
  i32 origin; // the table column this comes from
  i32 mask;   // the column that tells where this one is missing, or -1
  i32 active; // the column that tells where this one is not coded, or -1
  i32 cyc;
  char name[40];
  i32 med;
} Meta;

typedef struct {
  Eng* g;
  TC* t;
  i32 n;
  Meta* meta;
  u8* avail;
  Op* pend;
  i32 npend;
  u8* dep; // dep[a * maxic + b]: a is computed from b
  i32* mins; // per table column: its minutes of the day, or -1
  i32 dn, wd, date_m, date_d, date_y;
  i32 gid, ngroup;
  i32* cs_a; // per table column derived as a clock sum: the first term
  i32* cs_b; // the addend
  i32* cs_r; // and what is coded where the sum is missing
  i32 cur_trav, ntrav;
  i32 t1, t2; // columns that tell the time of a row, coarse and fine
  int verbose;
  i32 trial_rows;
  i32 t3;
  double choice_steps; // rows times labels of the partitions of the choices planned so far
} Planner;

// ---------------------------------------------------------------- small tools
static double h0_bits(TC* t, const u64* k, i32 n)
{
  size_t mark = tc_mark(t);
  Map m;
  map_init(t, &m, 10);
  int f;
  for (i32 i = 0; i < n; i++)
    ++*map_at(&m, k[i], &f);
  tc_scan(t, (u64) n);
  double bits = 0;
  for (size_t i = 0; i < m.cap; i++)
    if (m.key[i])
      bits -= m.val[i] * log2((double) m.val[i] / n);
  tc_release(t, mark);
  return bits;
}
static i32 count_distinct(TC* t, const u64* k, i32 n)
{
  size_t mark = tc_mark(t);
  Map m;
  map_init(t, &m, 10);
  int f;
  for (i32 i = 0; i < n; i++)
    map_at(&m, k[i], &f);
  tc_scan(t, (u64) n);
  i32 d = (i32) m.n;
  tc_release(t, mark);
  return d;
}
static int bits_for(i64 range)
{
  int b = 1;
  while (b < 32 && ((i64) 1 << b) <= range)
    b++;
  return b;
}
static int cmp_i64(const void* a, const void* b);
static void meta_scan(Planner* P, i32 ic)
{
  Eng* g = P->g;
  Meta* m = &P->meta[ic];
  const i32* x = g->S[ic];
  m->min = INT32_MAX;
  m->max = INT32_MIN;
  m->nna = 0;
  u64* k = (u64*) tc_array(P->t, (size_t) P->n + 1, sizeof(u64));
  i32 nk = 0;
  for (i32 i = 0; i < P->n; i++) {
    if (x[i] == NA) {
      m->nna++;
      continue;
    }
    if (x[i] < m->min)
      m->min = x[i];
    if (x[i] > m->max)
      m->max = x[i];
    k[nk++] = (u64) (u32) x[i];
  }
  tc_scan(P->t, (u64) P->n);
  m->card = count_distinct(P->t, k, nk);
  if (nk == 0)
    m->min = m->max = 0;
  m->med = m->min;
  if (nk > 0 && m->card > 64) {
    i64* v = (i64*) k;
    nk = 0;
    for (i32 i = 0; i < P->n; i++)
      if (x[i] != NA)
        v[nk++] = x[i];
    qsort(v, (size_t) nk, sizeof(i64), cmp_i64);
    tc_scan(P->t, (u64) P->n + (u64) nk * (u64) (ilog2((u32) nk) + 1));
    m->med = (i32) v[nk / 2];
  }
  tc_free(P->t, k);
}
static i32 ic_new(Planner* P, i32 origin, int label, int state, const char* what)
{
  Eng* g = P->g;
  if (g->nic >= g->maxic)
    tc_fail(P->t);
  i32 k = g->nic++;
  g->S[k] = (i32*) tc_array(P->t, (size_t) P->n + 1, sizeof(i32));
  Meta* m = &P->meta[k];
  memset(m, 0, sizeof *m);
  m->origin = origin;
  m->label = (u8) label;
  m->state = (u8) state;
  m->mask = m->active = -1;
  snprintf(m->name, sizeof m->name, "%.18s(%.18s)", what, P->meta[origin].name);
  g->D[k] = g->S[k];
  g->def[k] = 1;
  return k;
}
// Give back the newest column, which nothing has come to use.
static void ic_drop(Planner* P, i32 k)
{
  Eng* g = P->g;
  if (k != g->nic - 1)
    tc_fail(P->t);
  tc_free(P->t, g->S[k]);
  g->S[k] = g->D[k] = NULL;
  g->nic--;
}
static void set_dep(Planner* P, i32 a, i32 b)
{
  i32 M = P->g->maxic;
  P->dep[(size_t) a * M + b] = 1;
  for (i32 k = 0; k < P->g->nic; k++)
    if (P->dep[(size_t) b * M + k])
      P->dep[(size_t) a * M + k] = 1;
  for (i32 k = 0; k < P->g->nic; k++)
    if (P->dep[(size_t) k * M + a])
      for (i32 j = 0; j < P->g->nic; j++)
        if (P->dep[(size_t) a * M + j])
          P->dep[(size_t) k * M + j] = 1;
}
static int has_dep(Planner* P, i32 a, i32 b)
{
  return a == b || P->dep[(size_t) a * P->g->maxic + b];
}

// ---------------------------------------------------------------- operations
static Op* op_add(Planner* P, int kind)
{
  Eng* g = P->g;
  if (g->nop == g->capop) {
    i32 cap = g->capop ? g->capop * 2 : 64;
    Op* o = (Op*) tc_array(P->t, (size_t) cap, sizeof(Op));
    if (g->nop)
      memcpy(o, g->op, (size_t) g->nop * sizeof(Op));
    g->op = o;
    g->capop = cap;
  }
  Op* o = &g->op[g->nop++];
  memset(o, 0, sizeof *o);
  o->kind = kind;
  return o;
}
static void op_io(const Op* o, i32* in, int* nin, i32* out, int* nout)
{
  const i32* a = o->a;
  *nin = *nout = 0;
  switch (o->kind) {
  case OP_CONST:
    out[(*nout)++] = a[0];
    break;
  case OP_HHMM:
  case OP_DIV:
  case OP_MOD:
    out[(*nout)++] = a[0];
    in[(*nin)++] = a[1];
    break;
  case OP_YMD:
    for (int j = 0; j < 3; j++)
      if (a[j] >= 0)
        out[(*nout)++] = a[j];
    in[(*nin)++] = a[3];
    break;
  case OP_ADDMOD:
    out[(*nout)++] = a[0];
    in[(*nin)++] = a[1];
    in[(*nin)++] = a[2];
    break;
  case OP_LIN:
    out[(*nout)++] = a[0];
    in[(*nin)++] = a[1];
    for (int j = 0; j < a[2]; j++)
      in[(*nin)++] = a[4 + 2 * j];
    break;
  case OP_NEED:
    out[(*nout)++] = a[0];
    if (a[1] >= 0)
      in[(*nin)++] = a[1];
    in[(*nin)++] = a[2];
    break;
  case OP_COALESCE:
    out[(*nout)++] = a[0];
    in[(*nin)++] = a[1];
    in[(*nin)++] = a[2];
    if (a[3] >= 0)
      in[(*nin)++] = a[3];
    break;
  default:
    break;
  }
}
static void pend(Planner* P, int kind, i32 a0, i32 a1, i32 a2, i32 a3)
{
  Op* o = &P->pend[P->npend++];
  memset(o, 0, sizeof *o);
  o->kind = kind;
  o->a[0] = a0;
  o->a[1] = a1;
  o->a[2] = a2;
  o->a[3] = a3;
}
// move to the plan every pending operation whose inputs are there
static void flush_pending(Planner* P)
{
  int again = 1;
  while (again) {
    again = 0;
    for (i32 k = 0; k < P->npend; k++) {
      i32 in[8], out[4];
      int nin, nout, ok = 1;
      op_io(&P->pend[k], in, &nin, out, &nout);
      for (int j = 0; j < nin; j++)
        ok &= P->avail[in[j]];
      if (!ok)
        continue;
      *op_add(P, P->pend[k].kind) = P->pend[k];
      for (int j = 0; j < nout; j++)
        P->avail[out[j]] = 1;
      P->pend[k] = P->pend[--P->npend];
      k--;
      again = 1;
    }
  }
}

// ---------------------------------------------------------------- columns that follow from others
static void plan_const(Planner* P)
{
  Eng* g = P->g;
  for (i32 j = 0; j < g->ncol; j++) {
    Meta* m = &P->meta[j];
    if (m->card == 1 && m->nna == 0) {
      m->state = ST_DERIVED;
      pend(P, OP_CONST, j, m->min, 0, 0);
    } else if (m->card == 0) {
      m->state = ST_DERIVED;
      pend(P, OP_CONST, j, NA, 0, 0);
    }
  }
}
// times written as hours * 100 + minutes
static void plan_clocks(Planner* P)
{
  Eng* g = P->g;
  for (i32 j = 0; j < g->ncol; j++) {
    Meta* m = &P->meta[j];
    P->mins[j] = -1;
    if (m->state != ST_FREE || m->label || m->card < 60 || m->min < 0 || m->max > 2400 || m->max < 100)
      continue;
    const i32* x = g->S[j];
    int ok = 1, has0 = 0, has24 = 0;
    tc_scan(P->t, (u64) P->n);
    for (i32 i = 0; i < P->n && ok; i++) {
      if (x[i] == NA)
        continue;
      ok = x[i] % 100 < 60;
      has0 |= x[i] == 0;
      has24 |= x[i] == 2400;
    }
    if (!ok || (has0 && has24))
      continue;
    i32 k = ic_new(P, j, 0, ST_FREE, "minutes");
    tc_scan(P->t, (u64) P->n);
    for (i32 i = 0; i < P->n; i++)
      g->S[k][i] = x[i] == NA ? NA : (x[i] / 100 * 60 + x[i] % 100) % 1440;
    meta_scan(P, k);
    P->meta[k].cyc = 1440;
    P->mins[j] = k;
    m->state = ST_DERIVED;
    pend(P, OP_HHMM, j, k, has24, 0);
    set_dep(P, j, k);
  }
}
// a month and a day in neighbouring columns, with or without a year before them
static void plan_date(Planner* P)
{
  Eng* g = P->g;
  P->dn = P->wd = P->date_m = P->date_d = P->date_y = -1;
  for (i32 j = 0; j + 1 < g->ncol; j++) {
    Meta* mm = &P->meta[j];
    Meta* md = &P->meta[j + 1];
    if (mm->state != ST_FREE || md->state != ST_FREE || mm->label || md->label || mm->nna || md->nna)
      continue;
    if (mm->min < 1 || mm->max > 12 || md->min < 1 || md->max > 31 || md->max < 28 || mm->card < 2)
      continue;
    i32 yc = -1;
    i64 year = 2001;
    if (j > 0) {
      Meta* my = &P->meta[j - 1];
      if (!my->label && !my->nna && my->min >= 1583 && my->max <= 9999 && my->card >= 1 && (my->state == ST_FREE || my->card == 1))
        yc = j - 1;
    }
    const i32* y = yc >= 0 ? g->S[yc] : NULL;
    const i32* m = g->S[j];
    const i32* d = g->S[j + 1];
    int ok = 1, leap = 0;
    tc_scan(P->t, 2 * (u64) P->n);
    for (i32 i = 0; i < P->n; i++)
      leap |= m[i] == 2 && d[i] == 29;
    if (!y && leap)
      year = 2000;
    i32 k = ic_new(P, j, 0, ST_FREE, "date");
    for (i32 i = 0; i < P->n && ok; i++) {
      i64 yy = y ? y[i] : year, y2, m2, d2;
      i64 z = days_from_civil(yy, m[i], d[i]);
      civil_from_days(z, &y2, &m2, &d2);
      ok = y2 == yy && m2 == m[i] && d2 == d[i];
      g->S[k][i] = (i32) z;
    }
    if (!ok) {
      ic_drop(P, k);
      continue;
    }
    meta_scan(P, k);
    P->dn = k;
    P->date_m = j;
    P->date_d = j + 1;
    mm->state = md->state = ST_DERIVED;
    int ycoded = yc >= 0 && P->meta[yc].state == ST_FREE;
    if (ycoded)
      P->meta[yc].state = ST_DERIVED;
    P->date_y = ycoded ? yc : -1;
    pend(P, OP_YMD, ycoded ? yc : -1, j, j + 1, k);
    set_dep(P, j, k);
    set_dep(P, j + 1, k);
    if (ycoded)
      set_dep(P, yc, k);
    // the day of the week
    i32 w = ic_new(P, j, 0, ST_HELPER, "weekday");
    tc_scan(P->t, (u64) P->n);
    for (i32 i = 0; i < P->n; i++)
      g->S[w][i] = wrap(g->S[k][i], 7);
    meta_scan(P, w);
    P->wd = w;
    pend(P, OP_MOD, w, k, 7, 0);
    set_dep(P, w, k);
    return;
  }
}
// a column that is another one divided by a constant, or the remainder
static void plan_divmod(Planner* P)
{
  Eng* g = P->g;
  static const i32 ks[] = {100, 60, 10, 1000, 24, 7, 12, 3600, 86400, 1440};
  for (i32 j = 0; j < g->ncol; j++) {
    Meta* m = &P->meta[j];
    if (m->state != ST_FREE || m->label)
      continue;
    const i32* x = g->S[j];
    int done = 0;
    for (i32 s = 0; s < g->ncol && !done; s++) {
      Meta* ms = &P->meta[s];
      if (s == j || ms->label || ms->card < 2 || has_dep(P, s, j) || ms->max - ms->min < m->max - m->min)
        continue;
      const i32* y = g->S[s];
      for (size_t q = 0; q < sizeof ks / sizeof ks[0] && !done; q++)
        for (int mod = 0; mod < 2 && !done; mod++) {
          int ok = 1;
          i32 i = 0;
          for (; i < P->n && ok; i++) {
            if (x[i] == NA || y[i] == NA) {
              ok = x[i] == y[i];
              continue;
            }
            i64 d = floor_div(y[i], ks[q]);
            ok = x[i] == (mod ? (i32) (y[i] - d * ks[q]) : (i32) d);
          }
          tc_scan(P->t, (u64) i);
          if (ok) {
            m->state = ST_DERIVED;
            pend(P, mod ? OP_MOD : OP_DIV, j, s, ks[q], 0);
            set_dep(P, j, s);
            done = 1;
          }
        }
    }
  }
}
// a clock time that is another clock time plus a number of minutes
static void plan_clocksum(Planner* P)
{
  Eng* g = P->g;
  i32 n = P->n;
  for (i32 c = 0; c < g->ncol; c++) {
    P->cs_a[c] = P->cs_b[c] = P->cs_r[c] = -1;
    i32 mc = P->mins[c];
    if (mc < 0 || P->meta[mc].state != ST_FREE)
      continue;
    int done = 0;
    for (i32 a = 0; a < g->ncol && !done; a++) {
      i32 ma = P->mins[a];
      if (a == c || ma < 0 || P->meta[ma].nna || has_dep(P, ma, mc))
        continue;
      for (i32 b = 0; b < g->ncol && !done; b++) {
        Meta* mb = &P->meta[b];
        if (mb->state != ST_FREE || mb->label || P->mins[b] >= 0 || has_dep(P, b, mc) || b == c)
          continue;
        const i32* x = g->S[mc];
        const i32* y = g->S[ma];
        const i32* z = g->S[b];
        int ok = 1;
        i32 all = 0, extra = 0, lost = 0, seen = 0;
        for (; seen < n && ok; seen++) {
          if (x[seen] != NA && z[seen] != NA) {
            ok = wrap((i64) y[seen] + z[seen] - x[seen], 1440) == 0;
            all++;
          } else if (x[seen] != NA)
            extra++;
          else if (z[seen] != NA)
            lost++;
        }
        tc_scan(P->t, (u64) seen);
        if (!ok || all < n / 2)
          continue;
        done = 1;
        P->meta[mc].state = ST_DERIVED;
        P->cs_a[c] = ma;
        P->cs_b[c] = b;
        set_dep(P, mc, ma);
        set_dep(P, mc, b);
        if (!extra && !lost) {
          pend(P, OP_ADDMOD, mc, ma, b, 1440);
          continue;
        }
        // where the sum is missing but the time is not, the difference is coded
        i32 sum = ic_new(P, c, 0, ST_HELPER, "sum");
        i32 r = ic_new(P, c, 0, ST_FREE, "rest");
        i32 need = ic_new(P, c, 0, ST_HELPER, "need");
        i32 alt = ic_new(P, c, 0, ST_HELPER, "alt");
        i32 mask = ic_new(P, c, 0, ST_FREE, "missing");
        tc_scan(P->t, (u64) n);
        for (i32 i = 0; i < n; i++) {
          g->S[sum][i] = z[i] == NA ? NA : wrap((i64) y[i] + z[i], 1440);
          g->S[mask][i] = x[i] == NA;
          g->S[need][i] = x[i] == NA || g->S[sum][i] != NA;
          g->S[r][i] = g->S[need][i] ? NA : wrap((i64) x[i] - y[i], 1440);
          g->S[alt][i] = g->S[r][i] == NA ? NA : x[i];
        }
        meta_scan(P, sum);
        meta_scan(P, r);
        meta_scan(P, need);
        meta_scan(P, alt);
        meta_scan(P, mask);
        P->meta[mask].ismask = 1;
        P->meta[r].cyc = 1440;
        P->meta[r].mask = mask;
        P->meta[r].active = need;
        P->cs_r[c] = r;
        pend(P, OP_ADDMOD, sum, ma, b, 1440);
        pend(P, OP_NEED, need, mask, sum, 0);
        pend(P, OP_ADDMOD, alt, ma, r, 1440);
        pend(P, OP_COALESCE, mc, sum, alt, mask);
        // The helpers follow from the columns too, which a later stage
        // must not then make from them: the addend from the sum and the
        // first term, where it has every value.
        set_dep(P, sum, ma);
        set_dep(P, sum, b);
        set_dep(P, need, mask);
        set_dep(P, need, sum);
        set_dep(P, alt, ma);
        set_dep(P, alt, r);
        set_dep(P, mc, sum);
        set_dep(P, mc, alt);
        set_dep(P, mc, mask);
        set_dep(P, mc, r);
      }
    }
  }
}
// a clock time that is easier to tell as the time since another one
static void plan_clockdiff(Planner* P)
{
  Eng* g = P->g;
  i32 n = P->n;
  u64* k = (u64*) tc_array(P->t, (size_t) n + 1, sizeof(u64));
  for (;;) {
    double best = 0;
    i32 bc = -1, ba = -1;
    for (i32 c = 0; c < g->nic; c++) {
      Meta* mc = &P->meta[c];
      if (mc->state != ST_FREE || mc->cyc != 1440 || mc->nna || mc->ismask || c < g->ncol)
        continue;
      tc_scan(P->t, (u64) n);
      for (i32 i = 0; i < n; i++)
        k[i] = (u64) (u32) g->S[c][i];
      double hc = h0_bits(P->t, k, n);
      for (i32 a = 0; a < g->nic; a++) {
        Meta* ma = &P->meta[a];
        if (a == c || ma->state != ST_FREE || ma->cyc != 1440 || ma->nna || a < g->ncol || has_dep(P, a, c))
          continue;
        tc_scan(P->t, (u64) n);
        for (i32 i = 0; i < n; i++)
          k[i] = (u64) wrap((i64) g->S[c][i] - g->S[a][i], 1440);
        double gain = hc * 0.9 - h0_bits(P->t, k, n);
        if (gain > best) {
          best = gain;
          bc = c;
          ba = a;
        }
      }
    }
    if (bc < 0)
      break;
    i32 d = ic_new(P, P->meta[bc].origin, 0, ST_FREE, "since");
    tc_scan(P->t, (u64) n);
    for (i32 i = 0; i < n; i++)
      g->S[d][i] = wrap((i64) g->S[bc][i] - g->S[ba][i], 1440);
    meta_scan(P, d);
    P->meta[d].cyc = 1440;
    P->meta[bc].state = ST_DERIVED;
    pend(P, OP_ADDMOD, bc, ba, d, 1440);
    set_dep(P, bc, ba);
    set_dep(P, bc, d);
    set_dep(P, d, ba);
  }
  tc_free(P->t, k);
}
static double spread(const i64* r, const u8* use, i32 n)
{
  double sum = 0, cnt = 0;
  for (i32 i = 0; i < n; i++)
    if (use[i]) {
      sum += (double) r[i];
      cnt++;
    }
  if (cnt == 0)
    return 0;
  double mean = sum / cnt, dev = 0;
  for (i32 i = 0; i < n; i++)
    if (use[i])
      dev += fabs((double) r[i] - mean);
  return dev / cnt;
}
// a column that is a whole-number combination of others, but for a few values
static void plan_exact_lin(Planner* P)
{
  Eng* g = P->g;
  i32 n = P->n;
  // seventeen bytes a row, for as long as there are columns to try
  i64* r = NULL;
  u8* use = NULL;
  u64* key = NULL;
  i32 nic0 = g->nic;
  for (i32 tcol = 0; tcol < nic0; tcol++) {
    Meta* mt = &P->meta[tcol];
    // not the date either: a grouping writes it, and it would be made twice
    if (mt->state != ST_FREE || mt->label || mt->cyc || mt->card <= 256 || mt->ismask || tcol == P->dn)
      continue;
    if (!r) {
      r = (i64*) tc_array(P->t, (size_t) n + 1, sizeof(i64));
      use = (u8*) tc_array(P->t, (size_t) n + 1, 1);
      key = (u64*) tc_array(P->t, (size_t) n + 1, sizeof(u64));
    }
    tc_scan(P->t, 2 * (u64) n);
    for (i32 i = 0; i < n; i++) {
      use[i] = g->S[tcol][i] != NA;
      r[i] = use[i] ? g->S[tcol][i] : 0;
    }
    // Where the values lie on a grid, a least-squares slope may just
    // miss a multiple of its step. For instance, hours in seconds have
    // step 3600, but a change of time zone can tilt the fit by seconds.
    i64 grid = 0;
    for (i32 i = 0; i < n && grid != 1; i++) {
      if (!use[i])
        continue;
      i64 d = r[i] - mt->min;
      while (d) {
        i64 rem = grid % d;
        grid = d;
        d = rem;
      }
    }
    i32 terms[3], coef[3], nterm = 0;
    for (int step = 0; step < 3; step++) {
      tc_scan(P->t, 2 * (u64) n);
      double base = spread(r, use, n);
      if (base == 0)
        break;
      // the column that goes most closely with what is left
      double best = 0;
      i32 bx = -1, bk = 0;
      for (i32 x = 0; x < nic0; x++) {
        Meta* mx = &P->meta[x];
        if (x == tcol || mx->label || mx->nna || mx->card < 2 || mx->ismask || has_dep(P, x, tcol))
          continue;
        int used = 0;
        for (int j = 0; j < nterm; j++)
          used |= terms[j] == x;
        if (used)
          continue;
        tc_scan(P->t, 2 * (u64) n);
        double sx = 0, sy = 0, cnt = 0;
        for (i32 i = 0; i < n; i++)
          if (use[i]) {
            sx += g->S[x][i];
            sy += (double) r[i];
            cnt++;
          }
        double mx_ = sx / cnt, my = sy / cnt, sxx = 0, sxy = 0, syy = 0;
        for (i32 i = 0; i < n; i++)
          if (use[i]) {
            double dx = g->S[x][i] - mx_, dy = (double) r[i] - my;
            sxx += dx * dx;
            sxy += dx * dy;
            syy += dy * dy;
          }
        if (sxx == 0 || syy == 0)
          continue;
        double slope = sxy / sxx, corr = fabs(sxy) / sqrt(sxx * syy);
        double kr = floor(slope + 0.5);
        if (grid > 1) {
          double multiple = grid * floor(slope / grid + 0.5);
          if (fabs(slope - multiple) < grid / 100.0 && multiple != 0)
            kr = multiple;
        }
        if (kr == 0 || fabs(kr) > 1e9 || corr <= best)
          continue;
        best = corr;
        bx = x;
        bk = (i32) kr;
      }
      if (bx < 0)
        break;
      tc_scan(P->t, 3 * (u64) n);
      for (i32 i = 0; i < n; i++)
        if (use[i])
          r[i] -= (i64) bk * g->S[bx][i];
      if (spread(r, use, n) > 0.5 * base) {
        tc_scan(P->t, (u64) n);
        for (i32 i = 0; i < n; i++)
          if (use[i])
            r[i] += (i64) bk * g->S[bx][i];
        break;
      }
      terms[nterm] = bx;
      coef[nterm++] = bk;
    }
    if (nterm == 0)
      continue;
    tc_scan(P->t, (u64) n);
    i32 nk = 0;
    int fits = 1;
    for (i32 i = 0; i < n; i++)
      if (use[i]) {
        key[nk++] = (u64) r[i];
        fits &= r[i] > INT32_MIN && r[i] <= INT32_MAX;
      }
    if (!fits || count_distinct(P->t, key, nk) > 16)
      continue;
    i32 res = ic_new(P, mt->origin, 0, ST_FREE, "rest");
    tc_scan(P->t, (u64) n);
    for (i32 i = 0; i < n; i++)
      g->S[res][i] = use[i] ? (i32) r[i] : NA;
    meta_scan(P, res);
    mt->state = ST_DERIVED;
    Op* o = &P->pend[P->npend++];
    memset(o, 0, sizeof *o);
    o->kind = OP_LIN;
    o->a[0] = tcol;
    o->a[1] = res;
    o->a[2] = nterm;
    set_dep(P, tcol, res);
    for (int j = 0; j < nterm; j++) {
      o->a[3 + 2 * j] = coef[j];
      o->a[4 + 2 * j] = terms[j];
      set_dep(P, tcol, terms[j]);
    }
  }
  tc_free(P->t, r);
  tc_free(P->t, use);
  tc_free(P->t, key);
}
// one column for each pattern of missing values
static void plan_masks(Planner* P)
{
  Eng* g = P->g;
  i32 n = P->n;
  i32 nic0 = g->nic;
  for (i32 x = 0; x < nic0; x++) {
    Meta* m = &P->meta[x];
    if (m->state != ST_FREE || m->nna == 0 || m->ismask || m->mask >= 0)
      continue;
    i32 found = -1;
    for (i32 k = 0; k < g->nic && found < 0; k++) {
      if (!P->meta[k].ismask)
        continue;
      int same = 1;
      i32 i = 0;
      for (; i < n && same; i++)
        same = (g->S[x][i] == NA) == (g->S[k][i] != 0);
      tc_scan(P->t, (u64) i);
      if (same)
        found = k;
    }
    if (found < 0) {
      found = ic_new(P, m->origin, 0, ST_FREE, "missing");
      tc_scan(P->t, (u64) n);
      for (i32 i = 0; i < n; i++)
        g->S[found][i] = g->S[x][i] == NA;
      meta_scan(P, found);
      P->meta[found].ismask = 1;
    }
    P->meta[x].mask = found;
  }
}

// ---------------------------------------------------------------- the order of the rows
typedef struct {
  i32 nkey;
  i32 key[4];
  i32 grouped0;
  i32 na_last[4];
  i32 ngv;
  i32* gv;
  double tie_bits;
} OrderKey;
// Is x in order within every run of rows that the keys so far hold equal?
static int ordered_within(const i32* x, const u8* brk, i32 n, int na_last)
{
  for (i32 i = 1; i < n; i++) {
    if (brk[i])
      continue;
    i32 a = x[i - 1], b = x[i];
    if (a == b)
      continue;
    if (a == NA || b == NA) {
      if ((a == NA) != na_last)
        continue;
      return 0;
    }
    if (a > b)
      return 0;
  }
  return 1;
}
static void plan_order_key(Planner* P, OrderKey* ok)
{
  Eng* g = P->g;
  i32 n = P->n;
  memset(ok, 0, sizeof *ok);
  u8* brk = (u8*) tc_array(P->t, (size_t) n + 1, 1); // a new run of the keys so far starts here
  brk[0] = 1;
  for (int level = 0; level < 4; level++) {
    i32 best = -1, bruns = 0, bgrouped = 0, bnal = 1;
    for (i32 j = 0; j < g->ncol; j++) {
      Meta* m = &P->meta[j];
      if (m->card < 2)
        continue;
      int used = 0;
      for (int q = 0; q < ok->nkey; q++)
        used |= ok->key[q] == j;
      if (used)
        continue;
      tc_scan(P->t, 2 * (u64) n);
      const i32* x = g->S[j];
      int grouped = 0, nal = 1;
      if (!ordered_within(x, brk, n, 1)) {
        nal = 0;
        if (!ordered_within(x, brk, n, 0)) {
          if (level > 0 || m->card > 4096)
            continue;
          // each value in one run?
          tc_scan(P->t, (u64) n);
          size_t mark = tc_mark(P->t);
          Map seen;
          map_init(P->t, &seen, 8);
          int f, okg = 1;
          for (i32 i = 0; i < n && okg; i++)
            if (i == 0 || x[i] != x[i - 1]) {
              map_at(&seen, (u64) (u32) x[i] + 1, &f);
              okg = !f;
            }
          tc_release(P->t, mark);
          if (!okg)
            continue;
          grouped = 1;
        }
      }
      tc_scan(P->t, (u64) n);
      i32 runs = 0;
      for (i32 i = 0; i < n; i++)
        runs += brk[i] || x[i] != x[i - 1];
      if (runs > bruns) {
        bruns = runs;
        best = j;
        bgrouped = grouped;
        bnal = nal;
      }
    }
    if (best < 0)
      break;
    i32 runs0 = 0;
    for (i32 i = 0; i < n; i++)
      runs0 += brk[i];
    if (bruns == runs0)
      break;
    const i32* x = g->S[best];
    ok->key[ok->nkey] = best;
    ok->na_last[ok->nkey] = bnal;
    if (level == 0 && bgrouped) {
      ok->grouped0 = 1;
      ok->gv = (i32*) tc_array(P->t, (size_t) P->meta[best].card + 2, sizeof(i32));
      for (i32 i = 0; i < n; i++)
        if (i == 0 || x[i] != x[i - 1])
          ok->gv[ok->ngv++] = x[i];
    }
    ok->nkey++;
    for (i32 i = 1; i < n; i++)
      brk[i] |= x[i] != x[i - 1];
  }
  // what the order within ties would cost if it had no pattern
  double bits = 0, squares = 0;
  i32 run = 0;
  for (i32 i = 0; i <= n; i++) {
    if (i == n || brk[i]) {
      for (i32 q = 2; q <= run; q++)
        bits += log2((double) q);
      squares += (double) run * run;
      run = 0;
    }
    run++;
  }
  ok->tie_bits = bits;
  if (ok->nkey == 0 || bits > 2.0 * n || squares > 64.0 * n)
    ok->nkey = 0;
  tc_free(P->t, brk);
}

// ---------------------------------------------------------------- rows grouped by a key
typedef struct {
  i32 ne;
  i32 e[W_MAXE];
  i32 na;
  i32 a[W_MAXA];
} Grouping;

static i32* sorted_by(Planner* P, const i32* cols, int nc, i32 tcol)
{
  Eng* g = P->g;
  if (nc > W_MAXE)
    tc_fail(P->t);
  SortKey sk;
  memset(&sk, 0, sizeof sk);
  for (int j = 0; j < nc; j++)
    sk.col[sk.nk++] = g->S[cols[j]];
  if (tcol >= 0)
    sk.col[sk.nk++] = g->S[tcol];
  i32* order = (i32*) tc_array(P->t, (size_t) P->n + 1, sizeof(i32));
  for (i32 i = 0; i < P->n; i++)
    order[i] = i;
  if (sk.nk) {
    sort_rows(P->t, order, P->n, &sk);
    tc_scan(P->t, (u64) P->n * (u64) (ilog2((u32) P->n) + 1));
  }
  return order;
}
// bits for a column whose rows are told from the row before in their group
static double delta_cost(Planner* P, i32 c, const i32* order, const u8* newg, u64* k)
{
  i32 n = P->n;
  const i32* x = P->g->S[c];
  double cc;
  i32 nfirst = 0;
  tc_scan(P->t, 2 * (u64) n);
  if (P->meta[c].label) {
    for (i32 i = 0; i < n; i++) {
      int eq = !newg[i] && x[order[i]] == x[order[i - 1]];
      k[i] = (u64) eq;
    }
    cc = h0_bits(P->t, k, n);
    for (i32 i = 0; i < n; i++)
      if (newg[i] || x[order[i]] != x[order[i - 1]])
        k[nfirst++] = (u64) (u32) x[order[i]];
    cc += h0_bits(P->t, k, nfirst);
  } else {
    for (i32 i = 0; i < n; i++)
      k[i] = newg[i] ? (u64) 1 << 40 : (u64) (u32) (x[order[i]] - x[order[i - 1]]);
    cc = h0_bits(P->t, k, n);
    for (i32 i = 0; i < n; i++)
      if (newg[i])
        k[nfirst++] = (u64) (u32) x[order[i]];
    cc += h0_bits(P->t, k, nfirst);
  }
  return cc;
}
static double marginal_cost(Planner* P, i32 c, u64* k)
{
  const i32* x = P->g->S[c];
  tc_scan(P->t, (u64) P->n);
  for (i32 i = 0; i < P->n; i++)
    k[i] = (u64) (u32) x[i];
  return h0_bits(P->t, k, P->n);
}
static int group_candidate(Planner* P, i32 c)
{
  Meta* m = &P->meta[c];
  return m->state == ST_FREE && !m->nna && !m->ismask && c != P->dn && m->card >= 2 && m->max - (i64) m->min < (1 << 22);
}
static double grouping_cost(Planner* P, const i32* e, int ne, u64* k, u8* newg, i32* ngroups)
{
  Eng* g = P->g;
  i32 n = P->n;
  size_t mark = tc_mark(P->t);
  i32* order = sorted_by(P, e, ne, P->dn);
  double total = 0;
  // two passes for each key, one to count the groups and one for the date
  tc_scan(P->t, (u64) n * (2 * (u64) ne + 2));
  memset(newg, 0, (size_t) n);
  newg[0] = 1;
  for (int j = 0; j < ne; j++) {
    const i32* x = g->S[e[j]];
    i32 fresh = 0;
    for (i32 i = 1; i < n; i++)
      newg[i] |= x[order[i]] != x[order[i - 1]];
    for (i32 i = 0; i < n; i++)
      fresh += newg[i];
    total += fresh * log2((double) (P->meta[e[j]].card > 2 ? P->meta[e[j]].card : 2));
  }
  i32 G = 0;
  for (i32 i = 0; i < n; i++)
    G += newg[i];
  *ngroups = G;
  if (P->dn >= 0) {
    const i32* tm = g->S[P->dn];
    for (i32 i = 0; i < n; i++)
      k[i] = newg[i] ? (u64) 1 << 40 : (u64) (u32) (tm[order[i]] - tm[order[i - 1]]);
    total += h0_bits(P->t, k, n);
  }
  for (i32 c = 0; c < g->nic; c++) {
    if (!group_candidate(P, c))
      continue;
    int in = 0;
    for (int j = 0; j < ne; j++)
      in |= e[j] == c;
    if (in)
      continue;
    double a = delta_cost(P, c, order, newg, k), b = marginal_cost(P, c, k);
    total += a < b ? a : b;
  }
  tc_release(P->t, mark);
  return total;
}
// labels first, then numbers, each in the order of the table
static void sort_attributes(Planner* P, Grouping* gr)
{
  Eng* g = P->g;
  for (int i = 0; i < gr->na; i++)
    for (int j = i + 1; j < gr->na; j++) {
      Meta* a = &P->meta[gr->a[i]];
      Meta* b = &P->meta[gr->a[j]];
      i64 ka = ((i64) !a->label << 40) + ((i64) a->origin << 8) + (gr->a[i] >= g->ncol);
      i64 kb = ((i64) !b->label << 40) + ((i64) b->origin << 8) + (gr->a[j] >= g->ncol);
      if (kb < ka) {
        i32 tmp = gr->a[i];
        gr->a[i] = gr->a[j];
        gr->a[j] = tmp;
      }
    }
}
static void plan_grouping(Planner* P, Grouping* gr)
{
  Eng* g = P->g;
  i32 n = P->n;
  memset(gr, 0, sizeof *gr);
  u64* k = (u64*) tc_array(P->t, (size_t) n + 1, sizeof(u64));
  u8* newg = (u8*) tc_array(P->t, (size_t) n + 1, 1);
  i32 ng = 1;
  double best = grouping_cost(P, gr->e, 0, k, newg, &ng);
  while (gr->ne < W_MAXE) {
    double bc = best;
    i32 bx = -1;
    for (i32 c = 0; c < g->nic; c++) {
      if (!group_candidate(P, c) || P->meta[c].card > n / 8)
        continue;
      int in = 0;
      for (int j = 0; j < gr->ne; j++)
        in |= gr->e[j] == c;
      if (in)
        continue;
      if (gr->ne > 0) {
        // a column that mostly repeats within the groups is an attribute of them, not a key
        size_t m2 = tc_mark(P->t);
        i32* order = sorted_by(P, gr->e, gr->ne, P->dn);
        const i32* x = g->S[c];
        i32 eq = 0, rows = 0;
        tc_scan(P->t, (u64) n * (u64) gr->ne);
        for (i32 i = 1; i < n; i++) {
          int same = 1;
          for (int j = 0; j < gr->ne; j++)
            same &= g->S[gr->e[j]][order[i]] == g->S[gr->e[j]][order[i - 1]];
          rows += same;
          eq += same && x[order[i]] == x[order[i - 1]];
        }
        tc_release(P->t, m2);
        if (eq > 0.8 * rows)
          continue;
      }
      gr->e[gr->ne] = c;
      i32 ngc;
      double cost = grouping_cost(P, gr->e, gr->ne + 1, k, newg, &ngc);
      if (cost < bc && ngc <= n / 4) {
        bc = cost;
        bx = c;
      }
    }
    if (bx < 0 || bc > 0.98 * best)
      break;
    gr->e[gr->ne++] = bx;
    best = bc;
    if (P->verbose)
      tc_log("  group by + %s: %.0f bytes\n", P->meta[bx].name, best / 8);
  }
#ifdef TC_MAIN
  if (tc_env("TC_GROUP")) {
    char buf[256];
    snprintf(buf, sizeof buf, "%s", tc_env("TC_GROUP"));
    gr->ne = 0;
    for (char* tok = strtok(buf, ","); tok; tok = strtok(NULL, ","))
      for (i32 c = 0; c < g->nic; c++)
        if (!strcmp(P->meta[c].name, tok))
          gr->e[gr->ne++] = c;
  }
#endif
  if (gr->ne == 0) {
    tc_free(P->t, k);
    tc_free(P->t, newg);
    return;
  }
  // which other columns mostly repeat within a group
  size_t mark = tc_mark(P->t);
  i32* order = sorted_by(P, gr->e, gr->ne, P->dn);
  i32 G;
  grouping_cost(P, gr->e, gr->ne, k, newg, &G);
  double ratio[W_MAXA];
  for (i32 c = 0; c < g->nic; c++) {
    if (!group_candidate(P, c))
      continue;
    int in = 0;
    for (int j = 0; j < gr->ne; j++)
      in |= gr->e[j] == c;
    if (in)
      continue;
    double wc = delta_cost(P, c, order, newg, k), oc = marginal_cost(P, c, k);
    // or told from the mean under one of the key columns
    for (int j = 0; j <= gr->ne && !P->meta[c].label; j++) {
      i32 kc = j < gr->ne ? gr->e[j] : P->dn;
      if (kc < 0)
        continue;
      tc_scan(P->t, 2 * (u64) n);
      size_t m2 = tc_mark(P->t);
      Map idxm;
      map_init(P->t, &idxm, 10);
      const i32* key = g->S[kc];
      const i32* x = g->S[c];
      i32 card = P->meta[kc].card;
      double* sum = (double*) tc_array(P->t, (size_t) card + 1, sizeof(double));
      i32* cnt = (i32*) tc_array(P->t, (size_t) card + 1, sizeof(i32));
      i32* at = (i32*) tc_array(P->t, (size_t) n + 1, sizeof(i32));
      i32 nk = 0;
      int f;
      for (i32 i = 0; i < n; i++) {
        i32* v = map_at(&idxm, (u64) (u32) key[i] + 1, &f);
        if (!f)
          *v = nk++;
        at[i] = *v;
        sum[*v] += x[i];
        cnt[*v]++;
      }
      for (i32 i = 0; i < n; i++)
        k[i] = (u64) (i64) (x[i] - floor(sum[at[i]] / cnt[at[i]] + 0.5));
      double c2 = h0_bits(P->t, k, n) + nk * 16.0;
      if (c2 < oc)
        oc = c2;
      tc_release(P->t, m2);
    }
    if (!(wc < 0.7 * oc || (wc < 0.5 * n && wc < oc)))
      continue;
    double r = wc / (oc + 1);
    if (gr->na < W_MAXA) {
      ratio[gr->na] = r;
      gr->a[gr->na++] = c;
    } else {
      int worst = 0;
      for (int j = 1; j < W_MAXA; j++)
        if (ratio[j] > ratio[worst])
          worst = j;
      if (r < ratio[worst]) {
        ratio[worst] = r;
        gr->a[worst] = c;
      }
    }
    if (P->verbose)
      tc_log("  attribute %s: %.0f bytes in groups, %.0f otherwise\n", P->meta[c].name, wc / 8, oc / 8);
  }
  sort_attributes(P, gr);
  tc_release(P->t, mark);
  tc_free(P->t, k);
  tc_free(P->t, newg);
}
static WSpec* build_wspec(Planner* P, const Grouping* gr)
{
  Eng* g = P->g;
  i32 n = P->n;
  WSpec* w = (WSpec*) tc_alloc(P->t, sizeof(WSpec));
  w->ne = gr->ne;
  for (int j = 0; j < gr->ne; j++) {
    Meta* m = &P->meta[gr->e[j]];
    w->e[j].ic = gr->e[j];
    w->e[j].label = m->label;
    w->e[j].min = m->min;
    w->e[j].bits = bits_for((i64) m->max - m->min);
  }
  w->tic = P->dn;
  if (P->dn >= 0) {
    w->tmin = P->meta[P->dn].min;
    w->tbits = bits_for((i64) P->meta[P->dn].max - P->meta[P->dn].min);
    w->period = 7;
  }
  w->na = gr->na;
  // the group of each row, to try keys for the first rows of groups
  u8* newg = (u8*) tc_array(P->t, (size_t) n + 1, 1);
  newg[0] = 1;
  tc_scan(P->t, (u64) n * (u64) gr->ne);
  for (i32 i = 1; i < n; i++)
    for (int j = 0; j < gr->ne; j++)
      newg[i] |= g->S[gr->e[j]][i] != g->S[gr->e[j]][i - 1];
  for (int a = 0; a < gr->na; a++) {
    Meta* m = &P->meta[gr->a[a]];
    w->a[a].ic = gr->a[a];
    w->a[a].label = m->label;
    w->a[a].cyc = m->cyc;
    w->a[a].min = m->cyc ? 0 : m->min;
    w->a[a].bits = bits_for(m->cyc ? m->cyc - 1 : (i64) m->max - m->min);
    w->a[a].ncen = 0;
    if (m->label)
      continue;
    // the key under whose mean the first row of a group is cheapest
    const i32* x = g->S[gr->a[a]];
    int nkeys = gr->ne + a;
    double raw = 0, best;
    tc_scan(P->t, (u64) n);
    for (i32 i = 0; i < n; i++)
      raw += newg[i] ? w->a[a].bits : 0;
    best = 0.9 * raw;
    for (int k1 = 0; k1 < nkeys; k1++)
      for (int k2 = k1; k2 < nkeys; k2++) {
        tc_scan(P->t, (u64) n);
        size_t mark = tc_mark(P->t);
        Stats st;
        stats_init(P->t, &st);
        const i32* c1 = g->S[k1 < gr->ne ? gr->e[k1] : gr->a[k1 - gr->ne]];
        const i32* c2 = g->S[k2 < gr->ne ? gr->e[k2] : gr->a[k2 - gr->ne]];
        double cost = 0;
        for (i32 i = 0; i < n; i++) {
          Ew* e = stats_at(&st, k1 == k2 ? H2(1, (u64) (u32) c1[i]) : H3(2, (u64) (u32) c1[i], (u64) (u32) c2[i]));
          i32 v = x[i] - w->a[a].min;
          if (newg[i])
            cost += e->n ? 2 + 1.5 * log2(1.0 + abs(v - ew_mean(e))) : w->a[a].bits;
          ew_update(e, v, 64);
        }
        if (cost < best) {
          best = cost;
          w->a[a].ncen = k1 == k2 ? 1 : 2;
          w->a[a].cen[0] = k1;
          w->a[a].cen[1] = k2;
        }
        tc_release(P->t, mark);
      }
  }
  w->gid = ic_new(P, gr->e[0], 0, ST_HELPER, "group");
  i32 group = -1;
  tc_scan(P->t, (u64) n);
  for (i32 i = 0; i < n; i++) {
    group += newg[i];
    g->S[w->gid][i] = group;
  }
  meta_scan(P, w->gid);
  P->gid = w->gid;
  P->ngroup = group + 1;
  tc_free(P->t, newg);
  return w;
}

// What the grouped stage makes of the rows under this grouping, in bits. The rows are sorted for it, and put back.
static double wstage_trial(Planner* P, const Grouping* gr)
{
  Eng* g = P->g;
  TC* t = P->t;
  i32 n = P->n;
  size_t mark = tc_mark(t);
  i32* order = sorted_by(P, gr->e, gr->ne, P->dn);
  i32 cols[W_MAXE + W_MAXA + 2], nc = 0;
  for (int j = 0; j < gr->ne; j++)
    cols[nc++] = gr->e[j];
  for (int j = 0; j < gr->na; j++)
    cols[nc++] = gr->a[j];
  if (P->dn >= 0)
    cols[nc++] = P->dn;
  i32* keepS[W_MAXE + W_MAXA + 2];
  i32* keepD[W_MAXE + W_MAXA + 2];
  u8 keepdef[W_MAXE + W_MAXA + 2];
  tc_scan(t, (u64) nc * (u64) n);
  for (i32 q = 0; q < nc; q++) {
    i32 c = cols[q];
    i32* tmp = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
    for (i32 i = 0; i < n; i++)
      tmp[i] = g->S[c][order[i]];
    keepS[q] = g->S[c];
    keepD[q] = g->D[c];
    keepdef[q] = g->def[c];
    g->S[c] = tmp;
    g->D[c] = NULL;
    g->def[c] = 0;
  }
  i32 nic0 = g->nic, gid0 = P->gid, ng0 = P->ngroup;
  WSpec* w = build_wspec(P, gr);
  g->D[w->gid] = NULL;
  g->def[w->gid] = 0;
  Coder rc = g->rc;
  g->rc.enc = 3;
  g->rc.cost = 0;
  double acct[8] = {0};
  code_wstage(g, w, acct);
  double cost = (double) g->rc.cost / 256;
  g->rc = rc;
  tc_free(t, g->D[w->gid]);
  g->D[w->gid] = NULL;
  g->def[w->gid] = 0;
  for (i32 q = 0; q < nc; q++) {
    i32 c = cols[q];
    tc_free(t, g->D[c]);
    g->S[c] = keepS[q];
    g->D[c] = keepD[q];
    g->def[c] = keepdef[q];
  }
  g->nic = nic0;
  P->gid = gid0;
  P->ngroup = ng0;
  tc_release(t, mark);
  return cost;
}
// Which of the columns that the groups cover make the key: moves of one column are tried with the coder.
static void refine_grouping(Planner* P, Grouping* gr)
{
  double cur = wstage_trial(P, gr);
  for (;;) {
    Grouping bestg = *gr;
    double bestc = cur;
    // an attribute into the key, at its end or at its start
    for (int a = 0; a < gr->na && gr->ne < W_MAXE; a++) {
      Meta* m = &P->meta[gr->a[a]];
      if (m->cyc || m->nna || (!m->label && m->card > 4096))
        continue;
      for (int front = 0; front < 2; front++) {
        Grouping t2 = *gr;
        if (front) {
          memmove(t2.e + 1, t2.e, (size_t) t2.ne * sizeof(i32));
          t2.e[0] = gr->a[a];
        } else
          t2.e[t2.ne] = gr->a[a];
        t2.ne++;
        memmove(t2.a + a, t2.a + a + 1, (size_t) (t2.na - a - 1) * sizeof(i32));
        t2.na--;
        double c = wstage_trial(P, &t2);
        if (c < bestc) {
          bestc = c;
          bestg = t2;
        }
      }
    }
    // a key column out of the key
    for (int j = 0; j < gr->ne && gr->ne > 1 && gr->na < W_MAXA; j++) {
      Grouping t2 = *gr;
      memmove(t2.e + j, t2.e + j + 1, (size_t) (t2.ne - j - 1) * sizeof(i32));
      t2.ne--;
      t2.a[t2.na++] = gr->e[j];
      sort_attributes(P, &t2);
      double c = wstage_trial(P, &t2);
      if (c < bestc) {
        bestc = c;
        bestg = t2;
      }
    }
    // a key column for an attribute
    for (int j = 0; j < gr->ne; j++)
      for (int a = 0; a < gr->na; a++) {
        Meta* m = &P->meta[gr->a[a]];
        if (m->cyc || m->nna || (!m->label && m->card > 4096))
          continue;
        Grouping t2 = *gr;
        t2.e[j] = gr->a[a];
        t2.a[a] = gr->e[j];
        sort_attributes(P, &t2);
        double c = wstage_trial(P, &t2);
        if (c < bestc) {
          bestc = c;
          bestg = t2;
        }
      }
    // a key column for two attributes: what one column tells may be told better by two
    for (int j = 0; j < gr->ne && gr->ne < W_MAXE; j++)
      for (int a = 0; a < gr->na; a++)
        for (int b = a + 1; b < gr->na; b++) {
          Meta* ma = &P->meta[gr->a[a]];
          Meta* mb = &P->meta[gr->a[b]];
          if (ma->cyc || ma->nna || (!ma->label && ma->card > 4096) || mb->cyc || mb->nna || (!mb->label && mb->card > 4096))
            continue;
          Grouping t2 = *gr;
          t2.e[j] = gr->a[a];
          t2.e[t2.ne++] = gr->a[b];
          t2.a[a] = gr->e[j];
          memmove(t2.a + b, t2.a + b + 1, (size_t) (t2.na - b - 1) * sizeof(i32));
          t2.na--;
          sort_attributes(P, &t2);
          double c = wstage_trial(P, &t2);
          if (c < bestc) {
            bestc = c;
            bestg = t2;
          }
        }
    if (bestc > 0.998 * cur)
      break;
    cur = bestc;
    *gr = bestg;
    if (P->verbose) {
      tc_log("  groups by");
      for (int j = 0; j < gr->ne; j++)
        tc_log(" %s", P->meta[gr->e[j]].name);
      tc_log(": %.0f bytes\n", cur / 8);
    }
  }
}

// ---------------------------------------------------------------- contexts for one column
typedef struct {
  // what is asked of a pass
  int mode; // 0 collect residuals, 1 score contexts, 2 try centres
  i64* resid;
  i32 nresid, maxrows;
  // scoring
  i32 ncand;
  CtxSpec* cand;
  double* cost;
  u32* cnt; // per candidate: counts of (context, symbol), then of contexts
  double c0[256];
  double n0;
  i32 slo;
  int nbits;
  // centres
  i32 ncen;
  StatSpec* cen;
  Stats* cst;
  double* ccost; // per centre: mean (slow), mean (fast), last
  i32 base;
  i64 glast;
  double plain;
} Probe;
#define SC_BITS 18
#define SC_CTX 16

static void probe_row(Eng* g, const CodeSpec* s, i32 row, i64 r, const i32* av, Ew* const* es)
{
  Probe* p = (Probe*) g->probe_arg;
  (void) row;
  if (p->mode == 0) {
    if (p->nresid < p->maxrows)
      p->resid[p->nresid] = r;
    p->nresid++;
    return;
  }
  if (p->mode == 2) {
    // the value itself
    r += s->fallback;
    p->plain += log2(1.0 + fabs((double) (r - p->base)));
    for (i32 k = 0; k < p->ncen; k++) {
      u64 key = stat_key(&p->cen[k], k, av);
      Ew* slow = stats_at(&p->cst[0], key);
      Ew* fast = stats_at(&p->cst[1], key);
      i64 c0 = slow->n ? (i64) ew_mean(slow) + p->base : p->glast;
      i64 c1 = fast->n ? (i64) ew_mean(fast) + p->base : p->glast;
      i64 c2 = slow->last != NA ? slow->last : p->glast;
      p->ccost[3 * k] += log2(1.0 + fabs((double) (r - c0)));
      p->ccost[3 * k + 1] += log2(1.0 + fabs((double) (r - c1)));
      p->ccost[3 * k + 2] += log2(1.0 + fabs((double) (r - c2)));
      i32 x = (i32) clip64(r - p->base, -(1 << 22), 1 << 22);
      ew_update(slow, x, 48);
      ew_update(fast, x, 8);
      slow->last = (i32) clip64(r, INT32_MIN + 1, INT32_MAX);
    }
    p->glast = r;
    return;
  }
  if (p->nresid++ >= p->maxrows)
    return;
  int sym = p->nbits <= 6 ? (int) ((r - s->rbase) & 255) : clip(fbucket((i32) clip64(r - p->slo - 96, -(1 << 30), 1 << 30), 8) + 128, 0, 255);
  double p0 = (p->c0[sym] + 0.05) / (p->n0 + 0.05 * 256);
  for (i32 k = 0; k < p->ncand; k++) {
    u64 h = ctx_hash(&p->cand[k], k, av, es);
    u32* tab = p->cnt + (size_t) k * (((size_t) 1 << SC_BITS) + ((size_t) 1 << SC_CTX));
    u32* cs = &tab[hmix(h, (u64) sym) >> (64 - SC_BITS)];
    u32* ct = &tab[((size_t) 1 << SC_BITS) + (h >> (64 - SC_CTX))];
    double c = *cs < *ct ? *cs : *ct;
    p->cost[k] -= log2((c + p0) / (*ct + 1.0));
    ++*cs;
    ++*ct;
  }
  p->c0[sym]++;
  p->n0++;
}
static void run_probe(Planner* P, CodeSpec* s, Probe* p)
{
  Eng* g = P->g;
  // the destination is written again with the values it has
  i32* keep = g->D[s->dst];
  g->D[s->dst] = NULL;
  g->def[s->dst] = 0;
  g->probe = probe_row;
  g->probe_arg = p;
  // what its rows look up, which no model counts: a trial stops after so
  // many rows, and a table may not have them
  u64 rows = (u64) (g->trial_rows && g->trial_rows < g->n ? g->trial_rows : g->n);
  tc_work(P->t, rows * (u64) (p->mode == 2 ? 2 * p->ncen : p->mode == 1 ? p->ncand : 1));
  size_t mark = tc_mark(P->t);
  code_column(g, s);
  // more rows than the column has values: it was coded without its mask
  if (p->mode == 0 && p->nresid > p->maxrows)
    tc_fail(P->t);
  g->probe = NULL;
  tc_free(P->t, g->D[s->dst]);
  g->D[s->dst] = keep;
  g->def[s->dst] = 1;
  tc_release(P->t, mark);
}
static int cmp_i64(const void* a, const void* b)
{
  i64 x = *(const i64*) a, y = *(const i64*) b;
  return x < y ? -1 : x > y;
}
typedef struct {
  CtxSpec c;
  double cost;
} Scored;
static int cmp_scored(const void* a, const void* b)
{
  double x = ((const Scored*) a)->cost, y = ((const Scored*) b)->cost;
  return x < y ? -1 : x > y;
}
static void score_batch(Planner* P, CodeSpec* s, Probe* p, Scored* sc, i32 n)
{
  enum { BATCH = 48 };
  size_t per = ((size_t) 1 << SC_BITS) + ((size_t) 1 << SC_CTX);
  CtxSpec cand[BATCH];
  double cost[BATCH];
  for (i32 at = 0; at < n; at += BATCH) {
    i32 m = n - at < BATCH ? n - at : BATCH;
    size_t mark = tc_mark(P->t);
    p->cnt = (u32*) tc_array(P->t, per * (size_t) m, sizeof(u32));
    for (i32 k = 0; k < m; k++) {
      cand[k] = sc[at + k].c;
      cost[k] = 0;
    }
    p->mode = 1;
    p->ncand = m;
    p->cand = cand;
    p->cost = cost;
    p->nresid = 0;
    p->n0 = 0;
    memset(p->c0, 0, sizeof p->c0);
    // the scores are of the first rows, and no row after them is looked at
    P->g->trial_rows = p->maxrows;
    run_probe(P, s, p);
    P->g->trial_rows = 0;
    for (i32 k = 0; k < m; k++)
      sc[at + k].cost = cost[k];
    tc_release(P->t, mark);
  }
}
static int ctx_has(const CtxSpec* c, int kind, i32 idx)
{
  for (int j = 0; j < c->nterm; j++)
    if (c->kind[j] == kind && c->idx[j] == idx)
      return 1;
  return 0;
}
static int ctx_join(CtxSpec* out, const CtxSpec* a, const CtxSpec* b)
{
  *out = *a;
  for (int j = 0; j < b->nterm; j++) {
    if (ctx_has(out, b->kind[j], b->idx[j]))
      continue;
    if (out->nterm == 3)
      return 0;
    out->kind[out->nterm] = b->kind[j];
    out->idx[out->nterm++] = b->idx[j];
  }
  // one order for the same set
  for (int i = 0; i < out->nterm; i++)
    for (int j = i + 1; j < out->nterm; j++)
      if (out->kind[j] * 4096 + out->idx[j] < out->kind[i] * 4096 + out->idx[i]) {
        i32 tk = out->kind[i], ti = out->idx[i];
        out->kind[i] = out->kind[j];
        out->idx[i] = out->idx[j];
        out->kind[j] = tk;
        out->idx[j] = ti;
      }
  return out->nterm > a->nterm && out->nterm > b->nterm;
}
static int ctx_same(const CtxSpec* a, const CtxSpec* b)
{
  if (a->nterm != b->nterm)
    return 0;
  for (int j = 0; j < a->nterm; j++)
    if (a->kind[j] != b->kind[j] || a->idx[j] != b->idx[j])
      return 0;
  return 1;
}

#define PLAN_NCTX 20
static void print_ctx(Planner* P, const Atom* atom, const StatSpec* stat, const CtxSpec* c)
{
  tc_log(" [");
  for (int j = 0; j < c->nterm; j++) {
    i32 id = c->idx[j];
    if (c->kind[j] == T_ATOM)
      tc_log("%s%s/%d", j ? " " : "", P->meta[atom[id].ic].name, atom[id].div);
    else
      tc_log("%s%s(%s%s%s,%d)", j ? " " : "", c->kind[j] == T_MEAN ? "mean" : c->kind[j] == T_LAST ? "last" : "exact", P->meta[atom[stat[id].atom[0]].ic].name, stat[id].natom > 1 ? "+" : "",
             stat[id].natom > 1 ? P->meta[atom[stat[id].atom[1]].ic].name : "", stat[id].rate);
  }
  tc_log("]");
}
// 'out' is 'base' with these contexts and selectors, and only the atoms and statistics that they and the centre use.
static void finish_spec(Planner* P, const CodeSpec* base, const CtxSpec* chosen, i32 nch, const CtxSpec* sel, const i32* selsize, CodeSpec* out)
{
  TC* t = P->t;
  const Atom* atom = base->atom;
  const StatSpec* stat = base->stat;
  i32 natom = base->natom, nstat = base->nstat;
  CodeSpec r = *base;
  i32* amap = (i32*) tc_array(t, (size_t) natom + 1, sizeof(i32));
  i32* smap = (i32*) tc_array(t, (size_t) nstat + 1, sizeof(i32));
  for (i32 a = 0; a < natom; a++)
    amap[a] = -1;
  for (i32 k = 0; k < nstat; k++)
    smap[k] = -1;
  Atom* fa = (Atom*) tc_array(t, CS_MAXATOM + 1, sizeof(Atom));
  StatSpec* fs = (StatSpec*) tc_array(t, CS_MAXSTAT + 1, sizeof(StatSpec));
  CtxSpec* fc = (CtxSpec*) tc_array(t, (size_t) nch + 1, sizeof(CtxSpec));
  i32 nfa = 0, nfs = 0, nfc = 0;
  r.msize[0] = r.msize[1] = 1;
  memset(r.msel, 0, sizeof r.msel);
#define USE_ATOM(a) (amap[a] < 0 ? (fa[nfa] = atom[a], amap[a] = nfa++) : amap[a])
  if (r.has_center) {
    for (int q = 0; q < r.cstat.natom; q++)
      r.cstat.atom[q] = USE_ATOM(r.cstat.atom[q]);
  }
  for (i32 k = 0; k < nch + 2; k++) {
    if (k >= nch && (!sel || selsize[k - nch] <= 1))
      continue;
    CtxSpec c = k < nch ? chosen[k] : sel[k - nch];
    int ok = 1;
    for (int j = 0; j < c.nterm && ok; j++) {
      if (c.kind[j] == T_ATOM) {
        if (amap[c.idx[j]] < 0 && nfa >= CS_MAXATOM)
          ok = 0;
        else
          c.idx[j] = USE_ATOM(c.idx[j]);
      } else {
        i32 id = c.idx[j];
        if (smap[id] < 0) {
          if (nfs >= CS_MAXSTAT || nfa + stat[id].natom > CS_MAXATOM)
            ok = 0;
          else {
            StatSpec st = stat[id];
            for (int q = 0; q < st.natom; q++)
              st.atom[q] = USE_ATOM(st.atom[q]);
            fs[nfs] = st;
            smap[id] = nfs++;
          }
        }
        if (ok)
          c.idx[j] = smap[id];
      }
    }
    if (k < nch) {
      if (ok)
        fc[nfc++] = c;
    } else if (ok) {
      r.msel[k - nch] = c;
      r.msize[k - nch] = selsize[k - nch];
    }
  }
#undef USE_ATOM
  r.natom = nfa;
  r.atom = fa;
  r.nstat = nfs;
  r.stat = fs;
  r.nctx = nfc;
  r.ctx = fc;
  *out = r;
}
// What the coder makes of the first rows with these contexts, in bits.
static double trial_cost(Planner* P, const CodeSpec* base, const CtxSpec* set, i32 nset, const CtxSpec* sel, const i32* selsize)
{
  Eng* g = P->g;
  TC* t = P->t;
  size_t mark = tc_mark(t);
  CodeSpec ts;
  finish_spec(P, base, set, nset, sel, selsize, &ts);
  i32* keep = g->D[ts.dst];
  Coder rc = g->rc;
  g->D[ts.dst] = NULL;
  g->def[ts.dst] = 0;
  g->rc.enc = 3;
  g->rc.cost = 0;
  g->trial_rows = P->trial_rows;
  code_column(g, &ts);
  double cost = (double) g->rc.cost / 256;
  g->trial_rows = 0;
  g->rc = rc;
  tc_free(t, g->D[ts.dst]);
  g->D[ts.dst] = keep;
  g->def[ts.dst] = 1;
  tc_release(t, mark);
  return cost;
}
static void set_centre(CodeSpec* s, const StatSpec* cen, i32 k)
{
  s->has_center = k >= 0;
  if (k < 0)
    return;
  s->cstat = cen[k / 3];
  s->center_kind = k % 3 == 2;
  s->center_rate = k % 3 == 1 ? 8 : 48;
}
// the range of what the centre leaves, and where to clip it for the statistics
static void set_range(Planner* P, CodeSpec* s, Probe* pr, const Meta* mx)
{
  i64 lo = mx->min, hi = mx->max;
  s->scale = 1;
  s->clip_lo = -(1 << 20);
  s->clip_hi = 1 << 20;
  s->nbits = 1;
  s->rbase = 0;
  pr->mode = 0;
  pr->nresid = 0;
  run_probe(P, s, pr);
  if (pr->nresid > 0) {
    qsort(pr->resid, (size_t) pr->nresid, sizeof(i64), cmp_i64);
    tc_scan(P->t, (u64) pr->nresid * (u64) (ilog2((u32) pr->nresid) + 1));
    lo = pr->resid[0];
    hi = pr->resid[pr->nresid - 1];
    if (hi - lo >= ((i64) 1 << 32) - 1)
      tc_fail(P->t);
    s->rbase = to_i32(lo);
    s->nbits = bits_for(hi - lo);
    if (s->nbits > 2) {
      // the middle of the code tree at the median: the weights of the mixer go by depth
      i64 med = pr->resid[pr->nresid / 2];
      int b = 1;
      while (b < 32 && (med - ((i64) 1 << (b - 1)) > lo || med + ((i64) 1 << (b - 1)) <= hi))
        b++;
      if (b <= 31) {
        s->nbits = b;
        s->rbase = to_i32(med - ((i64) 1 << (b - 1)));
      }
    }
    i64 q1 = pr->resid[pr->nresid / 50], q2 = pr->resid[pr->nresid - 1 - pr->nresid / 50];
    s->clip_lo = (i32) clip64(q1 < 0 ? q1 : 0, -(1 << 20), 0);
    s->clip_hi = (i32) clip64(q2 > 0 ? q2 : 0, 0, 1 << 20);
    pr->slo = (i32) clip64(pr->resid[pr->nresid / 2] - 96, INT32_MIN / 2, INT32_MAX / 2);
  }
  if (s->nbits <= 2) {
    s->scale = 256;
    s->clip_lo = (i32) clip64(lo, -4, 0);
    s->clip_hi = (i32) clip64(hi, 0, 4);
  }
}
// With 'quick', only what the column costs with its centre and no context is found, and nothing is returned.
// A plan that outlives the search that made it, which is released here:
// the candidates and their scores grow with the columns of the table, and
// the residuals of the probes with its rows.
static CodeSpec* keep_spec(TC* t, CodeSpec* s, size_t mark)
{
  tc_pin(s);
  tc_pin(s->atom);
  tc_pin(s->stat);
  tc_pin(s->ctx);
  tc_release(t, mark);
  return s;
}
static CodeSpec* plan_code(Planner* P, i32 x, i32 active, i32 trav, double* quick)
{
  Eng* g = P->g;
  TC* t = P->t;
  i32 n = P->n;
  Meta* mx = &P->meta[x];
  size_t mark = tc_mark(t);
  CodeSpec* s = (CodeSpec*) tc_alloc(t, sizeof(CodeSpec));
  s->dst = x;
  s->active = active;
  s->trav = trav;
  s->scale = 1;
  s->cyc = mx->cyc;
  s->vmin = 0;
  s->clip_lo = -(1 << 20);
  s->clip_hi = 1 << 20;
  i32 nactive = n - mx->nna;

  // ---- atoms: every column there is, exactly and coarsely
  Atom* atom = (Atom*) tc_array(t, 3 * (size_t) g->nic + 2, sizeof(Atom));
  i32* exact_of = (i32*) tc_array(t, (size_t) g->nic + 1, sizeof(i32));
  i32 natom = 0;
  for (i32 c = 0; c < g->nic; c++) {
    exact_of[c] = -1;
    Meta* m = &P->meta[c];
    if (!P->avail[c] || c == x || c == active || m->card + (m->nna > 0) < 2)
      continue;
    {
      // the same on every row that is coded: it tells nothing
      const i32* v = g->S[c];
      const i32* act = active >= 0 ? g->S[active] : NULL;
      i32 first = 0, varies = 0, seen = 0;
      i32 i = 0;
      for (; i < n && !varies; i++) {
        if (act && act[i] != 0)
          continue;
        if (!seen) {
          first = v[i];
          seen = 1;
        } else
          varies = v[i] != first;
      }
      tc_scan(t, (u64) i);
      if (!varies)
        continue;
    }
    if (m->card <= 65536) {
      exact_of[c] = natom;
      atom[natom++] = (Atom){c, m->min, 1};
    }
    if (m->card > 64 && !m->label) {
      i64 range = (i64) m->max - m->min + 1;
      atom[natom++] = (Atom){c, m->min, (i32) ((range + 31) / 32)};
      if (!m->cyc)
        atom[natom++] = (Atom){c, m->med, -4};
    }
  }
  s->natom = natom;
  s->atom = atom;
  int numeric = !mx->label && !mx->ismask && mx->card > 4 && !mx->cyc;

  // ---- the centre
  s->fallback = mx->cyc ? 0 : mx->min;
  Probe pr;
  memset(&pr, 0, sizeof pr);
  pr.maxrows = nactive > 0 ? nactive : 1;
  pr.resid = (i64*) tc_array(t, (size_t) pr.maxrows + 1, sizeof(i64));
  s->nbits = 1;
  if (numeric && nactive > 0) {
    // the median, to keep sums small
    pr.mode = 0;
    pr.nresid = 0;
    run_probe(P, s, &pr);
    qsort(pr.resid, (size_t) pr.nresid, sizeof(i64), cmp_i64);
    tc_scan(t, (u64) pr.nresid * (u64) (ilog2((u32) pr.nresid) + 1));
    s->fallback = to_i32((i64) mx->min + pr.resid[pr.nresid / 2]);

    StatSpec* cen = (StatSpec*) tc_array(t, (size_t) natom + 64, sizeof(StatSpec));
    i32 ncen = 0;
    for (i32 a = 0; a < natom; a++)
      if (atom[a].div == 1)
        cen[ncen++] = (StatSpec){1, {a, 0, 0}, 48};
    i32 nsingle = ncen;
    for (int round = 0; round < 2; round++) {
      // all the candidates share the two stores, which hold what a model's do
      Stats cst[2];
      stats_init(t, &cst[0]);
      stats_init(t, &cst[1]);
      stats_limit(&cst[0], stats_room(n));
      stats_limit(&cst[1], stats_room(n));
      pr.mode = 2;
      pr.ncen = ncen;
      pr.cen = cen;
      pr.cst = cst;
      pr.ccost = (double*) tc_array(t, 3 * (size_t) ncen + 1, sizeof(double));
      pr.base = s->fallback;
      pr.glast = s->fallback;
      pr.plain = 0;
      run_probe(P, s, &pr);
      if (round == 1)
        break;
      // pairs of the eight best single keys
      i32 top8[8], n8 = 0;
      for (;;) {
        i32 bk = -1;
        for (i32 q = 0; q < nsingle; q++) {
          int in = 0;
          for (i32 j = 0; j < n8; j++)
            in |= top8[j] == q;
          double c1 = pr.ccost[3 * q] < pr.ccost[3 * q + 2] ? pr.ccost[3 * q] : pr.ccost[3 * q + 2];
          double cb = bk < 0 ? 0 : (pr.ccost[3 * bk] < pr.ccost[3 * bk + 2] ? pr.ccost[3 * bk] : pr.ccost[3 * bk + 2]);
          if (!in && P->meta[atom[cen[q].atom[0]].ic].card <= 4096 && (bk < 0 || c1 < cb))
            bk = q;
        }
        if (bk < 0 || n8 == 8)
          break;
        top8[n8++] = bk;
      }
      for (i32 i = 0; i < n8; i++)
        for (i32 j = i + 1; j < n8; j++)
          cen[ncen++] = (StatSpec){2, {cen[top8[i]].atom[0], cen[top8[j]].atom[0], 0}, 48};
    }
    // the twelve that look best, and none: each tried with the coder
    i32 tryk[13], ntry = 0;
    for (;;) {
      i32 bk = -1;
      for (i32 k = 0; k < 3 * ncen; k++) {
        int in = 0;
        for (i32 q = 0; q < ntry; q++)
          in |= tryk[q] == k;
        if (!in && pr.ccost[k] < pr.plain && (bk < 0 || pr.ccost[k] < pr.ccost[bk]))
          bk = k;
      }
      if (bk < 0 || ntry == 12)
        break;
      tryk[ntry++] = bk;
    }
    tryk[ntry++] = -1;
    CtxSpec plainctx = {0, {0, 0, 0}, {0, 0, 0}};
    double best = 0;
    i32 bestk = -1;
    for (i32 q = 0; q < ntry; q++) {
      set_centre(s, cen, tryk[q]);
      set_range(P, s, &pr, mx);
      double c = trial_cost(P, s, &plainctx, 1, NULL, NULL);
      if (q == 0 || c < best) {
        best = c;
        bestk = tryk[q];
      }
    }
    set_centre(s, cen, bestk);
    if (P->verbose && s->has_center && !quick)
      tc_log("    centre of %s: %s under %s%s%s\n", mx->name, s->center_kind ? "last" : "mean", P->meta[atom[s->cstat.atom[0]].ic].name, s->cstat.natom > 1 ? " + " : "",
             s->cstat.natom > 1 ? P->meta[atom[s->cstat.atom[1]].ic].name : "");
  }
  set_range(P, s, &pr, mx);
  if (quick) {
    CtxSpec plainctx = {0, {0, 0, 0}, {0, 0, 0}};
    *quick = trial_cost(P, s, &plainctx, 1, NULL, NULL);
    tc_release(t, mark);
    return NULL;
  }
  {
    // A column that costs next to nothing as it is has no context to look for.
    CtxSpec plainctx = {0, {0, 0, 0}, {0, 0, 0}};
    i32 tried = nactive < P->trial_rows ? nactive : P->trial_rows;
    if (trial_cost(P, s, &plainctx, 1, NULL, NULL) < 256 + 0.01 * tried) {
      finish_spec(P, s, &plainctx, 1, NULL, NULL, s);
      return keep_spec(t, s, mark);
    }
  }
  pr.nbits = s->nbits;
  pr.maxrows = 150000;

  i32 fast = tc_env("TC_FAST") ? atoi(tc_env("TC_FAST")) : 4;
  // ---- statistics under each column, then under pairs of the better ones
  StatSpec* stat = (StatSpec*) tc_array(t, 3 * (size_t) natom + 2 * 45 + 8, sizeof(StatSpec));
  i32 nstat = 0;
  for (i32 a = 0; a < natom; a++)
    if (atom[a].div == 1) {
      stat[nstat++] = (StatSpec){1, {a, 0, 0}, fast};
      stat[nstat++] = (StatSpec){1, {a, 0, 0}, 12};
      stat[nstat++] = (StatSpec){1, {a, 0, 0}, 48};
    }
  s->stat = stat;
  s->nstat = nstat;
  i32 cap = 4 * nstat + natom + 600;
  Scored* sc = (Scored*) tc_array(t, (size_t) cap, sizeof(Scored));
  i32 nsc = 0;
  sc[nsc++].c = (CtxSpec){0, {0, 0, 0}, {0, 0, 0}};
  for (i32 a = 0; a < natom; a++)
    if (atom[a].div != 1 || P->meta[atom[a].ic].card <= 4096)
      sc[nsc++].c = (CtxSpec){1, {T_ATOM, 0, 0}, {a, 0, 0}};
  for (i32 k = 0; k < nstat; k++) {
    sc[nsc++].c = (CtxSpec){1, {T_MEAN, 0, 0}, {k, 0, 0}};
    if (stat[k].rate == fast) {
      sc[nsc++].c = (CtxSpec){1, {T_LAST, 0, 0}, {k, 0, 0}};
      sc[nsc++].c = (CtxSpec){1, {T_EXACT, 0, 0}, {k, 0, 0}};
    }
  }
  score_batch(P, s, &pr, sc, nsc);
  double plain = sc[0].cost;
  // the ten columns whose statistics or values tell most
  i32 top[10], ntop = 0;
  {
    Scored* tmp = (Scored*) tc_array(t, (size_t) nsc, sizeof(Scored));
    memcpy(tmp, sc, (size_t) nsc * sizeof(Scored));
    qsort(tmp, (size_t) nsc, sizeof(Scored), cmp_scored);
    for (i32 k = 0; k < nsc && ntop < 10; k++) {
      if (tmp[k].c.nterm == 0)
        continue;
      i32 a = tmp[k].c.kind[0] == T_ATOM ? tmp[k].c.idx[0] : stat[tmp[k].c.idx[0]].atom[0];
      if (atom[a].div != 1 || P->meta[atom[a].ic].card > 4096)
        continue;
      int seen = 0;
      for (i32 j = 0; j < ntop; j++)
        seen |= top[j] == a;
      if (!seen)
        top[ntop++] = a;
    }
    tc_free(t, tmp);
  }
  i32 first_pair = nsc;
  for (i32 i = 0; i < ntop; i++)
    for (i32 j = i + 1; j < ntop; j++) {
      if ((i64) P->meta[atom[top[i]].ic].card * P->meta[atom[top[j]].ic].card > ((i64) 1 << 22))
        continue;
      stat[nstat] = (StatSpec){2, {top[i], top[j], 0}, fast};
      stat[nstat + 1] = (StatSpec){2, {top[i], top[j], 0}, 48};
      sc[nsc++].c = (CtxSpec){1, {T_MEAN, 0, 0}, {nstat, 0, 0}};
      sc[nsc++].c = (CtxSpec){1, {T_LAST, 0, 0}, {nstat, 0, 0}};
      sc[nsc++].c = (CtxSpec){1, {T_EXACT, 0, 0}, {nstat, 0, 0}};
      sc[nsc++].c = (CtxSpec){1, {T_MEAN, 0, 0}, {nstat + 1, 0, 0}};
      sc[nsc++].c = (CtxSpec){2, {T_ATOM, T_ATOM, 0}, {top[i], top[j], 0}};
      nstat += 2;
    }
  s->nstat = nstat;
  score_batch(P, s, &pr, sc + first_pair, nsc - first_pair);

  // ---- joins of the best contexts, twice
  for (int round = 0; round < 2; round++) {
    qsort(sc, (size_t) nsc, sizeof(Scored), cmp_scored);
    i32 nbest = round == 0 ? 14 : 10, nwith = 14, first = nsc;
    for (i32 i = 0; i < nbest && i < first; i++)
      for (i32 j = 0; j < nwith && j < first; j++) {
        CtxSpec c;
        if (i == j || !ctx_join(&c, &sc[i].c, &sc[j].c) || nsc >= cap)
          continue;
        int dup = 0;
        for (i32 q = 0; q < nsc && !dup; q++)
          dup = ctx_same(&c, &sc[q].c);
        if (!dup)
          sc[nsc++].c = c;
      }
    // at most: each join is compared with the contexts there are
    tc_scan(t, (u64) nbest * (u64) nwith * (u64) nsc);
    score_batch(P, s, &pr, sc + first, nsc - first);
  }
  qsort(sc, (size_t) nsc, sizeof(Scored), cmp_scored);

  // ---- a pool: the best of each family in turn, so that its contexts differ
  enum { POOL = 128 };
  CtxSpec pool[POOL];
  i32 npool = 0;
  // a share of the trials for each column: wide tables have more columns to plan
  i32 pool_size = clip(2560 / (g->ncol > 0 ? g->ncol : 1), 16, POOL);
  u8* taken = (u8*) tc_array(t, (size_t) nsc + 1, 1);
  u64* family = (u64*) tc_array(t, (size_t) nsc + 1, sizeof(u64));
  for (i32 k = 0; k < nsc; k++) {
    // the columns a context looks at
    u64 f = 0;
    for (int j = 0; j < sc[k].c.nterm; j++) {
      if (sc[k].c.kind[j] == T_ATOM)
        f |= (u64) 1 << (atom[sc[k].c.idx[j]].ic % 64);
      else
        for (int q = 0; q < stat[sc[k].c.idx[j]].natom; q++)
          f |= (u64) 1 << (atom[stat[sc[k].c.idx[j]].atom[q]].ic % 64);
    }
    family[k] = f;
  }
  for (int pass = 0; pass < 32 && npool < pool_size; pass++) {
    u64 seen[POOL];
    i32 nseen = 0;
    for (i32 k = 0; k < nsc && npool < pool_size; k++) {
      if (taken[k] || sc[k].cost >= plain || sc[k].c.nterm == 0)
        continue;
      int dup = 0;
      for (i32 j = 0; j < nseen; j++)
        dup |= seen[j] == family[k];
      if (dup)
        continue;
      seen[nseen++] = family[k];
      taken[k] = 1;
      pool[npool++] = sc[k].c;
    }
    // at most: each context is compared with the families seen in this pass
    tc_scan(t, (u64) nsc * ((u64) nseen + 1));
  }

  // ---- choose by trial: the context that helps the coder most, given those it has, until none helps
  CodeSpec base = *s;
  base.msize[0] = base.msize[1] = 1;
  memset(base.msel, 0, sizeof base.msel);
  CtxSpec chosen[PLAN_NCTX];
  i32 nch = 0;
  chosen[nch++] = (CtxSpec){0, {0, 0, 0}, {0, 0, 0}};
  double cur = trial_cost(P, &base, chosen, nch, NULL, NULL);
  double first_cost = cur;
  {
    double bound[POOL];
    u8 in[POOL] = {0};
    for (i32 k = 0; k < npool; k++)
      bound[k] = 1e300;
    while (nch < PLAN_NCTX) {
      // A gain measured with fewer contexts chosen is taken as a bound on what it is now.
      u8 fresh[POOL] = {0};
      i32 b;
      for (;;) {
        b = -1;
        for (i32 k = 0; k < npool; k++)
          if (!in[k] && (b < 0 || bound[k] > bound[b]))
            b = k;
        if (b < 0 || fresh[b])
          break;
        chosen[nch] = pool[b];
        bound[b] = cur - trial_cost(P, &base, chosen, nch + 1, NULL, NULL);
        fresh[b] = 1;
      }
      if (b < 0 || bound[b] < cur * (tc_env("TC_THR") ? atof(tc_env("TC_THR")) : 0.0001))
        break;
      chosen[nch++] = pool[b];
      in[b] = 1;
      cur -= bound[b];
    }
  }
  // the mixer weights go by the best mean and the best small column, where that helps
  CtxSpec sel[2];
  i32 selsize[2] = {1, 1};
  memset(sel, 0, sizeof sel);
  for (i32 k = 0; k < nsc; k++) {
    if (sc[k].c.nterm != 1 || sc[k].cost >= plain)
      continue;
    if (sc[k].c.kind[0] == T_MEAN && sel[0].nterm == 0) {
      sel[0] = sc[k].c;
      selsize[0] = 25;
    }
    if (sc[k].c.kind[0] == T_ATOM && sel[1].nterm == 0 && atom[sc[k].c.idx[0]].div == 1 && P->meta[atom[sc[k].c.idx[0]].ic].card <= 30) {
      sel[1] = sc[k].c;
      selsize[1] = P->meta[atom[sc[k].c.idx[0]].ic].card + 2;
    }
  }
  if (tc_env("TC_SEL0")) {
    for (i32 k = 0; k < nstat; k++)
      if (stat[k].natom == 1 && stat[k].rate == fast && !strcmp(P->meta[atom[stat[k].atom[0]].ic].name, tc_env("TC_SEL0"))) {
        sel[0] = (CtxSpec){1, {T_MEAN, 0, 0}, {k, 0, 0}};
        selsize[0] = 25;
      }
    cur = trial_cost(P, &base, chosen, nch, sel, selsize);
  } else {
    CtxSpec none[2];
    memset(none, 0, sizeof none);
    i32 best = 0;
    for (i32 v = 1; v < 4; v++) {
      if (((v & 1) && selsize[0] == 1) || ((v & 2) && selsize[1] == 1))
        continue;
      CtxSpec ts[2] = {v & 1 ? sel[0] : none[0], v & 2 ? sel[1] : none[1]};
      i32 tz[2] = {v & 1 ? selsize[0] : 1, v & 2 ? selsize[1] : 1};
      double c = trial_cost(P, &base, chosen, nch, ts, tz);
      if (c < cur) {
        cur = c;
        best = v;
      }
    }
    if (!(best & 1)) {
      sel[0] = none[0];
      selsize[0] = 1;
    }
    if (!(best & 2)) {
      sel[1] = none[1];
      selsize[1] = 1;
    }
  }
  if (P->verbose) {
    tc_log("    %s: %d bits, base %d; %d rows tried: %.0f -> %.0f bytes; contexts:", mx->name, s->nbits, s->rbase, P->trial_rows, first_cost / 8, cur / 8);
    for (i32 k = 0; k < nch; k++)
      print_ctx(P, atom, stat, &chosen[k]);
    tc_log("; weights by");
    print_ctx(P, atom, stat, &sel[0]);
    print_ctx(P, atom, stat, &sel[1]);
    tc_log("\n");
  }
  // Try the same contexts and selectors with a slower direct estimate.
  if (base.nbits < 32) {
    base.steady = 1;
    double cost = trial_cost(P, &base, chosen, nch, sel, selsize);
    base.steady = cost < cur;
    if (base.steady)
      cur = cost;
  }
  // The group mean was chosen without the contexts. Where those
  // account for short changes, a steadier mean may now cost less.
  // Leave room for differences of either sign and for centring their
  // code tree at the median: a steady estimate needs a width below 32.
  if (base.has_center && base.center_kind == 0 && nactive > base.center_rate && (i64) mx->max - mx->min < (1 << 29)) {
    CodeSpec slower = base;
    slower.center_rate = 512;
    // Find the new range on all rows, without the context statistics.
    slower.nstat = 0;
    pr.maxrows = nactive;
    set_range(P, &slower, &pr, mx);
    slower.nstat = base.nstat;
    if (trial_cost(P, &slower, chosen, nch, sel, selsize) < cur)
      base = slower;
  }
  finish_spec(P, &base, chosen, nch, sel, selsize, s);
  return keep_spec(t, s, mark);
}

// ---------------------------------------------------------------- a label chosen among those of its partition
static ChoiceSpec* plan_choice(Planner* P, i32 x, i32 active, i32 trav)
{
  Eng* g = P->g;
  TC* t = P->t;
  i32 n = P->n;
  Meta* mx = &P->meta[x];
  if (!mx->label || mx->card < 256 || mx->min < 0 || mx->max >= (1 << 20) || P->gid < 0 || P->t1 < 0)
    return NULL;
  if (trav < 0 || trav >= MAXTRAV || !g->trav[trav])
    return NULL;
  i32 V = mx->max + 1;
  const i32* y = g->S[x];
  // The rows as the choice is coded: a label belongs to the part of the
  // row that has it first, and "first" is in this order, not that of the rows.
  const i32* tr = g->trav[trav];
  size_t mark = tc_mark(t);
  u64* k = (u64*) tc_array(t, (size_t) n + 1, sizeof(u64));
  // the partition: the smallest label column that nearly every label keeps to
  i32 part = -1;
  for (i32 c = 0; c < g->nic; c++) {
    Meta* m = &P->meta[c];
    if (!P->avail[c] || !m->label || m->nna || m->min < 0 || m->max >= 1024 || m->card < 2 || c == x)
      continue;
    if (part >= 0 && m->card >= P->meta[part].card)
      continue;
    // rows whose label was first seen under another value
    i32* first = (i32*) tc_array(t, (size_t) V, sizeof(i32));
    tc_scan(t, (u64) V + (u64) n);
    for (i32 v = 0; v < V; v++)
      first[v] = -1;
    i32 stray = 0, rows = 0;
    for (i32 q = 0; q < n; q++) {
      i32 i = tr[q];
      if (y[i] == NA)
        continue;
      rows++;
      if (first[y[i]] < 0)
        first[y[i]] = g->S[c][i];
      stray += first[y[i]] != g->S[c][i];
    }
    tc_free(t, first);
    if (stray <= rows / 50)
      part = c;
  }
  if (part < 0) {
    tc_release(t, mark);
    return NULL;
  }
  // the columns the labels keep to most, beyond the partition
  i32 a1 = -1, a2 = -1;
  double g1 = 0, g2 = 0;
  i32 rows = 0;
  tc_scan(t, (u64) n);
  for (i32 i = 0; i < n; i++)
    rows += y[i] != NA;
  for (i32 c = 0; c < g->nic; c++) {
    Meta* m = &P->meta[c];
    if (!P->avail[c] || m->nna || m->min < 0 || m->max >= 1024 || m->card < 2 || c == x || c == part || m->ismask)
      continue;
    if (!m->label && c >= g->ncol)
      continue;
    // the keys are written six times; what counts them charges its own pass
    tc_scan(t, 6 * (u64) n);
    i32 q = 0;
    for (i32 i = 0; i < n; i++)
      if (y[i] != NA)
        k[q++] = H2((u64) g->S[part][i], (u64) g->S[c][i]);
    double hpc = h0_bits(t, k, q);
    q = 0;
    for (i32 i = 0; i < n; i++)
      if (y[i] != NA)
        k[q++] = (u64) g->S[part][i];
    double hp = h0_bits(t, k, q);
    q = 0;
    for (i32 i = 0; i < n; i++)
      if (y[i] != NA)
        k[q++] = H2((u64) y[i], (u64) g->S[c][i]);
    double hyc = h0_bits(t, k, q);
    q = 0;
    for (i32 i = 0; i < n; i++)
      if (y[i] != NA)
        k[q++] = (u64) y[i];
    double hy = h0_bits(t, k, q);
    q = 0;
    for (i32 i = 0; i < n; i++)
      if (y[i] != NA)
        k[q++] = H2((u64) y[i], (u64) g->S[c][i]);
    double cells = count_distinct(t, k, q);
    q = 0;
    for (i32 i = 0; i < n; i++)
      if (y[i] != NA)
        k[q++] = H2((u64) g->S[part][i], (u64) g->S[c][i]);
    cells -= count_distinct(t, k, q);
    // an entropy counted from few rows per cell comes out too small
    double gain = ((hpc - hp) - (hyc - hy) - (cells - mx->card) / 1.386) / (rows + 1);
    if (P->verbose)
      tc_log("    choice of %s: %s tells %.2f bits\n", mx->name, m->name, gain);
    if (gain > g1) {
      if (a1 >= 0 && P->meta[a1].max < 64) {
        a2 = a1;
        g2 = g1;
      }
      a1 = c;
      g1 = gain;
    } else if (gain > g2 && m->max < 64) {
      a2 = c;
      g2 = gain;
    }
  }
  if (a1 < 0) {
    tc_release(t, mark);
    return NULL;
  }
  i32 NP = P->meta[part].max + 1, N1 = P->meta[a1].max + 1;
  // too much work?
  double work = 0;
  {
    i32* nlab = (i32*) tc_array(t, (size_t) NP, sizeof(i32));
    i32* nrow = (i32*) tc_array(t, (size_t) NP, sizeof(i32));
    u8* seen = (u8*) tc_array(t, (size_t) V, 1);
    tc_scan(t, (u64) n + (u64) NP);
    for (i32 q = 0; q < n; q++) {
      i32 i = tr[q];
      if (y[i] != NA) {
        nrow[g->S[part][i]]++;
        if (!seen[y[i]]) {
          seen[y[i]] = 1;
          nlab[g->S[part][i]]++;
        }
      }
    }
    for (i32 p = 0; p < NP; p++)
      work += (double) nlab[p] * nrow[p];
    // what the model itself refuses, with the most classes there can be; and the choices of a table share their steps
    i64 classes = (i64) NP * 12 < 4096 ? (i64) NP * 12 : 4096;
    if (!choice_fits(V, N1, a2 >= 0 ? (i64) P->meta[a2].max + 1 : 1, NP, classes, 1) || P->choice_steps + work > CHOICE_MAX_STEPS) {
      tc_release(t, mark);
      return NULL;
    }
    P->choice_steps += work;
  }
  tc_release(t, mark);

  ChoiceSpec* s = (ChoiceSpec*) tc_alloc(t, sizeof(ChoiceSpec));
  s->dst = x;
  s->active = active;
  s->trav = trav;
  s->nlab = V;
  s->lbits = bits_for(V - 1);
  s->part = part;
  s->npart = NP;
  s->a1 = a1;
  s->n1 = N1;
  s->a2 = a2;
  s->n2 = a2 >= 0 ? P->meta[a2].max + 1 : 1;
  s->gid = P->gid;
  s->ngroup = P->ngroup;
  s->t1 = P->t1;
  s->t2 = P->t2;
  s->t3 = P->t2 >= 0 && P->t3 >= 0 && P->avail[P->t3] && tc_env("TC_T3") ? P->t3 : -1;
  s->t2min = P->t2 >= 0 ? P->meta[P->t2].min : 0;
  s->t2span = 1;
  if (P->t2 >= 0) {
    i64 span = (i64) P->meta[P->t2].max - P->meta[P->t2].min + 1;
    if (span > INT32_MAX / 2) {
      // too wide to scale: go by the first key alone
      s->t2 = -1;
      s->t3 = -1;
      s->t2min = 0;
    } else
      s->t2span = (i32) span;
  }
  if (s->t2 >= 0 && P->meta[P->t2].cyc > 0) {
    // a time of day keeps its own unit
    s->t2min = 0;
    s->t2span = P->meta[P->t2].cyc;
  }

  // ---- classes of labels that go to the same values of the main column
  s->cls = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  mark = tc_mark(t);
  i32* cnt = (i32*) tc_array(t, (size_t) V * N1, sizeof(i32));
  i32* tot = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* pc = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  tc_scan(t, (u64) V + (u64) n);
  for (i32 v = 0; v < V; v++)
    pc[v] = -1;
  for (i32 q = 0; q < n; q++) {
    i32 i = tr[q];
    if (y[i] != NA) {
      cnt[(size_t) y[i] * N1 + g->S[a1][i]]++;
      tot[y[i]]++;
      if (pc[y[i]] < 0)
        pc[y[i]] = g->S[part][i];
    }
  }
  i32 next = 1;
  i32* lab = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  i32* asg = (i32*) tc_array(t, (size_t) V, sizeof(i32));
  double* dmin = (double*) tc_array(t, (size_t) V, sizeof(double));
  enum { KMAX = 12 };
  double* cen = (double*) tc_array(t, (size_t) KMAX * N1, sizeof(double));
  for (i32 p = 0; p < NP; p++) {
    i32 nl = 0;
    for (i32 v = 0; v < V; v++)
      if (pc[v] == p)
        lab[nl++] = v;
    // every label looked at for this part, and three short passes over those it has
    tc_scan(t, (u64) V + 3 * (u64) nl);
    if (!nl)
      continue;
    i32 K = clip(nl / 10, 1, KMAX);
    i32 seeds[KMAX];
    seeds[0] = 0;
    for (i32 j = 1; j < nl; j++)
      if (tot[lab[j]] > tot[lab[seeds[0]]])
        seeds[0] = j;
    for (i32 j = 0; j < nl; j++)
      dmin[j] = 1e30;
    for (i32 q = 1; q < K; q++) {
      i32 sd = seeds[q - 1], far = 0;
      double best = -1;
      for (i32 j = 0; j < nl; j++) {
        double d = 0;
        tc_scan(t, (u64) N1);
        for (i32 v = 0; v < N1; v++)
          d += fabs((double) cnt[(size_t) lab[j] * N1 + v] / (tot[lab[j]] + 1e-9) - (double) cnt[(size_t) lab[sd] * N1 + v] / (tot[lab[sd]] + 1e-9));
        if (d < dmin[j])
          dmin[j] = d;
        double scv = dmin[j] * (tot[lab[j]] > 20 ? 1 : 0.2);
        if (scv > best) {
          best = scv;
          far = j;
        }
      }
      seeds[q] = far;
    }
    tc_scan(t, (u64) K * (u64) N1);
    for (i32 q = 0; q < K; q++)
      for (i32 v = 0; v < N1; v++)
        cen[(size_t) q * N1 + v] = (cnt[(size_t) lab[seeds[q]] * N1 + v] + 0.05) / (tot[lab[seeds[q]]] + 0.05 * N1);
    for (int it = 0; it < 12; it++) {
      for (i32 j = 0; j < nl; j++) {
        double bestll = -1e300;
        i32 bk = 0;
        // Each class is tried on the label's values, empty cells too,
        // and below its counts are added to the one class it goes to.
        tc_scan(t, ((u64) K + 1) * (u64) N1);
        for (i32 q = 0; q < K; q++) {
          double ll = 0;
          for (i32 v = 0; v < N1; v++)
            if (cnt[(size_t) lab[j] * N1 + v])
              ll += cnt[(size_t) lab[j] * N1 + v] * log(cen[(size_t) q * N1 + v]);
          if (ll > bestll) {
            bestll = ll;
            bk = q;
          }
        }
        asg[j] = bk;
      }
      for (i32 q = 0; q < K; q++) {
        double sum = 0;
        tc_scan(t, (u64) nl + 3 * (u64) N1);
        for (i32 v = 0; v < N1; v++)
          cen[(size_t) q * N1 + v] = 0.05;
        for (i32 j = 0; j < nl; j++)
          if (asg[j] == q)
            for (i32 v = 0; v < N1; v++)
              cen[(size_t) q * N1 + v] += cnt[(size_t) lab[j] * N1 + v];
        for (i32 v = 0; v < N1; v++)
          sum += cen[(size_t) q * N1 + v];
        for (i32 v = 0; v < N1; v++)
          cen[(size_t) q * N1 + v] /= sum;
      }
    }
    for (i32 j = 0; j < nl; j++)
      s->cls[lab[j]] = next + asg[j];
    next += K;
  }
  s->ncls = next;
  tc_release(t, mark);
  if (s->ncls > 4096) {
    // a choice that is not made leaves its steps to the others
    P->choice_steps -= work;
    tc_free(t, s->cls);
    tc_free(t, s);
    return NULL;
  }
  if (P->verbose)
    tc_log("    choice of %s: within %s, by %s and %s, %d classes\n", mx->name, P->meta[part].name, P->meta[a1].name, a2 >= 0 ? P->meta[a2].name : "-", s->ncls - 1);
  return s;
}

// ---------------------------------------------------------------- putting the plan together
static void emit_code(Planner* P, i32 x, const char* what)
{
  Eng* g = P->g;
  Meta* m = &P->meta[x];
  if (m->coded)
    return;
  if (m->mask >= 0)
    emit_code(P, m->mask, "missing");
  flush_pending(P);
  i32 active = m->active >= 0 ? m->active : m->mask;
  if (active >= 0 && !P->avail[active])
    tc_fail(P->t);
  const char* only = tc_env("TC_ONLY");
  ChoiceSpec* ch = only && !strstr(m->name, only) ? NULL : plan_choice(P, x, active, P->cur_trav);
  Op* o;
  if (only && !strstr(m->name, only)) {
    CodeSpec* s = (CodeSpec*) tc_alloc(P->t, sizeof(CodeSpec));
    s->dst = x;
    s->active = -1;
    s->skip = 1;
    o = op_add(P, OP_CODE);
    o->spec = s;
  } else if (ch) {
    o = op_add(P, OP_CLASS_RUNS);
    o->spec = ch;
  } else {
    CodeSpec* s = plan_code(P, x, active, P->cur_trav, NULL);
    o = op_add(P, OP_CODE);
    o->spec = s;
  }
  (void) what;
#ifdef TC_STATS
  o->label = m->name;
#endif
  (void) g;
  m->coded = 1;
  P->avail[x] = 1;
  flush_pending(P);
}
// Can the column be coded yet? One coded only where a sum is missing waits for the sum.
static int can_code(Planner* P, i32 c)
{
  i32 active = P->meta[c].active;
  if (active < 0 || P->avail[active])
    return 1;
  for (i32 q = 0; q < P->npend; q++)
    if (P->pend[q].kind == OP_NEED && P->pend[q].a[0] == active)
      return P->avail[P->pend[q].a[2]];
  return 0;
}
// a column that is nearly a whole-number combination of columns coded before it
static i32 plan_noisy_lin(Planner* P, i32 x)
{
  Eng* g = P->g;
  i32 n = P->n;
  Meta* mx = &P->meta[x];
  if (mx->label || mx->cyc || mx->card <= 64 || mx->ismask)
    return x;
  enum { MAXR = 8 };
  i32 reg[MAXR], nreg = 0;
  for (i32 c = 0; c < g->nic && nreg < MAXR; c++) {
    Meta* m = &P->meta[c];
    if (!m->coded || m->label || m->ismask || m->card <= 16 || c == P->gid)
      continue;
    reg[nreg++] = c;
  }
  if (nreg == 0)
    return x;
  // least squares over the rows where everything is there
  double A[MAXR + 1][MAXR + 2];
  memset(A, 0, sizeof A);
  double mean[MAXR + 1] = {0}, cnt = 0;
  u8* use = (u8*) tc_array(P->t, (size_t) n + 1, 1);
  tc_scan(P->t, (u64) n * (2 * (u64) nreg + 1));
  for (i32 i = 0; i < n; i++) {
    use[i] = g->S[x][i] != NA;
    for (i32 j = 0; j < nreg; j++)
      use[i] &= g->S[reg[j]][i] != NA;
    if (!use[i])
      continue;
    cnt++;
    for (i32 j = 0; j < nreg; j++)
      mean[j] += g->S[reg[j]][i];
    mean[nreg] += g->S[x][i];
  }
  if (cnt < 100) {
    tc_free(P->t, use);
    return x;
  }
  for (i32 j = 0; j <= nreg; j++)
    mean[j] /= cnt;
  // differences from the mean of the row's group, so that what is constant in a group drops out
  i32 ng = P->gid >= 0 ? P->ngroup : 1;
  double* gm = (double*) tc_array(P->t, (size_t) ng * (MAXR + 1), sizeof(double));
  double* gc = (double*) tc_array(P->t, (size_t) ng, sizeof(double));
  // a row's values added to its group, then their products with each other
  tc_scan(P->t, (u64) n * ((u64) nreg + 1) * ((u64) nreg + 2));
  for (i32 i = 0; i < n; i++) {
    if (!use[i])
      continue;
    i32 gi = P->gid >= 0 ? g->S[P->gid][i] : 0;
    gc[gi]++;
    for (i32 j = 0; j < nreg; j++)
      gm[(size_t) gi * (MAXR + 1) + j] += g->S[reg[j]][i];
    gm[(size_t) gi * (MAXR + 1) + nreg] += g->S[x][i];
  }
  for (i32 i = 0; i < n; i++) {
    if (!use[i])
      continue;
    i32 gi = P->gid >= 0 ? g->S[P->gid][i] : 0;
    double v[MAXR + 1];
    for (i32 j = 0; j < nreg; j++)
      v[j] = g->S[reg[j]][i] - gm[(size_t) gi * (MAXR + 1) + j] / gc[gi];
    v[nreg] = g->S[x][i] - gm[(size_t) gi * (MAXR + 1) + nreg] / gc[gi];
    for (i32 j = 0; j < nreg; j++)
      for (i32 q = 0; q <= nreg; q++)
        A[j][q] += v[j] * v[q];
  }
  tc_free(P->t, gm);
  tc_free(P->t, gc);
  // Fit, drop the weakest term while one is too weak to matter or there are more than four, fit again.
  double coef[MAXR] = {0};
  int in[MAXR];
  for (i32 j = 0; j < nreg; j++)
    in[j] = 1;
  for (;;) {
    double B[MAXR + 1][MAXR + 2];
    memcpy(B, A, sizeof B);
    for (i32 j = 0; j < nreg; j++) {
      coef[j] = 0;
      if (!in[j] || !(fabs(B[j][j]) > 1e-9 * (1 + cnt))) {
        in[j] = 0;
        continue;
      }
      double d = B[j][j];
      for (i32 q = 0; q <= nreg; q++)
        B[j][q] /= d;
      for (i32 r = 0; r < nreg; r++) {
        if (r == j)
          continue;
        double f = B[r][j];
        for (i32 q = 0; q <= nreg; q++)
          B[r][q] -= f * B[j][q];
      }
    }
    i32 weakest = -1, nin = 0;
    double wk = 0;
    for (i32 j = 0; j < nreg; j++) {
      if (!in[j])
        continue;
      coef[j] = B[j][nreg];
      nin++;
      // how far the term moves the prediction, as a standard deviation within groups
      double moves = fabs(coef[j]) * sqrt(A[j][j] / cnt);
      if (weakest < 0 || moves < wk) {
        weakest = j;
        wk = moves;
      }
    }
    if (weakest < 0 || (wk >= 0.5 && nin <= 4))
      break;
    in[weakest] = 0;
  }
  if (P->verbose) {
    tc_log("    least squares for %s:", mx->name);
    for (i32 j = 0; j < nreg; j++)
      if (in[j])
        tc_log(" %.3f %s", coef[j], P->meta[reg[j]].name);
    tc_log("\n");
  }
  // ---- candidates: the coefficients as fitted, in 256ths, and rounded to the whole numbers either side
  enum { LSH = 8, MAXCAND = 18 };
  i32 terms[4], nterm = 0;
  double tco[4];
  for (i32 j = 0; j < nreg && nterm < 4; j++)
    if (in[j] && fabs(coef[j]) < 1e5) {
      terms[nterm] = reg[j];
      tco[nterm++] = coef[j];
    }
  tc_free(P->t, use);
  if (nterm == 0)
    return x;
  i32 cand[MAXCAND][4], csh[MAXCAND], ncand = 0;
  {
    int whole = 1;
    for (i32 j = 0; j < nterm; j++) {
      cand[0][j] = (i32) floor(tco[j] * (1 << LSH) + 0.5);
      whole &= cand[0][j] % (1 << LSH) == 0;
    }
    if (!whole)
      csh[ncand++] = LSH;
    i32 opt[4][2], nopt[4], combos = 1;
    for (i32 j = 0; j < nterm; j++) {
      double r = floor(tco[j] + 0.5);
      if (fabs(tco[j] - r) < 0.15) {
        opt[j][0] = (i32) r;
        nopt[j] = 1;
      } else {
        opt[j][0] = (i32) floor(tco[j]);
        opt[j][1] = opt[j][0] + 1;
        nopt[j] = 2;
      }
      combos *= nopt[j];
    }
    for (i32 q = 0; q < combos && ncand < MAXCAND; q++) {
      i32 v = q, any = 0;
      for (i32 j = 0; j < nterm; j++) {
        cand[ncand][j] = opt[j][v % nopt[j]];
        v /= nopt[j];
        any |= cand[ncand][j] != 0;
      }
      if (any)
        csh[ncand++] = 0;
    }
  }
  if (ncand == 0)
    return x;

  // ---- each is tried with the coder, against the column as it is
  if (mx->mask >= 0)
    emit_code(P, mx->mask, "missing");
  i32 active = mx->active >= 0 ? mx->active : mx->mask;
  double c0 = 0;
  {
    size_t mark = tc_mark(P->t);
    plan_code(P, x, active, P->cur_trav, &c0);
    tc_release(P->t, mark);
  }
  i32 res = ic_new(P, mx->origin, 0, ST_FREE, "rest");
  P->meta[res].mask = mx->mask;
  P->meta[res].active = mx->active;
  i32 best = -1;
  double bestc = c0 * 0.995;
  for (i32 q = 0; q <= ncand; q++) {
    // the last round fills in the one chosen
    i32 k = q < ncand ? q : best;
    if (k < 0)
      break;
    tc_scan(P->t, (u64) n * ((u64) nterm + 1));
    int fits = 1;
    for (i32 i = 0; i < n; i++) {
      if (g->S[x][i] == NA) {
        g->S[res][i] = NA;
        continue;
      }
      i64 v = 0;
      for (i32 j = 0; j < nterm; j++)
        if (g->S[terms[j]][i] != NA)
          v += (i64) cand[k][j] * g->S[terms[j]][i];
      if (csh[k])
        v = (i64) floor(((double) v + (double) (1 << (csh[k] - 1))) / (double) (1 << csh[k]));
      i64 r = g->S[x][i] - v;
      fits &= r > INT32_MIN / 2 && r < INT32_MAX / 2;
      g->S[res][i] = fits ? (i32) r : 0;
    }
    if (!fits)
      continue;
    meta_scan(P, res);
    if (q == ncand)
      break;
    double c = 0;
    size_t mark = tc_mark(P->t);
    plan_code(P, res, active, P->cur_trav, &c);
    tc_release(P->t, mark);
    if (P->verbose) {
      tc_log("    %s =", mx->name);
      for (i32 j = 0; j < nterm; j++)
        tc_log(" %+d %s", cand[k][j], P->meta[terms[j]].name);
      tc_log(" (/%d) + rest: %.0f bytes for %.0f\n", 1 << csh[k], c / 8, c0 / 8);
    }
    // Rounding a product adds noise that the trial's few rows hide: whole numbers unless fractions are clearly better.
    if (csh[k])
      c *= 1.02;
    if (c < bestc) {
      bestc = c;
      best = k;
    }
  }
  if (best < 0) {
    P->meta[res].state = ST_DERIVED;
    P->meta[res].coded = 1;
    if (res == g->nic - 1)
      ic_drop(P, res);
    return x;
  }
  mx->state = ST_DERIVED;
  Op* o = &P->pend[P->npend++];
  memset(o, 0, sizeof *o);
  o->kind = OP_LIN;
  o->a[0] = x;
  o->a[1] = res;
  o->a[2] = nterm;
  for (i32 j = 0; j < nterm; j++) {
    o->a[3 + 2 * j] = cand[best][j];
    o->a[4 + 2 * j] = terms[j];
  }
  o->a[11] = csh[best];
  return res;
}
// bits for a number told from its mean under the best single key
static double keyed_cost(Planner* P, i32 x)
{
  Eng* g = P->g;
  i32 n = P->n;
  const i32* v = g->S[x];
  u64* k = (u64*) tc_array(P->t, (size_t) n + 1, sizeof(u64));
  i32 q = 0;
  tc_scan(P->t, (u64) n);
  for (i32 i = 0; i < n; i++)
    if (v[i] != NA)
      k[q++] = (u64) (u32) v[i];
  double best = h0_bits(P->t, k, q);
  for (i32 c = 0; c < g->nic && !P->meta[x].label; c++) {
    Meta* m = &P->meta[c];
    if (!P->avail[c] || m->card < 2 || m->card > 4096 || m->nna)
      continue;
    tc_scan(P->t, 2 * (u64) n);
    size_t mark = tc_mark(P->t);
    Map idxm;
    map_init(P->t, &idxm, 10);
    double* sum = (double*) tc_array(P->t, (size_t) m->card + 1, sizeof(double));
    i32* cnt = (i32*) tc_array(P->t, (size_t) m->card + 1, sizeof(i32));
    int f;
    i32 nk = 0;
    for (i32 i = 0; i < n; i++) {
      if (v[i] == NA)
        continue;
      i32* at = map_at(&idxm, (u64) (u32) g->S[c][i] + 1, &f);
      if (!f)
        *at = nk++;
      sum[*at] += v[i];
      cnt[*at]++;
    }
    q = 0;
    for (i32 i = 0; i < n; i++) {
      if (v[i] == NA)
        continue;
      i32 at = *map_find(&idxm, (u64) (u32) g->S[c][i] + 1);
      k[q++] = (u64) (i64) (v[i] - floor(sum[at] / cnt[at] + 0.5));
    }
    double cost = h0_bits(P->t, k, q) + nk * 16.0;
    if (cost < best)
      best = cost;
    tc_release(P->t, mark);
  }
  tc_free(P->t, k);
  return best;
}
static void emit_trav(Planner* P, i32 id, const i32* keys, i32 nk)
{
  Op* o = op_add(P, OP_TRAV);
  o->a[0] = id;
  o->a[1] = nk;
  for (i32 j = 0; j < nk; j++)
    o->a[2 + j] = keys[j];
  if (P->verbose) {
    tc_log("  rows gone through in order %d:", id);
    for (i32 j = 0; j < nk; j++)
      tc_log(" %s", P->meta[keys[j]].name);
    tc_log("\n");
  }
  // the planner's own copy, for its passes
  run_trav(P->g, o);
  if (nk > 0)
    tc_scan(P->t, (u64) P->n * (u64) (ilog2((u32) P->n) + 1));
  P->cur_trav = id;
}
static PermSpec* plan_perm(Planner* P, const OrderKey* ok)
{
  Eng* g = P->g;
  i32 n = P->n;
  PermSpec* s = (PermSpec*) tc_alloc(P->t, sizeof(PermSpec));
  s->nkey = ok->nkey;
  for (int j = 0; j < ok->nkey; j++) {
    s->key[j].ic = ok->key[j];
    s->key[j].grouped = j == 0 && ok->grouped0;
    s->key[j].na_last = ok->na_last[j];
  }
  s->ngv = ok->ngv;
  s->gv = ok->gv;
  s->a1 = s->a2 = s->u = -1;
  s->gid = P->gid;
  // rows next to each other in the table and equal in the key: which columns tell their order?
  i32* at = (i32*) tc_array(P->t, (size_t) n + 1, sizeof(i32)); // the working row of each table row
  tc_scan(P->t, (u64) n * ((u64) ok->nkey + 1));
  for (i32 i = 0; i < n; i++)
    at[g->origpos[i]] = i;
  u64* k = (u64*) tc_array(P->t, (size_t) n + 1, sizeof(u64));
  u8* tie = (u8*) tc_array(P->t, (size_t) n + 1, 1);
  i32 npair = 0;
  for (i32 p = 1; p < n; p++) {
    tie[p] = 1;
    for (int j = 0; j < ok->nkey; j++)
      tie[p] &= g->S[ok->key[j]][at[p]] == g->S[ok->key[j]][at[p - 1]];
    npair += tie[p];
  }
  double b1 = 1e300, b2 = 1e300, bu = 0;
  for (i32 c = 0; c < g->nic && npair > 0; c++) {
    Meta* m = &P->meta[c];
    if (m->card < 2 || m->nna || m->ismask || c == P->gid)
      continue;
    const i32* x = g->S[c];
    if (m->card <= 256) {
      // the order of two different values, given the pair
      tc_scan(P->t, 2 * (u64) n);
      i32 q = 0, q2 = 0;
      for (i32 p = 1; p < n; p++) {
        if (!tie[p])
          continue;
        i32 a = x[at[p - 1]], b = x[at[p]];
        if (a == b)
          continue;
        k[q++] = H3((u64) (u32) (a < b ? a : b), (u64) (u32) (a < b ? b : a), (u64) (a < b));
      }
      double hj = h0_bits(P->t, k, q);
      for (i32 p = 1; p < n; p++) {
        if (!tie[p])
          continue;
        i32 a = x[at[p - 1]], b = x[at[p]];
        if (a == b)
          continue;
        k[q2++] = H2((u64) (u32) (a < b ? a : b), (u64) (u32) (a < b ? b : a));
      }
      double cost = hj - h0_bits(P->t, k, q2) + (npair - q);
      if (cost < b1) {
        b2 = b1;
        s->a2 = s->a1;
        b1 = cost;
        s->a1 = c;
      } else if (cost < b2) {
        b2 = cost;
        s->a2 = c;
      }
    } else if (!m->label) {
      tc_scan(P->t, (u64) n);
      double up = 0, down = 0;
      for (i32 p = 1; p < n; p++)
        if (tie[p]) {
          up += x[at[p - 1]] < x[at[p]];
          down += x[at[p - 1]] > x[at[p]];
        }
      double lean = fabs(up - down) / (npair + 1);
      if (lean > bu) {
        bu = lean;
        s->u = c;
      }
    }
  }
  if (P->verbose)
    tc_log("  ties: %d pairs; told by %s, %s, %s\n", npair, s->a1 >= 0 ? P->meta[s->a1].name : "-", s->a2 >= 0 ? P->meta[s->a2].name : "-", s->u >= 0 ? P->meta[s->u].name : "-");
  tc_free(P->t, at);
  tc_free(P->t, k);
  tc_free(P->t, tie);
  return s;
}

// The columns not coded yet: the labels (pass 0), or the numbers from the cheapest (pass 1).
static void code_free_columns(Planner* P, int pass)
{
  Eng* g = P->g;
  for (;;) {
    i32 bx = -1;
    double bc = 0;
    for (i32 c = 0; c < g->nic; c++) {
      Meta* m = &P->meta[c];
      if (m->state != ST_FREE || m->coded || m->ismask || (pass == 0 && !m->label) || !can_code(P, c))
        continue;
      double cost = pass == 0 ? m->origin : keyed_cost(P, c);
      if (bx < 0 || cost < bc) {
        bx = c;
        bc = cost;
      }
    }
    if (bx < 0)
      break;
    if (pass == 1)
      bx = plan_noisy_lin(P, bx);
    emit_code(P, bx, "column");
  }
}
static void plan_table(Planner* P)
{
  Eng* g = P->g;
  TC* t = P->t;
  i32 n = P->n;
  for (i32 j = 0; j < g->ncol; j++)
    meta_scan(P, j);
  tc_cost_tab[0] = 16 * 256;
  for (int i = 1; i <= 4096; i++)
    tc_cost_tab[i] = (u16) floor(-log2(i / 4096.0) * 256 + 0.5);
  P->trial_rows = tc_env("TC_TRIAL_ROWS") ? atoi(tc_env("TC_TRIAL_ROWS")) : 80000;
  plan_const(P);
  plan_divmod(P);
  plan_clocks(P);
  plan_date(P);
  plan_clocksum(P);
  plan_clockdiff(P);
  plan_exact_lin(P);
  plan_masks(P);

  // ---- the order of the rows, and the groups
  OrderKey ok;
  plan_order_key(P, &ok);
  Grouping gr;
  memset(&gr, 0, sizeof gr);
  if (ok.nkey > 0) {
    // Rows equal in the key are put back by insertion: that has to stay within what a reader does.
    double steps = 0, run = 1;
    tc_scan(t, (u64) n * (u64) ok.nkey);
    for (i32 i = 1; i <= n; i++) {
      int tie = i < n;
      for (int j = 0; j < ok.nkey && tie; j++)
        tie = g->S[ok.key[j]][i] == g->S[ok.key[j]][i - 1];
      if (tie) {
        run++;
        continue;
      }
      steps += run * run / 2 + run;
      run = 1;
    }
    if (steps > (double) PERM_MAX_STEPS(n))
      ok.nkey = 0;
  }
  if (ok.nkey > 0)
    plan_grouping(P, &gr);
  if (gr.ne > 0 && !tc_env("TC_GROUP"))
    refine_grouping(P, &gr);
  if (P->verbose) {
    tc_log("  order key:");
    for (int j = 0; j < ok.nkey; j++)
      tc_log(" %s%s", P->meta[ok.key[j]].name, j == 0 && ok.grouped0 ? " (grouped)" : "");
    tc_log("; ties %.0f bytes if patternless\n  groups:", ok.tie_bits / 8);
    for (int j = 0; j < gr.ne; j++)
      tc_log(" %s", P->meta[gr.e[j]].name);
    tc_log("\n");
  }
  g->origpos = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
  for (i32 i = 0; i < n; i++)
    g->origpos[i] = i;
  int resort = gr.ne > 0;
  if (resort) {
    i32* order = sorted_by(P, gr.e, gr.ne, P->dn);
    i32* tmp = (i32*) tc_array(t, (size_t) n + 1, sizeof(i32));
    for (i32 c = 0; c < g->nic; c++) {
      tc_scan(t, 2 * (u64) n);
      for (i32 i = 0; i < n; i++)
        tmp[i] = g->S[c][order[i]];
      memcpy(g->S[c], tmp, (size_t) n * sizeof(i32));
    }
    memcpy(g->origpos, order, (size_t) n * sizeof(i32));
    tc_free(t, tmp);
    tc_free(t, order);
  }
  // from here on the planner's passes read the true values as if decoded
  for (i32 c = 0; c < g->maxic; c++) {
    g->D[c] = g->S[c];
    g->def[c] = 1;
  }

  flush_pending(P);
  i32 none[1] = {0};
  emit_trav(P, 0, none, 0);
  P->gid = -1;
  P->t1 = P->t2 = P->t3 = -1;
  if (resort) {
    WSpec* w = build_wspec(P, &gr);
    g->D[w->gid] = g->S[w->gid];
    Op* o = op_add(P, OP_W);
    o->spec = w;
#ifdef TC_STATS
    o->label = "groups";
#endif
    for (int j = 0; j < w->ne; j++)
      P->avail[w->e[j].ic] = P->meta[w->e[j].ic].coded = 1;
    if (w->tic >= 0)
      P->avail[w->tic] = P->meta[w->tic].coded = 1;
    for (int a = 0; a < w->na; a++)
      P->avail[w->a[a].ic] = P->meta[w->a[a].ic].coded = 1;
    P->avail[w->gid] = 1;
    flush_pending(P);

    // ---- the order the rows are gone through: that of the table, as far as it is known
    i32 keys1[4], keys2[4], n1 = 0, n2 = 0;
    i32 later[4], nlater = 0;
    for (int j = 0; j < ok.nkey; j++) {
      i32 c = ok.key[j];
      if (c == P->date_m || c == P->date_d || c == P->date_y) {
        int have = 0;
        for (i32 q = 0; q < n1; q++)
          have |= keys1[q] == P->dn;
        if (!have) {
          keys1[n1++] = P->dn;
          keys2[n2++] = P->dn;
        }
        continue;
      }
      i32 rep = P->mins[c] >= 0 ? P->mins[c] : c;
      if (P->avail[rep]) {
        keys1[n1++] = rep;
        keys2[n2++] = rep;
      } else if (P->cs_b[c] >= 0) {
        // a sum: its own first term stands in until the second is there
        if (P->avail[P->cs_a[c]])
          keys1[n1++] = P->cs_a[c];
        keys2[n2++] = rep;
        later[nlater++] = c;
      }
    }
    if (n1 > 0) {
      emit_trav(P, 1, keys1, n1);
      P->t1 = keys1[0];
      P->t2 = n1 > 1 ? keys1[1] : -1;
    }
    // Labels first: what is added to a time may go by them (a delay by what was delayed before).
    if (!tc_env("TC_LABELS_LATER"))
      code_free_columns(P, 0);
    for (i32 q = 0; q < nlater; q++) {
      // An addend that is itself made of other columns comes with them,
      // and the sum then: coded here it would be coded without the mask
      // of its missing values, which only a free column is given.
      if (P->meta[P->cs_b[later[q]]].state != ST_FREE)
        continue;
      emit_code(P, P->cs_b[later[q]], "addend");
      // the second key of the order is a sum: its first term is the time of day, and this is what was added
      if (P->t3 < 0 && n1 > 1)
        P->t3 = P->cs_b[later[q]];
      // The rest is coded where the sum is missing, which takes the sum's
      // first term: one that the order does not have yet leaves the rest
      // to the columns that follow.
      if (P->cs_r[later[q]] >= 0 && can_code(P, P->cs_r[later[q]]))
        emit_code(P, P->cs_r[later[q]], "rest");
    }
    int all = 1;
    for (i32 q = 0; q < n2; q++)
      all &= P->avail[keys2[q]];
    if (nlater > 0 && all)
      emit_trav(P, 2, keys2, n2);
  }

  // ---- the other columns: labels, then numbers from the cheapest
  code_free_columns(P, 0);
  code_free_columns(P, 1);
  flush_pending(P);
  if (P->npend > 0)
    tc_fail(t);
  for (i32 j = 0; j < g->ncol; j++)
    if (!P->avail[j])
      tc_fail(t);
  if (resort) {
    Op* o = op_add(P, OP_PERM);
    o->spec = plan_perm(P, &ok);
#ifdef TC_STATS
    o->label = "row order";
#endif
  }
}
#endif
