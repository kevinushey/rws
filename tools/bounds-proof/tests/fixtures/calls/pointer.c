typedef int (*reader)(const int* p, size_t n);
RWS_TAKES(p, n) static int all(const int* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i++) t += p[i]; return t; }
RWS_TAKES(p, n + 1) static int more(const int* p, size_t n) { return p[n]; }
RWS_REQUIRES(n < 4) RWS_TAKES(p, 4) static int few(const int* p, size_t n) { return p[n]; }
static int none(const int* p, size_t n) { return n ? p[0] : 0; } //!
reader pick(int k) { return k == 0 ? all : k == 1 ? more : k == 2 ? few : none; }
int f1(reader r) { int a[8] = { 0 }; return r(a, 3); }
int f2(reader r) { int a[8] = { 0 }; return r(a, 8); } //!
int f3(reader r) { int a[3] = { 0 }; return r(a, 2); } //!
int f4(reader r, size_t n) { int a[8] = { 0 }; return n < 4 ? r(a, n) : 0; }
int f5(reader r, size_t n) { int a[8] = { 0 }; return n < 5 ? r(a, n) : 0; } //!
typedef int (*other)(const int* p, int n);
int f6(other r) { int a[2] = { 0 }; return r(a, 9); }
