// Table codec: integer-only context mixing primitives.
// Nothing here uses floating point unless TC_STATS is defined (accounting
// for the test harness), so a stream decodes the same on every platform.
#ifndef TC_BASE_H
#define TC_BASE_H
#include <limits.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;

#define NA INT32_MIN

// ---------------------------------------------------------------- memory
// Every allocation belongs to the codec call; a failure or a malformed
// stream jumps out to it, and it frees whatever is left.
typedef struct TcBlock {
  size_t at;
  size_t pinned; // outlives tc_release()
} TcBlock;
typedef struct {
  jmp_buf jb;
  TcBlock** blocks;
  size_t nblocks, cap;
  // the caller's: memory that holds nothing in particular, or NULL; and a poll that need not return
  void* (*allocate)(void* self, size_t bytes);
  void (*release)(void* self, void* memory);
  void (*poll)(void* self);
  void* self;
  u32 poll_count;
  u64 work, work_limit;
  u64 scanned; // rows that tc_scan() has yet to count
} TC;

static void tc_fail(TC* t)
{
  longjmp(t->jb, 1);
}
// Count what a call computes, in contexts and statistics looked up and
// labels ranked. A writer is given so much for a table, trials and all,
// and declines the table past that; a reader is given so much for each
// value, and refuses the bytes that ask for more.
static inline void tc_work(TC* t, u64 units)
{
  t->work += units;
  if (t->work > t->work_limit)
    tc_fail(t);
}
#ifdef TC_MAIN
#include <stdio.h>
#define tc_fail(t) (fprintf(stderr, "failed at %s:%d\n", __FILE__, __LINE__), (tc_fail)(t))
#endif
static void* tc_alloc(TC* t, size_t n)
{
  if (t->nblocks == t->cap) {
    size_t cap = t->cap ? t->cap * 2 : 64;
    TcBlock** b = (TcBlock**) t->allocate(t->self, cap * sizeof(TcBlock*));
    if (!b)
      tc_fail(t);
    if (t->nblocks)
      memcpy(b, t->blocks, t->nblocks * sizeof(TcBlock*));
    if (t->blocks)
      t->release(t->self, t->blocks);
    t->blocks = b;
    t->cap = cap;
  }
  if (n > SIZE_MAX - sizeof(TcBlock) - 16)
    tc_fail(t);
  TcBlock* b = (TcBlock*) t->allocate(t->self, sizeof(TcBlock) + 16 + n);
  if (!b)
    tc_fail(t);
  memset(b, 0, sizeof(TcBlock) + 16 + n);
  b->at = t->nblocks;
  t->blocks[t->nblocks++] = b;
  return (char*) b + sizeof(TcBlock) + 16 - (sizeof(TcBlock) % 16);
}
static TcBlock* tc_block_of(void* p)
{
  return (TcBlock*) ((char*) p - (sizeof(TcBlock) + 16 - (sizeof(TcBlock) % 16)));
}
static void tc_free(TC* t, void* p)
{
  if (!p)
    return;
  TcBlock* b = tc_block_of(p);
  t->blocks[b->at] = NULL;
  t->release(t->self, b);
}
static void* tc_array(TC* t, size_t count, size_t size)
{
  if (size && count > (SIZE_MAX / 2) / size)
    tc_fail(t);
  return tc_alloc(t, count * size);
}
static size_t tc_mark(TC* t)
{
  return t->nblocks;
}
static void tc_pin(void* p)
{
  tc_block_of(p)->pinned = 1;
}
static void tc_release(TC* t, size_t mark)
{
  size_t keep = mark;
  for (size_t i = mark; i < t->nblocks; i++) {
    TcBlock* b = t->blocks[i];
    if (b && b->pinned) {
      b->at = keep;
      t->blocks[keep++] = b;
    } else if (b)
      t->release(t->self, b);
  }
  t->nblocks = keep;
}
static void tc_done(TC* t)
{
  for (size_t i = 0; i < t->nblocks; i++)
    if (t->blocks[i])
      t->release(t->self, t->blocks[i]);
  t->nblocks = 0;
  if (t->blocks)
    t->release(t->self, t->blocks);
  t->blocks = NULL;
  t->cap = 0;
}
static inline void tc_poll(TC* t)
{
  if (t->poll && (++t->poll_count & 0x3FF) == 0)
    t->poll(t->self);
}
// As tc_poll(), for a row that does the work of so many.
static inline void tc_poll_rows(TC* t, u32 rows)
{
  u32 before = t->poll_count;
  t->poll_count += rows;
  if (t->poll && (before >> 10) != (t->poll_count >> 10))
    t->poll(t->self);
}
// Count the rows that a planner passes over without a model, sixteen to
// a unit of tc_work(), and let the caller stop it between its passes: a
// table of many columns has it compare each with every other.
static void tc_scan(TC* t, u64 rows)
{
  t->scanned += rows;
  if (t->scanned < 65536)
    return;

  tc_work(t, t->scanned / 16);
  t->scanned = 0;
  if (t->poll)
    t->poll(t->self);
}
// What the harness may switch and print; neither is there in a build for use.
#ifdef TC_MAIN
#define tc_env(name) getenv(name)
#define tc_log(...) printf(__VA_ARGS__)
#else
// a function and not NULL itself, which compilers warn about testing and passing on
static inline const char* tc_env(const char* name)
{
  (void) name;
  return NULL;
}
static inline void tc_log(const char* format, ...)
{
  (void) format;
}
#endif

// The mixers shift negative numbers right and take that to round down, as every compiler rws is built with does.
typedef char tc_shift_is_arithmetic[(-1 >> 1) == -1 ? 1 : -1];

// ---------------------------------------------------------------- logistic
#define ST_LIM 2815 // stretch domain: logit * 256, clamped
static u16 squash_tab[2 * ST_LIM + 1];
static i16 stretch_tab[65536];
#define EXP_N 4096
static u32 exp_tab[EXP_N]; // 2^30 * e^(-k/256)
static int tables_ready;

static inline int squash(int x)
{
  if (x > ST_LIM)
    x = ST_LIM;
  if (x < -ST_LIM)
    x = -ST_LIM;
  return squash_tab[x + ST_LIM];
}
static inline int stretch(int p)
{
  return stretch_tab[p];
}

static u8 cnt_q[256]; // count -> level
#define CNT_LEVELS 20
#define CNT_CLASSES (CNT_LEVELS * CNT_LEVELS)
static int dt_tab[1024];

static void tc_init_tables(void)
{
  if (tables_ready)
    return;
  // e^(-1/256) in Q32
  const u64 d = 4278222805ull;
  u64 e = (u64) 1 << 31;
  squash_tab[ST_LIM] = 32768;
  for (int k = 1; k <= ST_LIM; k++) {
    e = (e * d) >> 32;
    u64 p = ((e << 16) + (((u64) 1 << 31) + e) / 2) / (((u64) 1 << 31) + e);
    if (p < 1)
      p = 1;
    squash_tab[ST_LIM - k] = (u16) p;
    squash_tab[ST_LIM + k] = (u16) (65536 - p);
  }
  int pi = 0;
  for (int x = -ST_LIM; x <= ST_LIM; x++) {
    int v = squash_tab[x + ST_LIM];
    for (; pi <= v; pi++)
      stretch_tab[pi] = (i16) x;
  }
  for (; pi < 65536; pi++)
    stretch_tab[pi] = ST_LIM;

  e = (u64) 1 << 30;
  for (int k = 0; k < EXP_N; k++) {
    exp_tab[k] = (u32) (e < 1 ? 1 : e);
    e = (e * d) >> 32;
  }

  static const int edge[CNT_LEVELS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 20, 24, 32, 48, 64, 96, 128, 192};
  int l = 0;
  for (int n = 0; n < 256; n++) {
    while (l + 1 < CNT_LEVELS && edge[l + 1] <= n)
      l++;
    cnt_q[n] = (u8) l;
  }
  for (int i = 0; i < 1024; i++)
    dt_tab[i] = 65536 / (i + i + 3);
  tables_ready = 1;
}

// ---------------------------------------------------------------- hashing
static inline u64 hmix(u64 h, u64 v)
{
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  h *= 0xff51afd7ed558ccdull;
  h ^= h >> 32;
  return h;
}
static inline u64 H2(u64 a, u64 b)
{
  return hmix(hmix(0x1234567, a), b);
}
static inline u64 H3(u64 a, u64 b, u64 c)
{
  return hmix(H2(a, b), c);
}
static inline u64 H4(u64 a, u64 b, u64 c, u64 d)
{
  return hmix(H3(a, b, c), d);
}
static inline u64 H5(u64 a, u64 b, u64 c, u64 d, u64 e)
{
  return hmix(H4(a, b, c, d), e);
}

// ---------------------------------------------------------------- range coder
typedef struct {
  TC* tc;
  int enc; // 1 encode, 0 decode, 2 dry run (values come from the source, nothing is coded)
  u64 low;
  u32 range;
  u8 cache;
  u64 cache_size;
  u32 code;
  u8* buf;
  size_t len, cap, pos;
#ifdef TC_STATS
  double* acct; // bits, for the harness
#endif
  u64 cost; // enc 3: a trial, that only counts
} Coder;

static void rc_put(Coder* c, u8 b)
{
  if (c->len == c->cap) {
    size_t cap = c->cap ? c->cap * 2 : 1 << 16;
    u8* nb = (u8*) tc_alloc(c->tc, cap);
    tc_pin(nb);
    if (c->len)
      memcpy(nb, c->buf, c->len);
    tc_free(c->tc, c->buf);
    c->buf = nb;
    c->cap = cap;
  }
  c->buf[c->len++] = b;
}
static void rc_shift_low(Coder* c)
{
  if ((u32) c->low < 0xFF000000u || (c->low >> 32) != 0) {
    u8 temp = c->cache;
    do {
      rc_put(c, (u8) (temp + (u8) (c->low >> 32)));
      temp = 0xFF;
    } while (--c->cache_size != 0);
    c->cache = (u8) (c->low >> 24);
  }
  c->cache_size++;
  c->low = (c->low & 0x00FFFFFF) << 8;
}
static void rc_enc_init(Coder* c, TC* tc)
{
  memset(c, 0, sizeof *c);
  c->tc = tc;
  c->enc = 1;
  c->range = 0xFFFFFFFFu;
  c->cache_size = 1;
}
static void rc_enc_flush(Coder* c)
{
  for (int i = 0; i < 5; i++)
    rc_shift_low(c);
}
// A decoder reads each byte that an encoder wrote and no other: one to
// begin with, which is zero, and one for each that the encoder shifted out.
// decode_table() has it end where the bytes do, with nothing left of them
// in the code: an encoder shifts out all that there is.
static inline u8 rc_get(Coder* c)
{
  if (c->pos >= c->len)
    tc_fail(c->tc);
  return c->buf[c->pos++];
}
static void rc_dec_init(Coder* c, TC* tc, const u8* buf, size_t len)
{
  memset(c, 0, sizeof *c);
  c->tc = tc;
  c->buf = (u8*) buf;
  c->len = len;
  c->range = 0xFFFFFFFFu;
  if (rc_get(c) != 0)
    tc_fail(tc);
  for (int i = 0; i < 4; i++)
    c->code = (c->code << 8) | rc_get(c);
}

#ifdef TC_STATS
static double tc_log2_tab[4097];
#endif

// what a bit of probability i / 4096 costs, in 1 / 256 bits: filled in by a planner, for its trials
static u16 tc_cost_tab[4097];

// p: probability that bit is 1, in [1, 65535]
static inline int rc_bit(Coder* c, int p, int bit)
{
  if (c->enc == 2)
    return bit;
  if (c->enc == 3) {
    c->cost += tc_cost_tab[(bit ? p : 65536 - p) >> 4];
    return bit;
  }
  u32 bound = (c->range >> 16) * (u32) p;
  if (c->enc) {
    if (bit)
      c->range = bound;
    else {
      c->low += bound;
      c->range -= bound;
    }
    while (c->range < (1u << 24)) {
      c->range <<= 8;
      rc_shift_low(c);
    }
#ifdef TC_STATS
    if (c->acct)
      *c->acct += tc_log2_tab[(bit ? p : 65536 - p) >> 4];
#endif
    return bit;
  }
  if (c->code < bound) {
    c->range = bound;
    bit = 1;
  } else {
    c->code -= bound;
    c->range -= bound;
    bit = 0;
  }
  while (c->range < (1u << 24)) {
    c->range <<= 8;
    c->code = (c->code << 8) | rc_get(c);
  }
  return bit;
}

// plain bits, for the plan
static u32 rc_raw(Coder* c, int nbits, u32 v)
{
  u32 r = 0;
  for (int b = nbits - 1; b >= 0; b--)
    r = (r << 1) | (u32) rc_bit(c, 32768, (int) ((v >> b) & 1));
  return r;
}

// ---------------------------------------------------------------- counters
typedef struct {
  u16 p; // direct probability of a 1
  u8 n0, n1;
} Slot;

static inline int slot_class(const Slot* s)
{
  return cnt_q[s->n0] * CNT_LEVELS + cnt_q[s->n1];
}
static inline void slot_update(Slot* s, int y, u8* visits)
{
  // The two counts forget old bits. Where the chance of a one is
  // steadier, keep a separate count for the step of the direct estimate.
  int n = s->n0 + s->n1;
  if (visits) {
    n = *visits;
    if (n < 255)
      ++*visits;
  } else if (n > 255) {
    n = 255;
  }
  int target = y ? 65535 : 0;
  s->p = (u16) (s->p + ((target - s->p) * 2) / (2 * n + 3));
  if (y) {
    if (s->n1 < 255)
      s->n1++;
    if (s->n0 > 2)
      s->n0 = (u8) ((s->n0 + 3) >> 1);
  } else {
    if (s->n0 < 255)
      s->n0++;
    if (s->n1 > 2)
      s->n1 = (u8) ((s->n1 + 3) >> 1);
  }
}

// adaptive map: 22 bit probability, 10 bit count
static inline int sm_p(u32 t)
{
  return (int) (t >> 16);
}
static inline void sm_update(u32* t, int y, int limit)
{
  u32 n = *t & 1023, p = *t >> 10;
  if ((int) n < limit)
    ++*t;
  i64 delta = (((i64) (y << 22) - (i64) p) * dt_tab[n]) >> 15;
  *t = (u32) ((i64) *t + delta * 1024);
}

// ---------------------------------------------------------------- bit model
#define WSH 22 // mixer weights are Q22
#define BM_MAXC 28
#define BM_MAXM 3
#define BM_MAXIN (2 * BM_MAXC + 4)

typedef struct {
  int nctx, nbits_max;
  int bits;
  Slot* tab[BM_MAXC];
  u8* visits;
  u32* sm[BM_MAXC];
  int nin;
  int next; // inputs given by the caller, as stretched probabilities
  int ext[2];
  int nmix;
  int msize[BM_MAXM];
  i32* w[BM_MAXM];
  i32* wf;
  int lr, lrf;
  // scratch
  Slot* cur[BM_MAXC];
  u32* cursm[BM_MAXC];
  int x[BM_MAXIN];
  i32* cw[BM_MAXM];
  int sk[BM_MAXM + 1];
  int pk[BM_MAXM];
} BM;

// msize[0] must be 1; weights of mixer j are chosen by a selector below msize[j]
static void bm_init(TC* t, BM* m, int nctx, int table_bits, int nbits_max, int nmix, const int* msize, int next)
{
  memset(m, 0, sizeof *m);
  if (nctx < 1 || nctx > BM_MAXC || nmix < 1 || nmix > BM_MAXM || next < 0 || next > 2 || nbits_max < 1 || nbits_max > 32 || table_bits < 1 || table_bits > 24)
    tc_fail(t);
  m->next = next;
  m->nctx = nctx;
  m->nbits_max = nbits_max;
  m->bits = table_bits;
  m->lr = 24;
  m->lrf = 8;
  for (int k = 0; k < nctx; k++) {
    size_t slots = (size_t) 1 << table_bits;
    m->tab[k] = (Slot*) tc_array(t, slots, sizeof(Slot));
    for (size_t i = 0; i < slots; i++)
      m->tab[k][i].p = 32768;
    size_t n = (size_t) CNT_CLASSES * nbits_max;
    m->sm[k] = (u32*) tc_array(t, n, sizeof(u32));
    for (size_t i = 0; i < n; i++)
      m->sm[k][i] = (u32) 1 << 31;
  }
  m->nin = 2 * nctx + 1 + next;
  m->nmix = nmix;
  for (int j = 0; j < nmix; j++) {
    if (msize[j] < 1 || msize[j] > 4096)
      tc_fail(t);
    m->msize[j] = msize[j];
    size_t n = (size_t) msize[j] * nbits_max * m->nin;
    m->w[j] = (i32*) tc_array(t, n, sizeof(i32));
    for (size_t i = 0; i < n; i++)
      m->w[j][i] = (i % m->nin == (size_t) m->nin - 1) ? 0 : (i32) ((3 << WSH) / (2 * m->nin + 1));
  }
  size_t n = (size_t) nbits_max * (nmix + 1);
  m->wf = (i32*) tc_array(t, n, sizeof(i32));
  for (size_t i = 0; i < n; i++)
    m->wf[i] = (i % (nmix + 1) == (size_t) nmix) ? 0 : (1 << WSH) / nmix;
}

// A weight moved by a step. A stream made to push a weight past 32 bits
// wraps it, the same way everywhere, where a signed sum would be undefined.
static inline i32 weight_add(i32 w, i64 step)
{
  return (i32) ((u32) w + (u32) step);
}

static inline int clampst(i64 v)
{
  if (v > ST_LIM)
    return ST_LIM;
  if (v < -ST_LIM)
    return -ST_LIM;
  return (int) v;
}

// h: one hash per context (already including the tree node); msel[j] below
// msize[j]; depth: bit index within the symbol
static int bm_code(BM* m, Coder* c, const u64* h, const int* msel, int depth, int bit)
{
  if (c->enc == 2)
    return bit;
  tc_work(c->tc, (u64) m->nctx);
  int nin = m->nin;
  for (int k = 0; k < m->nctx; k++) {
    Slot* s = &m->tab[k][h[k] >> (64 - m->bits)];
    m->cur[k] = s;
    u32* t = &m->sm[k][(size_t) depth * CNT_CLASSES + slot_class(s)];
    m->cursm[k] = t;
    m->x[2 * k] = stretch(s->p);
    m->x[2 * k + 1] = stretch(sm_p(*t));
  }
  for (int j = 0; j < m->next; j++)
    m->x[2 * m->nctx + j] = m->ext[j];
  m->x[nin - 1] = 256;

  for (int j = 0; j < m->nmix; j++) {
    i32* w = m->w[j] + ((size_t) msel[j] * m->nbits_max + depth) * nin;
    m->cw[j] = w;
    i64 dot = 0;
    for (int i = 0; i < nin; i++)
      dot += (i64) w[i] * m->x[i];
    m->sk[j] = clampst(dot >> WSH);
    m->pk[j] = squash(m->sk[j]);
  }
  m->sk[m->nmix] = 256;
  i32* wf = m->wf + (size_t) depth * (m->nmix + 1);
  i64 dot = 0;
  for (int j = 0; j <= m->nmix; j++)
    dot += (i64) wf[j] * m->sk[j];
  int p = squash(clampst(dot >> WSH));
  int pf = p < 1 ? 1 : p > 65535 ? 65535 : p;

  bit = rc_bit(c, pf, bit);

  int err = (bit << 16) - p;
  for (int j = 0; j <= m->nmix; j++)
    wf[j] = weight_add(wf[j], ((i64) m->sk[j] * err * m->lrf + (1 << (21 + 16 - WSH))) >> (22 + 16 - WSH));
  for (int j = 0; j < m->nmix; j++) {
    int e = (bit << 16) - m->pk[j];
    i32* w = m->cw[j];
    for (int i = 0; i < nin; i++)
      w[i] = weight_add(w[i], ((i64) m->x[i] * e * m->lr + (1 << (21 + 16 - WSH))) >> (22 + 16 - WSH));
  }
  for (int k = 0; k < m->nctx; k++) {
    sm_update(m->cursm[k], bit, 1023);
    u8* visits = NULL;
    if (m->visits)
      visits = m->visits + ((size_t) k << m->bits) + (m->cur[k] - m->tab[k]);
    slot_update(m->cur[k], bit, visits);
  }
  return bit;
}

// code v in [0, 2^nbits) from the top bit down; ch: context hashes
static u32 bm_tree(BM* m, Coder* c, const u64* ch, const int* msel, int nbits, u32 v)
{
  if (c->enc == 2)
    return v;
  // the tables were made for symbols of up to nbits_max bits
  if (nbits < 0 || nbits > m->nbits_max)
    tc_fail(c->tc);
  u64 h[BM_MAXC];
  u64 node = 1;
  for (int b = nbits - 1; b >= 0; b--) {
    for (int k = 0; k < m->nctx; k++)
      h[k] = hmix(ch[k], node);
    int bit = c->enc ? (int) ((v >> b) & 1) : 0;
    bit = bm_code(m, c, h, msel, nbits - 1 - b, bit);
    node = node * 2 + (u64) bit;
  }
  return (u32) (node - ((u64) 1 << nbits));
}

// ---------------------------------------------------------------- hash map u64 -> i32
typedef struct {
  TC* tc;
  u64* key;
  i32* val;
  size_t cap, n;
} Map;
static void map_init(TC* t, Map* m, int cap_log2)
{
  m->tc = t;
  m->cap = (size_t) 1 << cap_log2;
  m->n = 0;
  m->key = (u64*) tc_array(t, m->cap, sizeof(u64));
  m->val = (i32*) tc_array(t, m->cap, sizeof(i32));
}
static void map_grow(Map* m);
static inline size_t map_slot(const Map* m, u64 key)
{
  size_t i = (size_t) ((key * 0x9E3779B97F4A7C15ull) >> 20) & (m->cap - 1);
  while (m->key[i] != 0 && m->key[i] != key)
    i = (i + 1) & (m->cap - 1);
  return i;
}
// the value of a key, or NULL
static inline i32* map_find(const Map* m, u64 key)
{
  if (key == 0)
    key = 0x9E3779B97F4A7C15ull;
  size_t i = map_slot(m, key);
  return m->key[i] == key ? &m->val[i] : NULL;
}
// the value of a key, added (as zero) when missing
static i32* map_at(Map* m, u64 key, int* found)
{
  if (key == 0)
    key = 0x9E3779B97F4A7C15ull;
  if (m->n * 2 >= m->cap)
    map_grow(m);
  size_t i = map_slot(m, key);
  if (m->key[i] == key) {
    *found = 1;
    return &m->val[i];
  }
  *found = 0;
  m->key[i] = key;
  m->val[i] = 0;
  m->n++;
  return &m->val[i];
}
static void map_grow(Map* m)
{
  Map old = *m;
  if (m->cap > SIZE_MAX / 32)
    tc_fail(m->tc);
  m->cap *= 2;
  m->n = 0;
  m->key = (u64*) tc_array(m->tc, m->cap, sizeof(u64));
  m->val = (i32*) tc_array(m->tc, m->cap, sizeof(i32));
  for (size_t i = 0; i < old.cap; i++)
    if (old.key[i]) {
      int f;
      *map_at(m, old.key[i], &f) = old.val[i];
    }
  tc_free(m->tc, old.key);
  tc_free(m->tc, old.val);
}

// ---------------------------------------------------------------- keyed running statistics
typedef struct {
  i32 m; // mean, Q8
  i32 n;
  i32 last;
} Ew;
#define STATS_BLOCK 4096
typedef struct {
  Map map;
  Ew** blocks; // entries stay where they are as the store grows
  size_t n, nblocks, capblocks;
  size_t limit;
  Ew spill;
} Stats;
static void stats_init(TC* t, Stats* s)
{
  map_init(t, &s->map, 12);
  s->n = s->nblocks = s->capblocks = 0;
  s->blocks = NULL;
  s->limit = (size_t) INT32_MAX;
  s->spill.m = 0;
  s->spill.n = 0;
  s->spill.last = NA;
}
// How many keys get an entry of their own. The keys that come after share
// one, so that what a store holds is bounded by the rows of the table
// whatever a plan keys it by.
static void stats_limit(Stats* s, size_t limit)
{
  if (limit < s->limit)
    s->limit = limit;
}
static Ew* stats_at(Stats* s, u64 key)
{
  if (s->n >= s->limit) {
    const i32* at = map_find(&s->map, key);
    return at ? &s->blocks[(size_t) *at / STATS_BLOCK][(size_t) *at % STATS_BLOCK] : &s->spill;
  }

  int found;
  i32* v = map_at(&s->map, key, &found);
  if (!found) {
    if (s->n == s->nblocks * STATS_BLOCK) {
      if (s->nblocks == s->capblocks) {
        size_t cap = s->capblocks ? s->capblocks * 2 : 16;
        Ew** nb = (Ew**) tc_array(s->map.tc, cap, sizeof(Ew*));
        if (s->nblocks)
          memcpy(nb, s->blocks, s->nblocks * sizeof(Ew*));
        tc_free(s->map.tc, s->blocks);
        s->blocks = nb;
        s->capblocks = cap;
      }
      s->blocks[s->nblocks++] = (Ew*) tc_array(s->map.tc, STATS_BLOCK, sizeof(Ew));
    }
    *v = (i32) s->n;
    Ew* e = &s->blocks[s->n / STATS_BLOCK][s->n % STATS_BLOCK];
    s->n++;
    e->m = 0;
    e->n = 0;
    e->last = NA;
    return e;
  }
  return &s->blocks[(size_t) *v / STATS_BLOCK][(size_t) *v % STATS_BLOCK];
}
// x must be within +-2^22, and lim above zero
static inline void ew_update(Ew* e, int x, int lim)
{
  if (e->n < lim)
    e->n++;
  i64 d = (i64) x * 256 - e->m;
  e->m = (i32) (e->m + d / e->n);
  e->last = x;
}
static inline int ew_mean(const Ew* e)
{
  return e->m >= 0 ? (e->m + 128) >> 8 : -((-e->m + 128) >> 8);
}

// ---------------------------------------------------------------- small helpers
// The place of the highest bit of x, and zero for zero. A label choice
// asks for it some twenty times for every label it scores.
static inline int ilog2(u32 x)
{
#if defined(__GNUC__)
  return x > 1 ? 31 - __builtin_clz(x) : 0;
#else
  int r = 0;
  while (x > 1) {
    x >>= 1;
    r++;
  }
  return r;
#endif
}
static inline int clip(int x, int lo, int hi)
{
  return x < lo ? lo : x > hi ? hi : x;
}
static inline i64 clip64(i64 x, i64 lo, i64 hi)
{
  return x < lo ? lo : x > hi ? hi : x;
}
// signed log bucket: 0 -> 0, +-1 -> +-1, +-2..3 -> +-2, ...
static inline int lbucket(int x)
{
  if (x == 0)
    return 0;
  u32 a = x < 0 ? (u32) (-(i64) x) : (u32) x;
  int b = ilog2(a) + 1;
  return x < 0 ? -b : b;
}
// finer signed bucket: exact to 'exact' (a power of two), then quarter-octaves
static inline int fbucket(int x, int exact)
{
  u32 a = x < 0 ? (u32) (-(i64) x) : (u32) x;
  int b;
  if (a <= (u32) exact)
    b = (int) a;
  else {
    int l = ilog2(a);
    int frac = (int) ((a >> (l > 2 ? l - 2 : 0)) & 3);
    b = exact + (l - ilog2((u32) exact)) * 4 + frac;
  }
  return x < 0 ? -b : b;
}
static inline i32 wrap(i64 x, i32 m)
{
  x %= m;
  if (x < 0)
    x += m;
  return (i32) x;
}
// log2 in Q4
static inline int lgq(u32 x)
{
  if (x == 0)
    return 0;
  int l = ilog2(x);
  int frac = l >= 4 ? (int) ((x >> (l - 4)) & 15) : (int) ((x << (4 - l)) & 15);
  return l * 16 + frac;
}
#endif
