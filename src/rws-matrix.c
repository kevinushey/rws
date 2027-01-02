#include <stdlib.h>

#include "rws-internal.h"

/*
 * An alternative layout for a tall, column-major numeric matrix, or for
 * any other integer or double vector taken as a single column.
 * After RWS_MATRIX_MARKER come three varints (rows, columns, distinct
 * rows), a zero-based uint32 index for each row, then one column of
 * distinct values at a time. All use the existing numeric block codecs.
 * The index alone restores the order. The reader need not repeat the sort.
 * A single column can also name an earlier dictionary (see rws-format.h).
 *
 * Bound both the sort and the amount of input that gets a second search.
 * These limits are part of the format. The writer needs two row index
 * arrays and 24 bytes a row to number the rows in, which then hold one
 * column. The reader needs one index array and one column.
 */
RWS_ENSURES_IF_TRUE(rows >= RWS_MATRIX_MIN_ROWS && rows <= RWS_MATRIX_MAX_ROWS && columns >= 1)
RWS_ENSURES_IF_TRUE(rows * columns <= RWS_MATRIX_MAX_BYTES)
static bool valid_shape(uint64_t rows, uint64_t columns, unsigned width)
{
  return rows >= RWS_MATRIX_MIN_ROWS && rows <= RWS_MATRIX_MAX_ROWS &&
         columns >= 1 && columns <= RWS_MATRIX_MAX_COLUMNS &&
         rows * columns <= RWS_MATRIX_MAX_BYTES / width;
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
RWS_TAKES(data, rows * columns * width)
RWS_REQUIRES(rows >= RWS_MATRIX_MIN_ROWS && rows <= RWS_MATRIX_MAX_ROWS)
RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(rows * columns <= RWS_MATRIX_MAX_BYTES)
static bool promising(const uint8_t* data, size_t rows, size_t columns, unsigned width)
{
  for (size_t j = 0; j < columns && j < 4; j++, data += rows * width) {
    RWS_BOUND(RWS_ROOM(data) >= (columns - j) * rows * width);
    RWS_BOUND(RWS_ROOM(data) >= rows * width);
    uint32_t seen[2048] = { 0 };
    RWS_EACH_BELOW(seen, rows + 1);
    size_t count = rows < 2048 ? rows : 2048;
    size_t hits = 0;
    for (size_t i = 0; i < count; i++) {
      size_t row = i * rows / count;
      RWS_BOUND(row < rows);
      RWS_BOUND(RWS_ROOM(data) >= (row + 1) * width);
      uint64_t bits = key(data + row * width, width);
      size_t slot = ((bits ^ (bits >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) >> 53;
      RWS_BOUND(RWS_ROOM(data) >= (size_t) seen[slot] * width);
      if (seen[slot] && key(data + (seen[slot] - 1) * width, width) == bits)
        hits++;
      seen[slot] = (uint32_t) row + 1;
    }
    if (hits != count - 1)
      return hits >= 4;
  }
  return false;
}

/* The top 'bits' bits of a multiplicative hash of a key. */
static size_t hash_slot(uint64_t key, unsigned bits)
{
  return (size_t) (((key ^ (key >> 32)) * UINT64_C(0x9e3779b97f4a7c15)) >> (64 - bits));
}

/* NA_integer_, or as R_IsNA() any NaN whose low word is 1954, quieted
   or not. */
static bool missing_value(const uint8_t* p, unsigned width)
{
  if (width == 4) {
    int32_t value;
    memcpy(&value, p, 4);
    return value == INT32_MIN;
  }

  uint64_t bits;
  memcpy(&bits, p, 8);
  return (bits >> 52 & 0x7ff) == 0x7ff && (uint32_t) bits == 1954;
}

/* The bits that an index into 'distinct' values takes for each. */
static unsigned index_bits(uint64_t distinct)
{
  unsigned bits = 0;
  for (uint64_t code = distinct - 1; code != 0; code >>= 1)
    bits++;
  return bits;
}

/* A single column pays for its sort when many distinct values repeat far
   apart, as fitted values and residuals do. In the same sample, require
   repeats, but for at most two in five values: with fewer distinct values,
   blocks already pack or match most of what a dictionary would save. Leave
   out NA, whose repeats blocks and missing masks already store, and skip a
   column that is mostly NA. Skip integers whose distinct values fill an
   eighth of their range, as flight numbers do: blocks pack them into at
   most three bits more than their index would take. Also skip a column in
   nearly sorted order. Its repeats sit together and its blocks already
   store differences. Each kind would double its save time.

   'literal' is the size of the ordinary blocks if an earlier trial measured
   them, or 0. Then also skip values whose blocks take no more bits each
   than an index into their distinct values, plus one bit for the estimate
   of how many there are, as with prices to the cent. An index often takes
   less than that, and saves a few percent where the values themselves are
   few. That is worth a sort to a column of a table, but not to a matrix
   that has 'lost' one. '*bits' is what such an index is likely to take. */
static bool promising_column(const uint8_t* data, size_t rows, unsigned width, size_t literal, bool lost, unsigned* bits)
{
  /* Open addressing at most half full, so every distinct value counts. */
  uint32_t seen[4096] = { 0 };
  RWS_EACH_BELOW(seen, rows + 1);
  size_t count = rows < 2048 ? rows : 2048;
  size_t sampled = 0, hits = 0, rises = 0, falls = 0;
  uint64_t previous = 0, low = UINT64_MAX, high = 0;
  for (size_t i = 0; i < count; i++) {
    size_t row = i * rows / count;
    RWS_BOUND(row < rows);
    if (missing_value(data + row * width, width))
      continue;

    uint64_t value = key(data + row * width, width);
    size_t slot = hash_slot(value, 12);
    RWS_BOUND(seen[slot] * width <= rows * width);
    while (seen[slot] && key(data + (seen[slot] - 1) * width, width) != value)
      slot = (slot + 1) % 4096 RWS_GHOST(, RWS_BOUND(seen[slot] * width <= rows * width));
    if (!seen[slot])
      seen[slot] = (uint32_t) row + 1;
    else if (++hits * 5 > count * 2)
      return false;
    if (sampled++) {
      rises += value > previous;
      falls += value < previous;
    }
    previous = value;
    low = value < low ? value : low;
    high = value > high ? value : high;
  }
  if (width == 4 && high - low < 8 * (uint64_t) (sampled - hits))
    return false;

  if (sampled * 2 < count || hits < 4 || hits * 5 > sampled * 2 ||
      rises * 4 < sampled || falls * 4 < sampled)
    return false;

  /* Among values that repeat evenly, 's' samples with 'h' repeats suggest
     about s^2 / 2h distinct values. */
  uint64_t distinct = (uint64_t) sampled * sampled / (2 * hits);
  if (distinct > rows)
    distinct = rows;
  *bits = index_bits(distinct);
  if (literal == 0 || 8 * (uint64_t) literal > (uint64_t) rows * (*bits + 1))
    return true;
  return !lost && distinct <= rows / 8;
}

RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows > 0 && n == rows * (n / rows) && a < rows && b < rows)
static int compare_rows(const uint8_t* data, size_t n, size_t rows, unsigned width, int a, int b)
{
  RWS_GHOST(size_t column = 0;)
  for (size_t j = 0; j < n; j += rows RWS_GHOST(, column++)) {
    RWS_BOUND(j == column * rows);
    RWS_BOUND(column == j / rows);
    RWS_BOUND(column < n / rows);
    uint64_t x = key(data + (j + a) * width, width);
    uint64_t y = key(data + (j + b) * width, width);
    if (x != y)
      return x < y ? -1 : 1;
  }
  return 0;
}

#define SORT_BITS 11
#define SORT_DIGITS (1 << SORT_BITS)

/* A stable radix sort of keys and their ids, skipping any digit that every
   key shares, such as the high bits of small integers. Returns whichever
   of 'ids' and 'spare_ids' then holds the ids in key order. */
RWS_TAKES(keys, count) RWS_TAKES(ids, count) RWS_TAKES(spare_keys, count) RWS_TAKES(spare_ids, count)
RWS_REQUIRES(count >= 1 && count <= RWS_MATRIX_MAX_ROWS) RWS_RETURNS(count)
static uint32_t* sort_keys(uint64_t* keys, uint32_t* ids, size_t count, unsigned width,
                           uint64_t* spare_keys, uint32_t* spare_ids)
{
  for (unsigned shift = 0; shift < 8 * width; shift += SORT_BITS) {
    uint32_t start[SORT_DIGITS] = { 0 };
    for (size_t i = 0; i < count; i++)
      start[(keys[i] >> shift) % SORT_DIGITS]++;
    if (start[(keys[0] >> shift) % SORT_DIGITS] == count)
      continue;

    uint32_t sum = 0;
    for (size_t d = 0; d < SORT_DIGITS; d++) {
      uint32_t n = start[d];
      start[d] = sum;
      sum += n;
    }
    for (size_t i = 0; i < count; i++) {
      uint32_t at = start[(keys[i] >> shift) % SORT_DIGITS]++;
      RWS_TRUSTED_BOUND(at < count, "the keys were counted by this digit, and each start is the count of those with a lesser one");
      spare_keys[at] = keys[i];
      spare_ids[at] = ids[i];
    }

    uint64_t* sorted = spare_keys;
    spare_keys = keys;
    keys = sorted;
    uint32_t* moved = spare_ids;
    spare_ids = ids;
    ids = moved;
  }
  return ids;
}

/* A single column has one key per row. Number its distinct keys as they
   first appear, then sort only those: that gives the order and the first
   rows a stable sort of every row would. 'scratch' holds 24 bytes a row:
   the distinct keys, then a hash table at most half full, whose space
   then holds the sort's other three arrays. Keys chosen to collide in the
   fixed hash would make the table quadratic, so give up once probes past
   the first slot average eight a row, and return 0 to leave the rows to
   merge_rows(). Model fits and sampled values average under one. */
RWS_TAKES(data, rows * width) RWS_TAKES(order, rows) RWS_TAKES(index, rows) RWS_TAKES(scratch, 24 * rows)
RWS_REQUIRES(rows >= 1 && rows <= RWS_MATRIX_MAX_ROWS) RWS_REQUIRES(width == 4 || width == 8)
RWS_RETURNS_AT_MOST(rows) RWS_TAKES_BELOW(order, rows)
static size_t index_column(const uint8_t* data, size_t rows, unsigned width,
                           int* order, int* index, uint8_t* scratch)
{
  unsigned bits = 1;
  while (((size_t) 1 << bits) < 2 * rows)
    bits++;
  size_t slots = (size_t) 1 << bits;
  uint64_t* keys = (uint64_t*) scratch;
  uint32_t* table = (uint32_t*) (keys + rows);
  memset(table, 0, slots * sizeof(uint32_t));

  size_t distinct = 0, probes = 0;
  for (size_t i = 0; i < rows; i++) {
    uint64_t k = key(data + i * width, width);
    size_t slot = hash_slot(k, bits);
    while (table[slot] && keys[table[slot] - 1] != k) {
      if (++probes > 8 * rows)
        return 0;
      slot = (slot + 1) & (slots - 1);
    }
    if (!table[slot]) {
      keys[distinct] = k;
      order[distinct] = (int) i;
      table[slot] = (uint32_t) ++distinct;
    }
    index[i] = (int) table[slot] - 1;
  }

  uint64_t* spare_keys = (uint64_t*) table;
  uint32_t* ids = (uint32_t*) (spare_keys + distinct);
  uint32_t* spare_ids = ids + distinct;
  for (size_t j = 0; j < distinct; j++)
    ids[j] = (uint32_t) j;
  uint32_t* sorted = sort_keys(keys, ids, distinct, width, spare_keys, spare_ids);

  /* The keys are done with, so their space takes the first rows in order. */
  uint32_t* position = sorted == ids ? spare_ids : ids;
  int* first = (int*) scratch;
  RWS_EACH_BELOW(first, rows);
  for (size_t j = 0; j < distinct; j++) {
    position[sorted[j]] = (uint32_t) j;
    first[j] = order[sorted[j]];
  }
  memcpy(order, first, distinct * sizeof(int));
  for (size_t i = 0; i < rows; i++)
    index[i] = (int) position[index[i]];
  return distinct;
}

/* Sort 'count' row numbers of a matrix lexicographically, using 'spare'
   as scratch. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8) RWS_REQUIRES(rows > 0 && n == rows * (n / rows))
RWS_TAKES(order, count) RWS_TAKES(spare, count) RWS_REQUIRES(count <= RWS_MATRIX_MAX_ROWS)
RWS_TAKES_BELOW(order, rows) RWS_REQUIRES(rows <= RWS_MATRIX_MAX_ROWS)
static void merge_rows(const uint8_t* data, size_t n, size_t rows, unsigned width,
                       int* order, size_t count, int* spare)
{
  RWS_EACH_BELOW(spare, rows);
  for (size_t step = 1; step < count; step *= 2) {
    for (size_t start = 0; start < count; start += step * 2) {
      size_t mid = start + step < count ? start + step : count;
      size_t end = mid + step < count ? mid + step : count;
      size_t a = start, b = mid;
      for (size_t i = start; i < end; i++) {
        if (b == end || (a < mid && compare_rows(data, n, rows, width, order[a], order[b]) <= 0))
          spare[i] = order[a++];
        else
          spare[i] = order[b++];
      }
    }
    memcpy(order, spare, count * sizeof(int));
  }
}

#define SAMPLE_ROWS 2048

/* Up to SAMPLE_ROWS different rows, whose number it returns, in no order
   and at no regular distance: a regular sample, or one from every stretch,
   can miss all the rows that repeat at some distance. Matrices of as many
   rows get the same sample. Every step below maps the numbers up to 'mask'
   to each other, so counting through them comes to each row once. */
RWS_TAKES(at, SAMPLE_ROWS) RWS_TAKES_BELOW(at, rows) RWS_RETURNS_AT_MOST(SAMPLE_ROWS)
static size_t sample_rows(int* at, size_t rows)
{
  size_t count = rows < SAMPLE_ROWS ? rows : SAMPLE_ROWS;
  unsigned bits = index_bits(rows);
  uint64_t mask = (UINT64_C(1) << bits) - 1;
  size_t found = 0;
  for (uint64_t i = 1; found < count; i++) {
    uint64_t z = i & mask;
    for (int round = 0; round < 3; round++) {
      z = z * UINT64_C(0x9e3779b97f4a7c15) & mask;
      z ^= z >> (bits / 2 + 1);
    }
    if (z < rows)
      at[found++] = (int) z;
  }
  return count;
}

/* Whether the order of a dictionary brings equal elements together in many
   columns, though the rows differ: the rows of a fit to a factor and a
   number are those of a level next to each other, and the same there in
   all of the columns of the factor. By a sample, that has to spare eight
   times the bits of an index. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows > 0 && rows <= RWS_MATRIX_MAX_ROWS && n == rows * (n / rows))
static bool sorting_gathers(const uint8_t* data, size_t n, size_t rows, unsigned width)
{
  size_t count = rows < SAMPLE_ROWS ? rows : SAMPLE_ROWS;
  int64_t gathered = 0;
  int64_t enough = (int64_t) (8 * count * index_bits(rows) / (8 * width));
  if (enough > (int64_t) (count * (n / rows)))
    return false;

  int order[SAMPLE_ROWS], spare[SAMPLE_ROWS];
  RWS_EACH_BELOW(order, rows);
  sample_rows(order, rows);
  merge_rows(data, n, rows, width, order, count, spare);

  RWS_GHOST(size_t at = 0;)
  for (size_t j = 0; j < n && gathered < enough; j += rows RWS_GHOST(, at++)) {
    RWS_BOUND(j == at * rows);
    RWS_BOUND(at == j / rows);
    RWS_BOUND(at < n / rows);
    const uint8_t* column = data + j * width;
    int64_t more = 0;
    for (size_t i = 1; i < count; i++) {
      const uint8_t* element = column + (size_t) order[i] * width;
      more += memcmp(element, column + (size_t) order[i - 1] * width, width) == 0;
      if (order[i] > 0)
        more -= memcmp(element, element - width, width) == 0;
    }
    gathered += more > 0 ? more : 0;
  }
  return gathered >= enough;
}

static inline uint64_t element_bits(const uint8_t* p, unsigned width)
{
  if (width == 4) {
    uint32_t bits;
    memcpy(&bits, p, 4);
    return bits;
  }
  uint64_t bits;
  memcpy(&bits, p, 8);
  return bits;
}

RWS_TAKES(hashes, rows) RWS_TAKES(column, rows * width) RWS_REQUIRES(width == 4 || width == 8)
static inline void hash_column(uint64_t* hashes, const uint8_t* column, size_t rows, unsigned width)
{
  for (size_t i = 0; i < rows; i++) {
    uint64_t k = element_bits(column + i * width, width);
    hashes[i] = hashes[i] * UINT64_C(0x9e3779b97f4a7c15) + (k ^ (k >> 32));
  }
}

/* Whether each row has the same element in this column as the row that
   'first' names for it. */
RWS_TAKES(first, rows) RWS_TAKES(column, rows * width) RWS_REQUIRES(width == 4 || width == 8)
static inline bool same_column(const uint8_t* column, const int* first, size_t rows, unsigned width)
{
  uint64_t differ = 0;
  for (size_t i = 0; i < rows; i++)
    differ |= element_bits(column + i * width, width) ^ element_bits(column + (size_t) first[i] * width, width);
  return !differ;
}

/* How many different rows there are among the 'count' of up to SAMPLE_ROWS
   that 'at' names. Rows that share a hash count as one. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows > 0 && rows <= RWS_MATRIX_MAX_ROWS && n == rows * (n / rows))
RWS_TAKES(at, count) RWS_TAKES_BELOW(at, rows) RWS_REQUIRES(count <= SAMPLE_ROWS)
static size_t distinct_rows(const uint8_t* data, size_t n, size_t rows, unsigned width, const int* at, size_t count)
{
  uint64_t hashes[SAMPLE_ROWS] = { 0 };
  uint32_t seen[2 * SAMPLE_ROWS] = { 0 };
  RWS_EACH_BELOW(seen, SAMPLE_ROWS + 1);
  RWS_GHOST(size_t column = 0;)
  for (size_t j = 0; j < n; j += rows RWS_GHOST(, column++)) {
    RWS_BOUND(j == column * rows);
    RWS_BOUND(column == j / rows);
    RWS_BOUND(column < n / rows);
    for (size_t i = 0; i < count; i++) {
      uint64_t k = element_bits(data + (j + (size_t) at[i]) * width, width);
      hashes[i] = hashes[i] * UINT64_C(0x9e3779b97f4a7c15) + (k ^ (k >> 32));
    }
  }

  size_t distinct = 0;
  for (size_t i = 0; i < count; i++) {
    size_t slot = hash_slot(hashes[i], 12);
    while (seen[slot] && hashes[seen[slot] - 1] != hashes[i])
      slot = (slot + 1) % (2 * SAMPLE_ROWS);
    if (!seen[slot]) {
      seen[slot] = (uint32_t) i + 1;
      distinct++;
    }
  }
  return distinct;
}

bool rws_few_rows(const uint8_t* data, size_t n, size_t rows, unsigned width)
{
  if (!valid_shape(rows, n / rows, width))
    return false;

  int at[SAMPLE_ROWS];
  RWS_EACH_BELOW(at, rows);
  size_t count = rows < SAMPLE_ROWS ? rows : SAMPLE_ROWS;
  for (size_t i = 0; i < count; i++)
    at[i] = (int) (i * rows / count);
  return distinct_rows(data, n, rows, width, at, count) <= 4 * (n / rows);
}

/* Whether a sample suggests that whole rows repeat, with at most three
   quarters of them different. Rows that each occur 'm' times on average
   have about (m - 1) s^2 / 2r repeats among 's' of 'r' rows. That can be
   as few as one or two of the most rows, so one more than were seen
   count. */
RWS_TAKES(data, n * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(rows > 0 && rows <= RWS_MATRIX_MAX_ROWS && n == rows * (n / rows))
static bool rows_repeat(const uint8_t* data, size_t n, size_t rows, unsigned width)
{
  int at[SAMPLE_ROWS];
  RWS_EACH_BELOW(at, rows);
  uint64_t count = sample_rows(at, rows);
  uint64_t repeats = count - distinct_rows(data, n, rows, width, at, (size_t) count);
  return 6 * (repeats + 1) * rows >= count * count;
}

/* Rows of several columns are numbered as a single column's values are,
   by a hash of each row in place of its key. The hash reads one column at
   a time, in order, as do the checks that every row equals the first row
   of its number. Then only the first rows are sorted, which gives the
   order and the first rows a stable sort of every row would. 'scratch'
   holds 24 bytes a row: the hashes, then a hash table at most half full,
   whose space then holds the sort's spare array and the place of each
   first row. Rows that share a hash but differ, or probes past the first
   slot that average eight a row, return 0 to leave the rows to
   merge_rows(). */
RWS_TAKES(data, n * width) RWS_TAKES(order, rows) RWS_TAKES(index, rows) RWS_TAKES(scratch, 24 * rows)
RWS_REQUIRES(rows >= 1 && rows <= RWS_MATRIX_MAX_ROWS) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(n == rows * (n / rows))
RWS_RETURNS_AT_MOST(rows) RWS_TAKES_BELOW(order, rows)
static size_t index_matrix(const uint8_t* data, size_t n, size_t rows, unsigned width,
                           int* order, int* index, uint8_t* scratch)
{
  unsigned bits = 1;
  while (((size_t) 1 << bits) < 2 * rows)
    bits++;
  size_t slots = (size_t) 1 << bits;
  uint64_t* hashes = (uint64_t*) scratch;
  uint32_t* table = (uint32_t*) (hashes + rows);
  RWS_EACH_BELOW(table, rows + 1);

  /* A loop for each literal width: clang has turned a copy of 'width'
     bytes in a loop into a call to memcpy() for each element. */
  memset(hashes, 0, rows * sizeof(uint64_t));
  RWS_GHOST(size_t column = 0;)
  for (size_t j = 0; j < n; j += rows RWS_GHOST(, column++)) {
    RWS_BOUND(j == column * rows);
    RWS_BOUND(column == j / rows);
    RWS_BOUND(column < n / rows);
    if (width == 4)
      hash_column(hashes, data + j * 4, rows, 4);
    else
      hash_column(hashes, data + j * 8, rows, 8);
  }

  /* Each row's index names the first row of its number for now. The
     hashes of the distinct rows take the place of those already read. */
  memset(table, 0, slots * sizeof(uint32_t));
  size_t distinct = 0, probes = 0;
  for (size_t i = 0; i < rows; i++) {
    uint64_t h = hashes[i];
    size_t slot = hash_slot(h, bits);
    while (table[slot] && hashes[table[slot] - 1] != h) {
      if (++probes > 8 * rows)
        return 0;
      slot = (slot + 1) & (slots - 1);
    }
    if (!table[slot]) {
      hashes[distinct] = h;
      order[distinct] = (int) i;
      table[slot] = (uint32_t) ++distinct;
    }
    index[i] = order[table[slot] - 1];
  }

  RWS_GHOST(column = 0;)
  for (size_t j = 0; j < n; j += rows RWS_GHOST(, column++)) {
    RWS_BOUND(j == column * rows);
    RWS_BOUND(column == j / rows);
    RWS_BOUND(column < n / rows);
    bool same = width == 4 ? same_column(data + j * 4, index, rows, 4) :
                             same_column(data + j * 8, index, rows, 8);
    if (!same)
      return 0;
  }

  merge_rows(data, n, rows, width, order, distinct, (int*) scratch);
  int* place = (int*) scratch;
  for (size_t j = 0; j < distinct; j++)
    place[order[j]] = (int) j;
  for (size_t i = 0; i < rows; i++)
    index[i] = place[index[i]];
  return distinct;
}

/* Sort row numbers, then reuse the two buffers for the dictionary's
   representatives and the inverse mapping. Numbering rows by hash first
   also needs 'scratch'; see index_column() and index_matrix(). 'sorted'
   gets the number of rows merge-sorted, which diagnostics count for a
   dictionary that is written. */
RWS_TAKES(data, n * width) RWS_TAKES(order, rows) RWS_TAKES(index, rows) RWS_TAKES(scratch, 24 * rows)
RWS_REQUIRES(rows >= 1 && rows <= RWS_MATRIX_MAX_ROWS) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(n == rows * (n / rows))
RWS_RETURNS_AT_MOST(rows) RWS_TAKES_BELOW(order, rows)
static size_t index_rows(const uint8_t* data, size_t n, size_t rows, unsigned width,
                         int* order, int* index, uint8_t* scratch, size_t* sorted)
{
  size_t distinct = n == rows ? index_column(data, rows, width, order, index, scratch) :
                                index_matrix(data, n, rows, width, order, index, scratch);
  *sorted = n == rows ? 0 : distinct;
  if (distinct)
    return distinct;

  *sorted = rows;
  for (size_t i = 0; i < rows; i++)
    order[i] = (int) i;
  merge_rows(data, n, rows, width, order, rows, index);
  for (size_t i = 0; i < rows; i++) {
    int row = order[i];
    if (!distinct || compare_rows(data, n, rows, width, order[distinct - 1], row))
      order[distinct++] = row;
    index[row] = (int) distinct - 1;
  }
  return distinct;
}

/* A copy of a width known only at run time is a call into the C library
   for every element. Give each width a loop of its own instead, so that
   every copy is a load and a store. Do not test the width around each
   copy: clang has folded such a test back into the call (#408). */
RWS_TAKES(out, n * width) RWS_TAKES(source, rows * width) RWS_TAKES(index, n)
RWS_TAKES_RANGE(index, 0, rows)
static inline void gather_width(uint8_t* out, const uint8_t* source, const uint32_t* index,
                                size_t n, unsigned width RWS_GHOST(, size_t rows))
{
  for (size_t i = 0; i < n; i++)
    memcpy(out + i * width, source + (size_t) index[i] * width, width);
}

RWS_TAKES(out, (n - 1) * out_step + width)
RWS_TAKES(source, (n - 1) * source_step + width)
RWS_REQUIRES(n > 0)
static inline void stride_width(uint8_t* out, size_t out_step, const uint8_t* source,
                                size_t source_step, size_t n, unsigned width)
{
  for (size_t i = 0; i < n; i++)
    memcpy(out + i * out_step, source + i * source_step, width);
}

/* out[i] = source[index[i]], for elements of 'width' bytes. */
void rws_gather(uint8_t* out, const uint8_t* source, const uint32_t* index, size_t n, unsigned width
                RWS_GHOST(, size_t rows))
{
  if (width == 8)
    gather_width(out, source, index, n, 8 RWS_GHOST(, rows));
  else if (width == 4)
    gather_width(out, source, index, n, 4 RWS_GHOST(, rows));
  else
    gather_width(out, source, index, n, width RWS_GHOST(, rows));
}

/* n elements of 'width' bytes, at steps of the given number of bytes. */
RWS_TAKES(out, (n - 1) * out_step + width)
RWS_TAKES(source, (n - 1) * source_step + width)
RWS_REQUIRES(n > 0)
static void copy_strided(uint8_t* out, size_t out_step, const uint8_t* source, size_t source_step,
                         size_t n, unsigned width)
{
  if (width == 8)
    stride_width(out, out_step, source, source_step, n, 8);
  else if (width == 4)
    stride_width(out, out_step, source, source_step, n, 4);
  else
    stride_width(out, out_step, source, source_step, n, width);
}

/* A wide matrix has rows that its columns interleave, too few of them
   for the row dictionary or too long for it. Separate them in blocks of
   at most RWS_BLOCK_SIZE bytes, keeping one block of scratch space
   regardless of row length. Only the original vector participates in
   prediction histories. */
RWS_ENSURES_IF_TRUE(rows > 0 && rows <= RWS_WIDE_MAX_ROWS)
static bool wide_shape(uint64_t rows, uint64_t columns, unsigned width)
{
  return rows >= 2 && rows <= RWS_WIDE_MAX_ROWS && columns &&
         columns <= RWS_MATRIX_MAX_BYTES / width / rows;
}

typedef enum wide_pass {
  MEASURE_ROWS,
  EMIT_ROWS
} wide_pass;

/* Gather the same bounded batches for both passes. Measurement can
   stop as soon as the layout cannot win. Rows that have taken more than
   their share of 'limit' mostly end past it, as those of a matrix that
   has nothing to tell its rows apart do by a little: see
   rws_doubt_parts(). What is written are the rows ahead of the blocks
   that measuring kept, and then those blocks. */
static size_t wide_blocks(
  rws_writer* w,
  const uint8_t* data,
  size_t rows,
  size_t columns,
  unsigned width,
  uint8_t* block,
  wide_pass pass,
  size_t limit
) {
  size_t size = 0, done = 0;
  for (size_t i = 0; i < rows; i++) {
    for (size_t j = 0; j < columns;) {
      size_t count = columns - j;
      if (count > RWS_BLOCK_SIZE / width)
        count = RWS_BLOCK_SIZE / width;
      if (pass == EMIT_ROWS && rws_replay_parts(w, data, rows * columns * width, rows, done * width))
        return size;

      copy_strided(block, width, data + (i + j * rows) * width, rows * width, count, width);
      done += count;
      if (pass == MEASURE_ROWS) {
        size += rws_part_cost(w, block, count * width, width);
        if (size >= limit) {
          rws_forget_parts(w);
          return size;
        }

        /* both products are of a size and a count within RWS_MATRIX_MAX_BYTES */
        if ((uint64_t) size * (rows * columns) > (uint64_t) limit * done)
          rws_doubt_parts(w, done * width);
      } else {
        rws_matrix_blocks(w, block, count * width, width);
      }
      j += count;
    }
  }
  return size;
}

/* Row fragments and temporary indices cannot use the original vector's
   predictor dimensions or its lookup decisions. */
/* Measure or write the blocks of a dictionary's index. */
RWS_TAKES(index, rows)
static size_t index_blocks(rws_writer* w, const int* index, size_t rows, bool emit)
{
  rws_compression_policy policy = w->policy;
  w->policy = w->index_policy;
  size_t size = 0;
  if (emit)
    rws_matrix_blocks(w, (const uint8_t*) index, rows * 4, 4);
  else
    size = rws_part_cost(w, (const uint8_t*) index, rows * 4, 4);
  w->policy = policy;
  return size;
}

/* Only an independent dictionary that made it to the stream takes a slot.
   Both sides own a copy, including when the column holds QR scales. */
RWS_TAKES(values, count * width) RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(count <= RWS_MATRIX_MAX_ROWS)
static void remember_dictionary(rws_histories* h, const uint8_t* values, size_t count, unsigned width)
{
  size_t bytes = count * width;
  if (bytes > RWS_DICTIONARY_BYTES)
    return;
  rws_column_dictionary* d = &h->dictionaries[h->next_dictionary];
  uint8_t* copy = realloc(d->values, bytes);
  if (!copy)
    rws_no_memory("rws: cannot allocate column dictionary");
  *d = (rws_column_dictionary) { copy, count, width };
  memcpy(copy, values, bytes);
  h->next_dictionary = (h->next_dictionary + 1) % RWS_DICTIONARY_SLOTS;
}

/* Try one dictionary, the one containing the most of 32 evenly spaced
   distinct values. A few matches such as zero and NA alone rarely pay
   for a wider index. Both dictionaries are sorted by key(), including
   the sign of zero and every bit of a NaN. */
static int find_dictionary(const rws_histories* h, const uint8_t* values, size_t count, unsigned width)
{
  int best = -1;
  unsigned most = 2;
  for (int slot = 0; slot < RWS_DICTIONARY_SLOTS; slot++) {
    const rws_column_dictionary* d = &h->dictionaries[slot];
    if (d->width != width)
      continue;
    unsigned hits = 0;
    for (size_t i = 0; i < 32; i++) {
      uint64_t k = key(values + (i * count / 32) * width, width);
      size_t lo = 0, hi = d->count;
      while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (key(d->values + mid * width, width) < k)
          lo = mid + 1;
        else
          hi = mid;
      }
      hits += lo < d->count && key(d->values + lo * width, width) == k;
    }
    if (hits > most || (hits == most && best >= 0 && d->count < h->dictionaries[best].count)) {
      best = slot;
      most = hits;
    }
  }
  return best;
}

/* Merge the two sorted lists once. The original index stays intact for
   the literal's decimal cache and for a losing trial. The sort's 24 bytes
   per row now hold the values (8), new index (4), map (4) and extension
   (8). Only the first eight can be reused by the decimal cache. */
RWS_TAKES(values, 8 * count) RWS_TAKES(index, rows)
RWS_TAKES(remapped, 2 * rows) RWS_TAKES(extra, 8 * rows)
RWS_REQUIRES(count <= rows && rows <= RWS_MATRIX_MAX_ROWS) RWS_RETURNS_AT_MOST(count)
static size_t extend_dictionary(
  const rws_column_dictionary* d,
  const uint8_t* values,
  size_t count,
  const int* index,
  size_t rows,
  int* remapped,
  uint8_t* extra
) {
  unsigned width = d->width;
  int* map = remapped + rows;
  size_t added = 0, j = 0;
  for (size_t i = 0; i < count; i++) {
    uint64_t k = key(values + i * width, width);
    while (j < d->count && key(d->values + j * width, width) < k)
      j++;
    if (j < d->count && key(d->values + j * width, width) == k) {
      map[i] = (int) j;
    } else {
      memcpy(extra + added * width, values + i * width, width);
      map[i] = (int) (d->count + added++);
    }
  }
  for (size_t i = 0; i < rows; i++)
    remapped[i] = map[index[i]];
  return added;
}

bool rws_plan_wide(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  size_t* cost,
  size_t rival
) {
  size_t columns = n / rows;
  if (!wide_shape(rows, columns, width) || w->policy.try_matrix_rows != RWS_FULL ||
      n * width < RWS_BLOCK_SIZE || columns < 1024)
    return false;

  /* a rival has beaten the literal, which is then not measured again */
  size_t literal = rival;
  if (rival == SIZE_MAX) {
    literal = rws_matrix_cost(w, data, n * width, width);
    *cost = literal;
  }
  rws_prediction saved = rws_suspend_prediction(w);
  uint8_t* block = rws_writer_scratch(w, RWS_BLOCK_SIZE);
  rws_start_parts(w, data, n * width, rows);
  size_t size = wide_blocks(w, data, rows, columns, width, block, MEASURE_ROWS, literal);
  w->prediction = saved;
  bool wins = size + 3 * RWS_VARINT_MAX < literal && n * width <= size * (uint64_t) RWS_MAX_EXPANSION;
  if (!wins)
    rws_forget_parts(w);
  return wins;
}

void rws_write_wide(rws_writer* w, const uint8_t* data, size_t n, unsigned width, size_t rows)
{
  size_t columns = n / rows;
  rws_prediction saved = rws_suspend_prediction(w);
  uint8_t* block = rws_writer_scratch(w, RWS_BLOCK_SIZE);
  rws_add_feature(&w->versions, RWS_VERSION_WIDE);
  if (rows > RWS_WIDE_FEW_ROWS)
    rws_add_feature(&w->versions, RWS_VERSION_WIDE_ROWS);
  rws_put_varint(w, RWS_WIDE_MARKER);
  rws_put_varint(w, rows);
  rws_put_varint(w, columns);
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  wide_blocks(w, data, rows, columns, width, block, EMIT_ROWS, 0);
  rws_forget_parts(w);
  w->prediction = saved;
}

/* Convert a range of matrix elements to bytes. Prove this separately so
   that the loops need only show where the last element is. */
RWS_GHOST(
  RWS_REQUIRES(n <= R_XLEN_T_MAX && width <= 8)
  RWS_REQUIRES(start + more < n)
  RWS_ENSURES(start * width + more * width + width <= n * width)
  static void matrix_span(size_t start, size_t more, size_t n, unsigned width)
  {
  }
)

size_t rws_wide_shape(rws_reader* r, rws_matrix_dimensions* shape, unsigned width)
{
  uint64_t nr = rws_get_varint(r);
  uint64_t nc = rws_get_varint(r);
  if (!wide_shape(nr, nc, width) ||
      (nr > RWS_WIDE_FEW_ROWS && !rws_has_feature(r->block_versions, RWS_VERSION_WIDE_ROWS)))
    rws_corrupt("invalid wide matrix dimensions");
  shape->rows = (size_t) nr;
  shape->columns = (size_t) nc;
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
      RWS_BOUND((j + count) * rows <= n);
      RWS_BOUND(i + j * rows < n);
      RWS_BOUND((count - 1) * rows < n);
      RWS_GHOST(matrix_span(i + j * rows, (count - 1) * rows, n, width);)
      RWS_BOUND((count - 1) * (rows * width) == ((count - 1) * rows) * width);
      copy_strided(data + (i + j * rows) * width, rows * width, block, width, count, width);
      j += count;
    }
  }
  UNPROTECT(1);
}

/* Whether four samples of the ordinary blocks take under four bits per
   element, twice what balanced mode leaves alone. Together they are at
   most a sixteenth of the elements, or 1,024 of them. Histories that
   predict whole vectors say nothing of a sample. */
static bool few_bits(rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  size_t count = n / 64 < 256 ? 256 : n / 64 > 2048 ? 2048 : n / 64;
  rws_prediction saved = rws_suspend_prediction(w);
  size_t size = 0;
  for (size_t i = 0; i < 4; i++)
    size += rws_matrix_cost(w, data + i * (n / 4) * width, count * width, width);
  w->prediction = saved;
  return size * 2 < 4 * count;
}

/* Whether ordinary blocks that take 'size' bytes for 'n' elements leave an
   index of 'bits' bits too little to save. An index compresses too, where
   its codes repeat in runs, and has won with 2.4 times the bits that the
   blocks take. The columns of a matrix that has 'lost' the layouts of its
   own are held to what promising_column() asks: see tools/matrix-rows.md. */
static bool blocks_suffice(size_t size, size_t n, unsigned bits, bool lost)
{
  if (lost)
    return 8 * (uint64_t) size <= (uint64_t) n * (bits + 1);
  return 4 * 8 * (uint64_t) size < (uint64_t) n * bits;
}

/* Measure the ordinary blocks up to 'limit', from where 'm' has come to
   unless that is NULL. */
static size_t literal_cost(rws_writer* w, rws_measure* m, const uint8_t* data, size_t n, unsigned width, size_t limit)
{
  if (m == NULL)
    return rws_payload_cost(w, data, n * width, width, limit);
  rws_measure_blocks(w, m, limit);
  return m->size;
}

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
) {
  size_t columns = n / rows;
  if (!valid_shape(rows, columns, width))
    return false;

  /* Balanced mode looks for a saving that pays for its time. The index of
     a column with this many different values does not come under a bit a
     row, and a dictionary of rows that hardly repeat saves only where the
     order that it puts them in helps their columns. */
  bool sample = w->policy.try_matrix_rows == RWS_SAMPLE;
  size_t measured = *cost;
  unsigned bits = 0;
  if (columns == 1) {
    if (sample && rival <= rows / 8)
      return false;
    if (!promising_column(data, rows, width, measured, lost, &bits))
      return false;
  } else {
    if (!promising(data, rows, columns, width))
      return false;
    /* where the rows differ, a rival can take less than the index would */
    if (sample && !rows_repeat(data, n, rows, width) &&
        (rival <= rows * index_bits(rows) / 8 || !sorting_gathers(data, n, rows, width)))
      return false;
  }

  /* Whichever of the literal and the dictionary is measured second is
     measured only until it is the larger. A dictionary that wins is
     mostly a fraction of the literal, so it goes first and most of the
     literal is spared. Balanced mode measures the literal first in three
     cases, each to spare the other side: see tools/matrix-rows.md.

     One is a matrix that may take under two bits per element, which
     balanced mode leaves alone without the sort. A binary matrix can
     have many repeated values but very few repeated rows, and its blocks
     take far less time than its sort. Another is a column whose first
     block takes little next to its index, as that of one that an earlier
     vector predicts. A single column after a losing matrix trial can have
     its literal measured already. */
  size_t literal = measured ? measured : SIZE_MAX;
  rws_measure blocks, *steps = NULL;
  if (sample && !measured && columns == 1 && rival == SIZE_MAX) {
    steps = &blocks;
    rws_start_measure(w, steps, data, n * width, width);
    if (!rws_measure_blocks(w, steps, steps->size) &&
        blocks_suffice(steps->size, steps->offset / width, bits, lost))
      rws_measure_blocks(w, steps, SIZE_MAX);
    if (steps->offset >= steps->n)
      literal = *cost = steps->size;
  } else if (sample && !measured && few_bits(w, data, n, width)) {
    literal = *cost = rws_matrix_cost(w, data, n * width, width);
  }
  if (sample && literal != SIZE_MAX && (literal * 4 < n || (steps && blocks_suffice(literal, n, bits, lost))))
    return false;

  /* Rows are numbered in the space of the column buffer, which is needed
     only afterwards. It comes first, for the alignment of the 64-bit keys
     that the numbering keeps there. */
  RWS_BOUND(rows <= RWS_MATRIX_MAX_ROWS);
  uint8_t* column = rws_writer_scratch(w, rows * (24 + 2 * sizeof(int)));
  int* order = (int*) (column + rows * 24);
  RWS_EACH_BELOW(order, rows);
  int* index = (int*) (column + rows * 28);
  size_t sorted;
  size_t distinct = index_rows(data, n, rows, width, order, index, column, &sorted);
  if (w->stats != NULL)
    w->stats->values[RWS_STAT_numbered_rows] += rows;

  /* The last is a dictionary of over three quarters of the rows: it is
     the literal with an index added, takes as long to measure, and
     seldom wins. */
  if (sample && literal == SIZE_MAX && distinct > rows - rows / 4) {
    literal = *cost = literal_cost(w, steps, data, n, width, SIZE_MAX);
    if (literal * 4 < n)
      return false;
  }

  /* Neither the map nor the shortened columns are standalone R vectors.
     Only the complete, untransformed matrix enters the three histories. */
  rws_prediction saved = rws_suspend_prediction(w);
  int slot = -1;
  size_t added = 0;
  int* remapped = (int*) (column + rows * 8);
  uint8_t* extra = column + rows * 16;
  bool shares = false;
  if (columns == 1) {
    rws_gather(column, data, (const uint32_t*) order, distinct, width RWS_GHOST(, rows));
    if (w->policy.try_shared_dictionaries)
      slot = find_dictionary(&w->histories, column, distinct, width);
  }
  if (slot >= 0) {
    /* a dictionary of its own has nothing to win with next to the same one */
    const rws_column_dictionary* d = &w->histories.dictionaries[slot];
    if (d->count == distinct && !memcmp(d->values, column, distinct * width)) {
      remapped = index;
      shares = true;
    } else {
      added = extend_dictionary(d, column, distinct, index, rows, remapped, extra);
    }
  }

  /* A dictionary of most of the rows takes about what the literal does,
     whose blocks are kept as well. It seldom wins, and its blocks are then
     made again. Its trial still has to end the record of an earlier one:
     the vectors of a fit are measured while the blocks of its matrix are
     kept. */
  const uint8_t* keep = distinct <= rows - rows / 4 ? data : NULL;
  size_t size = SIZE_MAX;
  if (!shares) {
    rws_start_parts(w, keep, n * width, rows);
    size = index_blocks(w, index, rows, false);
    if (size >= literal || size >= rival)
      slot = -1;
    for (size_t j = 0; j < n && size < literal && size < rival; j += rows) {
      if (columns > 1)
        rws_gather(column, data + j * width, (const uint32_t*) order, distinct, width RWS_GHOST(, rows));
      size += rws_part_cost(w, column, distinct * width, width);
    }
  }
  if (slot >= 0) {
    rws_start_parts(w, keep, n * width, rows);
    size_t shared = index_blocks(w, remapped, rows, false);
    if (added && shared < size)
      shared += rws_part_cost(w, extra, added * width, width);
    /* The extension count takes at most the space of 'distinct'.
       Allow another byte each for the zero and the slot. */
    if (shared + 2 < size) {
      size = shared + 2;
    } else {
      slot = -1;
      rws_forget_parts(w);
    }
  }
  w->prediction = saved;

  /* Allow for all four varints in the surrounding metadata. Masks can
     reuse the literal's cost only if it was measured in full. A rival is
     smaller than the literal, which then need not be measured. */
  size_t limit = size + 4 * RWS_VARINT_MAX;
  bool wins = limit < rival;
  if (rival != SIZE_MAX)
    literal = rival;
  if (literal == SIZE_MAX) {
    /* far enough to tell two bits per element, whatever the dictionary
       came to */
    size_t bound = sample && limit < n / 4 ? n / 4 : limit;
    /* With many repeats, recover digits and scales once per distinct
       double, even across blocks (#494). The sort's 24 bytes per row
       are free until the dictionary is gathered again below. */
    if (columns == 1 && width == 8 && distinct <= rows / 4 && w->policy.try_scales) {
      memset(column, 0, distinct * sizeof(rws_decimal));
      RWS_TRUSTED("cleared below, before anything takes the space again");
      w->workspace.decimals = (rws_decimals) { data, index, (rws_decimal*) column, w->stats };
    }
    literal = literal_cost(w, steps, data, n, width, bound);
    w->workspace.decimals = (rws_decimals) { 0 };
    *cost = literal <= bound ? literal : 0;
    wins = !sample || literal * 4 >= n;
  }

  /* Respect the reader's expansion bound even for exceptionally
     repetitive matrices. */
  if (!wins || limit >= literal || n * width > size * (uint64_t) RWS_MAX_EXPANSION) {
    rws_forget_parts(w);
    return false;
  }

  plan->rows = rows;
  plan->distinct = distinct;
  plan->sorted = sorted;
  plan->size = limit;
  plan->slot = slot;
  plan->added = added;
  plan->column = column;
  plan->index = slot >= 0 ? remapped : index;
  plan->extra = extra;
  return true;
}

/* A replayed dictionary may still be remembered. Check its saved
   order once before applying it to any of the columns. */
RWS_TAKES(data, n * width) RWS_TAKES(column, rows * 8)
RWS_TAKES(order, distinct) RWS_CHECKS_RANGE(order, 0, rows)
RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(distinct <= rows && rows <= RWS_MATRIX_MAX_ROWS)
static void write_columns(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  uint8_t* column,
  const uint32_t* order,
  size_t rows,
  size_t distinct,
  bool replayed
) {
  bool valid = true;
  for (size_t i = 0; i < distinct; i++) {
    valid &= order[i] < rows;
    RWS_CHECKED_AT(order, i, valid);
  }
  if (!valid)
    rws_error("rws: internal error: invalid matrix row order");

  for (size_t j = 0; j < n; j += rows) {
    rws_gather(column, data + j * width, order, distinct, width RWS_GHOST(, rows));
    if (!replayed)
      rws_matrix_blocks(w, column, distinct * width, width);
  }
}

void rws_write_matrix(rws_writer* w, const uint8_t* data, size_t n, unsigned width, const rws_matrix_plan* plan)
{
  size_t rows = plan->rows;
  size_t distinct = plan->distinct;
  uint8_t* column = plan->column;
  size_t columns = n / rows;
  if (w->stats != NULL)
    w->stats->values[RWS_STAT_sorted_rows] += plan->sorted;
  rws_prediction saved = rws_suspend_prediction(w);
  rws_add_feature(&w->versions, RWS_VERSION_MATRIX_ROWS);
  if (columns == 1)
    rws_add_feature(&w->versions, RWS_VERSION_MATRIX_COLUMN);
  rws_put_varint(w, RWS_MATRIX_MARKER);
  rws_put_varint(w, rows);
  rws_put_varint(w, columns);
  if (plan->slot >= 0) {
    rws_add_feature(&w->versions, RWS_VERSION_SHARED_DICTIONARIES);
    rws_put_varint(w, 0);
    rws_put_u8(w, (uint8_t) plan->slot);
    rws_put_varint(w, plan->added);
  } else {
    rws_put_varint(w, plan->distinct);
  }
  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  bool replayed = rws_replay_parts(w, data, n * width, rows, 0);
  if (!replayed)
    index_blocks(w, plan->index, rows, true);
  size_t stored = plan->slot >= 0 ? plan->added : distinct;
  if (plan->slot >= 0) {
    if (plan->added && !replayed)
      rws_matrix_blocks(w, plan->extra, plan->added * width, width);
  } else {
    bool remembers = columns == 1 && w->policy.try_shared_dictionaries;
    if (!replayed || remembers) {
      const uint32_t* order = (const uint32_t*) (column + rows * 24);
      write_columns(w, data, n, width, column, order, rows, distinct, replayed);
    }
    if (remembers)
      remember_dictionary(&w->histories, column, distinct, width);
  }
  rws_forget_parts(w);

  /* The index counts as written, and so do the rows reconstructed from
     the dictionary. Blocks that were kept count as the whole matrix. */
  rws_writer_progress(w, replayed ? rows * 4 : (rows - stored) * columns * width);
  w->prediction = saved;
}

size_t rws_matrix_shape(rws_reader* r, rws_matrix_dimensions* shape, unsigned width)
{
  uint64_t nr = rws_get_varint(r);
  uint64_t nc = rws_get_varint(r);
  uint64_t count = rws_get_varint(r);
  if (!valid_shape(nr, nc, width) || count > nr ||
      (count == 0 && (nc != 1 || !rws_has_feature(r->block_versions, RWS_VERSION_SHARED_DICTIONARIES))) ||
      (nc == 1 && !rws_has_feature(r->block_versions, RWS_VERSION_MATRIX_COLUMN)))
    rws_corrupt("invalid matrix row counts");
  shape->rows = (size_t) nr;
  shape->columns = (size_t) nc;
  shape->distinct = (size_t) count;
  return (size_t) (nr * nc);
}

/* Every column uses the same index into its dictionary. Check all
   entries of the index before reading any of the columns. */
RWS_TAKES(index, rows) RWS_CHECKS_RANGE(index, 0, count)
RWS_TAKES(data, n * width) RWS_TAKES(previous, retained * width)
RWS_REQUIRES(n == rows * columns && n <= RWS_MATRIX_MAX_BYTES)
RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(retained <= RWS_MATRIX_MAX_ROWS && distinct <= rows && rows <= RWS_MATRIX_MAX_ROWS)
RWS_REQUIRES(count == retained + distinct)
static void read_columns(
  rws_reader* r,
  uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  size_t columns,
  size_t distinct,
  uint8_t* previous,
  size_t retained,
  bool shared,
  const uint32_t* index
  RWS_GHOST(, size_t count)
) {
  for (size_t i = 0; i < rows; i++) {
    if (index[i] >= retained + distinct)
      rws_corrupt("invalid matrix row index");
    RWS_CHECKED_AT(index, i, true);
  }

  uint8_t* column = previous;
  if (distinct) {
    SEXP scratch = PROTECT(Rf_allocVector(RAWSXP, (retained + distinct) * width));
    column = RAW(scratch);
    if (shared)
      memcpy(column, previous, retained * width);
  } else {
    PROTECT(R_NilValue);
  }
  RWS_BOUND(RWS_ROOM(column) >= (retained + distinct) * width);
  for (size_t k = 0, j = 0; k < columns; k++, j += rows) {
    RWS_BOUND(j == k * rows);
    RWS_BOUND(j + rows <= n);
    if (distinct)
      rws_get_bytes(r, column + retained * width, distinct * width);
    rws_gather(data + j * width, column, index, rows, width RWS_GHOST(, retained + distinct));
    r->unpolled += (rows - distinct) * width;
    rws_reader_poll(r);
  }
  if (!shared && n == rows && rws_has_feature(r->block_versions, RWS_VERSION_SHARED_DICTIONARIES))
    remember_dictionary(&r->histories, column, distinct, width);
  UNPROTECT(1);
}

void rws_read_matrix(
  rws_reader* r,
  uint8_t* data,
  size_t n,
  unsigned width,
  size_t rows,
  size_t columns,
  size_t distinct
) {
  bool shared = distinct == 0;
  uint8_t* previous = NULL;
  size_t retained = 0;
  if (shared) {
    unsigned slot = rws_get_u8(r);
    if (slot >= RWS_DICTIONARY_SLOTS || r->histories.dictionaries[slot].width != width)
      rws_corrupt("invalid dictionary reference");
    previous = r->histories.dictionaries[slot].values;
    retained = r->histories.dictionaries[slot].count;
    uint64_t added = rws_get_varint(r);
    if (added > rows)
      rws_corrupt("invalid dictionary extension");
    distinct = (size_t) added;
  }
  SEXP numbers = PROTECT(Rf_allocVector(INTSXP, rows));
  int* index = INTEGER(numbers);
  rws_get_bytes(r, index, rows * 4);
  read_columns(
    r,
    data,
    n,
    width,
    rows,
    columns,
    distinct,
    previous,
    retained,
    shared,
    (const uint32_t*) index RWS_GHOST(, retained + distinct)
  );
  UNPROTECT(1);
}

/* Compare the proposed transpose or reconstruct it in the final vector.
   Keep both sides of a tile hot without a temporary matrix. Always work
   with the original bytes, including signed zeros and NaN payloads. */
RWS_TAKES(source, n * width) RWS_TAKES(expected, n * width) RWS_TAKES(out, n * width)
RWS_REQUIRES(n == rows * columns && n <= R_XLEN_T_MAX)
RWS_REQUIRES(width == 4 || width == 8)
static inline bool transpose(
  const uint8_t* source,
  const uint8_t* expected,
  uint8_t* out,
  size_t rows,
  size_t columns,
  unsigned width
  RWS_GHOST(, size_t n)
) {
  const size_t tile = 32;
  for (size_t j = 0; j < columns; j += tile) {
    size_t right = j + tile < columns ? j + tile : columns;
    for (size_t i = 0; i < rows; i += tile) {
      size_t bottom = i + tile < rows ? i + tile : rows;
      for (size_t col = j; col < right; col++) {
        RWS_BOUND((col + 1) * rows <= n);
        for (size_t row = i; row < bottom; row++) {
          RWS_GHOST(matrix_span(row * columns + col, 0, n, width);)
          RWS_GHOST(matrix_span(col * rows + row, 0, n, width);)
          const uint8_t* value = source + (row * columns + col) * width;
          size_t offset = (col * rows + row) * width;
          if (out)
            memcpy(out + offset, value, width);
          else if (memcmp(expected + offset, value, width) != 0)
            return false;
        }
      }
    }
  }
  return true;
}

int rws_find_transpose(const rws_payloads* cache, uint8_t kind, const uint8_t* data, size_t size, size_t rows)
{
  unsigned width = kind == RWS_INT ? 4 : 8;
  size_t n = size / width;
  size_t columns = n / rows;
  for (unsigned i = 0; i < cache->count; i++) {
    unsigned slot = (cache->next + RWS_PAYLOAD_SLOTS - 1 - i) % RWS_PAYLOAD_SLOTS;
    const rws_payload* entry = &cache->slots[slot];
    if (entry->rows != columns || entry->kind != kind || entry->size != size)
      continue;

    const uint8_t* source = entry->data;
    size_t k = 0;
    for (; k <= 8; k++) {
      size_t index = k * (n - 1) / 8;
      size_t other = (index % rows) * columns + index / rows;
      if (memcmp(data + index * width, source + other * width, width))
        break;
    }
    if (k <= 8)
      continue;

    /* Many sparse matrices can pass every sample. Bound the cost of
       a miss to one full comparison even in compact mode. */
    bool equal = width == 4 ? transpose(source, data, NULL, rows, columns, 4 RWS_GHOST(, n)) :
                              transpose(source, data, NULL, rows, columns, 8 RWS_GHOST(, n));
    return equal ? (int) slot : -1;
  }
  return -1;
}

void rws_read_transpose(const uint8_t* source, uint8_t* out, size_t n, size_t rows, unsigned width)
{
  if (width == 4)
    transpose(source, NULL, out, rows, n / rows, 4 RWS_GHOST(, n));
  else
    transpose(source, NULL, out, rows, n / rows, 8 RWS_GHOST(, n));
}
