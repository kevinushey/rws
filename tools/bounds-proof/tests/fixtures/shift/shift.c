void varint(uint64_t n)
{
  uint8_t bytes[10];
  size_t i = 0;
  while (n >= 128) {
    bytes[i++] = (uint8_t) (n | 128);
    n >>= 7;
  }
  bytes[i] = (uint8_t) n;
  sink(bytes);
}

void short_varint(uint64_t n)
{
  uint8_t bytes[9];
  size_t i = 0;
  while (n >= 128) {
    bytes[i++] = (uint8_t) (n | 128);
    n >>= 7;
  }
  bytes[i] = (uint8_t) n; //!
  sink(bytes);
}

void no_stop(uint32_t n, size_t count)
{
  uint8_t bytes[4];
  size_t i = 0;
  while (i < count) {
    bytes[i++] = (uint8_t) n; //!
    n >>= 8;
  }
  sink(bytes);
}

void variable_step(uint32_t n, unsigned step)
{
  uint8_t bytes[4];
  size_t i = 0;
  while (n) {
    bytes[i++] = (uint8_t) n; //!
    n >>= step;
  }
  sink(bytes);
}

void restart(uint32_t n, unsigned again)
{
  uint8_t bytes[4];
  size_t i = 0;
  while (n) {
    bytes[i++] = (uint8_t) n; //!
    if (again) {
      n = UINT32_MAX;
      again--;
    } else {
      n >>= 8;
    }
  }
  sink(bytes);
}
