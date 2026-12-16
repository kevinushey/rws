#include <stdlib.h>

#include "rws-internal.h"

static void read_records(rws_reader* r, const rws_block* b, uint8_t* dest);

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
    if (b->codec == RWS_CODEC_STRING_PLANES) {
      unsigned stride = r->raw_cur[0];
      if (b->stored_size <= 1 || stride < 2 || stride > RWS_MAX_STRING_STRIDE)
        rws_corrupt("invalid string planes");
      ok = rws_zstd_decompress(r->decoder, r->raw_cur + 1, b->stored_size - 1, r->work, b->size);
      if (ok) {
        size_t at = 0;
        for (size_t j = 0; j < stride; j++)
          for (size_t i = j; i < b->size; i += stride)
            dest[i] = r->work[at++];
      }
    } else if (b->codec == RWS_CODEC_PREFIX) {
      uint32_t length;
      if (b->stored_size <= sizeof(length))
        rws_corrupt("invalid text prefix");
      memcpy(&length, r->raw_cur, sizeof(length));
      if (length < RWS_FILTER_MIN_SIZE || length > r->prefix.size)
        rws_corrupt("invalid text prefix");
      ok = rws_zstd_unprefix(
        r->decoder,
        r->raw_cur + sizeof(length),
        b->stored_size - sizeof(length),
        rws_prefix_suffix(&r->prefix, length, r->work),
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

  if (r->header.extensions & RWS_VERSION_PREFIX) {
    if (b->filter == RWS_FILTER_NONE && b->size >= RWS_FILTER_MIN_SIZE)
      rws_keep_prefix(&r->prefix, dest, b->size);
    else
      r->prefix.size = 0;
  }

  switch (b->filter) {
  case RWS_FILTER_DOUBLE_DICTIONARY:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_double_dictionary(r, b->filtered_size, b->size, dest);
    break;
  case RWS_FILTER_SCALES8:
    rws_decode_scales(r, b->filtered_size, b->size, dest);
    break;
  case RWS_FILTER_COLUMNS4:
  case RWS_FILTER_COLUMNS8:
    if (r->work[0] >= RWS_DERIVED_FIRST) {
      if (!(r->header.extensions & RWS_VERSION_DERIVED))
        rws_corrupt("invalid column transform");
      rws_decode_derived(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    } else {
      if (!(r->header.extensions & RWS_VERSION_COLUMNS))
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
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_palette(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_XOR64:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_xor64(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_DELTA8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_delta(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PATCHES8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_patches(r, b->filtered_size, b->size, rws_filter_width(b->filter), dest);
    break;
  case RWS_FILTER_SHUFFLE4:
  case RWS_FILTER_SHUFFLE8:
    rws_unshuffle(r->work, dest, b->size, rws_filter_width(b->filter));
    break;
  case RWS_FILTER_PACK4:
  case RWS_FILTER_PACK8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_unpack(r->work, b->size, rws_filter_width(b->filter), &b->packing, r->codes, dest);
    break;
  default:
    break;
  }
}

/* Reverse the gathering before any item is read. Nested blocks use only
   the original filters. Give them a bounded input and no version bits. */
static void read_records(rws_reader* r, const rws_block* b, uint8_t* dest)
{
  if (!rws_raw_fill(r, b->stored_size))
    rws_corrupt("unexpected end of input");
  if (r->records == NULL) {
    r->records = malloc(2 * RWS_BLOCK_SIZE);
    if (r->records == NULL)
      Rf_error("rws: cannot allocate memory");
  }

  rws_reader child = { 0 };
  child.raw_cur = r->raw_cur;
  r->raw_cur += b->stored_size;
  child.raw_end = r->raw_cur;
  child.work = r->work;
  child.decoder = r->decoder;
  child.codes = r->codes;

  unsigned mask = rws_raw_u8(&child);
  if ((mask & 3) != 3 || mask <= 3 || mask >= (1u << RWS_RECORD_PARTS))
    rws_corrupt("invalid record streams");

  const uint8_t* stream[RWS_RECORD_PARTS] = { NULL };
  size_t size[RWS_RECORD_PARTS] = { 0 };
  size_t total = 0;
  for (unsigned i = 0; i < RWS_RECORD_PARTS; i++) {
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
    uint8_t* data = i == RWS_RECORD_MAP ? r->records : r->records + RWS_BLOCK_SIZE + total;
    rws_read_block_data(&child, &part, data);
    stream[i] = data;
    size[i] = part.size;
    if (i != RWS_RECORD_MAP)
      total += part.size;
  }

  if (total != b->size || child.raw_cur != child.raw_end)
    rws_corrupt("invalid record streams");

  for (size_t j = 0; j < size[RWS_RECORD_MAP]; j += 4) {
    uint32_t entry;
    memcpy(&entry, stream[RWS_RECORD_MAP] + j, 4);
    size_t gap = entry >> 12;
    size_t length = entry & RWS_RECORD_LENGTH_MASK;
    unsigned i = (entry & 3) + RWS_RECORD_LOGICAL;
    if (!length || (i == RWS_RECORD_ID && length != 4) || (i == RWS_RECORD_DOUBLE && length % 8) ||
        gap > size[RWS_RECORD_BYTES] || length > size[i])
      rws_corrupt("invalid record map");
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
  memcpy(dest, stream[RWS_RECORD_BYTES], size[RWS_RECORD_BYTES]);
}
