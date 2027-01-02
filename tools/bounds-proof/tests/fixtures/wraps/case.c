static const double scales[23] = { 0 };
RWS_REQUIRES(p + 22 <= 44) static double at_scale(int p) { return scales[p]; }
double below(unsigned char s) { if (s >= 45) return 0; return at_scale((int) s - 22); } //!
double above(unsigned char s) { if (s >= 23) return 0; return at_scale((int) s); }

RWS_TAKES(p, n * width) int each(const uint8_t* p, size_t n, size_t width) { return n && width ? p[0] : 0; }
RWS_TAKES(p, 16) int product(const uint8_t* p, size_t n, size_t width) { return n * width == 16 ? each(p, n, width) : 0; } //!
RWS_TAKES(p, 16) int small(const uint8_t* p, size_t n, size_t width) { return n <= 4 && width == 4 ? each(p, n, width) : 0; }
RWS_TAKES(p, n << by) int shifted(const uint8_t* p, size_t n, unsigned by) { return n ? p[0] : 0; }
RWS_TAKES(p, 16) int far(const uint8_t* p, size_t n, unsigned by) { return n << by == 16 ? shifted(p, n, by) : 0; } //!
RWS_TAKES(p, 16) int near(const uint8_t* p, size_t n, unsigned by) { return n <= 2 && by == 3 ? shifted(p, n, by) : 0; }
RWS_TAKES(p, n + more) int both(const uint8_t* p, size_t n, size_t more) { return n ? p[n - 1] : 0; }
RWS_TAKES(p, 16) int sum(const uint8_t* p, size_t n, size_t more) { return n + more == 16 ? both(p, n, more) : 0; } //!
RWS_TAKES(p, 16) int parts(const uint8_t* p, size_t n, size_t more) { return n <= 8 && more <= 8 ? both(p, n, more) : 0; }

RWS_RETURNS(n * 8) uint8_t* wide(size_t n) { return malloc(n * 8); } //!
RWS_RETURNS(n * 8) uint8_t* narrow(size_t n) { return n < 1000 ? malloc(n * 8) : NULL; }
RWS_ENSURES(result == n * 8) size_t bytes(size_t n) { return n * 8; } //!
RWS_REQUIRES(n < 1000) RWS_ENSURES(result == n * 8) size_t few(size_t n) { return n * 8; }

typedef struct rows { size_t n; size_t room RWS_AT_MOST(n * 2); uint8_t* at RWS_HAS(n * 8); } rows;
void fill(rows* r, size_t n) { uint8_t* at = malloc(n * 8); r->n = n; r->at = at; r->room = 0; } //!
void some(rows* r, size_t n) { if (n > 1000) return; uint8_t* at = malloc(n * 8); r->n = n; r->at = at; r->room = 0; }
void more(rows* r, size_t n) { if (r->at) return; r->room = 0; r->n = n; r->room = n * 2; } //!
void less(rows* r, size_t n) { if (r->at || n > 1000) return; r->room = 0; r->n = n; r->room = n * 2; }

RWS_TAKES(p, n) RWS_REQUIRES(all == 0 || n >= all + 8) int either(const uint8_t* p, size_t n, size_t all) { return all ? p[7] : 0; }
RWS_TAKES(p, 4) int none(const uint8_t* p, size_t all) { return all == 0 ? either(p, 4, all) : 0; }
RWS_TAKES(p, 4) int most(const uint8_t* p, size_t all) { return all == 0 || all >= (size_t) -8 ? either(p, 4, all) : 0; } //!
RWS_TAKES(p, all ? all * 8 : 1) int chosen(const uint8_t* p, size_t all) { return p[0]; }
RWS_TAKES(p, 16) int first(const uint8_t* p, size_t all) { return all == 0 || all == 2 ? chosen(p, all) : 0; }
RWS_TAKES(p, 16) int second(const uint8_t* p, size_t all) { return all == 0 || all * 8 == 16 ? chosen(p, all) : 0; } //!

RWS_TAKES(p, n) RWS_REQUIRES(rows > 0 && n == rows * (n / rows)) int whole(const uint8_t* p, size_t n, size_t rows) { return n ? p[0] : 0; }
RWS_TAKES(p, n) int divided(const uint8_t* p, size_t n, size_t rows) { return rows > 0 && n % rows == 0 ? whole(p, n, rows) : 0; }
RWS_TAKES(p, n) int uneven(const uint8_t* p, size_t n, size_t rows) { return rows > 0 ? whole(p, n, rows) : 0; } //!
