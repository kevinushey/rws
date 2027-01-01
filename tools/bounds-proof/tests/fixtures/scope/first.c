
typedef struct counter { unsigned used RWS_AT_MOST(8); } counter;
static __attribute__((noinline)) void reset(counter* p) { p->used = 0; }
void changed(counter* p) { if (p->used == 1) { reset(p); RWS_BOUND(p->used == 1); } } //!
RWS_REQUIRES(n == 1) static unsigned scale(unsigned n) { return n; }
unsigned one(void) { return scale(1); }
unsigned wrong(void) { return scale(2); } //!
RWS_REQUIRES(n == 3) unsigned shared(unsigned n) { return n; }
