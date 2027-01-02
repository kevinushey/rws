/* A signature from the skipped wrapper cannot justify a length. */
uint8_t* unchecked(size_t bytes)
{
  return malloc(1);
}
