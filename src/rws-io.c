#include <errno.h>
#include <stdlib.h>

#ifdef _WIN32
# include <process.h>
# include <windows.h>
#else
# include <sys/types.h>
# include <unistd.h>
#endif

#include "rws-internal.h"

/* ---- platform ---- */

static int process_id(void)
{
#ifdef _WIN32
  return _getpid();
#else
  return (int) getpid();
#endif
}

static bool replace_file(const char* from, const char* to)
{
#ifdef _WIN32
  /* rename() on Windows fails when the destination exists */
  return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0;
#else
  return rename(from, to) == 0;
#endif
}

static bool file_size(FILE* file, uint64_t* size)
{
#ifdef _WIN32
  if (_fseeki64(file, 0, SEEK_END) != 0)
    return false;

  __int64 end = _ftelli64(file);
  if (end < 0 || _fseeki64(file, 0, SEEK_SET) != 0)
    return false;
#else
  if (fseeko(file, 0, SEEK_END) != 0)
    return false;

  off_t end = ftello(file);
  if (end < 0 || fseeko(file, 0, SEEK_SET) != 0)
    return false;
#endif

  *size = (uint64_t) end;
  return true;
}

/* ---- writer ---- */

void rws_writer_open_file(rws_writer* w, const char* path)
{
  size_t length = strlen(path);
  w->path = malloc(length + 1);
  w->temp_path = malloc(length + 32);
  w->buffer = malloc(RWS_BUFFER_SIZE);
  if (w->path == NULL || w->temp_path == NULL || w->buffer == NULL)
    Rf_error("rws: cannot allocate memory");

  memcpy(w->path, path, length + 1);
  snprintf(w->temp_path, length + 32, "%s.%d.tmp", path, process_id());
  w->capacity = RWS_BUFFER_SIZE;

  w->file = fopen(w->temp_path, "wb");
  if (w->file == NULL)
    Rf_error("rws: cannot open '%s' for writing: %s", w->temp_path, strerror(errno));

  /* the writer does its own buffering */
  setvbuf(w->file, NULL, _IONBF, 0);
}

void rws_writer_open_memory(rws_writer* w)
{
  w->buffer = malloc(RWS_BUFFER_SIZE);
  if (w->buffer == NULL)
    Rf_error("rws: cannot allocate memory");

  w->capacity = RWS_BUFFER_SIZE;
}

static void writer_write(rws_writer* w, const void* data, size_t n)
{
  if (n != 0 && fwrite(data, 1, n, w->file) != n)
    Rf_error("rws: cannot write to '%s': %s", w->temp_path, strerror(errno));
}

static void writer_flush(rws_writer* w)
{
  writer_write(w, w->buffer, w->size);
  w->size = 0;
}

static void writer_grow(rws_writer* w, size_t n)
{
  size_t capacity = w->capacity * 2;
  if (capacity - w->size < n)
    capacity = w->size + n;

  uint8_t* buffer = realloc(w->buffer, capacity);
  if (buffer == NULL)
    Rf_error("rws: cannot allocate a buffer of %.0f bytes", (double) capacity);

  w->buffer = buffer;
  w->capacity = capacity;
}

void rws_writer_reserve(rws_writer* w, size_t n)
{
  if (w->capacity - w->size >= n)
    return;

  if (w->file != NULL)
    writer_flush(w);
  else
    writer_grow(w, n);
}

void rws_put_bytes(rws_writer* w, const void* data, size_t n)
{
  if (n == 0)
    return;

  if (w->file != NULL && n >= w->capacity) {
    /* a large payload goes straight to the file, without a copy */
    writer_flush(w);
    writer_write(w, data, n);
    return;
  }

  if (w->capacity - w->size < n) {
    if (w->file != NULL)
      writer_flush(w);
    else
      writer_grow(w, n);
  }

  memcpy(w->buffer + w->size, data, n);
  w->size += n;
}

void rws_writer_commit_file(rws_writer* w)
{
  writer_flush(w);

  FILE* file = w->file;
  w->file = NULL;
  if (fclose(file) != 0)
    Rf_error("rws: cannot write to '%s': %s", w->temp_path, strerror(errno));

  if (!replace_file(w->temp_path, w->path))
    Rf_error("rws: cannot move '%s' to '%s'", w->temp_path, w->path);

  /* the temporary file is gone, so rws_writer_close() must not remove it */
  free(w->temp_path);
  w->temp_path = NULL;
}

SEXP rws_writer_commit_memory(rws_writer* w)
{
  SEXP bytes = Rf_allocVector(RAWSXP, (R_xlen_t) w->size);
  if (w->size != 0)
    memcpy(RAW(bytes), w->buffer, w->size);

  return bytes;
}

void rws_writer_close(rws_writer* w)
{
  if (w->file != NULL)
    fclose(w->file);

  if (w->temp_path != NULL)
    remove(w->temp_path);

  free(w->buffer);
  free(w->path);
  free(w->temp_path);
  rws_table_free(&w->table);
  memset(w, 0, sizeof(*w));
}

/* ---- reader ---- */

void rws_corrupt(const char* what)
{
  Rf_error("rws: input is corrupt or truncated (%s)", what);
}

void rws_reader_open_file(rws_reader* r, const char* path)
{
  r->file = fopen(path, "rb");
  if (r->file == NULL)
    Rf_error("rws: cannot open '%s' for reading: %s", path, strerror(errno));

  setvbuf(r->file, NULL, _IONBF, 0);
  if (!file_size(r->file, &r->input_size))
    Rf_error("rws: cannot determine the size of '%s'", path);

  r->buffer = malloc(RWS_BUFFER_SIZE);
  if (r->buffer == NULL)
    Rf_error("rws: cannot allocate memory");

  r->cur = r->buffer;
  r->end = r->buffer;
}

void rws_reader_open_memory(rws_reader* r, const void* data, size_t size)
{
  r->cur = data;
  r->end = r->cur + size;
  r->input_size = size;
}

void rws_reader_close(rws_reader* r)
{
  if (r->file != NULL)
    fclose(r->file);

  free(r->buffer);
  free(r->scratch);
  memset(r, 0, sizeof(*r));
}

static void reader_read(rws_reader* r, void* data, size_t n)
{
  if (fread(data, 1, n, r->file) != n)
    rws_corrupt(ferror(r->file) ? "read error" : "unexpected end of input");
}

void rws_reader_fill(rws_reader* r, size_t n)
{
  if (r->file == NULL)
    rws_corrupt("unexpected end of input");

  size_t available = (size_t) (r->end - r->cur);
  memmove(r->buffer, r->cur, available);
  r->cur = r->buffer;
  r->end = r->buffer + available;

  while (available < n) {
    size_t count = fread(r->buffer + available, 1, RWS_BUFFER_SIZE - available, r->file);
    if (count == 0)
      rws_corrupt(ferror(r->file) ? "read error" : "unexpected end of input");

    available += count;
    r->end = r->buffer + available;
  }
}

void rws_get_bytes(rws_reader* r, void* data, size_t n)
{
  size_t available = (size_t) (r->end - r->cur);
  if (n <= available) {
    memcpy(data, r->cur, n);
    r->cur += n;
    return;
  }

  if (r->file == NULL)
    rws_corrupt("unexpected end of input");

  memcpy(data, r->cur, available);
  r->cur = r->end;
  data = (uint8_t*) data + available;
  n -= available;

  if (n >= RWS_BUFFER_SIZE) {
    /* a large payload is read straight into its destination */
    reader_read(r, data, n);
    return;
  }

  rws_reader_fill(r, n);
  memcpy(data, r->cur, n);
  r->cur += n;
}

const void* rws_get_span(rws_reader* r, size_t n)
{
  if (n > (size_t) (r->end - r->cur)) {
    if (n > RWS_BUFFER_SIZE) {
      if (n > r->scratch_capacity) {
        uint8_t* scratch = realloc(r->scratch, n);
        if (scratch == NULL)
          Rf_error("rws: cannot allocate a buffer of %.0f bytes", (double) n);

        r->scratch = scratch;
        r->scratch_capacity = n;
      }

      rws_get_bytes(r, r->scratch, n);
      return r->scratch;
    }

    rws_reader_fill(r, n);
  }

  const void* span = r->cur;
  r->cur += n;
  return span;
}
