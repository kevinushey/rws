/* A resolved key has to cover the whole block, including one filled
   by a helper returning an offset into an earlier column. */
typedef struct keys {
  size_t count;
  const uint16_t* first RWS_HAS(count);
  const uint16_t* second RWS_HAS(count);
} keys;

RWS_TAKES(values, n) RWS_REQUIRES(start <= n) RWS_RETURNS(n - start)
static const uint16_t* suffix(const uint16_t* values, size_t n, size_t start)
{
  return values + start;
}

RWS_TAKES(values, n) RWS_REQUIRES(k->count == n)
void resolve(keys* k, const uint16_t* values, size_t n)
{
  k->first = suffix(values, n, 0);
  if (n)
    k->second = suffix(values, n, 1); //!
}

RWS_REQUIRES(i < k->count)
int difference(const keys* k, size_t i)
{
  return k->first[i] - k->second[i];
}

RWS_REQUIRES(i <= k->count)
int past(const keys* k, size_t i)
{
  return k->first[i]; //!
}
