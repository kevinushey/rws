#if defined(__linux__) && !defined(_GNU_SOURCE)
# define _GNU_SOURCE /* O_PATH */
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>

#ifdef _WIN32
# include <io.h>
# include <process.h>
# include <sys/stat.h>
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

static bool replace_file(const rws_writer* w)
{
#ifdef _WIN32
  /* rename() on Windows fails when the destination exists */
  return MoveFileExA(w->temp_path, w->path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
  return renameat(w->directory, w->temp_path, w->directory, w->path) == 0;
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

/* ---- blocks ---- */

/* Copy a candidate at most once, even across several callbacks. An
   empty slot can still have storage left over from an earlier literal. */
static void snapshot_payload(rws_payload* entry)
{
  if (entry->size == 0 || entry->data == entry->snapshot)
    return;

  uint8_t* bytes = realloc(entry->snapshot, entry->size);
  if (bytes == NULL)
    Rf_error("rws: cannot allocate payload cache");

  entry->snapshot = bytes;
  memcpy(bytes, entry->data, entry->size);
  entry->data = bytes;
}

/* A sampled writer can borrow the same bytes as rws_put_payload().
   The reader and the full search copy them immediately.
   A skipped literal still takes a slot, but has no bytes to compare. */
void rws_remember(rws_payloads* cache, uint8_t kind, const void* data, size_t size, uint64_t hash)
{
  rws_payload* entry = &cache->slots[cache->next];
  entry->data = data;
  entry->size = size;
  entry->hash = hash;
  entry->kind = kind;
  if (!cache->sampled)
    snapshot_payload(entry);
  cache->next = (cache->next + 1) % RWS_PAYLOAD_SLOTS;
}

static void free_payloads(rws_payloads* cache)
{
  for (size_t i = 0; i < RWS_PAYLOAD_SLOTS; i++)
    free(cache->slots[i].snapshot);
}

void rws_keep_prefix(rws_prefix* prefix, const uint8_t* data, size_t n)
{
  if (prefix->bytes == NULL) {
    prefix->bytes = malloc(RWS_PREFIX_SIZE);
    if (prefix->bytes == NULL)
      Rf_error("rws: cannot allocate text prefix");
  }
  size_t at = prefix->size ? prefix->next : 0;
  size_t first = RWS_PREFIX_SIZE - at;
  if (first > n)
    first = n;
  memcpy(prefix->bytes + at, data, first);
  if (first < n)
    memcpy(prefix->bytes, data + first, n - first);
  prefix->next = (at + n) % RWS_PREFIX_SIZE;
  prefix->size += n;
  if (prefix->size > RWS_PREFIX_SIZE)
    prefix->size = RWS_PREFIX_SIZE;
}

/* A reader may retain a long raw vector without ever needing a prefix.
   Rotate a full buffer only when the requested suffix actually wraps.
   An unfiltered block leaves one block of scratch space free. */
const uint8_t* rws_prefix_suffix(rws_prefix* prefix, size_t n, uint8_t* scratch)
{
  while (prefix->next != 0 && prefix->next < n) {
    size_t step = prefix->next < RWS_BLOCK_SIZE ? prefix->next : RWS_BLOCK_SIZE;
    memcpy(scratch, prefix->bytes, step);
    memmove(prefix->bytes, prefix->bytes + step, RWS_PREFIX_SIZE - step);
    memcpy(prefix->bytes + RWS_PREFIX_SIZE - step, scratch, step);
    prefix->next -= step;
  }
  size_t end = prefix->next ? prefix->next : RWS_PREFIX_SIZE;
  return prefix->bytes + (end - n);
}

/* ---- writer ---- */

/* Room for what create_temporary_file() puts after a prefix. */
#define RWS_TEMP_SUFFIX_MAX 32

/* How much of 'path' comes before the name of the file. */
static size_t directory_length(const char* path)
{
  size_t length = 0;
  for (size_t i = 0; path[i] != '\0'; i++) {
#ifdef _WIN32
    if (path[i] == '/' || path[i] == '\\' || path[i] == ':')
#else
    if (path[i] == '/')
#endif
      length = i + 1;
  }

  return length;
}

/*
 * Create a file that does not exist yet, named by the first 'prefix'
 * bytes of 'w->path', then 'stem', this process and a count. Its name is
 * left in 'temp', which has 'size' bytes. Returns a descriptor for
 * writing, or -1 with errno set.
 */
static int create_temporary_file(const rws_writer* w, char* temp, size_t size, size_t prefix, const char* stem)
{
  memcpy(temp, w->path, prefix);

  int pid = process_id();
  for (unsigned i = 0; i < 1024; i++) {
    int written = snprintf(temp + prefix, size - prefix, "%s.%d.%u.tmp", stem, pid, i);
    if (written < 0 || (size_t) written >= size - prefix) {
      errno = ENAMETOOLONG;
      return -1;
    }

#ifdef _WIN32
    int fd = _open(temp, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    int fd = openat(w->directory, temp, O_WRONLY | O_CREAT | O_EXCL, 0666);
#endif
    if (fd >= 0 || errno != EEXIST)
      return fd;
  }

  return -1;
}

/* The R package and a program embedding R may both be writing the
   same file from a callback. Only the writer that created a temporary
   file may write to it or remove it during cleanup. */
static void open_temporary_file(rws_writer* w, size_t length)
{
  size_t size = length + RWS_TEMP_SUFFIX_MAX;
  char* temp = malloc(size);
  if (temp == NULL)
    Rf_error("rws: cannot allocate memory");

  /* The destination's name with a suffix can be longer than a file
     name may be when the destination's own is not. Platforms report
     that with different errors, so after any failure try a short name
     in the same directory. */
  int fd = create_temporary_file(w, temp, size, length, "");
  if (fd < 0)
    fd = create_temporary_file(w, temp, size, directory_length(w->path), "rws");

  if (fd < 0) {
    int error = errno;
    free(temp);
    Rf_error("rws: cannot open '%s' for writing: %s", w->path, strerror(error));
  }

  w->temp_path = temp;
#ifdef _WIN32
  w->file = _fdopen(fd, "wb");
#else
  w->file = fdopen(fd, "wb");
#endif
  if (w->file == NULL) {
    int error = errno;
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
    Rf_error("rws: cannot open '%s' for writing: %s", w->path, strerror(error));
  }
}

/* A wrapper may change the working directory before we rename or
   remove the temporary file. Keep the starting directory for all three
   operations, without making a relative path longer on POSIX. */
static void set_destination(rws_writer* w, const char* path)
{
#ifdef _WIN32
  /* Includes paths relative to the current directory on another drive. */
  w->path = _fullpath(NULL, path, 0);
  if (w->path == NULL)
    Rf_error("rws: cannot open '%s' for writing: %s", path, strerror(errno));
#else
  w->directory = AT_FDCWD;
  size_t size = strlen(path) + 1;
  w->path = malloc(size);
  if (w->path == NULL)
    Rf_error("rws: cannot allocate memory");
  memcpy(w->path, path, size);

  if (path[0] != '/') {
    /* Searching a directory need not require permission to list it. */
# if defined(O_PATH)
    int mode = O_PATH;
# elif defined(O_SEARCH)
    int mode = O_SEARCH;
# else
    int mode = O_RDONLY;
# endif
    w->directory = open(".", mode | O_DIRECTORY | O_CLOEXEC);
    if (w->directory < 0)
      Rf_error("rws: cannot open '%s' for writing: %s", path, strerror(errno));
  }
#endif
}

void rws_writer_open_file(rws_writer* w, const char* path, bool compress)
{
  set_destination(w, path);
  w->buffer = malloc(RWS_BUFFER_SIZE);
  if (compress)
    w->file_buffer = malloc(RWS_BUFFER_SIZE);
  if (w->buffer == NULL || (compress && w->file_buffer == NULL))
    Rf_error("rws: cannot allocate memory");

  w->capacity = RWS_BUFFER_SIZE;
  open_temporary_file(w, strlen(w->path));

  /* Without compression the writer does its own buffering: what reaches
     the file is a full buffer, or a payload larger than one, and each is
     written as it comes.

     With compression what reaches the file is blocks, of any size. The
     buffer is cut wherever a payload of elements starts, so a data frame
     of many short columns is a block of a few bytes ahead of each column,
     and then the column: thousands of writes for a few megabytes, were
     each written as it came. The file gathers them instead. It is handed
     the buffer to do that in, since glibc and musl take no notice of a
     size that comes without one. An error may then not show until the
     file is closed; see rws_writer_commit_file(). */
  if (compress)
    setvbuf(w->file, w->file_buffer, _IOFBF, RWS_BUFFER_SIZE);
  else
    setvbuf(w->file, NULL, _IONBF, 0);
}

void rws_writer_open_memory(rws_writer* w)
{
  w->buffer = malloc(RWS_BUFFER_SIZE);
  if (w->buffer == NULL)
    Rf_error("rws: cannot allocate memory");

  w->capacity = RWS_BUFFER_SIZE;
}

/* Make room for 'n' bytes after the 'size' bytes in use. */
static void grow(uint8_t** buffer, size_t* capacity, size_t size, size_t n)
{
  if (*capacity - size >= n)
    return;

  size_t grown = *capacity * 2;
  if (grown < size + n)
    grown = size + n;

  uint8_t* data = realloc(*buffer, grown);
  if (data == NULL)
    Rf_error("rws: cannot allocate a buffer of %.0f bytes", (double) grown);

  *buffer = data;
  *capacity = grown;
}

/* Send bytes to where the output goes: the file, or the blocks kept in memory. */
void rws_writer_write(rws_writer* w, const void* data, size_t n)
{
  if (n == 0)
    return;

  if (w->count_bytes != NULL) {
    *w->count_bytes += n;
    return;
  }

  if (w->file == NULL) {
    grow(&w->output, &w->output_capacity, w->output_size, n);
    memcpy(w->output + w->output_size, data, n);
    w->output_size += n;
    return;
  }

  if (fwrite(data, 1, n, w->file) != n)
    Rf_error("rws: cannot write to '%s': %s", w->temp_path, strerror(errno));
}

/*
 * Stop unless 'n' bytes fit in a raw vector along with what is borrowed.
 * That is not a given, as it is for what a buffer holds: the same data can
 * be borrowed over and over, and is nowhere in memory a second time.
 */
static void check_result_size(const rws_writer* w, size_t n)
{
  if (n > (uint64_t) R_XLEN_T_MAX - w->borrowed_size)
    Rf_error("rws: the result is too large for a raw vector");
}

/* A stable span follows the bytes already buffered or emitted as blocks. */
void rws_writer_borrow(rws_writer* w, const void* data, size_t n)
{
  /* which keeps the size of what is borrowed within that of a raw vector */
  check_result_size(w, n);

  if (w->n_borrowed == w->borrowed_capacity) {
    size_t capacity = w->borrowed_capacity == 0 ? 16 : w->borrowed_capacity * 2;
    rws_borrowed* borrowed = realloc(w->borrowed, capacity * sizeof(rws_borrowed));
    if (borrowed == NULL)
      Rf_error("rws: cannot allocate memory");

    w->borrowed = borrowed;
    w->borrowed_capacity = capacity;
  }

  size_t offset = w->blocks ? w->output_size : w->size;
  rws_borrowed entry = { offset, data, n };
  w->borrowed[w->n_borrowed++] = entry;
  w->borrowed_size += n;
}

/* A callback can modify an earlier vector by reference, even one
   reached outside its data.table. Save the original bytes for later
   comparisons without changing the reader's slot order.
   Finish borrowed blocks before giving control to R so they still
   agree with payload references and prediction histories. */
void rws_writer_before_callback(rws_writer* w)
{
  if (!rws_writer_guards_payloads(w))
    return;

  if (w->payloads.sampled) {
    for (unsigned i = 0; i < RWS_PAYLOAD_SLOTS; i++)
      snapshot_payload(&w->payloads.slots[i]);
  }

  if (w->n_borrowed == 0)
    return;

  check_result_size(w, w->output_size);
  grow(&w->output, &w->output_capacity, w->output_size, (size_t) w->borrowed_size);

  /* Make room in place, moving only what followed the first span. */
  size_t end = w->output_size;
  w->output_size += (size_t) w->borrowed_size;
  while (w->n_borrowed) {
    const rws_borrowed* span = &w->borrowed[--w->n_borrowed];
    uint8_t* from = w->output + span->offset;
    memmove(from + w->borrowed_size, from, end - span->offset);
    w->borrowed_size -= span->n;
    memcpy(from + w->borrowed_size, span->data, span->n);
    end = span->offset;
  }
}

/* Event hooks can run when R checks for an interrupt. */
void rws_writer_poll(rws_writer* w)
{
  if (w->defer_poll) {
    w->poll_pending = true;
    return;
  }

  w->poll_pending = false;
  rws_writer_before_callback(w);
  R_CheckUserInterrupt();
}

/* Whether a full buffer is sent on its way, rather than grown. */
static bool writer_streams(const rws_writer* w)
{
  return w->file != NULL || w->blocks;
}

void rws_writer_flush(rws_writer* w, unsigned width)
{
  if (w->size == 0)
    return;

  if (w->blocks)
    rws_compress_buffer(w, width);
  else
    rws_writer_write(w, w->buffer, w->size);

  w->size = 0;
  w->string_votes = 0;
  w->payload_bytes = 0;
  w->small_payloads = 0;
}

/* Allocate directly into the writer so unwind cleanup owns even a
   partially constructed workspace. Subdivision allocates split lazily. */
static void init_workspace(rws_block_workspace* space)
{
  /* See encode_block() in rws-compress.c for the buffer layout. */
  space->work = malloc(RWS_BLOCK_SIZE + 3 * RWS_BLOCK_HEADER_MAX + 2 * rws_zstd_bound(RWS_BLOCK_SIZE));
  space->codes = malloc(RWS_BLOCK_SIZE);
  space->wholes = malloc(RWS_BLOCK_SIZE);
  space->encoder = rws_zstd_encoder_create();
  if (space->work == NULL || space->codes == NULL || space->wholes == NULL || space->encoder == NULL)
    Rf_error("rws: cannot allocate memory");
}

static void free_workspace(rws_block_workspace* space)
{
  free(space->split);
  free(space->work);
  free(space->codes);
  free(space->wholes);
  rws_zstd_encoder_free(space->encoder);
}

void rws_writer_start_blocks(rws_writer* w)
{
  init_workspace(&w->workspace);
  w->payloads.enabled = w->policy.try_payloads != RWS_SKIP;
  w->payloads.sampled = w->policy.try_payloads == RWS_SAMPLE;

  if (w->stats != NULL)
    w->stats->values[RWS_STAT_metadata] += w->size;
  rws_writer_write(w, w->buffer, w->size);
  w->size = 0;
  w->blocks = true;
}

void rws_writer_reserve(rws_writer* w, size_t n)
{
  if (w->capacity - w->size >= n)
    return;

  if (writer_streams(w))
    rws_writer_flush(w, 1);
  else
    grow(&w->buffer, &w->capacity, w->size, n);
}

/* Stable payloads may be borrowed until commit. */
static void put(rws_writer* w, const void* data, size_t n, unsigned width, bool stable)
{
  if (n == 0)
    return;

  /* Data that would fill the buffer bypasses it. So do elements that are
     worth filtering, since a block is filtered as a whole. */
  bool direct = n >= w->capacity || (w->blocks && rws_is_element_width(width) && n >= RWS_FILTER_MIN_SIZE);
  if (direct && writer_streams(w)) {
    rws_writer_flush(w, 1);
    if (!w->blocks) {
      /* straight to the file, without a copy */
      rws_writer_write(w, data, n);
      return;
    }

    rws_compress_payload(w, data, n, width, stable);
    return;
  }

  rws_writer_reserve(w, n);
  memcpy(w->buffer + w->size, data, n);
  if (stable)
    w->payload_bytes += n;
  w->size += n;
}

void rws_put_payload(rws_writer* w, const void* data, size_t n, unsigned width, unsigned kind)
{
  /* with blocks, what is borrowed is decided block by block */
  if (!w->blocks && rws_writer_borrows(w, n)) {
    rws_writer_borrow(w, data, n);
    return;
  }

  put(w, data, n, width, true);
  if (w->policy.try_records && n && n < RWS_FILTER_MIN_SIZE)
    rws_note_record(w, n, kind);
}

void rws_put_bytes(rws_writer* w, const void* data, size_t n)
{
  put(w, data, n, 1, false);
}

void rws_writer_commit_file(rws_writer* w)
{
  rws_writer_flush(w, 1);

  if (w->versions) {
    uint32_t version = RWS_FORMAT_VERSION | w->versions;
    if (fseek(w->file, RWS_MAGIC_SIZE + 1, SEEK_SET) != 0 ||
        fwrite(&version, 1, sizeof(version), w->file) != sizeof(version))
      Rf_error("rws: cannot write to '%s': %s", w->temp_path, strerror(errno));
  }

  /* Mark features only when used, so an older reader stops at the header
     before restoring any bindings if it cannot read the file. */
  if (w->flags & (RWS_HEADER_DICTIONARIES | RWS_HEADER_CUSTOM | RWS_HEADER_PAYLOADS | RWS_HEADER_SHADOWED)) {
    if (fseek(w->file, RWS_HEADER_SIZE - 1, SEEK_SET) != 0 || fputc(w->flags, w->file) == EOF)
      Rf_error("rws: cannot write to '%s': %s", w->temp_path, strerror(errno));
  }

  /* Closing the file writes what it still holds, and is where an error in
     writing that shows. Nothing is moved to 'path' unless it worked. */
  FILE* file = w->file;
  w->file = NULL;
  if (fclose(file) != 0)
    Rf_error("rws: cannot write to '%s': %s", w->temp_path, strerror(errno));

  if (!replace_file(w))
    Rf_error("rws: cannot move '%s' to '%s'", w->temp_path, w->path);

  /* the temporary file is gone, so rws_writer_close() must not remove it */
  free(w->temp_path);
  w->temp_path = NULL;
}

SEXP rws_writer_commit_memory(rws_writer* w)
{
  uint8_t* data = w->buffer;
  size_t size = w->size;
  if (w->blocks) {
    rws_writer_flush(w, 1);
    data = w->output;
    size = w->output_size;
  }

  if (w->versions) {
    uint32_t version = RWS_FORMAT_VERSION | w->versions;
    memcpy(data + RWS_MAGIC_SIZE + 1, &version, sizeof(version));
  }
  data[RWS_HEADER_SIZE - 1] = w->flags;
  check_result_size(w, size);

  SEXP bytes = Rf_allocVector(RAWSXP, (R_xlen_t) (size + w->borrowed_size));
  uint8_t* out = RAW(bytes);

  /* what the writer holds, with all that it borrowed where it belongs */
  size_t done = 0;
  for (size_t i = 0; i < w->n_borrowed; i++) {
    const rws_borrowed* borrowed = &w->borrowed[i];

    size_t ahead = borrowed->offset - done;
    memcpy(out, data + done, ahead);
    out += ahead;
    done = borrowed->offset;

    memcpy(out, borrowed->data, borrowed->n);
    out += borrowed->n;
  }

  if (size != done)
    memcpy(out, data + done, size - done);

  return bytes;
}

void rws_writer_keep(rws_writer* w, SEXP x)
{
  if (w->kept == NULL) {
    SEXP kept = PROTECT(Rf_cons(R_NilValue, R_NilValue));
    R_PreserveObject(kept);
    UNPROTECT(1);

    w->kept = kept;
  }

  SETCDR(w->kept, Rf_cons(x, CDR(w->kept)));
}

void rws_writer_close(rws_writer* w)
{
  if (w->file != NULL)
    fclose(w->file);

#ifdef _WIN32
  if (w->temp_path != NULL)
    remove(w->temp_path);
#else
  if (w->temp_path != NULL)
    unlinkat(w->directory, w->temp_path, 0);
  if (w->path != NULL && w->directory >= 0)
    close(w->directory);
#endif

  /* not before the file is closed, which writes what is left in it */
  free(w->file_buffer);

  free(w->buffer);
  free(w->path);
  free(w->temp_path);
  free_payloads(&w->payloads);
  free_workspace(&w->workspace);
  free(w->records);
  free(w->prefix.bytes);
  rws_forget_keys(&w->history);
  rws_free_columns(w->columns);
  rws_free_derived(w->derived);
  free(w->output);
  free(w->borrowed);

  if (w->kept != NULL)
    R_ReleaseObject(w->kept);

  rws_table_free(&w->custom);
  rws_table_free(&w->table);
  rws_table_free(&w->data_written);
  rws_table_free(&w->searched);
  rws_table_free(&w->dictionary);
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
  if (!file_size(r->file, &r->raw_size))
    Rf_error("rws: cannot determine the size of '%s'", path);

  r->input_size = r->raw_size;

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
  r->raw_size = size;
  r->input_size = size;
}

void rws_reader_close(rws_reader* r)
{
  if (r->file != NULL)
    fclose(r->file);

  free(r->buffer);
  free(r->scratch);
  free(r->decoded);
  free(r->records);
  free(r->prefix.bytes);
  free_payloads(&r->payloads);
  free(r->work);
  free(r->codes);
  rws_forget_keys(&r->history);
  rws_free_columns(r->columns);
  rws_free_derived(r->derived);
  free(r->translated);
  free(r->string_pages);
  rws_zstd_decoder_free(r->decoder);

  if (r->to_native != NULL && r->to_native != (void*) -1)
    Riconv_close(r->to_native);
  if (r->to_utf8 != NULL && r->to_utf8 != (void*) -1)
    Riconv_close(r->to_utf8);

  memset(r, 0, sizeof(*r));
}

static void reader_read(rws_reader* r, void* data, size_t n)
{
  if (fread(data, 1, n, r->file) != n)
    rws_corrupt(ferror(r->file) ? "read error" : "unexpected end of input");
}

/* ---- reader: blocks ---- */

void rws_reader_start_blocks(rws_reader* r)
{
  /* rws_reader_fill() decodes whole blocks behind what is left of the last one */
  r->decoded = malloc(RWS_BUFFER_SIZE + RWS_BLOCK_SIZE);
  r->work = malloc(RWS_BLOCK_SIZE + RWS_PACK_SLACK);
  r->codes = malloc(RWS_BLOCK_SIZE);
  r->decoder = rws_zstd_decoder_create();
  if (r->decoded == NULL || r->work == NULL || r->codes == NULL || r->decoder == NULL)
    Rf_error("rws: cannot allocate memory");

  /* what was read ahead while reading the header is the start of the first block */
  r->raw_cur = r->cur;
  r->raw_end = r->end;
  r->cur = r->decoded;
  r->end = r->decoded;
  r->blocks = true;

  if (r->input_size > UINT64_MAX / RWS_MAX_EXPANSION)
    r->input_size = UINT64_MAX;
  else
    r->input_size *= RWS_MAX_EXPANSION;
}

/*
 * Make 'n' bytes of undecoded input, at most RWS_BUFFER_SIZE, available at
 * 'raw_cur'. Returns false if the input ends first.
 */
bool rws_raw_fill(rws_reader* r, size_t n)
{
  size_t available = (size_t) (r->raw_end - r->raw_cur);
  if (available >= n)
    return true;
  if (r->file == NULL)
    return false;

  memmove(r->buffer, r->raw_cur, available);
  r->raw_cur = r->buffer;
  while (available < n) {
    size_t count = fread(r->buffer + available, 1, RWS_BUFFER_SIZE - available, r->file);
    if (count == 0)
      break;

    available += count;
  }
  r->raw_end = r->buffer + available;

  if (available < n && ferror(r->file))
    rws_corrupt("read error");

  return available >= n;
}

void rws_raw_read(rws_reader* r, uint8_t* data, size_t n)
{
  size_t available = (size_t) (r->raw_end - r->raw_cur);
  size_t count = n < available ? n : available;
  memcpy(data, r->raw_cur, count);
  r->raw_cur += count;
  if (count == n)
    return;

  if (r->file == NULL)
    rws_corrupt("unexpected end of input");

  reader_read(r, data + count, n - count);
}

static void fill_from_blocks(rws_reader* r, size_t n)
{
  size_t available = (size_t) (r->end - r->cur);
  memmove(r->decoded, r->cur, available);
  r->cur = r->decoded;
  r->end = r->decoded + available;

  while (available < n) {
    rws_block b;
    rws_read_block_header(r, &b);
    rws_read_block_data(r, &b, r->decoded + available);

    available += b.size;
    r->end = r->decoded + available;
  }
}

/* Read 'n' bytes into 'data', given that nothing decoded is left to take them from. */
static void read_from_blocks(rws_reader* r, uint8_t* data, size_t n)
{
  while (n > 0) {
    rws_block b;
    rws_read_block_header(r, &b);

    if (b.size <= n) {
      /* a block that lies within what is wanted is decoded where it belongs */
      rws_read_block_data(r, &b, data);
      data += b.size;
      n -= b.size;

      /* what is read into belongs to a caller, which has it protected */
      rws_reader_poll(r);
      continue;
    }

    rws_read_block_data(r, &b, r->decoded);
    memcpy(data, r->decoded, n);
    r->cur = r->decoded + n;
    r->end = r->decoded + b.size;
    return;
  }
}

/* ---- reader: input ---- */

void rws_reader_fill(rws_reader* r, size_t n)
{
  if (r->blocks) {
    fill_from_blocks(r, n);
    return;
  }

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

  if (r->file == NULL && !r->blocks)
    rws_corrupt("unexpected end of input");

  memcpy(data, r->cur, available);
  r->cur = r->end;
  data = (uint8_t*) data + available;
  n -= available;

  if (r->blocks) {
    read_from_blocks(r, data, n);
    return;
  }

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
