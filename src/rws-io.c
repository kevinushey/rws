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

/* Room for everything a block has ahead of its data. */
#define BLOCK_HEADER_MAX 64

static size_t encode_varint(uint8_t* p, uint64_t value)
{
  size_t n = 0;
  while (value >= 0x80) {
    p[n++] = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  p[n++] = (uint8_t) value;

  return n;
}

/* The filters that apply to the elements of a vector, rather than to bytes. */
static bool is_element_width(unsigned width)
{
  return width == 4 || width == 8;
}

static unsigned filter_width(unsigned filter)
{
  switch (filter) {
  case RWS_FILTER_SHUFFLE4:
  case RWS_FILTER_COLUMNS4:
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_PALETTE4:
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PACK4:
    return 4;
  case RWS_FILTER_SHUFFLE8:
  case RWS_FILTER_COLUMNS8:
  case RWS_FILTER_PREDICT8:
  case RWS_FILTER_PALETTE8:
  case RWS_FILTER_XOR64:
  case RWS_FILTER_DELTA8:
  case RWS_FILTER_PATCHES8:
  case RWS_FILTER_PACK8:
  case RWS_FILTER_SCALES8:
  case RWS_FILTER_DOUBLE_DICTIONARY:
    return 8;
  default:
    return 1;
  }
}

static bool is_pack_filter(unsigned filter)
{
  return filter == RWS_FILTER_PACK4 || filter == RWS_FILTER_PACK8;
}

static uint32_t block_version(unsigned filter)
{
  switch (filter) {
  case RWS_FILTER_PALETTE4:
  case RWS_FILTER_PALETTE8:
    return RWS_VERSION_PALETTE;
  case RWS_FILTER_SCALES8:
    return RWS_VERSION_SCALES;
  case RWS_FILTER_DOUBLE_DICTIONARY:
    return RWS_VERSION_DOUBLE_DICTIONARY;
  case RWS_FILTER_XOR64:
    return RWS_VERSION_XOR64;
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_DELTA8:
    return RWS_VERSION_DELTA;
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PATCHES8:
    return RWS_VERSION_PATCHES;
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_PREDICT8:
    return RWS_VERSION_PREDICT;
  case RWS_FILTER_COLUMNS4:
  case RWS_FILTER_COLUMNS8:
    return RWS_VERSION_COLUMNS;
  default:
    return 0;
  }
}

static bool stored_length(unsigned filter)
{
  return filter == RWS_FILTER_PALETTE4 || filter == RWS_FILTER_PALETTE8 ||
         filter == RWS_FILTER_DELTA4 || filter == RWS_FILTER_DELTA8 ||
         filter == RWS_FILTER_PATCHES4 || filter == RWS_FILTER_PATCHES8 ||
         filter == RWS_FILTER_PREDICT4 || filter == RWS_FILTER_PREDICT8 ||
         filter == RWS_FILTER_COLUMNS4 || filter == RWS_FILTER_COLUMNS8 ||
         filter == RWS_FILTER_SCALES8 || filter == RWS_FILTER_DOUBLE_DICTIONARY;
}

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

static void keep_prefix(rws_prefix* prefix, const uint8_t* data, size_t n)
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
static const uint8_t* prefix_suffix(rws_prefix* prefix, size_t n, uint8_t* scratch)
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
static void writer_write(rws_writer* w, const void* data, size_t n)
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

/* Whether 'n' bytes that stay where they are until the writer commits are
   borrowed rather than copied; see rws_put_payload(). */
static bool writer_borrows(const rws_writer* w, size_t n)
{
  return w->file == NULL && n >= RWS_BORROW_MIN_SIZE;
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

/* Leave 'n' bytes where they are, to go after the first 'offset' bytes of
   what the writer holds itself: see rws_writer_commit_memory(). */
static void borrow(rws_writer* w, size_t offset, const void* data, size_t n)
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

/* One way of writing a block, and the size it comes to. */
typedef struct encoding {
  const uint8_t* data;
  size_t size;
  unsigned codec;
  unsigned filter;
} encoding;

static size_t encode_block_header(uint8_t* header, size_t n, const encoding* chosen, const rws_packing* packing)
{
  size_t length = encode_varint(header, n);
  if (chosen->filter == RWS_FILTER_SCALES8)
    header[length++] = RWS_METHOD_SCALES8;
  else if (chosen->filter == RWS_FILTER_DOUBLE_DICTIONARY)
    header[length++] = RWS_METHOD_DOUBLE_DICTIONARY;
  else
    header[length++] = (uint8_t) (chosen->codec | chosen->filter << 4);

  if (is_pack_filter(chosen->filter)) {
    header[length++] = (uint8_t) (packing->bits | packing->n_special << RWS_PACK_SPECIAL_SHIFT);
    if (chosen->filter == RWS_FILTER_PACK8)
      header[length++] = packing->exponent;

    uint64_t base = (uint64_t) packing->base;
    length += encode_varint(header + length, (base << 1) ^ (packing->base < 0 ? UINT64_MAX : 0));

    if (chosen->filter == RWS_FILTER_PACK8) {
      memcpy(header + length, packing->special, packing->n_special * sizeof(uint64_t));
      length += packing->n_special * sizeof(uint64_t);
    }
  }

  if (chosen->codec != RWS_CODEC_STORED || stored_length(chosen->filter))
    length += encode_varint(header + length, chosen->size);

  return length;
}

/*
 * The size of a whole block of 'n' bytes written this way. The headers
 * differ by up to some tens of bytes, which is what decides it for a block
 * of a few elements.
 */
static size_t block_size(size_t n, const encoding* chosen, const rws_packing* packing)
{
  uint8_t header[BLOCK_HEADER_MAX];
  return encode_block_header(header, n, chosen, packing) + chosen->size;
}

/* Make 'candidate' the way to write a block of 'n' bytes if it is the smaller. */
static void consider(encoding* best, const encoding* candidate, size_t n, const rws_packing* packing)
{
  if (block_size(n, candidate, packing) < block_size(n, best, packing))
    *best = *candidate;
}

/* One block in this many is tried every way, however the others did. */
#define RWS_TRIAL_INTERVAL 8

/* The most planes that a block has, which is the bytes of a double. */
#define RWS_MAX_PLANES 8

/*
 * The planes that did not compress in the last block of a payload that had
 * every one of its planes compressed. Zstandard finds out that a plane is
 * noise by looking through all of it, and then leaves it as it was, in a
 * frame that holds the bytes as they are. The same plane of the next block
 * is mostly noise again, and finding that out again is most of the time
 * that such a block takes.
 */
typedef struct plane_trial {
  const uint8_t* data; /* the block, which is where it was */
  unsigned raw;        /* a bit for each plane that did not compress */
} plane_trial;

/* a trial is for full blocks, whose planes are of 4 or 8 to a block; see
   write_block() */
typedef char rws_plane_fits_a_raw_frame[
  RWS_BLOCK_SIZE / 8 >= RWS_ZSTD_RAW_FRAME_MIN_SIZE && RWS_BLOCK_SIZE / 4 <= RWS_ZSTD_RAW_FRAME_MAX_SIZE ? 1 : -1
];

/*
 * The planes of a block that are written as they are without a look at
 * them, a bit for each: those that have, on either side, a plane that did
 * not compress in the trial, and that did not compress there themselves.
 * None, if the trial is not one of the RWS_TRIAL_INTERVAL - 1 blocks ahead
 * of this one.
 *
 * The planes that do not compress are next to each other: the low bytes of
 * doubles with nothing to find in them, or the ones in the middle where
 * the lowest are all zero. What changes from block to block is where they
 * start and end. So the first and the last of them are still compressed,
 * and say whether the ones between them are still noise.
 */
static unsigned planes_between(const plane_trial* trial, const uint8_t* data)
{
  if (trial == NULL || trial->raw == 0)
    return 0;

  if ((size_t) (data - trial->data) >= RWS_TRIAL_INTERVAL * RWS_BLOCK_SIZE)
    return 0;

  return trial->raw & trial->raw << 1 & trial->raw >> 1;
}

/* On shorter blocks compact mode always tries both extra frames. */
#define RWS_FRAME_SAMPLE_MIN ((size_t) 65536)

/* A single frame can refer back to another plane. Look for matching
   runs at the same position in two planes, including partway through
   the block. Called only for large blocks of doubles. */
static bool matching_planes(const uint8_t* source, size_t plane)
{
  for (size_t i = 0; i < 16; i++) {
    const uint8_t* at = source + i * (plane - 4) / 15;
    for (unsigned a = 0; a < 8; a++)
      for (unsigned b = a + 1; b < 8; b++)
        if (memcmp(at + a * plane, at + b * plane, 4) == 0)
          return true;
  }
  return false;
}

/*
 * Compress 'n' bytes that are 'planes' parts of equal size into 'dest', and
 * return the size, or zero if that cannot be done. 'dest' and 'spare' each
 * have room for 'bound' bytes.
 *
 * The planes of shuffled elements have little in common. Those of the low
 * bytes of doubles are often noise, and those of their exponents are not.
 * Compressed as one frame, they are all coded with a table that fits none
 * of them, and a reader decodes the noise at the same cost as the rest. So
 * each plane is a frame of its own: Zstandard copies one that does not
 * compress, both ways, and fits its tables to one that does. A reader need
 * not know, because it decodes however many frames a block holds.
 *
 * A frame costs some tens of bytes, and planes that all compress well do
 * have something in common. Where the frames come to very little, the
 * planes are compressed as one frame as well, which is quick for data of
 * that kind, and the smaller of the two is kept.
 *
 * 'data' is the block that the bytes were shuffled from, and 'trial' what
 * the full blocks of its payload hand on to each other about their planes,
 * or NULL for any other block. A plane that planes_between() names is
 * written as the frame that Zstandard would make of it if it is still
 * noise, and is not compressed. Whether it is still noise is taken from
 * the planes on either side of it, which are compressed first. If one of
 * those has come to compress, the block is not like the block of the
 * trial, and every plane of it is compressed. Such a block is the trial
 * for those after it, as is any other that had every plane compressed.
 *
 * So a plane is written larger than it need be where it has come to
 * compress while the first and the last of the planes that did not are
 * still noise, until the next block that has every plane compressed.
 */
static size_t compress_planes(
  rws_writer* w,
  const uint8_t* source,
  size_t n,
  unsigned planes,
  uint8_t* dest,
  uint8_t* spare,
  size_t bound,
  const uint8_t* data,
  plane_trial* trial
) {
  size_t plane = n / planes;
  if (planes == 1 || (w->compression != RWS_COMPACT && plane < RWS_PLANE_MIN_SIZE))
    return rws_zstd_compress(w->encoder, source, n, dest, bound);

  unsigned between = planes_between(trial, data);
  unsigned around = (between << 1 | between >> 1) & ~between;

  /* The planes around go into 'spare', one frame after another, and are
     copied from there when their turn comes: where they go is not known
     until the planes ahead of them have been written. */
  size_t frames[RWS_MAX_PLANES] = { 0 };
  size_t held = 0;
  for (unsigned k = 0; k < planes; k++) {
    if ((around & 1u << k) == 0)
      continue;

    frames[k] = rws_zstd_compress(w->encoder, source + k * plane, plane, spare + held, bound - held);
    if (frames[k] == 0)
      return 0;

    if (frames[k] < plane)
      between = 0;
    held += frames[k];
  }

  /* frames that do not fit are larger than the block, and so of no use */
  size_t size = 0;
  size_t taken = 0;
  unsigned raw = 0;
  for (unsigned k = 0; k < planes; k++) {
    const uint8_t* from = source + k * plane;
    uint8_t* to = dest + size;

    size_t frame;
    if (between & 1u << k) {
      frame = rws_zstd_raw_frame(from, plane, to, bound - size);
    } else if (around & 1u << k) {
      frame = frames[k] <= bound - size ? frames[k] : 0;
      memcpy(to, spare + taken, frame);
      taken += frames[k];
    } else {
      frame = rws_zstd_compress(w->encoder, from, plane, to, bound - size);
    }

    if (frame == 0)
      return 0;

    if (frame >= plane)
      raw |= 1u << k;
    size += frame;
  }

  if (trial != NULL && between == 0) {
    trial->data = data;
    trial->raw = raw;
  }

  if (size >= planes * RWS_PLANE_MIN_SIZE) {
    if (w->compression != RWS_COMPACT)
      return size;

    /* When the separate frames save at most a plane, even a match
       at different positions can be worth more than all those savings. */
    if (planes == 8 && n >= RWS_FRAME_SAMPLE_MIN && size < 7 * plane && !matching_planes(source, plane))
      return size;
  }

  if (w->stats != NULL && planes == 8)
    w->stats->whole_trials++;
  size_t whole = rws_zstd_compress(w->encoder, source, n, spare, bound);
  if (whole == 0 || whole >= size)
    return size;

  memcpy(dest, spare, whole);
  return whole;
}

/*
 * Whether a block holds one element over and over, bit for bit: zero is not
 * negative zero here, and one NaN is not another.
 *
 * Such a block packs into its header, with no bits to an element, and the
 * ways of writing a block that are tried otherwise would come to the same
 * after shuffling and compressing all of it. A block that only starts out
 * like this costs the comparison up to the element that differs.
 *
 * A short block is left to be tried every way: a header that describes one
 * element can be longer than a few elements written as they are.
 */
static bool is_constant(const uint8_t* data, size_t n, unsigned width)
{
  if (!is_element_width(width) || n < RWS_FILTER_MIN_SIZE)
    return false;

  /* each element against the one after it */
  return memcmp(data, data + width, n - width) == 0;
}

/*
 * What packing came to on the last full block of a payload that was
 * packed, for the blocks after it to be held against if shuffling won
 * there. See may_lose_like_before().
 */
typedef struct pack_loss {
  const uint8_t* data; /* the block, which is where it was */
  size_t size;         /* of the packed elements, compressed if that was smaller */
  size_t probe;        /* zero unless shuffling won by far; see probe_packed() */
  bool final;          /* no full block follows the one being written; see put() */
} pack_loss;

/*
 * What the last block of a payload that was tried every way came to. The
 * blocks of one vector are mostly alike. Where packing won, the blocks
 * that follow are only packed: compressing a block as it is takes longer
 * than packing it, and would mostly lose again. Where compressing repeated
 * doubles without shuffling won, similar blocks can skip shuffling.
 */
typedef struct block_trial {
  const uint8_t* data; /* the block, which is where it was */
  bool packed;         /* packing came out smallest */
  bool plain;          /* repeated doubles compressed best without shuffling */
  unsigned codec;      /* what the packed elements were then given to */
  size_t packed_size;  /* of the packed elements, before that */
  size_t size;         /* of the block as it was written, header and all */
  size_t probe;        /* zero until a block needs it; see probe_block() */
  unsigned age;        /* the blocks since, none of them tried every way */
  pack_loss lost;      /* kept from one trial to the next */
  plane_trial planes;  /* kept from one trial to the next; see compress_planes() */
} block_trial;

/* A block is like the block of a trial while what is measured of it is
   within a quarter of the same for that block: the most that may be, for
   'size' there. */
static size_t trial_limit(size_t size)
{
  return size + size / 4;
}

/* This much of a block stands for all of it in probe_block(). */
#define RWS_PROBE_SIZE ((size_t) 4096)

/* a trial is for full blocks; see write_block() */
typedef char rws_block_holds_a_probe[RWS_PROBE_SIZE <= RWS_BLOCK_SIZE ? 1 : -1];

/*
 * What the start of a block of elements compresses to as it is, or zero if
 * that cannot be found out.
 *
 * This is for telling whether a block that is only packed would be far
 * smaller compressed as it is, without doing that to all of it, which is
 * the time that only packing it saves. It says little about what the whole
 * block would come to. Next to the same for the block of a trial, which
 * packing won, it does say whether the values have since come to be in
 * runs or in order: they then compress far better than those did, and can
 * pack into the very same bits.
 */
static size_t probe_block(rws_writer* w, const uint8_t* data, unsigned width)
{
  uint8_t shuffled[RWS_PROBE_SIZE];
  uint8_t compressed[2 * RWS_PROBE_SIZE];

  rws_shuffle(data, shuffled, RWS_PROBE_SIZE, width);
  return rws_zstd_compress(w->encoder, shuffled, RWS_PROBE_SIZE, compressed, sizeof(compressed));
}

/*
 * Whether a block still looks like the block of a trial that packing won,
 * before any of it is packed: its elements take no more bits to speak of,
 * which the plan says, and its start does not compress much better than
 * the start of that one did.
 *
 * The block of the trial is probed here, by the first block that gets this
 * far, and not when it is written: many a vector is a single block, which
 * nothing follows.
 */
static bool packs_like_trial(
  rws_writer* w,
  block_trial* trial,
  const uint8_t* data,
  unsigned width,
  size_t packed_size
) {
  if (packed_size > trial_limit(trial->packed_size))
    return false;

  if (trial->probe == 0)
    trial->probe = probe_block(w, trial->data, width);

  return trial_limit(probe_block(w, data, width)) >= trial->probe;
}

/*
 * Whether a block that was only packed came out as the block of the trial
 * did: packed, with the packed elements compressed or left as they are as
 * they were then, and not much larger. A block that did not is no longer
 * like that one, and there is no telling which way is smallest for it.
 */
static bool packed_like_trial(const block_trial* trial, const encoding* found, size_t size)
{
  return is_pack_filter(found->filter) && found->codec == trial->codec && size <= trial_limit(trial->size);
}

/* a sample is of a full block, which a trial is for; see probe_packed() */
#define RWS_SAMPLE_STEP (RWS_BLOCK_SIZE / RWS_PROBE_SIZE)

/*
 * What a sample of a full block of elements compresses to once it is
 * packed, or zero if that cannot be found out.
 *
 * This is to packing what probe_block() is to shuffling: it tells whether
 * the bits that a block packs into would compress far better than those of
 * another block did, without packing and compressing all of it. Values that
 * are few and far apart do, where sorted ones do not, and both can take the
 * same bits and shuffle into as much.
 *
 * The sample is of elements at even steps through the block, and not its
 * start: the first of many sorted values are a few values too. And it is
 * packed into whole bytes, whatever bits the plan gives an element. Few
 * values make for few bytes then, which shows in a sample; across bytes
 * they make for strings that only come around again in a whole block.
 */
static size_t probe_packed(
  rws_writer* w,
  const uint8_t* data,
  unsigned width,
  const rws_packing* packing
) {
  uint8_t sample[RWS_PROBE_SIZE];
  int64_t wholes[RWS_PROBE_SIZE / sizeof(double)];

  /* an element packs into no more than its own bytes */
  uint8_t packed[RWS_PROBE_SIZE];
  uint8_t compressed[2 * RWS_PROBE_SIZE];

  size_t count = RWS_PROBE_SIZE / width;
  for (size_t i = 0; i < count; i++)
    memcpy(sample + i * width, data + i * RWS_SAMPLE_STEP * width, width);

  /* the plan left a number for each double, and nothing for integers */
  if (width == sizeof(double)) {
    for (size_t i = 0; i < count; i++)
      wholes[i] = w->wholes[i * RWS_SAMPLE_STEP];
  }

  rws_packing bytewise = *packing;
  bytewise.bits = (uint8_t) (8 * rws_packed_size(1, packing->bits));

  rws_pack(sample, RWS_PROBE_SIZE, width, &bytewise, wholes, w->codes, packed);
  return rws_zstd_compress(
    w->encoder,
    packed,
    rws_packed_size(count, bytewise.bits),
    compressed,
    sizeof(compressed)
  );
}

/* Whether shuffling beats packing by more than a block that is like
   another may differ from it, going by what each came to. */
static bool shuffles_far_smaller(size_t shuffled_size, size_t packed_size)
{
  return trial_limit(shuffled_size) <= packed_size;
}

/*
 * Whether packing the full block at 'data' may lose to shuffling it as it
 * did not long ago, on the block that 'lost' is of, going by what the
 * block came to shuffled and compressed. If so, a sample of it decides:
 * see encode_block().
 *
 * Values that are sorted or in long runs pack into bits that hardly
 * compress, and shuffle into far less, block after block. Packing such a
 * block and compressing the bits takes about as long as shuffling it did,
 * and is thrown away. So a block is not packed while packing would have
 * to do far better on it than on the last block it lost on by far, and
 * looks to do no better: the block shuffles into far less than packing
 * came to then, and a sample of the bits it would pack into compresses no
 * better than the same of that block did. The sample stands in for the
 * plan as well, since elements that take fewer bits compress into less.
 *
 * As with a trial, that holds for the RWS_TRIAL_INTERVAL - 1 blocks after
 * that one and no further, whatever they are. Until packing is tried
 * again, a block that would have packed into less after all is written
 * shuffled: one whose values come in phrases, say, which a sample tells
 * nothing of.
 */
static bool may_lose_like_before(const pack_loss* lost, const uint8_t* data, size_t shuffled_size)
{
  return lost->probe != 0
    && (size_t) (data - lost->data) < RWS_TRIAL_INTERVAL * RWS_BLOCK_SIZE
    && shuffles_far_smaller(shuffled_size, lost->size);
}

/*
 * Shuffling separates the bytes of a repeated double. Where the same
 * values turn up often, Zstandard can do better finding all eight bytes
 * together. This matters for sparse vectors and for measurements drawn
 * from a small set of values that do not pack.
 *
 * In a 4 KiB sample, ask for repeats at several different hashes,
 * or for a minimum number of repeats even at a single hash. Compact
 * mode compares only the low four bytes. For example, subtracting the
 * same fitted value from different integers can leave long matches in
 * the mantissa even when the residuals are distinct.
 *
 * Only the last value at each hash is kept, so a collision can hide
 * a repeat. A zero can count once too often.
 */
static bool sample_repeats(const uint8_t* data, bool compact, unsigned distinct)
{
  unsigned minimum = compact ? 24 : RWS_PROBE_SIZE / 16;
  uint64_t seen[256] = { 0 };
  bool matched[256] = { false };
  unsigned repeats = 0;
  unsigned matches = 0;
  for (size_t i = 0; i < RWS_PROBE_SIZE; i += 8) {
    uint64_t bits;
    memcpy(&bits, data + i, sizeof(bits));
    if (compact)
      bits &= UINT32_MAX;
    unsigned slot = (unsigned) ((bits * UINT64_C(0x9E3779B97F4A7C15)) >> 56);
    if (seen[slot] == bits) {
      repeats++;
      matches += !matched[slot];
      matched[slot] = true;
      if (matches >= distinct || repeats >= minimum)
        return true;
    }
    seen[slot] = bits;
  }

  return false;
}

/* Fast and balanced look only at the start. A few missing values
   among otherwise distinct numbers seldom justify a second frame. */
static bool repeated_doubles(const uint8_t* data, size_t n)
{
  return n >= RWS_PROBE_SIZE && sample_repeats(data, false, 8);
}

/* In compact mode a sparser set of repeats can justify a trial. Check
   both ends and take short runs throughout the interior so that a
   concentration of repeats between the ends can qualify too. If the
   best encoding so far saves at most one byte per double, even a few
   repeated values can make the unshuffled frame smaller. */
static bool try_plain_frame(const uint8_t* data, size_t n, unsigned width, size_t best)
{
  if (width != 8 || n < RWS_FRAME_SAMPLE_MIN)
    return true;

  unsigned distinct = best >= 7 * (n / 8) ? 2 : 8;
  if (sample_repeats(data, true, distinct) || sample_repeats(data + n - RWS_PROBE_SIZE, true, distinct))
    return true;

  uint8_t sample[RWS_PROBE_SIZE];
  size_t part = RWS_PROBE_SIZE / 32;
  for (size_t i = 0; i < 32; i++) {
    size_t offset = RWS_PROBE_SIZE + i * (n - 2 * RWS_PROBE_SIZE - part) / 31;
    offset -= offset % 8;
    memcpy(sample + i * part, data + offset, part);
  }
  return sample_repeats(sample, true, distinct);
}

/* The first few repeats can hide a change further into the block.
   Sample a KiB from each quarter, keeping adjacent values together.
   Move the samples on successive blocks so that the same change
   between them does not go unnoticed all the way to the next trial. */
static size_t probe_doubles(rws_writer* w, const uint8_t* data, unsigned age)
{
  uint8_t sample[RWS_PROBE_SIZE];
  size_t part = RWS_PROBE_SIZE / 4;
  size_t quarter = RWS_BLOCK_SIZE / 4;
  size_t offset = age * ((quarter - part) / RWS_TRIAL_INTERVAL);
  for (size_t i = 0; i < 4; i++)
    memcpy(sample + i * part, data + i * quarter + offset, part);

  return probe_block(w, sample, 8);
}

/* Require similar shuffled sizes in both directions. A lower one can
   mean the values now share many bytes and a higher one that they no
   longer repeat as often. */
static bool plain_like_trial(rws_writer* w, block_trial* trial, const uint8_t* data, const encoding* plain)
{
  size_t size = block_size(RWS_BLOCK_SIZE, plain, NULL);
  if (size >= RWS_BLOCK_SIZE || size > trial_limit(trial->size))
    return false;

  if (trial->probe == 0)
    trial->probe = probe_doubles(w, trial->data, 0);

  size_t probe = probe_doubles(w, data, trial->age);
  return probe != 0 && probe <= trial_limit(trial->probe) && trial->probe <= trial_limit(probe);
}

/* Both level 6 trials allow small vectors to share a text block.
   Count only text and metadata towards the minimum. Blocks dominated
   by numeric payloads may already have a record layout to compare. */
static bool text_block(const rws_writer* w, size_t n, unsigned width)
{
  return width == 1 && w->payload_bytes <= n / 4 && n - w->payload_bytes >= RWS_FILTER_MIN_SIZE;
}

/*
 * Find the smallest way of writing 'n' bytes, at most RWS_BLOCK_SIZE, as
 * one block:
 *
 *   - as it is, which a reader copies, or for the payload of a vector
 *     reads straight into the vector;
 *   - compressed, with its bytes shuffled first if it holds elements,
 *     and without shuffling too for repeated doubles that do not pack;
 *   - packed, if it holds elements that can be, and then compressed too
 *     if that still helps.
 *
 * Neither of the last two is a safe bet over the other. Packing does best
 * on values from a narrow range in no particular order, and worst on long
 * runs and sorted values, which leave a compressor far more to remove from
 * whole bytes than from bits. So both are tried, unless the block follows
 * a trial, 'follow': see write_block(). Such a block is not compressed as
 * it is, and is packed only if it looks like the block of the trial. If it
 * does not, what is found is the block as it is.
 *
 * 'trial' holds what packing last came to on a full block and which
 * planes compressed. A block that shuffling has made smaller is not
 * packed where may_lose_like_before() and a sample of it say that packing
 * would lose again, and one that is packed leaves what that came to.
 *
 * 'packing' is the plan for packing the block, which the writer still
 * holds the rest of, or NULL if the block cannot be packed. 'plain' is
 * the frame of repeated doubles, of size zero if there is none.
 * What is found is the block itself or in the writer's work area,
 * where it stays until the next block is looked at.
 */
static encoding encode_block(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  block_trial* trial,
  bool follow,
  const rws_packing* packing,
  const encoding* plain
) {
  pack_loss* lost = trial != NULL ? &trial->lost : NULL;
  plane_trial* planes = trial != NULL ? &trial->planes : NULL;

  /* Each candidate has room for the header in front of it, so that the
     two leave in one write. */
  size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
  uint8_t* filtered = w->work + BLOCK_HEADER_MAX;
  uint8_t* compressed = filtered + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
  uint8_t* recompressed = compressed + bound + BLOCK_HEADER_MAX;

  encoding best = { data, n, RWS_CODEC_STORED, RWS_FILTER_NONE };
  encoding shuffled = { compressed, 0, RWS_CODEC_ZSTD, RWS_FILTER_NONE };

  if (!follow) {
    const uint8_t* source = data;
    if (is_element_width(width)) {
      /* When 'filtered' holds a plain frame there is no packing plan,
         so the block-sized code buffer is free for shuffling. */
      uint8_t* bytes = plain->size != 0 ? (uint8_t*) w->codes : filtered;
      rws_shuffle(data, bytes, n, width);
      source = bytes;
      shuffled.filter = width == 4 ? RWS_FILTER_SHUFFLE4 : RWS_FILTER_SHUFFLE8;
    }

    /* the room for packed and compressed bits is not in use yet */
    shuffled.size = compress_planes(
      w,
      source,
      n,
      filter_width(shuffled.filter),
      compressed,
      recompressed,
      bound,
      data,
      planes
    );
    if (shuffled.size != 0)
      consider(&best, &shuffled, n, NULL);

    if (w->text_zstd && text_block(w, n, width)) {
      encoding text = { recompressed, 0, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
      text.size = rws_zstd_text(w->encoder, source, n, recompressed, bound);
      if (text.size != 0)
        consider(&best, &text, n, NULL);
    }

    if (plain->size != 0)
      consider(&best, plain, n, NULL);
  }

  if (packing != NULL) {
    encoding packed = { filtered, 0, RWS_CODEC_STORED, width == 4 ? RWS_FILTER_PACK4 : RWS_FILTER_PACK8 };
    packed.size = rws_packed_size(n / width, packing->bits);

    /* Where plain compression has already done twice as well as packing
       would, there are runs or an order to the values, and compressing the
       packed bits seldom catches up. That is not worth the time to try.
       Nor is there anything to find out about a block that packing would
       not make smaller. */
    bool worthwhile = packed.size < n;
    if (w->compression == RWS_COMPACT)
      worthwhile = true;
    else if (worthwhile && !follow)
      worthwhile = packed.size / 2 < best.size;
    else if (worthwhile)
      worthwhile = packs_like_trial(w, trial, data, width, packed.size);

    size_t probe = 0;
    if (worthwhile && lost != NULL && best.data == shuffled.data && may_lose_like_before(lost, data, shuffled.size)) {
      probe = probe_packed(w, data, width, packing);
      worthwhile = trial_limit(probe) < lost->probe;
    }

    if (w->stats != NULL && !worthwhile)
      w->stats->values[RWS_STAT_pack_skipped]++;

    /* Packing overwrites the shuffled bytes, which have served their
       purpose. */
    if (worthwhile) {
      rws_pack(data, n, width, packing, w->wholes, w->codes, filtered);
      consider(&best, &packed, n, packing);

      encoding repacked = { recompressed, 0, RWS_CODEC_ZSTD, packed.filter };
      repacked.size = rws_zstd_compress(w->encoder, filtered, packed.size, recompressed, bound);
      if (repacked.size != 0)
        consider(&best, &repacked, n, packing);

      if (lost != NULL) {
        lost->data = data;
        lost->size = repacked.size != 0 && repacked.size < packed.size ? repacked.size : packed.size;

        /* No block is like one that packing lost on by less and shuffles
           into far less than that as well: there is nothing to sample
           for, as there is not where no block follows. A sample that was
           taken to get here is as good as new. */
        bool lost_by_far = best.data == shuffled.data && shuffles_far_smaller(shuffled.size, lost->size);
        bool sampled = lost_by_far && !lost->final;
        if (sampled && probe == 0)
          probe = probe_packed(w, data, width, packing);
        lost->probe = sampled ? probe : 0;
      }
    }
  }

  return best;
}

/*
 * Gather short numeric payloads within a block. The decoder restores the
 * original byte order before reading any items, so objects, attributes and
 * references keep their positions. Scalar integer ids often have a very
 * different range from the other integers in the same record.
 *
 * A presence byte selects the parts below, each an independent block with
 * no column history. A map entry holds the gap after the preceding payload
 * in its high 20 bits, the byte length (a multiple of four below 4096)
 * and the numeric stream relative to RECORD_LOGICAL in its low two bits.
 */
#define RECORD_LENGTH_MASK 0xffcu
enum {
  RECORD_MAP,
  RECORD_BYTES,
  RECORD_LOGICAL,
  RECORD_INTEGER,
  RECORD_DOUBLE,
  RECORD_ID,
  RECORD_PARTS
};

typedef struct rws_records {
  uint32_t map[RWS_BLOCK_SIZE / 4];
  uint8_t gathered[RWS_BLOCK_SIZE];
  uint8_t encoded[RWS_BLOCK_SIZE];
  size_t size[RECORD_PARTS];
  size_t end;
  size_t count;
  rws_diagnostics stats;
} rws_records;

static void note_record(rws_writer* w, size_t n, unsigned kind)
{
  /* Leave the first few payloads in place. A small list or data frame
     then needs neither an allocation nor a trial. */
  if (++w->small_payloads <= 16)
    return;
  if (w->records == NULL) {
    w->records = calloc(1, sizeof(rws_records));
    if (w->records == NULL)
      Rf_error("rws: cannot allocate memory");
  }

  rws_records* records = w->records;
  unsigned part = kind == RWS_REAL ? RECORD_DOUBLE : RECORD_LOGICAL;
  if (kind == RWS_INT)
    part = n == 4 ? RECORD_ID : RECORD_INTEGER;
  size_t gap = w->size - n - records->end;
  records->map[records->count++] = (uint32_t) ((gap << 12) | n | (part - RECORD_LOGICAL));
  records->size[part] += n;
  records->end = w->size;
}

/* A list of short vectors can be dense enough for a record trial even
   when the numbers are noise. For a single stream of doubles or integer
   vectors, try the first 32 values before gathering the whole block.
   Mixed records, scalar ids and logicals keep the ordinary trial. */
static bool promising_records(rws_writer* w, size_t bytes)
{
  const rws_records* records = w->records;
  if (bytes != records->size[RECORD_DOUBLE] && bytes != records->size[RECORD_INTEGER])
    return true;

  unsigned width = records->size[RECORD_DOUBLE] ? 8 : 4;
  uint8_t sample[32 * 8];
  size_t n = 32 * width;
  size_t used = 0;
  const uint8_t* src = w->buffer;
  for (size_t i = 0; i < records->count && used < n; i++) {
    uint32_t entry = records->map[i];
    src += entry >> 12;
    size_t length = entry & RECORD_LENGTH_MASK;
    size_t take = length < n - used ? length : n - used;
    memcpy(sample + used, src, take);
    used += take;
    src += length;
  }

  /* Require a saving of at least one byte per integer, or five per
     double, before paying for the map and a second compression pass. */
  rws_packing plan;
  return used == n && rws_pack_plan(sample, n, width, &plan, w->wholes) && plan.bits <= 24;
}

static size_t encode_records(rws_writer* w, size_t n)
{
  rws_records* records = w->records;
  /* Filtering a few larger vectors in a model list cost a second
     compression pass with no gain. Try at least one payload per 96 bytes. */
  if (records->count < n / 96)
    return 0;

  size_t* size = records->size;
  size_t bytes = 0;
  for (unsigned i = RECORD_LOGICAL; i < RECORD_PARTS; i++)
    bytes += size[i];
  if (bytes < RWS_FILTER_MIN_SIZE)
    return 0;
  if (w->try_records == RWS_SAMPLE && !promising_records(w, bytes))
    return 0;

  size[RECORD_MAP] = records->count * 4;
  size[RECORD_BYTES] = n - bytes;

  uint8_t* stream[RECORD_PARTS];
  uint8_t* next[RECORD_PARTS];
  stream[RECORD_MAP] = (uint8_t*) records->map;
  size_t offset = 0;
  for (unsigned i = RECORD_BYTES; i < RECORD_PARTS; i++) {
    next[i] = stream[i] = records->gathered + offset;
    offset += size[i];
  }
  const uint8_t* src = w->buffer;
  for (size_t j = 0; j < records->count; j++) {
    uint32_t entry = records->map[j];
    size_t gap = entry >> 12;
    size_t length = entry & RECORD_LENGTH_MASK;
    unsigned i = (entry & 3) + RECORD_LOGICAL;
    memcpy(next[RECORD_BYTES], src, gap);
    next[RECORD_BYTES] += gap;
    src += gap;
    memcpy(next[i], src, length);
    next[i] += length;
    src += length;
  }
  memcpy(next[RECORD_BYTES], src, n - records->end);

  uint8_t* out = records->encoded;
  out[0] = 0;
  size_t used = 1;
  for (unsigned i = 0; i < RECORD_PARTS; i++) {
    if (!size[i])
      continue;

    out[0] |= (uint8_t) (1u << i);
    unsigned width = i < RECORD_LOGICAL ? 1 : i == RECORD_DOUBLE ? 8 : 4;
    rws_packing packing;
    bool packed = width != 1 && rws_pack_plan(stream[i], size[i], width, &packing, w->wholes);
    const rws_packing* plan = packed ? &packing : NULL;
    encoding plain = { 0 };
    encoding child = encode_block(w, stream[i], size[i], width, NULL, false, plan, &plain);
    if (w->stats != NULL && width != 1) {
      if (!packed)
        w->stats->values[packing.failure]++;
      else {
        if (packing.exponent != 0)
          w->stats->values[RWS_STAT_decimal_plans]++;
        if (!is_pack_filter(child.filter))
          w->stats->values[RWS_STAT_pack_lost]++;
      }
    }
    uint8_t header[BLOCK_HEADER_MAX];
    size_t prefix = encode_block_header(header, size[i], &child, plan);
    if (used + prefix + child.size >= n)
      return 0;
    memcpy(out + used, header, prefix);
    memcpy(out + used + prefix, child.data, child.size);
    used += prefix + child.size;
  }

  return used;
}

static void account_block(rws_writer* w, const uint8_t* data, const encoding* best, size_t size)
{
  rws_diagnostics* stats = w->stats;
  unsigned category = stats->category;
  if (data == w->buffer) {
    rws_category(w, category);
    category = RWS_STAT_mixed;
    for (unsigned i = 0; i < RWS_STAT_mixed; i++) {
      if (stats->mask == (1u << i))
        category = i;
    }
    stats->start = 0;
    stats->mask = 0;
  }
  stats->values[category] += size;

  /* Same ordering for bytes and counts. */
  unsigned method;
  if (best->codec == RWS_CODEC_RECORDS)
    method = 11;
  else if (best->filter == RWS_FILTER_COLUMNS4 || best->filter == RWS_FILTER_COLUMNS8) {
    method = 10;
    stats->values[rws_column_stat(best->data[0])]++;
  } else if (best->filter == RWS_FILTER_PREDICT4 || best->filter == RWS_FILTER_PREDICT8) {
    method = 9;
    stats->values[RWS_STAT_adjacent + best->data[0]]++;
  } else if (best->filter == RWS_FILTER_PALETTE4 || best->filter == RWS_FILTER_PALETTE8 ||
             best->filter == RWS_FILTER_DOUBLE_DICTIONARY)
    method = 5;
  else if (best->filter == RWS_FILTER_XOR64)
    method = 6;
  else if (best->filter == RWS_FILTER_DELTA4 || best->filter == RWS_FILTER_DELTA8)
    method = 7;
  else if (best->filter == RWS_FILTER_PATCHES4 || best->filter == RWS_FILTER_PATCHES8)
    method = 8;
  else if (best->filter == RWS_FILTER_SCALES8)
    method = 4;
  else if (is_pack_filter(best->filter))
    method = best->codec == RWS_CODEC_STORED ? 3 : 4;
  else if (best->filter != RWS_FILTER_NONE || best->codec == RWS_CODEC_STRING_PLANES)
    method = 2;
  else
    method = best->codec == RWS_CODEC_STORED ? 0 : 1;
  stats->values[RWS_STAT_stored_bytes + method] += size;
  stats->values[RWS_STAT_stored_blocks + method]++;
}

/* A failed plan can hide packable stretches. A wide one can cover
   several different narrow ranges. Try a single subdivision only when
   a local sample suggests one of those cases. */
static size_t subdivision(rws_writer* w, const uint8_t* data, size_t n, unsigned width,
                          const rws_packing* plan)
{
  if (!is_element_width(width) || n < 65536 || (plan != NULL && plan->bits < 8))
    return 0;

  for (size_t i = 0; i < 4; i++) {
    size_t offset = i * (n / width / 4) * width;
    rws_packing local;
    if (rws_pack_plan(data + offset, 2048, width, &local, w->wholes) &&
        (plan == NULL || local.bits + 4 < plan->bits))
      return plan == NULL ? 8192 : 32768;
  }
  return 0;
}

/* The original winner may occupy any of the work buffers. Save it before
   reusing them, then stage at most that many bytes of child blocks. No
   child inherits a trial from a different part of the vector. */
static bool write_smaller_blocks(rws_writer* w, const uint8_t* data, size_t n,
                                 unsigned width, size_t step, encoding* best,
                                 const uint8_t* header, size_t length, bool stable)
{
  if (w->split == NULL) {
    w->split = malloc(2 * (RWS_BLOCK_SIZE + BLOCK_HEADER_MAX));
    if (w->split == NULL)
      Rf_error("rws: cannot allocate memory");
  }
  size_t limit = length + best->size;
  memcpy(w->split, header, length);
  bool original = stable && best->data == data && writer_borrows(w, n);
  if (!original) {
    memcpy(w->split + length, best->data, best->size);
    /* Diagnostics need the prediction method if the children lose. */
    best->data = w->split + length;
  }
  /* Leave holes for stable spans until the winning layout is known. */
  rws_borrowed spans[RWS_BLOCK_SIZE / 8192];
  size_t count = 0;
  uint8_t* children = w->split + limit;
  rws_diagnostics original_stats;
  if (w->stats != NULL)
    original_stats = *w->stats;
  size_t used = 0;
  for (size_t offset = 0; offset < n; offset += step) {
    const uint8_t* from = data + offset;
    size_t size = n - offset < step ? n - offset : step;
    rws_packing packing;
    bool packed = rws_pack_plan(from, size, width, &packing, w->wholes);
    encoding plain = { w->work + BLOCK_HEADER_MAX, 0, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
    if (w->compression != RWS_COMPACT && !packed && width == 8 && repeated_doubles(from, size))
      plain.size = rws_zstd_compress(w->encoder, from, size, w->work + BLOCK_HEADER_MAX, size);

    const rws_packing* plan = packed ? &packing : NULL;
    encoding child = encode_block(w, from, size, width, NULL, false, plan, &plain);
    if (w->compression == RWS_COMPACT) {
      uint8_t* buffer = w->work + BLOCK_HEADER_MAX;
      uint8_t* dest = child.data == buffer ? buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX : buffer;
      encoding frame = { dest, rws_zstd_compress(w->encoder, from, size, dest, size), RWS_CODEC_ZSTD, RWS_FILTER_NONE };
      if (frame.size != 0)
        consider(&child, &frame, size, plan);
    }
    uint8_t prefix[BLOCK_HEADER_MAX];
    size_t bytes = encode_block_header(prefix, size, &child, plan);
    if (used + bytes + child.size >= limit) {
      if (w->stats != NULL)
        *w->stats = original_stats;
      writer_write(w, w->split, original ? length : limit);
      if (original)
        borrow(w, w->output_size, data, n);
      return false;
    }
    if (w->stats != NULL) {
      account_block(w, data, &child, bytes + child.size);
      if (!packed)
        w->stats->values[packing.failure]++;
      else {
        if (packing.exponent != 0)
          w->stats->values[RWS_STAT_decimal_plans]++;
        if (!is_pack_filter(child.filter))
          w->stats->values[RWS_STAT_pack_lost]++;
      }
    }
    memcpy(children + used, prefix, bytes);
    if (stable && child.data == from && writer_borrows(w, size)) {
      rws_borrowed span = { used + bytes, from, size };
      spans[count++] = span;
    } else {
      memcpy(children + used + bytes, child.data, child.size);
    }
    used += bytes + child.size;
  }
  size_t start = 0;
  for (size_t i = 0; i < count; i++) {
    writer_write(w, children + start, spans[i].offset - start);
    borrow(w, w->output_size, spans[i].data, spans[i].n);
    start = spans[i].offset + spans[i].n;
  }
  writer_write(w, children + start, used - start);
  return true;
}

/* Try one KiB of byte-aligned codes before committing to a second
   compression pass in balanced mode. Require an estimated saving of
   at least one sixteenth over the current winner, in bytes per value. */
static size_t compress_aligned(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  const rws_packing* aligned,
  uint8_t* packed,
  uint8_t* frame,
  size_t best
) {
  if (w->try_aligned == RWS_SAMPLE) {
    const size_t sample = 1024;
    size_t rows = sample * 8 / aligned->bits;
    if (n / 8 < 4 * rows)
      return 0;
    rws_pack(data, rows * 8, 8, aligned, w->wholes, w->codes, packed);
    size_t limit = best * rows / (n / 8);
    size_t probe = rws_zstd_compress(w->encoder, packed, sample, frame, 2 * sample);
    if (!probe || probe > limit * 15 / 16)
      return 0;
  }

  rws_pack(data, n, 8, aligned, w->wholes, w->codes, packed);
  size_t bytes = rws_packed_size(n / 8, aligned->bits);
  return rws_zstd_compress(w->encoder, packed, bytes, frame, best);
}

/*
 * Write 'n' bytes, at most RWS_BLOCK_SIZE, as one block, in the smallest
 * way that encode_block() finds.
 *
 * 'trial' is what the full blocks of one payload hand on to each other,
 * all zero ahead of the first, or NULL for any other block. The blocks
 * stay where they are for as long as it is handed on. A block is
 * tried every way, and is then the trial for those after it, unless it
 * follows a trial that packing or plain compression won. Repeated doubles
 * that still do not pack can skip shuffling if plain_like_trial() agrees.
 * A block following one that packed is only packed, and is
 * tried every way after all if it is not like the block of the trial,
 * going by packs_like_trial() before it is packed and by
 * packed_like_trial() after.
 *
 * Packing is looked at for every block, whichever way won the trial. A
 * vector whose blocks are of two kinds would otherwise grow by half. It is
 * not always gone through with: a block that shuffling has made far
 * smaller than packing made one like it not long ago is left at that, as
 * may_lose_like_before() has it.
 *
 * So the blocks that are tried every way are the first of a payload, those
 * that are not like the one before them, and one in RWS_TRIAL_INTERVAL of
 * the rest: a trial holds for the blocks right after it, and no further,
 * whatever they are. A change between the samples can leave blocks
 * larger than they need be until the next trial.
 *
 * 'stable' says that the block stays where it is until the writer commits,
 * as rws_put_payload() requires of its data. A writer to memory borrows
 * such a block if it is written as it is, rather than copy it twice: here,
 * and into the result.
 */
static void write_block(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  block_trial* trial,
  bool stable
) {
  /* Any R objects the writer has made are protected when a block is due. */
  w->unpolled += n;
  if (w->unpolled >= RWS_INTERRUPT_BYTES) {
    w->unpolled = 0;
    rws_writer_poll(w);
  }

  /* A skipped block must also end the run used by later frames. */
  bool text = w->try_prefix && !stable && text_block(w, n, width);
  if (!text)
    w->prefix.size = 0;

  rws_packing packing;
  uint8_t header[BLOCK_HEADER_MAX];
  if (is_constant(data, n, width) && rws_pack_plan(data, width, width, &packing, w->wholes) && packing.bits == 0) {
    /* the header says what the element is, and nothing follows it */
    encoding constant = { data, 0, RWS_CODEC_STORED, width == 4 ? RWS_FILTER_PACK4 : RWS_FILTER_PACK8 };
    size_t bytes = encode_block_header(header, n, &constant, &packing);
    if (w->stats != NULL) {
      account_block(w, data, &constant, bytes);
      if (packing.exponent != 0)
        w->stats->values[RWS_STAT_decimal_plans]++;
    }
    writer_write(w, header, bytes);

    /* a trial is no trial for this block, and is one block older for it */
    if (trial != NULL)
      trial->age++;
    return;
  }

  /* Trials skip candidates on later blocks, including individual planes. */
  if (w->compression == RWS_COMPACT)
    trial = NULL;

  /* planned once, for a block that is looked at twice */
  const rws_packing* plan = NULL;
  if (is_element_width(width) && rws_pack_plan(data, n, width, &packing, w->wholes))
    plan = &packing;

  if (w->stats != NULL && is_element_width(width)) {
    if (plan == NULL)
      w->stats->values[packing.failure]++;
    else if (packing.exponent != 0)
      w->stats->values[RWS_STAT_decimal_plans]++;
  }

  size_t records = 0;
  if (w->records != NULL && data == w->buffer && width == 1) {
    /* The text trial applies to the whole mixed block. Count the inner
       packing plans only if their layout wins. */
    bool text_zstd = w->text_zstd;
    w->text_zstd = false;
    rws_diagnostics* stats = w->stats;
    if (stats != NULL) {
      w->records->stats = *stats;
      w->stats = &w->records->stats;
    }
    records = encode_records(w, n);
    w->stats = stats;
    w->text_zstd = text_zstd;
  }

  bool recent = trial != NULL && trial->age + 1 < RWS_TRIAL_INTERVAL;
  bool follow = recent && trial->packed && plan != NULL;

  /* Keep this candidate for the full comparison if the trial fails.
     Only a frame smaller than the input can win. */
  uint8_t* buffer = w->work + BLOCK_HEADER_MAX;
  encoding plain = { buffer, 0, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
  if (w->compression != RWS_COMPACT && width == 8 && plan == NULL && repeated_doubles(data, n))
    plain.size = rws_zstd_compress(w->encoder, data, n, buffer, n);

  bool use_plain = plain.size != 0 && recent && trial->plain && plain_like_trial(w, trial, data, &plain);
  encoding best = use_plain ? plain : encode_block(w, data, n, width, trial, follow, plan, &plain);

  if (text) {
    if (w->prefix.size) {
      /* A width-one block has no packed candidate in the first buffer. */
      uint32_t length = (uint32_t) w->prefix.size;
      size_t size = rws_zstd_prefix(
        w->encoder,
        data,
        n,
        prefix_suffix(&w->prefix, length, (uint8_t*) w->codes),
        length,
        buffer + sizeof(length),
        n - sizeof(length)
      );
      if (size) {
        /* A reader can have extra bytes from a direct raw block, which
           looks the same as text on disk. Name the exact suffix used. */
        memcpy(buffer, &length, sizeof(length));
        encoding candidate = { buffer, sizeof(length) + size, RWS_CODEC_PREFIX, RWS_FILTER_NONE };
        consider(&best, &candidate, n, NULL);
      }
    }
    keep_prefix(&w->prefix, data, n);
  }

  /* Transpose the whole block, headers and all, when most bytes
     belong to literals of the same width. Their starting offset only
     rotates the planes. A partial row simply leaves shorter planes. */
  if (data == w->buffer && width == 1 && n >= RWS_FILTER_MIN_SIZE &&
      w->string_votes * w->string_stride > n / 2) {
    size_t stride = w->string_stride;
    uint8_t* planes = (uint8_t*) w->codes;
    size_t at = 0;
    for (size_t j = 0; j < stride; j++)
      for (size_t i = j; i < n; i += stride)
        planes[at++] = data[i];

    /* The prefix frame, if it won, occupies the first buffer. */
    uint8_t* dest = best.data == buffer ? buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX : buffer;
    dest[0] = (uint8_t) stride;
    size_t size = rws_zstd_compress(w->encoder, planes, n, dest + 1, n - 1);
    if (size != 0) {
      encoding candidate = { dest, size + 1, RWS_CODEC_STRING_PLANES, RWS_FILTER_NONE };
      consider(&best, &candidate, n, NULL);
    }
  }

  /* The unshuffled frame is independent of whether the block packed.
     Use a buffer that the winner no longer needs. */
  if (w->compression == RWS_COMPACT && is_element_width(width) && try_plain_frame(data, n, width, best.size)) {
    if (w->stats != NULL && width == 8)
      w->stats->plain_trials++;
    uint8_t* dest = best.data == buffer ? buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX : buffer;
    encoding frame = { dest, rws_zstd_compress(w->encoder, data, n, dest, n), RWS_CODEC_ZSTD, RWS_FILTER_NONE };
    if (frame.size != 0)
      consider(&best, &frame, n, plan);
  }
  size_t length = encode_block_header(header, n, &best, plan);

  if (follow && !packed_like_trial(trial, &best, length + best.size)) {
    follow = false;
    best = encode_block(w, data, n, width, trial, follow, plan, &plain);
    length = encode_block_header(header, n, &best, plan);
  }

  if (use_plain || follow) {
    trial->age++;
  } else if (trial != NULL) {
    trial->data = data;
    trial->packed = is_pack_filter(best.filter);
    trial->plain = plain.size != 0 && best.data == plain.data;
    trial->codec = best.codec;
    trial->packed_size = trial->packed ? rws_packed_size(n / width, packing.bits) : 0;
    trial->size = length + best.size;
    trial->probe = 0;
    trial->age = 0;
  }

  /* A little padding can give Zstandard whole bytes to match. Try only
     if compressing already beats straight packing on this block. */
  if (w->try_aligned && width == 8 && plan && n >= RWS_FILTER_MIN_SIZE &&
      plan->bits >= 5 && plan->bits < 16 && plan->bits != 8 &&
      best.size < rws_packed_size(n / width, plan->bits)) {
    rws_packing aligned = *plan;
    aligned.bits = aligned.bits < 8 ? 8 : 16;
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* third = second + bound + BLOCK_HEADER_MAX;
    uint8_t* packed = best.data == buffer ? second : buffer;
    uint8_t* frame = best.data == third ? second : third;
    size_t size = compress_aligned(w, data, n, &aligned, packed, frame, best.size);
    encoding candidate = { frame, size, RWS_CODEC_ZSTD, RWS_FILTER_PACK8 };
    if (size && block_size(n, &candidate, &aligned) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, &aligned);
    }
  }

  /* Keep the original winner intact in one of the three buffers. Its
     plan is no longer needed to produce codes, only to cost its header. */
  rws_packing alternative = { 0 };
  bool have_alternative = w->compression != RWS_FAST && width == 8 &&
                          rws_plan_outliers(data, n, plan, &alternative, w->wholes);
  bool grid_patches = false;
  if (w->try_grid && width == 8 && n >= RWS_FILTER_MIN_SIZE && !plan && !have_alternative &&
      rws_exact_division())
    have_alternative = rws_plan_grid(w, data, n, &alternative, &grid_patches) && !grid_patches;
  if (have_alternative) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* third = second + bound + BLOCK_HEADER_MAX;
    uint8_t* packed = best.data == buffer ? second : buffer;
    uint8_t* frame = best.data == third ? second : third;
    rws_pack(data, n, width, &alternative, w->wholes, w->codes, packed);

    size_t size = rws_packed_size(n / width, alternative.bits);
    encoding candidate = { packed, size, RWS_CODEC_STORED, RWS_FILTER_PACK8 };
    size_t compressed = rws_zstd_compress(w->encoder, packed, size, frame, bound);
    if (compressed != 0) {
      encoding smaller = { frame, compressed, RWS_CODEC_ZSTD, RWS_FILTER_PACK8 };
      consider(&candidate, &smaller, n, &alternative);
    }
    if (block_size(n, &candidate, &alternative) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, &alternative);
      plan = &alternative;
      /* The next block must try its own scale. */
      if (trial != NULL)
        *trial = (block_trial) { 0 };
    }
  }

  if (w->try_scales && width == 8 && n >= RWS_FILTER_MIN_SIZE && !plan && !have_alternative) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == second ? second + bound + BLOCK_HEADER_MAX : second;
    size_t size = rws_encode_scales(w, data, n, dest);
    encoding candidate = { dest, size, RWS_CODEC_STORED, RWS_FILTER_SCALES8 };
    if (size && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
    }
  }

  /* Keep the normal winner intact while testing a block-local alternative. */
  bool fits_palette = false;
  if (w->try_palette && is_element_width(width) && n >= RWS_FILTER_MIN_SIZE) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == second ? second + bound + BLOCK_HEADER_MAX : second;
    size_t size = rws_encode_palette(w, data, n, width, dest);
    fits_palette = size != 0;
    encoding candidate = { dest, size, RWS_CODEC_STORED, (width == 4 ? RWS_FILTER_PALETTE4 : RWS_FILTER_PALETTE8) };
    if (size != 0 && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
    }
  }

  /* Even the smallest large dictionary needs 12 bits per index. */
  if (w->try_double_dictionary && width == 8 && !fits_palette && !plan && !have_alternative &&
      length + best.size > rws_packed_size(n / 8, 12)) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == second ? second + bound + BLOCK_HEADER_MAX : second;
    size_t size = rws_encode_double_dictionary(w, data, n, dest);
    encoding candidate = { dest, size, RWS_CODEC_STORED, RWS_FILTER_DOUBLE_DICTIONARY };
    if (size && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
    }
  }

  if (w->try_xor64 && width == 8 && n >= RWS_FILTER_MIN_SIZE) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == second ? second + bound + BLOCK_HEADER_MAX : second;
    size_t size = rws_encode_xor64(w, data, n, width, dest);
    encoding candidate = { dest, size, RWS_CODEC_ZSTD, RWS_FILTER_XOR64 };
    if (size != 0 && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
    }
  }

  if (w->try_delta && is_element_width(width) && n >= RWS_FILTER_MIN_SIZE) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == second ? second + bound + BLOCK_HEADER_MAX : second;
    size_t size = rws_encode_delta(w, data, n, width, best.size, dest);
    encoding candidate = { dest, size, RWS_CODEC_STORED, (width == 4 ? RWS_FILTER_DELTA4 : RWS_FILTER_DELTA8) };
    if (size != 0 && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
    }
  }

  if (w->try_patches && is_element_width(width) && n >= RWS_FILTER_MIN_SIZE) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == second ? second + bound + BLOCK_HEADER_MAX : second;
    size_t size = rws_encode_patches(w, data, n, width, grid_patches ? &alternative : NULL, dest);
    encoding candidate = { dest, size, RWS_CODEC_STORED, (width == 4 ? RWS_FILTER_PATCHES4 : RWS_FILTER_PATCHES8) };
    if (size != 0 && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
    }
  }

  if ((w->predict_rows || w->column_rows || w->derived_rows) &&
      is_element_width(width) && n >= RWS_FILTER_MIN_SIZE) {
    size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* third = second + bound + BLOCK_HEADER_MAX;
    /* Preserve the current winner while the next trial uses the other
       two buffers. A trial can itself compare several frames. */
    size_t rows[] = { w->predict_rows, w->column_rows, w->derived_rows };
    for (unsigned i = 0; i < 3; i++) {
      if (!rows[i])
        continue;
      uint8_t* dest = best.data == buffer ? second : buffer;
      uint8_t* scratch = best.data == third ? second : third;
      size_t size;
      if (i == 0)
        size = rws_encode_prediction(w, data, n, width, dest, scratch);
      else if (i == 1)
        size = rws_encode_columns(w, data, n, width, dest, scratch);
      else
        size = rws_encode_derived(w, data, n, width, dest);
      unsigned filter = i ? (width == 4 ? RWS_FILTER_COLUMNS4 : RWS_FILTER_COLUMNS8)
                          : (width == 4 ? RWS_FILTER_PREDICT4 : RWS_FILTER_PREDICT8);
      encoding candidate = { dest, size, RWS_CODEC_STORED, filter };
      if (size && block_size(n, &candidate, NULL) < length + best.size) {
        best = candidate;
        length = encode_block_header(header, n, &best, NULL);
      }
    }
  }

  if (w->try_ordered && width == 8 && n >= RWS_FILTER_MIN_SIZE && plan == NULL) {
    uint8_t* second = buffer + RWS_BLOCK_SIZE + BLOCK_HEADER_MAX;
    uint8_t* third = second + rws_zstd_bound(RWS_BLOCK_SIZE) + BLOCK_HEADER_MAX;
    uint8_t* dest = best.data == buffer ? second : buffer;
    uint8_t* scratch = best.data == third ? second : third;
    size_t size = rws_encode_ordered(w, data, n, dest, scratch);
    encoding candidate = { dest, size, RWS_CODEC_STORED, RWS_FILTER_PREDICT8 };
    if (size && block_size(n, &candidate, NULL) < length + best.size) {
      best = candidate;
      length = encode_block_header(header, n, &best, NULL);
      if (trial != NULL)
        *trial = (block_trial) { 0 };
    }
  }

  if (records) {
    encoding gathered = { w->records->encoded, records, RWS_CODEC_RECORDS, RWS_FILTER_NONE };
    size_t bytes = block_size(n, &gathered, NULL);
    if (bytes < length + best.size) {
      w->versions |= RWS_VERSION_RECORDS;
      if (w->stats != NULL) {
        *w->stats = w->records->stats;
        account_block(w, data, &gathered, bytes);
      }
      length = encode_block_header(header, n, &gathered, NULL);
      writer_write(w, header, length);
      writer_write(w, gathered.data, gathered.size);
      return;
    }
  }

  /* Compare against the final whole-block winner, including outliers and
     any enabled filters. A winning grid must still compete with the
     subdivisions the failed decimal plan would have tried. */
  bool decimal_alternative = have_alternative && alternative.exponent > 0 &&
                             alternative.exponent <= RWS_MAX_EXPONENT;
  const rws_packing* split_plan = width == 8 && plan && plan->exponent > RWS_MAX_EXPONENT ? NULL : plan;
  size_t step = w->compression == RWS_FAST ? 0 : subdivision(w, data, n, width, split_plan);
  if (step != 0 && write_smaller_blocks(w, data, n, width, step, &best, header, length, stable)) {
    if (trial != NULL)
      memset(trial, 0, sizeof(*trial));
    if (w->stats != NULL && decimal_alternative)
      w->stats->values[RWS_STAT_decimal_plans]++;
    return;
  }

  uint32_t version = block_version(best.filter);
  if ((best.filter == RWS_FILTER_PACK8 && plan->exponent > RWS_MAX_EXPONENT) ||
      (best.filter == RWS_FILTER_PATCHES8 && best.data[8] > RWS_MAX_EXPONENT))
    version |= RWS_VERSION_GRID;
  if (version == RWS_VERSION_COLUMNS && best.data[0] >= RWS_DERIVED_FIRST)
    version = RWS_VERSION_DERIVED;
  if (version == RWS_VERSION_PREDICT && best.data[0] >= RWS_ORDERED_FIRST)
    version = RWS_VERSION_ORDERED;
  if (best.codec == RWS_CODEC_PREFIX)
    version = RWS_VERSION_PREFIX;
  if (best.codec == RWS_CODEC_STRING_PLANES)
    version = RWS_VERSION_STRING_PLANES;
  w->versions |= version;
  if (w->stats != NULL) {
    account_block(w, data, &best, length + best.size);
    if (decimal_alternative)
      w->stats->values[RWS_STAT_decimal_plans]++;
    if ((plan != NULL || have_alternative) && !is_pack_filter(best.filter))
      w->stats->values[RWS_STAT_pack_lost]++;
  }

  /* A losing split has already written the saved whole block. */
  if (step != 0)
    return;

  if (best.data == data) {
    writer_write(w, header, length);
    if (stable && writer_borrows(w, n))
      borrow(w, w->output_size, data, n);
    else
      writer_write(w, data, n);
    return;
  }

  uint8_t* start = w->work + (best.data - w->work) - length;
  memcpy(start, header, length);
  writer_write(w, start, length + best.size);
}

/* Use the same block trials when measuring a matrix as when writing it.
   A trial can run while the previous metadata block is still buffered. */
static void write_payload_blocks(rws_writer* w, const void* data, size_t n, unsigned width, bool stable)
{
  size_t buffered = w->payload_bytes;
  const uint8_t* bytes = data;
  block_trial trial = { 0 };
  for (size_t offset = 0; offset < n; offset += RWS_BLOCK_SIZE) {
    size_t size = n - offset < RWS_BLOCK_SIZE ? n - offset : RWS_BLOCK_SIZE;

    /* the last full block has none to hand a trial on to, and is spared
       sampling itself for the next; many a vector is a single block */
    trial.lost.final = n - offset < 2 * RWS_BLOCK_SIZE;

    if (w->predict_rows || w->column_rows || w->derived_rows)
      w->predict_start = offset / width;

    w->payload_bytes = stable ? size : 0;

    /* a last block that is shorter is tried every way: its size says
       nothing next to that of the others */
    write_block(w, bytes + offset, size, width, size == RWS_BLOCK_SIZE ? &trial : NULL, stable);
  }
  w->payload_bytes = buffered;
}

/* The data may be a temporary index or column, so never borrow it. */
void rws_matrix_blocks(rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  write_payload_blocks(w, data, n, width, false);
}

/* Numeric blocks end the text prefix but never modify its bytes. Histories
   advance once, on the original payload, after we choose the layout. */
size_t rws_matrix_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  size_t bytes = 0;
  size_t prefix = w->prefix.size;
  uint32_t versions = w->versions;
  rws_diagnostics* stats = w->stats;
  w->stats = NULL;
  w->count_bytes = &bytes;
  rws_matrix_blocks(w, data, n, width);
  w->count_bytes = NULL;
  w->stats = stats;
  w->versions = versions;
  w->prefix.size = prefix;
  w->lookup_tried = false;
  memset(w->lookup, 0, sizeof(w->lookup));
  return bytes;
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

  /* the buffer is filled again, so a block is not borrowed from it */
  if (w->blocks)
    write_block(w, w->buffer, w->size, width, NULL, false);
  else
    writer_write(w, w->buffer, w->size);

  w->size = 0;
  w->string_votes = 0;
  w->payload_bytes = 0;
  w->small_payloads = 0;
  if (w->records != NULL) {
    w->records->count = w->records->end = 0;
    memset(w->records->size, 0, sizeof(w->records->size));
  }
}

/* Fast skips optional searches. An explicit switch bypasses the
   balanced sampling policy so each method can be measured in isolation. */
static rws_search search_method(const rws_writer* w, const char* name, rws_search balanced)
{
  if (w->compression == RWS_FAST)
    return RWS_SKIP;
  const char* value = getenv(name);
  if (value != NULL && strcmp(value, "0") == 0)
    return RWS_SKIP;
  if (w->compression == RWS_COMPACT || (value != NULL && strcmp(value, "1") == 0))
    return RWS_FULL;
  return balanced;
}

static bool try_method(const rws_writer* w, const char* name)
{
  return search_method(w, name, RWS_SKIP) == RWS_FULL;
}

void rws_writer_start_blocks(rws_writer* w)
{
  w->try_palette = try_method(w, "RWS_PALETTE");
  w->try_double_dictionary = try_method(w, "RWS_DOUBLE_DICTIONARY");
  w->try_scales = RWS_EXACT_DIVISION && try_method(w, "RWS_SCALES");
  w->try_xor64 = try_method(w, "RWS_XOR64");
  w->try_delta = search_method(w, "RWS_DELTA", RWS_SAMPLE);
  w->try_predict = try_method(w, "RWS_PREDICT");
  w->try_matrix_rows = search_method(w, "RWS_MATRIX_ROWS", RWS_SAMPLE);
  w->try_ordered = try_method(w, "RWS_ORDERED");
  w->try_group = try_method(w, "RWS_GROUP");
  w->try_linear = try_method(w, "RWS_LINEAR");
  w->try_derived = try_method(w, "RWS_DERIVED");
  w->try_radix = try_method(w, "RWS_RADIX");
  w->try_aligned = search_method(w, "RWS_ALIGN", RWS_SAMPLE);
  w->try_string_planes = search_method(w, "RWS_STRING_PLANES", RWS_FULL) == RWS_FULL;
  w->try_chunks = try_method(w, "RWS_LARGE_DICTIONARIES");
  w->try_patches = try_method(w, "RWS_PATCHES");
  w->try_grid = RWS_EXACT_DIVISION && search_method(w, "RWS_GRID", RWS_FULL) == RWS_FULL;
  w->try_records = search_method(w, "RWS_RECORDS", RWS_SAMPLE);
  w->try_prefix = try_method(w, "RWS_TEXT_PREFIX");
  w->text_zstd = try_method(w, "RWS_TEXT_ZSTD");

  /* The fixed sample of string references is cheap enough for fast
     mode too. Only the explicit opt-out disables it. */
  const char* deltas = getenv("RWS_STRING_DELTAS");
  w->try_string_deltas = deltas == NULL || strcmp(deltas, "0") != 0;

  rws_search payloads = search_method(w, "RWS_DEDUP_PAYLOADS", RWS_SAMPLE);
  w->payloads.enabled = payloads != RWS_SKIP;
  w->payloads.sampled = payloads == RWS_SAMPLE;

  /* see write_block() for what goes where */
  w->work = malloc(RWS_BLOCK_SIZE + 3 * BLOCK_HEADER_MAX + 2 * rws_zstd_bound(RWS_BLOCK_SIZE));
  w->codes = malloc(RWS_BLOCK_SIZE);
  w->wholes = malloc(RWS_BLOCK_SIZE);
  w->encoder = rws_zstd_encoder_create();
  if (w->work == NULL || w->codes == NULL || w->wholes == NULL || w->encoder == NULL)
    Rf_error("rws: cannot allocate memory");

  if (w->stats != NULL)
    w->stats->values[RWS_STAT_metadata] += w->size;
  writer_write(w, w->buffer, w->size);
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

/* 'stable' as for write_block() */
static void put(rws_writer* w, const void* data, size_t n, unsigned width, bool stable)
{
  if (n == 0)
    return;

  /* Data that would fill the buffer bypasses it. So do elements that are
     worth filtering, since a block is filtered as a whole. */
  bool direct = n >= w->capacity || (w->blocks && is_element_width(width) && n >= RWS_FILTER_MIN_SIZE);
  if (direct && writer_streams(w)) {
    rws_writer_flush(w, 1);
    if (!w->blocks) {
      /* straight to the file, without a copy */
      writer_write(w, data, n);
      return;
    }

    write_payload_blocks(w, data, n, width, stable);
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
  if (!w->blocks && writer_borrows(w, n)) {
    borrow(w, w->size, data, n);
    return;
  }

  put(w, data, n, width, true);
  if (w->try_records && n && n < RWS_FILTER_MIN_SIZE && n <= RECORD_LENGTH_MASK &&
      kind >= RWS_LGL && kind <= RWS_REAL)
    note_record(w, n, kind);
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
  free(w->split);
  free(w->records);
  free(w->prefix.bytes);
  free(w->work);
  free(w->codes);
  free(w->wholes);
  rws_forget_keys(&w->history);
  rws_free_columns(w->columns);
  rws_free_derived(w->derived);
  free(w->output);
  free(w->borrowed);

  if (w->kept != NULL)
    R_ReleaseObject(w->kept);

  rws_zstd_encoder_free(w->encoder);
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
static bool raw_fill(rws_reader* r, size_t n)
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

static uint8_t raw_u8(rws_reader* r)
{
  if (r->raw_cur == r->raw_end && !raw_fill(r, 1))
    rws_corrupt("unexpected end of input");

  return *r->raw_cur++;
}

static uint64_t raw_varint(rws_reader* r)
{
  uint64_t value = 0;

  for (int shift = 0; shift < 63; shift += 7) {
    uint8_t byte = raw_u8(r);
    value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return value;
  }

  /* as in rws_get_varint() */
  uint8_t last = raw_u8(r);
  if (last > 1)
    rws_corrupt("overlong integer");

  return value | (uint64_t) last << 63;
}

static void raw_read(rws_reader* r, uint8_t* data, size_t n)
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

typedef struct block {
  size_t size;          /* decoded */
  size_t filtered_size; /* what the codec was given */
  size_t stored_size;
  unsigned codec;
  unsigned filter;
  rws_packing packing;
} block;

static void read_packing(rws_reader* r, block* b)
{
  rws_packing* packing = &b->packing;

  uint8_t byte = raw_u8(r);
  packing->bits = byte & RWS_PACK_BITS_MASK;
  packing->n_special = byte >> RWS_PACK_SPECIAL_SHIFT;
  if (packing->bits > 32)
    rws_corrupt("invalid packing");

  /* each kind of special element has a code of its own, and is the
     value of an element */
  if (packing->n_special > (uint64_t) 1 << packing->bits)
    rws_corrupt("invalid packing");
  if (packing->n_special > b->size / filter_width(b->filter))
    rws_corrupt("invalid packing");

  packing->exponent = 0;
  if (b->filter == RWS_FILTER_PACK8) {
    packing->exponent = raw_u8(r);
    if (packing->exponent > RWS_MAX_GRID ||
        (packing->exponent > RWS_MAX_EXPONENT && !(r->block_versions & RWS_VERSION_GRID)))
      rws_corrupt("invalid packing");
    if (packing->exponent != 0 && !rws_exact_division())
      Rf_error("rws: input holds numbers in a form that cannot be read exactly on this platform");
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
        bytes[k] = raw_u8(r);

      memcpy(&packing->special[j], bytes, sizeof(bytes));
    }
  }
}

static void read_block_header(rws_reader* r, block* b)
{
  uint64_t size = raw_varint(r);
  if (size == 0 || size > RWS_BLOCK_SIZE)
    rws_corrupt("invalid block size");

  uint8_t method = raw_u8(r);
  b->size = (size_t) size;
  b->filtered_size = b->size;
  b->codec = method & RWS_CODEC_MASK;
  b->filter = method >> 4;
  if (method == RWS_METHOD_SCALES8) {
    b->filter = RWS_FILTER_SCALES8;
    b->codec = RWS_CODEC_STORED;
  } else if (method == RWS_METHOD_DOUBLE_DICTIONARY) {
    b->filter = RWS_FILTER_DOUBLE_DICTIONARY;
    b->codec = RWS_CODEC_STORED;
  }

  if (b->codec == RWS_CODEC_STRING_PLANES &&
      (!(r->block_versions & RWS_VERSION_STRING_PLANES) || b->filter != RWS_FILTER_NONE))
    rws_corrupt("invalid string planes");

  if (b->codec == RWS_CODEC_PREFIX &&
      (!(r->block_versions & RWS_VERSION_PREFIX) || b->filter != RWS_FILTER_NONE || !r->prefix.size))
    rws_corrupt("invalid text prefix");

  uint32_t version = block_version(b->filter);
  if (version == RWS_VERSION_COLUMNS)
    version |= RWS_VERSION_DERIVED;
  if (b->filter == RWS_FILTER_PREDICT8)
    version |= RWS_VERSION_ORDERED;
  if (b->filter > RWS_FILTER_PACK8 && !(version & r->block_versions))
    rws_corrupt("unknown block filter");
  if (b->size % filter_width(b->filter) != 0)
    rws_corrupt("invalid block");

  if (is_pack_filter(b->filter)) {
    read_packing(r, b);
    b->filtered_size = rws_packed_size(b->size / filter_width(b->filter), b->packing.bits);
  }

  if (b->filter == RWS_FILTER_XOR64 && b->codec != RWS_CODEC_ZSTD)
    rws_corrupt("invalid xor64 block");

  if (stored_length(b->filter)) {
    uint64_t bytes = raw_varint(r);
    if (b->codec != RWS_CODEC_STORED || bytes == 0 || bytes >= b->size)
      rws_corrupt("invalid stored filter block");
    b->filtered_size = (size_t) bytes;
  }

  b->stored_size = b->filtered_size;
  switch (b->codec) {
  case RWS_CODEC_STORED:
    /* shuffling only rearranges, so it is never all that was done */
    if (b->filter == RWS_FILTER_SHUFFLE4 || b->filter == RWS_FILTER_SHUFFLE8)
      rws_corrupt("invalid block");
    break;
  case RWS_CODEC_RECORDS:
    if (b->filter != RWS_FILTER_NONE || !(r->block_versions & RWS_VERSION_RECORDS))
      rws_corrupt("invalid record block");
    /* fall through */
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

static void read_records(rws_reader* r, const block* b, uint8_t* dest);

/* Decode the data of the block whose header was just read into 'dest'. */
static void read_block_data(rws_reader* r, const block* b, uint8_t* dest)
{
  r->unpolled += b->size;

  /* a filter is undone from the work area */
  uint8_t* target = b->filter == RWS_FILTER_NONE ? dest : r->work;

  if (b->codec == RWS_CODEC_RECORDS) {
    read_records(r, b, dest);
  } else if (b->codec == RWS_CODEC_STORED) {
    raw_read(r, target, b->filtered_size);
  } else {
    /* a stored size is smaller than RWS_BLOCK_SIZE, so the buffer can hold it */
    if (!raw_fill(r, b->stored_size))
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
        prefix_suffix(&r->prefix, length, r->work),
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

  if (r->block_versions & RWS_VERSION_PREFIX) {
    if (b->filter == RWS_FILTER_NONE && b->size >= RWS_FILTER_MIN_SIZE)
      keep_prefix(&r->prefix, dest, b->size);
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
      if (!(r->block_versions & RWS_VERSION_DERIVED))
        rws_corrupt("invalid column transform");
      rws_decode_derived(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    } else {
      if (!(r->block_versions & RWS_VERSION_COLUMNS))
        rws_corrupt("invalid column transform");
      rws_decode_columns(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    }
    break;
  case RWS_FILTER_PREDICT4:
  case RWS_FILTER_PREDICT8:
    rws_decode_prediction(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    break;
  case RWS_FILTER_PALETTE4:
  case RWS_FILTER_PALETTE8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_palette(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    break;
  case RWS_FILTER_XOR64:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_xor64(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    break;
  case RWS_FILTER_DELTA4:
  case RWS_FILTER_DELTA8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_delta(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    break;
  case RWS_FILTER_PATCHES4:
  case RWS_FILTER_PATCHES8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_decode_patches(r, b->filtered_size, b->size, filter_width(b->filter), dest);
    break;
  case RWS_FILTER_SHUFFLE4:
  case RWS_FILTER_SHUFFLE8:
    rws_unshuffle(r->work, dest, b->size, filter_width(b->filter));
    break;
  case RWS_FILTER_PACK4:
  case RWS_FILTER_PACK8:
    memset(r->work + b->filtered_size, 0, RWS_PACK_SLACK);
    rws_unpack(r->work, b->size, filter_width(b->filter), &b->packing, r->codes, dest);
    break;
  default:
    break;
  }
}

/* Reverse the gathering before any item is read. Nested blocks use only
   the original filters. Give them a bounded input and no version bits. */
static void read_records(rws_reader* r, const block* b, uint8_t* dest)
{
  if (!raw_fill(r, b->stored_size))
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

  unsigned mask = raw_u8(&child);
  if ((mask & 3) != 3 || mask <= 3 || mask >= (1u << RECORD_PARTS))
    rws_corrupt("invalid record streams");

  const uint8_t* stream[RECORD_PARTS] = { NULL };
  size_t size[RECORD_PARTS] = { 0 };
  size_t total = 0;
  for (unsigned i = 0; i < RECORD_PARTS; i++) {
    if (!(mask & (1u << i)))
      continue;
    block part;
    read_block_header(&child, &part);
    if (part.codec > RWS_CODEC_ZSTD || part.filter > RWS_FILTER_PACK8)
      rws_corrupt("invalid record block");
    if (i == RECORD_MAP) {
      if (part.size % 4 || part.size > b->size)
        rws_corrupt("invalid record map");
    } else if (total + part.size > b->size) {
      rws_corrupt("invalid record streams");
    }
    uint8_t* data = i == RECORD_MAP ? r->records : r->records + RWS_BLOCK_SIZE + total;
    read_block_data(&child, &part, data);
    stream[i] = data;
    size[i] = part.size;
    if (i != RECORD_MAP)
      total += part.size;
  }

  if (total != b->size || child.raw_cur != child.raw_end)
    rws_corrupt("invalid record streams");

  for (size_t j = 0; j < size[RECORD_MAP]; j += 4) {
    uint32_t entry;
    memcpy(&entry, stream[RECORD_MAP] + j, 4);
    size_t gap = entry >> 12;
    size_t length = entry & RECORD_LENGTH_MASK;
    unsigned i = (entry & 3) + RECORD_LOGICAL;
    if (!length || (i == RECORD_ID && length != 4) || (i == RECORD_DOUBLE && length % 8) ||
        gap > size[RECORD_BYTES] || length > size[i])
      rws_corrupt("invalid record map");
    memcpy(dest, stream[RECORD_BYTES], gap);
    stream[RECORD_BYTES] += gap;
    size[RECORD_BYTES] -= gap;
    dest += gap;
    memcpy(dest, stream[i], length);
    stream[i] += length;
    size[i] -= length;
    dest += length;
  }

  for (unsigned i = RECORD_LOGICAL; i < RECORD_PARTS; i++)
    if (size[i])
      rws_corrupt("invalid record map");
  memcpy(dest, stream[RECORD_BYTES], size[RECORD_BYTES]);
}

static void fill_from_blocks(rws_reader* r, size_t n)
{
  size_t available = (size_t) (r->end - r->cur);
  memmove(r->decoded, r->cur, available);
  r->cur = r->decoded;
  r->end = r->decoded + available;

  while (available < n) {
    block b;
    read_block_header(r, &b);
    read_block_data(r, &b, r->decoded + available);

    available += b.size;
    r->end = r->decoded + available;
  }
}

/* Read 'n' bytes into 'data', given that nothing decoded is left to take them from. */
static void read_from_blocks(rws_reader* r, uint8_t* data, size_t n)
{
  while (n > 0) {
    block b;
    read_block_header(r, &b);

    if (b.size <= n) {
      /* a block that lies within what is wanted is decoded where it belongs */
      read_block_data(r, &b, data);
      data += b.size;
      n -= b.size;

      /* what is read into belongs to a caller, which has it protected */
      rws_reader_poll(r);
      continue;
    }

    read_block_data(r, &b, r->decoded);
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
