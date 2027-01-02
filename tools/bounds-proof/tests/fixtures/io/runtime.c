/* Some Clang versions lower the member index to a byte offset.
   The first two members share one pointer-sized slot. */
typedef struct rws_runtime {
  int version;
  int flags;
  void* (*r_Rf_allocVector)(int, size_t);
  uint8_t* (*r_RAW)(void*);
  uint8_t* (*other)(void*);
} rws_runtime;

extern rws_runtime rws_r;

void indirect_result(size_t n)
{
  void* bytes = rws_r.r_Rf_allocVector(24, n);
  memset(rws_r.r_RAW(bytes), 0, n);
  rws_r.r_RAW(bytes)[n] = 0; //!
}

void different_function(size_t n)
{
  void* bytes = rws_r.r_Rf_allocVector(24, n);
  memset(rws_r.other(bytes), 0, n); //!
}
