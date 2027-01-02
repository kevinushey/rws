extern void* Rf_allocVector(int, size_t);
extern void* Rf_protect(void*);
extern uint8_t* RAW(void*);
extern double* REAL(void*);

void raw_result(size_t n)
{
  if (n > SIZE_MAX - 8)
    return;
  void* bytes = Rf_allocVector(24, n + 8);
  memset(RAW(bytes) + n, 0, 8);
  RAW(bytes)[n + 8] = 0; //!
}

void wrapped_result(size_t n)
{
  void* bytes = Rf_allocVector(24, n + 8);
  memset(RAW(bytes) + n, 0, 8); //!
}

void protected_result(size_t n)
{
  void* x = Rf_protect(Rf_allocVector(14, n));
  if (n)
    REAL(x)[n - 1] = 0;
  REAL(x)[n] = 0; //!
}

void unknown_result(int type, size_t n)
{
  void* x = Rf_allocVector(type, n);
  memset(RAW(x), 0, n); //!
}

void checked_result(int type, size_t n)
{
  void* x = Rf_allocVector(type, n);
  if (type == 24) {
    memset(RAW(x), 0, n);
    RAW(x)[n] = 0; //!
  }
}

extern int* INTEGER(void*);

void numeric_result(bool real, size_t n)
{
  void* x = Rf_allocVector(real ? 14 : 13, n);
  if (real) {
    if (n)
      REAL(x)[n - 1] = 1;
    REAL(x)[n] = 0; //!
  } else {
    if (n)
      INTEGER(x)[n - 1] = 1;
    INTEGER(x)[n] = 0; //!
  }
}

void mixed_result(bool raw, size_t n)
{
  void* x = Rf_allocVector(raw ? 24 : 0, n);
  memset(RAW(x), 0, n); //!
}
