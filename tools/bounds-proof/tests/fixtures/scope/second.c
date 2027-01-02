
static __attribute__((noinline)) unsigned reset(const unsigned* p) { return *p; }
unsigned read_value(const unsigned* p) { return reset(p); }
static unsigned scale(unsigned n) { return 2 * n; }
unsigned two(void) { return scale(2); }
extern unsigned shared(unsigned n);
unsigned three(void) { return shared(3); }
unsigned four(void) { return shared(4); } //!
