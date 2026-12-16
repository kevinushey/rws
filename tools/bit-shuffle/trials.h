/* Included in rws-compress.c by hooks.patch, only in the experimental build. */
#include "transpose.h"

/* A separate frame per bit, including each byte plane's tail with its
   eighth frame. Stop when the output would no longer fit the block. */
static size_t bit_frames(rws_zstd_encoder* encoder, const uint8_t* bits, size_t n, unsigned width, uint8_t* dest)
{
  size_t plane = n / width;
  size_t used = 0;
  for (size_t offset = 0; offset < n; offset += plane) {
    for (unsigned j = 0; j < 8; j++) {
      size_t bytes = plane / 8 + (j == 7 ? plane % 8 : 0);
      size_t size = rws_zstd_compress(encoder, bits + offset + j * (plane / 8), bytes, dest + used, n - used);
      if (!size || used + size >= n)
        return 0;
      used += size;
    }
  }
  return used;
}

/* Force one layout instead of searching. Use the uncompressed input
   when even the requested layout cannot beat storing it verbatim. */
static size_t force_layout(
  rws_writer* w,
  const char* mode,
  const uint8_t* data,
  size_t n,
  unsigned width,
  bool emit
) {
  rws_block_workspace* space = &w->workspace;
  const uint8_t* source = data;
  uint8_t* bytes = (uint8_t*) space->wholes;
  uint8_t* bits = (uint8_t*) space->codes;
  uint8_t* frame = space->work + RWS_BLOCK_HEADER_MAX;
  rws_encoding best = { data, n, RWS_CODEC_STORED, RWS_FILTER_NONE };
  rws_encoding test = { frame, 0, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
  if (strcmp(mode, "raw")) {
    rws_shuffle(data, bytes, n, width);
    source = bytes;
    test.filter = width == 4 ? RWS_FILTER_SHUFFLE4 : RWS_FILTER_SHUFFLE8;
    if (strcmp(mode, "byte")) {
      transpose_planes(bytes, bits, n, width, false);
      source = bits;
      test.codec = RWS_CODEC_BIT;
    }
  }
  test.size = !strcmp(mode, "planes") ? bit_frames(space->encoder, source, n, width, frame)
                                     : rws_zstd_compress(space->encoder, source, n, frame, n);
  if (test.size)
    consider(&best, &test, n, NULL);
  uint8_t header[RWS_BLOCK_HEADER_MAX];
  size_t length = rws_encode_block_header(header, n, &best, NULL);
  if (emit) {
    w->versions |= rws_block_version(&best, NULL);
    rws_writer_write(w, header, length);
    rws_writer_write(w, best.data, best.size);
  }
  return length + best.size;
}

/* Reuse the packing buffers after all normal whole-block trials. Keep
   the best encoding while comparing both ways of framing the same data. */
static void try_bits(
  rws_block_workspace* space,
  block_search* search,
  const char* mode,
  const uint8_t* data,
  unsigned width
) {
  size_t n = search->n;
  uint8_t* bytes = (uint8_t*) space->wholes;
  uint8_t* bits = (uint8_t*) space->codes;
  uint8_t* dest = candidate_buffer(search);
  const size_t sample = 8192;
  if (strcmp(mode, "full") && n >= 4 * sample) {
    for (size_t i = 0; i < 4; i++)
      memcpy(dest + i * (sample / 4), data + i * (n / width / 4) * width, sample / 4);
    rws_shuffle(dest, bytes, sample, width);
    transpose_planes(bytes, bits, sample, width, false);
    size_t probe = rws_zstd_compress(space->encoder, bits, sample, dest, 2 * sample);
    bool skip = !probe || (double) probe / sample >= (double) (search->length + search->best.size) / n;
    if (!strcmp(mode, "trace"))
      fprintf(stderr, "%s\n", skip ? "skip" : "try");
    if (skip)
      return;
  }

  rws_shuffle(data, bytes, n, width);
  transpose_planes(bytes, bits, n, width, false);
  unsigned filter = width == 4 ? RWS_FILTER_SHUFFLE4 : RWS_FILTER_SHUFFLE8;
  size_t size = rws_zstd_compress(space->encoder, bits, n, dest, n);
  consider_filter(search, dest, size, RWS_CODEC_BIT, filter, NULL);
  if (!strcmp(mode, "one"))
    return;
  dest = candidate_buffer(search);
  size = bit_frames(space->encoder, bits, n, width, dest);
  consider_filter(search, dest, size, RWS_CODEC_BIT, filter, NULL);
}
