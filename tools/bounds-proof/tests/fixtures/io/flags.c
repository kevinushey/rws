/* A pointer or a Boolean can select which prefix is promised. */
RWS_TAKES(data, n)
RWS_REQUIRES(extra == 0 || n >= 2)
RWS_REQUIRES(tail == 0 || n >= 1)
void flags(uint8_t* data, size_t n, bool extra, const void* tail)
{
  if (extra)
    data[1] = 0;
  if (tail)
    data[0] = 0;
  if (n > 2)
    data[n] = 0; //!
}

void pass_flags(const void* tail)
{
  uint8_t bytes[2];
  flags(bytes, 0, false, NULL);
  flags(bytes, 1, false, tail);
  flags(bytes, 1, true, NULL); //!
}

void maybe_tail(const void* tail)
{
  uint8_t bytes[2];
  flags(bytes, 0, false, tail); //!
}

void maybe_extra(bool extra)
{
  uint8_t bytes[2];
  flags(bytes, 1, extra, NULL); //!
}

typedef struct optional_buffer {
  size_t size RWS_WHERE(data == 0 || size >= 2);
  uint8_t* data;
} optional_buffer;

void set_pointer(optional_buffer* b, uint8_t* p)
{
  b->data = NULL;
  b->data = p; //!
  if (b->size >= 2)
    b->data = p;
}
