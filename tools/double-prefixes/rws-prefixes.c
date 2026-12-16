/* Temporary compact-mode experiment for #273. */
#include "rws-internal.h"

enum { SAMPLE = 1024, MAX_BITS = 6, LIMIT = (1 << MAX_BITS) - 1 };

static uint64_t pattern(const uint8_t* p)
{
  uint64_t x;
  memcpy(&x, p, 8);
  return x;
}

/* One radix sort groups equal prefixes at every width. */
static void sample_patterns(uint32_t* sample, unsigned k, const uint8_t* data, size_t rows)
{
  uint32_t work[SAMPLE];
  for (size_t i = 0; i < k; i++)
    sample[i] = (uint32_t) (pattern(data + 8 * (i * rows / k)) >> 32);

  for (unsigned shift = 0; shift < 32; shift += 8) {
    uint16_t offsets[256] = { 0 };
    for (unsigned i = 0; i < k; i++)
      offsets[(sample[i] >> shift) & 255]++;
    unsigned at = 0;
    for (unsigned i = 0; i < 256; i++) {
      unsigned n = offsets[i];
      offsets[i] = at;
      at += n;
    }
    for (unsigned i = 0; i < k; i++)
      work[offsets[(sample[i] >> shift) & 255]++] = sample[i];
    memcpy(sample, work, k * 4);
  }
}

typedef struct {
  size_t size;
  unsigned width, bits;
  uint32_t entries[LIMIT];
} plan;

/* Two parameters, 32-bit dictionary entries, packed index/suffix
   pairs, then packed exceptions. Each bit stream has eight bytes
   of padding for unaligned loads and stores. */
static size_t body_size(size_t rows, unsigned width, unsigned bits)
{
  return 2 + 4 * ((1u << bits) - 1) + (rows * (64 - width + bits) + 7) / 8 + 16;
}

/* Group runs by frequency and try the first 1, 3, ..., 63 entries.
   Code zero escapes to one verbatim prefix after the pairs. */
static void consider(plan* best, const uint32_t* sample, unsigned k, size_t rows, unsigned width)
{
  uint16_t head[SAMPLE + 1] = { 0 }, next[SAMPLE];
  unsigned shift = 32 - width;
  for (unsigned i = 0; i < k;) {
    unsigned j = i + 1;
    while (j < k && (sample[j] >> shift) == (sample[i] >> shift))
      j++;
    next[i] = head[j - i];
    head[j - i] = i + 1;
    i = j;
  }

  uint32_t entries[LIMIT] = { 0 };
  unsigned count = 0, misses = k, freq = k;
  for (unsigned bits = 1; bits <= MAX_BITS && width - bits >= 7; bits++) {
    unsigned capacity = (1u << bits) - 1;
    while (count < capacity && misses) {
      while (!head[freq])
        freq--;
      unsigned i = head[freq] - 1;
      head[freq] = next[i];
      entries[count++] = sample[i] >> shift;
      misses -= freq;
    }
    size_t exceptions = (misses * rows * width + 8 * k - 1) / (8 * k);
    size_t size = body_size(rows, width, bits) + exceptions;
    if (size < best->size) {
      best->size = size;
      best->width = width;
      best->bits = bits;
      memcpy(best->entries, entries, sizeof(entries));
    }
    if (!misses)
      break;
  }
}

static unsigned hash(uint32_t prefix)
{
  return (prefix * UINT32_C(2654435761)) >> 24;
}

typedef struct {
  uint8_t* data;
  size_t bit;
  uint64_t carry;
} stream;

/* At most 57 bits, plus the preceding partial byte. */
static void put(stream* s, uint64_t value, unsigned width)
{
  unsigned offset = (unsigned) (s->bit % 8);
  uint64_t word = s->carry | (value << offset);
  memcpy(s->data + s->bit / 8, &word, 8);
  unsigned used = offset + width;
  s->carry = used == 64 ? 0 : word >> (used & ~7u);
  s->bit += width;
}

size_t rws_encode_prefixes(const uint8_t* data, size_t n, uint8_t* dest, int split, size_t limit)
{
  size_t rows = n / 8;
  uint32_t sample[SAMPLE];
  unsigned k = split == 2 ? 256 : SAMPLE;
  sample_patterns(sample, k, data, rows);
  plan p = { .size = limit };
  for (int w = 12; w <= 32; w++)
    if (split == 1 || split == 2 || split == w)
      consider(&p, sample, k, rows, w);
  if (!p.width)
    return 0;

  unsigned count = (1u << p.bits) - 1;
  uint8_t table[256] = { 0 };
  for (unsigned i = 0; i < count; i++) {
    unsigned h = hash(p.entries[i]);
    while (table[h])
      h = (h + 1) & 255;
    table[h] = i + 1;
  }
  dest[0] = p.width;
  dest[1] = p.bits;
  memcpy(dest + 2, p.entries, count * 4);
  stream packed = { .data = dest + 2 + count * 4 };
  size_t bytes = body_size(rows, p.width, p.bits);
  stream exceptions = { .data = dest + bytes - 8 };
  memset(dest + bytes - 16, 0, 8);
  unsigned low = 64 - p.width;
  uint64_t mask = (UINT64_C(1) << low) - 1;
  for (size_t i = 0; i < rows; i++) {
    uint64_t x = pattern(data + i * 8);
    uint32_t key = (uint32_t) (x >> low);
    unsigned h = hash(key);
    while (table[h] && p.entries[table[h] - 1] != key)
      h = (h + 1) & 255;
    if (!table[h]) {
      if (bytes + (exceptions.bit + p.width + 7) / 8 >= limit)
        return 0;
      put(&exceptions, key, p.width);
    }
    uint64_t pair = (x & mask) | ((uint64_t) table[h] << low);
    put(&packed, pair, low + p.bits);
  }
  bytes += (exceptions.bit + 7) / 8;
  memset(dest + bytes - 8, 0, 8);
  return bytes;
}

void rws_decode_prefixes(const uint8_t* data, size_t bytes, size_t n, uint8_t* dest)
{
  if (bytes < 2)
    rws_corrupt("missing prefix header");
  unsigned width = data[0], bits = data[1];
  if (width < 12 || width > 32 || !bits || bits > MAX_BITS || width - bits < 7)
    rws_corrupt("invalid prefix widths");
  size_t rows = n / 8, at = body_size(rows, width, bits);
  if (at > bytes)
    rws_corrupt("short prefix block");

  unsigned count = (1u << bits) - 1;
  uint32_t entries[LIMIT];
  memcpy(entries, data + 2, 4 * count);
  const uint8_t* packed = data + 2 + 4 * count;
  const uint8_t* exceptions = data + at - 8;
  size_t used = 0;
  unsigned low = 64 - width;
  uint64_t mask = (UINT64_C(1) << low) - 1;
  for (size_t i = 0, bit = 0; i < rows; i++, bit += low + bits) {
    uint64_t pair = pattern(packed + bit / 8) >> (bit % 8);
    unsigned id = (unsigned) (pair >> low) & count;
    uint32_t prefix;
    if (id) {
      prefix = entries[id - 1];
    } else {
      if (at + (used + width + 7) / 8 > bytes)
        rws_corrupt("missing prefix exception");
      prefix = (uint32_t) (pattern(exceptions + used / 8) >> (used % 8));
      prefix &= UINT32_MAX >> (32 - width);
      used += width;
    }
    if (prefix > (UINT32_MAX >> (32 - width)))
      rws_corrupt("invalid prefix");
    uint64_t x = ((uint64_t) prefix << low) | (pair & mask);
    memcpy(dest + 8 * i, &x, 8);
  }
  if (at + (used + 7) / 8 != bytes)
    rws_corrupt("extra prefix data");
}
