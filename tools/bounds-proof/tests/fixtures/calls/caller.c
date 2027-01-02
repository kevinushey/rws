int sum(const int* p, size_t n);
RWS_TAKES(p, n) int total(const int* p, size_t n);
int b1(void) { int a[4] = { 0 }; return sum(a, 4) + total(a, 4); }
int b2(void) { int a[4] = { 0 }; return sum(a, 5); } //!
int b3(void) { int a[4] = { 0 }; return total(a, 5); } //!
