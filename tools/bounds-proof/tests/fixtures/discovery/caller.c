void fill(uint8_t* dest, size_t n);

void different_source(void)
{
  uint8_t buffer[4];
  fill(buffer, 4);
  fill(buffer, 5);
}
