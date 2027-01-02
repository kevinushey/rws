typedef struct search { size_t first; size_t n; size_t k RWS_AT_MOST(n); size_t j RWS_AT_MOST(k); double* t RWS_HAS(n); unsigned bits RWS_WHERE(bits <= 32); size_t plain; } search;
double far(const search* s) { return s->plain; }
