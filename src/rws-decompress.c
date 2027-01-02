#include <stdlib.h>

#include "rws-internal.h"

static void read_records(rws_reader* r, const rws_block* b, uint8_t* dest);

/* Restore the whole block before interpreting any strings or references. */
RWS_TAKES(dest, b->size) RWS_REQUIRES(r->raw_end - r->raw_cur >= b->stored_size) RWS_STEADY(b) RWS_STEADY(r)
RWS_REQUIRES(r->work_room >= RWS_BLOCK_SIZE)
static void read_hex(rws_reader* r, const rws_block* b, uint8_t* dest)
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
  RWS_GHOST(size_t keys = 0;)
  for (size_t i = 0; i < used;) {
    RWS_BOUND(at <= b->size);
    RWS_BOUND(key == 8 + 16 * keys);
    RWS_BOUND(key <= packed);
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
    if (key == packed || b->size - at < (dashed ? 38u : 34u))
      rws_corrupt("invalid hex key");
    const char* alphabet = command & 2 ? "0123456789ABCDEF" : "0123456789abcdef";
    dest[at++] = dashed ? 0xa2 : 0x82;
    dest[at++] = 2;
    RWS_GHOST(size_t first = key; size_t end = at + (dashed ? 36 : 32); size_t dashes = dashed ? 4 : 0; keys++;)
    RWS_BOUND(end <= b->size);
    for (unsigned j = 0; j < 16; j++) {
      RWS_BOUND(key == first + j);
      RWS_BOUND(at + 2 * (16 - j) + dashes == end);
      if (dashed && (j == 4 || j == 6 || j == 8 || j == 10)) {
        RWS_TRUSTED_BOUND(dashes > 0, "there are four of them");
        RWS_GHOST(dashes--;)
        dest[at++] = '-';
      }
      unsigned byte = r->raw_cur[key++];
      dest[at++] = (uint8_t) alphabet[byte >> 4];
      dest[at++] = (uint8_t) alphabet[byte & 15];
    }
    RWS_BOUND(at <= end);
  }
  if (at != b->size || key != packed)
    rws_corrupt("invalid hex block");
}

/* Inner numeric blocks have no feature bits or history. The enclosing
   output doubles as scratch space, including the slack for unpacking. */
static bool numeric_block(const rws_block* b, unsigned width, size_t room)
{
  return b->filter <= RWS_FILTER_PACK8 && b->codec <= RWS_CODEC_ZSTD &&
         (b->filter == RWS_FILTER_NONE || rws_filter_width(b->filter) == width) &&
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

  for (size_t i = 0; i < runs; i++) {
    RWS_BOUND(RWS_ROOM(dest) >= count * width);
    uint32_t length;
    memcpy(&length, sizes + i * 4, 4);
    if (!length || length > count)
      rws_corrupt("invalid run length");
    count -= length;
    const uint8_t* value = values + i * width;
    if (width == 8) {
      for (size_t j = 0; j < length; j++, dest += 8) {
        RWS_BOUND(RWS_ROOM(dest) >= (count + length - j) * 8);
        memcpy(dest, value, 8);
      }
    } else {
      for (size_t j = 0; j < length; j++, dest += 4) {
        RWS_BOUND(RWS_ROOM(dest) >= (count + length - j) * 4);
        memcpy(dest, value, 4);
      }
    }
  }
  if (count)
    rws_corrupt("incomplete runs");
}

/* The two inner blocks have no feature bits or history. Decode into
   the codes buffer, using the output as temporary space until both
   streams have been read. */
void rws_decode_exceptions(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest, const uint8_t* key)
{
  RWS_TRUSTED_BOUND(n % width == 0, "the header of the block was checked for that");
  size_t header = key ? 8 : width + 2;
  if (bytes <= header)
    rws_corrupt("invalid sparse block");
  RWS_BOUND(bytes >= width);
  uint16_t exceptions;
  memcpy(&exceptions, r->work + (key ? 2 : width), 2);
  size_t count = n / width;
  RWS_BOUND(count * width <= n);
  if (!exceptions || exceptions > count / 3)
    rws_corrupt("invalid exception count");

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
  rws_read_block_data(&child, &positions, gaps);

  rws_block replacements;
  rws_read_block_header(&child, &replacements);
  if (!numeric_block(&replacements, width, n) ||
      (replacements.size != width && replacements.size != exceptions * width) ||
      replacements.stored_size != (size_t) (child.raw_end - child.raw_cur))
    rws_corrupt("invalid exception values");
  RWS_BOUND(replacements.filtered_size + RWS_PACK_SLACK <= n);
  rws_read_block_data(&child, &replacements, values);

  /* A gap counts unchanged elements after the previous exception.
     Check every position before scattering the values. */
  child.cur = gaps;
  child.end = gaps + positions.size;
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
  RWS_TRUSTED_BOUND(r->work_room >= width, "this was checked above, and nothing since is given this reader to change");
  if (key) {
    memcpy(dest, key, n);
  } else if (width == 8) {
    uint64_t base;
    memcpy(&base, r->work, 8);
    for (size_t i = 0; i < n; i += 8)
      memcpy(dest + i, &base, 8);
  } else {
    uint32_t base;
    memcpy(&base, r->work, 4);
    for (size_t i = 0; i < n; i += 4)
      memcpy(dest + i, &base, 4);
  }
  size_t stride = replacements.size == width ? 0 : width;
  if (width == 8) {
    for (size_t i = 0; i < exceptions; i++)
      memcpy(dest + offsets[i] * 8, values + i * stride, 8);
  } else {
    for (size_t i = 0; i < exceptions; i++)
      memcpy(dest + offsets[i] * 4, values + i * stride, 4);
  }
}

/* The last word read by unpack_bits() can extend past the stream. */
RWS_TAKES(work, size + RWS_PACK_SLACK)
static void pad_packed(uint8_t* work, size_t size)
{
  memset(work + size, 0, RWS_PACK_SLACK);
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
      unsigned stride = r->raw_cur[0];
      if (b->stored_size <= 1 || stride < 2 || stride > RWS_MAX_STRING_STRIDE)
        rws_corrupt("invalid string planes");
      ok = rws_zstd_decompress(r->decoder, r->raw_cur + 1, b->stored_size - 1, r->work, b->size);
      if (ok) {
        size_t at = 0;
        for (size_t j = 0; j < stride; j++)
          for (size_t i = j; i < b->size; i += stride) {
            RWS_TRUSTED_BOUND(!stride || at < b->size, "each byte of the block is come to once");
            dest[i] = r->work[at++];
          }
      }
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

  RWS_TRUSTED_BOUND(
    b->filter == RWS_FILTER_NONE || rws_filter_width(b->filter) == 4 || rws_filter_width(b->filter) == 8,
    "the table of filters has no other width, and a tag without one was rejected"
  );
  switch (b->filter) {
  case RWS_FILTER_RLE4:
  case RWS_FILTER_RLE8:
    decode_runs(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_DOMINANT4:
  case RWS_FILTER_DOMINANT8:
    rws_decode_exceptions(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest, NULL);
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
      rws_decode_derived(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    } else {
      if (!rws_has_feature(r->block_versions, RWS_VERSION_COLUMNS))
        rws_corrupt("invalid column transform");
      rws_decode_columns(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    }
    break;
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_PREDICT8:
    rws_decode_prediction(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_PALETTE4:
  case RWS_FILTER_PALETTE8:
    pad_packed(r->work, b->filtered_size);
    rws_decode_palette(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_FLOAT32:
    rws_decode_float32(r, b->filtered_size, b->size, dest);
    break;
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_DELTA8:
    pad_packed(r->work, b->filtered_size);
    rws_decode_delta(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PATCHES8:
    pad_packed(r->work, b->filtered_size);
    rws_decode_patches(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_SHUFFLE4:
  case RWS_FILTER_SHUFFLE8:
    RWS_TRUSTED_BOUND(b->filtered_size == b->size, "only a filter that packs, or has a size of its own, changes it");
    rws_unshuffle(r->work, dest, b->size, rws_filter_width(b->filter));
    break;
  case RWS_FILTER_PACK4:
  case RWS_FILTER_PACK8:
    RWS_TRUSTED_BOUND(
      b->packing.bits <= 32 &&
        b->filtered_size == (b->size / rws_filter_width(b->filter) * b->packing.bits + 7) / 8,
      "rws_read_block_header() rejects more bits, and gives a packed block the size of its codes"
    );
    pad_packed(r->work, b->filtered_size);
    rws_unpack(r->work, b->size, rws_filter_width(b->filter), &b->packing, r->codes, dest);
    break;
  default:
    break;
  }
}

/* Why there is as much at each of the streams below as 'size' says. */
#define RWS_STREAMS "a stream is set along with its size, and both go on by the same number"

/* Reverse the gathering before any item is read. Nested blocks use only
   the original filters. Give them a bounded input and no feature bits. */
RWS_TAKES(dest, b->size) RWS_REQUIRES(r->work_room >= RWS_BLOCK_SIZE + RWS_PACK_SLACK) RWS_STEADY(b)
RWS_REQUIRES(r != 0)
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

  const uint8_t* stream[RWS_RECORD_PARTS] = { NULL };
  size_t size[RWS_RECORD_PARTS] = { 0 };
  size_t total = 0;
  for (unsigned i = 0; i < RWS_RECORD_PARTS; i++) {
    RWS_BOUND(total <= b->size);
    if (!(mask & (1u << i)))
      continue;
    rws_block part;
    rws_read_block_header(&child, &part);
    if (part.codec > RWS_CODEC_ZSTD || part.filter > RWS_FILTER_PACK8)
      rws_corrupt("invalid record block");
    if (i == RWS_RECORD_MAP) {
      if (part.size % 4 || part.size > b->size)
        rws_corrupt("invalid record map");
    } else if (total + part.size > b->size) {
      rws_corrupt("invalid record streams");
    }
    RWS_GHOST(size_t next = i == RWS_RECORD_MAP ? total : total + part.size;)
    RWS_BOUND(next <= b->size);
    RWS_BOUND(part.filtered_size <= part.size);
    uint8_t* data = i == RWS_RECORD_MAP ? r->records : r->records + RWS_BLOCK_SIZE + total;
    rws_read_block_data(&child, &part, data);
    stream[i] = data;
    size[i] = part.size;
    if (i != RWS_RECORD_MAP)
      total += part.size;
    RWS_BOUND(total == next);
  }

  if (total != b->size || child.raw_cur != child.raw_end)
    rws_corrupt("invalid record streams");

  size_t stride = 0;
  if (adjacent) {
    /* Reuse the block scratch now that every child has been decoded.
       The record map gives the number of equal-sized columns. */
    size_t columns = size[RWS_RECORD_MAP] / 4;
    if (columns < 2 || size[RWS_RECORD_INTEGER] % (4 * columns))
      rws_corrupt("invalid adjacent column length");
    stride = size[RWS_RECORD_INTEGER] / columns;
    const uint8_t* src = stream[RWS_RECORD_INTEGER];
    for (size_t i = 0; i < stride; i += 4) {
      uint32_t value = 0;
      for (size_t j = 0; j < columns; j++) {
        RWS_GHOST(if (size[RWS_RECORD_INTEGER] % (4 * columns) == 0) {)
          RWS_TRUSTED_BOUND(RWS_ROOM(src) >= 4, "'stride' bytes of each column are all of the stream");
          RWS_TRUSTED_BOUND(RWS_ROOM(r->work + stride * j + i) >= 4, "the same, and no stream is larger than a block");
        RWS_GHOST(})
        uint32_t difference;
        memcpy(&difference, src, 4);
        value += difference;
        memcpy(r->work + stride * j + i, &value, 4);
        src += 4;
      }
    }
    stream[RWS_RECORD_INTEGER] = r->work;
  }
  RWS_GHOST(size_t left = b->size;)
  for (size_t j = 0; j < size[RWS_RECORD_MAP]; j += 4) {
    RWS_BOUND(RWS_ROOM(dest) >= left);
    RWS_TRUSTED_BOUND(RWS_ROOM(stream[RWS_RECORD_MAP] + j) >= 4, "the size of the map was checked to be a multiple of 4");
    uint32_t entry;
    memcpy(&entry, stream[RWS_RECORD_MAP] + j, 4);
    size_t gap = entry >> 12;
    size_t length = entry & RWS_RECORD_LENGTH_MASK;
    unsigned i = (entry & 3) + RWS_RECORD_LOGICAL;
    if (adjacent && length != stride)
      rws_corrupt("invalid adjacent column length");
    if (!length || (i == RWS_RECORD_ID && length != 4) || (i == RWS_RECORD_DOUBLE && length % 8) ||
        gap > size[RWS_RECORD_BYTES] || length > size[i])
      rws_corrupt("invalid record map");
    RWS_TRUSTED_BOUND(RWS_ROOM(stream[RWS_RECORD_BYTES]) >= size[RWS_RECORD_BYTES], RWS_STREAMS);
    RWS_TRUSTED_BOUND(RWS_ROOM(stream[i]) >= size[i], RWS_STREAMS);
    RWS_TRUSTED_BOUND(gap + length <= left, "all the streams together are as large as the block");
    RWS_GHOST(left -= gap + length;)
    memcpy(dest, stream[RWS_RECORD_BYTES], gap);
    stream[RWS_RECORD_BYTES] += gap;
    size[RWS_RECORD_BYTES] -= gap;
    dest += gap;
    memcpy(dest, stream[i], length);
    stream[i] += length;
    size[i] -= length;
    dest += length;
  }

  for (unsigned i = RWS_RECORD_LOGICAL; i < RWS_RECORD_PARTS; i++)
    if (size[i])
      rws_corrupt("invalid record map");
  RWS_TRUSTED_BOUND(RWS_ROOM(stream[RWS_RECORD_BYTES]) >= size[RWS_RECORD_BYTES], RWS_STREAMS);
  RWS_TRUSTED_BOUND(size[RWS_RECORD_BYTES] <= left, "all the streams together are as large as the block");
  memcpy(dest, stream[RWS_RECORD_BYTES], size[RWS_RECORD_BYTES]);
}
