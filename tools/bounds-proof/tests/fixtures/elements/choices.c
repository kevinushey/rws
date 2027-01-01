void optional_row(bool want, size_t i)
{
  uint32_t ids[16];
  RWS_EACH_BELOW(ids, 5);
  for (size_t j = 0; j < 16; j++)
    ids[j] = 0;
  uint32_t* p = want ? ids : NULL;
  if (p && i < 16) {
    RWS_BOUND(p[i] < 5);
    p[i] = 5; //!
  }
}

void mixed_rows(bool left)
{
  uint32_t a[3], b[3];
  RWS_EACH_BELOW(a, 4);
  RWS_EACH_BELOW(b, 5);
  a[0] = 1;
  b[0] = 4;
  uint32_t* p = left ? a : b;
  RWS_BOUND(p[0] < 4); //!
  p[0] = 4; //!
}
