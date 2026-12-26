#include <stdlib.h>
#include <string.h>

#include "rws-bytecoder.h"
#include "rws-zstd.h"

/*
 * A stand-in for the model: the last HISTORY bytes of the blocks so far,
 * which Zstandard takes for a prefix of the next. It is here so that
 * everything around the coder can be built and tested, and is to be
 * replaced whole.
 *
 * A coded block starts with a byte that says whether its frame refers to
 * the history, which it cannot while that is shorter than four bytes or
 * starts as a Zstandard dictionary does.
 */
#define HISTORY ((size_t) 2 << 20)
#define ROOM (2 * HISTORY)

enum { ALONE, WITH_HISTORY };

struct rws_bc_model {
  uint8_t* bytes; /* ROOM of them, the history at the end of the 'size' in use */
  size_t size;
  rws_zstd_encoder* encoder;
  rws_zstd_decoder* decoder;
};

rws_bc_model* rws_bc_create(void)
{
  rws_bc_model* model = calloc(1, sizeof(rws_bc_model));
  if (model == NULL)
    return NULL;

  model->bytes = malloc(ROOM);
  model->encoder = rws_zstd_encoder_create();
  model->decoder = rws_zstd_decoder_create();
  if (model->bytes == NULL || model->encoder == NULL || model->decoder == NULL) {
    rws_bc_free(model);
    return NULL;
  }
  return model;
}

void rws_bc_free(rws_bc_model* model)
{
  if (model == NULL)
    return;

  free(model->bytes);
  rws_zstd_encoder_free(model->encoder);
  rws_zstd_decoder_free(model->decoder);
  free(model);
}

static size_t history_size(const rws_bc_model* model)
{
  return model->size < HISTORY ? model->size : HISTORY;
}

static const uint8_t* history(const rws_bc_model* model)
{
  return model->bytes + model->size - history_size(model);
}

void rws_bc_learn(rws_bc_model* model, unsigned kind, const uint8_t* data, size_t n)
{
  (void) kind;
  if (n >= HISTORY) {
    memcpy(model->bytes, data + n - HISTORY, HISTORY);
    model->size = HISTORY;
    return;
  }

  if (n > ROOM - model->size) {
    size_t kept = history_size(model);
    memmove(model->bytes, history(model), kept);
    model->size = kept;
  }
  memcpy(model->bytes + model->size, data, n);
  model->size += n;
}

size_t rws_bc_encode(
  rws_bc_model* model,
  unsigned kind,
  const uint8_t* data,
  size_t n,
  uint8_t* dest,
  size_t capacity
) {
  size_t size = 0;
  if (capacity > 1) {
    size = rws_zstd_prefix(
      model->encoder,
      data,
      n,
      history(model),
      history_size(model),
      dest + 1,
      capacity - 1
    );
    dest[0] = WITH_HISTORY;
    if (size == 0) {
      size = rws_zstd_text(model->encoder, data, n, dest + 1, capacity - 1);
      dest[0] = ALONE;
    }
  }

  rws_bc_learn(model, kind, data, n);
  return size != 0 ? size + 1 : 0;
}

bool rws_bc_decode(
  rws_bc_model* model,
  unsigned kind,
  const uint8_t* data,
  size_t size,
  uint8_t* dest,
  size_t n
) {
  if (size < 2 || data[0] > WITH_HISTORY)
    return false;

  bool ok;
  if (data[0] == WITH_HISTORY)
    ok = rws_zstd_unprefix(model->decoder, data + 1, size - 1, history(model), history_size(model), dest, n);
  else
    ok = rws_zstd_decompress(model->decoder, data + 1, size - 1, dest, n);

  if (ok)
    rws_bc_learn(model, kind, dest, n);
  return ok;
}
