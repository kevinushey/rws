// Adaptive coding for repeated observations of a set of keys.
// The input schema has only ranks, grid offsets and group lengths.
#include "mixing.h"
#include "net.h"
#include <fstream>
#include <iostream>
#include <numeric>

using Column = vector<int>;
using Matrix = vector<Column>;

static void require(bool ok, const char* what) {
  if (!ok)
    throw runtime_error(what);
}
static int width(int v) {
  int k = 1;
  while (v >>= 1)
    k++;
  return k;
}
static int bucket(int v) { return v ? width(v) : 0; }
static Column sequence(int n) {
  Column v(n);
  iota(v.begin(), v.end(), 0);
  return v;
}
static void read(istream& file, Column& v) {
  require(bool(file.read((char*)v.data(), v.size() * sizeof(int))), "incomplete table");
}
struct Table {
  // The first "keys" fields identify an observation, the remaining
  // fields before "fixed" are recurrent attributes. The others are
  // encoded in the dependency order from the planner.
  int n, p, groups, keys, fixed, sort1, sort2, cycle;
  Column lengths, group, size, offset, kind, order, clock;
  Matrix beta, classes, clusters;
  Matrix data;
  Table(istream& file, bool encode) {
    Column header(7);
    read(file, header);
    n = header[0];
    p = header[1];
    groups = header[2];
    keys = header[3];
    require(header[4] >= 0 && header[4] <= 64 && keys >= 1 && keys <= 2, "invalid key count");
    fixed = keys + header[4];
    sort1 = header[5];
    sort2 = header[6];
    require(n > 0 && p > 0 && p <= 64 && (u64)n * p <= (1 << 26) && groups >= 4 && groups <= 8192 &&
                keys >= 1 && keys <= 2 && fixed >= keys && fixed <= p && sort1 >= 0 && sort1 < p &&
                sort2 >= -1 && sort2 < p,
            "invalid header");
    lengths.resize(groups);
    size.resize(p);
    offset.resize(p);
    kind.resize(p);
    read(file, lengths);
    read(file, size);
    read(file, offset);
    read(file, kind);
    order.resize(p);
    clock.resize(p);
    read(file, order);
    read(file, clock);
    beta.resize(p, Column(p));
    for (auto& b : beta)
      read(file, b);
    for (int j = 0; j < p; ++j) {
      require(size[j] > 0 && size[j] < (1 << 20) && offset[j] >= -1000000 && offset[j] <= 1000000,
              "unsupported grid");
      for (int b : beta[j])
        require(b >= -4 && b <= 4, "invalid slope");
    }
    auto indices = order;
    sort(indices.begin(), indices.end());
    require(indices == sequence(p) && equal(order.begin(), order.begin() + fixed, indices.begin()) &&
                sort1 < fixed && (sort2 < fixed || order[fixed] == sort2),
            "invalid field order");
    clusters.resize(p);
    classes.resize(p);
    for (int i = fixed; i < p; i++)
      if (kind[i]) {
        require(size[i] > 0 && size[i] <= 16384 && p <= 24, "alphabet too large");
        classes[i].resize(size[i] + 1);
        read(file, classes[i]);
        clusters[i].resize(size[i] + 1);
        read(file, clusters[i]);
        for (int item : clusters[i])
          require(item >= 0 && item < 32, "invalid cluster");
        require(classes[i][0] >= 0 && classes[i][0] <= fixed, "invalid partition field");
      }
    Column lags(1);
    read(file, lags);
    cycle = lags[0];
    require(cycle >= 2 && cycle <= 10, "invalid cycle");
    for (int i = 0; i < groups; i++) {
      require(lengths[i] > 0 && lengths[i] <= n - (int)group.size(), "invalid group");
      group.insert(group.end(), lengths[i], i);
    }
    require((int)group.size() == n, "wrong number of rows");
    data.resize(p);
    for (int i = 0; i < p; i++) {
      data[i].resize(n);
      if (encode) {
        read(file, data[i]);
        for (int v : data[i])
          require(v >= (i < keys ? 1 : 0) && v <= size[i], "invalid rank");
      }
    }
  }
  int sortValue(int i, bool partial = false) const {
    int a = data[sort1][i];
    if (partial || sort2 < 0)
      return a ? a : size[sort1] + 1;
    int b = data[sort2][i];
    if (!a || !b)
      return 1441;
    int t = a + offset[sort1] + b + offset[sort2];
    return ((t - 1) % 1440 + 1440) % 1440 + 1;
  }
  Column orderBy(int j) const {
    Column ord = sequence(n);
    stable_sort(ord.begin(), ord.end(), [&](int a, int b) {
      if (group[a] != group[b])
        return group[a] < group[b];
      return j < 0 ? sortValue(a) < sortValue(b) : data[j][a] < data[j][b];
    });
    return ord;
  }
  void reorder(const Column& index) {
    Column tmp(n);
    for (auto& v : data) {
      for (int i = 0; i < n; i++)
        tmp[i] = v[index[i]];
      v.swap(tmp);
    }
  }
};

static size_t mark = 0;
static void report(Coder& c, string label) {
  size_t at = c.enc ? c.buf.size() : c.pos;
  cerr << label << " " << at - mark << " (total " << at << ")\n";
  mark = at;
}

// One key at a time, code its sequence of presence bits. Earlier keys
// inform the model of common changes in the population at each boundary.
static Column membership(Coder& c, Table& t) {
  int m = t.keys == 2 ? t.size[1] : 1;
  require((u64)m * t.size[0] <= (1 << 23), "key dictionary too large");
  int domain = m * t.size[0];
  Column ord = sequence(t.n), id(t.n), origin(t.n), count(domain);
  if (c.enc) {
    for (int i = 0; i < t.n; i++) {
      id[i] = (t.data[0][i] - 1) * m + (t.keys == 2 ? t.data[1][i] - 1 : 0);
      count[id[i]]++;
    }
    stable_sort(ord.begin(), ord.end(), [&](int a, int b) { return id[a] < id[b]; });
    t.reorder(ord);
    for (int i = 0; i < t.n; i++)
      origin[i] = t.group[ord[i]];
  }
  int at = 0, g = t.groups;
  int period = t.cycle;
  int one = (1 << period) - 1;
  int two = (1 << (2 * period)) - 1;
  int three = (1 << (3 * period)) - 1;
  Column previous(g), active(g), starts(g), changes(g), row(g), used(m);
  Column sums(g), ends(g), enters(g), recentChanges(g);
  Column pattern(g);
  Bits exists, presence, extra;
  exists.init(5, 0, {1}, 14);
  presence.init(34, 0, {16, 1}, 16, .006f);
  extra.init(1, 0, {1}, 8);
  int prev = 0;
  for (int k = 0; k < domain; k++) {
    int a = k / m, b = k % m;
    if (!b) {
      for (auto* v : {&sums, &ends, &enters, &recentChanges})
        fill(v->begin(), v->end(), 0);
    }
    int sel[] = {0};
    u64 keys[] = {0, u64(a), H(prev & 255), H(a, b >> 6), u64(used[b])};
    int present = exists.code(c, count[k] > 0, keys, nullptr, sel);
    prev = ((prev << 1) + present) & 255;
    if (!present)
      continue;
    used[b]++;
    int history = 0, last = -1, run = 0, total = 0, gap = 0;
    int shifted = 0, misses = 0;
    for (int j = 0; j < g; j++) {
      int bit = history & 1;
      int lag = last < 0 ? 0 : j - last;
      int recent = history & one;
      int near = previous[j] + 2 * (j && previous[j - 1]);
      int freq = (16 * changes[j]) / (1 + active[j]);
      int begin = bucket(starts[j]);
      int seen = total > 0;
      int cyclic = (history >> (period - 1)) & 1;
      int sel[] = {bit + 2 * cyclic + 4 * ((history >> (2 * period - 1)) & 1) + 8 * seen, 0};
      int pastPattern = pattern[j] & 255;
      int prevBit = j ? previous[j - 1] : 0;
      int pastCycle = j >= period ? previous[j - period] : 0;
      int runs = bucket(run);
      int direction = cyclic ? ends[j] : enters[j];
      int r = bucket(direction);

      int agree = bucket(shifted);
      int gaps = bucket(misses);
      int cycles =
          cyclic + 2 * ((history >> (2 * period - 1)) & 1) + 4 * ((history >> (3 * period - 1)) & 1);
      int marks = __builtin_popcount(recent);
      int edge = prevBit + previous[j] * 2 + pastCycle * 4;

      u64 ctx[] = {H(bit, seen),
                   H(bit, a),
                   H(history & two),
                   H(recent),
                   H(a, recent),
                   H(j, bit, seen),
                   H(j, recent),
                   H(a, j, bit, seen),
                   H(near, recent),
                   H(near, bit, seen, a),
                   H(bucket(lag), gap, bit),
                   H(bucket(total), recent),
                   H(freq, begin, bit, seen),
                   H(lag, bit),
                   H(bucket(run), bit, bucket(total)),
                   H(history & three),
                   H(j % period, recent),
                   H(bucket(ends[j]), bucket(enters[j]), cyclic, bit, seen),
                   H(r, recent),
                   H(bucket(sums[j]), r, seen, bit, cyclic),
                   H(a, runs, cyclic, agree),
                   H(a, bucket(total), cyclic, marks),
                   H(cyclic, bit, j, marks),
                   H(edge, agree, recent),
                   H(cycles, bit, marks, agree),
                   H(shifted & 127, recent),
                   H(j % period, a, bit, cyclic, runs),
                   H(bucket(t.lengths[j]), cycles, recent),
                   H(cycles, j, seen, bit),
                   H(r, cycles, marks, runs),
                   H(a, j, cyclic, seen),
                   H(pastPattern, edge, bit, seen),
                   H(recentChanges[j] & 63, cyclic, bit, seen),
                   H(cycles, bit, bucket(direction), bucket(gaps), seen)};
      int yes = at < t.n && c.enc && id[ord[at]] == k && origin[at] == j;
      int v = presence.code(c, yes, ctx, nullptr, sel);
      row[j] = v;
      if (v != cyclic) {
        (v ? enters[j] : ends[j])++;
        misses++;
      }
      shifted = ((shifted << 1) + (v != cyclic)) & 0xffff;
      sums[j] += v;
      pattern[j] = (pastPattern << 1) + v;
      recentChanges[j] = ((recentChanges[j] << 1) + (v != cyclic)) & 255;

      if (v) {
        if (last < 0)
          starts[j]++;
        gap = min(lag, 16);
        last = j;
        total++;
        do {
          require(at < t.n, "too many rows");
          t.data[0][at] = a + 1;
          if (t.keys == 2)
            t.data[1][at] = b + 1;
          t.group[at++] = j;
          yes = at < t.n && c.enc && id[ord[at]] == k && origin[at] == j;
        } while (extra.code(c, yes, keys, nullptr, sel + 1));
      }
      if (bit != v)
        changes[j]++;
      active[j] += bit;
      run = bit == v ? run + 1 : 1;
      history = ((history << 1) + v) & three;
    }
    previous.swap(row);
  }
  require(at == t.n, "missing rows");
  report(c, "key membership");
  return ord;
}

// For each key, encode changes first. A replacement often occurs at
// a previous period or at the last observation sharing an earlier
// field. Try these guesses ahead of the move-to-front list.
static void attributes(Coder& c, Table& t) {
  auto& d = t.data;
  int g = t.groups;
  Column changed(t.n), prior(t.n, -1);
  for (int i = 1; i < t.n; i++)
    if (d[0][i] == d[0][i - 1] && (t.keys == 1 || d[1][i] == d[1][i - 1]))
      prior[i] = i - 1;
  for (int k = t.keys; k < t.fixed; k++) {
    Column& v = d[k];
    Bits change;
    change.init(19, 0, {2, 1}, 15);
    int history = 0, start = 0, priorGap = 0;
    int period = t.cycle;
    Column switches(g), trials(g);
    Column before(g), after(g);
    vector<Column> lookup;
    for (int j = 0; j < k; j++)
      lookup.emplace_back(t.size[j] + 1, -1);
    int run = 0;
    Bits found;
    found.init(17, 0, {2, 1}, 15);
    Num slot;
    slot.init(6, 8, 0, {1}, 12);
    Num fresh;
    int fieldBits = width(t.size[k]);
    fresh.init(fieldBits, 13 + 4 * k, 0, {1}, 16);
    vector<Column> priorIndex;
    for (int j = 0; j < k; j++)
      priorIndex.emplace_back(t.size[j] + 1, -1);

    int mask = (1 << fieldBits) - 1;
    Column recent, when(t.size[k] + 1), byLag(g, -1);
    for (int i = 0; i < t.n; i++) {
      int j = t.group[i], a = d[0][i], b = d[t.keys - 1][i], prev = prior[i];
      int gap = prev < 0 ? -1 : j - t.group[prev];
      int old = prev < 0 ? -1 : v[prev];
      int status = changed[i] & 255;
      int select[] = {status != 0, 0};
      if (prev < 0) {
        start = i;
        run = history = priorGap = 0;
      }
      int lag = j < period || byLag[j - period] < start ? -1 : v[byLag[j - period]];
      int lag2 = j < 2 * period || byLag[j - 2 * period] < start ? -1 : v[byLag[j - 2 * period]];
      int future = i + 1 < t.n && prior[i + 1] >= 0 ? t.group[i + 1] - j : -1;
      int linked = -1;
      if (k > t.keys)
        for (int u = i - 1; u >= start; --u)
          if (d[k - 1][u] == d[k - 1][i]) {
            linked = u;
            break;
          }
      int matched = linked < 0 ? -1 : v[linked];
      int link = (linked >= 0) + (matched == old);
      int stable = lag < 0 ? 0 : (lag == old ? 1 : 2);
      int previous = j > 0 && byLag[j - 1] >= start;
      if (prev >= 0) {
        u64 ctx[] = {H(status),
                     H(j),
                     H(a, j),
                     H(a, status),
                     H(bucket(gap), status),
                     H(bucket(run), gap),
                     H(bucket(after[j]), bucket(before[j])),
                     H(j, status),
                     H(a, gap, bucket(run)),
                     H(status, history & 127),
                     H(status, history & 16383),
                     H(status, stable),
                     H(status, previous, j % period, stable),
                     H(status, bucket(future + 1), gap),
                     H(a, link, status),
                     H(status, link, bucket(run)),
                     H(a, j % period, status),
                     H(a, bucket(after[j]), status),
                     H(status, priorGap, history & 7)};
        int diff = change.code(c, old != v[i], ctx, nullptr, select);
        history = ((history << 1) + diff) & 16383;
        before[j]++;
        priorGap = gap;
        changed[i] = 2 * status + diff;
        if (!diff) {
          run++;
          v[i] = old;
          byLag[j] = i;
          continue;
        }
        after[j]++;
      } else {
        recent.clear();
      }
      int last = prev < 0 ? -1 : j - t.group[when[old]];
      int second = recent.size() < 2 ? -1 : recent[1];
      int z = -1;
      Column candidates;
      for (int guess : {matched, lag, second, lag2})
        if (guess >= 0 && guess != old &&
            find(candidates.begin(), candidates.end(), guess) == candidates.end())
          candidates.push_back(guess);
      for (int guess : recent)
        if (guess != old && find(candidates.begin(), candidates.end(), guess) == candidates.end() &&
            candidates.size() < 64)
          candidates.push_back(guess);

      int context = bucket(recent.size());
      if (!candidates.empty() && (t.clock[k] || t.kind[k])) {
        int pos = find(candidates.begin(), candidates.end(), v[i]) - candidates.begin();
        u64 ctx[] = {H(context),
                     H(a, status),
                     H(status),
                     H(bucket(run), status),
                     H(bucket(last), context),
                     H(lag == second, status),
                     H(a, j),
                     H(a, bucket(run)),
                     H(j, status),
                     H(link, status),
                     H(matched == second, link, a),
                     H(history & 127, stable, status),
                     H(context, link, status),
                     H(link, stable, lag == lag2),
                     H(bucket(future + 1), status, link),
                     H(a, stable, link),
                     H(bucket(run), link, a, status)};
        if (found.code(c, pos < (int)candidates.size(), ctx, nullptr, select)) {
          u64 code[] = {0,
                        H(status),
                        H(link),
                        H(stable),
                        H(status, link, stable),
                        H(a),
                        H(matched == second, matched == lag, lag == second),
                        H(bucket(run))};
          int rank = slot.code(c, pos, code, select + 1);
          require(rank < (int)candidates.size(), "bad history index");
          z = candidates[rank];
        }
      }
      if (z < 0) {
        bool delta = old >= 0 && t.clock[k];
        int pred = delta ? old : 0;
        int jump = 0;
        if (delta && k > t.keys && t.clock[k - 1]) {
          jump = d[k - 1][i] - d[k - 1][prev];
          pred += jump;
        }
        int reference = (delta && status <= (k > t.keys && t.clock[k - 1])) ? pred : 0;
        int hasReference = 0;
        bool pair = t.clock[k] && t.clock[k - 1];
        if (pair && (!delta || status > 1 || abs(jump) > 60)) {
          int match = -1;
          for (int h = t.keys; h < k - 1; h++) {
            int q = priorIndex[h][d[h][i]];
            if (q >= 0)
              match = q;
          }
          if (match >= 0) {
            reference = d[k - 1][i] + (v[match] - d[k - 1][match] + 1440) % 1440;
            reference = (reference - 1) % 1440 + 1;
            hasReference = 1;
          }
        }
        vector<u64> ctx = {H(hasReference),
                           H(old),
                           H(second),
                           H(a, b >> 4),
                           H(i ? v[i - 1] : -1),
                           H(a, j >> 5),
                           H(a, b >> 7),
                           H(status, bucket(abs(jump))),
                           H(a, status),
                           H(a, reference >> 5),
                           H(static_cast<unsigned>(reference) % 60),
                           H(0),
                           H(a, status, bucket(abs(jump)))};
        for (int h = 0; h < k; h++) {
          int x = d[h][i];
          ctx.push_back(H(x));
          ctx.push_back(H(a, x));
          ctx.push_back(H(lookup[h][x] - reference));
          int q = priorIndex[h][x];
          ctx.push_back(
              H(q < 0 ? -1 : ((v[q] - d[k - 1][q] + d[k - 1][i] - reference + 2880) % 1440)));
        }
        int residual = fresh.code(c, (v[i] - reference) & mask, ctx.data(), select + 1);
        z = (residual + reference) & mask;
      }
      require(z <= t.size[k] && (!c.enc || v[i] == z), "invalid field");
      v[i] = z;
      recent.erase(remove(recent.begin(), recent.end(), z), recent.end());
      recent.insert(recent.begin(), z);
      if (recent.size() > 64)
        recent.pop_back();
      when[z] = i;
      byLag[j] = i;
      for (int h = 0; h < k; h++) {
        lookup[h][d[h][i]] = z;
        priorIndex[h][d[h][i]] = i;
      }
      run = 0;
    }
    report(c, "recurrent field " + to_string(k));
  }
}


// Context means and absolute deviations. A second, short history
// responds to local shifts in the distribution.
struct History {
  double mean = 0, dev = 0, recent = 0, spread = 0, shortMean = 0, shortSD = 0, slow = 0, slowSD = 0,
         positive = 0;
  int count = 0, last = 0, time = -1;
  void add(double x, int i) {
    double r = max(1. / ++count, .003);
    double l = max(.18, r);
    mean += (x - mean) * r;
    recent += (x - recent) * l;
    dev += (abs(x - mean) - dev) * r;
    spread += (abs(x - recent) - spread) * l;
    double q = max(1. / count, .035);
    slow += (x - slow) * q;
    slowSD += (abs(x - slow) - slowSD) * q;
    double z = max(1. / count, .5);
    shortMean += (x - shortMean) * z;
    shortSD += (abs(x - shortMean) - shortSD) * z;
    positive += ((x > mean) - positive) * l;
    last = x;
    time = i;
  }
};

// Measurements use a mixture of two empirical error distributions and
// a small online network. Both sides update the same weights after
// each observed value. Centering is a reversible rotation of the ranks.
static void measure(Coder& c, Table& t, int index, bool centered) {
  auto& d = t.data;
  int k = t.order[index];
  Column& v = d[k];
  int bits = width(t.size[k]);
  require(bits <= 14, "numeric range too large");
  Column ord = t.orderBy(k == t.sort2 ? t.sort1 : -1);
  bool regression = any_of(t.beta[k].begin(), t.beta[k].end(), [](int b) { return b != 0; });
  vector<int> es;
  for (int a = 0; a < index; a++) {
    int j = t.order[a];
    es.push_back(min(256, t.size[j]) + 1);
  }
  Net net;
  net.init(10 + 17 * index, es, {-1, -.5, 0, .25, 1, 2}, {.4, .3, .3, .5, 1, 2}, .001);
  vector<vector<History>> lookup(index);
  for (int a = 0; a < index; a++)
    lookup[a].resize(t.size[t.order[a]] + 1);
  auto error = lookup;
  auto daily = lookup;
  auto location = lookup;
  auto source = lookup;
  auto ordered = lookup;
  auto spikes = lookup;

  unordered_map<u64, History> joint;
  History total, errors;
  Bits missing;
  missing.init(4 + 2 * index, 0, {1}, 15);
  int miss = 0;
  Num num;
  num.init(bits, 3 + 2 * index, 3, {1}, 16, .006);
  vector<Scaled> shape(2);
  vector<double> input;
  Column embed;
  vector<u64> ctx;
  for (int r = 0; r < t.n; r++) {
    int i = ord[r], g = t.group[i], select[] = {0};
    ctx = {0, H(g), H(miss & 255), H(miss & 1)};
    for (int a = 0; a < index; a++) {
      int j = t.order[a], x = d[j][i];
      ctx.push_back(H(x));
      ctx.push_back(H(g, x >> max(width(t.size[j]) - 4, 0)));
    }
    int absent = missing.code(c, v[i] == 0, ctx.data(), nullptr, select);
    miss = ((miss << 1) + absent) & 255;
    if (absent) {
      v[i] = 0;
      continue;
    }
    int pred = 0, cyclic = 0;
    for (int a = 0; a < index; a++) {
      int j = t.order[a];
      int term = (d[j][i] + t.offset[j]) * t.beta[k][j];
      if (t.clock[j])
        cyclic += term;
      else
        pred += term;
    }
    pred += cyclic - (int)round(cyclic / 1440.) * 1440;
    History& key = joint[H(d[0][i], d[t.keys - 1][i])];
    double mu = total.mean, dev = max(2., total.dev);
    double best = dev;
    auto consider = [&](History& h) {
      if (h.count < 3)
        return;
      double loss = h.dev + (total.dev + 1) * 4 / h.count;
      if (loss < best) {
        best = loss;
        mu = h.mean;
        dev = max(1., h.dev);
      }
    };
    for (int a = 0; a < t.fixed; a++)
      consider(lookup[a][d[t.order[a]][i]]);
    consider(key);
    if (!regression) {
      dev = 12;
      mu = 0;
    }
    int mask = (1 << bits) - 1;
    int shift = regression && centered ? int(round(mu)) + pred - t.offset[k] - (mask + 1) / 2 : 0;
    double center = mu + pred - t.offset[k] - shift;
    double scale = clamp(dev, 4., 16.);
    ctx = {0, H(t.data[0][i], (int)round(mu / 8)), H(g)};
    int stamp = k == t.sort2 ? d[t.sort1][i] : t.sortValue(i);
    int predictor = (k == t.sort2 || t.sort2 < 0 ? 0 : d[t.sort2][i] + t.offset[t.sort2]);
    input = {double(g),         scale,         errors.recent,
             errors.spread,     double(stamp), double(predictor),
             double(pred + mu), errors.slow,   errors.slowSD,
             errors.shortMean};
    embed.clear();
    for (int a = 0; a < index; a++) {
      int j = t.order[a], x = d[j][i], b = width(t.size[j]);
      History& h = lookup[a][x];
      ctx.push_back(H(x));
      ctx.push_back(H(x >> max(0, b - 5)));
      embed.push_back(x >> max(0, b - 8));
      History& e = error[a][x];
      History& local = daily[a][x];
      if (local.time != g)
        local = History();
      input.insert(input.end(),
                   {e.mean, e.dev, e.recent, e.spread, e.slow, e.slowSD, local.mean, local.dev,
                    double(x), log1p(double(x)), double(stamp - location[a][x].last),
                    log1p(double(r - h.time)), spikes[a][x].recent, spikes[a][x].slow,
                    spikes[a][x].mean,
                    clamp((pred + mu - source[a][x].mean) / (source[a][x].dev + 1), -4., 4.),
                    clamp((predictor - ordered[a][x].mean) / (ordered[a][x].dev + 1), -4., 4.)});
    }
    shape[0].fill(num.cdf[0], 0, center, scale);
    shape[1].fill(num.cdf[1], 0, center + errors.recent, scale);
    net.fill(num.cdf[2], input.data(), embed, center, scale);
    int code = num.code(c, (v[i] - shift) & mask, ctx.data(), select);
    int y = (code + shift) & mask;
    require(y > 0 && y <= t.size[k], "invalid measurement");
    v[i] = y;
    net.add(code);
    for (auto& sh : shape)
      sh.add(code);
    double value = y + t.offset[k] - pred;
    for (int a = 0; a < index; a++)
      lookup[a][d[t.order[a]][i]].add(value, r);
    for (int a = 0; a < index; a++)
      error[a][d[t.order[a]][i]].add(value - mu, r);
    for (int a = 0; a < index; a++)
      daily[a][d[t.order[a]][i]].add(value - mu, g);
    for (int a = 0; a < index; a++) {
      int x = d[t.order[a]][i];
      location[a][x].add(stamp, r);
      source[a][x].add(pred + mu, r);
      spikes[a][x].add(clamp((value - mu) / scale, -1., 2.), r);
      ordered[a][x].add(predictor, r);
    }
    key.add(value, r);
    total.add(value, r);
    errors.add(value - mu, r);
  }
}

// Predict an identifier as a choice among previously observed categories.
// Each candidate competes on recency, repetition and the distribution of
// earlier fields when it was selected. Learn one conditional logit model
// per partition, sharing a set of weights across all partitions.
struct Choice {
  struct Count {
    int n = 0, last = -1;
    void add(int row) {
      ++n;
      last = row;
    }
  };
  struct Feature {
    int slot;
    float value;
  };
  vector<Feature> x;
  vector<float> common;
  vector<vector<float>> local;
  Column start;
  vector<double> scores;
  explicit Choice(int count) : common(64000), local(count, common) {}
  void add(int k, float v = 1) {
    require(k >= 0 && k < (int)common.size(), "choice feature overflow");
    x.push_back({k, v});
  }
  int choose(Coder& c, int group, const Column& members, int target, int step) {
    auto& w = local[group];
    int m = members.size();
    require(m > 0, "empty partition");
    start.push_back(x.size());
    scores.resize(m);
    double best = -1e30;
    for (int i = 0; i < m; i++) {
      double s = 0;
      for (int j = start[i]; j < start[i + 1]; j++) {
        const auto& f = x[j];
        s += (common[f.slot] + w[f.slot]) * f.value;
      }
      scores[i] = s;
      best = max(best, s);
    }
    double total = 0;
    for (auto& s : scores)
      total += s = exp(s - best) + 1e-10;
    int a = 0, b = m;
    double mass = total;
    while (b - a > 1) {
      int mid = (a + b) / 2;
      double left = accumulate(scores.begin() + a, scores.begin() + mid, 0.);
      if (c.bit(target < members[mid], clamp(left / mass, 0., 1.))) {
        b = mid;
        mass = left;
      } else {
        a = mid;
        mass = max(1e-12, mass - left);
      }
    }
    float rate = .006f / sqrtf(1 + step / 12000.f);
    for (int i = 0; i < m; i++) {
      float error = rate * ((i == a) - scores[i] / total);
      for (int j = start[i]; j < start[i + 1]; j++) {
        auto f = x[j];
        common[f.slot] += error * f.value;
        w[f.slot] += error * f.value * 2;
      }
    }
    start.clear();
    x.clear();
    return members[a];
  }
};

struct Affinity {
  vector<float> score;
  int labels, states;
  Affinity(int n, int s) : labels(n), states(s) {
    if (s > 4 && s <= 128)
      score.resize(n * s);
  }
  void refresh(const vector<Choice::Count>& f, const Matrix& pools) {
    if (score.empty())
      return;
    vector<double> cross(states * states), base(states);
    vector<pair<int, int>> nonzero;
    for (auto& pool : pools) {
      if (pool.empty())
        continue;
      fill(cross.begin(), cross.end(), 0.);
      fill(base.begin(), base.end(), 0.);
      for (int id : pool) {
        nonzero.clear();
        double total = 0;
        for (int a = 0; a < states; a++) {
          int n = f[a * labels + id].n;
          if (n)
            nonzero.emplace_back(a, n);
          total += n;
        }
        for (auto [a, n] : nonzero) {
          base[a] += n;
          for (auto [b, m] : nonzero)
            cross[a * states + b] += double(n) * (m - (a == b)) / max(1., total - 1);
        }
      }
      for (int id : pool) {
        nonzero.clear();
        double total = 0;
        for (int a = 0; a < states; a++) {
          int n = f[a * labels + id].n;
          if (n)
            nonzero.emplace_back(a, n);
          total += n;
        }
        for (int b = 0; b < states; b++) {
          double p = 0;
          for (auto [a, n] : nonzero)
            p += n * cross[a * states + b] / (base[a] + 1);
          score[b * labels + id] = log((p + .001) / (total + 1) / (base[b] + 10));
        }
      }
    }
  }
};

static void category(Coder& c, Table& t, int index) {
  int k = t.order[index], labels = t.size[k], by = t.classes[k][0] - 1;
  int classes = (by < 0 ? 0 : t.size[by]) + 1;
  auto& d = t.data;
  require(classes > 0 && classes <= 129, "too many partitions");
  Matrix members(classes);
  for (int i = 1; i <= labels; i++)
    members.at(t.classes[k][i]).push_back(i);
  Choice model(classes);
  const Column& cl = t.clusters[k];
  int types = 1 + *max_element(cl.begin(), cl.end());
  vector<Column> cnt;
  Column counts(classes * types);

  Column ord = t.orderBy(-1);
  int period = t.sort2 < 0 ? t.size[t.sort1] + 1 : 1440;
  require((u64)(t.groups + 1) * period * 64 <= 2147483647, "group span too wide");
  Column time(t.n);
  for (int i : ord)
    time[i] = t.group[i] * period + t.sortValue(i);
  Column factor, shift;
  vector<Affinity> affinity;
  vector<vector<Choice::Count>> freq;
  for (int a = 0; a < index; a++) {
    int j = t.order[a];
    if (j == by)
      continue;
    int s = max(0, width(t.size[j]) - (j < t.fixed ? 9 : 6));
    factor.push_back(j);
    shift.push_back(s);
    cnt.emplace_back(classes * types * (1 + (t.size[j] >> s)));
    affinity.emplace_back(labels + 1, 1 + (t.size[j] >> s));
    freq.emplace_back((1 + (t.size[j] >> s)) * (labels + 1));
  }
  vector<Choice::Count> history(labels + 1);
  Bits miss, wrong;
  miss.init(5, 0, {1}, 14);
  wrong.init(3, 0, {1}, 14);
  Num alternate;
  alternate.init(width(classes), 2, 0, {1}, 10);
  int previous = 0;
  Column steps(classes);
  int batch = -1;
  Column birth(labels + 1);
  vector<History> gaps(labels + 1);
  // Transitions of earlier fields, grouped by the age of a label.
  vector<Column> pairs;
  vector<Column> total;
  for (int j : factor) {
    int n = min(129, 1 + t.size[j]);
    pairs.emplace_back(n * n * classes * 3);
    total.emplace_back(n * classes * 3);
  }

  for (int r = 0; r < t.n; r++) {
    int i = ord[r], g = t.group[i], v = d[k][i];
    if (batch != g / 8) {
      batch = g / 8;
      for (int a = 0; a < (int)factor.size(); a++)
        affinity[a].refresh(freq[a], members);
    }
    int group = by < 0 ? 0 : d[by][i];
    int absent = 0;
    for (int a = 0; a < index; a++)
      absent += !d[t.order[a]][i];
    int sel[] = {0};
    u64 ctx[] = {0, H(group), H(group, absent), H(g, group), H(previous)};
    previous = miss.code(c, !v, ctx, nullptr, sel);
    if (previous) {
      d[k][i] = 0;
      continue;
    }
    if (wrong.code(c, t.classes[k][v] != group, ctx, nullptr, sel))
      group = alternate.code(c, t.classes[k][v], ctx, sel);
    require(group < classes, "unknown partition");
    auto& pool = members[group];
    vector<float> evidence(types * index);
    for (int h = 0; h < types; h++)
      for (int a = 0; a < int(factor.size()); a++) {
        int x = d[factor[a]][i] >> shift[a];
        int slot = group * types + h;
        int f = cnt[a][x * types * classes + slot];
        evidence[h * index + a] = logf((f + .1f) / (counts[slot] + 10.f));
      }
    for (int a = 0; a < int(factor.size()); a++) {
      float m = -1e9;
      for (int h = 0; h < types; h++)
        m = max(m, evidence[h * index + a]);
      for (int h = 0; h < types; h++)
        evidence[h * index + a] -= m;
    }

    for (int id : pool) {
      model.start.push_back(model.x.size());
      auto& h = history[id];
      int type = cl[id];
      for (int a = 0; a < int(factor.size()); a++)
        model.add(22000 + a, evidence[type * index + a] * .33f);
      model.add(22050 + type * 64 + min(63, (time[i] % period) * 64 / period));
      model.add(24000 + type);
      if (time[i] / period == g)
        model.add(29000 + type * 32 + (time[i] % period) * 32 / period);
      model.add(30100 + bucket(h.n) * 32 + type);
      model.add(bucket(h.n));
      model.add(32 + (id * 16 / (labels + 1)));
      if (!h.n) {
        model.add(64 + bucket(g));
        continue;
      }
      int old = h.last;
      int dt = time[i] - time[old];
      int age = g - t.group[old];
      int span = min(31, dt * 32 / period);
      model.add(8200 + min(63, dt * 16 / period));
      model.add(8300 + min(63, dt * 8 / period));
      model.add(8400 + min(63, age));
      model.add(8500 + bucket(age) * 32 + min(31, h.n));
      model.add(9100 + min(15, bucket(age)) * 32 + min(31, (time[old] % period) * 32 / period));
      model.add(9700 + min(15, bucket(age)) * 32 + min(31, (time[i] % period) * 32 / period));
      model.add(10220 + bucket(g - birth[id]) * 16 + bucket(h.n));
      model.add(10600 + bucket(age) * 16 + bucket(g - birth[id]));
      model.add(10900 + bucket(age), logf(float(gaps[id].mean) + 1));
      model.add(11000 + bucket(age), logf(float(gaps[id].recent) + 1));
      model.add(11100 + bucket(age), logf(float(gaps[id].dev) + 1));
      model.add(128 + bucket(age));
      model.add(160 + span);
      model.add(192 + bucket(dt));
      model.add(224 + min(63, dt * 64 / period));
      model.add(320 + min(age, 3) * 32 + min(31, time[i] % period * 32 / period));
      for (int a = 0; a < (int)factor.size(); a++) {
        int j = factor[a], base = 512 + 256 * a;
        int u = d[j][i] >> shift[a], y = d[j][old] >> shift[a];
        auto& f = freq[a][u * (labels + 1) + id];
        if (!affinity[a].score.empty()) {
          float similarity = affinity[a].score[u * (labels + 1) + id];
          model.add(24576 + a * 128 + clamp(int(-similarity * 4), 0, 95));
          model.add(24576 + a * 128 + 100, (similarity + 11.f) * .4f);
        }
        model.add(base + bucket(f.n));
        model.add(base + 24, logf((f.n + .05f) / (h.n + 1.f)) * .35f);
        if (f.n)
          model.add(base + 25 + bucket(g - t.group[f.last]));
        if (y == u)
          model.add(base + 48 + min(age, 3));
        if (t.size[j] <= 128) {
          int n = t.size[j] + 1, slot = (group * 3 + min(2, age)) * n + y;
          float rel = logf((pairs[a][slot * n + u] + .2f) / (total[a][slot] + 1.f));
          model.add(27600 + a * 64 + min(31, int(-rel * 3)));
          model.add(27600 + a * 64 + 32, rel * .3f);
          model.add(27600 + a * 64 + 33 + min(25, age), rel * .35f);
        }
        if (age <= 1) {
          model.add(32768 + 512 * a + int(16. * y / ((t.size[j] >> shift[a]) + 1)) * 32 + span);
          if (t.size[j] <= 8)
            model.add(50000 + a * 512 + (u * 8 + y) * 6 + min(5, span / 6));
          model.add(base + 56 + min(31, d[j][old] * 32 / (t.size[j] + 1)));
          if (t.size[j] <= 64)
            model.add(base + 96 + d[j][old]);
          if (t.size[j] <= 128) {
            int link = 20000 + 128 * a;
            if (y == u)
              model.add(link + span);
            model.add(link + 32 + min(63, (y * 23 + u * 41) % 64));
          }
          if (t.size[j] >= 32) {
            int val = d[j][old] + t.offset[j];
            for (int b = 1; b <= 2; b++) {
              int diff = int((dt - b * val) * 128. / period);
              model.add(base + 160 + (b - 1) * 48 + clamp(diff + 8, 0, 47));
              if (b == 2) {
                int u = clamp(diff + 4, 0, 31);
                model.add(12000 + 256 * a + u + min(7, max(0, val * 16 / period)) * 32);
              }
            }
          }
        }
      }
    }
    int id = model.choose(c, group, pool, v, steps[group]++);
    require(!c.enc || v == id, "bad category prediction");
    d[k][i] = id;
    if (history[id].n) {
      int old = history[id].last, age = g - t.group[old];
      for (int a = 0; a < int(factor.size()); a++) {
        int j = factor[a];
        if (t.size[j] > 128)
          continue;
        int n = t.size[j] + 1, slot = (group * 3 + min(2, age)) * n + (d[j][old] >> shift[a]);
        pairs[a][slot * n + (d[j][i] >> shift[a])]++;
        total[a][slot]++;
      }
      gaps[id].add(double(time[i] - time[old]) / period, r);
    } else
      birth[id] = g;
    history[id].add(i);
    int slot = group * types + cl[id];
    counts[slot]++;
    for (int a = 0; a < int(factor.size()); a++) {
      int x = d[factor[a]][i] >> shift[a];
      cnt[a][x * types * classes + slot]++;
    }
    for (int a = 0; a < (int)factor.size(); a++)
      freq[a][(d[factor[a]][i] >> shift[a]) * (labels + 1) + id].add(i);
  }
  report(c, "categorical field " + to_string(k));
}

// Undo the key-major layout. A sorted field supplies most of the order.
// Merge equal runs by coding comparisons, then fix remaining inversions.
static void permutation(Coder& c, Table& t, const Column& origin) {
  Column rows = t.orderBy(-1);
  int p = t.p;
  Bits ties, moved;
  ties.init(4 + 5 * p, 0, {2, 1}, 14);
  moved.init(1, 0, {1}, 8);
  Num jump;
  jump.init(width(t.n), 1, 0, {1}, 10);
  vector<u64> ctx;
  Column tmp;
  for (int left = 0, end; left < t.n; left = end) {
    end = left + 1;
    int key = t.sortValue(rows[left]);
    while (end < t.n && t.group[rows[left]] == t.group[rows[end]] && key == t.sortValue(rows[end]))
      end++;
    if (end - left < 2)
      continue;
    stable_sort(rows.begin() + left, rows.begin() + end,
                [&](int a, int b) { return t.data[t.sort1][a] < t.data[t.sort1][b]; });
    for (int w = 1; w < end - left; w *= 2) {
      for (int pos = left; pos + w < end; pos += 2 * w) {
        int limit = min(end, pos + 2 * w);
        int a = pos, b = pos + w;
        tmp.clear();
        while (a < pos + w && b < limit) {
          int u = rows[a], v = rows[b];
          int sel[] = {end - left >= 10, 0};
          ctx = {0, H(t.group[u]), H(bucket(end - left)), H(a - pos, b - pos - w)};
          for (int j = 0; j < p; j++) {
            int x = t.data[j][u], y = t.data[j][v];
            int dir = (x < y) - (x > y);
            ctx.push_back(H(dir));
            ctx.push_back(H(x, y));
            ctx.push_back(H(dir, bucket(abs(x - y))));
            ctx.push_back(H(x));
            ctx.push_back(H(y));
          }
          int use = ties.code(c, origin[u] > origin[v], ctx.data(), nullptr, sel);
          tmp.push_back(rows[use ? b++ : a++]);
        }
        while (a < pos + w)
          tmp.push_back(rows[a++]);
        copy(tmp.begin(), tmp.end(), rows.begin() + pos);
      }
    }
  }
  report(c, "ties");
  Column where(t.n);
  for (int i = 0; i < t.n; i++)
    where[origin[rows[i]]] = i;
  for (int i = 0; i < t.n; i++) {
    int sel[] = {0};
    u64 zero[] = {0};
    if (moved.code(c, origin[rows[i]] != i, zero, nullptr, sel)) {
      int j = i + jump.code(c, where[i] - i, zero, sel);
      require(j > i && j < t.n, "invalid permutation");
      rotate(rows.begin() + i, rows.begin() + j, rows.begin() + j + 1);
      if (c.enc)
        for (int q = i; q <= j; q++)
          where[origin[rows[q]]] = q;
    }
    require(!c.enc || origin[rows[i]] == i, "incorrect permutation");
  }
  t.reorder(rows);
  report(c, "permutation corrections");
}

static void process(istream& input, ostream& output, bool encode) {
  Table t(input, encode);
  Coder c(encode);
  if (!encode)
    c.start(vector<uint8_t>(istreambuf_iterator<char>(input), {}));
  Column origin = membership(c, t);
  attributes(c, t);
  for (int index = t.fixed; index < t.p; index++) {
    int k = t.order[index];
    if (t.kind[k]) {
      category(c, t, index);
    } else {
      if (encode) {
        // Both trials start at exactly the same arithmetic interval.
        Coder alt = c;
        c.bit(0, .5f);
        measure(c, t, index, false);
        alt.bit(1, .5f);
        measure(alt, t, index, true);
        if (alt.buf.size() < c.buf.size())
          c = std::move(alt);
      } else {
        measure(c, t, index, c.bit(0, .5f));
      }
      report(c, "measurement " + to_string(k));
    }
  }
  permutation(c, t, origin);
  if (encode) {
    require(input.peek() == EOF, "trailing data");
    c.flush();
    output.write((char*)c.buf.data(), c.buf.size());
  } else {
    require(c.pos == c.buf.size() && c.x == c.x1, "invalid arithmetic stream");
    for (auto& v : t.data)
      output.write((char*)v.data(), v.size() * sizeof(int));
  }
}

int main(int argc, char** argv) {
  try {
    require(argc == 4 && (string(argv[1]) == "encode" || string(argv[1]) == "decode"),
            "usage: panel encode|decode input output");
    ifstream input(argv[2], ios::binary);
    ofstream output(argv[3], ios::binary);
    require(input && output, "cannot open stream");
    process(input, output, string(argv[1]) == "encode");
    output.close();
    require(!input.bad() && output, "I/O error");
  } catch (const exception& e) {
    cerr << "panel: " << e.what() << '\n';
    return 1;
  }
}
