/* A count that the loop stops at. Clang tests the count that the loop
   goes on with, together with the index, where the loop turns back. */
RWS_TAKES(data, n) RWS_TAKES(found, limit) RWS_RETURNS_AT_MOST(limit)
unsigned pick(const double* data, long n, const double** found, unsigned limit)
{
  unsigned count = 0;
  for (long i = 0; i < n && count < limit; i++) {
    if (data[i] == 0)
      continue;

    found[count++] = data + i;
  }
  return count;
}

/* The loop stops one later than the array has room for. */
RWS_TAKES(data, n) RWS_TAKES(found, limit) RWS_RETURNS_AT_MOST(limit)
unsigned pick_one_more(const double* data, long n, const double** found, unsigned limit)
{
  unsigned count = 0;
  for (long i = 0; i < n && count <= limit; i++) {
    if (data[i] == 0)
      continue;

    found[count++] = data + i; //!
  }
  return count;
}

/* The count can go up by two. */
RWS_TAKES(data, n) RWS_TAKES(found, limit) RWS_RETURNS_AT_MOST(limit)
unsigned pick_pairs(const double* data, long n, const double** found, unsigned limit)
{
  unsigned count = 0;
  for (long i = 0; i < n && count < limit; i++) {
    if (data[i] == 0)
      continue;

    found[count++] = data + i;
    if (data[i] < 0)
      found[count++] = data + i; //!
  }
  return count;
}
