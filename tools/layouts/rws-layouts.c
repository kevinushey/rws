#include "rws-internal.h"

/* Token 0 copies a run verbatim. Other tokens name a dictionary slot.
   Its first occurrence also supplies the definition, in this order:
   list header, attribute length, field triples (tag, count, body size),
   and the exact serialized attributes. Every occurrence supplies the
   bodies. Numeric payloads already have a map and their own streams. */
static size_t literal(uint8_t* dst, const uint8_t* src, uint32_t length)
{
  if (!length)
    return 0;
  dst[0] = 0;
  memcpy(dst + 1, &length, 4);
  memcpy(dst + 5, src, length);
  return 5 + length;
}

static size_t definition(const uint8_t* row, const rws_span* span, uint8_t* key)
{
  key[0] = row[0];
  key[1] = span->fields;
  key[2] = span->attributes;
  row += 2;
  size_t used = 3;
  for (unsigned j = 0; j < span->fields; j++) {
    unsigned kind = row[0] & RWS_KIND_MASK;
    if (kind < RWS_LGL || kind > RWS_STR || (row[0] & RWS_FLAG_ATTR) || row[1] >= 128)
      return 0;
    key[used++] = row[0];
    key[used++] = row[1];
    key[used++] = span->sizes[j] - 2;
    row += span->sizes[j];
  }
  memcpy(key + used, row, span->attributes);
  return used + span->attributes;
}

size_t rws_templates(rws_layouts* layouts, const uint8_t* src, size_t size)
{
  const uint8_t* dictionary[256] = { NULL };
  uint8_t key[3 + LAYOUT_FIELDS * 3 + 255];
  uint8_t* out = layouts->bytes;
  size_t used = 0;
  size_t at = 0;
  for (size_t i = 0; i < layouts->count; i++) {
    const rws_span* span = &layouts->spans[i];
    size_t start = span->start;
    const uint8_t* row = src + start;
    size_t length = definition(row, span, key);
    if (!length)
      continue;

    uint64_t hash = 0;
    for (size_t j = 0; j < length; j += 8) {
      uint64_t word = 0;
      memcpy(&word, key + j, length - j < 8 ? length - j : 8);
      hash = (hash ^ word) * UINT64_C(0x9e3779b97f4a7c15);
    }
    unsigned slot = 1 + (hash >> 32) % 255;
    unsigned tries = 0;
    while (dictionary[slot]) {
      /* The first three bytes determine the rest of the key length. */
      if (!memcmp(dictionary[slot], key, 3) && !memcmp(dictionary[slot] + 3, key + 3, length - 3))
        break;
      if (++tries == 4)
        break;
      slot = 1 + slot % 255;
    }
    if (tries == 4)
      continue;

    size_t gap = start - at;
    if (used + gap + (gap ? 5 : 0) + 1 + (dictionary[slot] ? 0 : length) > size)
      return 0;
    used += literal(out + used, src + at, (uint32_t) gap);
    out[used++] = (uint8_t) slot;
    if (!dictionary[slot]) {
      dictionary[slot] = out + used;
      memcpy(out + used, key, length);
      used += length;
    }
    at = start + 2;
    for (unsigned j = 0; j < span->fields; j++) {
      size_t bytes = span->sizes[j] - 2;
      if (used + bytes > size)
        return 0;
      if (bytes)
        memcpy(out + used, src + at + 2, bytes);
      used += bytes;
      at += span->sizes[j];
    }
    at += span->attributes;
  }
  if (at < size) {
    if (used + 5 >= at)
      return 0;
    used += literal(out + used, src + at, (uint32_t) (size - at));
  }
  return used < size ? used : 0;
}

size_t rws_expand(const uint8_t* src, size_t size, uint8_t* dst, size_t capacity)
{
  const uint8_t* dictionary[256] = { NULL };
  const uint8_t* end = src + size;
  size_t used = 0;
  while (src < end) {
    unsigned slot = *src++;
    if (!slot) {
      uint32_t length;
      if (end - src < 4)
        rws_corrupt("short literal");
      memcpy(&length, src, 4);
      src += 4;
      if (length > end - src || length > capacity - used)
        rws_corrupt("invalid literal");
      memcpy(dst + used, src, length);
      src += length;
      used += length;
      continue;
    }

    const uint8_t* key = dictionary[slot];
    if (!key) {
      if (end - src < 3 || src[1] > LAYOUT_FIELDS || end - src < 3 + 3 * src[1] + src[2])
        rws_corrupt("short definition");
      dictionary[slot] = key = src;
      src += 3 + 3 * key[1] + key[2];
    }
    unsigned fields = key[1];
    unsigned attributes = key[2];
    if (capacity - used < 2)
      rws_corrupt("invalid list size");
    memcpy(dst + used, key, 2);
    used += 2;
    key += 3;
    for (unsigned j = 0; j < fields; j++) {
      unsigned bytes = key[2];
      if (bytes > end - src || bytes + 2 > capacity - used)
        rws_corrupt("invalid field size");
      memcpy(dst + used, key, 2);
      if (bytes)
        memcpy(dst + used + 2, src, bytes);
      used += 2 + bytes;
      src += bytes;
      key += 3;
    }
    if (attributes > capacity - used)
      rws_corrupt("invalid attribute size");
    memcpy(dst + used, key, attributes);
    used += attributes;
  }
  return used;
}
