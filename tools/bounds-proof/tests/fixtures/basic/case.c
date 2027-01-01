
typedef struct buf { size_t n; double* data RWS_HAS(n); uint8_t fixed[16]; unsigned bits RWS_AT_MOST(16); } buf;
double ok1(const buf* b) { double t = 0; for (size_t i = 0; i < b->n; i++) t += b->data[i]; return t; }
double bad1(const buf* b) { double t = 0; for (size_t i = 0; i <= b->n; i++) t += b->data[i]; return t; } //!
int ok2(buf* b, unsigned i) { return i < 16 ? b->fixed[i] : 0; }
int bad2(buf* b, unsigned i) { return i <= 16 ? b->fixed[i] : 0; } //!
int bad3(buf* b, int i) { return i < 16 ? b->fixed[i] : 0; } //!
int ok3(const buf* b) { int t = 0; for (unsigned i = 0; i < b->bits; i++) t += b->fixed[i]; return t; }
void ok4(size_t n) { char* p = malloc(n); if (p && n > 3) p[3] = 1; free(p); }
void bad4(size_t n) { char* p = malloc(n); if (p) p[3] = 1; free(p); } //!
static void fill(char* p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = 0; }
void ok5(void) { char a[32]; fill(a, sizeof(a)); sink(a); }
static void over(char* p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = 0; } //!
void bad5(void) { char a[32]; over(a, 33); sink(a); }
void ok6(void) { char a[32]; memset(a, 0, sizeof(a)); memcpy(a + 8, a, 8); sink(a); }
void bad6(size_t n) { char a[32]; if (n > 32) return; memset(a + 1, 0, n); sink(a); } //!
void bad7(const char* p) { sink((void*) (size_t) p[1]); } //!
static const int table[4] = { 1, 2, 3, 4 };
int ok8(unsigned i) { return table[i & 3]; }
int bad8(unsigned i) { return table[i & 7]; } //!
int ok9(buf* b) { return b->fixed[0]; }
int bad9(buf* b, size_t i) { return b[i].fixed[0]; } //!
int bad10(void) { int a[4] = { 0 }; int* p = a; for (int i = 0; i < 5; i++) p++; return *p; } //!
int ok11(const uint8_t* p, unsigned k) { uint8_t a[8]; if (k >= 8) return 0; memset(a, 1, 8); return a[k]; }
RWS_TAKES(p, n) int ok12(const int* p, size_t n) { int t = 0; for (size_t i = 0; i < n; i++) t += p[i]; return t; }
RWS_TAKES(p, n) int bad12(const int* p, size_t n) { return p[n]; } //!
int bad13(int i) { int a[4] = { 0 }; if (i > 3) return 0; return a[i]; } //!
int bad14(const buf* b, size_t i) { if (i + 1 > b->n) return 0; return (int) b->data[i]; } //!
