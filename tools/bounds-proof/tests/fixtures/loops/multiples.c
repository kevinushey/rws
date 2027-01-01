/* A count of bytes that goes up by four, and back to zero at the end
   of the block: it is a multiple of four, and so is never between the
   last place for four bytes and the end. */
RWS_TAKES(block, 4096) RWS_TAKES(flags, n)
void fill(uint8_t* block, const uint8_t* flags, size_t n)
{
  size_t used = 0;
  for (size_t i = 0; i < n; i++) {
    if (flags[i]) {
      memset(block + used, 0, 4);
      used += 4;
    }
    if (used == 4096)
      used = 0;
  }
}

/* A count that goes up by three passes the end without being it. */
RWS_TAKES(block, 4096) RWS_TAKES(flags, n)
void fill_threes(uint8_t* block, const uint8_t* flags, size_t n)
{
  size_t used = 0;
  for (size_t i = 0; i < n; i++) {
    if (flags[i]) {
      memset(block + used, 0, 3); //!
      used += 3;
    }
    if (used == 4096)
      used = 0;
  }
}

/* As does one that starts between two multiples. */
RWS_TAKES(block, 4096) RWS_TAKES(flags, n)
void fill_from_two(uint8_t* block, const uint8_t* flags, size_t n)
{
  size_t used = 2;
  for (size_t i = 0; i < n; i++) {
    if (flags[i]) {
      memset(block + used, 0, 4); //!
      used += 4;
    }
    if (used == 4096)
      used = 0;
  }
}

/* And one that is sometimes set back to what is not a multiple. */
RWS_TAKES(block, 4096) RWS_TAKES(flags, n)
void fill_from_flag(uint8_t* block, const uint8_t* flags, size_t n)
{
  size_t used = 0;
  for (size_t i = 0; i < n; i++) {
    if (flags[i]) {
      memset(block + used, 0, 4); //!
      used += 4;
    }
    if (used == 4096)
      used = flags[i];
  }
}

/* The end is not a multiple of eight, so a count by eights passes it. */
RWS_TAKES(block, 4092) RWS_TAKES(flags, n)
void fill_eights(uint8_t* block, const uint8_t* flags, size_t n)
{
  size_t used = 0;
  for (size_t i = 0; i < n; i++) {
    if (flags[i]) {
      memset(block + used, 0, 8); //!
      used += 8;
    }
    if (used == 4092)
      used = 0;
  }
}
