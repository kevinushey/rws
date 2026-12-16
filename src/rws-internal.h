#ifndef RWS_INTERNAL_H
#define RWS_INTERNAL_H

#include <float.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ahead of rws.h, which then leaves R's headers out; see rws-r.h */
#include "rws-compat.h"
#include "rws.h"
#include "rws-zstd.h"

/* Vector payloads are written as they sit in memory, and read back the same way. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
# error "rws does not support big-endian platforms"
#endif

/*
 * File layout
 * -----------
 *
 *   header   8 magic bytes, 1 content byte, format version (u32), 1 flag byte
 *   encoding with RWS_HEADER_ENCODING: 1 byte for its length, and the name
 *            of the native encoding of the session that wrote the file
 *   content  a binding block (workspace) or one item (object)
 *   RWS_END
 *
 * Counts and IDs outside vector payloads are LEB128 varints.
 *
 * With RWS_HEADER_BLOCKS, everything after the header is a sequence of
 * blocks, which decode to the content and RWS_END:
 *
 *   block    decoded size, method byte, [packing], [stored size], data
 *
 * The method byte holds RWS_CODEC_* in its low four bits and RWS_FILTER_*
 * in its high four. The pair 0x42 denotes packing doubles with a
 * different scale for each element, with a stored length and its own
 * header as described in rws-filter.c. The pair 0x52 denotes a
 * compressed double dictionary with a stored length.
 * A filter is what was done to the block's elements
 * before the codec saw them, and is undone after it; see rws-filter.c. A
 * packing filter says how in the block's header:
 *
 *   packing  1 byte: bits per element, and the number of special elements
 *                    in the top two bits
 *            1 byte: scale (RWS_FILTER_PACK8 only)
 *            base, a zigzag varint
 *            8 bytes for each special element (RWS_FILTER_PACK8 only)
 *
 * Stored blocks with a variable-length filter payload include its byte count.
 * PREDICT4 and PREDICT8 contain a prediction header and one or more
 * Zstandard frames of shuffled residuals. They may refer to earlier payloads by
 * position in a bounded history. See rws-predict.c for the layout.
 * COLUMNS4 and COLUMNS8 carry a separate header and frame for grouping,
 * linear residuals, mixed-radix values or derived columns. See
 * rws-columns.c and rws-derived.c.
 * A compressed block includes its stored size, smaller than the input
 * to the codec. The data of RWS_CODEC_ZSTD is one
 * Zstandard frame or several, one after another, which together decode to
 * what the codec was given. RWS_CODEC_RECORDS contains a presence byte
 * followed by blocks for a scatter map, the intervening bytes and up to
 * four numeric streams. See encode_records().
 * RWS_CODEC_PREFIX stores a four-byte little-endian prefix length and
 * a frame using that many bytes from the end of the preceding unfiltered
 * blocks. These blocks each have at least RWS_FILTER_MIN_SIZE decoded
 * bytes. The prefix length counts towards the stored size when comparing
 * encodings. A block decodes to at most RWS_BLOCK_SIZE bytes.
 * The payload of a vector starts a block of its own
 * unless it is small, so a reader can decode most of it straight into the
 * vector.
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
 * RWS_CUSTOM stores the class and package of a registered wrapper and one
 * item for the representation it returned. The restored object takes the
 * next id after that item. A representation cannot refer back to it.
 *
 * RWS_SAME_DATA is a vector with the contents of the object with the given
 * id, sharing its data, and attributes of its own: what was a vector and a
 * wrapper around it, in whichever order they were written; see
 * write_item().
 *
 * Strings have their own id space; see write_string(). With
 * RWS_HEADER_BLOCKS and RWS_HEADER_DICTIONARIES a character vector can
 * also be RWS_STR_DICT.
 * Its entries are ordinary strings (including NA), written once in
 * order of first use. Each element is a 32-bit index into that
 * dictionary, starting at zero, compressed like an integer payload.
 */

#define RWS_MAGIC "\x89RWS\r\n\x1a\n"
#define RWS_MAGIC_SIZE 8

#define RWS_CONTENT_WORKSPACE 'W'
#define RWS_CONTENT_OBJECT 'O'

#define RWS_HEADER_SIZE (RWS_MAGIC_SIZE + 6)
#define RWS_HEADER_BLOCKS 0x01
#define RWS_HEADER_ENCODING 0x02
#define RWS_HEADER_DICTIONARIES 0x04
#define RWS_HEADER_CUSTOM 0x08

/* A reserved RWS_STR length introduces a vector whose references are
   zigzag differences from the last non-missing string id (initially 0).
   New strings and NA retain their usual representation. */
#define RWS_VERSION_STRING_DELTAS (1u << 25)
#define RWS_STRING_DELTA_MARKER (UINT64_MAX - 3)

#define RWS_HEADER_CHUNKS 0x10
#define RWS_HEADER_PAYLOADS 0x20
#define RWS_HEADER_SHADOWED 0x40

/* A plain environment can carry its frame as cells, even in a stream
   without compressed blocks. Older readers must stop at the header. */
#define RWS_VERSION_FRAME_CELLS (1u << 15)

/* Announce nonzero promise states before any workspace bindings are read. */
#define RWS_VERSION_PROMISE_STATE (1u << 16)

/* A zero dictionary size introduces chunks of at most 65536 rows.
   Each starts with its label count. Zero means ordinary strings.
   Otherwise the count itself is the escape index, with escaped strings
   in row order after all indices. */
#define RWS_CHUNK_ROWS 65536
#define RWS_CHUNK_LABELS 16384

/* Mark streams only if a block uses this extension. */
#define RWS_VERSION_PALETTE (1u << 9)
#define RWS_FILTER_PALETTE4 7
#define RWS_FILTER_PALETTE8 8

/* All four-bit filter tags are occupied. Translate this method byte
   to an internal filter number at the block header boundary. */
#define RWS_VERSION_SCALES (1u << 19)
#define RWS_METHOD_SCALES8 0x42
#define RWS_FILTER_SCALES8 16

#define RWS_VERSION_DOUBLE_DICTIONARY (1u << 27)
#define RWS_METHOD_DOUBLE_DICTIONARY 0x52
#define RWS_FILTER_DOUBLE_DICTIONARY 17

#define RWS_VERSION_XOR64 (1u << 11)
#define RWS_FILTER_XOR64 11

#define RWS_VERSION_DELTA (1u << 10)
#define RWS_FILTER_DELTA4 9
#define RWS_FILTER_DELTA8 10

#define RWS_VERSION_PATCHES (1u << 8)
#define RWS_FILTER_PATCHES4 5
#define RWS_FILTER_PATCHES8 6

/* A matrix row dictionary replaces the length and data of an integer
   or double vector. Its attributes follow in the usual order. */
#define RWS_VERSION_MATRIX_ROWS (1u << 23)
#define RWS_MATRIX_MARKER (UINT64_MAX - 1)

/* Row-major data for a wide matrix, preceded by its two dimensions. */
#define RWS_VERSION_WIDE (1u << 26)
#define RWS_WIDE_MARKER (UINT64_MAX - 2)

#define RWS_VERSION_ORDERED (1u << 22)
#define RWS_ORDERED_FIRST 4
#define RWS_VERSION_PREDICT (1u << 12)
#define RWS_FILTER_PREDICT4 12
#define RWS_FILTER_PREDICT8 13

#define RWS_VERSION_COLUMNS (1u << 13)
/* The two column filters share their tags. The first payload byte
   determines which version bit and which history are required. */
#define RWS_VERSION_DERIVED (1u << 14)
#define RWS_DERIVED_FIRST 6
#define RWS_FILTER_COLUMNS4 14
#define RWS_FILTER_COLUMNS8 15

/* The most entries in the dictionary of one character vector. */
#define RWS_DICTIONARY_BITS 12
#define RWS_DICTIONARY_MAX (1u << RWS_DICTIONARY_BITS)

/* The longest name of an encoding that is written or read. */
#define RWS_ENCODING_MAX 63

#define RWS_CODEC_STORED 0
#define RWS_CODEC_ZSTD 1
#define RWS_CODEC_RECORDS 6
#define RWS_VERSION_RECORDS (1u << 21)
/* A one-byte stride and one frame of bytes in stride order. */
#define RWS_CODEC_STRING_PLANES 7
#define RWS_VERSION_STRING_PLANES (1u << 24)
#define RWS_MAX_STRING_STRIDE 64
#define RWS_CODEC_PREFIX 3
#define RWS_VERSION_PREFIX (1u << 17)
#define RWS_CODEC_MASK 0x0f

#define RWS_FILTER_NONE 0
#define RWS_FILTER_SHUFFLE4 1 /* bytes of 4-byte elements, shuffled */
#define RWS_FILTER_SHUFFLE8 2
#define RWS_FILTER_PACK4 3    /* 32-bit integers, bit-packed */
#define RWS_FILTER_PACK8 4    /* doubles, bit-packed */

#define RWS_PACK_BITS_MASK 0x3f
#define RWS_PACK_SPECIAL_SHIFT 6

/* The most that a packed block can have of elements kept as they are. */
#define RWS_MAX_SPECIAL 3

/* The highest power of ten that packed doubles are divided by. */
#define RWS_MAX_EXPONENT 9

/* PACK8 and PATCHES8 share a scale byte. Codes 10..18 multiply by
   10^-1..10^-9, and 19..80 divide by the integers 3..64. */
#define RWS_VERSION_GRID (1u << 18)
#define RWS_GRID_OFFSET 16
#define RWS_MAX_GRID (RWS_GRID_OFFSET + 64)

/* Whole numbers up to 2^53 are doubles exactly. */
#define RWS_WHOLE_LIMIT 9007199254740992.0

/* Unpacking may read this far past the packed elements. */
#define RWS_PACK_SLACK 8

/*
 * Doubles packed with a power of ten other than zero come back as they
 * were only if a division gives the same result on the machine that reads
 * them as on the one that wrote them: that is, if it is done in double
 * precision and by the rules of IEEE 754. Where it is not, such blocks are
 * neither written nor read.
 */
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0 && !defined(__FAST_MATH__)
# define RWS_EXACT_DIVISION 1
#else
# define RWS_EXACT_DIVISION 0
#endif

/* Native callbacks can change the rounding mode during a read or write.
   Check the arithmetic at the point of use, including ties, without
   changing the caller's rounding mode. */
static inline bool rws_exact_division(void)
{
  volatile double one = 1;
  return RWS_EXACT_DIVISION && one + DBL_EPSILON / 2 == 1 &&
         one + 3 * DBL_EPSILON / 4 > 1;
}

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
  RWS_CLOSURE = 20,    /* RWS_CLOSURE_*, formals, body, env, [marker] */
  RWS_ENV = 21,        /* parent, marker, RWS_ENV_*, [hash table size, chains], binding block or frame cells */
  RWS_EXTPTR = 22,     /* tag, protected */
  RWS_WEAKREF = 23,
  RWS_OBJECT = 24,
  RWS_WRAP = 25,       /* RWS_WRAP_*, wrapped vector, [marker] */
  RWS_NATIVE = 26,     /* n, n hook items, marker, size, R serialization */
  RWS_SAME_DATA = 27,  /* id */
  RWS_PROMISE = 28,    /* RWS_PROMISE_*, code, then env, or value and [env] */
  RWS_STR_DICT = 29,   /* n, k, k strings, n indices */
  RWS_CUSTOM = 30,     /* class string, package string, item */
  RWS_END = 31
};

#define RWS_KIND_MASK 0x1f
#define RWS_FLAG_ATTR 0x20   /* attributes follow, ended by RWS_NULL */
#define RWS_FLAG_S4 0x40
#define RWS_FLAG_SHARED 0x80

/* Flags on the RWS_NULL ending the attributes. Older readers can
   still read the terminator by its kind alone. */
#define RWS_NULL_GROWABLE 0x20
#define RWS_NULL_INVERT_OBJECT 0x40 /* object bit differs from what setting class gives */

/* Older writers exchanged dim and dimnames and marked the name of
   dim. The slot bit on an attribute name never changed its layout. */
#define RWS_DIM_SWAPPED 0x20
#define RWS_SLOT_VALUE 0x40

#define RWS_MARKER_NEW 0
#define RWS_MARKER_DEFINED 1 /* followed by the object's id */

/* Which cells of a pairlist are LANGSXP or DOTSXP rather than LISTSXP. */
#define RWS_SHAPE_LIST 0  /* none */
#define RWS_SHAPE_CALL 1  /* the first is LANGSXP */
#define RWS_SHAPE_MIXED 2 /* given by a byte per cell: one of the other three */
#define RWS_SHAPE_DOTS 3  /* the first is DOTSXP */

/* The high four bits of a cell's flag byte hold what rws_cell_note() returns. */
#define RWS_CELL_TAG 0x01
#define RWS_CELL_ATTR 0x02
#define RWS_CELL_S4 0x04
#define RWS_CELL_NOTE_SHIFT 4

/*
 * The low bits of a binding's flag byte hold its rws_binding_type. Two
 * more hold what rws_binding_missing() returns. A forced binding with
 * RWS_BINDING_PROMISE_ENV is followed, after its value, by the environment
 * that its promise still holds.
 *
 * The value of an RWS_BINDING_VALUE binding can be an RWS_PROMISE, which
 * makes the binding a delayed or a forced one. A shared default argument
 * is an RWS_BINDING_DELAYED with the missing bits set, the promise as
 * its code and RWS_EMPTY_ENV as its environment. See share_promise().
 */
#define RWS_BINDING_TYPE_MASK 0x07
#define RWS_BINDING_LOCKED 0x08
#define RWS_BINDING_MISSING_SHIFT 4
#define RWS_BINDING_MISSING_MASK 0x03
#define RWS_BINDING_PROMISE_ENV 0x40
#define RWS_BINDING_SHADOWED 0x80

/* Only when names repeat, the count of bindings is followed by this
   otherwise invalid flags byte and the count of shadowed bindings. */
#define RWS_BINDING_DUPLICATES 0xff

/*
 * A promise that has its value is followed by that after its code, and
 * with RWS_PROMISE_ENV by the environment it still holds. One that has
 * no value is followed by its environment. The remaining bits hold
 * PRSEEN, zero unless RWS_VERSION_PROMISE_STATE is set.
 */
#define RWS_PROMISE_FORCED 0x01
#define RWS_PROMISE_ENV 0x02
#define RWS_PROMISE_SEEN_SHIFT 2

/* Whether R's JIT compiler has decided about a closure; see rws_closure_jit(). */
#define RWS_CLOSURE_NOJIT 0x01
#define RWS_CLOSURE_MAYBEJIT 0x02

/* RWS_ENV_HASHED is followed by the size of the hash table, and by how
   many of its chains have a binding. */
#define RWS_ENV_LOCKED 0x01
#define RWS_ENV_HASHED 0x02
#define RWS_ENV_CELLS 0x04

/* RWS_ENV_CELLS is followed by a count and that many cells in frame
   order. Each has a flags byte, a symbol or NULL, its value (including
   a promise as such) and, with RWS_FRAME_ATTR, its attributes. */
#define RWS_FRAME_NOTE_MASK 0x0f
#define RWS_FRAME_S4 0x10
#define RWS_FRAME_ATTR 0x20
#define RWS_FRAME_LOCKED 0x40
#define RWS_FRAME_ACTIVE 0x80

/*
 * What a wrapper knows about its vector; see rws_wrapper_metadata(). The
 * low bits are 0 if nothing is known about its order, and R's code for
 * the order plus three otherwise.
 */
#define RWS_WRAP_SORTED_MASK 0x07
#define RWS_WRAP_SORTED_BIAS 3
#define RWS_WRAP_NO_NA 0x08

/* In the encoding that the header names, which matters for other than ASCII. */
#define RWS_ENC_NATIVE 0
#define RWS_ENC_UTF8 1
#define RWS_ENC_LATIN1 2
#define RWS_ENC_BYTES 3

#define RWS_BUFFER_SIZE ((size_t) 1 << 18)

/* A writer cuts a block from its buffer, and a reader decodes one into its own. */
#define RWS_BLOCK_SIZE RWS_BUFFER_SIZE

/*
 * A writer or a reader of blocks looks for an interrupt each time this
 * much has gone through them. Leaving through one is leaving through an
 * error, as far as cleaning up goes. Looking can also run a garbage
 * collection, so it is done only where one may happen.
 */
#define RWS_INTERRUPT_BYTES ((size_t) 16 << 20)

/* A shorter payload is compressed along with whatever surrounds it. */
#define RWS_FILTER_MIN_SIZE ((size_t) 4096)

/* A shorter payload is copied into the buffer of a writer that borrows;
   see rws_put_payload(). */
#define RWS_BORROW_MIN_SIZE ((size_t) 4096)

/*
 * A plane of a shuffled block is one byte of each of its elements. Planes
 * that are shorter than this, or that compress to less than this each, are
 * compressed together; see compress_planes().
 */
#define RWS_PLANE_MIN_SIZE ((size_t) 1024)

/*
 * No block decodes to more than this many times its own size. The limit is
 * a loose one, because a block of elements that are all the same packs
 * into its header: a block that decodes to more than one byte takes at
 * least four.
 */
#define RWS_MAX_EXPANSION (RWS_BLOCK_SIZE / 4)

/*
 * RWS_PREFETCH() starts bringing in memory that is read a few steps from
 * now, and RWS_PREFETCH_L2() does the same without putting it in the
 * first-level cache, for what is read later than that. Neither reads the
 * memory, so any address will do.
 */
#if defined(__GNUC__) || defined(__clang__)
# define RWS_NOINLINE __attribute__((noinline))
# define RWS_UNLIKELY(x) __builtin_expect(!!(x), 0)
# define RWS_PREFETCH(p) __builtin_prefetch(p)
# define RWS_PREFETCH_L2(p) __builtin_prefetch((p), 0, 2)
#else
# if defined(_MSC_VER)
#  define RWS_NOINLINE __declspec(noinline)
# else
#  define RWS_NOINLINE
# endif
# define RWS_UNLIKELY(x) (x)
# define RWS_PREFETCH(p) ((void) (p))
# define RWS_PREFETCH_L2(p) ((void) (p))
#endif

/* ---- attributes ---- */

static inline bool rws_vector_type(SEXPTYPE type)
{
  switch (type) {
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
  case EXPRSXP:
    return true;
  default:
    return false;
  }
}

/* The attribute terminator records any difference between this
   default and the actual object bit, including when class is absent. */
static inline bool rws_class_sets_object(SEXP value)
{
  return TYPEOF(value) == STRSXP && XLENGTH(value) > 0;
}

/* ---- pointer table ---- */

/*
 * Open-addressing map from object address to id. The ids follow the keys
 * in one allocation, so there is no padding after each id and a probe
 * need only look at the keys.
 */
typedef struct rws_table {
  SEXP* keys;
  uint32_t* ids;
  size_t capacity; /* a power of two, or zero before the first insertion */
  size_t count;
  int shift;
} rws_table;

/* The index of the slot that a lookup of 'key' looks at first. */
static inline size_t rws_table_index(const rws_table* table, SEXP key)
{
  /* Fibonacci hashing: the high bits of the product depend on every bit of
     the address, including the low ones that alignment leaves constant. */
  return (size_t) (((uint64_t) (uintptr_t) key * UINT64_C(0x9E3779B97F4A7C15)) >> table->shift);
}

/*
 * Where a lookup of 'key' starts, or NULL in a table that has no slots
 * yet. This is for prefetching: once a table has outgrown the cache, a
 * lookup mostly waits for that slot, and asking for it a few lookups ahead
 * lets the waits overlap. A table that grows in between has the key in
 * another slot, and all that is lost is the prefetch.
 *
 * The prefetch itself is left to the caller. gcc 14 takes a function that
 * does nothing but prefetch to have no effect, and drops the calls of it
 * that it does not inline, without a word.
 */
static inline const SEXP* rws_table_first_slot(const rws_table* table, SEXP key)
{
  if (table->capacity == 0)
    return NULL;

  return &table->keys[rws_table_index(table, key)];
}

/*
 * The index of 'key' or the empty slot it would go in. The table has
 * slots, and one of them is empty: see rws_table_insert().
 */
static inline size_t rws_table_find(const rws_table* table, SEXP key)
{
  size_t mask = table->capacity - 1;
  size_t index = rws_table_index(table, key);

  for (;;) {
    SEXP stored = table->keys[index];
    if (stored == key || stored == NULL)
      return index;

    index = (index + 1) & mask;
  }
}

void rws_table_free(rws_table* table);
void rws_table_reset(rws_table* table, int bits);
void rws_table_grow(rws_table* table);
bool rws_table_get(const rws_table* table, SEXP key, uint32_t* value);

/*
 * Find the value slot for 'key', adding the key if it is not present.
 * '*inserted' tells the caller whether the slot is new and needs a value.
 *
 * Here rather than in rws-table.c for write_strings(), where this is
 * most of what is done for a string that was written before.
 */
static inline uint32_t* rws_table_insert(rws_table* table, SEXP key, bool* inserted)
{
  /* Growing before the lookup keeps the table at most 5/8 full, so that
     rws_table_find() always reaches an empty slot. */
  if (RWS_UNLIKELY((table->count + 1) * 8 > table->capacity * 5))
    rws_table_grow(table);

  /* The slot that is looked at first, on its own: a key that is in the
     table is mostly there, and is then found without going into a loop. */
  size_t index = rws_table_index(table, key);
  if (RWS_UNLIKELY(table->keys[index] != key))
    index = rws_table_find(table, key);

  *inserted = table->keys[index] == NULL;
  if (*inserted) {
    table->keys[index] = key;
    table->count++;
  }

  return &table->ids[index];
}

/* ---- block filters ---- */

void rws_shuffle(const uint8_t* restrict source, uint8_t* restrict dest, size_t n, unsigned width);
void rws_unshuffle(const uint8_t* restrict source, uint8_t* restrict dest, size_t n, unsigned width);

/* Only the developer benchmark and tests attach counters to a writer. */
enum {
  RWS_STAT_metadata,
  RWS_STAT_numeric,
  RWS_STAT_character,
  RWS_STAT_native,
  RWS_STAT_raw,
  RWS_STAT_mixed,
  RWS_STAT_stored_bytes,
  RWS_STAT_plain_bytes,
  RWS_STAT_shuffled_bytes,
  RWS_STAT_packed_bytes,
  RWS_STAT_repacked_bytes,
  RWS_STAT_palette_bytes,
  RWS_STAT_xor64_bytes,
  RWS_STAT_delta_bytes,
  RWS_STAT_patches_bytes,
  RWS_STAT_predict_bytes,
  RWS_STAT_column_bytes,
  RWS_STAT_record_bytes,
  RWS_STAT_stored_blocks,
  RWS_STAT_plain_blocks,
  RWS_STAT_shuffled_blocks,
  RWS_STAT_packed_blocks,
  RWS_STAT_repacked_blocks,
  RWS_STAT_palette_blocks,
  RWS_STAT_xor64_blocks,
  RWS_STAT_delta_blocks,
  RWS_STAT_patches_blocks,
  RWS_STAT_predict_blocks,
  RWS_STAT_column_blocks,
  RWS_STAT_record_blocks,
  RWS_STAT_grouped,
  RWS_STAT_linear,
  RWS_STAT_radix,
  RWS_STAT_derived,
  RWS_STAT_adjacent,
  RWS_STAT_stride,
  RWS_STAT_difference,
  RWS_STAT_lookup,
  RWS_STAT_first_order,
  RWS_STAT_second_order,
  RWS_STAT_pack_width,
  RWS_STAT_pack_precision,
  RWS_STAT_pack_exceptions,
  RWS_STAT_pack_skipped,
  RWS_STAT_pack_lost,
  RWS_STAT_decimal_plans,
  RWS_STAT_dict_short,
  RWS_STAT_dict_periodic,
  RWS_STAT_dict_limit,
  RWS_STAT_dict_single,
  RWS_STAT_dict_cost,
  RWS_STAT_dict_used,
  RWS_STAT_dict_chunked,
  RWS_STAT_dict_index_estimate,
  RWS_STAT_dict_reference_estimate,
  RWS_STAT_COUNT
};

typedef struct rws_diagnostics {
  double values[RWS_STAT_COUNT];
  unsigned category;
  unsigned mask;
  size_t start;
  size_t plain_trials;
  size_t whole_trials;
} rws_diagnostics;

/* How the elements of one block are packed; see rws-filter.c. */
typedef struct rws_packing {
  unsigned failure;  /* diagnostic counter for a rejected plan */
  int64_t base;
  uint8_t bits;      /* per element, at most 32 */
  uint8_t exponent;  /* decimal exponent or grid scale */
  uint8_t n_special;
  uint64_t special[RWS_MAX_SPECIAL]; /* the bits of each special double */
} rws_packing;

/* The number of bytes that 'count' elements of 'bits' bits each pack into. */
size_t rws_packed_size(size_t count, unsigned bits);

/*
 * Work out how to pack 'n' bytes of elements, which are 32-bit integers if
 * 'width' is 4 and doubles if it is 8. Returns false if they cannot be
 * packed. 'wholes' is room for a 64-bit number for each double, and carries
 * what the plan worked out about them over to rws_pack().
 */
bool rws_plan_outliers(const uint8_t* data, size_t n, const rws_packing* original,
                       rws_packing* packing, int64_t* wholes);
bool rws_pack_plan(const void* data, size_t n, unsigned width, rws_packing* packing, int64_t* wholes);

/* Pack elements as planned into 'dest'. 'codes' is room for a 32-bit number for each element. */
void rws_pack(
  const void* data,
  size_t n,
  unsigned width,
  const rws_packing* packing,
  const int64_t* wholes,
  uint32_t* codes,
  uint8_t* dest
);

/* Unpack 'n' bytes of elements into 'dest'. 'source' has RWS_PACK_SLACK readable bytes after it. */
void rws_unpack(
  const uint8_t* restrict source,
  size_t n,
  unsigned width,
  const rws_packing* packing,
  uint32_t* restrict codes,
  uint8_t* restrict dest
);

/* A method takes one value. A call or a symbol is data too. */
static inline SEXP rws_call_method(SEXP method, SEXP value)
{
  SEXP quoted = PROTECT(Rf_lang2(Rf_install("quote"), value));
  SEXP call = PROTECT(Rf_lang2(method, quoted));
  SEXP result = Rf_eval(call, R_BaseEnv);
  UNPROTECT(2);
  return result;
}

/* Compressed atomic records can use UINT64_MAX instead of their length,
   followed by a slot number. Slots contain bytes, never R objects. Both
   sides advance the ring on eligible literals only, before attributes. */
#define RWS_PAYLOAD_SLOTS 16
#define RWS_PAYLOAD_MIN 16384
#define RWS_PAYLOAD_MAX 1048576

typedef struct rws_payload {
  const void* data;
  uint8_t* snapshot; /* owned storage, reused when this slot wraps */
  size_t size;
  uint64_t hash;
  uint8_t kind;
} rws_payload;

typedef struct rws_payloads {
  bool enabled;
  bool sampled; /* borrow the literal's bytes until the next callback */
  unsigned next;
  rws_payload slots[RWS_PAYLOAD_SLOTS];
} rws_payloads;

void rws_remember(rws_payloads* cache, uint8_t kind, const void* data, size_t size, uint64_t hash);

/* A bounded history of numeric columns and ordinary dictionary indices.
   Each slot owns its keys. No R object or address is used by the decoder. */
#define RWS_KEY_COLUMNS 20
#define RWS_KEY_ROWS 524288

typedef struct rws_keys {
  uint16_t* values;
  size_t rows;
} rws_keys;

typedef struct rws_history {
  rws_keys keys[RWS_KEY_COLUMNS];
} rws_history;

void rws_remember_keys(rws_history* history, const void* data, size_t rows, size_t start, size_t count, unsigned width);
void rws_forget_keys(rws_history* history);

typedef struct rws_columns rws_columns;
void rws_cache_column(rws_columns** columns, const void* data, size_t rows, size_t start, size_t count, unsigned width);
void rws_free_columns(rws_columns* columns);

typedef struct rws_derived rws_derived;
void rws_cache_derived(rws_derived** cache, const void* data, size_t rows, unsigned width);
void rws_free_derived(rws_derived* cache);

/* ---- writer ---- */

typedef enum rws_compression {
  RWS_NONE,
  RWS_FAST,
  RWS_BALANCED,
  RWS_COMPACT
} rws_compression;

typedef enum rws_search {
  RWS_SKIP,
  RWS_SAMPLE,
  RWS_FULL
} rws_search;

SEXP rws_write_to(SEXP target, const char* path, uint8_t content, rws_compression compression);

/* Data that a writer to memory has left where it is. It belongs after the
   first 'offset' bytes of what the writer holds itself: its buffer, or the
   blocks it has written. */
typedef struct rws_borrowed {
  size_t offset;
  const void* data;
  size_t n;
} rws_borrowed;

/* The most recent 2 MiB of consecutive unfiltered blocks, owned
   independently of the buffers used for direct reads and reassembly. */
#define RWS_PREFIX_SIZE (8 * RWS_BLOCK_SIZE)
typedef struct rws_prefix {
  uint8_t* bytes;
  size_t size;
  size_t next;
} rws_prefix;

typedef struct rws_writer {
  rws_compression compression;
  rws_diagnostics* stats;
  uint8_t* buffer;
  size_t size;
  size_t capacity;

  FILE* file;       /* NULL when writing to memory */
  char* path;
  char* temp_path;
#ifndef _WIN32
  int directory;    /* working directory for relative paths, else AT_FDCWD */
#endif

  /* What 'file' gathers its writes in, or NULL if it writes each as it
     comes; see rws_writer_open_file(). */
  char* file_buffer;

  /* Set by rws_writer_start_blocks(): the buffer is then cut into blocks
     rather than written out, or grown, as it is. */
  bool blocks;
  size_t unpolled;  /* bytes in blocks since the last look for an interrupt */
  bool defer_poll; /* finish an atomic vector and its history before events */
  bool poll_pending;
  uint8_t* work;    /* a block being filtered and compressed */
  uint32_t versions; /* format extensions used by this stream */
  bool try_palette;
  bool try_double_dictionary;
  bool try_scales;
  bool try_xor64;
  rws_search try_delta;
  bool try_patches;
  bool try_grid;
  bool try_string_planes;
  size_t string_stride; /* candidate literal width including the header */
  size_t string_votes;
  bool try_chunks;
  bool try_string_deltas;
  rws_search try_aligned;
  bool try_predict;
  bool try_ordered;
  rws_search try_matrix_rows;
  size_t* count_bytes; /* count a trial's block bytes without writing them */
  bool try_group;
  bool try_linear;
  bool try_radix;
  rws_columns* columns;
  size_t column_rows;
  bool try_derived;
  rws_derived* derived;
  size_t derived_rows;
  rws_history history;
  size_t predict_rows; /* nonzero only inside an eligible vector's payload */
  size_t predict_start;
  bool lookup_tried;
  uint8_t lookup[3]; /* one-based indices, zero for unused keys */
  bool text_zstd;   /* compare level 6 on text and metadata */
  rws_search try_records;
  size_t small_payloads;
  struct rws_records* records;
  size_t payload_bytes; /* atomic vector data in the current block */
  rws_payloads payloads;
  bool in_data_table; /* its columns can change by reference */
  uint8_t* split;   /* whole block and possible subdivisions, allocated on demand */
  bool try_prefix;
  rws_prefix prefix;
  rws_zstd_encoder* encoder;
  uint32_t* codes;  /* for rws_pack() */
  int64_t* wholes;  /* for rws_pack_plan() */
  uint8_t* output;  /* the blocks written so far, when writing to memory */
  size_t output_size;
  size_t output_capacity;

  /* When writing to memory: the payloads that were left where they are, or
     with blocks those of their blocks that are written as they are, in the
     order they were written in. See rws_put_payload(). */
  rws_borrowed* borrowed;
  size_t n_borrowed;
  size_t borrowed_capacity;
  uint64_t borrowed_size; /* of them all */

  /* What the writer holds until it closes, as a list after a cell that R
     is told to preserve; NULL before the first. See rws_writer_keep(). */
  SEXP kept;

  SEXP wrapper_registry; /* the R package's registry, when wrappers are in use */
  SEXP wrapper_source;   /* the last method list seen there */
  SEXP wrappers;         /* methods for this write, or NULL */
  const struct rws_pending* pending; /* classed objects waiting for a postorder id */
  rws_table custom;  /* wrapped objects, separate from vectors that can lend their data */
  rws_table table;   /* objects and strings; their addresses never collide */
  uint32_t n_objects;

  /* Vectors not written yet whose data has been, as the data of a wrapper
     around them: each is mapped to the id of that wrapper, or of the
     attribute-free twin for a hidden ALTREP object. */
  rws_table data_written;

  /* Objects that have been searched for 'root_env', each mapped to
     whether it was found; see refers_to_root(). */
  rws_table searched;
  uint32_t n_strings;

  rws_table dictionary; /* string to index, for one character vector */
  uint8_t flags;        /* header flags, including features used while writing */

  SEXP root_env;    /* written as RWS_ROOT_ENV; NULL when writing an object */
  SEXP root_object; /* the object being written; NULL when writing a workspace */
} rws_writer;

/* Balanced and compact can predict later columns from earlier vectors
   even when the search for repeated payloads is turned off. */
static inline bool rws_writer_guards_payloads(const rws_writer* w)
{
  return w->compression == RWS_BALANCED || w->compression == RWS_COMPACT;
}

/* Record a boundary without flushing or changing compression choices. */
static inline void rws_category(rws_writer* w, unsigned category)
{
  rws_diagnostics* stats = w->stats;
  if (stats != NULL) {
    if (w->size > stats->start)
      stats->mask |= 1u << stats->category;
    stats->start = w->size;
    stats->category = category;
  }
}

void rws_writer_open_file(rws_writer* w, const char* path, bool compress);
void rws_writer_open_memory(rws_writer* w);

/* Write what follows as blocks. What has been written so far, the header, is not part of one. */
void rws_writer_start_blocks(rws_writer* w);

/* Send the buffer as bytes (width 1) or as dictionary indices (width 4). */
void rws_writer_flush(rws_writer* w, unsigned width);
void rws_writer_before_callback(rws_writer* w);
void rws_writer_poll(rws_writer* w);
void rws_writer_commit_file(rws_writer* w);
SEXP rws_writer_commit_memory(rws_writer* w);
void rws_writer_close(rws_writer* w);

/*
 * Keep 'x' alive until the writer closes. A writer goes by where an object
 * is: that is what its tables are keyed by, and where data that it borrows
 * is left. The object being written keeps nearly all that it leads to where
 * it is, and what it does not is kept here.
 */
void rws_writer_keep(rws_writer* w, SEXP x);

/* Make room for 'n' more bytes in the buffer; 'n' is at most RWS_BUFFER_SIZE. */
void rws_writer_reserve(rws_writer* w, size_t n);
void rws_put_bytes(rws_writer* w, const void* data, size_t n);

/*
 * Write the data of a vector: 'n' bytes holding 32-bit integers if 'width'
 * is 4, doubles if it is 8, and plain bytes if it is 1. The width only
 * matters to compression. The item kind distinguishes small logical and
 * integer payloads when gathering them within a mixed block.
 *
 * A writer to memory that makes no blocks borrows the data rather than
 * copying it into its buffer, and copies it once, into the result, when it
 * commits. One that makes blocks does the same for each block of the data
 * that it writes as it is, which is known once the block has been looked
 * at. The data has to stay where it is until then, which the data of
 * a vector does for as long as the object being written holds the vector,
 * or the writer does: see rws_writer_keep(). rws_put_bytes() always copies.
 */
void rws_put_payload(rws_writer* w, const void* data, size_t n, unsigned width, unsigned kind);

void rws_matrix_blocks(rws_writer* w, const uint8_t* data, size_t n, unsigned width);
size_t rws_matrix_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width);
bool rws_write_matrix(rws_writer* w, const uint8_t* data, size_t n, unsigned width, SEXP dim);

static inline void rws_put_u8(rws_writer* w, uint8_t value)
{
  if (RWS_UNLIKELY(w->size == w->capacity))
    rws_writer_reserve(w, 1);

  w->buffer[w->size++] = value;
}

/* The most bytes that a varint takes. */
#define RWS_VARINT_MAX 10

/* Write 'value' as a varint at 'p', where there is room for RWS_VARINT_MAX
   bytes. Returns where it ends. */
static inline uint8_t* rws_encode_varint(uint8_t* p, uint64_t value)
{
  while (value >= 0x80) {
    *p++ = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  *p++ = (uint8_t) value;

  return p;
}

static inline void rws_put_varint(rws_writer* w, uint64_t value)
{
  if (RWS_UNLIKELY(w->capacity - w->size < RWS_VARINT_MAX))
    rws_writer_reserve(w, RWS_VARINT_MAX);

  uint8_t* end = rws_encode_varint(w->buffer + w->size, value);
  w->size = (size_t) (end - w->buffer);
}

void rws_write_header(rws_writer* w, uint8_t content);
void rws_write_object(rws_writer* w, SEXP object);

/* Write the bindings of the environment that a workspace is saved from. */
void rws_write_workspace(rws_writer* w, SEXP env);

/*
 * The name of this session's native encoding, as R's serialization records
 * it, or an empty string if that cannot be found out or does not fit in
 * 'size' bytes.
 */
void rws_native_encoding(char* name, size_t size);

/* ---- reader ---- */

/* The first page grows up to 4096 entries. After that only the directory
   of pages grows. Both the current page and the directory are R vectors. */
typedef struct rws_id_table {
  SEXP page;        /* the page being filled */
  SEXP pages;       /* NULL until a second page is needed */
  R_xlen_t count;
  R_xlen_t capacity; /* entries across all pages */
} rws_id_table;

typedef struct rws_reader {
  const uint8_t* cur;
  const uint8_t* end;

  FILE* file;       /* NULL when reading from memory */
  uint8_t* buffer;  /* input read from the file */
  uint8_t* scratch; /* for spans too large for the buffer */
  size_t scratch_capacity;

  /* Bytes decoded from blocks since the last look for an interrupt. */
  size_t unpolled;

  /* The size of the input as it is stored. */
  uint64_t raw_size;

  /* No more than this many bytes can follow the header once decoded. */
  uint64_t input_size;

  /* Set by rws_reader_start_blocks(): 'cur' and 'end' then delimit decoded
     bytes in 'decoded', and 'raw_cur' and 'raw_end' the input not yet
     decoded, which is in 'buffer' or in the memory being read. */
  bool blocks;
  bool frame_cells;  /* RWS_ENV_CELLS is allowed */
  bool promise_state; /* nonzero PRSEEN is allowed */
  bool shadowed;     /* RWS_BINDING_DUPLICATES is allowed */
  bool dictionaries; /* RWS_STR_DICT is allowed */
  uint32_t block_versions;
  bool chunks;       /* zero-size marker for a chunked dictionary */
  rws_payloads payloads;
  rws_history history;
  rws_columns* columns;
  rws_derived* derived;
  SEXP find_unwrap;  /* NULL unless the header allows RWS_CUSTOM */
  const uint8_t* raw_cur;
  const uint8_t* raw_end;
  uint8_t* decoded;
  uint8_t* records;
  uint8_t* work;    /* a decompressed block with its filter still to undo */
  rws_prefix prefix;
  rws_zstd_decoder* decoder;
  uint32_t* codes;  /* for rws_unpack() */

  SEXP tables;      /* protected list holding the two tables and the roots */
  rws_id_table objects;
  rws_id_table strings;
  const SEXP* first_strings; /* STRING_PTR_RO() of the first page */
  const SEXP** string_pages; /* cached pointers for all pages once there are several */
  SEXP roots;       /* the objects that are being read; see keep() */
  R_xlen_t n_roots;

  SEXP root_env;    /* RWS_ROOT_ENV resolves to this; NULL when reading an object */


  /* The variable of a workspace that is being read, for a message. */
  const char* variable;

  /* For strings in the native encoding of a session whose encoding was
     another one than this session's; see read_native_string(). */
  char encoding[RWS_ENCODING_MAX + 1];
  bool translate;
  cetype_t native_mark;
  void* to_native; /* iconv descriptors: NULL until needed, -1 if there is none */
  void* to_utf8;
  char* translated;
  size_t translated_capacity;
} rws_reader;

size_t rws_wide_shape(rws_reader* r, size_t* rows, unsigned width);
void rws_read_wide(rws_reader* r, uint8_t* data, size_t n, unsigned width, size_t rows);
size_t rws_matrix_shape(rws_reader* r, size_t* rows, size_t* distinct, unsigned width);
void rws_read_matrix(rws_reader* r, uint8_t* data, size_t n, unsigned width, size_t rows, size_t distinct);

void rws_reader_open_file(rws_reader* r, const char* path);
void rws_reader_open_memory(rws_reader* r, const void* data, size_t size);

void rws_reader_init_tables(rws_reader* r);

/* Read what follows the header, which has just been read, as blocks. */
void rws_reader_start_blocks(rws_reader* r);
void rws_reader_close(rws_reader* r);

RWS_NORETURN void rws_corrupt(const char* what);

/* Make at least 'n' bytes available at 'cur'; 'n' is at most RWS_BUFFER_SIZE. */
void rws_reader_fill(rws_reader* r, size_t n);
void rws_get_bytes(rws_reader* r, void* data, size_t n);

/* A pointer to the next 'n' bytes, valid until the next read. */
const void* rws_get_span(rws_reader* r, size_t n);

static inline uint8_t rws_peek_u8(rws_reader* r)
{
  if (RWS_UNLIKELY(r->cur == r->end))
    rws_reader_fill(r, 1);

  return *r->cur;
}

static inline uint8_t rws_get_u8(rws_reader* r)
{
  uint8_t byte = rws_peek_u8(r);
  r->cur++;
  return byte;
}

/*
 * Look for an interrupt if enough has been decoded since the last look.
 * A caller has every object it holds protected or kept: see
 * RWS_INTERRUPT_BYTES.
 */
static inline void rws_reader_poll(rws_reader* r)
{
  if (r->unpolled < RWS_INTERRUPT_BYTES)
    return;

  r->unpolled = 0;
  R_CheckUserInterrupt();
}

static inline uint64_t rws_get_varint(rws_reader* r)
{
  uint64_t value = 0;

  for (int shift = 0; shift < 63; shift += 7) {
    uint8_t byte = rws_get_u8(r);
    value |= (uint64_t) (byte & 0x7f) << shift;
    if ((byte & 0x80) == 0)
      return value;
  }

  /* a tenth byte has the one bit left to give */
  uint8_t last = rws_get_u8(r);
  if (last > 1)
    rws_corrupt("overlong integer");

  return value | (uint64_t) last << 63;
}

/*
 * Read a count of things that each occupy at least 'min_size' bytes of
 * input. Rejecting counts the input cannot hold keeps corrupt input from
 * driving an allocation out of proportion to its size.
 */
static inline R_xlen_t rws_check_count(rws_reader* r, uint64_t count, size_t min_size)
{
  if (count > r->input_size / min_size || count > (uint64_t) R_XLEN_T_MAX)
    rws_corrupt("length exceeds input size");

  return (R_xlen_t) count;
}

static inline R_xlen_t rws_get_count(rws_reader* r, size_t min_size)
{
  return rws_check_count(r, rws_get_varint(r), min_size);
}

uint8_t rws_read_header(rws_reader* r);
SEXP rws_read_object(rws_reader* r);
SEXP rws_read_bindings(rws_reader* r, SEXP env);
void rws_read_end(rws_reader* r);

size_t rws_encode_palette(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest);
void rws_decode_palette(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

size_t rws_encode_double_dictionary(rws_writer* w, const uint8_t* data, size_t n, uint8_t* dest);
void rws_decode_double_dictionary(rws_reader* r, size_t bytes, size_t n, uint8_t* dest);

size_t rws_encode_scales(rws_writer* w, const uint8_t* data, size_t n, uint8_t* dest);
void rws_decode_scales(rws_reader* r, size_t bytes, size_t n, uint8_t* dest);
size_t rws_encode_xor64(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest);
void rws_decode_xor64(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

size_t rws_encode_delta(rws_writer* w, const uint8_t* data, size_t n, unsigned width, size_t best, uint8_t* dest);
void rws_decode_delta(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

bool rws_plan_grid(rws_writer* w, const uint8_t* data, size_t n, rws_packing* plan, bool* patch);
size_t rws_encode_patches(rws_writer* w, const uint8_t* data, size_t n, unsigned width,
                          const rws_packing* grid, uint8_t* dest);
void rws_decode_patches(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

size_t rws_encode_columns(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  uint8_t* dest,
  uint8_t* scratch
);
void rws_decode_columns(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);
unsigned rws_column_stat(unsigned method);

size_t rws_encode_derived(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest);
void rws_decode_derived(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

size_t rws_encode_ordered(rws_writer* w, const uint8_t* data, size_t n, uint8_t* dest, uint8_t* scratch);
size_t rws_encode_prediction(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  uint8_t* dest,
  uint8_t* scratch
);
void rws_decode_prediction(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

#endif /* RWS_INTERNAL_H */
