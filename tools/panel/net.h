#pragma once
#include "mixing.h"

// A small network trained as it codes: features in, a mixture of logistic
// distributions out, given to the mixer as one more whole distribution
struct Net {
  static const int H1 = 64, H2 = 48, M = 6;
  int nf, ne;
  vector<int> es; // embedding sizes
  struct Par {
    vector<float> w, g, m, v;
    void init(size_t n, float s, u64 seed) {
      w.resize(n);
      g.assign(n, 0);
      m.assign(n, 0);
      v.assign(n, 0);
      for (size_t i = 0; i < n; i++)
        w[i] = s * ((mixh(i * 31 + seed) & 65535) / 32767.5f - 1);
    }
  };
  Par A, B, O, b1, b2, bo;
  vector<Par> E;
  vector<vector<int>> dirty;
  vector<float> mean, var;
  long t = 0, st = 0;
  float lr;
  int batch = 8;
  vector<float> x, h1, h2, o;
  vector<int> ei;
  float mu0, s0;
  float w[M], mu[M], s[M];
  void init(int nf_, vector<int> es_, const vector<float>& c0, const vector<float>& s0_,
            float lr_) {
    nf = nf_;
    es = es_;
    ne = es.size();
    lr = lr_;
    A.init(nf * H1, .12f, 1);
    B.init(H1 * H2, .15f, 2);
    O.init(H2 * 3 * M, .02f, 3);
    b1.init(H1, .05f, 4);
    b2.init(H2, .05f, 5);
    bo.init(3 * M, 0, 6);
    E.resize(ne);
    for (int i = 0; i < ne; i++)
      E[i].init((size_t) es[i] * H1, .03f, 7 + i);
    dirty.resize(ne);
    mean.assign(nf, 0);
    var.assign(nf, 1);
    x.resize(nf);
    h1.resize(H1);
    h2.resize(H2);
    o.resize(3 * M);
    for (int k = 0; k < M; k++) {
      bo.w[k] = 0;
      bo.w[M + k] = c0[k];
      bo.w[2 * M + k] = log(s0_[k]);
    }
  }
  void fill(vector<float>& cdf, const double* f, const vector<int>& e, double mu0_, double s0_) {
    mu0 = mu0_;
    s0 = max(.5, s0_);
    ei = e;
    for (int i = 0; i < nf; i++) {
      float v = f[i];
      float r = max(.0002f, 1.f / (t + 2));
      float d = v - mean[i];
      mean[i] += d * r;
      var[i] += (d * d - var[i]) * r;
      x[i] = max(-4.f, min(4.f, (v - mean[i]) / sqrtf(var[i] + 1e-6f)));
    }
    for (int j = 0; j < H1; j++)
      h1[j] = b1.w[j];
    for (int i = 0; i < nf; i++) {
      const float* a = &A.w[i * H1];
      for (int j = 0; j < H1; j++)
        h1[j] += x[i] * a[j];
    }
    for (int i = 0; i < ne; i++) {
      const float* a = &E[i].w[(size_t) ei[i] * H1];
      for (int j = 0; j < H1; j++)
        h1[j] += a[j];
    }
    for (auto& v : h1)
      if (v < 0)
        v *= .05f;
    for (int j = 0; j < H2; j++)
      h2[j] = b2.w[j];
    for (int i = 0; i < H1; i++) {
      const float* a = &B.w[i * H2];
      for (int j = 0; j < H2; j++)
        h2[j] += h1[i] * a[j];
    }
    for (auto& v : h2)
      if (v < 0)
        v *= .05f;
    for (int j = 0; j < 3 * M; j++)
      o[j] = bo.w[j];
    for (int i = 0; i < H2; i++) {
      const float* a = &O.w[i * 3 * M];
      for (int j = 0; j < 3 * M; j++)
        o[j] += h2[i] * a[j];
    }
    float z = 0, mx = -1e9;
    for (int k = 0; k < M; k++)
      mx = max(mx, o[k]);
    for (int k = 0; k < M; k++)
      z += w[k] = expf(o[k] - mx);
    for (int k = 0; k < M; k++) {
      w[k] /= z;
      mu[k] = o[M + k];
      s[k] = expf(max(-3.f, min(4.f, o[2 * M + k])));
    }
    int n = cdf.size() - 1;
    for (int i = 0; i <= n; i++)
      cdf[i] = i * 1e-8f;
    for (int k = 0; k < M; k++) {
      float c = mu0 + mu[k] * s0, is = 1 / (s[k] * s0), wk = w[k];
      float* q = cdf.data();
      for (int i = 0; i <= n; i++) {
        float u = (i - .5f - c) * is;
        u = u > 15 ? 15 : u < -15 ? -15 : u;
        q[i] += wk / (1 + expf(-u));
      }
    }
  }
  void adam(Par& p, size_t from, size_t n, float r) {
    float c1 = 1 - powf(.9f, min(st, 200000L)), c2 = 1 - powf(.999f, min(st, 200000L));
    float *w_ = &p.w[from], *g = &p.g[from], *m = &p.m[from], *v = &p.v[from];
    for (size_t i = 0; i < n; i++) {
      m[i] = .9f * m[i] + .1f * g[i];
      v[i] = .999f * v[i] + .001f * g[i] * g[i];
      w_[i] -= r * (m[i] / c1) / (sqrtf(v[i] / c2) + 1e-6f);
      g[i] = 0;
    }
  }
  void add(int xv) {
    t++;
    float y0 = (xv - .5f - mu0) / s0, y1 = (xv + .5f - mu0) / s0;
    float P = 1e-7f, dk[M], dm[M], ds[M];
    for (int k = 0; k < M; k++) {
      float a = (y0 - mu[k]) / s[k], b = (y1 - mu[k]) / s[k];
      float Fa = squash(a), Fb = squash(b);
      float pa = Fa * (1 - Fa), pb = Fb * (1 - Fb);
      dk[k] = max(0.f, a > 0 ? squash(-a) - squash(-b) : Fb - Fa) + 1e-9f;
      dm[k] = -(pb - pa) / s[k];
      ds[k] = -(pb * b - pa * a);
      P += w[k] * dk[k];
    }
    float go[3 * M];
    for (int k = 0; k < M; k++) {
      go[k] = w[k] - w[k] * dk[k] / P;
      go[M + k] = -w[k] * dm[k] / P;
      go[2 * M + k] = -w[k] * ds[k] / P;
    }
    for (float& g : go)
      g = max(-3.f, min(3.f, g));
    float g2[H2], g1[H1];
    for (int i = 0; i < H2; i++) {
      float q = 0;
      for (int j = 0; j < 3 * M; j++) {
        q += go[j] * O.w[i * 3 * M + j];
        O.g[i * 3 * M + j] += go[j] * h2[i];
      }
      g2[i] = q * (h2[i] > 0 ? 1.f : .05f);
    }
    for (int j = 0; j < 3 * M; j++)
      bo.g[j] += go[j];
    for (int i = 0; i < H1; i++) {
      float q = 0;
      for (int j = 0; j < H2; j++) {
        q += g2[j] * B.w[i * H2 + j];
        B.g[i * H2 + j] += g2[j] * h1[i];
      }
      g1[i] = q * (h1[i] > 0 ? 1.f : .05f);
    }
    for (int j = 0; j < H2; j++)
      b2.g[j] += g2[j];
    for (int i = 0; i < nf; i++)
      for (int j = 0; j < H1; j++)
        A.g[i * H1 + j] += g1[j] * x[i];
    for (int j = 0; j < H1; j++)
      b1.g[j] += g1[j];
    for (int i = 0; i < ne; i++) {
      dirty[i].push_back(ei[i]);
      for (int j = 0; j < H1; j++)
        E[i].g[(size_t) ei[i] * H1 + j] += g1[j];
    }
    if (t % batch == 0) {
      st++;
      float r = lr / sqrtf(1 + st / 6000.f);
      adam(A, 0, A.w.size(), r);
      adam(B, 0, B.w.size(), r);
      adam(O, 0, O.w.size(), r);
      adam(b1, 0, H1, r);
      adam(b2, 0, H2, r);
      adam(bo, 0, 3 * M, r);
      for (int i = 0; i < ne; i++) {
        sort(dirty[i].begin(), dirty[i].end());
        dirty[i].erase(unique(dirty[i].begin(), dirty[i].end()), dirty[i].end());
        for (int q : dirty[i])
          adam(E[i], (size_t) q * H1, H1, r);
        dirty[i].clear();
      }
    }
  }
};
