typedef struct epochs {
  uint32_t base;
  uint32_t ids[32] RWS_IDS_BELOW(base, 8);
} epochs;

void restart_ids(epochs* t)
{
  if (t->base > UINT32_MAX - 16) {
    memset(t->ids, 0, sizeof(t->ids));
    t->base = 1;
  } else {
    t->base += 8;
  }
}

void retain_id(epochs* t, unsigned i, uint32_t k)
{
  if (i >= 32 || k >= 8 || t->base > UINT32_MAX - 8)
    return;
  if (t->ids[i] < t->base)
    t->ids[i] = t->base + k;
  RWS_BOUND(t->ids[i] >= t->base);
  RWS_BOUND(t->ids[i] - t->base < 8);
  RWS_BOUND(t->ids[i] - t->base < 7); //!
}

void oversized_id(epochs* t)
{
  t->ids[0] = t->base + 8; //!
}

void wrapped_base(epochs* t)
{
  t->base += 8; //!
}

void missed_entry(epochs* t)
{
  memset(t->ids, 0, sizeof(t->ids) - sizeof(uint32_t));
  t->base = 1; //!
}

void wrong_table(epochs* t, epochs* other)
{
  memset(other->ids, 0, sizeof(other->ids));
  t->base = 1; //!
}

void old_pointer(epochs* t)
{
  uint32_t* saved = t->ids;
  memset(t->ids, 0, sizeof(t->ids));
  t->base = 1;
  saved[0] = 9; //!
}
