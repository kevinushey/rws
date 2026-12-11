#ifndef RWS_INTERNAL_H
#define RWS_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <Rconfig.h>

#include "rws.h"
#include "rws-compat.h"

/* Vector payloads are written as they sit in memory, and read back the same way. */
#ifdef WORDS_BIGENDIAN
# error "rws does not support big-endian platforms"
#endif

/*
 * File layout
 * -----------
 *
 *   header   8 magic bytes, 1 content byte, format version (u32)
 *   content  a binding block (workspace) or one item (object)
 *   RWS_END
 *
 * Integers other than the format version are LEB128 varints.
 *
 * An item starts with a tag byte: an item kind in the low five bits and
 * RWS_FLAG_* in the rest. An item with RWS_FLAG_SHARED is given the next
 * object id, and later occurrences of the same object are written as
 * RWS_REF to that id. Most kinds take their id as soon as the tag is read;
 * RWS_CLOSURE, RWS_ENV, RWS_WRAP and RWS_NATIVE can only be created once their
 * children are known, so they take it after those children, and write a
 * byte there saying whether a child already defined the object (see
 * write_postorder_marker()).
 *
 * Strings have their own id space; see write_string().
 */

#define RWS_MAGIC "\x89RWS\r\n\x1a\n"
#define RWS_MAGIC_SIZE 8

#define RWS_CONTENT_WORKSPACE 'W'
#define RWS_CONTENT_OBJECT 'O'

enum {
  RWS_NULL = 0,
  RWS_REF = 1,         /* id */
  RWS_MISSING_ARG = 2,
  RWS_GLOBAL_ENV = 3,
  RWS_BASE_ENV = 4,
  RWS_EMPTY_ENV = 5,
  RWS_ROOT_ENV = 6,    /* the environment being saved, or loaded into */
  RWS_NAMESPACE = 7,   /* n, n strings: the namespace spec */
  RWS_PACKAGE_ENV = 8, /* string: the environment's name */
  RWS_SYMBOL = 9,      /* string */
  RWS_CHAR = 10,       /* string */
  RWS_LGL = 11,        /* n, payload */
  RWS_INT = 12,
  RWS_REAL = 13,
  RWS_CPLX = 14,
  RWS_RAW = 15,
  RWS_STR = 16,        /* n, n strings */
  RWS_LIST = 17,       /* n, n items */
  RWS_EXPR = 18,
  RWS_PAIRLIST = 19,   /* n, shape, [n cell types], n cells, tail item */
  RWS_CLOSURE = 20,    /* formals, body, env, [marker] */
  RWS_ENV = 21,        /* parent, marker, locked, binding block */
  RWS_EXTPTR = 22,     /* tag, protected */
  RWS_WEAKREF = 23,
  RWS_OBJECT = 24,
  RWS_WRAP = 25,       /* wrapped vector, [marker] */
  RWS_NATIVE = 26,     /* n, n hook items, marker, size, R serialization */
  RWS_END = 31
};

#define RWS_KIND_MASK 0x1f
#define RWS_FLAG_ATTR 0x20   /* attributes follow, ended by RWS_NULL */
#define RWS_FLAG_S4 0x40
#define RWS_FLAG_SHARED 0x80

#define RWS_MARKER_NEW 0
#define RWS_MARKER_DEFINED 1 /* followed by the object's id */

/* Which cells of a pairlist are LANGSXP rather than LISTSXP. */
#define RWS_SHAPE_LIST 0  /* none */
#define RWS_SHAPE_CALL 1  /* the first */
#define RWS_SHAPE_MIXED 2 /* given by a byte per cell */

#define RWS_CELL_TAG 0x01
#define RWS_CELL_ATTR 0x02
#define RWS_CELL_S4 0x04

/* The low bits of a binding's flag byte hold its rws_binding_type. */
#define RWS_BINDING_TYPE_MASK 0x07
#define RWS_BINDING_LOCKED 0x08

#define RWS_ENC_NATIVE 0 /* ASCII only */
#define RWS_ENC_UTF8 1
#define RWS_ENC_LATIN1 2
#define RWS_ENC_BYTES 3

#define RWS_BUFFER_SIZE ((size_t) 1 << 18)

#if defined(__GNUC__) || defined(__clang__)
# define RWS_NORETURN __attribute__((noreturn))
# define RWS_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
# define RWS_NORETURN
# define RWS_UNLIKELY(x) (x)
#endif

/* ---- pointer table ---- */

typedef struct rws_slot {
  SEXP key;
  uint32_t value;
} rws_slot;

/* Open-addressing map from object address to id. */
typedef struct rws_table {
  rws_slot* slots;
  size_t capacity; /* a power of two, or zero before the first insertion */
  size_t count;
  int shift;
} rws_table;

void rws_table_free(rws_table* table);
bool rws_table_get(const rws_table* table, SEXP key, uint32_t* value);

/*
 * Find the value slot for 'key', adding the key if it is not present.
 * '*inserted' tells the caller whether the slot is new and needs a value.
 */
uint32_t* rws_table_insert(rws_table* table, SEXP key, bool* inserted);

/* ---- writer ---- */

typedef struct rws_writer {
  uint8_t* buffer;
  size_t size;
  size_t capacity;

  FILE* file;       /* NULL when writing to memory */
  char* path;
  char* temp_path;

  rws_table table;   /* objects and strings; their addresses never collide */
  uint32_t n_objects;
  uint32_t n_strings;

  SEXP root_env;    /* written as RWS_ROOT_ENV; NULL when writing an object */
} rws_writer;

void rws_writer_open_file(rws_writer* w, const char* path);
void rws_writer_open_memory(rws_writer* w);
void rws_writer_commit_file(rws_writer* w);
SEXP rws_writer_commit_memory(rws_writer* w);
void rws_writer_close(rws_writer* w);

/* Make room for 'n' more bytes in the buffer; 'n' is at most RWS_BUFFER_SIZE. */
void rws_writer_reserve(rws_writer* w, size_t n);
void rws_put_bytes(rws_writer* w, const void* data, size_t n);

static inline void rws_put_u8(rws_writer* w, uint8_t value)
{
  if (RWS_UNLIKELY(w->size == w->capacity))
    rws_writer_reserve(w, 1);

  w->buffer[w->size++] = value;
}

static inline void rws_put_varint(rws_writer* w, uint64_t value)
{
  if (RWS_UNLIKELY(w->capacity - w->size < 10))
    rws_writer_reserve(w, 10);

  uint8_t* p = w->buffer + w->size;
  while (value >= 0x80) {
    *p++ = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  *p++ = (uint8_t) value;

  w->size = (size_t) (p - w->buffer);
}

void rws_write_header(rws_writer* w, uint8_t content);
void rws_write_object(rws_writer* w, SEXP object);
void rws_write_bindings(rws_writer* w, SEXP env);

/* ---- reader ---- */

typedef struct rws_reader {
  const uint8_t* cur;
  const uint8_t* end;

  FILE* file;       /* NULL when reading from memory */
  uint8_t* buffer;
  uint8_t* scratch; /* for spans too large for the buffer */
  size_t scratch_capacity;
  uint64_t input_size;

  /* Each table is an R vector, so that what it holds survives garbage
     collection; 'tables' is the protected list that owns both. */
  SEXP tables;
  SEXP objects;
  SEXP strings;
  R_xlen_t n_objects;
  R_xlen_t n_strings;

  SEXP root_env;    /* RWS_ROOT_ENV resolves to this; NULL when reading an object */
} rws_reader;

void rws_reader_open_file(rws_reader* r, const char* path);
void rws_reader_open_memory(rws_reader* r, const void* data, size_t size);
void rws_reader_close(rws_reader* r);

RWS_NORETURN void rws_corrupt(const char* what);

/* Make at least 'n' bytes available at 'cur'; 'n' is at most RWS_BUFFER_SIZE. */
void rws_reader_fill(rws_reader* r, size_t n);
void rws_get_bytes(rws_reader* r, void* data, size_t n);

/* A pointer to the next 'n' bytes, valid until the next read. */
const void* rws_get_span(rws_reader* r, size_t n);

static inline uint8_t rws_get_u8(rws_reader* r)
{
  if (RWS_UNLIKELY(r->cur == r->end))
    rws_reader_fill(r, 1);

  return *r->cur++;
}

static inline uint64_t rws_get_varint(rws_reader* r)
{
  uint64_t value = 0;

  for (int shift = 0; shift < 64; shift += 7) {
    uint8_t byte = rws_get_u8(r);
    value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return value;
  }

  rws_corrupt("overlong integer");
}

/*
 * Read a count of things that each occupy at least 'min_size' bytes of
 * input. Rejecting counts the input cannot hold keeps corrupt input from
 * driving a huge allocation.
 */
static inline R_xlen_t rws_get_count(rws_reader* r, size_t min_size)
{
  uint64_t count = rws_get_varint(r);
  if (count > r->input_size / min_size || count > (uint64_t) R_XLEN_T_MAX)
    rws_corrupt("length exceeds input size");

  return (R_xlen_t) count;
}

uint8_t rws_read_header(rws_reader* r);
SEXP rws_read_object(rws_reader* r);
SEXP rws_read_bindings(rws_reader* r, SEXP env);
void rws_read_end(rws_reader* r);

#endif /* RWS_INTERNAL_H */
