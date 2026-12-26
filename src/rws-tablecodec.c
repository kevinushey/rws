#include <string.h>

#include "rws-tablecodec.h"
#include "rws-zstd.h"

/*
 * A stand-in for the model of a table: each column on its own, its
 * values as varints in pieces of CHUNK_ROWS rows, each piece through
 * Zstandard. It is here so that everything around the coder can be built
 * and tested, and is to be replaced whole.
 *
 *   piece    varint: the bytes of its varints
 *            varint: the bytes of its frame, or zero if the varints follow
 *                    as they are
 *            the frame, or the varints
 *
 *   value    varint 0 for a missing one, or else one more than the value
 *            with its sign in the low bit
 */
#define CHUNK_ROWS ((size_t) 32768)
#define VARINT_MAX 10

bool rws_tc_reserve(const rws_tc_host* host, rws_tc_output* out, size_t n)
{
  if (out->capacity - out->size >= n)
    return true;

  size_t capacity = out->capacity < 4096 ? 4096 : 2 * out->capacity;
  if (capacity - out->size < n)
    capacity = out->size + n;

  uint8_t* bytes = host->allocate(host->self, capacity);
  if (bytes == NULL)
    return false;

  if (out->size != 0)
    memcpy(bytes, out->bytes, out->size);
  if (out->bytes != NULL)
    host->release(host->self, out->bytes);
  out->bytes = bytes;
  out->capacity = capacity;
  return true;
}

static uint8_t* put_varint(uint8_t* at, uint64_t value)
{
  while (value >= 0x80) {
    *at++ = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  *at++ = (uint8_t) value;
  return at;
}

/* The varint at 'at', which ends before 'end', or NULL if there is none. */
static const uint8_t* get_varint(const uint8_t* at, const uint8_t* end, uint64_t* value)
{
  uint64_t result = 0;
  for (unsigned shift = 0; shift < 64; shift += 7) {
    if (at == end)
      return NULL;

    uint8_t byte = *at++;
    if (shift == 63 && byte > 1)
      return NULL;

    result |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0) {
      *value = result;
      return at;
    }
  }
  return NULL;
}

/* The largest value has no code: its code would be that of a missing one. */
static bool has_code(int64_t value)
{
  return value != INT64_MAX;
}

static uint64_t code_of(int64_t value)
{
  if (value == RWS_TC_MISSING)
    return 0;

  uint64_t bits = (uint64_t) value;
  return ((bits << 1) ^ (value < 0 ? UINT64_MAX : 0)) + 1;
}

static int64_t value_of(uint64_t code)
{
  if (code == 0)
    return RWS_TC_MISSING;

  uint64_t bits = code - 1;
  return (int64_t) ((bits >> 1) ^ (bits & 1 ? UINT64_MAX : 0));
}

static bool encode_column(
  const rws_tc_host* host,
  const int64_t* values,
  size_t nrow,
  uint8_t* plain,
  uint8_t* frame,
  rws_tc_output* out
) {
  /* no poll from here on: the encoder is not the host's to free */
  rws_zstd_encoder* encoder = rws_zstd_encoder_create();
  if (encoder == NULL)
    return false;

  bool done = true;
  for (size_t start = 0; start < nrow && done; start += CHUNK_ROWS) {
    size_t rows = nrow - start < CHUNK_ROWS ? nrow - start : CHUNK_ROWS;
    uint8_t* end = plain;
    for (size_t i = 0; i < rows; i++)
      end = put_varint(end, code_of(values[start + i]));

    size_t size = (size_t) (end - plain);
    size_t packed = rws_zstd_compress(encoder, plain, size, frame, size - 1);
    done = rws_tc_reserve(host, out, 2 * VARINT_MAX + size);
    if (done) {
      uint8_t* at = put_varint(out->bytes + out->size, size);
      at = put_varint(at, packed);
      memcpy(at, packed != 0 ? frame : plain, packed != 0 ? packed : size);
      out->size = (size_t) (at - out->bytes) + (packed != 0 ? packed : size);
    }
  }

  rws_zstd_encoder_free(encoder);
  return done;
}

bool rws_tc_encode(
  const rws_tc_host* host,
  const rws_tc_column* columns,
  size_t ncol,
  size_t nrow,
  rws_tc_output* out
) {
  for (size_t j = 0; j < ncol; j++) {
    for (size_t i = 0; i < nrow; i++) {
      if (!has_code(columns[j].values[i]))
        return false;
    }
  }

  uint8_t* plain = host->allocate(host->self, CHUNK_ROWS * VARINT_MAX);
  uint8_t* frame = host->allocate(host->self, CHUNK_ROWS * VARINT_MAX);
  if (plain == NULL || frame == NULL)
    return false;

  for (size_t j = 0; j < ncol; j++) {
    host->poll(host->self);
    if (!encode_column(host, columns[j].values, nrow, plain, frame, out))
      return false;
  }

  host->release(host->self, frame);
  host->release(host->self, plain);
  return true;
}

/* The pieces of one column, from 'at'. Returns where they end, or NULL. */
static const uint8_t* decode_column(
  rws_zstd_decoder* decoder,
  const uint8_t* at,
  const uint8_t* end,
  int64_t* values,
  size_t nrow,
  uint8_t* plain
) {
  for (size_t start = 0; start < nrow; start += CHUNK_ROWS) {
    size_t rows = nrow - start < CHUNK_ROWS ? nrow - start : CHUNK_ROWS;
    uint64_t size, packed;
    at = get_varint(at, end, &size);
    if (at == NULL || size < rows || size > rows * VARINT_MAX)
      return NULL;
    at = get_varint(at, end, &packed);
    if (at == NULL || packed >= size)
      return NULL;

    size_t stored = packed != 0 ? (size_t) packed : (size_t) size;
    if (stored > (size_t) (end - at))
      return NULL;

    const uint8_t* from = at;
    if (packed != 0) {
      if (!rws_zstd_decompress(decoder, at, stored, plain, (size_t) size))
        return NULL;
      from = plain;
    }
    at += stored;

    const uint8_t* last = from + size;
    for (size_t i = 0; i < rows; i++) {
      uint64_t code;
      from = get_varint(from, last, &code);
      if (from == NULL)
        return NULL;
      values[start + i] = value_of(code);
    }
    if (from != last)
      return NULL;
  }
  return at;
}

bool rws_tc_decode(
  const rws_tc_host* host,
  const uint8_t* bytes,
  size_t size,
  rws_tc_column* columns,
  size_t ncol,
  size_t nrow
) {
  uint8_t* plain = host->allocate(host->self, CHUNK_ROWS * VARINT_MAX);
  if (plain == NULL)
    return false;

  const uint8_t* at = bytes;
  const uint8_t* end = bytes + size;
  for (size_t j = 0; j < ncol && at != NULL; j++) {
    host->poll(host->self);

    /* no poll while it is held: it is not the host's to free */
    rws_zstd_decoder* decoder = rws_zstd_decoder_create();
    if (decoder == NULL)
      return false;
    at = decode_column(decoder, at, end, columns[j].values, nrow, plain);
    rws_zstd_decoder_free(decoder);
  }

  host->release(host->self, plain);
  return at == end;
}
