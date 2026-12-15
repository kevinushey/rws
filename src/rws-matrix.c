#include "rws-internal.h"

/*
 * An alternative layout for a tall, column-major numeric matrix.
 * After RWS_MATRIX_MARKER come three varints (rows, columns, distinct
 * rows), a zero-based uint32 index for each row, then one column of
 * distinct values at a time. All use the existing numeric block codecs.
 * The index alone restores the order. The reader need not repeat the sort.
 *
 * Bound both the sort and the amount of input that gets a second search.
 * These limits are part of the format. The writer needs two row index
 * arrays and a single column, the reader one index array and one column.
 */
#define MATRIX_MAX_ROWS 524288
#define MATRIX_MAX_COLUMNS 256
#define MATRIX_MAX_BYTES (64u << 20)

static bool valid_shape(uint64_t rows, uint64_t columns, unsigned width)
{
  return rows >= 1024 && rows <= MATRIX_MAX_ROWS &&
         columns >= 2 && columns <= MATRIX_MAX_COLUMNS &&
         rows * columns <= MATRIX_MAX_BYTES / width;
}

/* Order signed integers and binary64 patterns without floating-point
   comparisons. Even signed zeros and distinct NaN payloads sort apart. */
static uint64_t key(const uint8_t* p, unsigned width)
{
  if (width == 4) {
    uint32_t bits;
    memcpy(&bits, p, 4);
    return bits ^ UINT32_C(0x80000000);
  }
  uint64_t bits;
  memcpy(&bits, p, 8);
  uint64_t sign = UINT64_C(1) << 63;
  return bits & sign ? ~bits : bits ^ sign;
}

/* A repeated leading column can make later columns compress better even
   when entire rows are unique. Skip constants in looking for that signal. */
static bool promising(const uint8_t* data, size_t rows, size_t columns, unsigned width)
{
  for (size_t j = 0; j < columns && j < 4; j++, data += rows * width) {
    uint32_t seen[2048] = { 0 };
    size_t count = rows < 2048 ? rows : 2048;
    size_t hits = 0;
    for (size_t i = 0; i < count; i++) {
      size_t row = i * rows / count;
      uint64_t bits = key(data + row * width, width);
      size_t slot = ((bits ^ (bits >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) >> 53;
      if (seen[slot] && key(data + (seen[slot] - 1) * width, width) == bits)
        hits++;
      seen[slot] = (uint32_t) row + 1;
    }
    if (hits != count - 1)
      return hits >= 4;
  }
  return false;
}

static int compare_rows(const uint8_t* data, size_t n, size_t rows, unsigned width, int a, int b)
{
  for (size_t j = 0; j < n; j += rows) {
    uint64_t x = key(data + (j + a) * width, width);
    uint64_t y = key(data + (j + b) * width, width);
    if (x != y)
      return x < y ? -1 : 1;
  }
  return 0;
}

/* Merge row numbers, then reuse the two buffers for the dictionary's
   representatives and the inverse mapping. The block trials account for
   interrupt polling. Running R event hooks here could change the rows. */
static size_t index_rows(const uint8_t* data, size_t n, size_t rows, unsigned width,
                         int* order, int* index)
{
  for (size_t i = 0; i < rows; i++)
    order[i] = (int) i;

  for (size_t step = 1; step < rows; step *= 2) {
    for (size_t start = 0; start < rows; start += step * 2) {
      size_t mid = start + step < rows ? start + step : rows;
      size_t end = mid + step < rows ? mid + step : rows;
      size_t a = start, b = mid;
      for (size_t i = start; i < end; i++) {
        if (b == end || (a < mid && compare_rows(data, n, rows, width, order[a], order[b]) <= 0))
          index[i] = order[a++];
        else
          index[i] = order[b++];
      }
    }
    memcpy(order, index, rows * sizeof(int));
  }

  size_t distinct = 0;
  for (size_t i = 0; i < rows; i++) {
    int row = order[i];
    if (!distinct || compare_rows(data, n, rows, width, order[distinct - 1], row))
      order[distinct++] = row;
    index[row] = (int) distinct - 1;
  }
  return distinct;
}

static void gather(const uint8_t* data, const int* order, size_t distinct, unsigned width, uint8_t* out)
{
  for (size_t i = 0; i < distinct; i++)
    memcpy(out + i * width, data + order[i] * width, width);
}

/* A wide matrix has only a few interleaved rows. Separate them in
   blocks of at most RWS_BLOCK_SIZE bytes, keeping one block of scratch
   space regardless of row length. Only the original vector participates
   in prediction histories. */
static bool wide_shape(uint64_t rows, uint64_t columns, unsigned width)
{
  return rows >= 2 && rows <= 16 && columns && columns <= MATRIX_MAX_BYTES / width / rows;
}

/* If at least one row spans a much smaller range than the matrix,
   packing it separately can save several bits per element. */
static bool narrow_row(const uint8_t* data, size_t rows, size_t columns)
{
  int64_t low = INT32_MAX, high = INT32_MIN, narrow = INT64_MAX;
  for (size_t i = 0; i < rows; i++) {
    int64_t min = INT32_MAX, max = INT32_MIN;
    for (size_t j = 0; j < 64; j++) {
      int32_t x;
      memcpy(&x, data + 4 * (i + rows * (j * columns / 64)), 4);
      if (x == INT32_MIN)
        continue;
      min = x < min ? x : min;
      max = x > max ? x : max;
    }
    low = min < low ? min : low;
    high = max > high ? max : high;
    if (min <= max && max - min < narrow)
      narrow = max - min;
  }
  return narrow != INT64_MAX && 4 * narrow < high - low;
}

static size_t wide_blocks(rws_writer* w, const uint8_t* data, size_t rows, size_t columns,
                          unsigned width, uint8_t* block, size_t limit)
{
  size_t size = 0;
  for (size_t i = 0; i < rows; i++) {
    for (size_t j = 0; j < columns;) {
      size_t count = columns - j;
      if (count > RWS_BLOCK_SIZE / width)
        count = RWS_BLOCK_SIZE / width;
      for (size_t k = 0; k < count; k++)
        memcpy(block + k * width, data + (i + (j + k) * rows) * width, width);
      if (limit) {
        size += rws_matrix_cost(w, block, count * width, width);
        if (size >= limit)
          return size;
      } else {
        rws_matrix_blocks(w, block, count * width, width);
      }
      j += count;
    }
  }
  return size;
}

static bool write_wide(rws_writer* w, const uint8_t* data, size_t n, unsigned width,
                       size_t rows, size_t columns)
{
  if (n * width < RWS_BLOCK_SIZE || columns < 1024 ||
      (w->try_matrix_rows == RWS_SAMPLE && (width != 4 || !narrow_row(data, rows, columns))))
    return false;

  /* Both trials process the same bytes as the winning layout. While
     events are deferred, count only the blocks we actually emit. An
     extra poll could otherwise discard earlier payload candidates. */
  size_t unpolled = w->unpolled;
  bool pending = w->poll_pending;
  size_t literal = rws_matrix_cost(w, data, n * width, width);
  size_t predict = w->predict_rows, keys = w->column_rows, derived = w->derived_rows;
  w->predict_rows = w->column_rows = w->derived_rows = 0;
  SEXP scratch = PROTECT(Rf_allocVector(RAWSXP, RWS_BLOCK_SIZE));
  size_t size = wide_blocks(w, data, rows, columns, width, RAW(scratch), literal);
  if (w->defer_poll) {
    w->unpolled = unpolled;
    w->poll_pending = pending;
  }
  bool smaller = size + 3 * RWS_VARINT_MAX < literal && n * width <= size * (uint64_t) RWS_MAX_EXPANSION;
  if (smaller) {
    w->versions |= RWS_VERSION_WIDE;
    rws_put_varint(w, RWS_WIDE_MARKER);
    rws_put_varint(w, rows);
    rws_put_varint(w, columns);
    rws_category(w, RWS_STAT_numeric);
    rws_writer_flush(w, 1);
    wide_blocks(w, data, rows, columns, width, RAW(scratch), 0);
  }
  UNPROTECT(1);
  w->predict_rows = predict;
  w->column_rows = keys;
  w->derived_rows = derived;
  return smaller;
}

size_t rws_wide_shape(rws_reader* r, size_t* rows, unsigned width)
{
  uint64_t nr = rws_get_varint(r);
  uint64_t nc = rws_get_varint(r);
  if (!wide_shape(nr, nc, width))
    rws_corrupt("invalid wide matrix dimensions");
  *rows = (size_t) nr;
  return (size_t) (nr * nc);
}

void rws_read_wide(rws_reader* r, uint8_t* data, size_t n, unsigned width, size_t rows)
{
  size_t columns = n / rows;
  size_t capacity = columns < RWS_BLOCK_SIZE / width ? columns : RWS_BLOCK_SIZE / width;
  SEXP scratch = PROTECT(Rf_allocVector(RAWSXP, capacity * width));
  uint8_t* block = RAW(scratch);
  for (size_t i = 0; i < rows; i++) {
    for (size_t j = 0; j < columns;) {
      size_t count = columns - j < capacity ? columns - j : capacity;
      rws_get_bytes(r, block, count * width);
      for (size_t k = 0; k < count; k++)
        memcpy(data + (i + (j + k) * rows) * width, block + k * width, width);
      j += count;
    }
  }
  UNPROTECT(1);
}

bool rws_write_matrix(rws_writer* w, const uint8_t* data, size_t n, unsigned width, SEXP dim)
{
  if (TYPEOF(dim) != INTSXP || ALTREP(dim) || XLENGTH(dim) != 2)
    return false;
  const int* shape = DATAPTR_RO(dim);
  size_t rows = (size_t) shape[0], columns = (size_t) shape[1];
  if (wide_shape(rows, columns, width) && rows * columns == n)
    return write_wide(w, data, n, width, rows, columns);
  if (!valid_shape(rows, columns, width) || rows * columns != n ||
      !promising(data, rows, columns, width))
    return false;

  /* A binary matrix can have many repeated values but very few repeated
     rows. In balanced mode spare the sort and scratch space if ordinary
     blocks already take less than two bits per element. */
  size_t literal = rws_matrix_cost(w, data, n * width, width);
  if (w->try_matrix_rows == RWS_SAMPLE && literal * 4 < n)
    return false;

  SEXP numbers = PROTECT(Rf_allocVector(INTSXP, 2 * rows));
  SEXP scratch = PROTECT(Rf_allocVector(RAWSXP, rows * width));
  int* order = INTEGER(numbers);
  int* index = order + rows;
  uint8_t* column = RAW(scratch);
  size_t distinct = index_rows(data, n, rows, width, order, index);

  /* Neither the map nor the shortened columns are standalone R vectors.
     Only the complete, untransformed matrix enters the three histories. */
  size_t predict = w->predict_rows, keys = w->column_rows, derived = w->derived_rows;
  w->predict_rows = w->column_rows = w->derived_rows = 0;
  size_t size = rws_matrix_cost(w, (const uint8_t*) index, rows * 4, 4);
  for (size_t j = 0; j < n && size < literal; j += rows) {
    gather(data + j * width, order, distinct, width, column);
    size += rws_matrix_cost(w, column, distinct * width, width);
  }

  /* Allow for all four varints in the surrounding metadata. Respect the
     reader's expansion bound even for exceptionally repetitive matrices. */
  bool smaller = size + 4 * RWS_VARINT_MAX < literal && n * width <= size * (uint64_t) RWS_MAX_EXPANSION;
  if (smaller) {
    w->versions |= RWS_VERSION_MATRIX_ROWS;
    rws_put_varint(w, RWS_MATRIX_MARKER);
    rws_put_varint(w, rows);
    rws_put_varint(w, columns);
    rws_put_varint(w, distinct);
    rws_category(w, RWS_STAT_numeric);
    rws_writer_flush(w, 1);
    rws_matrix_blocks(w, (const uint8_t*) index, rows * 4, 4);
    for (size_t j = 0; j < n; j += rows) {
      gather(data + j * width, order, distinct, width, column);
      rws_matrix_blocks(w, column, distinct * width, width);
    }
  }
  w->predict_rows = predict;
  w->column_rows = keys;
  w->derived_rows = derived;
  UNPROTECT(2);
  return smaller;
}

size_t rws_matrix_shape(rws_reader* r, size_t* rows, size_t* distinct, unsigned width)
{
  uint64_t nr = rws_get_varint(r);
  uint64_t nc = rws_get_varint(r);
  uint64_t count = rws_get_varint(r);
  if (!valid_shape(nr, nc, width) || count == 0 || count > nr)
    rws_corrupt("invalid matrix row counts");
  *rows = (size_t) nr;
  *distinct = (size_t) count;
  return (size_t) (nr * nc);
}

void rws_read_matrix(rws_reader* r, uint8_t* data, size_t n, unsigned width, size_t rows, size_t distinct)
{
  SEXP numbers = PROTECT(Rf_allocVector(INTSXP, rows));
  SEXP scratch = PROTECT(Rf_allocVector(RAWSXP, distinct * width));
  int* index = INTEGER(numbers);
  uint8_t* column = RAW(scratch);
  rws_get_bytes(r, index, rows * 4);
  for (size_t i = 0; i < rows; i++)
    if ((unsigned) index[i] >= distinct)
      rws_corrupt("invalid matrix row index");

  for (size_t j = 0; j < n; j += rows) {
    rws_get_bytes(r, column, distinct * width);
    for (size_t i = 0; i < rows; i++)
      memcpy(data + (j + i) * width, column + index[i] * width, width);
    r->unpolled += (rows - distinct) * width;
    rws_reader_poll(r);
  }
  UNPROTECT(2);
}
