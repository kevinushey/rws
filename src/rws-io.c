/* Both have to come before any header. No other source opens a file, so
   they are here, where every build of the library gets them. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
# define _GNU_SOURCE /* O_PATH */
#endif
#ifndef _FILE_OFFSET_BITS
# define _FILE_OFFSET_BITS 64 /* files of 2 GiB and more on 32-bit Linux */
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>

#ifdef __linux__
# include <linux/magic.h>
# include <sys/vfs.h>
#endif

#ifdef _WIN32
# include <io.h>
# include <process.h>
# include <windows.h>
#else
# include <sys/types.h>
# include <unistd.h>
#endif

#include "rws-internal.h"

/* ---- platform ---- */

#ifdef _WIN32
/* Changing LC_CTYPE changes the bytes R gives us, but not the code page
   the narrow Windows file APIs use. The same bytes can name another file. */
static void check_path_encoding(const char* path)
{
  while (*path && (unsigned char) *path < 128)
    path++;
  if (!*path)
    return;

  UINT page = AreFileApisANSI() ? GetACP() : GetOEMCP();
  char native[RWS_ENCODING_MAX + 1];
  rws_native_encoding(native, sizeof(native));
  if (page == CP_UTF8 && strcmp(native, "UTF-8") == 0)
    return;

  char encoding[16];
  snprintf(encoding, sizeof(encoding), "CP%u", page);
  if (strcmp(native, encoding) != 0)
    rws_io_error("rws: non-ASCII paths require R and Windows to use the same file code page");
}
#endif

static int process_id(void)
{
#ifdef _WIN32
  return _getpid();
#else
  return (int) getpid();
#endif
}

/* The flag that keeps a file from the programs that a wrapper starts. On
   Windows, one that still ran would also keep it from being moved. */
#ifdef _WIN32
# define NOT_INHERITED _O_NOINHERIT
#else
# define NOT_INHERITED O_CLOEXEC
#endif

/* The stream of 'fd', which is closed if it cannot have one. Returns NULL
   with errno set. */
static FILE* open_stream(int fd, const char* mode)
{
#ifdef _WIN32
  FILE* file = _fdopen(fd, mode);
#else
  FILE* file = fdopen(fd, mode);
#endif
  if (file == NULL) {
    int error = errno;
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
    errno = error;
  }

  return file;
}

/* Returns NULL, or why the file was not moved, which 'text' may hold. */
static const char* replace_file(const rws_writer* w, char* text, size_t size)
{
#ifdef _WIN32
  /* rename() on Windows fails when the destination exists */
  if (MoveFileExA(w->temp_path, w->path, MOVEFILE_REPLACE_EXISTING))
    return NULL;

  /* It does not set errno, and its own messages end in a line break. */
  DWORD error = GetLastError();
  DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  DWORD n = FormatMessageA(flags, NULL, error, 0, text, (DWORD) size, NULL);
  if (n == 0)
    snprintf(text, size, "error %lu", (unsigned long) error);
  while (n > 0 && (text[n - 1] == '\r' || text[n - 1] == '\n'))
    text[--n] = '\0';
  return text;
#else
  (void) text;
  (void) size;
  return renameat(w->directory, w->temp_path, w->directory, w->path) == 0 ? NULL : strerror(errno);
#endif
}

/* Reopen the pinned destination directory with a descriptor that can sync.
   The directory used to resolve the destination may be O_PATH on Linux. */
#ifndef _WIN32
static int open_destination_directory(const rws_writer* w)
{
  return openat(w->directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}
#endif

#ifndef _WIN32
typedef char rws_offsets_have_64_bits[sizeof(off_t) >= 8 ? 1 : -1];
#endif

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

static bool seek_to(FILE* file, uint64_t offset)
{
#ifdef _WIN32
  return _fseeki64(file, (__int64) offset, SEEK_SET) == 0;
#else
  return fseeko(file, (off_t) offset, SEEK_SET) == 0;
#endif
}

/* ---- blocks ---- */

void rws_keep_prefix(rws_prefix* prefix, const uint8_t* data, size_t n)
{
  if (prefix->bytes == NULL) {
    prefix->bytes = malloc(RWS_TEXT_HISTORY_SIZE);
    if (prefix->bytes == NULL)
      rws_no_memory("rws: cannot allocate text prefix");
  }
  size_t at = prefix->size ? prefix->next : 0;
  size_t first = RWS_TEXT_HISTORY_SIZE - at;
  if (first > n)
    first = n;
  memcpy(prefix->bytes + at, data, first);
  if (first < n)
    memcpy(prefix->bytes, data + first, n - first);
  prefix->next = (at + n) % RWS_TEXT_HISTORY_SIZE;
  size_t size = prefix->size + n;
  prefix->size = size < RWS_PREFIX_SIZE ? size : RWS_PREFIX_SIZE;
}

/* A reader may retain a long raw vector without ever needing a prefix.
   Move what is kept only when the requested suffix actually wraps. It
   then starts the ring, which has room for as much again before the next
   wrap: small blocks that each use all of it do not each have it moved. */
const uint8_t* rws_prefix_suffix(rws_prefix* prefix, size_t n)
{
  RWS_BOUND(n <= prefix->size);
  if (prefix->next != 0 && prefix->next < n) {
    size_t first = prefix->size - prefix->next;
    memmove(prefix->bytes + first, prefix->bytes, prefix->next);
    memcpy(prefix->bytes, prefix->bytes + RWS_TEXT_HISTORY_SIZE - first, first);
    prefix->next = prefix->size;
  }
  size_t end = prefix->next ? prefix->next : RWS_TEXT_HISTORY_SIZE;
  RWS_BOUND(n <= end);
  return prefix->bytes + (end - n);
}

/* ---- writer ---- */

/* Room for what create_temporary_file() puts after a prefix. */
#define RWS_TEMP_SUFFIX_MAX 32

/* How much of 'path' comes before the name of the file. */
RWS_TAKES(path, n) RWS_RETURNS_AT_MOST(n)
static size_t directory_length(const char* path, size_t n)
{
  while (n != 0) {
    char c = path[n - 1];
#ifdef _WIN32
    if (c == '/' || c == '\\' || c == ':')
#else
    if (c == '/')
#endif
      break;
    n--;
  }
  return n;
}

#ifndef _WIN32
/* Pin the directory and leave just the basename in w->path. A wrapper
   can change the working directory or redirect a directory symlink. */
static void open_parent(rws_writer* w)
{
  char* path = w->path;
  size_t length = strlen(path);
  size_t prefix = directory_length(path, length);
  if (prefix == 0 && w->directory != AT_FDCWD)
    return;

  /* Searching a directory need not require permission to list it. */
# if defined(O_PATH)
  int mode = O_PATH;
# elif defined(O_SEARCH)
  int mode = O_SEARCH;
# else
  int mode = O_RDONLY;
# endif
  char* name = path + prefix;
  char first = *name;
  *name = '\0';
  int fd = openat(w->directory, prefix ? path : ".", mode | O_DIRECTORY | O_CLOEXEC);
  *name = first;
  if (fd < 0)
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(errno));

  if (w->directory >= 0)
    close(w->directory);
  w->directory = fd;
  memmove(path, name, length - prefix + 1);
}

/*
 * renameat() replaces a final symlink itself. Follow it before creating
 * the temporary file, resolving each target relative to its own parent.
 * On commit, refuse a new link and recheck permissions in case a wrapper
 * changed the file. Return -1 when there are no permissions to preserve.
 */
static int destination_mode(rws_writer* w, bool resolve)
{
  struct stat st;
  /* Honor the system's limit across the whole path, including links in
     directory components. A dangling link can still name a new file. */
  struct stat original;
  bool exists = resolve && fstatat(w->directory, w->path, &original, 0) == 0;
  if (resolve && !exists && errno != ENOENT)
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(errno));
  if (exists && S_ISDIR(original.st_mode))
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(EISDIR));

  for (int links = 0;; links++) {
    if (resolve)
      open_parent(w);
    if (fstatat(w->directory, w->path, &st, AT_SYMLINK_NOFOLLOW) != 0) {
      if (errno == ENOENT && !exists)
        return -1;
      rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(errno));
    }
    if (!resolve || !S_ISLNK(st.st_mode))
      break;

#ifdef __linux__
    /* A procfs link can name an open file, even one already unlinked.
       Its displayed target is not a pathname we can replace. */
    struct statfs fs;
    if (fstatfs(w->directory, &fs) != 0 || fs.f_type == PROC_SUPER_MAGIC)
      rws_io_error("rws: cannot open '%s' for writing through this link", w->requested_path);
#endif

    /* Also bound the loop if links change during resolution. */
    if (links == 40)
      rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(ELOOP));
    char target[PATH_MAX];
    ssize_t n = readlinkat(w->directory, w->path, target, sizeof(target));
    if (n <= 0 || (size_t) n == sizeof(target)) {
      int error = n < 0 ? errno : (n == 0 ? ENOENT : ENAMETOOLONG);
      rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(error));
    }
    char* path = malloc((size_t) n + 1);
    if (path == NULL)
      rws_no_memory("rws: cannot allocate memory");
    memcpy(path, target, (size_t) n);
    path[n] = '\0';
    free(w->path);
    w->path = path;
  }

  if (resolve && (!exists || original.st_dev != st.st_dev || original.st_ino != st.st_ino))
    rws_io_error("rws: cannot open '%s' for writing: destination changed", w->requested_path);
  if (S_ISDIR(st.st_mode))
    return -1; /* made by a wrapper: let the rename fail */
  if (!S_ISREG(st.st_mode))
    rws_io_error("rws: cannot open '%s' for writing: not a regular file", w->requested_path);
  if (!(st.st_mode & 0222) || faccessat(w->directory, w->path, W_OK, 0) != 0)
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(EACCES));
  return st.st_mode & 0777;
}
#endif

/*
 * Create a file that does not exist yet, named by the first 'prefix'
 * bytes already in 'temp', then 'stem', this process and a count. Its name is
 * left in 'temp', which has 'size' bytes. Returns a descriptor for
 * writing, or -1 with errno set.
 */
RWS_TAKES(temp, size) RWS_REQUIRES(prefix < size)
static int create_temporary_file(
  const rws_writer* w,
  char* temp,
  size_t size,
  size_t prefix,
  const char* stem,
  int mode
)
{
  int pid = process_id();
  for (unsigned i = 0; i < 1024; i++) {
    int written = snprintf(temp + prefix, size - prefix, "%s.%d.%u.tmp", stem, pid, i);
    if (written < 0 || (size_t) written >= size - prefix) {
      errno = ENAMETOOLONG;
      return -1;
    }

#ifdef _WIN32
    int fd = _open(temp, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | NOT_INHERITED, mode);
#else
    int fd = openat(w->directory, temp, O_WRONLY | O_CREAT | O_EXCL | NOT_INHERITED, mode < 0 ? 0666 : 0600);
#endif
    if (fd >= 0 || errno != EEXIST)
      return fd;
  }

  return -1;
}

/* The R package and a program embedding R may both be writing the
   same file from a callback. Only the writer that created a temporary
   file may write to it or remove it during cleanup. */
static void open_temporary_file(rws_writer* w)
{
#ifdef _WIN32
  int mode = _S_IREAD | _S_IWRITE;
  DWORD attributes = GetFileAttributesA(w->path);
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(EISDIR));
#else
  int mode = destination_mode(w, true);
#endif
  const char* path = w->path;
  size_t length = strlen(path);
  size_t size = length + RWS_TEMP_SUFFIX_MAX;
  char* temp = malloc(size);
  if (temp == NULL)
    rws_no_memory("rws: cannot allocate memory");

  memcpy(temp, path, length);

  /* The destination's name with a suffix can be longer than a file
     name may be when the destination's own is not. Platforms report
     that with different errors, so after any failure try a short name
     in the same directory. */
  int fd = create_temporary_file(w, temp, size, length, "", mode);
  if (fd < 0)
    fd = create_temporary_file(w, temp, size, directory_length(path, length), "rws", mode);

  if (fd < 0) {
    int error = errno;
    free(temp);
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(error));
  }

  w->temp_path = temp;
  w->file = open_stream(fd, "wb");
  if (w->file == NULL)
    rws_io_error("rws: cannot open '%s' for writing: %s", w->requested_path, strerror(errno));
}

RWS_TAKES(path, size) RWS_RETURNS(size)
static char* copy_path(const char* path, size_t size)
{
  char* copy = malloc(size);
  if (copy == NULL)
    rws_no_memory("rws: cannot allocate memory");
  memcpy(copy, path, size);
  return copy;
}

RWS_TAKES(path, size) RWS_REQUIRES(size > 0) RWS_PRESERVES(w, size)
static void set_destination(rws_writer* w, const char* path, size_t size)
{
  w->requested_path = copy_path(path, size);

  /* It would be the current directory on Windows, and a new file elsewhere. */
  if (path[0] == '\0')
    rws_io_error("rws: cannot open '%s' for writing: %s", path, strerror(ENOENT));

#ifdef _WIN32
  check_path_encoding(path);
  /* Includes paths relative to the current directory on another drive. */
  w->path = _fullpath(NULL, path, 0);
  if (w->path == NULL)
    rws_io_error("rws: cannot open '%s' for writing: %s", path, strerror(errno));
#else
  w->directory = AT_FDCWD;
  w->path = copy_path(path, size);
#endif
}

void rws_writer_open_file(rws_writer* w, const char* path, bool compress)
{
  set_destination(w, path, strlen(path) + 1);
  w->capacity = compress ? RWS_BLOCK_SIZE : RWS_IO_BUFFER_SIZE;
  w->buffer = malloc(w->capacity);
  if (compress)
    w->file_buffer = malloc(RWS_IO_BUFFER_SIZE);
  w->hash = rws_hash_create();
  if (w->buffer == NULL || (compress && w->file_buffer == NULL) || w->hash == NULL)
    rws_no_memory("rws: cannot allocate memory");

  open_temporary_file(w);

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
    setvbuf(w->file, w->file_buffer, _IOFBF, RWS_IO_BUFFER_SIZE);
  else
    setvbuf(w->file, NULL, _IONBF, 0);
}

void rws_writer_restart_file(rws_writer* w)
{
  /* The seek writes what the file still holds, so empty it after that. */
#ifdef _WIN32
  bool emptied = fseek(w->file, 0, SEEK_SET) == 0 && _chsize_s(_fileno(w->file), 0) == 0;
#else
  bool emptied = fseek(w->file, 0, SEEK_SET) == 0 && ftruncate(fileno(w->file), 0) == 0;
#endif
  if (!emptied)
    rws_io_error("rws: cannot write to '%s': %s", w->requested_path, strerror(errno));

  /* without a path, closing leaves the directory open */
  rws_writer file = *w;
  w->file = NULL;
  w->file_buffer = NULL;
  w->requested_path = NULL;
  w->path = NULL;
  w->temp_path = NULL;
  rws_writer_close(w);

  w->file = file.file;
  w->file_buffer = file.file_buffer;
  w->requested_path = file.requested_path;
  w->path = file.path;
  w->temp_path = file.temp_path;
#ifndef _WIN32
  w->directory = file.directory;
#endif

  rws_set_policy(w, RWS_NONE);
  w->capacity = RWS_IO_BUFFER_SIZE;
  w->buffer = malloc(w->capacity);
  w->hash = rws_hash_create();
  if (w->buffer == NULL || w->hash == NULL)
    rws_no_memory("rws: cannot allocate memory");
}

void rws_writer_open_memory(rws_writer* w)
{
  w->capacity = RWS_BLOCK_SIZE;
  w->buffer = malloc(w->capacity);
  if (w->buffer == NULL)
    rws_no_memory("rws: cannot allocate memory");
}

/* Make room for 'n' bytes after the 'size' bytes in use. */
static void grow(uint8_t** buffer, size_t* capacity, size_t size, size_t n)
{
  if (n > SIZE_MAX - size)
    rws_no_memory("rws: the buffer would be too large");

  size_t needed = size + n;
  if (*capacity >= needed)
    return;

  size_t grown = *capacity * 2;
  if (grown < needed)
    grown = needed;

  uint8_t* data = realloc(*buffer, grown);
  if (data == NULL)
    rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) grown);

  *buffer = data;
  *capacity = grown;
}

/* Send bytes to where the output goes: the file, or the blocks kept in memory. */
void rws_writer_write(rws_writer* w, const void* data, size_t n)
{
  if (n == 0)
    return;

  if (w->file == NULL) {
    grow(&w->output, &w->output_capacity, w->output_size, n);
    memcpy(w->output + w->output_size, data, n);
    w->output_size += n;
    return;
  }

  if (fwrite(data, 1, n, w->file) != n)
    rws_io_error("rws: cannot write to '%s': %s", w->requested_path, strerror(errno));

  /* The header is hashed at the end, once its bitmap is final. */
  size_t header = 0;
  if (w->file_size < RWS_HEADER_SIZE)
    header = RWS_HEADER_SIZE - w->file_size < n ? RWS_HEADER_SIZE - w->file_size : n;
  rws_hash_update(w->hash, (const uint8_t*) data + header, n - header);

  /* Keep a lower bound even on hosts where a file can exceed SIZE_MAX. */
  w->file_size = n > SIZE_MAX - w->file_size ? SIZE_MAX : w->file_size + n;
}

/*
 * Stop unless 'n' bytes fit in a raw vector along with what is borrowed.
 * That is not a given, as it is for what a buffer holds: the same data can
 * be borrowed over and over, and is nowhere in memory a second time.
 */
static void check_result_size(const rws_writer* w, uint64_t n)
{
  if (n > (uint64_t) R_XLEN_T_MAX - w->borrowed_size)
    rws_error("rws: the result is too large for a raw vector");
}

void* rws_writer_scratch(rws_writer* w, size_t n)
{
  if (n <= w->scratch_capacity)
    return w->scratch;

  /* nothing in it is wanted, so realloc() would copy it for nothing */
  free(w->scratch);
  w->scratch_capacity = 0;
  w->scratch = NULL;
  void* data = malloc(n);
  if (data == NULL)
    rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) n);

  w->scratch_capacity = n;
  w->scratch = data;
  return data;
}

void rws_writer_swap_scratch(rws_writer* w)
{
  void* scratch = w->scratch;
  size_t capacity = w->scratch_capacity;
  w->scratch_capacity = w->scratch_aside_capacity;
  w->scratch = w->scratch_aside;
  w->scratch_aside_capacity = capacity;
  w->scratch_aside = scratch;
}

static void release_past(void** space, size_t* capacity, size_t* released)
{
  if (*capacity <= RWS_WORK_KEEP)
    return;

  free(*space);
  *space = NULL;
  *released += *capacity;
  *capacity = 0;
}

void rws_writer_release_work(rws_writer* w)
{
  release_past(&w->scratch, &w->scratch_capacity, &w->work_released[0]);
  release_past(&w->scratch_aside, &w->scratch_aside_capacity, &w->work_released[1]);
  release_past(&w->plan, &w->plan_capacity, &w->work_released[2]);
}

void* rws_writer_plan(rws_writer* w, size_t n)
{
  if (n <= w->plan_capacity)
    return w->plan;

  free(w->plan);
  w->plan_capacity = 0;
  w->plan = NULL;
  void* data = malloc(n);
  if (data == NULL)
    rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) n);

  w->plan_capacity = n;
  w->plan = data;
  return data;
}

/* A stable span follows the bytes already buffered or emitted as blocks. */
void rws_writer_borrow(rws_writer* w, const void* data, size_t n)
{
  /* which keeps the size of what is borrowed within that of a raw vector */
  check_result_size(w, n);

  RWS_BOUND(w->n_borrowed <= w->borrowed_capacity);
  if (w->n_borrowed == w->borrowed_capacity) {
    size_t capacity = w->borrowed_capacity == 0 ? 16 : w->borrowed_capacity * 2;
    rws_borrowed* borrowed = realloc(w->borrowed, capacity * sizeof(rws_borrowed));
    if (borrowed == NULL)
      rws_no_memory("rws: cannot allocate memory");

    w->borrowed_capacity = capacity;
    w->borrowed = borrowed;
  }

  size_t offset = w->blocks ? w->output_size : w->size;
  rws_borrowed entry = { offset, data, n };
  w->borrowed[w->n_borrowed++] = entry;
  w->borrowed_size += n;
}

/* The offsets are in order of insertion. Both ways of filling in the
   spans go backwards, taking 'n' out of the bytes still to be placed. */
static void check_span(size_t offset, size_t end, size_t n, size_t left)
{
  if (offset > end || n > left)
    rws_error("rws: internal error: inconsistent borrowed span");
}

static void check_spans_done(size_t left)
{
  if (left != 0)
    rws_error("rws: internal error: inconsistent borrowed size");
}

/* Make room in place, moving only what followed the first span. */
static void finish_borrowed(rws_writer* w)
{
  size_t end = w->blocks ? w->output_size : w->size;
  check_result_size(w, end);
  size_t left = (size_t) w->borrowed_size;
  uint8_t* bytes;
  if (w->blocks) {
    grow(&w->output, &w->output_capacity, end, left);
    w->output_size = end + left;
    bytes = w->output;
  } else {
    grow(&w->buffer, &w->capacity, end, left);
    w->size = end + left;
    bytes = w->buffer;
  }

  /* Each span follows the buffered bytes up to its offset. Moving
     backwards leaves the earlier spans and those bytes to place. */
  RWS_GHOST(size_t total = end + left;)
  RWS_BOUND(total <= RWS_ROOM(bytes));
  while (w->n_borrowed) {
    RWS_BOUND(end <= total && left <= total - end);
    const rws_borrowed* span = &w->borrowed[--w->n_borrowed];
    size_t offset = span->offset;
    size_t n = span->n;
    check_span(offset, end, n, left);
    const void* data = span->data;
    memmove(bytes + offset + left, bytes + offset, end - offset);
    left -= n;
    memcpy(bytes + offset + left, data, n);
    end = offset;
  }
  check_spans_done(left);
  w->borrowed_size = 0;
}

void rws_pins_grow(rws_pins* pins)
{
  RWS_BOUND(pins->n_added <= pins->capacity);
  size_t capacity = pins->capacity == 0 ? 1024 : 2 * pins->capacity;
  SEXP* added = realloc(pins->added, capacity * sizeof(SEXP));
  if (added == NULL)
    rws_no_memory("rws: cannot allocate memory");

  pins->capacity = capacity;
  pins->added = added;
}

/* The list may take up to 4,096 entries, or a sixteenth of the table's slots
   if that is more, so finding strings in the table instead costs a few slots
   for each one added. */
void rws_string_pins_grow(rws_writer* w)
{
  rws_string_pins* strings = &w->pinned_strings;
  rws_pins* pins = &strings->pins;
  if (!strings->overflowed && (pins->capacity < 4096 || 2 * pins->capacity <= w->table.capacity / 16)) {
    rws_pins_grow(pins);
    return;
  }

  strings->overflowed = true;
  pins->n_added = 0;
}

/* Hold 'key' until the writer closes. R counts the vectors that hold keys
   towards its next collection, so each is only as large as 'left', the
   number of keys still to hold, with a minimum for callbacks that each
   follow only a few keys. */
static void pin_key(rws_pins* pins, SEXP key, size_t left)
{
  if (pins->held == NULL) {
    SEXP held = PROTECT(Rf_cons(R_NilValue, R_NilValue));
    R_PreserveObject(held);
    UNPROTECT(1);

    pins->held = held;
  }

  SEXP vector = CDR(pins->held) == R_NilValue ? NULL : CAR(CDR(pins->held));
  if (vector == NULL || pins->used == (size_t) XLENGTH(vector)) {
    size_t size = left < 1024 ? 1024 : left;
    vector = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) size));
    SETCDR(pins->held, Rf_cons(vector, CDR(pins->held)));
    UNPROTECT(1);
    pins->used = 0;
  }

  SET_VECTOR_ELT(vector, (R_xlen_t) pins->used++, key);
}

/* Hold the keys added since the last callback. */
static void pin(rws_pins* pins)
{
  for (size_t i = 0; i < pins->n_added; i++)
    pin_key(pins, pins->added[i], pins->n_added - i);

  pins->n_added = 0;
}

/* As pin(). The table has objects too, numbered on their own, and all it
   has can still be looked at: what was added before the last callback is
   held, and nothing has run since that could drop the rest. */
static void pin_strings(rws_writer* w)
{
  rws_string_pins* strings = &w->pinned_strings;
  rws_pins* pins = &strings->pins;
  if (!strings->overflowed) {
    pin(pins);
    strings->first = w->n_strings;
    return;
  }

  /* An upper bound, as write_timestamps() and write_dates() skip ids.
     Hold them in pieces, so that one vector need not be as large as the
     bound. */
  size_t left = w->n_strings - strings->first;
  const rws_table* table = &w->table;
  for (size_t i = 0; i < table->capacity; i++) {
    /* the table's order is not that of the strings in memory */
    if (i + 16 < table->capacity && table->keys[i + 16] != NULL)
      RWS_PREFETCH(table->keys[i + 16]);

    SEXP key = table->keys[i];
    if (key == NULL || table->ids[i] < strings->first || TYPEOF(key) != CHARSXP)
      continue;

    pin_key(pins, key, left < 65536 ? left : 65536);
    left--;
  }

  strings->first = w->n_strings;
  strings->overflowed = false;
  pins->n_added = 0;
}

/* Holding an object raised its reference count. A later write would take
   an object with one owner for a shared one, and give it an id. */
static void unpin(rws_pins* pins)
{
  /* pin() starts a vector only when the newest is full */
  size_t used = pins->used;
  for (SEXP list = CDR(pins->held); list != R_NilValue; list = CDR(list)) {
    SEXP vector = CAR(list);
    for (size_t i = 0; i < used; i++)
      SET_VECTOR_ELT(vector, (R_xlen_t) i, R_NilValue);
    if (CDR(list) != R_NilValue)
      used = (size_t) XLENGTH(CAR(CDR(list)));
  }
}

static void release_pins(rws_pins* pins, bool lower_counts)
{
  if (pins->held != NULL) {
    if (lower_counts)
      unpin(pins);
    R_ReleaseObject(pins->held);
  }
  free(pins->added);
}

/* R code can drop the last reference to an object that the writer is in
   the middle of, or is about to write, and nothing else holds one that is
   written inline. Hold those entered since the last callback until the
   writer closes; any outer to one held already were held along with it or
   before it. From R 4.0 on that also raises their reference counts, so R
   code copies them rather than take a pairlist cell or an attribute out
   from under the writer. */
static void hold_in_progress(rws_writer* w)
{
  for (rws_in_progress* p = w->in_progress; p != NULL && !p->held; p = p->outer) {
    /* What has an id is held already, or is about to be: see
       rws_writer_track(). Each reference to it enters it again, and can
       make a callback before it is found to be one. */
    uint32_t id;
    if (!rws_table_get(&w->table, p->object, &id))
      rws_pins_add(&w->pinned_objects, p->object);
    p->held = true;
  }
}

uint64_t rws_fit_hash(SEXP x)
{
  size_t width = TYPEOF(x) == REALSXP ? sizeof(double) : TYPEOF(x) == STRSXP ? sizeof(SEXP) : sizeof(int);
  return rws_hash_bytes(DATAPTR_RO(x), (size_t) XLENGTH(x) * width);
}

/* The vectors that went out since the last callback still have what they
   went out with: see note_fit_source() in rws-write.c. Each has an id, so
   the writer holds it. */
static void hash_fit_sources(rws_writer* w)
{
  size_t count = w->fit_sources.count;
  if (count > w->fit_kept_capacity)
    rws_error("rws: internal error: inconsistent fit source count");
  for (; w->fit_hashed < count; w->fit_hashed++) {
    rws_fit_source* source = &w->fit_kept[w->fit_hashed];
    source->hash = rws_fit_hash(source->vector);
  }
}

/* A callback can change an earlier vector by reference or drop the
   last binding that keeps it alive. Compressed modes can keep histories
   for later comparisons, and every mode can borrow bytes. */
void rws_writer_before_callback(rws_writer* w)
{
  /* or R would take the interrupt in the callback, and could resume */
  rws_writer_poll(w);

  /* a fit's replays were compared with vectors as they were until now */
  w->callbacks++;
  w->leaves_closures = false;
  hash_fit_sources(w);

  hold_in_progress(w);
  pin(&w->pinned_objects);
  pin_strings(w);

  if (w->histories.borrow) {
    rws_share_copies(&w->histories);
    rws_snapshot_payloads(&w->histories);
    rws_snapshot_keys(&w->histories);
    rws_snapshot_columns(&w->histories);
    /* all of a vector before the keys that may keep only a prefix of it */
    rws_snapshot_contexts(&w->histories);
    rws_snapshot_derived(&w->histories);
    rws_copies_made(&w->histories);
  }
  rws_snapshot_repeats(w);

  if (w->n_borrowed != 0)
    finish_borrowed(w);
}

void rws_writer_poll(rws_writer* w)
{
  if (w->poll != NULL)
    w->poll->count(w->poll);
  if (!rws_interrupt_held(&w->hold))
    return;

  rws_writer_close(w);
  rws_take_interrupt();
  rws_error("rws: the write was interrupted, and cannot be resumed");
}

/* R_CheckUserInterrupt() is then the only way to learn of an interrupt. It
   runs event handlers as well, and returns from a handler that resumes, so
   it is a callback like any other. */
void rws_writer_look(rws_writer* w)
{
  if (w->hold.active || w->unpolled < RWS_INTERRUPT_BYTES)
    return;

  w->unpolled = 0;
  rws_writer_before_callback(w);
  R_CheckUserInterrupt();
}

/* Whether a full buffer is sent on its way, rather than grown. */
static bool writer_streams(const rws_writer* w)
{
  return w->file != NULL || w->blocks;
}

static void flush_buffer(rws_writer* w, unsigned width)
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

void rws_writer_flush(rws_writer* w, unsigned width)
{
  if (w->size != 0)
    w->cuts++;
  flush_buffer(w, width);
}

/* Allocate directly into the writer so unwind cleanup owns even a
   partially constructed workspace. Subdivision allocates split lazily. */
static void init_workspace(rws_block_workspace* space)
{
  size_t bound = rws_zstd_bound(RWS_BLOCK_SIZE);
  size_t fixed = RWS_BLOCK_SIZE + 3 * RWS_BLOCK_HEADER_MAX;
  if (bound < RWS_BLOCK_SIZE || bound > (SIZE_MAX - fixed) / 2)
    rws_error("rws: invalid compression bound");

  uint8_t* work = malloc(fixed + 2 * bound);
  if (work == NULL)
    rws_no_memory("rws: cannot allocate memory");

  space->frame_extra = bound - RWS_BLOCK_SIZE;
  space->work = work;
  space->first = work + RWS_BLOCK_HEADER_MAX;
  space->second = work + RWS_BLOCK_SIZE + 2 * RWS_BLOCK_HEADER_MAX;
  space->third = work + fixed + bound;

  space->codes = malloc(RWS_BLOCK_SIZE);
  space->wholes = malloc(RWS_BLOCK_SIZE);
  space->encoder = rws_zstd_encoder_create();
  if (space->codes == NULL || space->wholes == NULL || space->encoder == NULL)
    rws_no_memory("rws: cannot allocate memory");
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
  w->histories.predict = w->policy.try_predict != RWS_SKIP;
  w->histories.stats = w->stats;
  w->histories.lookup.sampled = w->policy.try_predict == RWS_SAMPLE;
  w->histories.transform = w->policy.try_linear || w->policy.try_radix;
  w->histories.derive = w->policy.try_derived;
  w->histories.context_keys = w->policy.try_contexts;
  w->histories.payloads.enabled = w->policy.try_payloads != RWS_SKIP;
  w->histories.payloads.sampled = w->policy.try_payloads == RWS_SAMPLE;

  /* fast mode keeps vectors only for a matrix to be a selection of one */
  bool keys = rws_writer_guards_columns(w) || w->policy.try_selections;
  w->histories.borrow = w->histories.payloads.enabled || keys;
  w->histories.long_keys = keys;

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

  if (writer_streams(w)) {
    if (RWS_UNLIKELY(n > w->capacity))
      rws_error("rws: internal error: write exceeds stream buffer size");
    flush_buffer(w, 1);
  } else {
    grow(&w->buffer, &w->capacity, w->size, n);
  }
}

/* Stable payloads may be borrowed until commit. */
RWS_TAKES(data, n)
static void put(rws_writer* w, const void* data, size_t n, unsigned width, bool stable)
{
  if (n == 0)
    return;

  /* Data that would fill the buffer bypasses it. So do elements that are
     worth filtering, since a block is filtered as a whole. */
  bool blocks = w->blocks;
  bool streams = writer_streams(w);
  bool direct = n >= w->capacity || (blocks && rws_is_element_width(width) && n >= RWS_FILTER_MIN_SIZE);
  if (streams && direct) {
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
  uint8_t* dest = w->buffer + w->size;
  w->size += n;
  memcpy(dest, data, n);
  if (stable)
    w->payload_bytes += n;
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

void rws_writer_commit_file(rws_writer* w, int* committed)
{
  rws_writer_flush(w, 1);
  rws_release_interrupts(&w->hold);

  /* The last flush can select another block method. */
  uint8_t bytes[RWS_HEADER_SIZE];
  rws_encode_header(bytes, w);
  rws_hash_update(w->hash, bytes, sizeof(bytes));
  uint64_t digest = rws_hash_digest(w->hash);
  if (fwrite(&digest, 1, sizeof(digest), w->file) != sizeof(digest))
    rws_io_error("rws: cannot write to '%s': %s", w->requested_path, strerror(errno));

  /* Rewrite just the reserved header if anything was added since
     rws_write_header(). */
  if (rws_any_features(w->versions) || w->flags) {
    if (fseek(w->file, 0, SEEK_SET) != 0 ||
        fwrite(bytes, 1, sizeof(bytes), w->file) != sizeof(bytes))
      rws_io_error("rws: cannot write to '%s': %s", w->requested_path, strerror(errno));
  }

#ifndef _WIN32
  /* Replacements start private. Apply the current permissions of the
     destination, including bits that the umask would have removed. */
  int mode = destination_mode(w, false);
  if (mode >= 0 && fchmod(fileno(w->file), (mode_t) mode) != 0)
    rws_io_error("rws: cannot set permissions on '%s': %s", w->requested_path, strerror(errno));
#endif

  /* Closing the file writes what it still holds, and is where an error in
     writing that shows. Nothing is moved to 'path' unless it worked. */
  FILE* file = w->file;
  if (fflush(file) != 0)
    rws_io_error("rws: cannot write to '%s': %s", w->requested_path, strerror(errno));
#ifdef _WIN32
  if (_commit(_fileno(file)) != 0)
#else
  if (fsync(fileno(file)) != 0)
#endif
    rws_io_error("rws: cannot sync '%s': %s", w->requested_path, strerror(errno));
  int closed = fclose(file);
  w->file = NULL;
  if (closed != 0)
    rws_io_error("rws: cannot write to '%s': %s", w->requested_path, strerror(errno));

#ifndef _WIN32
  /* Open before replacement, while an error can still leave the old file
     untouched. A later sync failure means the new file is already in place. */
  int directory = open_destination_directory(w);
  if (directory < 0)
    rws_io_error("rws: cannot sync directory of '%s': %s", w->requested_path, strerror(errno));
#endif

  char text[256];
  const char* failure = replace_file(w, text, sizeof(text));
  if (failure != NULL) {
#ifndef _WIN32
    close(directory);
#endif
    rws_io_error("rws: cannot move '%s' to '%s': %s", w->temp_path, w->requested_path, failure);
  }

  /* A directory sync warning can become an error after replacement. */
  if (committed != NULL)
    *committed = 1;

  /* the temporary file is gone, so rws_writer_close() must not remove it */
  free(w->temp_path);
  w->temp_path = NULL;

#ifndef _WIN32
  int error = fsync(directory) == 0 ? 0 : errno;
  if (close(directory) != 0 && error == 0)
    error = errno;
  if (error != 0) {
    RWS_TRUSTED("the file is written, and nothing looks at what was lent after this");
    Rf_warning("rws: saved '%s', but cannot sync its directory: %s", w->requested_path, strerror(error));
  }
#endif
}

/* How much of the output is copied into the raw result before it lets go of
   that much. macOS takes back at once what realloc() cuts off a large
   block, if that is no more than 2 MiB. It keeps larger pieces for a while,
   and all that free() is given, so chunks would save nothing there. */
#define RWS_RELEASE_SIZE ((size_t) 1 << 20)

/* Cut off what a buffer holds past the 'size' bytes in use, if that is
   enough for the system to get it back. */
RWS_TAKES(buffer, size) RWS_RETURNS(size)
static uint8_t* release_tail(uint8_t* buffer, size_t* capacity, size_t size)
{
  if (size == 0 || *capacity - size < RWS_RELEASE_SIZE)
    return buffer;

  /* it is still there, and as large, if this fails */
  uint8_t* data = realloc(buffer, size);
  if (data == NULL) {
    RWS_TRUSTED("realloc() freed nothing if it returned NULL");
    return buffer;
  }

  *capacity = size;
  return data;
}

/* Copy the buffered bytes between consecutive spans. As each chunk is
   copied, the writer can release that part of the source. */
RWS_TAKES(out, end) RWS_TAKES(source, end) RWS_REQUIRES(start <= end) RWS_RETURNS(start)
static uint8_t* copy_buffered(rws_writer* w, uint8_t* out, uint8_t* source, size_t start, size_t end)
{
  bool blocks = w->blocks;
  uint8_t** buffer = blocks ? &w->output : &w->buffer;
  size_t* capacity = blocks ? &w->output_capacity : &w->capacity;
  size_t* size = blocks ? &w->output_size : &w->size;
  while (end > start) {
    size_t n = end - start < RWS_RELEASE_SIZE ? end - start : RWS_RELEASE_SIZE;
    RWS_BOUND(end <= RWS_ROOM(source));
    end -= n;
    *size = end;
    memcpy(out + end, source + end, n);
    if (*capacity - end > w->kept_at_result)
      w->kept_at_result = *capacity - end;
    source = release_tail(source, capacity, end);
    *buffer = source;
  }
  return source;
}

SEXP rws_writer_commit_memory(rws_writer* w)
{
  bool blocks = w->blocks;
  if (blocks)
    rws_writer_flush(w, 1);

  uint8_t** buffer = blocks ? &w->output : &w->buffer;
  size_t* capacity = blocks ? &w->output_capacity : &w->capacity;
  size_t buffered = blocks ? w->output_size : w->size;
  uint8_t* data = blocks ? w->output : w->buffer;
  RWS_BOUND(buffered <= RWS_ROOM(data));
  if (buffered < RWS_HEADER_SIZE)
    rws_error("rws: internal error: missing stream header");
  rws_encode_header(data, w);
  check_result_size(w, (uint64_t) buffered + RWS_DIGEST_SIZE);

  /* All object and string references have been written. Give back their
     table before allocating the result. The pins and the vectors that
     supply borrowed spans stay alive until rws_writer_close(). */
  rws_table_free(&w->table);
  data = release_tail(data, capacity, buffered);
  *buffer = data;
  size_t stream_size = buffered + (size_t) w->borrowed_size;
  RWS_BOUND(stream_size <= R_XLEN_T_MAX - RWS_DIGEST_SIZE);
  w->table_at_result = w->table.capacity;
  SEXP bytes = Rf_allocVector(RAWSXP, (R_xlen_t) (stream_size + RWS_DIGEST_SIZE));

  /* What the writer holds, with all that it borrowed where it belongs. The
     buffer can be as large as the result, whose memory is only taken as it
     is written to. Copy from the end, where the buffer can let go of what
     has been copied, so that the two never take much more than one. */
  uint8_t* raw = RAW(bytes);
  size_t left = (size_t) w->borrowed_size;
  const rws_borrowed* borrowed = w->borrowed;
  for (size_t i = w->n_borrowed; i > 0; i--) {
    RWS_BOUND(buffered <= stream_size && left <= stream_size - buffered);
    const rws_borrowed* span = &borrowed[i - 1];
    size_t offset = span->offset;
    size_t n = span->n;
    const void* from = span->data;
    check_span(offset, buffered, n, left);
    data = copy_buffered(w, raw + left, data, offset, buffered);
    left -= n;
    memcpy(raw + offset + left, from, n);
    buffered = offset;
  }
  check_spans_done(left);
  copy_buffered(w, raw, data, 0, buffered);

  uint64_t digest = rws_hash_stream(raw, stream_size, RWS_HEADER_SIZE);
  memcpy(RAW(bytes) + stream_size, &digest, sizeof(digest));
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

/* As with unpin(): R does not lower the counts of what a collected cell
   held, and a later write would take a kept object for a shared one. */
static void release_kept(SEXP kept)
{
  for (SEXP cell = CDR(kept); cell != R_NilValue; cell = CDR(cell))
    SETCAR(cell, R_NilValue);

  R_ReleaseObject(kept);
}

void rws_writer_close(rws_writer* w)
{
  rws_release_interrupts(&w->hold);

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
  rws_hash_free(w->hash);

  free(w->buffer);
  free(w->requested_path);
  free(w->path);
  free(w->temp_path);
  rws_free_histories(&w->histories);
  rws_free_histories(&w->aside);
  free_workspace(&w->workspace);
  free(w->measured.bytes);
  free(w->measured.spans);
  for (int i = 0; i < 2; i++) {
    free(w->coded_values[i].bytes);
    free(w->coded_values[i].spans);
  }
  free(w->parts.bytes);
  free(w->parts.part.bytes);
  free(w->parts.part.spans);
  free(w->records);
  free(w->repeats);
  free(w->scratch);
  free(w->scratch_aside);
  free(w->plan);
  free(w->fit_scalars);
  free(w->model_codes);
  free(w->fit_kept);
  rws_table_free(&w->fit_sources);
  rws_free_kept_qr(&w->kept_qr);
  rws_free_kept_qr(&w->kept_aside);
  rws_free_text(&w->text);
  free(w->output);
  free(w->borrowed);

  if (w->kept != NULL)
    release_kept(w->kept);
  release_pins(&w->pinned_objects, true);
  release_pins(&w->pinned_strings.pins, false);

  rws_table_free(&w->custom);
  rws_table_free(&w->table);
  rws_table_free(&w->data_written);
  rws_table_free(&w->searched);
  rws_table_free(&w->dictionary);
  rws_table_free(&w->regions);
  memset(w, 0, sizeof(*w));
}

/* ---- reader ---- */

/* For a read that failed, and not one that found the end of the file. */
static RWS_NORETURN void read_failed(void)
{
  rws_io_error("rws: cannot read the input: %s", strerror(errno));
}

/* Read what there is of the file before 'limit', up to 'n' bytes. A read
   that fails is an error here, where every byte of a file comes in, so
   that nothing is made of the bytes it did read. */
static size_t read_before(rws_reader* r, void* data, size_t n, uint64_t limit)
{
  uint64_t left = limit > r->offset ? limit - r->offset : 0;
  if (n > left)
    n = (size_t) left;

  size_t count = fread(data, 1, n, r->file);
  if (count < n && ferror(r->file))
    read_failed();

  r->offset += count;
  return count;
}

/* The only way bytes after the header come in from a file: what there is
   of the stream, without its digest. */
static size_t read_hashed(rws_reader* r, uint8_t* data, size_t n)
{
  size_t count = read_before(r, data, n, r->stream_size);
  rws_hash_update(r->hash, data, count);
  return count;
}

void rws_reader_open_file(rws_reader* r, const char* path)
{
  /* not fopen(), which C libraries differ on how to ask this of */
#ifdef _WIN32
  check_path_encoding(path);
  int fd = _open(path, _O_RDONLY | _O_BINARY | NOT_INHERITED);
#else
  int fd = open(path, O_RDONLY | NOT_INHERITED);
#endif
  r->file = fd < 0 ? NULL : open_stream(fd, "rb");
  if (r->file == NULL)
    rws_io_error("rws: cannot open '%s' for reading: %s", path, strerror(errno));

#ifndef _WIN32
  /* A directory opens, and what a read of it does is up to the file
     system: an empty one can look like an empty file. */
  struct stat st;
  if (fstat(fileno(r->file), &st) == 0 && S_ISDIR(st.st_mode))
    rws_io_error("rws: cannot open '%s' for reading: %s", path, strerror(EISDIR));
#endif

  setvbuf(r->file, NULL, _IONBF, 0);
  if (!file_size(r->file, &r->raw_size))
    rws_io_error("rws: cannot determine the size of '%s'", path);

  r->input_size = r->raw_size;

  r->buffer = malloc(RWS_INPUT_BUFFER_SIZE);
  r->hash = rws_hash_create();
  if (r->buffer == NULL || r->hash == NULL)
    rws_no_memory("rws: cannot allocate memory");

  /* A file too short for a digest is read as one that ends early. */
  r->stream_size = r->raw_size > RWS_DIGEST_SIZE ? r->raw_size - RWS_DIGEST_SIZE : 0;

  /* Read up to the end of the bitmap on its own, so that the rest is hashed
     as it is read. What is wrong with the header is for rws_decode_header()
     to find, even in a file too short to have a digest after it: such a
     file is reported as not being rws's, if it is not and has the bytes
     that rws_scan_header() reads before it looks. */
  size_t n = read_before(r, r->buffer, RWS_BITMAP_OFFSET, r->raw_size);
  if (n == RWS_BITMAP_OFFSET)
    n += read_before(r, r->buffer + n, r->buffer[RWS_LENGTH_OFFSET], r->raw_size);

  memcpy(r->header, r->buffer, n);
  r->header_size = n;
  r->cur = r->buffer;
  r->end = r->buffer + n;
}

void rws_reader_open_memory(rws_reader* r, const void* data, size_t size)
{
  r->data = data;
  r->cur = data;
  r->end = r->cur + size;
  r->raw_size = size;
  r->input_size = size;
}

/* Memory is all there at once: check it before decoding what follows the
   bitmap, which 'cur' is at, and leave the digest out of what is read. */
void rws_reader_check_memory(rws_reader* r)
{
  size_t header_size = (size_t) (r->cur - r->data);
  size_t available = (size_t) (r->end - r->cur);
  if (available < RWS_DIGEST_SIZE)
    rws_corrupt("unexpected end of input");

  const uint8_t* end = r->cur + (available - RWS_DIGEST_SIZE);
  uint64_t digest;
  memcpy(&digest, end, sizeof(digest));
  r->end = end;
  if (rws_hash_stream(r->data, (size_t) (r->end - r->data), header_size) != digest)
    rws_corrupt("checksum mismatch");
}

/*
 * Compare a file with its digest before the reader has read all of it:
 * before code outside of rws runs because of what the file holds, whether
 * that is R's own unserialization, which can crash on damaged input, the
 * loading of a package or an unwrap method, and before an error that
 * damage is the likelier cause of. The rest of the file goes into a hash
 * that starts as that of what has been read, and the file is put back
 * where the reader left it. Memory was checked before anything in it was
 * decoded.
 */
void rws_reader_check_ahead(rws_reader* r)
{
  if (r->file == NULL || r->checked_ahead)
    return;

  if (r->rest_hash == NULL)
    r->rest_hash = rws_hash_create();
  if (r->rest == NULL)
    r->rest = malloc(RWS_INPUT_BUFFER_SIZE);
  if (r->rest_hash == NULL || r->rest == NULL)
    rws_no_memory("rws: cannot allocate memory");

  rws_hash_copy(r->rest_hash, r->hash);
  uint64_t start = r->offset;
  while (r->offset < r->stream_size) {
    size_t count = read_before(r, r->rest, RWS_INPUT_BUFFER_SIZE, r->stream_size);
    if (count == 0)
      rws_corrupt("unexpected end of input");
    rws_hash_update(r->rest_hash, r->rest, count);

    /* every caller has what it holds protected */
    r->unpolled += count;
    rws_reader_poll(r);
  }

  uint64_t digest;
  if (read_before(r, &digest, sizeof(digest), r->raw_size) != sizeof(digest))
    rws_corrupt("unexpected end of input");

  rws_hash_update(r->rest_hash, r->header, r->header_size);
  if (rws_hash_digest(r->rest_hash) != digest)
    rws_corrupt("checksum mismatch");

  if (!seek_to(r->file, start))
    read_failed();
  r->offset = start;
  r->checked_ahead = true;
}

#ifdef RWS_MXCSR
/* the rounding mode, flush to zero, and denormals are zero */
# define ARITHMETIC_BITS 0xe040u

/* fesetround() sets the bits that round in MXCSR too, so it goes first. */
static void set_arithmetic(int rounding, unsigned int bits)
{
  fesetround(rounding);
  _mm_setcsr((_mm_getcsr() & ~ARITHMETIC_BITS) | bits);
}
#endif

/* A second call finds this function's own mode, unless other code has
   changed it since. Keep the one from before the first, and in the reader
   that rws_reader_close() is called for. */
bool rws_default_arithmetic(rws_reader* r)
{
  if (r->outer != NULL)
    return rws_default_arithmetic(r->outer);

#ifdef RWS_MXCSR
  if (!r->changed_arithmetic) {
    r->arithmetic.rounding = fegetround();
    r->arithmetic.mxcsr = _mm_getcsr() & ARITHMETIC_BITS;
  }
  set_arithmetic(FE_TONEAREST, 0);
#else
  if ((!r->changed_arithmetic && fegetenv(&r->arithmetic)) || fesetenv(FE_DFL_ENV))
    return false;
#endif
  r->changed_arithmetic = true;
  return true;
}

static void restore_arithmetic(const rws_reader* r)
{
#ifdef RWS_MXCSR
  set_arithmetic(r->arithmetic.rounding, r->arithmetic.mxcsr);
#else
  fesetenv(&r->arithmetic);
#endif
}

/* The reader of a block inside a block has no variable to name: the outer
   one's can be another, as records gather the numbers of several. */
void rws_inexact(const rws_reader* r)
{
  if (r->variable != NULL)
    rws_unsupported(
      "rws: cannot load '%s', which holds numbers in a form that cannot be read exactly on this platform",
      r->variable
    );
  rws_unsupported("rws: input holds numbers in a form that cannot be read exactly on this platform");
}

void rws_not_restored(rws_reader* r, const char* what)
{
  /* damage is the likelier cause, and the digest of a file tells it from
     the other one */
  rws_reader_check_ahead(r);

  if (r->variable != NULL)
    rws_error(
      "rws: cannot load '%s': %s was not restored as it was saved: "
      "the input is corrupt or cannot be read exactly on this platform",
      r->variable, what
    );
  rws_error(
    "rws: %s was not restored as it was saved: "
    "the input is corrupt or cannot be read exactly on this platform",
    what
  );
}

void rws_reader_close(rws_reader* r)
{
  if (r->changed_arithmetic)
    restore_arithmetic(r);

  if (r->file != NULL)
    fclose(r->file);

  free(r->buffer);
  rws_hash_free(r->hash);
  free(r->rest);
  rws_hash_free(r->rest_hash);
  free(r->scratch);
  rws_free_kept_qr(&r->kept_qr);
  free(r->decoded);
  free(r->records);
  free(r->prefix.bytes);
  rws_free_histories(&r->histories);
  free(r->work);
  free(r->codes);
  free(r->translated);
  free(r->strings.directory);
  free(r->object_bits);
  free(r->unrestored);
  free(r->open_ids);
  free(r->open_reach);
  free(r->reach.pending);
  free(r->reach.entries);
  free(r->reach.nodes);
  free(r->reach.places);
  free(r->reach.stack);
  rws_zstd_decoder_free(r->decoder);

  if (r->to_native != NULL && r->to_native != (void*) -1)
    Riconv_close(r->to_native);
  if (r->to_utf8 != NULL && r->to_utf8 != (void*) -1)
    Riconv_close(r->to_utf8);

  memset(r, 0, sizeof(*r));
}

static void reader_read(rws_reader* r, void* data, size_t n)
{
  if (read_hashed(r, data, n) != n)
    rws_corrupt("unexpected end of input");
}

/* ---- reader: blocks ---- */

void rws_reader_start_blocks(rws_reader* r)
{
  /* rws_reader_fill() decodes whole blocks behind what is left of the last one */
  RWS_BOUND(!r->blocks);
  r->decoded = malloc(RWS_INPUT_BUFFER_SIZE + RWS_BLOCK_SIZE);
  RWS_GHOST(r->work_room = RWS_BLOCK_SIZE + RWS_PACK_SLACK;)
  r->work = malloc(RWS_BLOCK_SIZE + RWS_PACK_SLACK);
  r->codes = malloc(RWS_BLOCK_SIZE);
  r->decoder = rws_zstd_decoder_create();
  if (r->decoded == NULL || r->work == NULL || r->codes == NULL || r->decoder == NULL)
    rws_no_memory("rws: cannot allocate memory");

  /* what was read ahead while reading the header is the start of the first block */
  RWS_TRUSTED("nothing is decoded yet, so 'cur' is in the input");
  r->raw_cur = r->cur;
  RWS_TRUSTED("and so is 'end'");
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
 * Make 'n' bytes of undecoded input, at most RWS_INPUT_BUFFER_SIZE, available at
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
    size_t count = read_hashed(r, r->buffer + available, RWS_INPUT_BUFFER_SIZE - available);
    if (count == 0)
      break;

    available += count;
    RWS_BOUND(available <= RWS_INPUT_BUFFER_SIZE);
  }
  r->raw_end = r->buffer + available;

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

RWS_MOVES(r->decoded) static void fill_from_blocks(rws_reader* r, size_t n)
{
  size_t available = (size_t) (r->end - r->cur);
  uint8_t* decoded = r->decoded;
  memmove(decoded, r->cur, available);
  r->cur = decoded;
  r->end = decoded + available;

  while (available < n) {
    rws_block b;
    rws_read_block_header(r, &b);
    RWS_BOUND(b.filtered_size <= RWS_BLOCK_SIZE);
    RWS_BOUND(b.size <= RWS_BLOCK_SIZE);
    rws_read_block_data(r, &b, decoded + available);

    available += b.size;
    RWS_TRUSTED_BOUND(r->cur == decoded, "reading a block leaves 'cur' as it is");
    r->end = decoded + available;
  }
}

/* Read 'n' bytes into 'data', given that nothing decoded is left to take them from. */
RWS_TAKES(data, n) RWS_REQUIRES(r->work_room >= RWS_BLOCK_SIZE + RWS_PACK_SLACK)
RWS_MOVES(r->decoded) static void read_from_blocks(rws_reader* r, uint8_t* data, size_t n)
{
  while (n > 0) {
    RWS_BOUND(RWS_ROOM(data) >= n);
    RWS_BOUND(r->work_room >= RWS_BLOCK_SIZE + RWS_PACK_SLACK);
    rws_block b;
    rws_read_block_header(r, &b);
    RWS_BOUND(b.filtered_size <= RWS_BLOCK_SIZE);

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

/* After the end marker: nothing may be left of the decoded block or of
   the stream, and a file's digest has to match what was read of it.
   A digest in memory was checked before anything was decoded. */
void rws_reader_check_end(rws_reader* r)
{
  if (r->cur != r->end || (r->blocks && r->raw_cur != r->raw_end))
    rws_corrupt("trailing data after end marker");
  if (r->file == NULL)
    return;

  if (r->offset != r->stream_size)
    rws_corrupt("trailing data after end marker");

  /* The size of the file was taken when it was opened. */
  uint64_t digest;
  if (read_before(r, &digest, sizeof(digest), r->raw_size) != sizeof(digest))
    rws_corrupt("unexpected end of input");

  int byte = fgetc(r->file);
  if (byte == EOF && ferror(r->file))
    read_failed();
  if (byte != EOF)
    rws_corrupt("trailing data after end marker");

  rws_hash_update(r->hash, r->header, r->header_size);
  if (rws_hash_digest(r->hash) != digest)
    rws_corrupt("checksum mismatch");
}

void rws_reader_fill(rws_reader* r, size_t n)
{
  if (r->blocks) {
    RWS_BOUND(r->work_room >= RWS_BLOCK_SIZE + RWS_PACK_SLACK);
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
    size_t count = read_hashed(r, r->buffer + available, RWS_INPUT_BUFFER_SIZE - available);
    if (count == 0)
      rws_corrupt("unexpected end of input");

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

  bool blocks = r->blocks;
  if (r->file == NULL && !blocks)
    rws_corrupt("unexpected end of input");

  memcpy(data, r->cur, available);
  r->cur = r->end;
  data = (uint8_t*) data + available;
  n -= available;

  if (blocks) {
    RWS_BOUND(r->work_room >= RWS_BLOCK_SIZE + RWS_PACK_SLACK);
    read_from_blocks(r, data, n);
    return;
  }

  if (n >= RWS_INPUT_BUFFER_SIZE) {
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
    if (n > RWS_INPUT_BUFFER_SIZE) {
      if (n > r->scratch_capacity) {
        uint8_t* scratch = realloc(r->scratch, n);
        if (scratch == NULL)
          rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) n);

        r->scratch_capacity = n;
        r->scratch = scratch;
      }

      uint8_t* span = r->scratch;
      rws_get_bytes(r, span, n);
      return span;
    }

    rws_reader_fill(r, n);
  }

  const void* span = r->cur;
  r->cur += n;
  return span;
}
