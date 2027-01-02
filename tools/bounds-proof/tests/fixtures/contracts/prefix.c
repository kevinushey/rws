RWS_TRUSTED_PREFIX(data, 8, "the allocation starts with two words")
RWS_TAKES(data, 2)
void with_header(uint32_t* data, uint32_t x)
{
  data[-2] = x;
  data[1] = x;
  if (x)
    data[-3] = x; //!
  else
    data[2] = x; //!
}

RWS_TAKES(data, 2)
void without_header(uint32_t* data, uint32_t x)
{
  data[-1] = x; //!
}
