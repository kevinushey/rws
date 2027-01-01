typedef struct entry {
  unsigned width;
  unsigned packed;
} entry;

/* More than 64 entries keep Clang from replacing the two lookups
   with separate bit masks before the prover sees the relation. */
static const entry formats[] = {
  { 1, 0 }, { 4, 1 }, { 8, 1 }, [64] = { 4, 0 }
};

#define COUNT (sizeof(formats) / sizeof(formats[0]))

void packed(unsigned i, size_t n, unsigned bits)
{
  if (i >= COUNT || n > 262144 || bits > 32)
    return;
  RWS_TABLE_BOUND(formats, i, packed == 0 || width >= 4);
  if (formats[i].packed) {
    size_t count = n / formats[i].width;
    RWS_BOUND((count * bits + 7) / 8 <= n);
    RWS_BOUND((count * bits + 8) / 8 <= n); //!
  }
}

void bad_row(unsigned i)
{
  if (i < COUNT)
    RWS_TABLE_BOUND(formats, i, packed == 0 || width >= 8); //!
}

void bad_index(unsigned i)
{
  RWS_TABLE_BOUND(formats, i, packed == 0 || width >= 4); //!
}
