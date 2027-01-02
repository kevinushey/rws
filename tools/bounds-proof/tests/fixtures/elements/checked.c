RWS_TAKES(ids, end) RWS_TAKES_RANGE(ids, 1, n) RWS_TAKES(out, n)
static void use(const uint32_t* ids, size_t end, uint8_t* out, size_t n)
{
  for (size_t i = 0; i < end; i++)
    out[ids[i] - 1] = 1;
}

RWS_TAKES(ids, length) RWS_CHECKS_RANGE(ids, 1, 32) RWS_TAKES(out, 32)
void batch(const uint32_t* ids, size_t length, uint8_t* out)
{
  bool valid = true;
  for (size_t i = 0; i < length; i++) {
    valid &= ids[i] - 1 < 32;
    RWS_CHECKED_AT(ids, i, valid);
  }
  if (valid) {
    use(ids, length, out, 32);
    use(ids, length / 2, out, 32);
  }
}

RWS_TAKES(ids, 2) RWS_CHECKS_RANGE(ids, 1, 32) RWS_TAKES(out, 32)
void partial(const uint32_t* ids, uint8_t* out)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  use(ids, 1, out, 32);
  use(ids, 2, out, 32); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32) RWS_TAKES(out, 32)
void weak(const uint32_t* ids, uint8_t* out)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  use(ids, 1, out, 31); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32)
void includes_zero(const uint32_t* ids)
{
  if (ids[0] <= 32)
    RWS_CHECKED_AT(ids, 0, true); //!
}

RWS_TAKES(ids, 2) RWS_CHECKS_RANGE(ids, 1, 32)
void skipped(const uint32_t* ids)
{
  RWS_CHECKED_AT(ids, 1, ids[1] - 1 < 32); //!
}

RWS_TAKES(ids, 2) RWS_CHECKS_RANGE(ids, 1, 32)
void reset(const uint32_t* ids)
{
  RWS_CHECKED_AT(ids, 0, ids[0] - 1 < 32);
  RWS_CHECKED_AT(ids, 1, ids[1] - 1 < 32); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32) RWS_TAKES(out, 32)
void ignored(const uint32_t* ids, uint8_t* out)
{
  RWS_CHECKED_AT(ids, 0, ids[0] - 1 < 32);
  use(ids, 1, out, 32); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32)
void overwrite(const uint32_t* ids)
{
  uint32_t* alias = (uint32_t*) ids;
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  alias[0] = 33; //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32)
void zero(const uint32_t* ids)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  memset((uint32_t*) ids, 0, sizeof(*ids)); //!
}

RWS_TAKES(ids, 2) RWS_CHECKS_RANGE(ids, 1, 32) RWS_TAKES(out, 32)
void moved(const uint32_t* ids, uint8_t* out)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  use(ids + 1, 1, out, 32); //!
}

RWS_TAKES(ids, 1) RWS_TAKES_RANGE(ids, 1, 32)
uint32_t past_end(const uint32_t* ids)
{
  return ids[1]; //!
}

RWS_TAKES(ids, 1) RWS_TAKES_RANGE(ids, 1, 32)
uint32_t before_start(const uint32_t* ids)
{
  return ids[-1]; //!
}

RWS_TAKES(ids, 2) RWS_TAKES_RANGE(ids, 1, 32)
uint32_t byte_offset(const uint32_t* ids)
{
  return *(const uint32_t*) ((const uint8_t*) ids + 1); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32) RWS_TAKES(out, 32)
void wrong_array(const uint32_t* ids, const uint32_t* other, uint8_t* out)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  use(other, 1, out, 32); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 0, 32) RWS_TAKES(out, 32)
void different_base(const uint32_t* ids, uint8_t* out)
{
  if (ids[0] >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  use(ids, 1, out, 32); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 999)
void large_range(const uint8_t* ids)
{
  RWS_CHECKED_AT(ids, 0, true); //!
}

RWS_TAKES(ids, 8) RWS_CHECKS_RANGE(ids, 1, 32)
void overlap(const uint32_t* ids)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  use(ids, 1, (uint8_t*) ids, 32); //!
}

RWS_TAKES(ids, 1) RWS_CHECKS_RANGE(ids, 1, 32)
void past_length(const uint32_t* ids)
{
  if (ids[0] - 1 >= 32) return;
  RWS_CHECKED_AT(ids, 0, true);
  RWS_CHECKED_AT(ids, 1, false); //!
}

RWS_TAKES(ids, 2) RWS_CHECKS_RANGE(ids, 1, 32)
void shifted_check(const uint32_t* ids)
{
  if (ids[1] - 1 >= 32) return;
  RWS_CHECKED_AT(ids + 1, 0, true); //!
}

RWS_TAKES(ids, length) RWS_TAKES_RANGE(ids, 0, n) RWS_TAKES(out, n)
static void gather(const uint32_t* ids, size_t length, uint8_t* out, size_t n)
{
  for (size_t i = 0; i < length; i++)
    out[ids[i]] = 1;
}

RWS_TAKES(ids, 2) RWS_TAKES_RANGE(ids, 0, 32) RWS_TAKES(out, 32)
void forward(const uint32_t* ids, uint8_t* out)
{
  gather(ids, 1, out, 32);
  gather(ids, 2, out, 32);
  gather(ids, 3, out, 32); //!
}

RWS_TAKES(ids, 2) RWS_TAKES_RANGE(ids, 0, 32) RWS_TAKES(out, 32)
void shifted_forward(const uint32_t* ids, uint8_t* out)
{
  gather(ids + 1, 1, out, 32); //!
}

RWS_TAKES(ids, 2) RWS_TAKES_RANGE(ids, 0, 32) RWS_TAKES(out, 32)
void tighter(const uint32_t* ids, uint8_t* out)
{
  gather(ids, 2, out, 31); //!
}

RWS_TAKES(ids, 2) RWS_TAKES_RANGE(ids, 0, 32) RWS_TAKES(out, 32)
void changed_base(const uint32_t* ids, uint8_t* out)
{
  use(ids, 2, out, 32); //!
}

RWS_TAKES(ids, 2) RWS_TAKES_BELOW(ids, 32) RWS_TAKES(out, 32)
void below(const uint32_t* ids, uint8_t* out)
{
  gather(ids, 1, out, 32);
  gather(ids + 1, 1, out, 32);
  gather(ids, 2, out, 31); //!
}

RWS_TAKES(ids, 2) RWS_TAKES_BELOW(ids, 32) RWS_TAKES(out, 32)
void not_one_based(const uint32_t* ids, uint8_t* out)
{
  use(ids, 2, out, 32); //!
}

RWS_TAKES(ids, 4) RWS_TAKES_BELOW(ids, 32) RWS_TAKES(out, 32)
void different_width(const uint16_t* ids, uint8_t* out)
{
  gather((const uint32_t*) ids, 2, out, 32); //!
}
