#include <stdlib.h>

#include "rws-internal.h"

static void read_records(rws_reader* r, const rws_block* b, uint8_t* dest);

/* Restore the whole block before interpreting any strings or references. */
RWS_TAKES(dest, b->size) RWS_REQUIRES(r->raw_end - r->raw_cur >= b->stored_size) RWS_STEADY(b)
RWS_REQUIRES(r->work_room >= RWS_BLOCK_SIZE)
static void read_hex(const rws_reader* r, const rws_block* b, uint8_t* dest)
{
  uint32_t header[2];
  if (b->stored_size <= sizeof(header))
    rws_corrupt("invalid hex block");
  memcpy(header, r->raw_cur, sizeof(header));
  size_t packed = header[0];
  size_t used = header[1];
  if (packed <= 8 || packed >= b->stored_size || (packed - 8) % 16 || used > b->size ||
      !rws_zstd_decompress(r->decoder, r->raw_cur + packed, b->stored_size - packed, r->work, used))
    rws_corrupt("invalid hex block");

  size_t at = 0;
  size_t key = 8;
  for (size_t i = 0; i < used;) {
    unsigned command = r->work[i++];
    if (command > 3) {
      size_t run = command - 3;
      if (run > used - i || run > b->size - at)
        rws_corrupt("invalid hex run");
      memcpy(dest + at, r->work + i, run);
      i += run;
      at += run;
      continue;
    }

    bool dashed = command & 1;
    size_t length = dashed ? 38 : 34;
    if (packed - key < 16 || b->size - at < length)
      rws_corrupt("invalid hex key");
    const char* alphabet = command & 2 ? "0123456789ABCDEF" : "0123456789abcdef";
    char digits[32];
    for (unsigned j = 0; j < 16; j++) {
      unsigned byte = r->raw_cur[key + j];
      digits[2 * j] = alphabet[byte >> 4];
      digits[2 * j + 1] = alphabet[byte & 15];
    }

    uint8_t* text = dest + at;
    text[0] = dashed ? 0xa2 : 0x82;
    text[1] = 2;
    if (dashed) {
      memcpy(text + 2, digits, 8);
      memcpy(text + 11, digits + 8, 4);
      memcpy(text + 16, digits + 12, 4);
      memcpy(text + 21, digits + 16, 4);
      memcpy(text + 26, digits + 20, 12);
      text[10] = text[15] = text[20] = text[25] = '-';
    } else {
      memcpy(text + 2, digits, 32);
    }
    key += 16;
    at += length;
  }
  if (at != b->size || key != packed)
    rws_corrupt("invalid hex block");
}

/* Inner numeric blocks have no feature bits or history. The enclosing
   output doubles as scratch space, including the slack for unpacking. */
static bool numeric_block(const rws_block* b, unsigned width, size_t room)
{
  return b->filter <= RWS_FILTER_PACK8 && b->codec <= RWS_CODEC_ZSTD &&
         (b->filter == RWS_FILTER_NONE || b->width == width) &&
         b->filtered_size + RWS_PACK_SLACK <= room;
}

/* A reader of the blocks from 'begin' to 'end', which are inside one that
   'r' reads. It has no feature bits, and nothing of its own to close. */
static rws_reader inner_reader(
  rws_reader* r,
  const uint8_t* begin,
  const uint8_t* end,
  uint8_t* work
  RWS_GHOST(, size_t room)
)
{
  rws_reader inner = { 0 };
  inner.outer = r;
  inner.raw_cur = begin;
  inner.raw_end = end;
  inner.decoder = r->decoder;
  RWS_GHOST(inner.work_room = room;)
  inner.work = work;
  inner.codes = r->codes;
  return inner;
}

RWS_TAKES(dest, n) RWS_REQUIRES(r->work_room >= bytes && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(width == 4 || width == 8)
static void decode_runs(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest)
{
  rws_reader child = inner_reader(r, r->work, r->work + bytes, dest RWS_GHOST(, n));

  /* A code, a length and a value per run fit in the codes buffer
     at either width, with at most one run per three elements. */
  size_t count = n / width;
  rws_block lengths;
  rws_read_block_header(&child, &lengths);
  size_t runs = lengths.size / 4;
  if (!numeric_block(&lengths, 4, n) || lengths.size % 4 || runs > count / 3)
    rws_corrupt("invalid run lengths");
  uint8_t* sizes = (uint8_t*) (child.codes + runs);
  uint8_t* values = sizes + lengths.size;
  rws_read_block_data(&child, &lengths, sizes);

  rws_block elements;
  rws_read_block_header(&child, &elements);
  if (!numeric_block(&elements, width, n) || elements.size != runs * width ||
      elements.stored_size != (size_t) (child.raw_end - child.raw_cur))
    rws_corrupt("invalid run values");
  rws_read_block_data(&child, &elements, values);

  size_t at = 0;
  for (size_t i = 0; i < runs; i++) {
    uint32_t length;
    memcpy(&length, sizes + i * 4, 4);
    if (!length || length > count - at)
      rws_corrupt("invalid run length");
    const uint8_t* value = values + i * width;
    if (width == 8) {
      uint8_t* run = dest + at * 8;
      for (size_t j = 0; j < length; j++)
        memcpy(run + j * 8, value, 8);
    } else {
      uint8_t* run = dest + at * 4;
      for (size_t j = 0; j < length; j++)
        memcpy(run + j * 4, value, 4);
    }
    at += length;
  }
  if (at != count)
    rws_corrupt("incomplete runs");
}

/* The two inner blocks have no feature bits or history. Decode into
   the codes buffer, using the output as temporary space until both
   streams have been read. */
void rws_decode_exceptions(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest, const uint8_t* key)
{
  size_t header = key ? 8 : width + 2;
  if (bytes <= header)
    rws_corrupt("invalid sparse block");
  uint16_t exceptions;
  memcpy(&exceptions, r->work + (key ? 2 : width), 2);
  size_t count = n / width;
  if (!exceptions || exceptions > count / 3)
    rws_corrupt("invalid exception count");
  uint64_t base = 0;
  if (!key)
    memcpy(&base, r->work, width);

  /* Each exception needs at most one code, one value and three gap
     bytes. The count limit leaves room for all three at either width. */
  rws_reader child = inner_reader(r, r->work + header, r->work + bytes, dest RWS_GHOST(, n));
  uint8_t* values = (uint8_t*) (child.codes + exceptions);
  uint8_t* gaps = values + exceptions * width;

  rws_block positions;
  rws_read_block_header(&child, &positions);
  if (positions.filter != RWS_FILTER_NONE || positions.codec > RWS_CODEC_ZSTD ||
      positions.size < exceptions || positions.size > 3u * exceptions)
    rws_corrupt("invalid exception gaps");
  const uint8_t* gaps_end = gaps + positions.size;
  rws_read_block_data(&child, &positions, gaps);

  rws_block replacements;
  rws_read_block_header(&child, &replacements);
  if (!numeric_block(&replacements, width, n) ||
      (replacements.size != width && replacements.size != exceptions * width) ||
      replacements.stored_size != (size_t) (child.raw_end - child.raw_cur))
    rws_corrupt("invalid exception values");
  size_t stride = replacements.size == width ? 0 : width;
  rws_read_block_data(&child, &replacements, values);

  /* A gap counts unchanged elements after the previous exception.
     Check every position before scattering the values. */
  child.cur = gaps;
  child.end = gaps_end;
  uint16_t* offsets = (uint16_t*) r->codes;
  RWS_EACH_BELOW(offsets, count);
  size_t next = 0;
  for (size_t i = 0; i < exceptions; i++) {
    uint64_t gap = rws_get_varint(&child);
    if (gap >= count - next)
      rws_corrupt("invalid exception position");
    next += (size_t) gap;
    offsets[i] = (uint16_t) next++;
  }
  if (child.cur != child.end)
    rws_corrupt("unused exception gaps");

  /* A key is already materialized. Copy it once, even if it was
     itself read as changes to another key. */
  if (key) {
    memcpy(dest, key, n);
  } else if (width == 8) {
    for (size_t i = 0; i < count; i++)
      memcpy(dest + i * 8, &base, 8);
  } else {
    for (size_t i = 0; i < count; i++)
      memcpy(dest + i * 4, &base, 4);
  }
  if (width == 8) {
    for (size_t i = 0; i < exceptions; i++)
      memcpy(dest + offsets[i] * 8, values + i * stride, 8);
  } else {
    for (size_t i = 0; i < exceptions; i++)
      memcpy(dest + offsets[i] * 4, values + i * stride, 4);
  }
}

/* Undo rws_string_planes(): the first bytes of all the rows, then the
   second ones, and so on. The last row can be short. */
RWS_TAKES(planes, n) RWS_TAKES(dest, n) RWS_REQUIRES(stride > 0)
static void join_planes(const uint8_t* planes, size_t n, unsigned stride, uint8_t* dest)
{
  size_t rows = n / stride;
  size_t rest = n % stride;
  for (size_t j = 0; j < stride; j++) {
    const uint8_t* plane = planes + j * rows + (j < rest ? j : rest);
    for (size_t i = 0; i < rows; i++)
      dest[i * stride + j] = plane[i];
    if (j < rest)
      dest[rows * stride + j] = plane[rows];
  }
}

/* Decode the data of the block whose header was just read into 'dest'. */
void rws_read_block_data(rws_reader* r, const rws_block* b, uint8_t* dest)
{
  r->unpolled += b->size;

  /* a filter is undone from the work area */
  uint8_t* target = b->filter == RWS_FILTER_NONE ? dest : r->work;

  if (b->codec == RWS_CODEC_RECORDS) {
    read_records(r, b, dest);
  } else if (b->codec == RWS_CODEC_STORED) {
    rws_raw_read(r, target, b->filtered_size);
  } else {
    /* a stored size is smaller than RWS_BLOCK_SIZE, so the buffer can hold it */
    if (!rws_raw_fill(r, b->stored_size))
      rws_corrupt("unexpected end of input");
    bool ok;
    if (b->codec == RWS_CODEC_HEX) {
      read_hex(r, b, dest);
      ok = true;
    } else if (b->codec == RWS_CODEC_STRING_PLANES) {
      if (b->stored_size <= 1)
        rws_corrupt("invalid string planes");
      unsigned stride = r->raw_cur[0];
      if (stride < 2 || stride > RWS_MAX_STRING_STRIDE)
        rws_corrupt("invalid string planes");
      ok = rws_zstd_decompress(r->decoder, r->raw_cur + 1, b->stored_size - 1, r->work, b->size);
      if (ok)
        join_planes(r->work, b->size, stride, dest);
    } else if (b->codec == RWS_CODEC_PREFIX) {
      uint32_t length;
      if (b->stored_size <= sizeof(length))
        rws_corrupt("invalid text prefix");
      memcpy(&length, r->raw_cur, sizeof(length));
      if (length < RWS_PREFIX_MIN_SIZE || length > r->prefix.size)
        rws_corrupt("invalid text prefix");
      ok = rws_zstd_unprefix(
        r->decoder,
        r->raw_cur + sizeof(length),
        b->stored_size - sizeof(length),
        rws_prefix_suffix(&r->prefix, length),
        length,
        target,
        b->size
      );
    } else {
      ok = rws_zstd_decompress(r->decoder, r->raw_cur, b->stored_size, target, b->filtered_size);
    }
    if (!ok)
      rws_corrupt("invalid compressed block");

    r->raw_cur += b->stored_size;
  }

  /* keep in step with pass_prefix_run() */
  if (rws_has_feature(r->block_versions, RWS_VERSION_PREFIX)) {
    if (b->filter == RWS_FILTER_NONE && b->size >= RWS_PREFIX_MIN_SIZE)
      rws_keep_prefix(&r->prefix, dest, b->size);
    else if (b->filter == RWS_FILTER_NONE)
      r->prefix.size = 0;
  }

  switch (b->filter) {
  case RWS_FILTER_RLE4:
  case RWS_FILTER_RLE8:
    decode_runs(r, b->filtered_size, b->size, b->width, dest);
    break;
  case RWS_FILTER_DOMINANT4:
  case RWS_FILTER_DOMINANT8:
    rws_decode_exceptions(r, b->filtered_size, b->size, b->width, dest, NULL);
    break;
  case RWS_FILTER_SCALES8:
    rws_decode_scales(r, b->filtered_size, b->size, dest);
    break;
  case RWS_FILTER_COLUMNS4:
  case RWS_FILTER_COLUMNS8:
    if (r->work[0] >= RWS_DERIVED_FIRST) {
      unsigned method = r->work[0] & RWS_DERIVED_METHOD;
      rws_feature needed = method >= RWS_LOGARITHMS_FIRST ? RWS_VERSION_LOGARITHMS :
                           method == RWS_CHANGES_FIRST ? RWS_VERSION_CHANGES :
                           method >= RWS_RATIO_FIRST ? RWS_VERSION_RATIOS :
                           method >= RWS_RECYCLED_FIRST ? RWS_VERSION_RECYCLED :
                           method >= RWS_SUMS_FIRST ? RWS_VERSION_SUMS : RWS_VERSION_DERIVED;
      if (method < RWS_DERIVED_FIRST || !rws_has_feature(r->block_versions, needed) ||
          (method != r->work[0] && !rws_has_feature(r->block_versions, RWS_VERSION_MISSING_TERMS)))
        rws_corrupt("invalid column transform");
      rws_decode_derived(r, b->filtered_size, b->size, b->width, dest);
    } else {
      if (!rws_has_feature(r->block_versions, RWS_VERSION_COLUMNS))
        rws_corrupt("invalid column transform");
      rws_decode_columns(r, b->filtered_size, b->size, b->width, dest);
    }
    break;
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_PREDICT8:
    rws_decode_prediction(r, b->filtered_size, b->size, b->width, dest);
    break;
  case RWS_FILTER_PALETTE4:
  case RWS_FILTER_PALETTE8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_palette(r, b->filtered_size, b->size, b->width, dest);
    break;
  case RWS_FILTER_FLOAT32:
    rws_decode_float32(r, b->filtered_size, b->size, dest);
    break;
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_DELTA8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_delta(r, b->filtered_size, b->size, b->width, dest);
    break;
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PATCHES8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_patches(r, b->filtered_size, b->size, b->width, dest);
    break;
  case RWS_FILTER_SHUFFLE4:
  case RWS_FILTER_SHUFFLE8:
    rws_unshuffle(r->work, dest, b->filtered_size, b->width);
    break;
  case RWS_FILTER_PACK4:
  case RWS_FILTER_PACK8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_unpack(r->work, b->size, b->width, &b->packing, r->codes, dest);
    break;
  default:
    break;
  }
}

/* What was not taken yet of one of the streams of a block of records. */
typedef struct record_stream {
  const uint8_t* cur RWS_UNTIL(end);
  const uint8_t* end;
} record_stream;

static inline size_t left_of(const record_stream* stream)
{
  return (size_t) (stream->end - stream->cur);
}

/* Reverse the gathering before any item is read. Nested blocks use only
   the original filters. Give them a bounded input and no feature bits. */
RWS_TAKES(dest, b->size) RWS_REQUIRES(r->work_room >= RWS_BLOCK_SIZE) RWS_STEADY(b)
static void read_records(rws_reader* r, const rws_block* b, uint8_t* dest)
{
  if (!rws_raw_fill(r, b->stored_size))
    rws_corrupt("unexpected end of input");
  if (r->records == NULL) {
    r->records = malloc(2 * RWS_BLOCK_SIZE);
    if (r->records == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }

  rws_reader child = inner_reader(r, r->raw_cur, r->raw_cur + b->stored_size, r->work RWS_GHOST(, r->work_room));
  r->raw_cur += b->stored_size;

  unsigned mask = rws_raw_u8(&child);
  bool adjacent = mask & RWS_RECORD_ADJACENT;
  if (adjacent) {
    mask &= ~RWS_RECORD_ADJACENT;
    if (!rws_has_feature(r->block_versions, RWS_VERSION_ADJACENT) || mask != (3u | (1u << RWS_RECORD_INTEGER)))
      rws_corrupt("invalid record streams");
  }
  if ((mask & 3) != 3 || mask <= 3 || mask >= (1u << RWS_RECORD_PARTS))
    rws_corrupt("invalid record streams");

  record_stream streams[RWS_RECORD_PARTS] = { { NULL, NULL } };
  size_t total = 0;
  for (unsigned i = 0; i < RWS_RECORD_PARTS; i++) {
    if (!(mask & (1u << i)))
      continue;
    rws_block part;
    rws_read_block_header(&child, &part);
    if (part.codec > RWS_CODEC_ZSTD || part.filter > RWS_FILTER_PACK8)
      rws_corrupt("invalid record block");
    size_t size = part.size;
    uint8_t* data = r->records;
    if (i == RWS_RECORD_MAP) {
      if (size % 4 || size > b->size)
        rws_corrupt("invalid record map");
    } else {
      if (size > b->size - total)
        rws_corrupt("invalid record streams");
      data += RWS_BLOCK_SIZE + total;
      total += size;
    }
    rws_read_block_data(&child, &part, data);
    record_stream* stream = &streams[i];
    stream->cur = data;
    stream->end = data + size;
  }

  if (total != b->size || child.raw_cur != child.raw_end)
    rws_corrupt("invalid record streams");

  const uint8_t* map = streams[RWS_RECORD_MAP].cur;
  size_t entries = left_of(&streams[RWS_RECORD_MAP]) / 4;
  size_t stride = 0;
  if (adjacent) {
    /* Reuse the block scratch now that every child has been decoded.
       The record map has an entry for each of the equal-sized columns. */
    record_stream* integers = &streams[RWS_RECORD_INTEGER];
    size_t size = left_of(integers);
    if (entries < 2 || size % (4 * entries) || size > b->size)
      rws_corrupt("invalid adjacent column length");
    size_t rows = size / (4 * entries);
    uint8_t* columns = r->work;
    for (size_t i = 0; i < rows; i++) {
      uint32_t value = 0;
      for (size_t j = 0; j < entries; j++) {
        uint32_t difference;
        memcpy(&difference, integers->cur + (i * entries + j) * 4, 4);
        value += difference;
        memcpy(columns + (j * rows + i) * 4, &value, 4);
      }
    }
    integers->cur = columns;
    integers->end = columns + size;
    stride = rows * 4;
  }

  record_stream* bytes = &streams[RWS_RECORD_BYTES];
  size_t at = 0;
  for (size_t j = 0; j < entries; j++) {
    uint32_t entry;
    memcpy(&entry, map + j * 4, 4);
    size_t gap = entry >> 12;
    size_t length = entry & RWS_RECORD_LENGTH_MASK;
    unsigned i = (entry & 3) + RWS_RECORD_LOGICAL;
    record_stream* numbers = &streams[i];
    if (adjacent && length != stride)
      rws_corrupt("invalid adjacent column length");
    if (!length || (i == RWS_RECORD_ID && length != 4) || (i == RWS_RECORD_DOUBLE && length % 8) ||
        gap > left_of(bytes) || length > left_of(numbers) || gap + length > b->size - at)
      rws_corrupt("invalid record map");
    memcpy(dest + at, bytes->cur, gap);
    bytes->cur += gap;
    at += gap;
    memcpy(dest + at, numbers->cur, length);
    numbers->cur += length;
    at += length;
  }

  /* All the streams together are as large as the block, so if the bytes
     fill what is left of it, nothing is left of the others. */
  if (left_of(bytes) != b->size - at)
    rws_corrupt("invalid record map");
  memcpy(dest + at, bytes->cur, left_of(bytes));
}
