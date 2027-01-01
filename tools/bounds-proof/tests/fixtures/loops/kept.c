/* A count of what was kept goes up by at most one each turn, and the
   offset by a step each turn: the fewest bytes a step can be say how
   many turns there are. */
RWS_TAKES(data, n) RWS_TAKES(kept, 32) RWS_REQUIRES(n <= 262144 && step >= 8192 && step <= 262144)
size_t keep(const uint8_t* data, size_t n, size_t step, uint8_t* kept)
{
  size_t count = 0;
  for (size_t offset = 0; offset < n; offset += step) {
    if (data[offset])
      kept[count++] = data[offset];
  }
  return count;
}

/* One more byte is one more turn. */
RWS_TAKES(data, n) RWS_TAKES(kept, 32) RWS_REQUIRES(n <= 262145 && step >= 8192 && step <= 262144)
size_t keep_one_more(const uint8_t* data, size_t n, size_t step, uint8_t* kept)
{
  size_t count = 0;
  for (size_t offset = 0; offset < n; offset += step) {
    if (data[offset])
      kept[count++] = data[offset]; //!
  }
  return count;
}

/* Shorter steps are more turns. */
RWS_TAKES(data, n) RWS_TAKES(kept, 32) RWS_REQUIRES(n <= 262144 && step >= 4096 && step <= 262144)
size_t keep_short_steps(const uint8_t* data, size_t n, size_t step, uint8_t* kept)
{
  size_t count = 0;
  for (size_t offset = 0; offset < n; offset += step) {
    if (data[offset])
      kept[count++] = data[offset]; //!
  }
  return count;
}

/* The count can go up by two in a turn. */
RWS_TAKES(data, n) RWS_TAKES(kept, 32) RWS_REQUIRES(n <= 262144 && step >= 8192 && step <= 262144)
size_t keep_twice(const uint8_t* data, size_t n, size_t step, uint8_t* kept)
{
  size_t count = 0;
  for (size_t offset = 0; offset < n; offset += step) {
    if (data[offset])
      kept[count++] = data[offset]; //!
    if (data[offset] > 1)
      kept[count++] = data[offset]; //!
  }
  return count;
}
