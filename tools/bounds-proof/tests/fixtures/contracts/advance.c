RWS_TAKES(p, n) RWS_ADVANCES_AT_MOST(p, n)
__attribute__((noinline)) uint8_t* emit_bytes(uint8_t* p, size_t n)
{
  return p + n;
}

RWS_TAKES(p, n)
void append_bytes(uint8_t* p, size_t n)
{
  uint8_t* end = emit_bytes(p, n);
  RWS_BOUND((size_t) (end - p) <= n);
  RWS_BOUND((size_t) (end - p) < n); //!
}

RWS_TAKES(p, 1) RWS_ADVANCES_AT_MOST(p, 3)
uint32_t* wrong_units(uint32_t* p)
{
  return p + 1; //!
}

RWS_ADVANCES_AT_MOST(p, 1)
uint8_t* backwards(uint8_t* p)
{
  return p - 1; //!
}
