#include "rws-internal.h"

/* A single insertion or deletion leaves equal chunks at the same
   distance from either the start or the end of the source. Testing
   just those two offsets needs no hash table or rolling hash. */
enum { LITERAL, FROM_START, FROM_END };
#define MAX_CHUNKS (RWS_VECTOR_CHUNKS_MAX / RWS_VECTOR_CHUNK_SIZE)

static const uint8_t* chunk_source(
  const rws_payload* source,
  size_t size,
  size_t offset,
  size_t n,
  uint8_t code
) {
  const uint8_t* bytes = source->data;
  if (code == FROM_START && offset + n <= source->size)
    return bytes + offset;
  if (code == FROM_END && size - offset <= source->size)
    return bytes + (source->size - (size - offset));
  return NULL;
}

static size_t chunk_bytes(size_t remaining)
{
  return remaining < RWS_VECTOR_CHUNK_SIZE ? remaining : RWS_VECTOR_CHUNK_SIZE;
}

/* Reading one run at a time lets the decoder put a whole block in
   its final location, even when the run ends with a short chunk. */
static size_t run_bytes(const uint8_t* map, size_t size, size_t offset)
{
  size_t end = offset;
  uint8_t code = map[offset / RWS_VECTOR_CHUNK_SIZE];
  do {
    end += chunk_bytes(size - end);
  } while (end < size && map[end / RWS_VECTOR_CHUNK_SIZE] == code);
  return end - offset;
}

/* Compress adjacent literals together. The unmodified input can be
   borrowed as usual. Only the completed vector enters the histories. */
static size_t literal_runs(
  rws_writer* w,
  const uint8_t* data,
  size_t size,
  unsigned width,
  const uint8_t* map,
  bool emit
) {
  rws_prediction saved = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  size_t cost = 0;
  for (size_t offset = 0; offset < size;) {
    size_t n = run_bytes(map, size, offset);
    if (map[offset / RWS_VECTOR_CHUNK_SIZE] == LITERAL) {
      if (emit)
        rws_compress_payload(w, data + offset, n, width, true);
      else
        cost += rws_payload_cost(w, data + offset, n, width, SIZE_MAX);
    }
    offset += n;
  }
  w->prediction = saved;
  return cost;
}

bool rws_write_vector_chunks(
  rws_writer* w,
  const uint8_t* data,
  size_t length,
  size_t size,
  uint8_t kind,
  unsigned width
) {
  const rws_payload* source = &w->histories.chunk_source;
  if (source->kind != kind || w->in_data_table || size > RWS_VECTOR_CHUNKS_MAX)
    return false;

  /* Two runs can reuse the same source bytes, making a larger vector
     than the stream so far could restore. The map itself may compress
     to almost nothing. Count only bytes already committed to output. */
  if (size > source->size &&
      w->output_size + w->borrowed_size < (size + RWS_MAX_EXPANSION - 1) / RWS_MAX_EXPANSION)
    return false;

  uint8_t map[MAX_CHUNKS];
  size_t chunks = 0, copied = 0;
  for (size_t offset = 0; offset < size; offset += RWS_VECTOR_CHUNK_SIZE) {
    size_t n = chunk_bytes(size - offset);
    uint8_t code = LITERAL;
    const uint8_t* start = chunk_source(source, size, offset, n, FROM_START);
    if (start && memcmp(start, data + offset, n) == 0) {
      code = FROM_START;
    } else if (source->size != size) {
      const uint8_t* end = chunk_source(source, size, offset, n, FROM_END);
      if (end && memcmp(end, data + offset, n) == 0)
        code = FROM_END;
    }
    map[chunks++] = code;
    if (code != LITERAL)
      copied += n;
  }

  /* Avoid extra compression passes for occasional matches. On aligned
     numeric copies derived prediction can already give tiny residuals.
     Check the actual first block, since its key may have been evicted. */
  if (copied * 4 < size)
    return false;
  size_t ordinary = 0;
  if (w->prediction.derived_rows && source->size == size) {
    ordinary = rws_payload_cost(w, data, size, width, 0);
    if (ordinary < 512)
      return false;
  }

  /* Only the ordinary vector can use its original row positions.
     Once its measured cost exceeds the complete alternative, the
     remaining blocks cannot change the outcome. */
  size_t cost = chunks + 2 * RWS_VARINT_MAX + RWS_BLOCK_HEADER_MAX;
  cost += literal_runs(w, data, size, width, map, false);
  if (ordinary <= cost && (ordinary == 0 || size > RWS_BLOCK_SIZE))
    ordinary = rws_payload_cost(w, data, size, width, cost);
  if (cost >= ordinary)
    return false;

  w->versions |= RWS_VERSION_VECTOR_CHUNKS;
  rws_put_varint(w, RWS_VECTOR_CHUNKS_MARKER);
  rws_put_varint(w, length);
  rws_put_bytes(w, map, chunks);
  rws_category(w, width == 1 ? RWS_STAT_raw : RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  literal_runs(w, data, size, width, map, true);
  rws_writer_progress(w, copied);
  return true;
}

void rws_read_vector_chunks(rws_reader* r, uint8_t* data, size_t size)
{
  uint8_t map[MAX_CHUNKS];
  rws_get_bytes(r, map, (size + RWS_VECTOR_CHUNK_SIZE - 1) / RWS_VECTOR_CHUNK_SIZE);
  size_t copied = 0;
  for (size_t offset = 0; offset < size;) {
    size_t n = run_bytes(map, size, offset);
    uint8_t code = map[offset / RWS_VECTOR_CHUNK_SIZE];
    if (code == LITERAL) {
      rws_get_bytes(r, data + offset, n);
    } else {
      const uint8_t* from = chunk_source(&r->histories.chunk_source, size, offset, n, code);
      if (from == NULL)
        rws_corrupt("invalid vector chunk offset");
      memcpy(data + offset, from, n);
      copied += n;
    }
    offset += n;
  }
  r->unpolled += copied;
  rws_reader_poll(r);
}
