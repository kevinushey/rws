#include <stdarg.h>
RWS_REQUIRES(class < 4) RWS_TAKES(format, 3) void raise(unsigned class, const char* format, ...) { va_list a; va_start(a, format); sink((void*) format); va_end(a); }
void v1(const char* what) { raise(3, "%s", what); }
void v2(const char* what) { raise(4, "%s", what); } //!
void v3(const char* what, unsigned long n) { raise(3, "%s %lu %lu", what, n, n + 5); }
void v4(unsigned c, const char* what, unsigned long n) { raise(c, "%s %lu %lu", what, n, 2ul); } //!
void v5(const char* what, unsigned long n) { raise(3, "%s" + 1, what, n, n + 5); } //!
