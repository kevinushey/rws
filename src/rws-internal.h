#ifndef RWS_INTERNAL_H
#define RWS_INTERNAL_H

#include <float.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <fenv.h>

/* What says how arithmetic on doubles rounds, and whether it flushes
   subnormals to zero. On x86-64 that is MXCSR, which not every C library
   puts back with the default environment of fenv.h. Long doubles have a
   rounding mode of their own there, which fesetround() sets as well. */
#if (defined(__SSE2__) || defined(_M_X64)) && !defined(_M_ARM64EC)
# include <emmintrin.h>
# define RWS_MXCSR 1
typedef struct rws_arithmetic {
  int rounding;
  unsigned int mxcsr;
} rws_arithmetic;
#else
typedef fenv_t rws_arithmetic;
#endif

/* ahead of rws.h, which rws-r.h has leave R's headers out */
#include "rws-compat.h"
#include "rws.h"
#include "rws-zstd.h"

/* Vector payloads are written as they sit in memory, and read back the same way. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
# error "rws does not support big-endian platforms"
#endif

/* These options can also discard signed zeros or assume that NA, NaN and
   infinities never occur, even outside the decimal filters. */
#if defined(__FAST_MATH__) || defined(_M_FP_FAST) || defined(__RECIPROCAL_MATH__) || \
    defined(__NO_SIGNED_ZEROS__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__)
# error "rws requires IEEE 754 arithmetic. Disable fast-math when compiling rws."
#endif

#include "rws-format.h"

/*
 * Doubles packed with a power of ten other than zero come back as they
 * were only if a division gives the same result on the machine that reads
 * them as on the one that wrote them: that is, if it is done in double
 * precision and by the rules of IEEE 754. Where it is not, such blocks are
 * neither written nor read.
 */
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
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

/*
 * A reader of blocks calls R_CheckUserInterrupt() each time this much has
 * gone through it. Leaving through an interrupt is leaving through an
 * error, as far as cleaning up goes. The call can also run a garbage
 * collection, so it is made only where one may happen. A writer looks for
 * an interrupt in another way, and at every block: see rws_writer_poll().
 */
#define RWS_INTERRUPT_BYTES ((size_t) 16 << 20)

/*
 * A reader compares a file with its digest before it allocates a vector of
 * more bytes than this, if the vector is also over four times the size of
 * the file. Reading the rest of the file once more then takes little time
 * next to filling the vector.
 */
#define RWS_LARGE_VECTOR ((size_t) 64 << 20)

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
  SEXP* keys RWS_OWNED RWS_HAS(capacity);
  uint32_t* ids RWS_POINTS_INTO(keys) RWS_HAS(capacity);
  size_t capacity; /* a power of two, or zero before the first insertion */
  size_t count;
  unsigned shift
    RWS_WHERE(shift < 64 && (capacity == 0 || capacity - 1 == (0xffffffffffffffffULL >> shift)));
} rws_table;

/* For a table indexed by the high bits of a 64-bit hash, shifting a
   word of all ones gives the last slot. Check the allocation too. */
static inline size_t rws_slot_capacity(unsigned shift, size_t size)
{
  if (shift >= 64 || (UINT64_MAX >> shift) >= SIZE_MAX / size)
    rws_no_memory("rws: cannot allocate a table");
  return (UINT64_MAX >> shift) + 1;
}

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
RWS_REQUIRES(table->capacity > 0) RWS_RETURNS_AT_MOST(table->capacity - 1)
static inline size_t rws_table_find(const rws_table* table, SEXP key)
{
  size_t mask = table->capacity - 1;
  size_t index = rws_table_index(table, key);
  RWS_BOUND(index <= mask);

  for (;;) {
    RWS_BOUND(index < table->capacity);
    SEXP stored = table->keys[index];
    if (stored == key || stored == NULL)
      return index;

    index = (index + 1) & mask;
  }
}

RWS_ENSURES(table->count == 0) void rws_table_free(rws_table* table);
RWS_ENSURES(table->capacity > 0 && table->count == 0) void rws_table_reset(rws_table* table, int bits);
RWS_ENSURES(table->capacity > 0) RWS_PRESERVES(table, count) void rws_table_grow(rws_table* table);
bool rws_table_get(const rws_table* table, SEXP key, uint32_t* value);

/* The slots from which a table is let fill further: 12 MiB of them. */
#define RWS_TABLE_LARGE ((size_t) 1 << 20)

/*
 * Find the value slot for 'key', adding the key if it is not present.
 * '*inserted' tells the caller whether the slot is new and needs a value.
 *
 * Here rather than in rws-table.c for write_strings(), where this is
 * most of what is done for a string that was written before.
 */
RWS_TAKES(inserted, 1) RWS_RETURNS(1)
static inline uint32_t* rws_table_insert(rws_table* table, SEXP key, bool* inserted)
{
  /* Growing before the lookup keeps the table at most 5/8 full, or 3/4 for
     a large one, so that rws_table_find() always reaches an empty slot.
     While a table grows, its old and new slots take 36 bytes for each old
     one, which for a large table is worth a few longer lookups to put off. */
  size_t eighths = table->capacity >= RWS_TABLE_LARGE ? 6 : 5;
  if (RWS_UNLIKELY(table->capacity == 0 || (table->count + 1) * 8 > table->capacity * eighths))
    rws_table_grow(table);
  RWS_BOUND(table->capacity > 0);

  /* The slot that is looked at first, on its own: a key that is in the
     table is mostly there, and is then found without going into a loop. */
  size_t index = rws_table_index(table, key);
  if (RWS_UNLIKELY(table->keys[index] != key))
    index = rws_table_find(table, key);

  RWS_BOUND(index < table->capacity);
  uint32_t* slot = &table->ids[index];
  *inserted = table->keys[index] == NULL;
  if (*inserted) {
    table->keys[index] = key;
    table->count++;
  }

  return slot;
}

/* ---- tables of values ---- */

/* Chosen when the library is initialized; see rws-compat.c. */
RWS_HIDDEN extern uint64_t rws_hash_seed;

/*
 * The slot that a lookup of 'key', a value from data, starts at in a
 * table of 2^(64 - shift) slots. The multiplication alone can be undone:
 * values made from its inverse would all start at one slot, and n of them
 * would take time quadratic in n to find (#555).
 */
static inline size_t rws_value_slot(uint64_t key, unsigned shift)
{
  return (size_t) (((key ^ rws_hash_seed) * UINT64_C(0x9e3779b97f4a7c15)) >> shift);
}

/* ---- block filters ---- */

RWS_TAKES(source, n) RWS_TAKES(dest, n)
void rws_shuffle(const uint8_t* restrict source, uint8_t* restrict dest, size_t n, unsigned width);
RWS_TAKES(source, n) RWS_TAKES(dest, n)
void rws_unshuffle(const uint8_t* restrict source, uint8_t* restrict dest, size_t n, unsigned width);

/* Only the developer benchmark and tests attach counters to a writer. */
#define RWS_DIAGNOSTICS(X) \
  X(metadata) \
  X(numeric) \
  X(character) \
  X(native) \
  X(raw) \
  X(mixed) \
  X(stored_bytes) \
  X(plain_bytes) \
  X(shuffled_bytes) \
  X(packed_bytes) \
  X(repacked_bytes) \
  X(palette_bytes) \
  X(float32_bytes) \
  X(delta_bytes) \
  X(patches_bytes) \
  X(predict_bytes) \
  X(column_bytes) \
  X(record_bytes) \
  X(stored_blocks) \
  X(plain_blocks) \
  X(shuffled_blocks) \
  X(packed_blocks) \
  X(repacked_blocks) \
  X(palette_blocks) \
  X(float32_blocks) \
  X(delta_blocks) \
  X(patches_blocks) \
  X(predict_blocks) \
  X(column_blocks) \
  X(record_blocks) \
  X(linear) \
  X(radix) \
  X(derived) \
  X(adjacent) \
  X(stride) \
  X(difference) \
  X(lookup) \
  X(first_order) \
  X(second_order) \
  X(pack_width) \
  X(pack_precision) \
  X(pack_exceptions) \
  X(pack_skipped) \
  X(pack_lost) \
  X(predict_lost) \
  X(predict_waited) \
  X(column_lost) \
  X(column_waited) \
  X(derived_lost) \
  X(derived_waited) \
  X(context_lost) \
  X(context_waited) \
  X(context_ruled_out) \
  X(shuffle_stopped) \
  X(palette_skipped) \
  X(palette_rows) \
  X(patch_width_skipped) \
  X(delta_scan_skipped) \
  X(delta_groups) \
  X(delta_codes_skipped) \
  X(decimal_plans) \
  X(dict_short) \
  X(dict_periodic) \
  X(dict_limit) \
  X(dict_single) \
  X(dict_cost) \
  X(dict_used) \
  X(dict_chunked) \
  X(dict_planned_rows) \
  X(dict_trial_rows) \
  X(dict_index_estimate) \
  X(dict_reference_estimate) \
  X(predict_key_rows) \
  X(column_key_rows) \
  X(lookup_rows_skipped) \
  X(sorted_rows) \
  X(numbered_rows) \
  X(qr_steps) \
  X(qr_products) \
  X(qr_lookups) \
  X(fit_effects) \
  X(fit_residuals) \
  X(fit_corrections) \
  X(glm_product) \
  X(glm_weights) \
  X(glm_fitted) \
  X(glm_residuals) \
  X(glm_corrections) \
  X(contexts) \
  X(context_steps) \
  X(context_differences) \
  X(dominant_bytes) \
  X(dominant_blocks) \
  X(rle_bytes) \
  X(rle_blocks)

#define RWS_STAT_INDEX(name) RWS_STAT_##name,
enum {
  RWS_DIAGNOSTICS(RWS_STAT_INDEX)
  RWS_STAT_COUNT
};
#undef RWS_STAT_INDEX

typedef struct rws_diagnostics {
  double values[RWS_STAT_COUNT];
  unsigned category RWS_AT_MOST(RWS_VALUE(RWS_STAT_COUNT) - 1);
  unsigned mask;
  size_t start;
  size_t plain_trials;
  size_t plain_skipped; /* see sample_loses() */
  size_t whole_trials;
  size_t difference_trials;
  size_t ordered_trials;
  size_t text_trials;
  size_t prefix_trials;
  size_t ordinary_trials; /* of blocks that can have a prefix */
  size_t matcher_starts;
  size_t decimal_conversions;
  size_t context_allowance;
  size_t context_samples; /* on which contexts were chosen */
  size_t transform_rows; /* in the samples that steps and differences are screened on */
  size_t transform_trials;
  size_t scale_trials;
  size_t aligned_trials;
  size_t measured_blocks; /* and not written */
} rws_diagnostics;

/* The number of bytes that 'count' elements of 'bits' bits each pack into. */
RWS_REQUIRES(count <= R_XLEN_T_MAX && bits <= 64)
RWS_ENSURES(result == (count * bits + 7) / 8) size_t rws_packed_size(size_t count, unsigned bits);

/* Check the compiled decoder once, before marking the library initialized. */
void rws_check_decimal_decoder(void);

/*
 * Work out how to pack 'n' bytes of elements, which are 32-bit integers if
 * 'width' is 4 and doubles if it is 8. Returns false if they cannot be
 * packed. 'wholes' is room for a 64-bit number for each double, and carries
 * what the plan worked out about them over to rws_pack().
 */
RWS_TAKES(data, n) RWS_TAKES(wholes, n / 8) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
bool rws_plan_outliers(const uint8_t* data, size_t n, const rws_packing* original,
                       rws_packing* packing, int64_t* wholes);
RWS_TAKES(data, n) RWS_TAKES(wholes, n / 8)
bool rws_pack_plan(const void* data, size_t n, unsigned width, rws_packing* packing, int64_t* wholes);

/* Pack elements as planned into 'dest'. 'codes' is room for a 32-bit number for each element. */
RWS_TAKES(data, n) RWS_TAKES(wholes, n / 8) RWS_TAKES(codes, n / width)
RWS_TAKES(dest, (n / width * packing->bits + 7) / 8) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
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
RWS_TAKES(dest, n) RWS_TAKES(codes, n / width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_TAKES(source, (n / width * packing->bits + 7) / 8 + RWS_PACK_SLACK) RWS_REQUIRES(packing->bits <= 32)
void rws_unpack(
  const uint8_t* restrict source,
  size_t n,
  unsigned width,
  const rws_packing* packing,
  uint32_t* restrict codes,
  uint8_t* restrict dest
);

/* ---- wrappers: see rws-wrappers.c ---- */

/* A wrapper is a list of these. */
#define RWS_WRAPPER_PACKAGE 0
#define RWS_WRAPPER_WRAP 1
#define RWS_WRAPPER_UNWRAP 2

/* A wrap method can set options or load a namespace. */
SEXP rws_user_wrappers(void);
SEXP rws_loaded_namespaces(void);

/* Keep 'previous' in order, then add wrappers for new classes from the
   option, the loaded namespaces and the built-ins. */
SEXP rws_collect_wrappers(SEXP previous, SEXP user, SEXP namespaces);

/* Look up unwrap in the source recorded in the file. */
SEXP rws_find_unwrap(SEXP class, SEXP package);

/* A method takes one value. A call or a symbol is data too. */
static inline SEXP rws_call_method(SEXP method, SEXP value)
{
  SEXP quoted = PROTECT(Rf_lang2(Rf_install("quote"), value));
  SEXP call = PROTECT(Rf_lang2(method, quoted));
  SEXP result = Rf_eval(call, R_BaseEnv);
  UNPROTECT(2);
  return result;
}

typedef struct rws_payload {
  const void* data RWS_POINTS_INTO(snapshot) RWS_HAS(size);
  uint8_t* snapshot RWS_OWNED RWS_HAS(size); /* owned until eviction */
  size_t size;
  uint64_t hash;
  uint8_t kind;
  unsigned lender; /* reader only: as in rws_source */
  uint32_t rows; /* writer only, zero unless eligible for a transpose */
} rws_payload;

typedef struct rws_payloads {
  bool enabled;
  bool sampled; /* compare nine words of each payload, and one candidate in full */
  bool transposes_only; /* reader can skip non-matrix snapshots */
  size_t used;
  unsigned count RWS_AT_MOST(RWS_PAYLOAD_SLOTS);
  unsigned next RWS_AT_MOST(RWS_PAYLOAD_SLOTS - 1);
  unsigned pending; /* newest entries still borrowed, including skipped slots */
  rws_payload* slots RWS_OWNED RWS_HAS(RWS_PAYLOAD_SLOTS);
} rws_payloads;

static inline bool rws_tracks_payload(const rws_payloads* cache, size_t size)
{
  return cache->enabled && size >= RWS_PAYLOAD_MIN && size <= RWS_PAYLOAD_BUDGET;
}

/* A bounded history of numeric columns and ordinary dictionary indices.
   A writer can borrow numeric bytes until the next callback, and a reader
   until it gives something it has read to other code: see rws_histories.
   A key has the elements that its codes are made from, for one block at a
   time, or once it cannot stay in its vector the codes themselves.
   Dictionary indices are in no vector: a key of those has the copy that
   the context keys keep of them, or else codes from the start. */
typedef struct rws_keys {
  uint16_t* values RWS_OWNED RWS_HAS(kept); /* codes of the rows kept, or NULL while 'source' is set */
  size_t rows;
  size_t length RWS_AT_MOST(SIZE_MAX / 16); /* the elements of the vector, also where 'rows' is still zero */
  size_t kept RWS_AT_MOST(length); /* the first rows that blocks can name: see RWS_KEY_EXTRA_BYTES */
  RWS_GHOST(size_t source_room;)
  const uint8_t* source RWS_POINTS_INTO(shared) RWS_HAS(source_room); /* the elements, or NULL */
  void* shared RWS_OWNED; /* the copy of a dictionary's indices that 'source' is, or NULL */
  unsigned width RWS_WHERE(source == 0 || width == 4 || width == 8)
    RWS_WHERE(length * width <= source_room);
  unsigned lender; /* reader only: as in rws_source */
} rws_keys;

typedef struct rws_key_history {
  rws_keys keys[RWS_KEY_COLUMNS];
  bool sampled; /* writer only; readers retain the full history */
  uint16_t* codes RWS_OWNED RWS_HAS(3 * (RWS_BLOCK_SIZE / 4)); /* of the block being coded, for each key it can name */
} rws_key_history;

void rws_forget_keys(rws_key_history* history);

typedef struct rws_columns rws_columns;
size_t* rws_oldest_column_rows(rws_columns* columns);
unsigned rws_column_lender(const rws_columns* columns, unsigned j, const void** data);
void rws_free_columns(rws_columns* columns);

/* A source in a bounded history. Names are writer-only hints, never
   object references. */
typedef struct rws_source {
  const uint8_t* data RWS_POINTS_INTO(copy) RWS_HAS(bytes);
  uint8_t* copy RWS_OWNED RWS_HAS(bytes); /* owned until eviction; NULL while 'data' is borrowed */
  unsigned lender; /* reader only: one more than where 'lenders' holds the vector 'data' is in, or zero */
  size_t rows;
  size_t bytes;  /* kept of the key, and copied with it */
  size_t plain RWS_AT_MOST(bytes); /* what a reader keeps of it in a file without RWS_VERSION_LONG_KEYS */
  size_t charge; /* counted against the history's budget, at most all of it */
  unsigned width RWS_WHERE(width == 4 || width == 8);
  uintptr_t name;
  size_t age; /* when it was stored, counting both histories */
  bool pinned;  /* kept until the list in pin_scope ends */
  uint32_t matrix_rows; /* writer only: the rows of a matrix that can supply a selection or a product, or zero */
  bool planned; /* writer only, a source of the current map */
  size_t column; /* writer only, the index of the planned column */
} rws_source;

#define RWS_MAP_REUSE 0

/* The most fits whose coefficients a writer tries predictions with. */
#define RWS_PREDICTION_FITS 16

typedef struct rws_row_map {
  uint32_t* index RWS_OWNED RWS_HAS(rows) RWS_ELEMENTS_BELOW(source_rows);
  size_t rows RWS_AT_MOST(R_XLEN_T_MAX);
  size_t source_rows;
  size_t cost; /* writer only, zero before the first measurement */
  unsigned mode;
  unsigned later; /* writer only: see rws_map_is_paid() */
  const SEXP* items; /* writer only, the columns of the table */
} rws_row_map;

typedef struct rws_derived {
  rws_source keys[RWS_EXTENDED_KEYS];
  size_t used;
  unsigned kept RWS_AT_MOST(RWS_EXTENDED_KEYS);    /* all keys for matrices and predictions */
  unsigned count RWS_AT_MOST(RWS_DERIVED_KEYS);   /* prefix available to older predictors */
  rws_row_map map;
  rws_source sources[RWS_ROW_KEYS]; /* whole numeric columns */
  size_t sources_used;
  unsigned sources_kept RWS_AT_MOST(RWS_ROW_KEYS);
  rws_source mapped[RWS_MAPPED_KEYS]; /* columns written through a row map */
  size_t mapped_used;
  unsigned mapped_kept RWS_AT_MOST(RWS_MAPPED_KEYS);
  rws_source strings[RWS_STRING_KEYS]; /* character vectors, as pointers to their strings */
  size_t strings_used;
  unsigned strings_kept RWS_AT_MOST(RWS_STRING_KEYS);
  size_t stored; /* the age of the next key */
  const void* pin_scope; /* the rws_filling of the list holding the pin */
} rws_derived;
void rws_free_derived(rws_derived* cache);
void rws_end_pins(rws_derived* h, const void* scope);

typedef struct rws_masks rws_masks;
typedef struct rws_mask {
  size_t rows RWS_AT_MOST(RWS_MASK_MAX_ROWS);
  size_t dense RWS_WHERE(rows == 0 || dense <= rows);
  size_t runs;
  uint64_t* bits RWS_OWNED RWS_HAS((rows + 63) / 64); /* the first of 64 rows is the lowest bit of a word */
} rws_mask;
void rws_free_masks(rws_masks* masks);

/* The history of context keys and the model of rws-contexts.c. */
typedef struct rws_contexts rws_contexts;
void rws_free_contexts(rws_contexts* contexts);

/*
 * Free the arrays of a writer's trials that are past RWS_WORK_KEEP bytes,
 * as rws_writer_trim_work() does the working space. For write_list() once
 * the columns of a table are written: every column's trial numbers its
 * rows in the same arrays, so they stay from one column to the next, and
 * no trial of a table holds them across the write of another. The arrays
 * of the longest table would otherwise be held until the writer closes,
 * beside whatever the fits and matrices after it take (#750).
 */
void rws_trim_contexts(rws_contexts* contexts);

/* For tests: the bytes that rws_trim_contexts() and the trials themselves
   gave back of those arrays, what is still held of them, by a reader too,
   and whether the trials still have the counts of a sample. */
RWS_TAKES(held, 1) RWS_TAKES(released, 1) RWS_TAKES(counts, 1)
void rws_context_space(const rws_contexts* contexts, size_t* released, size_t* held, bool* counts);

typedef struct rws_column_dictionary {
  uint8_t* values RWS_OWNED RWS_HAS(count * width);
  size_t count RWS_AT_MOST(RWS_MATRIX_MAX_ROWS);
  unsigned width RWS_WHERE(width == 4 || width == 8 || (width == 0 && count == 0));
} rws_column_dictionary;

/* Each cache retains its own slot numbering, precision and bounds.
   Writers enable potential predictors by policy. Readers need only
   the histories named by the stream header.

   A history compares later literals with the bytes of earlier ones. A
   writer leaves them in their vectors, which what it writes keeps alive,
   until rws_writer_before_callback() copies those still in a history:
   only a callback can change or release a vector. It converts a double
   column key once a block is coded with it.

   A reader leaves payloads and keys in the vectors it has made. It
   converts double column and context keys once they are used. Neither
   converts more of a prediction key than a block at a time until then. A
   reader holds each vector in 'lenders' while a history points into
   it. Some would otherwise be collected early. Nothing else can change
   such a vector before the reader gives something it has read to other
   code: see before_handover() in rws-read.c.

   The payloads, the keys of derived columns and of row maps, the context
   keys of integers and logicals, and the column keys that are all of an
   integer vector are the bytes of a vector as they are, so those of them
   that have the same vector share the copy that is made of it then: see
   rws_copy_lent(). The indices of a string dictionary are in no vector.
   The context keys copy them as they come, and the prediction and column
   keys share that copy: see rws_remember_dictionary_indices(). */
#define RWS_LENDERS (RWS_PAYLOAD_SLOTS + RWS_EXTENDED_KEYS + RWS_ROW_KEYS + RWS_MAPPED_KEYS + \
                     RWS_STRING_KEYS + RWS_KEY_COLUMNS + RWS_COLUMN_KEYS + RWS_CONTEXT_KEYS)

/* A copy that histories can share, and the bytes it was made of. */
typedef struct rws_shared_copy {
  const void* lent RWS_ADDRESS_ONLY;
  size_t bytes;
  void* copy RWS_HAS(bytes);
} rws_shared_copy;

/* The most copies that one pass over the histories makes with
   rws_copy_lent(). */
#define RWS_SHARED_COPIES (RWS_PAYLOAD_SLOTS + RWS_EXTENDED_KEYS + RWS_ROW_KEYS + RWS_MAPPED_KEYS + \
                           RWS_STRING_KEYS + RWS_COLUMN_KEYS + RWS_CONTEXT_KEYS)

typedef struct rws_histories {
  rws_diagnostics* stats; /* writer only, or NULL */
  bool borrow;   /* writer only */
  SEXP lenders RWS_PLAIN; /* reader only: a list, or NULL once it copies each key as it reads it */
  size_t copied; /* bytes copied for payloads, shorter repeats, and derived, column and context keys */
  rws_shared_copy* shared RWS_OWNED RWS_HAS(RWS_SHARED_COPIES); /* the copies made since rws_share_copies() */
  unsigned n_shared RWS_AT_MOST(RWS_SHARED_COPIES);
  bool sharing; /* between rws_share_copies() and rws_copies_made() */
  rws_payloads payloads;
  rws_column_dictionary dictionaries[RWS_DICTIONARY_SLOTS];
  unsigned next_dictionary RWS_AT_MOST(RWS_DICTIONARY_SLOTS - 1);
  rws_key_history lookup;
  rws_columns* columns RWS_OWNED;
  rws_derived* derived RWS_OWNED;
  rws_masks* masks RWS_OWNED;
  rws_contexts* contexts RWS_OWNED;
  bool context_keys; /* keep the history of context keys */
  bool predict;
  bool transform;
  bool derive;
  bool extended_keys; /* retain the longer prefix for matrices and predictions */
  bool row_maps; /* whole numeric columns for row maps */
  bool string_rows; /* keep the character vectors that row maps select from */
  bool long_keys; /* a derived key keeps all that it counts: RWS_VERSION_LONG_KEYS */
} rws_histories;

/* The keys of 'rows' elements that a derived block of all of them can
   name, newest first, in 'found', which has room for
   RWS_DERIVED_CANDIDATES. Returns how many. */
#define RWS_DERIVED_CANDIDATES (RWS_DERIVED_KEYS + RWS_MAPPED_KEYS)

/* Whether a block that names 'key' names a column written through a row
   map, which needs RWS_VERSION_MAPPED_KEYS. */
static inline bool rws_names_mapped(unsigned key)
{
  return key >= RWS_MAPPED_FIRST && key < RWS_MAPPED_FIRST + RWS_MAPPED_KEYS;
}

RWS_TAKES(found, RWS_DERIVED_CANDIDATES) RWS_RETURNS_AT_MOST(RWS_DERIVED_CANDIDATES)
unsigned rws_derived_keys(const rws_histories* histories, size_t rows, unsigned* found);
/* The key that a block names 'key', if it has and keeps 'rows' elements,
   or NULL. */
const rws_source* rws_derived_key(const rws_histories* histories, uint64_t key, size_t rows);

/* 'vector' is what a reader has 'data' in, and NULL for a writer. */
RWS_TAKES(data, rows * width) RWS_REQUIRES(width == 4 || width == 8)
void rws_cache_derived(
  rws_histories* histories, const void* data, size_t rows, unsigned width, uintptr_t name, SEXP vector
);
RWS_TAKES(data, rows * width) RWS_REQUIRES(width == 4 || width == 8)
void rws_cache_mapped(rws_histories* histories, const void* data, size_t rows, unsigned width, SEXP vector);
RWS_TAKES(strings, rows)
void rws_cache_strings(rws_histories* histories, const SEXP* strings, size_t rows, uintptr_t name, SEXP vector);
void rws_snapshot_derived(rws_histories* histories);
void rws_hold_lender(rws_histories* histories, unsigned* lender, SEXP vector);
void rws_release_lender(rws_histories* histories, unsigned* lender);

/*
 * A history's copy of bytes that it has left in a vector so far. It is the
 * history's until rws_drop_copy(), and nothing writes to it.
 *
 * Between rws_share_copies() and rws_copies_made() the vectors stay as
 * they are: a writer is about to run a callback, and a reader to hand
 * over what it has read. Histories that ask for the same bytes in between,
 * or for the first of them, get one copy, which is freed when the last of
 * them drops it.
 */
void rws_share_copies(rws_histories* histories);
void rws_copies_made(rws_histories* histories);
RWS_TAKES(lent, bytes) RWS_RETURNS(bytes)
RWS_GIVES void* rws_copy_lent(rws_histories* histories, const void* lent, size_t bytes);
/* Room for 'bytes' that a history fills in itself, to drop the same way. */
RWS_GIVES RWS_RETURNS(bytes) void* rws_own_copy(size_t bytes);
/* Another holder of a copy. Returns the copy. */
RWS_GIVES RWS_RETURNS_GIVEN(copy) void* rws_hold_copy(void* copy);
void rws_drop_copy(void* copy);
/* The same for a copy of all of a vector, which a predictor key can share
   while it refers to less: once the row map source and the context key
   that hold all of it have left, the key keeps no more than that. */
void rws_drop_whole_copy(rws_histories* histories, void* copy);
/* The copy with only its first 'bytes', which may be elsewhere, once the
   history that asks is the last to hold it. A history that shared a longer
   copy than it refers to gives up the rest this way. */
RWS_TAKES(copy, bytes) RWS_RETURNS(bytes)
RWS_GIVES void* rws_shrink_copy(void* copy, size_t bytes);
/* The bytes that a copy takes, and zero for none. */
size_t rws_copy_bytes(const void* copy);

RWS_TAKES(data, rows * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_LENDS_TO(histories) void rws_remember_keys(
  rws_histories* histories,
  const void* data,
  size_t rows,
  unsigned width,
  SEXP vector
);
/* 'copy' is where the context keys have the same indices, or NULL if they
   keep none of them. */
RWS_TAKES(data, count * 4) RWS_TAKES(copy, rows * 4)
void rws_remember_indices(
  rws_histories* histories,
  const void* data,
  void* copy,
  size_t rows,
  size_t start,
  size_t count
);
/* The context keys let go of 'copy'. A prediction key that shares it makes
   codes of its own, which take half of what the copy does. */
void rws_unshare_indices(rws_histories* histories, const void* copy);
void rws_snapshot_keys(rws_histories* histories);
RWS_TAKES(data, count * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows <= SIZE_MAX / 16) RWS_REQUIRES(start + count <= rows)
RWS_REQUIRES(vector == NULL || count == rows) RWS_REQUIRES(!stays || count == rows)
void rws_cache_column(
  rws_histories* histories,
  const void* data,
  size_t rows,
  size_t start,
  size_t count,
  unsigned width,
  bool stays,
  SEXP vector
);
/* The same for 'count' indices of a dictionary from 'start', which the
   context keys have in 'copy'. */
RWS_TAKES(copy, rows * 4)
void rws_share_column(rws_histories* histories, void* copy, size_t rows, size_t start, size_t count);
void rws_snapshot_columns(rws_histories* histories);
bool rws_evicts_planned(const rws_histories* histories, size_t rows, unsigned width);
size_t rws_evicted_columns(const rws_histories* histories, size_t rows, unsigned width);

/* Dictionary indices advance the histories one block at a time. */
#define RWS_INDEX_PIECE (RWS_BLOCK_SIZE / sizeof(uint32_t))
void rws_remember_dictionary_indices(
  rws_histories* histories,
  const void* indices,
  size_t rows,
  size_t start,
  size_t count
);
RWS_TAKES(data, size) void rws_remember_literal(
  rws_histories* histories,
  uint8_t tag,
  const void* data,
  size_t size,
  uint64_t hash,
  uint32_t matrix_rows,
  uintptr_t name,
  SEXP vector
);
RWS_TAKES(data, size)
void rws_remember_reference(rws_histories* histories, uint8_t kind, const void* data, size_t size, SEXP vector);
RWS_LENDS_TO(histories) void rws_remember_context(
  rws_histories* histories,
  uint8_t kind,
  const void* data,
  size_t n,
  bool stays,
  SEXP vector
);
unsigned rws_context_lender(const rws_contexts* h, unsigned i, const void** data);
void rws_snapshot_contexts(rws_histories* histories);
/* Returns the copy that the key has of all 'n' indices, of which those
   from 'start' + 'count' on are still to come, or NULL if it keeps none. */
void* rws_remember_context_indices(rws_histories* histories, const void* indices, size_t n, size_t start, size_t count);
void rws_snapshot_payloads(rws_histories* histories);
void rws_free_histories(rws_histories* histories);

/* How an atomic vector's elements are stored. These names are internal,
   independent of the marker values in the stream. */
typedef enum rws_layout {
  RWS_LAYOUT_LITERAL,
  RWS_LAYOUT_REFERENCE,
  RWS_LAYOUT_TRANSPOSE,
  RWS_LAYOUT_MATRIX,
  RWS_LAYOUT_WIDE,
  RWS_LAYOUT_SELECTION,
  RWS_LAYOUT_ROW_MAP,
  RWS_LAYOUT_MASK,
  RWS_LAYOUT_CONTEXT,
  RWS_LAYOUT_QR,
  RWS_LAYOUT_FIT,
  RWS_LAYOUT_GLM,
  RWS_LAYOUT_PRODUCT,
  RWS_LAYOUT_PREDICTION
} rws_layout;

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

/* What 'fn' returns, or the condition if an error ends it. */
RWS_TAKES(failed, 1)
SEXP rws_try(SEXP (*fn)(void*), void* data, bool* failed);

/*
 * One object that a wrapper fails for does not cost a workspace the rest
 * of its variables. Such an object is written as it is, or read as what
 * its wrapper made of it, and added to 'failures', a pairlist after a cell
 * of its own. The caller warns of each once the file or the variables are
 * in place, since options(warn = 2) makes errors of warnings.
 *
 * Returns the note that it made: the variable, the class and the message.
 */
SEXP rws_note_failure(SEXP failures, const char* variable, SEXP class, SEXP condition);

/* Write one object, to memory if 'path' is NULL. With 'retry', a compressed
   write to a file that C cannot allocate memory for is made again without
   compression, with a warning. */
SEXP rws_write_to(
  SEXP object,
  const char* path,
  rws_compression compression,
  bool retry,
  unsigned flags,
  int* committed
);

/* Write the bindings of 'env', to a file. With 'force', the promises among
   them are evaluated first, with a warning for each that fails. */
void rws_save_to(
  SEXP env,
  const char* path,
  rws_compression compression,
  bool retry,
  bool force,
  unsigned flags,
  int* committed
);

/* Data that a writer to memory has left where it is. It belongs after the
   first 'offset' bytes of what the writer holds itself: its buffer, or the
   blocks it has written. */
typedef struct rws_borrowed {
  size_t offset;
  const void* data RWS_HAS(n);
  size_t n;
} rws_borrowed;

/* Room for text to be moved once in several blocks. */
#define RWS_TEXT_HISTORY_SIZE (2 * RWS_PREFIX_SIZE)

/* The most recent 2 MiB of a run of unfiltered blocks, owned
   independently of the buffers used for direct reads and reassembly.
   rws_read_block_data() has what ends a run. */
typedef struct rws_prefix {
  uint8_t* bytes RWS_OWNED RWS_HAS(RWS_TEXT_HISTORY_SIZE); /* a ring */
  size_t size RWS_AT_MOST(RWS_PREFIX_SIZE); /* how many of them are kept */
  size_t next RWS_AT_MOST(RWS_TEXT_HISTORY_SIZE); /* where the bytes after them go */
} rws_prefix;

RWS_REQUIRES(n <= prefix->size) RWS_RETURNS(n) const uint8_t* rws_prefix_suffix(rws_prefix* prefix, size_t n);
RWS_REQUIRES(n <= RWS_TEXT_HISTORY_SIZE) RWS_TAKES(data, n)
void rws_keep_prefix(rws_prefix* prefix, const uint8_t* data, size_t n);

/* What a reader's rws_prefix will hold, as the writer keeps it: in one
   piece, so that its tables of the text stay good from block to block. */
typedef struct rws_text_history {
  uint8_t* bytes RWS_OWNED RWS_HAS(RWS_TEXT_HISTORY_SIZE); /* RWS_TEXT_HISTORY_SIZE of them */
  size_t end RWS_AT_MOST(RWS_TEXT_HISTORY_SIZE);     /* the text ends here, */
  /* rws_keep_text() adds a block to the size before it cuts it down */
  size_t size RWS_AT_MOST(RWS_PREFIX_SIZE + RWS_BLOCK_SIZE) RWS_WHERE(size <= end);    /* and is this long, at most RWS_PREFIX_SIZE */
  rws_zstd_matcher* matcher RWS_OWNED;

  /* The last block that was encoded both with a prefix and without: see
     rws_text_compared(). */
  size_t compared;      /* its size, or zero if there is none */
  size_t compared_size; /* that of its prefix encoding if that won, or else
                           of its ordinary one */
  unsigned losses;      /* how many in a row did better without a prefix */
  size_t passed;        /* the bytes of text since */

  /* What repeats_text() has seen of the text, up to 'marked'. */
  uint32_t* marks RWS_OWNED RWS_HAS(1 << 17); /* 1 << MARK_BITS of them: see rws-text.c */
  size_t marked RWS_AT_MOST(RWS_TEXT_HISTORY_SIZE);
} rws_text_history;

RWS_REQUIRES(n <= RWS_BLOCK_SIZE) RWS_TAKES(data, n)
void rws_keep_text(rws_text_history* text, const uint8_t* data, size_t n);
void rws_forget_win(rws_text_history* text);
void rws_end_text(rws_text_history* text);
bool rws_text_goes_on(const rws_text_history* text);
bool rws_text_matches_as_before(const rws_text_history* text, size_t n, size_t size);
RWS_REQUIRES(n >= RWS_PREFIX_MIN_SIZE && n <= text->end && length <= text->end - n)
bool rws_text_may_match(rws_text_history* text, size_t length, size_t n, size_t ordinary);
void rws_text_compared(rws_text_history* text, size_t n, size_t size, bool won);
RWS_RETURNS_AT_MOST(capacity)
size_t rws_match_text(rws_text_history* text, size_t length, size_t n, uint8_t* dest, size_t capacity);
void rws_free_text(rws_text_history* text);

/* Resolved once, before the first block. Restrictions on a particular
   candidate belong to its trial and leave this policy unchanged. */
typedef struct rws_compression_policy {
  rws_compression mode;
  bool try_palette;
  bool try_scales;
  bool try_float32;
  rws_search try_float32_strides;
  bool try_float32_lattice;
  rws_search try_delta;
  bool try_patches;
  bool try_dominant;
  bool try_rle;
  bool try_grid;
  bool try_hex;
  bool try_string_planes;
  bool try_chunks;
  bool try_string_deltas;
  rws_search try_aligned;
  rws_search try_predict;
  bool try_ordered;
  bool try_decimal_prediction;
  rws_search try_matrix_rows;
  bool try_shared_dictionaries;
  bool try_qr;
  bool try_qr_lookups;
  bool try_fit;
  bool try_glm;
  bool try_masks;
  bool try_linear;
  bool try_radix;
  bool try_derived;
  bool try_missing_terms;
  bool try_changes;
  bool try_logarithms;
  bool try_row_maps;
  bool try_string_rows;
  bool try_selections;
  bool try_products;
  bool try_predictions;
  bool try_contexts;
  bool try_context_steps;
  bool try_column_order;
  bool try_timestamps;
  bool try_dates;
  bool try_digits;
  bool try_partitions;
  bool text_zstd;   /* compare level 6 on text and metadata */
  rws_search plain_frames; /* compare an unshuffled frame; see try_unshuffled() */
  rws_search try_records;
  bool try_adjacent;
  bool try_prefix;
  rws_search try_payloads;
  bool try_transpose;
} rws_compression_policy;

rws_compression_policy rws_policy_for(rws_compression mode);

/* While measuring one column against its dictionary, each index names
   exactly one bit pattern. Keep its short decimal in the sort's scratch. */
typedef struct rws_decimal {
  int32_t digits;
  uint8_t scale; /* one plus the scale or exception code, zero until tried */
} rws_decimal;

typedef struct rws_decimals {
  const uint8_t* data RWS_ADDRESS_ONLY;
  const int* index;
  rws_decimal* values;
  rws_diagnostics* stats;
} rws_decimals;

/* Scratch shared by successive candidates. No predictor history lives here. */
typedef struct rws_block_workspace {
  /* Three blocks, each preceded by room for a header. The last two
     each have 'frame_extra' more bytes for a full Zstandard frame. */
  uint8_t* work RWS_OWNED RWS_HAS(3 * (RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX) + 2 * frame_extra);
  uint8_t* first RWS_POINTS_INTO(work) RWS_HAS(RWS_BLOCK_SIZE);
  uint8_t* second RWS_POINTS_INTO(work) RWS_HAS(RWS_BLOCK_SIZE + frame_extra);
  uint8_t* third RWS_POINTS_INTO(work) RWS_HAS(RWS_BLOCK_SIZE + frame_extra);
  size_t frame_extra;
  uint32_t* codes RWS_OWNED RWS_HAS(RWS_BLOCK_SIZE / 4); /* for rws_pack() */
  int64_t* wholes RWS_OWNED RWS_HAS(RWS_BLOCK_SIZE / 8); /* for rws_pack_plan() */
  rws_zstd_encoder* encoder RWS_OWNED;
  uint8_t* split RWS_OWNED RWS_HAS(2 * (RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX));
  rws_decimals decimals;
} rws_block_workspace;

/* Distances between neighbours along the later dimensions of an array,
   for float32 differences; see rws_encode_float32(). Each is at least
   twice the one before, from 2 to below a block's 2^15 doubles, so a
   block holds at most 14. */
#define RWS_FLOAT32_MAX_STRIDES 14
typedef struct rws_float32_strides {
  uint32_t strides[RWS_FLOAT32_MAX_STRIDES];
  unsigned count RWS_AT_MOST(RWS_FLOAT32_MAX_STRIDES);
} rws_float32_strides;

/* Tables recycled along the double vector being written or read: element
   i uses entry (i / step) % entries of each; see rws-derived.c. */
typedef struct rws_recycled {
  const double* subtract RWS_HAS(entries); /* NULL without one */
  const double* divide RWS_HAS(entries);
  size_t step;
  size_t entries; /* zero without tables */
  unsigned key;   /* writer only: the one-based derived key they were found for */
  size_t cost;    /* writer only: the bytes they take ahead of the vector */
} rws_recycled;

/* The most dimensions of an array that a recycled table is looked for
   along. */
#define RWS_RECYCLED_EXTENTS 4

/* The logarithms that a vector being written was found to be. Zeroed
   without any. */
typedef struct rws_log_plan {
  unsigned key;      /* the one-based derived key they are of */
  unsigned function; /* RWS_LOG_*, or zero for differences of natural logarithms */
  uint16_t lag;      /* rows between the two terms of a difference */
  uint32_t rows;     /* as a block of differences stores it: see rws-derived.c */
} rws_log_plan;

/* What a writer knows of an array besides its elements. */
typedef struct rws_array {
  size_t extents[RWS_RECYCLED_EXTENTS];
  unsigned n_extents RWS_AT_MOST(RWS_RECYCLED_EXTENTS);
  const double* center; /* what scale() says it subtracted from each column, or NULL */
  const double* scale;  /* and divided each by */
} rws_array;

/* Savings on the blocks measured against a column's context coding. */
typedef struct rws_sample_savings {
  size_t bytes;
  /* What float32 lattices took off the blocks that would have been
     written without them: see margin_over() in rws-contexts.c. */
  size_t lattice;
} rws_sample_savings;

/* How one trial has gone on the blocks of a vector, or on the vectors of one
   length: see rws_trial_due() in rws-compress.c. */
typedef struct rws_backoff {
  unsigned lost; /* blocks in a row that the trial compressed and lost */
  unsigned wait; /* blocks to pass over before the next is tried */
} rws_backoff;

/* Active only while encoding one payload. A dictionary can advance
   the histories between blocks. Each trial sees fixed key positions. */
typedef struct rws_prediction {
  size_t key_rows;
  rws_sample_savings* sample_savings;
  size_t column_rows;
  size_t derived_rows;
  rws_backoff predict_backoff;
  rws_backoff column_backoff;
  rws_backoff derived_backoff;
  size_t start;
  bool lookup_tried;
  uint8_t lookup[3]; /* one-based indices, zero for unused keys */
  rws_float32_strides float32; /* of the array being written as it is */
  rws_recycled recycled;
  rws_log_plan logarithms;
} rws_prediction;

/* Keys added to a writer's tables since the last callback, and the vectors
   that hold those added before it; see rws_writer_track(). */
typedef struct rws_pins {
  SEXP* added RWS_OWNED RWS_HAS(capacity);
  size_t n_added RWS_AT_MOST(capacity);
  size_t capacity;
  SEXP held;   /* a cell that R preserves, whose CDR lists the vectors, newest first */
  size_t used; /* of the newest vector */
} rws_pins;

/* The same for strings, whose ids are in the order they were added. The
   list of new ones is only a shortcut: once it is longer than is worth its
   memory it is given up, and the next callback finds them in the table. */
typedef struct rws_string_pins {
  rws_pins pins;
  uint32_t first; /* the first id given out since the last callback */
  bool overflowed;
} rws_string_pins;

/* A list whose elements are being read or written, on a stack of those;
   see wrap_data() and list_in_progress(). */
typedef struct rws_filling {
  SEXP list RWS_PLAIN;
  struct rws_filling* previous;
  bool ids; /* writer: its elements from here on get ids; see elements_repeated() */
  R_xlen_t written; /* writer: the elements before this one are written, if the list is written in order */
  SEXP names RWS_PLAIN; /* writer: protected column names of the table that owns the elements */
} rws_filling;

/* The blocks of the literal being laid out as rws_payload_cost() last made
   them all, for the literal layout to write rather than make again. Blocks
   left as they are stay in the vector, in 'spans'. */
typedef struct rws_measured {
  const void* data RWS_ADDRESS_ONLY; /* the literal, or NULL outside of write_literal() */
  size_t n;
  unsigned width;
  bool recording;
  bool complete;
  bool unfiltered;           /* whether any block has no filter */
  rws_features versions;     /* what the blocks need of a reader */
  rws_prediction prediction; /* what the blocks were made with */
  uint8_t* bytes RWS_OWNED RWS_HAS(capacity);
  size_t size RWS_AT_MOST(capacity);
  size_t capacity;
  rws_borrowed* spans RWS_OWNED RWS_HAS(span_capacity);
  size_t n_spans RWS_AT_MOST(span_capacity);
  size_t span_capacity;
  size_t replayed; /* for tests: the bytes of vectors written this way */
  size_t limit;    /* for tests: how many bytes to keep, or 0 for as many as ever */
} rws_measured;

/* The blocks of a layout that is made of several vectors, as they were last
   measured, to write rather than make again: the rows of a wide matrix, the
   index and the columns of a row dictionary, or the values that a missing
   mask leaves, which are kept as a matrix of no rows. A part is gathered
   into a buffer that the next one takes, so its blocks are kept whole: none
   of their bytes stay in the vector. The blocks of its literal are kept
   meanwhile, and only one of the two is written, so the blocks kept can be
   those of the last rows alone: see rws_doubt_parts(). */
typedef struct rws_measured_parts {
  rws_measured part;     /* the blocks of the part being measured */
  const void* data RWS_ADDRESS_ONLY; /* the matrix, or NULL if no blocks of it are kept to its end */
  size_t n;
  size_t rows;
  size_t start;          /* the blocks are of the parts from this byte of them on */
  bool unfiltered;
  rws_features versions;
  uint8_t* bytes RWS_OWNED RWS_HAS(capacity);
  size_t size RWS_AT_MOST(capacity);
  size_t capacity;
  size_t replayed; /* for tests: the bytes of matrices written this way */
  size_t most;     /* for tests: the most bytes of blocks kept at a time */
} rws_measured_parts;

/* An object that the writer is in the middle of, or has read and is about
   to write; see hold_in_progress(). */
typedef struct rws_in_progress {
  SEXP object;
  bool held; /* in 'pinned_objects' */
  struct rws_in_progress* outer;
} rws_in_progress;

/* The elements of a list that the effects and the residuals of a fit are
   replayed from; see rws-qr.c. */
enum {
  RWS_FIT_QR,
  RWS_FIT_AUX,
  RWS_FIT_RESPONSE,
  RWS_FIT_WEIGHTS,
  RWS_FIT_OFFSETS,
  RWS_FIT_PARTS
};

/* Where an element is from a list: 'depth' positions, the first in that
   list and each later one in the list that the one before it led to. */
typedef struct rws_fit_place {
  uint8_t depth RWS_AT_MOST(RWS_FIT_DEPTH);
  uint32_t at[RWS_FIT_DEPTH];
} rws_fit_place;

/* A list that holds a fit, while its elements are written. */
typedef struct rws_fit {
  SEXP list RWS_PLAIN;
  SEXP parts[RWS_FIT_PARTS] RWS_PLAIN; /* vectors; NULL for weights or an offset that the fit has none of */
  SEXP elements[RWS_FIT_PARTS]; /* the elements that have them: the same, or wrappers of them */
  SEXP ways[RWS_FIT_PARTS];     /* the list that has the element, if that is not the fit */
  rws_fit_place places[RWS_FIT_PARTS];
  SEXP effects RWS_PLAIN; /* the elements to write as replays, or NULL */
  SEXP residuals RWS_PLAIN;
  R_xlen_t effects_at; /* where they are in the list */
  R_xlen_t residuals_at;
  size_t rows RWS_AT_MOST(INT_MAX);
  size_t steps RWS_AT_MOST(RWS_QR_MAX_COLUMNS) RWS_AT_MOST(rows);
  bool fused;
  size_t scalars;      /* where its scalars start in the writer's 'fit_scalars' */
  size_t corrected[2]; /* how many elements of the effects, and then of the residuals, a replay gets wrong */

  /* What says that a reader has the vectors as the trial computed from
     them, and that the two are as it compared them; see fit_unchanged(). */
  uint64_t callbacks;  /* the writer's count at the trial */
  uint64_t hashes[RWS_FIT_PARTS];
  uint64_t effects_hash;
  uint64_t residuals_hash;
  uint8_t seen[RWS_FIT_PARTS];
  bool spoiled;        /* one of them went out as something else, or in another place */

  SEXP writing;        /* the element that the list is writing now, if it is one of the two */
  struct rws_fit* outer;
} rws_fit;
/*
 * What a replayed QR matrix keeps for vectors of the glm() fit that it is
 * of: the product of the columns of its model matrix with their
 * multipliers, and the scales of its rows below the first p. Each is NULL
 * once a vector has taken it. See rws-glm.c.
 */
typedef struct rws_kept_qr {
  double* product RWS_OWNED RWS_HAS(rows);
  double* scales RWS_OWNED RWS_HAS(rows - columns);
  size_t rows;
  size_t columns RWS_AT_MOST(rows);
  const double* owner RWS_ADDRESS_ONLY; /* writer: the matrix that they were kept from */
} rws_kept_qr;

/* Makes room for what is asked of the two, and frees what was kept. */
RWS_REQUIRES(columns <= rows && rows <= SIZE_MAX / 8)
RWS_ENSURES(kept->rows == rows && kept->columns == columns)
void rws_keep_qr(rws_kept_qr* kept, size_t rows, size_t columns, bool product, bool scales);
RWS_ENSURES(kept->rows == 0 && kept->columns == 0 && kept->product == 0 && kept->scales == 0)
void rws_free_kept_qr(rws_kept_qr* kept);

/* The elements of a list that the fitted values and the residuals of a
   glm() fit are computed from; see rws-glm.c. */
enum {
  RWS_GLM_ETA,
  RWS_GLM_RESPONSE,
  RWS_GLM_PARTS
};

/* A list that holds a glm() fit, while its elements are written; see
   plan_glm() in rws-write.c. */
typedef struct rws_glm {
  SEXP list RWS_PLAIN;
  size_t rows;

  /* What its QR matrix keeps for the linear predictors and the weights
     when it is replayed: see rws_glm_multipliers() and rws_glm_weights(). */
  const double* qr;       /* the data of the matrix, or NULL */
  size_t columns;
  struct rws_glm_source {
    SEXP element;         /* NULL for one that the fit lacks */
    SEXP data RWS_PLAIN;  /* the vector that has its data: the element, or the one inside a wrapper */
    rws_fit_place place;
  } coefficients,         /* in the order of the model matrix */
    pivot,                /* the column of the model matrix that each column of 'qr' is */
    predictors,           /* the linear predictors, whether or not they may be the product */
    weights;
  bool offset;            /* the linear predictors are then not the product */

  /* The vectors that the fitted values and the residuals are computed
     from, with what says that a reader has them as they are here: see
     glm_unchanged(). */
  SEXP parts[RWS_GLM_PARTS] RWS_PLAIN; /* vectors; NULL for one that nothing is computed from */
  SEXP elements[RWS_GLM_PARTS]; /* the elements that have them: the same, or wrappers of them */
  rws_fit_place places[RWS_GLM_PARTS];
  int sending;                  /* the one whose place the list is writing now, or -1 */
  unsigned went;                /* a bit for each whose bytes went out of its place */
  uint64_t sent[RWS_GLM_PARTS]; /* the hash of those bytes */

  /* The position in the list of each vector to compute, by RWS_GLM_*, or
     UINT_MAX for one that is written as it is. */
  unsigned at[RWS_GLM_KINDS];
  SEXP writing;           /* the element that the list is writing now, if it is one of them */
  unsigned kind;          /* which of them it is */

  /* what rws_plan_glm() last found */
  unsigned planned, planned_link;
  size_t planned_wrong;

  struct rws_glm* outer;
} rws_glm;

/* The columns of a fit's model frame that a QR matrix can look the columns
   of its model matrix up in, while the fit's elements are written: see
   plan_model() in rws-write.c. */
#define RWS_QR_FACTORS 32
/* The most different values of one, whose codes then fit a byte. The
   indicators of a factor with more would not fit RWS_QR_MAX_COLUMNS. */
#define RWS_QR_LEVELS 256
/* The most levels that contr.poly() takes. */
#define RWS_POLY_LEVELS 95
RWS_REQUIRES(n <= RWS_POLY_LEVELS)
RWS_TAKES(out, n * n) RWS_TAKES(space, 2 * n * (n + 2))
void rws_polynomial_contrasts(size_t n, double* out, double* space);
typedef struct rws_model {
  /* The pass over the fit's elements that this is for. A wrapper around
     the fit that is reached from one of them has a pass of its own over the
     same list, in another order, and a reader another list for it. */
  const rws_filling* filling;
  SEXP qr;      /* the element that has the matrix */
  SEXP frame;   /* and the one that has the columns */
  uint32_t at;  /* where in the fit that is */
  bool sending; /* the fit is writing that element */
  size_t rows;
  size_t codes; /* where they start in the writer's 'model_codes': see rws_factor_size() */
  unsigned count RWS_AT_MOST(RWS_QR_FACTORS); /* the columns that went out as they were coded */
  uint32_t columns[RWS_QR_FACTORS]; /* which of the frame each is */
  uint32_t levels[RWS_QR_FACTORS] RWS_ELEMENTS_BELOW(RWS_QR_LEVELS + 1);  /* how many different values it has */
  bool polynomial[RWS_QR_FACTORS];  /* whether contr.poly() can have made its contrasts */
  struct rws_model* outer;
} rws_model;

/* What 'model_codes' has for a column of the frame: the code of each row,
   and then, if it is 'polynomial', the integer that each code stands for. */
static inline size_t rws_factor_size(size_t rows)
{
  return rows + RWS_POLY_LEVELS;
}

typedef struct rws_fit_source {
  SEXP vector RWS_PLAIN;
  uint64_t hash;
} rws_fit_source;

/* The interrupt tests count polls without access to the writer. */
typedef struct rws_poll {
  void (*count)(struct rws_poll*);
  double at;
  double polls;
  double held;
} rws_poll;

typedef struct rws_writer {
  rws_compression_policy policy;
  /* What blocks of a dictionary's index are searched with; see
     rws_set_policy(). */
  rws_compression_policy index_policy;
  rws_block_workspace workspace;
  rws_measured measured;
  rws_measured coded_values[2]; /* see rws_keep_blocks() */
  rws_measured_parts parts;
  rws_diagnostics* stats;
  uint8_t* buffer RWS_OWNED RWS_HAS(capacity);
  size_t size RWS_AT_MOST(capacity);
  size_t capacity;

  FILE* file RWS_OWNED; /* NULL when writing to memory */
  char* requested_path RWS_OWNED; /* original name for diagnostics */
  char* path RWS_OWNED;
  char* temp_path RWS_OWNED;
#ifndef _WIN32
  int directory;    /* parent of both paths, AT_FDCWD until resolved */
#endif

  /* What 'file' gathers its writes in, or NULL if it writes each as it
     comes; see rws_writer_open_file(). */
  char* file_buffer RWS_OWNED;
  size_t file_size; /* bytes sent to the file, saturating at SIZE_MAX */

  /* What has gone to 'file' after the header; see RWS_DIGEST_SIZE. */
  rws_hash* hash RWS_OWNED;

  /* Set by rws_writer_start_blocks(): the buffer is then cut into blocks
     rather than written out, or grown, as it is. */
  bool blocks;

  rws_interrupt_hold hold; /* from the header until the writer closes, but for R code that is not its own */
  size_t unpolled; /* bytes in blocks since the last call of R_CheckUserInterrupt(): see rws_writer_look() */
  rws_poll* poll; /* for tests, or NULL */

  /* The initial header is known before writing any content. Features
     accumulate in flags and versions until the final block is flushed. */
  uint8_t content;
  uint8_t initial_flags;
  uint8_t flags;
  rws_features versions;

  size_t string_stride; /* candidate literal width including the header */
  size_t string_votes;
  rws_histories histories;
  rws_histories aside; /* 'histories', while a trial has others there: see size_after() */
  rws_prediction prediction;
  size_t small_payloads;
  struct rws_records* records RWS_OWNED;
  size_t payload_bytes; /* atomic vector data in the current block */
  size_t payload_size;  /* what the last vector that rws_compress_payload() wrote took */
  uint64_t cuts;        /* how often the buffer went out before it was full */
  struct rws_repeats* repeats RWS_OWNED; /* see find_repeated(), or NULL before the first */
  bool table_column; /* the next item is a column of a data frame; see write_held() */
  bool loose_vector; /* or an element of another list, or a variable */
  rws_text_history text;
  uint8_t* output RWS_OWNED RWS_HAS(output_capacity); /* the blocks written so far, when writing to memory */
  size_t output_size RWS_AT_MOST(output_capacity); /* bytes buffered, excluding spans still borrowed */
  size_t output_capacity;

  /* When writing to memory: the payloads that were left where they are, or
     with blocks those of their blocks that are written as they are, in the
     order they were written in. See rws_put_payload(). */
  rws_borrowed* borrowed RWS_OWNED RWS_HAS(borrowed_capacity);
  size_t n_borrowed RWS_AT_MOST(borrowed_capacity);
  size_t borrowed_capacity;
  uint64_t borrowed_size RWS_AT_MOST(R_XLEN_T_MAX); /* of them all */

  /* Working space for the trial of a layout; see rws_writer_scratch(). */
  void* scratch RWS_OWNED RWS_HAS(scratch_capacity);
  size_t scratch_capacity;
  void* scratch_aside RWS_OWNED RWS_HAS(scratch_aside_capacity); /* see rws_writer_swap_scratch() */
  size_t scratch_aside_capacity;

  /* What a trial keeps for its write; see rws_writer_plan(). */
  void* plan RWS_OWNED RWS_HAS(plan_capacity);
  size_t plan_capacity;
  /* for tests: the bytes that rws_writer_trim_work() freed of the working
     space, of the one put aside and of the plan */
  size_t work_released[3];
  size_t table_at_result; /* for tests: slots still held when allocating the raw result */
  size_t kept_at_result;  /* for tests: the most that the output held past what was left to copy */

  /* What the writer holds until it closes, as a list after a cell that R
     is told to preserve; NULL before the first. See rws_writer_keep(). */
  SEXP kept;
  size_t partition_bytes; /* of the items kept for lists of row numbers; see RWS_PARTITION_BUDGET */

  SEXP wrappers;            /* by class, for this write, or NULL if there are none */
  SEXP wrapper_user;        /* what 'wrappers' was last collected from */
  SEXP wrapper_namespaces;
  SEXP wrapper_failures;    /* see rws_note_failure(), or NULL to signal errors */
  bool restarts;            /* running out of memory starts this write again: see write_items_or_retry() */
  const char* variable;     /* the one of a workspace being written, for a message */
  unsigned wrapper_flags;   /* RWS_PACKAGE_WRAPPERS_ONLY and RWS_NO_WRAP */
  const struct rws_pending* pending; /* wrappers and classed objects waiting for a postorder id */
  rws_filling* filling;              /* lists whose elements are being written */
  rws_fit* fit;                      /* the innermost of them that holds a fit to replay */
  double* fit_scalars RWS_OWNED RWS_HAS(fit_scalars_capacity); /* outermost fit first */
  size_t n_fit_scalars;
  size_t fit_scalars_capacity;
  uint64_t callbacks;                /* how often rws_writer_before_callback() has run */
  /* Whether a reader has given other code something it read by the time
     it reads what is written next: see fit_unchanged(). */
  bool handed_over;

  /* Whether R's serialization leaves a closure that is not compiled as it
     is. Only R code changes that, so it is asked as the write begins and
     not known from the first callback on: see runs_code(). */
  bool leaves_closures;

  /* Each vector that a fit can be replayed from, by where it is in
     'fit_sources', and the XXH64 of what it went out with for the first
     'fit_hashed' of them: see note_fit_source(). */
  rws_table fit_sources;
  rws_fit_source* fit_kept RWS_OWNED RWS_HAS(fit_kept_capacity);
  size_t fit_kept_capacity;
  size_t fit_hashed RWS_AT_MOST(fit_kept_capacity);
  /* Copies of the named coefficients of fits, made before the first of
     the objects is written: see rws_note_coefficients(). */
  SEXP coefficients[RWS_PREDICTION_FITS] RWS_PLAIN;
  unsigned n_coefficients RWS_AT_MOST(RWS_PREDICTION_FITS);
  SEXP fit_qr_name; /* the string that R keeps of the name "qr" */
  SEXP glm_eta_name; /* and of "linear.predictors" */
  rws_glm* glm;                      /* the innermost of them that holds a glm() fit */
  rws_model* model;                  /* and that holds a QR matrix after its model frame */
  uint8_t* model_codes RWS_OWNED RWS_HAS(model_codes_capacity); /* outermost fit first */
  size_t n_model_codes;
  size_t model_codes_capacity;
  rws_kept_qr kept_qr;               /* what a reader has kept at this point of the stream */
  rws_kept_qr kept_aside;            /* 'kept_qr', while a trial has its own there */
  rws_table custom;  /* wrapped objects, separate from vectors that can lend their data */
  rws_table table;   /* objects and strings; their addresses never collide */
  uint32_t n_objects;

  /* Vectors not written yet whose data has been, as the data of a wrapper
     around them: each is mapped to the id of that wrapper, or of the
     twin for a hidden ALTREP object. */
  rws_table data_written;

  /* Objects that have been searched for 'root_env', each mapped to
     whether it was found; see refers_to_root(). */
  rws_table searched;
  uint32_t n_strings;

  /* The keys of the four tables above; see rws_writer_track()
     and rws_writer_track_string(). */
  rws_pins pinned_objects;
  rws_string_pins pinned_strings;
  rws_in_progress* in_progress; /* the innermost, or NULL */

  rws_table dictionary; /* string to index, for one character vector */
  rws_table regions;    /* the same for a region of one; see write_chunks() */
  bool chunk_certain;   /* see plan_chunk() */

  SEXP root_env;    /* written as RWS_ROOT_ENV; NULL when writing an object */
  SEXP root_object; /* the object being written; NULL when writing a workspace */
} rws_writer;

/* Temporary indices, tables and shortened columns have no predictors
   of their own. Restore the returned state before resuming the literal. */
static inline rws_prediction rws_suspend_prediction(rws_writer* w)
{
  rws_prediction saved = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  return saved;
}

/* Balanced and compact can predict later columns from earlier vectors
   even when the search for repeated payloads is turned off. */
static inline bool rws_writer_guards_columns(const rws_writer* w)
{
  return w->policy.mode == RWS_BALANCED || w->policy.mode == RWS_COMPACT;
}

/* Record a boundary without flushing or changing compression choices. */
static inline void rws_mark_category(rws_diagnostics* stats, size_t size, unsigned category)
{
  if (stats != NULL) {
    if (size > stats->start)
      stats->mask |= 1u << stats->category;
    stats->start = size;
    stats->category = category;
  }
}

static inline void rws_category(rws_writer* w, unsigned category)
{
  rws_mark_category(w->stats, w->size, category);
}

RWS_REQUIRES(w->size == 0) RWS_ENSURES(w->size == 0)
void rws_set_policy(rws_writer* w, rws_compression mode);
RWS_REQUIRES(w->size == 0) void rws_writer_open_file(rws_writer* w, const char* path, bool compress);

/* Drop all that has been written, and start again without compression in the
   same temporary file. It is not opened again, as a wrapper can have changed
   what the path leads to. */
void rws_writer_restart_file(rws_writer* w);
RWS_REQUIRES(w->size == 0) void rws_writer_open_memory(rws_writer* w);

/* The filters that apply to the elements of a vector, rather than to bytes. */
static inline bool rws_is_element_width(unsigned width)
{
  return width == 4 || width == 8;
}

/* Whether 'n' bytes that stay where they are until the writer commits are
   borrowed rather than copied; see rws_put_payload(). */
static inline bool rws_writer_borrows(const rws_writer* w, size_t n)
{
  return w->file == NULL && n >= RWS_BORROW_MIN_SIZE;
}

/* Block encoders hand bytes and stable spans back to the transport. */
RWS_PRESERVES(w, capacity)
RWS_TAKES(data, n) void rws_writer_write(rws_writer* w, const void* data, size_t n);
RWS_PRESERVES(w, capacity)
RWS_LENDS_TO(w) RWS_TAKES(data, n) void rws_writer_borrow(rws_writer* w, const void* data, size_t n);
void rws_note_record(rws_writer* w, size_t n, unsigned kind);
RWS_PRESERVES(w, capacity) RWS_REQUIRES(w->size <= RWS_BLOCK_SIZE) void rws_compress_buffer(rws_writer* w, unsigned width);
void rws_measure_literal(rws_writer* w, const void* data, size_t n);
void rws_forget_measured(rws_writer* w);

/* Measure the 'n' bytes at 'data', a part of a layout for the matrix that
   'parts' was started for, as rws_payload_cost() does, and keep its blocks
   behind those of the parts before it. */
void rws_start_parts(rws_writer* w, const void* data, size_t n, size_t rows);
RWS_TAKES(data, n) size_t rws_part_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width);
/* The parts measured so far, 'done' bytes of them, are not on course to
   win. */
void rws_doubt_parts(rws_writer* w, size_t done);
/* Write the blocks that were kept, if they are those of this matrix after
   'done' bytes of its parts: 'n' is its size in bytes. Returns false if
   they are not. */
bool rws_replay_parts(rws_writer* w, const void* data, size_t n, size_t rows, size_t done);
void rws_forget_parts(rws_writer* w);
RWS_TAKES(data, n) void rws_compress_payload(rws_writer* w, const void* data, size_t n, unsigned width, bool stable);

/* Write what follows as blocks. What has been written so far, the header, is not part of one. */
void rws_writer_start_blocks(rws_writer* w);

/* Send the buffer as bytes (width 1) or as dictionary indices (width 4). */
void rws_writer_flush(rws_writer* w, unsigned width);
RWS_SETTLES(w) void rws_writer_before_callback(rws_writer* w);

/* Whether a reader takes a vector of 'bytes' however little it is written
   in: it refuses one of more bytes than its input expands to, and what has
   left the writer is the least that the input will be. */
static inline bool rws_can_expand(const rws_writer* w, uint64_t bytes)
{
  uint64_t emitted = w->file != NULL ? w->file_size : (uint64_t) w->output_size + w->borrowed_size;
  return emitted >= UINT64_MAX / RWS_MAX_EXPANSION || bytes <= emitted * RWS_MAX_EXPANSION;
}

/* The hash of what a vector of doubles, integers, logicals or strings has:
   see note_fit_source() in rws-write.c. */
uint64_t rws_fit_hash(SEXP x);
/* Copy the vectors that find_repeated() still borrows. */
void rws_snapshot_repeats(rws_writer* w);

/*
 * End the write if there is an interrupt. This does not return then: the
 * writer closes, R handles the interrupt, and a handler that resumes gets
 * an error, as there is nothing left to resume. So no R code sees a write
 * that is under way, and this can be called wherever an error can be
 * raised: the writer has to own what memory there is, or it leaks. Without
 * an interrupt it runs no R code and costs next to nothing.
 */
RWS_PRESERVES(w, capacity)
void rws_writer_poll(rws_writer* w);

/* Called between two vectors, for an R whose interrupt flags rws cannot
   find, where rws_writer_poll() sees nothing. */
void rws_writer_look(rws_writer* w);

/* Count input bytes, once their layout is chosen. */
static inline void rws_writer_progress(rws_writer* w, size_t n)
{
  w->unpolled += n;
  rws_writer_poll(w);
}

/*
 * 'n' bytes of working space, aligned as malloc() aligns and holding
 * nothing in particular, for a trial that is done with them before it
 * returns. Every trial of a write takes the same buffer, which grows to
 * the largest of them and is freed when the writer closes, or once an
 * object is written if it has grown large: see rws_writer_trim_work(). The
 * next call can move it, so a caller must not hold it across another
 * trial, nor across the write of another object.
 *
 * This is not an R vector because a trial leaves one behind as garbage
 * for R's next collection, which a save need not reach: its trials then
 * add up (#440). It is not freed by the trial because an R error can
 * leave a trial midway.
 */
RWS_RETURNS(n) void* rws_writer_scratch(rws_writer* w, size_t n);

/* Put the working space aside for another one, and with a second call
   back, so that a plan in it outlasts the trials in between. */
RWS_SWAPS(w->scratch, w->scratch_aside) void rws_writer_swap_scratch(rws_writer* w);

/*
 * 'n' bytes that a trial fills and the write of the same vector reads,
 * with other trials in between: those take the space above, so what
 * outlasts them is kept here. A second call with at most the size of the
 * first returns the same bytes.
 */
RWS_RETURNS(n) void* rws_writer_plan(rws_writer* w, size_t n);

/* What the working space and the plan each keep between two objects: see
   rws_writer_trim_work(). */
#define RWS_WORK_KEEP ((size_t) 1 << 20)

void rws_writer_release_work(rws_writer* w);

/*
 * Free the working space and the plan where either is past RWS_WORK_KEEP
 * bytes. For write_held() once an object is written: its trials are done
 * with, and no trial of an object around it holds either across the
 * write of another. The space of the largest trial would otherwise be
 * held until the writer closes, beside whatever a later vector takes
 * (#727).
 */
static inline void rws_writer_trim_work(rws_writer* w)
{
  if (w->scratch_capacity > RWS_WORK_KEEP || w->scratch_aside_capacity > RWS_WORK_KEEP ||
      w->plan_capacity > RWS_WORK_KEEP)
    rws_writer_release_work(w);
}

void rws_writer_commit_file(rws_writer* w, int* committed);
SEXP rws_writer_commit_memory(rws_writer* w);
RWS_SETTLES(w) RWS_ENSURES(w->size == 0) void rws_writer_close(rws_writer* w);

/*
 * Keep 'x' alive until the writer closes. A writer goes by where an object
 * is: that is what its tables are keyed by, and where data that it borrows
 * is left. The object being written keeps nearly all that it leads to where
 * it is, and what it does not is kept here.
 */
void rws_writer_keep(rws_writer* w, SEXP x);

RWS_ENSURES(pins->n_added < pins->capacity) void rws_pins_grow(rws_pins* pins);
static inline void rws_pins_add(rws_pins* pins, SEXP key)
{
  if (RWS_UNLIKELY(pins->n_added == pins->capacity))
    rws_pins_grow(pins);

  pins->added[pins->n_added++] = key;
}

/* Note a new string, once the writer's table has its id. */
RWS_ENSURES(w->pinned_strings.pins.n_added < w->pinned_strings.pins.capacity)
void rws_string_pins_grow(rws_writer* w);
RWS_LENDS_TO(w) static inline void rws_writer_track_string(rws_writer* w, SEXP string)
{
  rws_pins* pins = &w->pinned_strings.pins;
  if (RWS_UNLIKELY(pins->n_added == pins->capacity))
    rws_string_pins_grow(w);

  pins->added[pins->n_added++] = string;
}

/*
 * Note that 'key' was added to one of the writer's tables. The object being
 * written holds it, but R code that a callback runs can drop it, and a
 * collection then lets a new object take its address and its entry. So
 * rws_writer_before_callback() holds what was added before each callback,
 * as R's serializer holds every object it gives a reference. A new string
 * goes in 'pinned_strings' instead: nothing goes by the reference count of
 * a string, so the writer need not lower it again.
 */
RWS_LENDS_TO(w) static inline void rws_writer_track(rws_writer* w, SEXP key)
{
  rws_pins_add(&w->pinned_objects, key);
}

/* Make room for 'n' more bytes. Only an uncompressed writer to memory
   can grow the buffer. A streaming writer flushes it instead. */
RWS_ENSURES(w->size <= w->capacity && n <= w->capacity - w->size)
void rws_writer_reserve(rws_writer* w, size_t n);
RWS_TAKES(data, n) void rws_put_bytes(rws_writer* w, const void* data, size_t n);

/*
 * Write the data of a vector: 'n' bytes holding 32-bit integers if 'width'
 * is 4, doubles if it is 8, and plain bytes if it is 1. The width only
 * matters to compression. The item kind distinguishes small logical and
 * integer payloads when gathering them within a mixed block.
 *
 * A writer to memory that makes no blocks borrows the data rather than
 * copying it into its buffer. If no R callback intervenes, it copies the
 * data once, into the result, when it commits. Before a callback, it copies
 * any pending borrowed data into its buffer so the callback cannot change
 * it. One that makes blocks does the same for each block of the data
 * that it writes as it is, which is known once the block has been looked
 * at. The data has to stay where it is until then, which the data of
 * a vector does for as long as the object being written holds the vector,
 * or the writer does: see rws_writer_keep(). rws_put_bytes() always copies.
 */
RWS_TAKES(data, n) void rws_put_payload(rws_writer* w, const void* data, size_t n, unsigned width, unsigned kind);

RWS_TAKES(data, n) RWS_TAKES(dest, n)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_RETURNS_AT_MOST(n - 1)
size_t rws_string_planes(
  rws_block_workspace* space,
  const uint8_t* data,
  size_t n,
  size_t stride,
  uint8_t* dest
);
bool rws_timestamp(SEXP string, int* seconds);
SEXP rws_timestamp_string(int seconds);
/* A date as its year and its day within the year from zero. The year is
   NA_INTEGER for a missing string, whose day is too, and for an empty one,
   as read.csv() reads a missing date, whose day is zero. */
typedef struct rws_day {
  int year;
  int day;
} rws_day;
bool rws_date(SEXP string, rws_day* day);
SEXP rws_date_string(rws_day day);

/* How a column of strings spells whole numbers: see rws-digits.c. */
typedef struct rws_digits {
  unsigned width; /* the fewest digits */
  unsigned prefix;
  unsigned suffix;
  char affix[2 * RWS_DIGITS_AFFIX_MAX]; /* the prefix, then the suffix */
} rws_digits;

RWS_TAKES(strings, n) RWS_TAKES(wide, 1) RWS_REQUIRES(n >= 1 && n <= RWS_DIGITS_ROWS)
RWS_ENSURES_IF_TRUE(shape->prefix <= RWS_DIGITS_AFFIX_MAX && shape->suffix <= RWS_DIGITS_AFFIX_MAX)
bool rws_digits_shape(const SEXP* strings, R_xlen_t n, rws_digits* shape, bool* wide);
RWS_REQUIRES(shape->prefix <= RWS_DIGITS_AFFIX_MAX && shape->suffix <= RWS_DIGITS_AFFIX_MAX)
bool rws_digits_value(const rws_digits* shape, SEXP string, unsigned* length, uint64_t* value);
RWS_REQUIRES(shape->width <= RWS_DIGITS_MAX && value < 1000000000000000)
RWS_REQUIRES(shape->prefix <= RWS_DIGITS_AFFIX_MAX && shape->suffix <= RWS_DIGITS_AFFIX_MAX)
SEXP rws_digits_string(const rws_digits* shape, uint64_t value);
RWS_TAKES(data, 4 * n + 4 * n * real)
double rws_digits_steps(const uint8_t* data, size_t n, bool real);

SEXP rws_plain_elements(rws_writer* w, SEXP x);
SEXP rws_row_column(rws_writer* w, SEXP x);
RWS_TAKES(items, i + 1)
bool rws_written_before(rws_writer* w, const SEXP* items, size_t i, const void* literal, size_t n, unsigned width);
RWS_TAKES(items, n)
void rws_plan_rows(rws_writer* w, SEXP names, const SEXP* items, size_t n);
bool rws_write_rows(rws_writer* w, uintptr_t name, const uint8_t* data, size_t n, unsigned width);
bool rws_find_string_rows(const rws_writer* w, uintptr_t name, const SEXP* strings, size_t n, unsigned* slot);
bool rws_map_is_paid(rws_writer* w);
void rws_predict_literal(rws_writer* w, size_t rows);
size_t rws_map_cost(rws_writer* w);
void rws_write_string_rows(rws_writer* w, unsigned slot, size_t n);
void rws_pin_rows(rws_writer* w, const void* literal, size_t n, unsigned width);
void rws_unplan_rows(rws_derived* h, size_t column);
void rws_end_plan(rws_derived* h);

/* Selection and dictionary plans refer to the writer's scratch space.
   Emit a winning plan before another trial can reuse that space. */
typedef struct rws_selection_plan {
  unsigned slot;
  unsigned mode;
  size_t lines;
  const uint8_t* data;
  size_t size;
} rws_selection_plan;

RWS_REQUIRES(n <= R_XLEN_T_MAX && rows <= R_XLEN_T_MAX)
bool rws_plan_selection(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  rws_selection_plan* plan
);
void rws_write_selection(rws_writer* w, const rws_selection_plan* plan, size_t n, unsigned width);

#define RWS_CONTEXT_SAMPLE_ROWS 16384

/* A table of more columns keeps its order, whose bounds are bytes. So does
   one of more rows: a move can count on differences from a column that the
   derived history has lost by then (#774). */
#define RWS_ORDER_MAX_COLUMNS 256
#define RWS_ORDER_MAX_ROWS (1u << 21)

/* The identity order has end == 0. Each span keeps its internal order.
   'places' has the position of every element instead, if it is not NULL. */
typedef struct rws_column_order {
  unsigned first, middle, end;
  const uint8_t* places RWS_HAS(length);
  RWS_GHOST(size_t length;)
} rws_column_order;

static inline bool rws_is_reordered(rws_column_order order)
{
  return order.end != 0 || order.places != NULL;
}

static inline R_xlen_t rws_column_at(rws_column_order order, R_xlen_t i)
{
  if (order.places != NULL)
    return order.places[i];
  if (i >= order.end || i < order.first)
    return i;
  unsigned left = order.middle - order.first;
  unsigned right = order.end - order.middle;
  return i < order.first + right ? i + left : i - right;
}

RWS_TAKES(items, prefix)
bool rws_column_is_reference(rws_writer* w, const SEXP* items, unsigned prefix, SEXP x);
RWS_TAKES(items, columns) RWS_REQUIRES(columns <= RWS_ORDER_MAX_COLUMNS)
RWS_REQUIRES(rows >= RWS_CONTEXT_SAMPLE_ROWS && rows <= RWS_ORDER_MAX_ROWS)
rws_column_order rws_plan_column_order(rws_writer* w, const SEXP* items, unsigned columns, size_t rows);

/* Whether to try the contexts of a vector of 'n' elements that is in no
   data frame, and how the trial went once it is written. */
bool rws_loose_due(rws_writer* w, size_t n);
void rws_loose_tried(rws_writer* w);

/* The size of a column of a table coded from its contexts if that is
   smaller than its blocks by a margin, for rws_write_contexts() to write,
   or SIZE_MAX. '*literal' is as 'cost' for rws_plan_matrix(). */
RWS_TAKES(data, n * width)
size_t rws_plan_contexts(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t kind, size_t* literal);
/* How much of the size that it returned is its margin, and not in the file. */
size_t rws_planned_margin(const rws_writer* w);
void rws_write_contexts(rws_writer* w, const uint8_t* data, unsigned width);

/* The same for the indices of a string dictionary of 'distinct' strings,
   numbered in 'table'. A dictionary that wins is the header, its strings,
   then the indices. */
RWS_TAKES(strings, n) RWS_REQUIRES(table->capacity > 0)
bool rws_plan_context_indices(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct);
bool rws_context_saves(size_t coded, size_t literal, size_t n);
size_t rws_context_rival(size_t coded, size_t n);

/* For a column whose dictionary would have more strings than
   RWS_DICTIONARY_MAX: how many it can have, and whether its coded indices
   beat its references as plain strings (#485). */
size_t rws_context_labels(rws_writer* w, size_t n);
RWS_TAKES(strings, n) RWS_REQUIRES(table->capacity > 0)
size_t rws_plan_context_labels(rws_writer* w, const SEXP* strings, size_t n, const rws_table* table, size_t distinct,
                               size_t references);
void rws_write_context_header(rws_writer* w);
const uint32_t* rws_write_context_indices(rws_writer* w);

RWS_TAKES(data, n) void rws_matrix_blocks(rws_writer* w, const uint8_t* data, size_t n, unsigned width);
RWS_TAKES(data, n) void rws_binary_blocks(rws_writer* w, const uint8_t* data, size_t n);
RWS_TAKES(data, n) size_t rws_binary_cost(rws_writer* w, const uint8_t* data, size_t n, size_t limit);
/* What the record streams of a block of the buffer take, or 0 where the
   block is left as it is; 'stream' and 'size' by RWS_RECORD_MAP and the
   rest. Call it after another cost of this write, which readies the space. */
RWS_CONSTANT(RWS_RECORD_PARTS)
RWS_TAKES(stream, RWS_VALUE(RWS_RECORD_PARTS)) RWS_TAKES(size, RWS_VALUE(RWS_RECORD_PARTS))
size_t rws_records_cost(rws_writer* w, uint8_t* const* stream, const size_t* size, size_t n);
RWS_TAKES(data, n) size_t rws_payload_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width, size_t limit);

/* rws_payload_cost() that can stop and go on. */
#define RWS_MEASURE_STATE 16
typedef struct rws_measure {
  const uint8_t* data RWS_HAS(n);
  size_t n;
  unsigned width;
  size_t offset; /* how far it has come */
  size_t size;   /* what that much takes */
  rws_prediction prediction;
  bool recording;
  uint64_t blocks[RWS_MEASURE_STATE]; /* the block_trial of rws-compress.c for the next block */
} rws_measure;

/* Whether to run a trial that has lost before, and how it then went.
   'waited' and 'lost' are the statistics that count these. */
RWS_REQUIRES(waited < RWS_VALUE(RWS_STAT_COUNT))
bool rws_trial_due(rws_backoff* b, rws_diagnostics* stats, unsigned waited);
RWS_REQUIRES(lost < RWS_VALUE(RWS_STAT_COUNT))
void rws_trial_tried(rws_backoff* b, bool won, rws_diagnostics* stats, unsigned lost);

RWS_TAKES(data, n)
size_t rws_keep_blocks(rws_writer* w, rws_measured* kept, const uint8_t* data, size_t n, unsigned width);
RWS_TAKES(data, n)
void rws_write_kept(rws_writer* w, rws_measured* kept, const uint8_t* data, size_t n, unsigned width);

RWS_TAKES(data, n)
void rws_start_measure(rws_writer* w, rws_measure* m, const uint8_t* data, size_t n, unsigned width);
bool rws_measure_blocks(rws_writer* w, rws_measure* m, size_t limit);
bool rws_measure_to(rws_writer* w, rws_measure* m, size_t limit);

RWS_TAKES(data, offset + n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
size_t rws_block_cost(
  rws_writer* w,
  rws_prediction* state,
  const uint8_t* data,
  size_t offset,
  size_t n,
  unsigned width
);

static inline size_t rws_matrix_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  return rws_payload_cost(w, data, n, width, SIZE_MAX);
}

bool rws_plan_wide(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  size_t* cost,
  size_t rival
);
void rws_write_wide(rws_writer* w, const uint8_t* data, size_t n, unsigned width, size_t rows);

typedef struct rws_matrix_plan {
  size_t rows RWS_AT_MOST(RWS_MATRIX_MAX_ROWS);
  size_t distinct RWS_AT_MOST(rows);
  size_t sorted;
  size_t size; /* of the marker, the values and the index, or a little more */
  int slot; /* shared dictionary, or -1 */
  size_t added;
  uint8_t* column RWS_HAS(rows * 28); /* scratch, followed by the dictionary row numbers */
  const int* index RWS_HAS(rows);
  const uint8_t* extra;
} rws_matrix_plan;

/* On entry '*cost' is the size of the ordinary blocks if an earlier
   trial measured them, or 0. It can be that of the first blocks alone if
   those already take more than 'rival', the size of a layout that is
   smaller than the blocks and is written unless this one is smaller
   still, or SIZE_MAX. 'lost' is whether the layouts of a matrix were
   tried or turned away first, which asks more of a single column. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(rows > 0)
RWS_REQUIRES(n == rows * (n / rows))
bool rws_plan_matrix(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  size_t* cost,
  bool lost,
  size_t rival,
  rws_matrix_plan* plan
);
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
void rws_write_matrix(rws_writer* w, const uint8_t* data, size_t n, unsigned width, const rws_matrix_plan* plan);

/* Whether a sample of the rows of a matrix has at most four different ones
   for each column, as that of a fit to factors does. Says no of one that
   rws_plan_matrix() does not take. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(rows > 0)
RWS_REQUIRES(n == rows * (n / rows))
bool rws_few_rows(const uint8_t* data, size_t n, size_t rows, unsigned width);

#define RWS_QR_SHAPE \
  RWS_REQUIRES(0 < rows) RWS_REQUIRES(n / rows >= 1 && n / rows <= RWS_QR_MAX_COLUMNS && n / rows < rows)

/* Whether a matrix has the shape of one that is replayed. */
RWS_ENSURES_IF_TRUE(columns >= 2 && columns <= RWS_QR_MAX_COLUMNS && columns < rows)
bool rws_qr_fits(size_t rows, size_t columns);
/* Number the different values of 'x', 'n' integers, logicals or strings, in
   the order that it first has them, and put the number of each element in
   'codes'. Returns how many there are, or zero for more than
   RWS_QR_LEVELS. */
RWS_TAKES(codes, n) RWS_RETURNS_AT_MOST(RWS_QR_LEVELS)
RWS_REQUIRES(n <= XLENGTH(x))
RWS_REQUIRES(TYPEOF(x) == INTSXP || TYPEOF(x) == LGLSXP || TYPEOF(x) == STRSXP)
size_t rws_code_vector(SEXP x, size_t n, uint8_t* codes);

/* Whether this can be a QR matrix, which rules out most others within a
   few rows. The two below are for a matrix that passed, with no other
   matrix asked about in between. */
RWS_TAKES(qr, n) RWS_REQUIRES(rows > 0 && rows <= R_XLEN_T_MAX)
RWS_ENSURES_IF_TRUE(n / rows >= 2 && n / rows <= RWS_QR_MAX_COLUMNS && n / rows < rows)
bool rws_begin_qr(rws_writer* w, const double* qr, size_t n, size_t rows);

/* The least that rws_plan_qr() can come to, worked out only as far as it
   takes to tell whether that is over 'rival'. It searches for nothing, and
   takes no longer than measuring the matrix as blocks. */
size_t rws_least_qr(rws_writer* w, const double* qr, size_t n, size_t rows, size_t rival);

/* The size of the replay of a QR matrix if that is smaller than its
   ordinary blocks, for rws_write_qr() to write, or SIZE_MAX. '*cost' is
   the size of the blocks, or zero for one to measure: it then gets that if
   they were measured in full. The search for the scalars, which can take
   seconds, ends once the replay is sure to take more than 'rival': a larger
   size than that may still be returned. */
RWS_TAKES(qr, n) RWS_QR_SHAPE RWS_REQUIRES(rows <= R_XLEN_T_MAX)
size_t rws_plan_qr(rws_writer* w, const double* qr, size_t n, size_t rows, size_t rival, size_t* cost);
RWS_TAKES(qr, n) RWS_QR_SHAPE RWS_REQUIRES(rows <= R_XLEN_T_MAX)
void rws_write_qr(rws_writer* w, const double* qr, size_t n, size_t rows);
/* Keep for the glm() fit being written what the replay that rws_plan_qr()
   last found would keep, without writing it: rws_plan_glm() then answers
   for its vectors. The caller frees it again, as a reader has none of it
   yet, and puts back what 'kept_aside' then has. Returns false if there is
   nothing to keep, and has then left that and the scratch space alone. */
RWS_TAKES(qr, n) RWS_QR_SHAPE RWS_REQUIRES(rows <= R_XLEN_T_MAX)
bool rws_keep_planned_qr(rws_writer* w, const double* qr, size_t n, size_t rows);

/*
 * Whether the effects and the residuals of 'fit' follow from its parts, of
 * which 'effects' and 'residuals' are the data, or NULL for one that the
 * list does not have. Sets 'fused' and 'corrected', and leaves in
 * 'scalars', which has room for as many as rws_fit_room() says, two for
 * each step and then, as doubles, the elements to correct: those of the
 * effects, and those of the residuals. Returns RWS_FIT_HAS_EFFECTS and
 * RWS_FIT_HAS_RESIDUALS for those that follow.
 */
#define RWS_FIT_HAS_EFFECTS 0x01
#define RWS_FIT_HAS_RESIDUALS 0x02
size_t rws_fit_room(const rws_fit* fit);
unsigned rws_plan_fit(rws_writer* w, rws_fit* fit, const double* effects, const double* residuals, double* scalars);
/* How many doubles of that room the fit takes. */
size_t rws_fit_taken(const rws_fit* fit);
/* The bytes that rws_write_fit() writes. */
size_t rws_fit_size(const rws_writer* w, const rws_fit* fit, bool residuals);
RWS_TAKES(data, n)
void rws_write_fit(rws_writer* w, const rws_fit* fit, bool residuals, const double* data, size_t n);
void rws_put_fit_place(rws_writer* w, const rws_fit_place* place);

/* Whether the steps of a replay that round once ('fused') or twice round
   here, and now, as a file says they do: neither side writes or reads a
   replayed matrix of steps rounded that way otherwise. */
bool rws_qr_exact(bool fused);
/* fma() as the fused steps compute it: an instruction, or in software
   where the processor has none. */
double rws_fma(double x, double y, double z);

/* The correctly rounded exponential of a double of at most this size, and
   NaN for any other; see rws-exp.c. */
#define RWS_EXP_MAX 700.0
double rws_exp(double x);
/* Whether rws_exp() rounds here, and now, as it does everywhere. */
bool rws_exp_exact(void);

/* The logarithms that rws-log.c computes, as a block stores them. */
enum { RWS_LOG_NATURAL = 1, RWS_LOG_1P, RWS_LOG_2, RWS_LOG_10 };
/* The logarithms of 'n' doubles, which can be written over them. They are
   not finite for an argument without one, or that is subnormal. */
RWS_TAKES(x, n) RWS_TAKES(y, n)
void rws_logarithms(unsigned function, const double* x, double* y, size_t n);
/* Whether they, and the difference of two, are here and now what they are
   everywhere. */
bool rws_logarithms_exact(void);

/*
 * The vectors of a glm() fit; see rws-glm.c. The writer has the fit in
 * 'glm' while it writes the elements of its list, with the one that it is
 * writing in 'writing'. rws_plan_glm() returns the size of the record that
 * computes that element, whose data is 'data', for rws_write_glm() to
 * write, or SIZE_MAX. Its caller has found, for the fitted values and the
 * residuals, that a reader has what they are computed from: see
 * glm_unchanged().
 */
RWS_TAKES(data, n)
size_t rws_plan_glm(rws_writer* w, rws_glm* fit, const double* data, size_t n);
RWS_TAKES(data, n)
void rws_write_glm(rws_writer* w, rws_glm* fit, const double* data, size_t n);
/* Whether one of the link functions that a reader has gives most of the
   leading elements of 'data', the fitted values of 'fit' or with
   'residuals' its residuals, from the parts of 'fit'. */
RWS_TAKES(data, fit->rows)
bool rws_glm_has_link(const rws_glm* fit, bool residuals, const double* data);
/* The multipliers of the columns of the QR matrix 'qr' if it is the one
   of the fit being written and its linear predictors may be their
   product: 'out' has room for one a column. */
RWS_TAKES(out, columns)
bool rws_glm_multipliers(rws_writer* w, const double* qr, size_t rows, size_t columns, double* out);
/* The weights of the fit being written if 'qr' is its matrix, or NULL:
   they may be the squares of its scales. */
const double* rws_glm_weights(rws_writer* w, const double* qr, size_t rows, size_t columns);
/* For tests: the machine that fused steps are computed as on, this one,
   one whose processor has no FMA instructions, one whose fma() rounds
   twice, one whose loops of four steps round the other way, or one that
   has no loop whose steps round once, and so refuses fused steps. All but
   this one compute the other steps as on a processor without AVX. */
typedef enum rws_qr_machine {
  RWS_QR_THIS_MACHINE,
  RWS_QR_WITHOUT_FMA,
  RWS_QR_FMA_ROUNDS_TWICE,
  RWS_QR_FOUR_ROUND_OTHERWISE,
  RWS_QR_NEVER_ROUNDS_ONCE
} rws_qr_machine;
/* Sets the machine that fused steps are computed as on, and returns what
   it was. */
rws_qr_machine rws_qr_test_machine(rws_qr_machine machine);
/* For tests: whether steps that round twice are taken four at a time with
   AVX here, and now. */
bool rws_qr_takes_avx(void);
/* fma(x[i], y[i], z[i]) as the fused steps compute it, into 'out'. */
RWS_TAKES(x, n) RWS_TAKES(y, n) RWS_TAKES(z, n) RWS_TAKES(out, n)
void rws_qr_fma(const double* x, const double* y, const double* z, double* out, size_t n);

/*
 * A matrix times another as the reference dgemm computes it, and dgemv a
 * product of one column: each column of the result starts at zero and
 * takes, for each column of the source in order, that column times one
 * element of the factor, by steps that round once ('fused') or twice.
 * Where the product has them, each column of the source first has its
 * center subtracted and is then divided by its scale, as sweep() and
 * scale() leave it.
 */
typedef struct rws_product {
  const void* source RWS_HAS(rows * terms * width); /* 'rows' by 'terms', in column order */
  unsigned width RWS_WHERE(width == 4 || width == 8); /* bytes per element */
  size_t rows;
  size_t terms;         /* the columns of the source and the rows of the factor */
  size_t columns;       /* of the factor and of the result */
  const double* factor RWS_HAS(terms * columns);
  const double* center RWS_HAS(terms); /* one for each column of the source, or NULL */
  const double* scale RWS_HAS(terms);
  bool fused;
} rws_product;

/* The most rows that one call computes, which a caller looks for an
   interrupt between, and the doubles of working space that it takes. */
#define RWS_PRODUCT_ROWS 1024
#define RWS_PRODUCT_WORK (4 * RWS_PRODUCT_ROWS)

/*
 * 'count' rows of the product from row 'first' on, into 'out': column j
 * starts 'stride' doubles after column j - 1. False, with nothing
 * computed, where the steps or a division do not round here and now as a
 * file says they do: see rws_qr_exact().
 */
RWS_TAKES(work, RWS_PRODUCT_WORK)
RWS_TAKES(out, m->columns ? (m->columns - 1) * stride + count : 0)
RWS_REQUIRES(first <= m->rows && count <= m->rows - first)
bool rws_product_rows(const rws_product* m, size_t first, size_t count, double* out, size_t stride, double* work);

/* What rws_plan_product() found: the terms of the product, which point
   into the extended key history and into the list being written, and
   where a reader finds them. */
typedef struct rws_product_plan {
  rws_product product;
  unsigned source; /* the slot of the source */
  int factor;      /* the slot of the factor, or -1 if the product carries it */
  size_t cost;     /* what it writes, at most */
} rws_product_plan;

/* Whether the 'rows' by n / rows doubles of 'data' are such a product of
   a matrix that the stream holds, to the bit, and take less written as
   one than as blocks. */
bool rws_plan_product(rws_writer* w, const double* data, size_t n, size_t rows, rws_product_plan* plan);

/* The elements of the longest list whose vectors are looked at for the
   factor, the center and the scale of a product. A fit is a short list,
   and every matrix of a long one would look at all of it. */
#define RWS_PRODUCT_LIST 64

/* A band of the result is computed beside the matrix to compare the two,
   so a wider result would take more working space than it is worth. A
   reader refuses one: a replay takes a step for each element of the source
   and column of the result, however few bytes the stream has of either. */
#define RWS_PRODUCT_MAX_COLUMNS 4096

/* The vector that holds the data of a vector 'x', where it takes no code
   to see: 'x' if it is not ALTREP, the vector inside one of R's own
   wrappers, which has the attributes that 'x' was given, and NULL
   otherwise. */
RWS_PLAIN SEXP rws_plain_data(SEXP x);
RWS_TAKES(name, size) bool rws_own_altrep_name(const char* name, size_t size);
bool rws_has_class_wrapper(rws_writer* w, SEXP x, bool unknown);
void rws_write_product(rws_writer* w, const rws_product_plan* plan, const double* data, size_t n);
bool rws_string_may_change(SEXP string);
void rws_note_coefficients(rws_writer* w, SEXP fit);
RWS_TAKES(data, n)
bool rws_plan_prediction(rws_writer* w, const double* data, size_t n);
RWS_TAKES(data, n)
void rws_write_prediction(rws_writer* w, const double* data, size_t n);
int rws_find_transpose(const rws_payloads* cache, uint8_t kind, const uint8_t* data, size_t size, size_t rows);
RWS_TAKES(source, n * width) RWS_TAKES(out, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows > 0 && n == rows * (n / rows)) RWS_REQUIRES(n <= R_XLEN_T_MAX)
void rws_read_transpose(const uint8_t* source, uint8_t* out, size_t n, size_t rows, unsigned width);
RWS_TAKES(out, n * width) RWS_TAKES(source, rows * width) RWS_TAKES(index, n)
RWS_TAKES_RANGE(index, 0, rows)
void rws_gather(uint8_t* out, const uint8_t* source, const uint32_t* index, size_t n, unsigned width
                RWS_GHOST(, size_t rows));
/* The slot of a winning mask, or -1. Even a losing trial can add a mask.
   'literal' is what the blocks take, or zero if that is not known; or what
   the column takes 'coded' from its contexts. */
int rws_plan_mask(rws_writer* w, const uint8_t* data, size_t n, uint8_t kind, size_t literal, bool coded);
/* The reader keeps a new mask of every literal, in blocks or coded. Call
   this for one that is written, and not for a plan that is dropped. */
void rws_keep_planned_mask(rws_writer* w);
void rws_write_masked(rws_writer* w, const uint8_t* data, unsigned width, int slot);

static inline void rws_put_u8(rws_writer* w, uint8_t value)
{
  if (RWS_UNLIKELY(w->size == w->capacity))
    rws_writer_reserve(w, 1);

  w->buffer[w->size++] = value;
}

/* Write 'value' as a varint at 'p', where there is room for RWS_VARINT_MAX
   bytes. Return the number written, or the end pointer below. */
RWS_TAKES(p, RWS_VARINT_MAX) RWS_RETURNS_AT_MOST(RWS_VARINT_MAX)
static inline size_t rws_write_varint(uint8_t* p, uint64_t value)
{
  uint8_t* start = p;
  while (value >= 0x80) {
    *p++ = (uint8_t) (value | 0x80);
    value >>= 7;
  }
  *p++ = (uint8_t) value;
  return (size_t) (p - start);
}

RWS_TAKES(p, RWS_VARINT_MAX) RWS_ADVANCES_AT_MOST(p, RWS_VARINT_MAX)
static inline uint8_t* rws_encode_varint(uint8_t* p, uint64_t value)
{
  return p + rws_write_varint(p, value);
}

/* Check the two paths through reserve once, before inlining at each call. */
RWS_GHOST(RWS_NOINLINE)
static inline void rws_put_varint(rws_writer* w, uint64_t value)
{
  if (RWS_UNLIKELY(w->capacity - w->size < RWS_VARINT_MAX))
    rws_writer_reserve(w, RWS_VARINT_MAX);

  uint8_t* end = rws_encode_varint(w->buffer + w->size, value);
  w->size = (size_t) (end - w->buffer);
}

void rws_write_header(rws_writer* w, uint8_t content);
void rws_write_object(rws_writer* w, SEXP object);

/* The names of the bindings that a workspace is saved with, sorted. */
SEXP rws_workspace_names(SEXP env);

/* Write the bindings of the environment that a workspace is saved from. */
void rws_write_workspace(rws_writer* w, SEXP env);

/*
 * The name of this session's native encoding, as R's serialization records
 * it, or an empty string if that cannot be found out or does not fit in
 * 'size' bytes.
 */
RWS_TAKES(name, size) RWS_REQUIRES(size > 0)
void rws_native_encoding(char* name, size_t size);

/* ---- reader ---- */

#define RWS_PAGE_SIZE 4096

/* Once there is a directory, every page has its full size. */
typedef struct rws_string_page {
  const SEXP* strings RWS_HAS(RWS_PAGE_SIZE);
} rws_string_page;

/* The first page grows up to 4096 entries. After that only the directory
   of pages grows. Both the current page and the directory are R vectors. */
typedef struct rws_id_table {
  SEXP page;        /* the page being filled */
  SEXP pages;       /* NULL until a second page is needed */
  R_xlen_t count RWS_AT_MOST(capacity);
  R_xlen_t capacity RWS_AT_MOST(R_XLEN_T_MAX)
    RWS_WHERE(capacity <= RWS_PAGE_SIZE || capacity <= room * RWS_PAGE_SIZE);
  size_t room RWS_AT_MOST(2 * R_XLEN_T_MAX / RWS_PAGE_SIZE); /* pages in the directory */

  /* The string table caches the pointers returned by STRING_PTR_RO(). */
  const SEXP* first RWS_HAS(capacity < RWS_PAGE_SIZE ? capacity : RWS_PAGE_SIZE);
  rws_string_page* directory RWS_OWNED RWS_HAS(room);
} rws_id_table;

/* A completed object that still reaches an unfinished one; see settle_reach(). */
typedef struct rws_reach_node {
  R_xlen_t highest; /* see reached() */
  size_t start;     /* its entries in rws_reach.entries */
  size_t count;
} rws_reach_node;

typedef struct rws_reach_frame {
  size_t slot;
  size_t next;
} rws_reach_frame;

/* What objects reach other than through a reference object, by id. */
typedef struct rws_reach {
  R_xlen_t* pending RWS_OWNED RWS_HAS(pending_capacity); /* for the objects being read, innermost last */
  size_t n_pending RWS_AT_MOST(pending_capacity);
  size_t pending_capacity;
  R_xlen_t* entries RWS_OWNED RWS_HAS(entries_capacity); /* for completed objects */
  size_t n_entries RWS_AT_MOST(entries_capacity);
  size_t entries_capacity;
  rws_reach_node* nodes RWS_OWNED RWS_HAS(node_capacity); /* in the order the objects were completed in */
  size_t n_nodes RWS_AT_MOST(node_capacity);
  size_t node_capacity;
  size_t* places RWS_OWNED RWS_HAS(places_capacity); /* by id, where its node is; set only if it has one */
  size_t places_capacity;
  rws_reach_frame* stack RWS_OWNED RWS_HAS(stack_capacity); /* for update_reach() */
  size_t stack_capacity;
} rws_reach;

/* File buffering is tunable. The compressed writer stages one block,
   and the reader must be able to fetch a whole stored block at once. */
#define RWS_IO_BUFFER_SIZE ((size_t) 1 << 18)
#define RWS_INPUT_BUFFER_SIZE \
  (RWS_IO_BUFFER_SIZE < RWS_BLOCK_SIZE ? RWS_BLOCK_SIZE : RWS_IO_BUFFER_SIZE)

RWS_CONSTANT(RWS_INPUT_BUFFER_SIZE)
RWS_CONSTANT(RWS_HEADER_SIZE)
RWS_CONSTANT(RWS_STAT_COUNT)

#define RWS_READER_TABLES 5

/* An object or pairlist tail left packed. See read_required(). */
typedef struct rws_unrestored {
  R_xlen_t id;
  SEXP detail; /* class in the string table if skipped, otherwise its failure note */
  size_t tail; /* one-based index of a pairlist's tail in this table */
  const char* role; /* what needs the pairlist while it is still open */
} rws_unrestored;

typedef struct rws_reader {
  const uint8_t* cur RWS_POINTS_INTO(buffer) RWS_POINTS_INTO(decoded) RWS_UNTIL(end);
  const uint8_t* end RWS_POINTS_INTO(buffer) RWS_POINTS_INTO(decoded);

  FILE* file RWS_OWNED; /* NULL when reading from memory */
  uint8_t* buffer RWS_OWNED RWS_HAS(RWS_VALUE(RWS_INPUT_BUFFER_SIZE)); /* input read from the file */

  /* Reading a file: the bytes before its digest, how many of them have been
     read, and the header up to the end of its bitmap, which is hashed after
     the rest. See RWS_DIGEST_SIZE. */
  uint64_t stream_size;
  uint64_t offset;
  rws_hash* hash RWS_OWNED;
  uint8_t header[RWS_HEADER_MAX];
  size_t header_size;

  /* For rws_reader_check_ahead(): what it reads the rest of the file
     into, the hash of the whole file, and whether it has compared that
     with the digest. */
  uint8_t* rest RWS_OWNED RWS_HAS(RWS_VALUE(RWS_INPUT_BUFFER_SIZE));
  rws_hash* rest_hash RWS_OWNED;
  bool checked_ahead;

  /* Reading memory: where it starts. */
  const uint8_t* data;
  uint8_t* scratch RWS_OWNED RWS_HAS(scratch_capacity); /* for spans too large for the buffer */
  size_t scratch_capacity;

  /* Bytes decoded from blocks since the last look for an interrupt. */
  size_t unpolled;

  /* The size of the input as it is stored. */
  uint64_t raw_size;
  uint64_t hash_table_used; /* chains retained across all hashed environments */

  /* No more than this many bytes can follow the header once decoded. */
  uint64_t input_size;
  uint64_t claimed; /* how many of them the counts read so far take up; see rws_claim_count() */

  /* Set by rws_reader_start_blocks(): 'cur' and 'end' then delimit decoded
     bytes in 'decoded', and 'raw_cur' and 'raw_end' the input not yet
     decoded, which is in 'buffer' or in the memory being read. Only the
     outer reader switches to blocks. It has the full work area then. */
  bool blocks RWS_AT_MOST(work_room / (RWS_BLOCK_SIZE + RWS_PACK_SLACK));
  bool frame_cells;  /* RWS_ENV_CELLS is allowed */
  bool promise_state; /* nonzero PRSEEN is allowed */
  bool shadowed;     /* RWS_BINDING_DUPLICATES is allowed */
  bool dictionaries; /* RWS_STR_DICT is allowed */
  rws_features block_versions;
  bool chunks;       /* zero-size marker for a chunked dictionary */
  rws_histories histories;
  rws_recycled recycled; /* of the vector being read, which holds the tables until it is read */
  bool custom;       /* RWS_CUSTOM is allowed */
  bool no_unwrap;    /* keep the saved values without looking up methods */
  SEXP wrapper_failures; /* see rws_note_failure(), or NULL to signal errors */
  rws_unrestored* unrestored RWS_OWNED RWS_HAS(unrestored_capacity);
  size_t n_unrestored RWS_AT_MOST(unrestored_capacity);
  size_t unrestored_capacity;
  R_xlen_t item_id;  /* of the last RWS_REF or RWS_CUSTOM, or a pairlist's tail (-1 if neither) */
  const uint8_t* raw_cur RWS_POINTS_INTO(buffer) RWS_UNTIL(raw_end);
  const uint8_t* raw_end RWS_POINTS_INTO(buffer);
  uint8_t* decoded RWS_OWNED RWS_HAS(RWS_VALUE(RWS_INPUT_BUFFER_SIZE) + RWS_BLOCK_SIZE);
  uint8_t* records RWS_OWNED RWS_HAS(2 * RWS_BLOCK_SIZE);
  RWS_GHOST(size_t work_room RWS_FIXED;)
  uint8_t* work RWS_OWNED RWS_HAS(work_room); /* a decompressed block with its filter still to undo */
  rws_prefix prefix;
  rws_zstd_decoder* decoder RWS_OWNED;
  uint32_t* codes RWS_OWNED RWS_HAS(RWS_BLOCK_SIZE / 4); /* for rws_unpack() */

  SEXP tables;      /* protected list of RWS_READER_TABLES: the two tables, the roots,
                       target_names and histories.lenders */
  rws_id_table objects;
  rws_id_table strings;
  uint8_t* object_bits RWS_OWNED RWS_HAS(object_bits_size); /* two per object id: unfinished, and has a node; see open_object() */
  size_t object_bits_size; /* in bytes */
  R_xlen_t* open_ids RWS_OWNED RWS_HAS(open_capacity); /* the ids set there, in the order they were opened */
  size_t* open_reach RWS_OWNED RWS_HAS(open_capacity); /* reach.n_pending when each was opened */
  size_t n_open RWS_AT_MOST(open_capacity);
  size_t open_capacity;
  R_xlen_t open_from;    /* older ids are reachable through a reference object */
  rws_reach reach;
  SEXP roots;       /* the objects that are being read; see keep() */
  R_xlen_t n_roots;

  SEXP root_env;    /* RWS_ROOT_ENV resolves to this; NULL when reading an object */
  SEXP unlocked;    /* workspace binding to lock again if assignment fails */
  SEXP target_names; /* NULL until shadowed_by_name() lists them */
  struct rws_filling* filling;       /* lists whose elements are being read; see read_list() */
  rws_kept_qr kept_qr;               /* of the last replayed QR matrix that kept anything */


  /* The variable of a workspace that is being read, for a message. */
  const char* variable;

  /* The reader that this one takes a block inside a block for, or NULL.
     Only the outer one is closed, so only it has the two fields below. */
  struct rws_reader* outer;

  /* What rws_default_arithmetic() has to put back at the end. */
  rws_arithmetic arithmetic;
  bool changed_arithmetic;

  /* For strings in the native encoding of a session whose encoding was
     another one than this session's; see read_native_string(). */
  char encoding[RWS_ENCODING_MAX + 1];
  bool translate;
  cetype_t native_mark;
  void* to_native; /* iconv descriptors: NULL until needed, -1 if there is none */
  void* to_utf8;
  bool warned_untranslatable;
  char* translated RWS_OWNED;
  size_t translated_capacity;
} rws_reader;

/* ---- stream and block format ---- */

RWS_TAKES(bytes, RWS_VALUE(RWS_HEADER_SIZE)) void rws_encode_header(uint8_t* bytes, const rws_writer* w);

/* The flags and extensions that this build reads. */
rws_features rws_known_features(void);

/*
 * The content byte and the required features of a stream of a format
 * version that this build reads, whether or not it has the features.
 * 'beyond' is set to the position, from one, of the first byte of the
 * bitmap past this build's feature words that requires anything, or to
 * zero.
 */
RWS_TAKES(content, 1) rws_features rws_scan_header(rws_reader* r, uint8_t* content, unsigned* beyond);
rws_header rws_decode_header(rws_reader* r);

RWS_REQUIRES(n <= RWS_VALUE(RWS_INPUT_BUFFER_SIZE))
RWS_MOVES(r->buffer) RWS_ENSURES_IF_TRUE(r->raw_end - r->raw_cur >= n)
bool rws_raw_fill(rws_reader* r, size_t n);
RWS_TAKES(data, n) void rws_raw_read(rws_reader* r, uint8_t* data, size_t n);
uint8_t rws_raw_u8(rws_reader* r);
RWS_GHOST(__attribute__((const))) unsigned rws_filter_width(unsigned filter);

rws_features rws_block_version(const rws_encoding* best, const rws_packing* plan);
RWS_TAKES(header, RWS_BLOCK_HEADER_MAX) RWS_RETURNS_AT_MOST(RWS_BLOCK_HEADER_MAX)
size_t rws_encode_block_header(uint8_t* header, size_t n, const rws_encoding* chosen, const rws_packing* packing);
RWS_ENSURES(b->codec == RWS_CODEC_STORED || b->stored_size > 0)
RWS_ENSURES(b->size <= RWS_BLOCK_SIZE) RWS_ENSURES(b->filtered_size <= 8 * RWS_BLOCK_SIZE)
void rws_read_block_header(rws_reader* r, rws_block* b);
/* What is decompressed into the work area has to fit there, along with what
   unpacking reads past it. Only a block that is in no other can need all of it. */
RWS_TAKES(dest, b->size) RWS_STEADY(b) RWS_REQUIRES(b->codec == RWS_CODEC_STORED || b->stored_size > 0)
RWS_REQUIRES(b->filter == RWS_FILTER_NONE || r->work_room >= b->filtered_size + RWS_PACK_SLACK)
RWS_REQUIRES(b->filter < RWS_FILTER_FLOAT32 || b->filter > RWS_FILTER_COLUMNS8 || r->work_room >= b->size)
RWS_REQUIRES(b->codec <= RWS_CODEC_ZSTD || r->work_room >= RWS_BLOCK_SIZE)
RWS_REQUIRES(b->codec != RWS_CODEC_RECORDS || r->work_room >= RWS_BLOCK_SIZE + RWS_PACK_SLACK)
void rws_read_block_data(rws_reader* r, const rws_block* b, uint8_t* dest);
void rws_account_method(rws_diagnostics* stats, const rws_encoding* chosen, size_t size);
RWS_REQUIRES(method <= RWS_DECIMAL_PREDICTION)
RWS_RETURNS_AT_MOST(RWS_VALUE(RWS_STAT_COUNT) - 1) unsigned rws_prediction_stat(unsigned method);

typedef struct rws_matrix_dimensions {
  size_t rows;
  size_t columns;
  size_t distinct;
} rws_matrix_dimensions;

RWS_ENSURES(shape->rows > 0 && shape->rows <= RWS_WIDE_MAX_ROWS)
size_t rws_wide_shape(rws_reader* r, rws_matrix_dimensions* shape, unsigned width);
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows > 0 && rows <= RWS_WIDE_MAX_ROWS && n <= R_XLEN_T_MAX)
void rws_read_wide(rws_reader* r, uint8_t* data, size_t n, unsigned width, size_t rows);
RWS_ENSURES(shape->rows >= RWS_MATRIX_MIN_ROWS && shape->rows <= RWS_MATRIX_MAX_ROWS && shape->distinct <= shape->rows)
RWS_ENSURES(result <= RWS_MATRIX_MAX_BYTES && result == shape->rows * shape->columns)
size_t rws_matrix_shape(rws_reader* r, rws_matrix_dimensions* shape, unsigned width);
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(rows > 0)
RWS_REQUIRES(n == rows * columns && distinct <= rows && rows <= RWS_MATRIX_MAX_ROWS)
RWS_REQUIRES(n <= RWS_MATRIX_MAX_BYTES)
void rws_read_matrix(
  rws_reader* r,
  uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  size_t columns,
  size_t distinct
);
RWS_ENSURES(shape->columns >= 1 && shape->columns <= RWS_QR_MAX_COLUMNS && shape->columns < shape->rows)
RWS_ENSURES(result == shape->rows * shape->columns)
size_t rws_qr_shape(rws_reader* r, rws_matrix_dimensions* shape);
RWS_TAKES(data, rows * p) RWS_REQUIRES(p >= 1 && p <= RWS_QR_MAX_COLUMNS && p < rows)
RWS_REQUIRES(rows * p <= R_XLEN_T_MAX)
void rws_read_qr(rws_reader* r, double* data, size_t rows, size_t p);
RWS_TAKES(data, n) RWS_REQUIRES(n <= R_XLEN_T_MAX)
void rws_read_fit(rws_reader* r, double* data, size_t n);
/* The element of the list being read that a place leads to. */
SEXP rws_fit_part(rws_reader* r);
/* The length of a vector of a glm() fit, after RWS_GLM_MARKER, and the
   vector itself. */
uint64_t rws_glm_shape(rws_reader* r);
RWS_TAKES(data, n)
void rws_read_glm(rws_reader* r, double* data, size_t n);
const rws_mask* rws_mask_shape(rws_reader* r, uint8_t kind);
RWS_TAKES(data, m->rows * width) RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(m->rows > 0)
void rws_read_masked(rws_reader* r, uint8_t* data, const rws_mask* m, unsigned width);
RWS_TAKES(
  data,
  n * (4 * (kind == RWS_VALUE(RWS_LGL) || kind == RWS_VALUE(RWS_INT)) + 8 * (kind == RWS_VALUE(RWS_REAL)))
)
void rws_remember_mask(rws_reader* r, const uint8_t* data, size_t n, uint8_t kind);

void rws_reader_open_file(rws_reader* r, const char* path);
RWS_TAKES(data, size) void rws_reader_open_memory(rws_reader* r, const void* data, size_t size);

void rws_reader_init_tables(rws_reader* r);

/* Read what follows the header, which has just been read, as blocks. */
RWS_INITIALIZES(r, work_room)
RWS_ENSURES(r->work_room == RWS_BLOCK_SIZE + RWS_PACK_SLACK)
void rws_reader_start_blocks(rws_reader* r);
void rws_reader_close(rws_reader* r);

void rws_reader_check_memory(rws_reader* r);
void rws_reader_check_end(rws_reader* r);

/* Compare a file with its digest now, and go on reading from here if they
   match. Call it before running code outside of rws that the file names or
   that is given part of it. Does nothing once a file has matched, or for
   memory, which rws_reader_check_memory() checked. */
void rws_reader_check_ahead(rws_reader* r);

/*
 * Go on with 'exact', which says whether arithmetic here, and now, gives
 * what a file relies on. Other code can have changed how it rounds, or have
 * subnormals flushed to zero, as a shared library linked with -ffast-math
 * can by being loaded. If 'exact' is false, ask again in the default mode,
 * which then stays until rws_reader_close(), and stop if it still is.
 */
#define RWS_NEED_EXACT(r, exact) \
  do { \
    if (!(exact) && !(rws_default_arithmetic(r) && (exact))) \
      rws_inexact(r); \
  } while (0)

bool rws_default_arithmetic(rws_reader* r);
RWS_NORETURN void rws_inexact(const rws_reader* r);

/* Stop because 'what', as it was computed, does not match its hash. */
RWS_NORETURN void rws_not_restored(rws_reader* r, const char* what);

/* Make at least 'n' bytes available at 'cur'; 'n' is at most the buffer capacity. */
RWS_REQUIRES(n <= RWS_VALUE(RWS_INPUT_BUFFER_SIZE) && r->end - r->cur < n)
RWS_MOVES(r->buffer) RWS_ENSURES(r->end - r->cur >= n) void rws_reader_fill(rws_reader* r, size_t n);
RWS_TAKES(data, n) void rws_get_bytes(rws_reader* r, void* data, size_t n);

/* A pointer to the next 'n' bytes, valid until the next read. */
RWS_MOVES(r->scratch) RWS_RETURNS(n) const void* rws_get_span(rws_reader* r, size_t n);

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
 * Check the length of a vector whose elements do not each have input of
 * their own: one that is coded, or made from what was read before. A file
 * can hold many that come to more than 'input_size' together, but no writer
 * makes one that does. Each has its elements before anything else is read,
 * so corrupt input gets no more than one allocated for nothing.
 */
static inline R_xlen_t rws_check_count(const rws_reader* r, uint64_t count, size_t min_size)
{
  if (count > r->input_size / min_size || count > (uint64_t) R_XLEN_T_MAX)
    rws_corrupt("length exceeds input size");

  return (R_xlen_t) count;
}

/*
 * Check a count of things that each take at least 'min_size' bytes of
 * decoded input, and claim those bytes for them. No byte is claimed twice:
 * an item has a tag, which is what a list claims for it, and what the item
 * holds comes after that. So all the counts of a valid stream together fit
 * in its input, and a container can be allocated before its elements are
 * read, however many others are still waiting for theirs.
 */
static inline R_xlen_t rws_claim_count(rws_reader* r, uint64_t count, size_t min_size)
{
  if (count > (r->input_size - r->claimed) / min_size || count > (uint64_t) R_XLEN_T_MAX)
    rws_corrupt("length exceeds input size");

  r->claimed += count * min_size;
  return (R_xlen_t) count;
}

static inline R_xlen_t rws_get_count(rws_reader* r, size_t min_size)
{
  return rws_claim_count(r, rws_get_varint(r), min_size);
}

/* The lines of an earlier matrix that make up the one being read. */
typedef struct rws_selection {
  RWS_GHOST(unsigned width;)
  const uint8_t* source RWS_HAS(source_lines * across * width);
  size_t lines;          /* rows, or columns, of the result */
  size_t source_lines;
  size_t across;         /* the extent that both matrices share */
  unsigned mode;
} rws_selection;

RWS_REQUIRES(width == 4 || width == 8)
RWS_ENSURES(selection->lines > 0 && selection->lines <= selection->source_lines)
RWS_ENSURES(selection->source_lines <= RWS_SELECTION_MAX_LINES && selection->across <= RWS_DERIVED_BUDGET / 4)
RWS_ENSURES(result == selection->lines * selection->across && selection->width == width)
size_t rws_selection_shape(rws_reader* r, unsigned width, rws_selection* selection);
RWS_TAKES(data, selection->lines * selection->across * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(selection->lines > 0 && selection->lines <= selection->source_lines)
RWS_REQUIRES(selection->source_lines <= RWS_SELECTION_MAX_LINES && selection->across <= RWS_DERIVED_BUDGET / 4)
RWS_REQUIRES(selection->width == width)
void rws_read_selection(rws_reader* r, uint8_t* data, const rws_selection* selection, unsigned width);

/* What comes in place of the length of a matrix product: its shape, and
   the terms that the history holds. rws_read_product() reads the others. */
RWS_ENSURES(shape->columns > 0 && shape->columns <= RWS_PRODUCT_MAX_COLUMNS)
RWS_ENSURES(shape->rows <= R_XLEN_T_MAX / shape->columns)
RWS_ENSURES(result == shape->rows * shape->columns && shape->terms <= RWS_DERIVED_BUDGET / 4)
size_t rws_product_shape(rws_reader* r, rws_product* shape, unsigned* flags);
RWS_TAKES(data, n) RWS_REQUIRES(n <= R_XLEN_T_MAX)
RWS_REQUIRES(shape->columns > 0 && shape->columns <= RWS_PRODUCT_MAX_COLUMNS)
RWS_REQUIRES(shape->rows <= R_XLEN_T_MAX / shape->columns)
RWS_REQUIRES(n == shape->rows * shape->columns && shape->terms <= RWS_DERIVED_BUDGET / 4)
void rws_read_product(rws_reader* r, double* data, const rws_product* shape, unsigned flags RWS_GHOST(, size_t n));
RWS_TAKES(data, n)
void rws_read_prediction(rws_reader* r, double* data, size_t n);

/* What comes in place of the length of a vector coded from its contexts. */
typedef struct rws_context_plan {
  size_t rows RWS_AT_MOST(RWS_CONTEXT_MAX_ROWS);
  size_t distinct RWS_AT_MOST(rows);
  size_t coded;
  unsigned model;
  unsigned levels RWS_AT_MOST(RWS_CONTEXT_LEVELS);
  unsigned picks[RWS_CONTEXT_LEVELS];
  const rws_source* key; /* the derived key of its differences, or NULL */
} rws_context_plan;

/* 'kind' is the vector's, or RWS_STR_DICT for the indices of a dictionary. */
RWS_ENSURES(result == shape->rows)
size_t rws_context_shape(rws_reader* r, rws_context_plan* shape, uint8_t kind);
RWS_RETURNS(shape->rows)
const uint32_t* rws_read_context_symbols(rws_reader* r, const rws_context_plan* shape);
RWS_TAKES(symbols, n) RWS_TAKES(ids, levels) RWS_TAKES(size, 1)
RWS_REQUIRES(levels <= RWS_CONTEXT_LEVELS)
uint8_t* rws_context_bytes(const uint32_t* symbols, size_t n, size_t distinct, unsigned model, unsigned levels,
                           const uint32_t* const* ids, size_t* size);
RWS_TAKES(symbols, n) RWS_TAKES(ids, levels) RWS_TAKES(bits, 3)
RWS_REQUIRES(levels <= RWS_CONTEXT_LEVELS)
void rws_context_bits(const uint32_t* symbols, size_t n, size_t distinct, unsigned model, unsigned levels,
                      const uint32_t* const* ids, double limit, double bits[3]);
RWS_TAKES(ids, count)
void rws_context_clustered_ids(uint32_t* ids, size_t count);
RWS_TAKES(data, shape->rows * width) RWS_REQUIRES(width == 4 || width == 8)
void rws_read_contexts(rws_reader* r, const rws_context_plan* shape, uint8_t* data, unsigned width);

size_t rws_row_shape(rws_reader* r, unsigned width, const rws_source** source);
const rws_source* rws_string_row_shape(rws_reader* r);
void rws_read_pins(rws_reader* r);
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
void rws_read_rows(rws_reader* r, uint8_t* data, const rws_source* key, size_t n, unsigned width);

/* What follows the bitmap: the RWS_WRITER_BYTES versions of the writer, and
   with RWS_HEADER_ENCODING in 'flags' the name of its encoding, which goes
   to r->encoding. */
RWS_TAKES(versions, RWS_WRITER_BYTES)
void rws_read_writer(rws_reader* r, uint8_t flags, uint8_t* versions);
RWS_REQUIRES(r != 0)
RWS_INITIALIZES(r, work_room) uint8_t rws_read_header(rws_reader* r);
SEXP rws_read_object(rws_reader* r);
/* A workspace is read in full and the end marker checked before any of
   it is assigned to the environment it is loaded into. */
SEXP rws_read_workspace(rws_reader* r);
SEXP rws_assign_workspace(rws_reader* r, SEXP staged);
void rws_read_end(rws_reader* r);

RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
size_t rws_encode_palette(rws_block_workspace* w, rws_diagnostics* stats, const uint8_t* data,
                          size_t n, unsigned width, size_t budget, uint8_t* dest);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= bytes + RWS_PACK_SLACK) RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_palette(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE)
size_t rws_encode_scales(rws_block_workspace* w, const uint8_t* data, size_t n, uint8_t* dest);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= bytes + RWS_PACK_SLACK)
void rws_decode_scales(rws_reader* r, size_t bytes, size_t n, uint8_t* dest);

RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE)
size_t rws_encode_float32(
  rws_block_workspace* w,
  const uint8_t* data,
  size_t n,
  bool try_keys,
  bool try_lattice,
  const rws_float32_strides* strides,
  rws_search search,
  size_t limit,
  size_t* plain,
  uint8_t* dest,
  uint8_t* scratch
);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= n && r->work_room >= bytes + RWS_PACK_SLACK)
void rws_decode_float32(rws_reader* r, size_t bytes, size_t n, uint8_t* dest);

RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
size_t rws_encode_delta(
  rws_block_workspace* w,
  rws_diagnostics* stats,
  rws_search search,
  const uint8_t* data,
  size_t n,
  unsigned width,
  const rws_packing* plan,
  size_t best,
  uint8_t* dest
);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= bytes + RWS_PACK_SLACK) RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_delta(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

RWS_TAKES(data, n) RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_TAKES(patch, 1)
bool rws_plan_grid(
  rws_block_workspace* w,
  bool allow_patches,
  const uint8_t* data,
  size_t n,
  rws_packing* plan,
  bool* patch
);
RWS_RETURNS_ZERO_OR_AT_LEAST(12)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
size_t rws_encode_patches(rws_block_workspace* w, rws_diagnostics* stats, const uint8_t* data,
                          size_t n, unsigned width, const rws_packing* grid, size_t budget, uint8_t* dest);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= bytes + RWS_PACK_SLACK) RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_patches(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

/* Zstandard writes the last bytes of a frame eight at a time, and gives up
   on one that would fit with up to 18 to spare. How much of 'room' to give
   a frame that has to come under 'best'. */
static inline size_t rws_trial_room(size_t best, size_t room)
{
  return best + 32 < room ? best + 32 : room;
}

/* The same for a frame of up to RWS_BLOCK_SIZE bytes with 'header' bytes
   ahead of it, which count towards 'best'. */
static inline size_t rws_frame_room(size_t best, size_t header)
{
  return rws_trial_room(best, RWS_BLOCK_SIZE) - header;
}

RWS_PRESERVES(w, capacity)
RWS_RETURNS_ZERO_OR_AT_LEAST(16)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE) RWS_TAKES(tried, 1)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
size_t rws_encode_columns(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t budget,
  uint8_t* dest,
  uint8_t* scratch,
  bool* tried
);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= n && r->work_room >= bytes + RWS_PACK_SLACK)
RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_columns(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);
RWS_RETURNS_AT_MOST(RWS_VALUE(RWS_STAT_COUNT) - 1) unsigned rws_column_stat(unsigned method);

RWS_PRESERVES(w, capacity)
RWS_RETURNS_ZERO_OR_AT_LEAST(8)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
RWS_TAKES(tried, 1)
size_t rws_encode_derived(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest, bool* tried);
RWS_TAKES(id, 1)
const uint8_t* rws_change_key(
  const rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t budget,
  uint8_t* id
);
RWS_TAKES(dest, n) RWS_TAKES(key, n) RWS_REQUIRES(r->work_room >= bytes && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_exceptions(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest, const uint8_t* key);
RWS_TAKES(x, rows) RWS_TAKES(out, rows)
bool rws_derived_near(const rws_histories* histories, size_t rows, size_t from, const double* x, double* out);
RWS_PRESERVES(w, capacity)
RWS_RETURNS_ZERO_OR_AT_LEAST(8)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
RWS_TAKES(tried, 1)
size_t rws_encode_sums(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest, bool* tried);
RWS_PRESERVES(w, capacity)
RWS_RETURNS_ZERO_OR_AT_LEAST(8)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE)
size_t rws_encode_recycled(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest);
RWS_TAKES(data, n)
void rws_find_logarithms(rws_writer* w, const double* data, size_t n, size_t columns);
RWS_PRESERVES(w, capacity)
RWS_RETURNS_ZERO_OR_AT_LEAST(8)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
size_t rws_encode_logarithms(rws_writer* w, const uint8_t* data, size_t n, unsigned width, uint8_t* dest);
RWS_TAKES(coded, 8)
bool rws_derived_reaches_past(const rws_histories* histories, const uint8_t* coded, size_t count);
SEXP rws_find_recycled(rws_writer* w, const double* data, size_t n, const rws_array* shape);
void rws_write_recycled(rws_writer* w, SEXP tables, size_t n);
SEXP rws_read_recycled(rws_reader* r, uint64_t* length);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= n && r->work_room >= bytes + RWS_PACK_SLACK)
RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_derived(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

RWS_PRESERVES(w, capacity)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
size_t rws_encode_decimal_prediction(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  const rws_packing* plan,
  uint8_t* dest,
  uint8_t* scratch
);
RWS_PRESERVES(w, capacity)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(n / 8 * 8 == n)
size_t rws_encode_ordered(
  rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t n,
  size_t budget,
  uint8_t* dest
);
RWS_PRESERVES(w, capacity)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(n >= RWS_FILTER_MIN_SIZE && n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
RWS_TAKES(tried, 1)
size_t rws_encode_prediction(
  rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t current,
  size_t budget,
  uint8_t* dest,
  uint8_t* scratch,
  bool* tried
);
RWS_TAKES(dest, n) RWS_REQUIRES(bytes <= n && n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(r->work_room >= n && r->work_room >= bytes + RWS_PACK_SLACK)
RWS_REQUIRES(width == 4 || width == 8)
void rws_decode_prediction(rws_reader* r, size_t bytes, size_t n, unsigned width, uint8_t* dest);

#endif /* RWS_INTERNAL_H */
