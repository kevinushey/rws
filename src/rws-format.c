#include "rws-internal.h"

void rws_encode_header(uint8_t* bytes, const rws_writer* w)
{
  rws_features features = w->versions;
  features.words[0] |= w->initial_flags | w->flags;
  memcpy(bytes, RWS_MAGIC, RWS_MAGIC_SIZE);
  bytes[RWS_CONTENT_OFFSET] = w->content;
  bytes[RWS_VERSION_OFFSET] = RWS_FORMAT_VERSION;
  bytes[RWS_LENGTH_OFFSET] = RWS_BITMAP_BYTES;
  memcpy(bytes + RWS_BITMAP_OFFSET, features.words, RWS_BITMAP_BYTES);
}

rws_features rws_known_features(void)
{
  rws_features known = RWS_NO_FEATURES;
  for (int bit = 0; bit < RWS_FEATURES_END; bit++)
    rws_add_feature(&known, (rws_feature) bit);
  return known;
}

/* Every extension but this one describes what blocks hold. */
static bool needs_blocks(rws_features extensions)
{
  rws_features others = RWS_NO_FEATURES;
  rws_add_feature(&others, RWS_VERSION_PROMISE_STATE);
  for (int i = 0; i < RWS_FEATURE_WORDS; i++) {
    if (extensions.words[i] & ~others.words[i])
      return true;
  }
  return false;
}

/* The length is bounded by one byte. */
static rws_features read_bitmap(rws_reader* r, unsigned* beyond)
{
  size_t n = rws_get_u8(r);
  const uint8_t* bytes = rws_get_span(r, n);
  rws_features features = RWS_NO_FEATURES;
  *beyond = 0;
  for (size_t i = sizeof(features.words); i < n && *beyond == 0; i++) {
    if (bytes[i])
      *beyond = (unsigned) i + 1;
  }
  memcpy(features.words, bytes, n < sizeof(features.words) ? n : sizeof(features.words));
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
   any bindings. Check every required bit, including those beyond the
   feature words of this build, before reading the encoding. */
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

  rws_features unknown = rws_known_features();
  for (int i = 0; i < RWS_FEATURE_WORDS; i++)
    unknown.words[i] = features.words[i] & ~unknown.words[i];
  if (unknown.words[1] != 0) {
    rws_unsupported(
      "rws: input has format version %u with unsupported extensions 0x%llx%016llx",
      (unsigned) RWS_FORMAT_VERSION,
      (unsigned long long) unknown.words[1],
      (unsigned long long) unknown.words[0]
    );
  }
  if (unknown.words[0] != 0) {
    rws_unsupported(
      "rws: input has format version %u with unsupported extensions 0x%08llx",
      (unsigned) RWS_FORMAT_VERSION,
      (unsigned long long) unknown.words[0]
    );
  }

  uint8_t flags = rws_feature_flags(features);
  rws_features extensions = features;
  extensions.words[0] &= ~UINT64_C(0xff);

  if (needs_blocks(extensions) && !(flags & RWS_HEADER_BLOCKS))
    rws_corrupt("block filters require compression");
  if (rws_has_feature(extensions, RWS_VERSION_MATRIX_COLUMN) && !rws_has_feature(extensions, RWS_VERSION_MATRIX_ROWS))
    rws_corrupt("one-column row dictionaries require row dictionaries");
  if (rws_has_feature(extensions, RWS_VERSION_SHARED_DICTIONARIES) &&
      !rws_has_feature(extensions, RWS_VERSION_MATRIX_COLUMN))
    rws_corrupt("shared dictionaries require one-column row dictionaries");
  if (rws_has_feature(extensions, RWS_VERSION_WIDE_ROWS) && !rws_has_feature(extensions, RWS_VERSION_WIDE))
    rws_corrupt("wide matrices of many rows require wide matrices");
  if (rws_has_feature(extensions, RWS_VERSION_FLOAT32_STRIDES) && !rws_has_feature(extensions, RWS_VERSION_FLOAT32))
    rws_corrupt("float32 strides require float32 blocks");
  if (rws_has_feature(extensions, RWS_VERSION_FLOAT32_LATTICE) && !rws_has_feature(extensions, RWS_VERSION_FLOAT32))
    rws_corrupt("float32 lattices require float32 blocks");
  if (rws_has_feature(extensions, RWS_VERSION_SUMS) && !rws_has_feature(extensions, RWS_VERSION_DERIVED))
    rws_corrupt("column sums require derived columns");
  if (rws_has_feature(extensions, RWS_VERSION_RECYCLED) && !rws_has_feature(extensions, RWS_VERSION_DERIVED))
    rws_corrupt("recycled tables require derived columns");
  if (rws_has_feature(extensions, RWS_VERSION_LONG_KEYS) &&
      !rws_has_feature(extensions, RWS_VERSION_DERIVED) &&
      !rws_has_feature(extensions, RWS_VERSION_MATRIX_SELECTIONS) &&
      !rws_has_feature(extensions, RWS_VERSION_PRODUCTS))
    rws_corrupt("long keys require derived columns, matrix selections or matrix products");
  if (rws_has_feature(extensions, RWS_VERSION_RATIOS) && !rws_has_feature(extensions, RWS_VERSION_DERIVED))
    rws_corrupt("column quotients require derived columns");
  if (rws_has_feature(extensions, RWS_VERSION_CHANGES) && !rws_has_feature(extensions, RWS_VERSION_DERIVED))
    rws_corrupt("scattered changes require derived columns");
  if (rws_has_feature(extensions, RWS_VERSION_MISSING_TERMS) && !rws_has_feature(extensions, RWS_VERSION_DERIVED))
    rws_corrupt("missing terms require derived columns");
  if (rws_has_feature(extensions, RWS_VERSION_LOGARITHMS) && !rws_has_feature(extensions, RWS_VERSION_DERIVED))
    rws_corrupt("logarithms require derived columns");
  if (rws_has_feature(extensions, RWS_VERSION_FIT_CORRECTIONS) && !rws_has_feature(extensions, RWS_VERSION_FIT))
    rws_corrupt("fit corrections require replayed fit vectors");
  if (rws_has_feature(extensions, RWS_VERSION_CONTEXT_STEPS) && !rws_has_feature(extensions, RWS_VERSION_CONTEXTS))
    rws_corrupt("coded steps require coded columns");
  if (rws_has_feature(extensions, RWS_VERSION_ADJACENT) && !rws_has_feature(extensions, RWS_VERSION_RECORDS))
    rws_corrupt("adjacent columns require record blocks");
  if (rws_has_feature(extensions, RWS_VERSION_MAPPED_KEYS) &&
      !(rws_has_feature(extensions, RWS_VERSION_DERIVED) && rws_has_feature(extensions, RWS_VERSION_ROW_MAPS)))
    rws_corrupt("mapped derived keys require derived columns and row maps");

  if ((flags & RWS_HEADER_PAYLOADS) && !(flags & RWS_HEADER_BLOCKS))
    rws_corrupt("payload references require compression");
  if ((flags & RWS_HEADER_CHUNKS) && !(flags & RWS_HEADER_DICTIONARIES))
    rws_corrupt("chunked dictionaries require dictionaries");
  if ((flags & RWS_HEADER_DICTIONARIES) && !(flags & RWS_HEADER_BLOCKS))
    rws_corrupt("string dictionaries require compression");
  if (rws_has_feature(extensions, RWS_VERSION_LARGE_CONTEXTS) &&
      (!rws_has_feature(extensions, RWS_VERSION_CONTEXTS) || !(flags & RWS_HEADER_DICTIONARIES)))
    rws_corrupt("large coded dictionaries require coded columns and dictionaries");

  return (rws_header) { extensions, flags, content };
}

/* A shuffled block always uses Zstandard. A sized filter stores
   its own variable-length payload verbatim. Only unfiltered blocks can
   use the record, prefix, hex and string-plane codecs. */
enum { UNFILTERED, ZSTD_ONLY, PACKED, SIZED };
RWS_CONSTANT(PACKED)

typedef struct counters {
  unsigned bytes RWS_AT_MOST(RWS_VALUE(RWS_STAT_COUNT) - 1);
  unsigned blocks RWS_AT_MOST(RWS_VALUE(RWS_STAT_COUNT) - 1);
} counters;

typedef struct filter_info {
  unsigned width;
  unsigned layout;
  uint8_t method; /* nonzero for extensions outside the four-bit filter space */
  /* Zero, the bit of a flag, if every reader has the filter. */
  rws_feature version RWS_AT_MOST(64 * RWS_FEATURE_WORDS - 1);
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

static bool column_filter(unsigned filter)
{
  return filter == RWS_FILTER_COLUMNS4 || filter == RWS_FILTER_COLUMNS8;
}

static bool prediction_filter(unsigned filter)
{
  return filter == RWS_FILTER_PREDICT4 || filter == RWS_FILTER_PREDICT8;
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
    else if (chosen->codec != RWS_CODEC_STORED)
      count = (counters) COUNTERS(plain);
  } else if (info->layout == PACKED && chosen->codec == RWS_CODEC_ZSTD) {
    count = (counters) COUNTERS(repacked);
  } else if (column_filter(chosen->filter)) {
    stats->values[rws_column_stat(chosen->data[0])]++;
  } else if (prediction_filter(chosen->filter)) {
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
  rws_features needed = RWS_NO_FEATURES;

  /* These codecs take unfiltered blocks alone. */
  switch (best->codec) {
  case RWS_CODEC_PREFIX:
    rws_add_feature(&needed, RWS_VERSION_PREFIX);
    return needed;
  case RWS_CODEC_HEX:
    rws_add_feature(&needed, RWS_VERSION_HEX);
    return needed;
  case RWS_CODEC_STRING_PLANES:
    rws_add_feature(&needed, RWS_VERSION_STRING_PLANES);
    return needed;
  case RWS_CODEC_RECORDS:
    rws_add_feature(&needed, RWS_VERSION_RECORDS);
    if (best->data[0] & RWS_RECORD_ADJACENT)
      rws_add_feature(&needed, RWS_VERSION_ADJACENT);
    return needed;
  default:
    break;
  }

  unsigned filter = best->filter;
  rws_feature version = filters[filter].version;
  bool derived = column_filter(filter) && best->data[0] >= RWS_DERIVED_FIRST;
  if (derived)
    version = RWS_VERSION_DERIVED;
  if (prediction_filter(filter) && best->data[0] >= RWS_ORDERED_FIRST)
    version = best->data[0] == RWS_DECIMAL_PREDICTION ? RWS_VERSION_DECIMAL_PREDICTION : RWS_VERSION_ORDERED;
  if (version != 0)
    rws_add_feature(&needed, version);

  if ((filter == RWS_FILTER_PACK8 && plan->exponent > RWS_MAX_EXPONENT) ||
      (filter == RWS_FILTER_PATCHES8 && best->data[8] > RWS_MAX_EXPONENT))
    rws_add_feature(&needed, RWS_VERSION_GRID);
  if (filter == RWS_FILTER_FLOAT32 && best->data[0] == RWS_FLOAT32_STRIDE)
    rws_add_feature(&needed, RWS_VERSION_FLOAT32_STRIDES);
  if (filter == RWS_FILTER_FLOAT32 && best->data[0] == RWS_FLOAT32_LATTICE)
    rws_add_feature(&needed, RWS_VERSION_FLOAT32_LATTICE);

  if (derived) {
    RWS_BOUND(best->size >= 4);
    uint8_t method = best->data[0] & RWS_DERIVED_METHOD;
    bool sum = method >= RWS_SUMS_FIRST && method < RWS_RECYCLED_FIRST;
    bool recycled = method == RWS_RECYCLED_FIRST;
    bool ratio = method == RWS_RATIO_FIRST;
    uint16_t second;
    memcpy(&second, best->data + 2, 2);
    if (sum)
      rws_add_feature(&needed, RWS_VERSION_SUMS);
    if (recycled)
      rws_add_feature(&needed, RWS_VERSION_RECYCLED);
    if (ratio)
      rws_add_feature(&needed, RWS_VERSION_RATIOS);
    if (method == RWS_CHANGES_FIRST)
      rws_add_feature(&needed, RWS_VERSION_CHANGES);
    if (method >= RWS_LOGARITHMS_FIRST)
      rws_add_feature(&needed, RWS_VERSION_LOGARITHMS);
    if (method != best->data[0])
      rws_add_feature(&needed, RWS_VERSION_MISSING_TERMS);
    if (rws_names_mapped(best->data[1]) || ((sum || ratio) && rws_names_mapped(second)))
      rws_add_feature(&needed, RWS_VERSION_MAPPED_KEYS);
  }
  return needed;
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

static void read_packing(rws_reader* r, rws_block* b, size_t count)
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
  if (packing->n_special > count)
    rws_corrupt("invalid packing");

  packing->exponent = 0;
  if (b->filter == RWS_FILTER_PACK8) {
    packing->exponent = rws_raw_u8(r);
    if (packing->exponent > RWS_MAX_GRID ||
        (packing->exponent > RWS_MAX_EXPONENT && !rws_has_feature(r->block_versions, RWS_VERSION_GRID)))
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

  uint8_t method = rws_raw_u8(r);
  b->codec = method & RWS_CODEC_MASK;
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
  RWS_TABLE_BOUND(
    filters,
    b->filter,
    version < 64 * RWS_FEATURE_WORDS && (layout != RWS_VALUE(PACKED) || width >= 4)
  );
  const filter_info* info = &filters[b->filter];

  if (b->codec == RWS_CODEC_HEX &&
      (!rws_has_feature(r->block_versions, RWS_VERSION_HEX) || b->filter != RWS_FILTER_NONE))
    rws_corrupt("invalid hex block");

  if (b->codec == RWS_CODEC_STRING_PLANES &&
      (!rws_has_feature(r->block_versions, RWS_VERSION_STRING_PLANES) || b->filter != RWS_FILTER_NONE))
    rws_corrupt("invalid string planes");

  if (b->codec == RWS_CODEC_PREFIX &&
      (!rws_has_feature(r->block_versions, RWS_VERSION_PREFIX) || b->filter != RWS_FILTER_NONE || !r->prefix.size))
    rws_corrupt("invalid text prefix");

  /* An unassigned tag has no entry. */
  if (info->width == 0)
    rws_corrupt("unknown block filter");

  /* Any one of the features whose blocks have the filter will do here. The
     decoder goes by the method, which says which of them it needs. */
  bool allowed = info->version == 0 || rws_has_feature(r->block_versions, info->version);
  if (info->version == RWS_VERSION_COLUMNS)
    allowed = allowed || rws_has_feature(r->block_versions, RWS_VERSION_DERIVED);
  if (b->filter == RWS_FILTER_PREDICT8)
    allowed = allowed || rws_has_feature(r->block_versions, RWS_VERSION_ORDERED) ||
              rws_has_feature(r->block_versions, RWS_VERSION_DECIMAL_PREDICTION);
  if (!allowed)
    rws_corrupt("unknown block filter");
  if (size % info->width != 0)
    rws_corrupt("invalid block");

  size_t filtered = (size_t) size;
  if (info->layout == PACKED) {
    size_t count = (size_t) size / info->width;
    read_packing(r, b, count);
    filtered = rws_packed_size(count, b->packing.bits);
  } else if (info->layout == SIZED) {
    uint64_t bytes = raw_varint(r);
    if (b->codec != RWS_CODEC_STORED || bytes == 0 || bytes >= size)
      rws_corrupt("invalid stored filter block");
    filtered = (size_t) bytes;
  }

  b->size = (size_t) size;
  b->filtered_size = filtered;
  b->stored_size = filtered;
  switch (b->codec) {
  case RWS_CODEC_STORED:
    if (info->layout == ZSTD_ONLY)
      rws_corrupt("invalid block");
    break;
  case RWS_CODEC_RECORDS:
    if (b->filter != RWS_FILTER_NONE || !rws_has_feature(r->block_versions, RWS_VERSION_RECORDS))
      rws_corrupt("invalid record block");
    /* fall through */
  case RWS_CODEC_HEX:
  case RWS_CODEC_STRING_PLANES:
  case RWS_CODEC_PREFIX:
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
