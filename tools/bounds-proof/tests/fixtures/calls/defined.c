int sum(const int* p, size_t n);
RWS_TAKES(p, n) int sum(const int* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i++) t += p[i]; return t; }
int total(const int* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i++) t += p[i]; return t; }
int d1(void) { int a[4] = { 0 }; return sum(a, 5); } //!
int d2(void) { int a[4] = { 0 }; return total(a, 5); } //!
