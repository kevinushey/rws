// Context-mixing toolkit: binary arithmetic coder, hashed counters, gated
// logistic mixers, and numeric coding from whole predicted distributions.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
using namespace std;
typedef uint64_t u64;
typedef uint32_t u32;

inline u64 mixh(u64 a) {
  a ^= a >> 32;
  a *= 0xd6e8feb86659fd93ull;
  a ^= a >> 32;
  a *= 0xd6e8feb86659fd93ull;
  a ^= a >> 32;
  return a;
}
inline u64 H() {
  return 0x1234567;
}
template <class... T> inline u64 H(u64 a, T... r) {
  return mixh(a + 0x9e3779b97f4a7c15ull + 31 * H((u64) r...));
}

inline float stretch(float p) {
  return logf(p / (1 - p));
}
inline float squash(float x) {
  if (x > 20)
    x = 20;
  if (x < -20)
    x = -20;
  return 1 / (1 + expf(-x));
}

struct Coder {
  bool enc;
  vector<uint8_t> buf;
  size_t pos = 0;
  u32 x1 = 0, x2 = 0xffffffffu, x = 0;
  explicit Coder(bool e) : enc(e) {}
  void start(const vector<uint8_t>& b) {
    buf = b;
    for (int i = 0; i < 4; i++)
      x = x << 8 | next();
  }
  uint8_t next() {
    if (pos == buf.size())
      throw runtime_error("truncated arithmetic stream");
    return buf[pos++];
  }
  // The high bytes of both ends of the interval agree as soon as a
  // byte can be emitted (or consumed). Always leave room for either bit.
  int bit(int b, float p1) {
    int P = (int) (p1 * 65536.0f);
    if (P < 1)
      P = 1;
    if (P > 65535)
      P = 65535;
    u32 mid = x1 + (u32) (((u64) (x2 - x1) * P) >> 16);
    if (!enc)
      b = x <= mid;
    if (b)
      x2 = mid;
    else
      x1 = mid + 1;
    while (((x1 ^ x2) & 0xff000000u) == 0) {
      if (enc)
        buf.push_back(x2 >> 24);
      x1 <<= 8;
      x2 = x2 << 8 | 255;
      if (!enc)
        x = x << 8 | next();
    }
    return b;
  }
  void flush() {
    for (int i = 0; i < 4; i++) {
      buf.push_back(x1 >> 24);
      x1 <<= 8;
    }
  }
};

struct Cell {
  float p, q;
  uint16_t n, chk;
};
static const int NB = 8;
inline int nbucket(int n) {
  return n == 0     ? 0
         : n == 1   ? 1
         : n == 2   ? 2
         : n <= 4   ? 3
         : n <= 9   ? 4
         : n <= 24  ? 5
         : n <= 100 ? 6
                    : 7;
}

// One binary decision from hashed contexts and dense probabilities
struct Bits {
  int nsb;
  int nc, nd, ns, bits, stride;
  float lr, lrmin;
  int limit;
  float fast;
  vector<vector<Cell>> tab;
  vector<int> selsize;
  vector<vector<float>> w;
  vector<float> w2;
  vector<int> selsz2;
  vector<Cell*> cell;
  vector<float> in;
  vector<int> idx;
  vector<float> out;
  vector<int> sel;
  float pf, dotf;
  long t = 0;
  vector<float> apm;
  int ai;
  float af, pm;
  Bits() {}
  void init(int nc_, int nd_, vector<int> ss, int bits_ = 20, float lr_ = 0.02f, int limit_ = 400,
            float lrmin_ = 0.0015f) {
    t = 0;
    apm.clear();
    nsb = ss.size();
    nc = nc_;
    nd = nd_;
    // Two sets of weights with different learning rates.
    for (int i = 0; i < nsb; i++)
      ss.push_back(ss[i]);
    ns = ss.size();
    selsize = ss;
    bits = bits_;
    lr = lr_;
    lrmin = lrmin_;
    limit = limit_;
    fast = 0.08f;
    tab.assign(nc, vector<Cell>((size_t) 1 << bits, Cell{0.5f, 0.5f, 0, 0}));
    stride = nc * 2 * NB + nd * 1 + 1;
    static const float w0[NB] = {0, .15f, .2f, .25f, .3f, .35f, .4f, .4f};
    w.resize(ns);
    float scale = nc ? 1.6f / nc : 0;
    for (int s = 0; s < ns; s++) {
      w[s].assign((size_t) selsize[s] * stride, 0);
      for (int k = 0; k < selsize[s]; k++) {
        float* a = &w[s][(size_t) k * stride];
        for (int i = 0; i < nc; i++)
          for (int b = 0; b < NB; b++) {
            a[(i * 2) * NB + b] = w0[b] * scale * (nd ? 0.4f : 1.6f);
            a[(i * 2 + 1) * NB + b] = w0[b] * scale * 0.2f;
          }
        for (int i = 0; i < nd; i++)
          a[nc * 2 * NB + i] = 0.85f / nd;
      }
    }
    w2.assign(ns, 1.0f / ns);
    cell.resize(nc);
    in.resize(nc * 2 + nd + 1);
    idx.resize(nc * 2 + nd + 1);
    out.resize(ns);
    sel.resize(ns);
  }
  float predict(const u64* ctx, const float* dense, const int* s) {
    int m = 0;
    for (int i = 0; i < nc; i++) {
      u64 h = mixh(ctx[i] + i * 0x51ed27ull);
      Cell* c = &tab[i][h >> (64 - bits)];
      uint16_t chk = (h & 0xffff) | 1;
      if (c->chk != chk) {
        Cell* d = &tab[i][(h >> (64 - bits)) ^ 1];
        if (d->chk == chk || d->n < c->n)
          c = d;
        if (c->chk != chk)
          *c = Cell{0.5f, 0.5f, 0, chk};
      }
      cell[i] = c;
      int b = nbucket(c->n);
      in[m] = b ? stretch(c->p) : 0;
      idx[m] = (i * 2) * NB + b;
      m++;
      in[m] = b ? stretch(c->q) : 0;
      idx[m] = (i * 2 + 1) * NB + b;
      m++;
    }
    for (int i = 0; i < nd; i++) {
      float p = dense[i];
      if (!(p > 1e-5f))
        p = 1e-5f;
      if (p > 1 - 1e-5f)
        p = 1 - 1e-5f;
      in[m] = stretch(p);
      idx[m] = nc * 2 * NB + i;
      m++;
    }
    in[m] = 0.3f;
    idx[m] = stride - 1;
    m++;
    dotf = 0;
    for (int k = 0; k < ns; k++) {
      sel[k] = s[k % nsb];
      if (sel[k] < 0 || sel[k] >= selsize[k])
        throw runtime_error("invalid mixer context");
      const float* a = &w[k][(size_t) sel[k] * stride];
      float d = 0;
      for (int j = 0; j < m; j++)
        d += a[idx[j]] * in[j];
      if (d > 12)
        d = 12;
      if (d < -12)
        d = -12;
      out[k] = d;
      dotf += w2[k] * d;
    }
    pf = squash(dotf);
    {
      if (apm.empty()) {
        apm.resize(selsize[0] * 33);
        for (int a = 0; a < selsize[0]; a++)
          for (int j = 0; j < 33; j++)
            apm[a * 33 + j] = squash((j - 16) * .5f);
      }
      float u = max(-7.99f, min(7.99f, dotf)) * 2 + 16;
      int j = (int) u;
      ai = sel[0] * 33 + j;
      af = u - j;
      float q = apm[ai] * (1 - af) + apm[ai + 1] * af;
      pm = pf;
      constexpr float sw = .3f;
      pf = pf * (1 - sw) + q * sw;
    }
    if (pf < 1.6e-5f)
      pf = 1.6e-5f;
    if (pf > 1 - 1.6e-5f)
      pf = 1 - 1.6e-5f;
    return pf;
  }
  void update(int b) {
    int m = in.size();
    t++;
    float r = lr / sqrtf(1 + t / 3000.0f);
    if (r < lrmin)
      r = lrmin;
    for (int k = 0; k < ns; k++) {
      float e = (b - squash(out[k])) * (k >= nsb ? r * 6 : r);
      float* a = &w[k][(size_t) sel[k] * stride];
      for (int j = 0; j < m; j++)
        a[idx[j]] += e * in[j];
    }
    apm[ai] += (b - apm[ai]) * .01f * (1 - af);
    apm[ai + 1] += (b - apm[ai + 1]) * .01f * af;
    float e2 = (b - pm) * r * 0.1f;
    for (int k = 0; k < ns; k++)
      w2[k] += e2 * out[k];
    for (int i = 0; i < nc; i++) {
      Cell* c = cell[i];
      if (c->n < limit)
        c->n++;
      float g = 1.0f / (c->n + 0.6f);
      c->p += (b - c->p) * g;
      float gq = c->n < 8 ? 1.0f / (c->n + 0.6f) : fast;
      c->q += (b - c->q) * gq;
      const float lo = 1.0f / 8192;
      if (c->p < lo * .1f)
        c->p = lo * .1f;
      if (c->p > 1 - lo * .1f)
        c->p = 1 - lo * .1f;
      if (c->q < lo)
        c->q = lo;
      if (c->q > 1 - lo)
        c->q = 1 - lo;
    }
  }
  int code(Coder& c, int b, const u64* ctx, const float* dense, const int* s) {
    float p = predict(ctx, dense, s);
    b = c.bit(b, p);
    update(b);
    return b;
  }
};

// A number in [0, 2^K), top bit first, mixing counters per tree node with
// the same question put to whole distributions
struct Num {
  int K, nd, nc;
  Bits b;
  vector<vector<float>> cdf;
  vector<u64> cx;
  vector<float> dn;
  void init(int K_, int nc_, int nd_, vector<int> extra, int bits = 20, float lr = 0.015f,
            int limit = 400) {
    K = K_;
    nd = nd_;
    nc = nc_;
    vector<int> ss;
    ss.push_back(1 << min(K, 9));
    for (int e : extra)
      ss.push_back(e * K);
    b.init(nc, nd, ss, bits, lr, limit);
    cdf.assign(nd, vector<float>((1 << K) + 1));
    cx.resize(nc);
    dn.resize(nd);
  }
  int code(Coder& c, int x, const u64* ctx, const int* extra) {
    int lo = 0, node = 1, s[8];
    for (int l = K - 1; l >= 0; l--) {
      int mid = lo + (1 << l), hi = lo + (2 << l);
      for (int i = 0; i < nc; i++)
        cx[i] = H(ctx[i], node);
      for (int i = 0; i < nd; i++) {
        const float* f = cdf[i].data();
        float tot = f[hi] - f[lo], up = f[hi] - f[mid];
        dn[i] = (up + 1e-7f) / (tot + 2e-7f);
      }
      s[0] = node < 512 ? node : 0;
      for (int i = 1; i < b.nsb; i++)
        s[i] = extra[i - 1] * K + l;
      int bit = b.code(c, x >= mid, cx.data(), dn.data(), s);
      node = node * 2 + bit;
      if (bit)
        lo = mid;
    }
    return lo;
  }
};

// Residual shape in standard units, learned as it goes; F(x) = G((x - mu)/s)
struct Shape {
  static const int Z = 1024; // 1/32 units, [-16, 16)
  vector<float> h, G;
  float inc = 1;
  int since = 0;
  Shape() : h(Z), G(Z + 1) {
    for (int i = 0; i < Z; i++) {
      float z = (i + 0.5f - Z / 2) / 32;
      h[i] = 30 * 0.4f / powf(1 + z * z / 3, 2) / 32;
    }
    refresh();
  }
  void refresh() {
    G[0] = 0;
    for (int i = 0; i < Z; i++)
      G[i + 1] = G[i] + h[i] + 1e-6f;
    float t = G[Z];
    for (auto& g : G)
      g /= t;
    since = 0;
    if (inc > 1e6f) {
      for (auto& v : h)
        v /= inc;
      inc = 1;
    }
  }
  float at(float z) const {
    float u = z * 32 + Z / 2;
    if (u <= 0)
      return 0;
    if (u >= Z)
      return 1;
    int i = (int) u;
    return G[i] + (u - i) * (G[i + 1] - G[i]);
  }
  void add(float z) {
    float u = z * 32 + Z / 2;
    int c = (int) floorf(u);
    float az = fabsf(z);
    int hw = 2 + (int) (min(az, 16.0f) * 6);
    float n = 0;
    for (int j = -hw; j <= hw; j++)
      n += hw + 1 - abs(j);
    for (int j = -hw; j <= hw; j++) {
      int k = min(Z - 1, max(0, c + j));
      h[k] += inc * (hw + 1 - abs(j)) / n;
    }
    inc *= 1.00003f;
    if (++since >= 50)
      refresh();
  }
};
struct Scaled {
  map<int, Shape> sh;
  Shape* cur;
  float mu, s;
  void fill(vector<float>& cdf, int key, float mu_, float s_) {
    cur = &sh[key];
    mu = mu_;
    s = max(0.4f, s_);
    int n = cdf.size() - 1;
    float is = 1 / s;
    for (int i = 0; i <= n; i++)
      cdf[i] = cur->at((i - 0.5f - mu) * is) + i * 1e-8f;
  }
  void add(int x) {
    cur->add((x - mu) / s);
  }
};
