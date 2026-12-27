#include "rws-internal.h"

void rws_encode_header(uint8_t* bytes, const rws_writer* w)
{
  rws_features features = w->versions | w->initial_flags | w->flags;
  memcpy(bytes, RWS_MAGIC, RWS_MAGIC_SIZE);
  bytes[RWS_CONTENT_OFFSET] = w->content;
  bytes[RWS_VERSION_OFFSET] = RWS_FORMAT_VERSION;
  bytes[RWS_LENGTH_OFFSET] = RWS_BITMAP_BYTES;
  memcpy(bytes + RWS_BITMAP_OFFSET, &features, RWS_BITMAP_BYTES);
}

/* The length is bounded by one byte. */
static rws_features read_bitmap(rws_reader* r, unsigned* beyond)
{
  size_t n = rws_get_u8(r);
  const uint8_t* bytes = rws_get_span(r, n);
  rws_features features = 0;
  *beyond = 0;
  for (size_t i = sizeof(features); i < n && *beyond == 0; i++) {
    if (bytes[i])
      *beyond = (unsigned) i + 1;
  }
  memcpy(&features, bytes, n < sizeof(features) ? n : sizeof(features));
  return features;
}

rws_features rws_scan_header(rws_reader* r, uint8_t* content, unsigned* beyond)
{
  uint8_t bytes[RWS_VERSION_OFFSET + 1];
  rws_get_bytes(r, bytes, sizeof(bytes));
  if (memcmp(bytes, RWS_MAGIC, RWS_MAGIC_SIZE) != 0)
    rws_raise(RWS_CORRUPT_ERROR, "rws: input was not written by rws");

  unsigned version = bytes[RWS_VERSION_OFFSET];
  if (version != RWS_FORMAT_VERSION) {
    rws_unsupported(
      "rws: input has format version %u, but rws reads only version %u",
      version,
      (unsigned) RWS_FORMAT_VERSION
    );
  }

  *content = bytes[RWS_CONTENT_OFFSET];
  if (*content != RWS_CONTENT_WORKSPACE && *content != RWS_CONTENT_OBJECT)
    rws_corrupt("unknown content type");

  return read_bitmap(r, beyond);
}

/* Validate the requirements before initializing a decoder or restoring
   any bindings. Check every required bit, including those beyond this
   build's feature word, before reading the encoding. */
rws_header rws_decode_header(rws_reader* r)
{
  uint8_t content;
  unsigned beyond;
  rws_features features = rws_scan_header(r, &content, &beyond);
  if (beyond != 0) {
    rws_unsupported(
      "rws: input has format version %u with unsupported features in bitmap byte %u",
      (unsigned) RWS_FORMAT_VERSION,
      beyond
    );
  }

  uint8_t flags = (uint8_t) features;
  rws_features extensions = features & ~UINT64_C(0xff);
  rws_features unknown = features & ~RWS_KNOWN_FEATURES;
  if (unknown) {
    rws_unsupported(
      "rws: input has format version %u with unsupported extensions 0x%08llx",
      (unsigned) RWS_FORMAT_VERSION,
      (unsigned long long) unknown
    );
  }

  if ((extensions & RWS_BLOCK_VERSIONS) && !(flags & RWS_HEADER_BLOCKS))
    rws_corrupt("block filters require compression");
  if ((extensions & RWS_VERSION_MATRIX_COLUMN) && !(extensions & RWS_VERSION_MATRIX_ROWS))
    rws_corrupt("one-column row dictionaries require row dictionaries");
  if ((extensions & RWS_VERSION_SHARED_DICTIONARIES) && !(extensions & RWS_VERSION_MATRIX_COLUMN))
    rws_corrupt("shared dictionaries require one-column row dictionaries");
  if ((extensions & RWS_VERSION_WIDE_ROWS) && !(extensions & RWS_VERSION_WIDE))
    rws_corrupt("wide matrices of many rows require wide matrices");
  if ((extensions & RWS_VERSION_FLOAT32_STRIDES) && !(extensions & RWS_VERSION_FLOAT32))
    rws_corrupt("float32 strides require float32 blocks");
  if ((extensions & RWS_VERSION_SUMS) && !(extensions & RWS_VERSION_DERIVED))
    rws_corrupt("column sums require derived columns");
  if ((extensions & RWS_VERSION_RECYCLED) && !(extensions & RWS_VERSION_DERIVED))
    rws_corrupt("recycled tables require derived columns");
  if ((extensions & RWS_VERSION_LONG_KEYS) &&
      !(extensions & (RWS_VERSION_DERIVED | RWS_VERSION_MATRIX_SELECTIONS | RWS_VERSION_PRODUCTS)))
    rws_corrupt("long keys require derived columns, matrix selections or matrix products");
  if ((extensions & RWS_VERSION_RATIOS) && !(extensions & RWS_VERSION_DERIVED))
    rws_corrupt("column quotients require derived columns");
  if ((extensions & RWS_VERSION_CHANGES) && !(extensions & RWS_VERSION_DERIVED))
    rws_corrupt("scattered changes require derived columns");
  if ((extensions & RWS_VERSION_MISSING_TERMS) && !(extensions & RWS_VERSION_DERIVED))
    rws_corrupt("missing terms require derived columns");
  if ((extensions & RWS_VERSION_LOGARITHMS) && !(extensions & RWS_VERSION_DERIVED))
    rws_corrupt("logarithms require derived columns");
  if ((extensions & RWS_VERSION_FIT_CORRECTIONS) && !(extensions & RWS_VERSION_FIT))
    rws_corrupt("fit corrections require replayed fit vectors");
  if ((extensions & RWS_VERSION_CONTEXT_STEPS) && !(extensions & RWS_VERSION_CONTEXTS))
    rws_corrupt("coded steps require coded columns");
  if ((extensions & RWS_VERSION_ADJACENT) && !(extensions & RWS_VERSION_RECORDS))
    rws_corrupt("adjacent columns require record blocks");
  if ((extensions & RWS_VERSION_MAPPED_KEYS) &&
      (extensions & (RWS_VERSION_DERIVED | RWS_VERSION_ROW_MAPS)) != (RWS_VERSION_DERIVED | RWS_VERSION_ROW_MAPS))
    rws_corrupt("mapped derived keys require derived columns and row maps");

  if ((flags & RWS_HEADER_PAYLOADS) && !(flags & RWS_HEADER_BLOCKS))
    rws_corrupt("payload references require compression");
  if ((flags & RWS_HEADER_CHUNKS) && !(flags & RWS_HEADER_DICTIONARIES))
    rws_corrupt("chunked dictionaries require dictionaries");
  if ((flags & RWS_HEADER_DICTIONARIES) && !(flags & RWS_HEADER_BLOCKS))
    rws_corrupt("string dictionaries require compression");
  if ((extensions & RWS_VERSION_LARGE_CONTEXTS) &&
      (!(extensions & RWS_VERSION_CONTEXTS) || !(flags & RWS_HEADER_DICTIONARIES)))
    rws_corrupt("large coded dictionaries require coded columns and dictionaries");

  return (rws_header) { extensions, flags, content };
}

/* A shuffled block always uses Zstandard. A sized filter stores
   its own variable-length payload verbatim. Only unfiltered blocks can
   use the record, prefix, hex and string-plane codecs. */
enum { UNFILTERED, ZSTD_ONLY, PACKED, SIZED };

typedef struct counters {
  unsigned bytes;
  unsigned blocks;
} counters;

typedef struct filter_info {
  unsigned width;
  unsigned layout;
  uint8_t method; /* nonzero for extensions outside the four-bit filter space */
  rws_features version;
  counters stats;
} filter_info;

#define COUNTERS(name) { RWS_STAT_##name##_bytes, RWS_STAT_##name##_blocks }

static const filter_info filters[] = {
  [RWS_FILTER_NONE]     = { 1, UNFILTERED, 0, 0, COUNTERS(stored) },
  [RWS_FILTER_SHUFFLE4] = { 4, ZSTD_ONLY, 0, 0, COUNTERS(shuffled) },
  [RWS_FILTER_SHUFFLE8] = { 8, ZSTD_ONLY, 0, 0, COUNTERS(shuffled) },
  [RWS_FILTER_PACK4]    = { 4, PACKED, 0, 0, COUNTERS(packed) },
  [RWS_FILTER_PACK8]    = { 8, PACKED, 0, 0, COUNTERS(packed) },
  [RWS_FILTER_PATCHES4] = { 4, SIZED, 0, RWS_VERSION_PATCHES, COUNTERS(patches) },
  [RWS_FILTER_PATCHES8] = { 8, SIZED, 0, RWS_VERSION_PATCHES, COUNTERS(patches) },
  [RWS_FILTER_PALETTE4] = { 4, SIZED, 0, RWS_VERSION_PALETTE, COUNTERS(palette) },
  [RWS_FILTER_PALETTE8] = { 8, SIZED, 0, RWS_VERSION_PALETTE, COUNTERS(palette) },
  [RWS_FILTER_DELTA4]   = { 4, SIZED, 0, RWS_VERSION_DELTA, COUNTERS(delta) },
  [RWS_FILTER_DELTA8]   = { 8, SIZED, 0, RWS_VERSION_DELTA, COUNTERS(delta) },
  [RWS_FILTER_FLOAT32]  = { 8, SIZED, 0, RWS_VERSION_FLOAT32, COUNTERS(float32) },
  [RWS_FILTER_PREDICT4] = { 4, SIZED, 0, RWS_VERSION_PREDICT, COUNTERS(predict) },
  [RWS_FILTER_PREDICT8] = { 8, SIZED, 0, RWS_VERSION_PREDICT, COUNTERS(predict) },
  [RWS_FILTER_COLUMNS4] = { 4, SIZED, 0, RWS_VERSION_COLUMNS, COUNTERS(column) },
  [RWS_FILTER_COLUMNS8] = { 8, SIZED, 0, RWS_VERSION_COLUMNS, COUNTERS(column) },
  [RWS_FILTER_DOMINANT4] = { 4, SIZED, RWS_METHOD_DOMINANT4, RWS_VERSION_DOMINANT, COUNTERS(dominant) },
  [RWS_FILTER_DOMINANT8] = { 8, SIZED, RWS_METHOD_DOMINANT8, RWS_VERSION_DOMINANT, COUNTERS(dominant) },
  [RWS_FILTER_RLE4] = { 4, SIZED, RWS_METHOD_RLE4, RWS_VERSION_RLE, COUNTERS(rle) },
  [RWS_FILTER_RLE8] = { 8, SIZED, RWS_METHOD_RLE8, RWS_VERSION_RLE, COUNTERS(rle) },
  [RWS_FILTER_SCALES8] = {
    8, SIZED, RWS_METHOD_SCALES8, RWS_VERSION_SCALES, COUNTERS(repacked)
  }
};

unsigned rws_filter_width(unsigned filter)
{
  return filters[filter].width;
}

void rws_account_method(rws_diagnostics* stats, const rws_encoding* chosen, size_t size)
{
  const filter_info* info = &filters[chosen->filter];
  counters count = info->stats;
  if (info->layout == UNFILTERED) {
    if (chosen->codec == RWS_CODEC_RECORDS)
      count = (counters) COUNTERS(record);
    else if (chosen->codec == RWS_CODEC_HEX)
      count = (counters) COUNTERS(packed);
    else if (chosen->codec == RWS_CODEC_STRING_PLANES)
      count = (counters) COUNTERS(shuffled);
    else if (chosen->codec != RWS_CODEC_STORED && chosen->codec != RWS_CODEC_LEARNED)
      count = (counters) COUNTERS(plain);
  } else if (info->layout == PACKED && chosen->codec == RWS_CODEC_ZSTD) {
    count = (counters) COUNTERS(repacked);
  } else if (info->version == RWS_VERSION_COLUMNS) {
    stats->values[rws_column_stat(chosen->data[0])]++;
  } else if (info->version == RWS_VERSION_PREDICT) {
    stats->values[rws_prediction_stat(chosen->data[0])]++;
  }

  stats->values[count.bytes] += size;
  stats->values[count.blocks]++;
}

#undef COUNTERS

/* Only the winning encoding determines the features a reader needs.
   The packing plan or the first bytes disambiguate shared filter tags. */
rws_features rws_block_version(const rws_encoding* best, const rws_packing* plan)
{
  rws_features version = filters[best->filter].version;
  if ((best->filter == RWS_FILTER_PACK8 && plan->exponent > RWS_MAX_EXPONENT) ||
      (best->filter == RWS_FILTER_PATCHES8 && best->data[8] > RWS_MAX_EXPONENT))
    version |= RWS_VERSION_GRID;
  if (version == RWS_VERSION_COLUMNS && best->data[0] >= RWS_DERIVED_FIRST) {
    uint8_t method = best->data[0] & RWS_DERIVED_METHOD;
    bool sum = method >= RWS_SUMS_FIRST && method < RWS_RECYCLED_FIRST;
    bool recycled = method == RWS_RECYCLED_FIRST;
    bool ratio = method == RWS_RATIO_FIRST;
    uint16_t second;
    memcpy(&second, best->data + 2, 2);
    version = RWS_VERSION_DERIVED | (sum ? RWS_VERSION_SUMS : 0) | (recycled ? RWS_VERSION_RECYCLED : 0) |
              (ratio ? RWS_VERSION_RATIOS : 0) | (method == RWS_CHANGES_FIRST ? RWS_VERSION_CHANGES : 0) |
              (method >= RWS_LOGARITHMS_FIRST ? RWS_VERSION_LOGARITHMS : 0) |
              (method != best->data[0] ? RWS_VERSION_MISSING_TERMS : 0);
    if (best->data[1] > RWS_DERIVED_KEYS || ((sum || ratio) && second > RWS_DERIVED_KEYS))
      version |= RWS_VERSION_MAPPED_KEYS;
    if (rws_derived_bare(best->data, best->size))
      version |= RWS_VERSION_BYTE_MODEL;
  }
  if (version == RWS_VERSION_PREDICT && best->data[0] >= RWS_ORDERED_FIRST)
    version = best->data[0] == RWS_DECIMAL_PREDICTION ? RWS_VERSION_DECIMAL_PREDICTION : RWS_VERSION_ORDERED;
  if (version == RWS_VERSION_FLOAT32 && best->data[0] == RWS_FLOAT32_STRIDE)
    version |= RWS_VERSION_FLOAT32_STRIDES;
  if (best->codec == RWS_CODEC_PREFIX)
    version = RWS_VERSION_PREFIX;
  if (best->codec == RWS_CODEC_HEX)
    version = RWS_VERSION_HEX;
  if (best->codec == RWS_CODEC_STRING_PLANES)
    version = RWS_VERSION_STRING_PLANES;
  if (best->codec == RWS_CODEC_RECORDS)
    version = RWS_VERSION_RECORDS | (best->data[0] & RWS_RECORD_ADJACENT ? RWS_VERSION_ADJACENT : 0);
  return version;
}

size_t rws_encode_block_header(uint8_t* header, size_t n, const rws_encoding* chosen, const rws_packing* packing)
{
  const filter_info* info = &filters[chosen->filter];
  size_t length = (size_t) (rws_encode_varint(header, n) - header);
  header[length++] = info->method ? info->method : (uint8_t) (chosen->codec | chosen->filter << 4);

  if (info->layout == PACKED) {
    header[length++] = (uint8_t) (packing->bits | packing->n_special << RWS_PACK_SPECIAL_SHIFT);
    if (chosen->filter == RWS_FILTER_PACK8)
      header[length++] = packing->exponent;

    uint64_t base = (uint64_t) packing->base;
    uint64_t code = (base << 1) ^ (packing->base < 0 ? UINT64_MAX : 0);
    length = (size_t) (rws_encode_varint(header + length, code) - header);

    if (chosen->filter == RWS_FILTER_PACK8) {
      memcpy(header + length, packing->special, packing->n_special * sizeof(uint64_t));
      length += packing->n_special * sizeof(uint64_t);
    }
  }

  if (chosen->codec != RWS_CODEC_STORED || info->layout == SIZED)
    length = (size_t) (rws_encode_varint(header + length, chosen->size) - header);

  return length;
}

uint8_t rws_raw_u8(rws_reader* r)
{
  if (r->raw_cur == r->raw_end && !rws_raw_fill(r, 1))
    rws_corrupt("unexpected end of input");

  return *r->raw_cur++;
}

static uint64_t raw_varint(rws_reader* r)
{
  uint64_t value = 0;

  for (int shift = 0; shift < 63; shift += 7) {
    uint8_t byte = rws_raw_u8(r);
    value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return value;
  }

  /* as in rws_get_varint() */
  uint8_t last = rws_raw_u8(r);
  if (last > 1)
    rws_corrupt("overlong integer");

  return value | (uint64_t) last << 63;
}

static void read_packing(rws_reader* r, rws_block* b)
{
  rws_packing* packing = &b->packing;

  uint8_t byte = rws_raw_u8(r);
  packing->bits = byte & RWS_PACK_BITS_MASK;
  packing->n_special = byte >> RWS_PACK_SPECIAL_SHIFT;
  if (packing->bits > 32)
    rws_corrupt("invalid packing");

  /* each kind of special element has a code of its own, and is the
     value of an element */
  if (packing->n_special > (uint64_t) 1 << packing->bits)
    rws_corrupt("invalid packing");
  if (packing->n_special > b->size / rws_filter_width(b->filter))
    rws_corrupt("invalid packing");

  packing->exponent = 0;
  if (b->filter == RWS_FILTER_PACK8) {
    packing->exponent = rws_raw_u8(r);
    if (packing->exponent > RWS_MAX_GRID ||
        (packing->exponent > RWS_MAX_EXPONENT && !(r->block_versions & RWS_VERSION_GRID)))
      rws_corrupt("invalid packing");
    if (packing->exponent != 0)
      RWS_NEED_EXACT(r, rws_exact_division());
  } else if (packing->n_special > 1) {
    rws_corrupt("invalid packing");
  }

  uint64_t base = raw_varint(r);
  packing->base = (int64_t) ((base >> 1) ^ (base & 1 ? UINT64_MAX : 0));

  /* the smallest of a block's regular elements: an integer that is not
     NA, or a whole number that a double has exactly */
  int64_t limit = b->filter == RWS_FILTER_PACK8 ? (int64_t) RWS_WHOLE_LIMIT : INT32_MAX;
  if (packing->base < -limit || packing->base > limit)
    rws_corrupt("invalid packing");

  if (b->filter == RWS_FILTER_PACK8) {
    for (unsigned j = 0; j < packing->n_special; j++) {
      uint8_t bytes[sizeof(uint64_t)];
      for (size_t k = 0; k < sizeof(bytes); k++)
        bytes[k] = rws_raw_u8(r);

      memcpy(&packing->special[j], bytes, sizeof(bytes));
    }
  }
}

void rws_read_block_header(rws_reader* r, rws_block* b)
{
  uint64_t size = raw_varint(r);
  if (size == 0 || size > RWS_BLOCK_SIZE)
    rws_corrupt("invalid block size");

  unsigned method = rws_raw_u8(r);
  b->size = (size_t) size;
  b->filtered_size = b->size;
  b->codec = method & RWS_CODEC_MASK;
  b->histories = 0;
  if (b->codec == RWS_CODEC_MODEL || b->codec == RWS_CODEC_LEARNED || b->codec == RWS_CODEC_LEARNED_BLOCK) {
    b->histories = method & (RWS_MODEL_GRAPHICS | RWS_MODEL_GGPLOT);
    method &= ~(RWS_MODEL_GRAPHICS | RWS_MODEL_GGPLOT);
  }
  b->filter = method >> 4;
  /* Only the extra entries have a dedicated method byte. */
  if (b->codec == RWS_CODEC_EXTENSION) {
    for (unsigned i = RWS_FILTER_SCALES8; i < sizeof(filters) / sizeof(filters[0]); i++) {
      if (method == filters[i].method) {
        b->filter = i;
        b->codec = RWS_CODEC_STORED;
        break;
      }
    }
    if (b->codec == RWS_CODEC_EXTENSION)
      rws_corrupt("unknown compression method");
  }
  const filter_info* info = &filters[b->filter];

  if (b->codec == RWS_CODEC_HEX &&
      (!(r->block_versions & RWS_VERSION_HEX) || b->filter != RWS_FILTER_NONE))
    rws_corrupt("invalid hex block");

  if (b->codec == RWS_CODEC_STRING_PLANES &&
      (!(r->block_versions & RWS_VERSION_STRING_PLANES) || b->filter != RWS_FILTER_NONE))
    rws_corrupt("invalid string planes");

  if (b->codec == RWS_CODEC_PREFIX &&
      (!(r->block_versions & RWS_VERSION_PREFIX) || b->filter != RWS_FILTER_NONE || !r->prefix.size))
    rws_corrupt("invalid text prefix");

  if ((b->codec == RWS_CODEC_MODEL || b->codec == RWS_CODEC_LEARNED || b->codec == RWS_CODEC_LEARNED_BLOCK) &&
      (!(r->block_versions & RWS_VERSION_BYTE_MODEL) || b->filter != RWS_FILTER_NONE))
    rws_corrupt("invalid modelled block");

  /* An unassigned tag has no entry. */
  if (info->width == 0)
    rws_corrupt("unknown block filter");

  rws_features version = info->version;
  if (version == RWS_VERSION_COLUMNS)
    version |= RWS_VERSION_DERIVED;
  if (b->filter == RWS_FILTER_PREDICT8)
    version |= RWS_VERSION_ORDERED | RWS_VERSION_DECIMAL_PREDICTION;
  if (version != 0 && !(version & r->block_versions))
    rws_corrupt("unknown block filter");
  if (b->size % info->width != 0)
    rws_corrupt("invalid block");

  if (info->layout == PACKED) {
    read_packing(r, b);
    b->filtered_size = rws_packed_size(b->size / info->width, b->packing.bits);
  }

  if (info->layout == SIZED) {
    uint64_t bytes = raw_varint(r);
    if (b->codec != RWS_CODEC_STORED || bytes == 0 || bytes >= b->size)
      rws_corrupt("invalid stored filter block");
    b->filtered_size = (size_t) bytes;
  }

  b->stored_size = b->filtered_size;
  switch (b->codec) {
  case RWS_CODEC_LEARNED:
  case RWS_CODEC_LEARNED_BLOCK:
    break;
  case RWS_CODEC_STORED:
    if (info->layout == ZSTD_ONLY)
      rws_corrupt("invalid block");
    break;
  case RWS_CODEC_RECORDS:
    if (b->filter != RWS_FILTER_NONE || !(r->block_versions & RWS_VERSION_RECORDS))
      rws_corrupt("invalid record block");
    /* fall through */
  case RWS_CODEC_HEX:
  case RWS_CODEC_STRING_PLANES:
  case RWS_CODEC_PREFIX:
  case RWS_CODEC_MODEL:
  case RWS_CODEC_ZSTD: {
    uint64_t stored_size = raw_varint(r);
    if (stored_size == 0 || stored_size >= b->filtered_size)
      rws_corrupt("invalid block size");

    b->stored_size = (size_t) stored_size;
    break;
  }
  default:
    rws_corrupt("unknown compression method");
  }
}
