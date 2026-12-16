/* An 8 x 8 matrix, one byte per row. Exchange groups of one, two
   and four bits across the diagonal. The transpose is its own inverse. */
static inline uint64_t transpose8(uint64_t x)
{
  uint64_t t = (x ^ (x >> 7)) & UINT64_C(0x00aa00aa00aa00aa);
  x ^= t ^ (t << 7);
  t = (x ^ (x >> 14)) & UINT64_C(0x0000cccc0000cccc);
  x ^= t ^ (t << 14);
  t = (x ^ (x >> 28)) & UINT64_C(0x00000000f0f0f0f0);
  return x ^ t ^ (t << 28);
}

/* Work within each byte plane. Keep up to seven trailing values
   there verbatim so even a partial block has exactly n filtered bytes. */
static inline void transpose_planes(
  const uint8_t* restrict source,
  uint8_t* restrict dest,
  size_t n,
  unsigned width,
  bool reverse
) {
  size_t plane = n / width;
  size_t groups = plane / 8;
  for (size_t offset = 0; offset < n; offset += plane) {
    for (size_t i = 0; i < groups; i++) {
      uint64_t x;
      if (reverse) {
        x = 0;
        for (unsigned j = 0; j < 8; j++)
          x |= (uint64_t) source[offset + j * groups + i] << (8 * j);
        x = transpose8(x);
        memcpy(dest + offset + i * 8, &x, 8);
      } else {
        memcpy(&x, source + offset + i * 8, 8);
        x = transpose8(x);
        for (unsigned j = 0; j < 8; j++)
          dest[offset + j * groups + i] = (uint8_t) (x >> (8 * j));
      }
    }
    size_t tail = offset + 8 * groups;
    memcpy(dest + tail, source + tail, plane % 8);
  }
}
