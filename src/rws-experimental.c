#include <stdlib.h>

#include "rws-internal.h"
#include "rws-plot-dictionary.h"

/*
 * What experimental mode adds to compact mode, around the two coders that do
 * the work: rws-tablecodec.h for the columns of a table, and
 * rws-bytecoder.h for blocks of text and metadata.
 *
 * A table whose columns are coded together has them ahead of its
 * elements, as one run of bytes: see RWS_TABLE_MARKER. Each column is
 * still an element of the list, with its own attributes and id, and names
 * the coded column that has its numbers where a literal would have its
 * blocks. So it enters the histories as a literal does, and what comes
 * after the table can refer to it as before: row maps, derived columns,
 * the vectors of a fit.
 */

/* ---- memory ---- */

void* rws_memory_allocate(rws_memory* memory, size_t bytes)
{
  if (memory->count == memory->capacity) {
    size_t capacity = memory->capacity == 0 ? 16 : 2 * memory->capacity;
    void** blocks = realloc(memory->blocks, capacity * sizeof(void*));
    if (blocks == NULL)
      return NULL;

    memory->blocks = blocks;
    memory->capacity = capacity;
  }

  void* block = malloc(bytes != 0 ? bytes : 1);
  if (block != NULL)
    memory->blocks[memory->count++] = block;
  return block;
}

void rws_memory_release(rws_memory* memory, void* block)
{
  if (block == NULL)
    return;

  /* the newest first: what is let go of is mostly what was asked for last */
  for (size_t i = memory->count; i-- > 0; ) {
    if (memory->blocks[i] == block) {
      free(block);
      memory->blocks[i] = memory->blocks[--memory->count];
      return;
    }
  }
}

void rws_memory_free(rws_memory* memory)
{
  for (size_t i = 0; i < memory->count; i++)
    free(memory->blocks[i]);
  free(memory->blocks);
  memset(memory, 0, sizeof(*memory));
}

/* ---- writing a table ---- */

static void* writer_allocate(void* self, size_t bytes)
{
  rws_writer* w = self;
  return rws_memory_allocate(&w->codec_memory, bytes);
}

static void writer_release(void* self, void* block)
{
  rws_writer* w = self;
  rws_memory_release(&w->codec_memory, block);
}

static void writer_poll(void* self)
{
  rws_writer_poll(self);
}

static SEXP find_attribute(SEXP name, SEXP value, void* data)
{
  return name == (SEXP) data ? value : NULL;
}

/* The levels of a factor, if the class and the levels can be looked at
   without running code of a package, or NULL. */
static SEXP factor_levels(SEXP x)
{
  SEXP classes = rws_map_attributes(x, find_attribute, R_ClassSymbol);
  if (classes == NULL || TYPEOF(classes) != STRSXP || ALTREP(classes))
    return NULL;

  bool factor = false;
  for (R_xlen_t i = 0; i < XLENGTH(classes) && !factor; i++)
    factor = strcmp(CHAR(STRING_ELT(classes, i)), "factor") == 0;
  if (!factor)
    return NULL;

  SEXP levels = rws_map_attributes(x, find_attribute, Rf_install("levels"));
  return levels != NULL && TYPEOF(levels) == STRSXP && !ALTREP(levels) ? levels : NULL;
}

/* Whether 'x' can be a coded column of a table of 'rows' rows whose
   elements are 'items': a vector that would go out as a literal, as far as
   that can be told before the elements ahead of it are written. Nothing
   here runs package code. Keep in step with write_held(). */
static bool codable(rws_writer* w, const SEXP* items, R_xlen_t at, size_t rows)
{
  SEXP x = items[at];
  int type = TYPEOF(x);
  if (type != LGLSXP && type != INTSXP && type != REALSXP && type != STRSXP)
    return false;

  return !ALTREP(x) && (size_t) XLENGTH(x) == rows &&
    rws_map_attributes(x, find_attribute, R_DimSymbol) == NULL &&
    !rws_has_class_wrapper(w, x, true) &&
    !rws_column_is_reference(w, items, (unsigned) at, x);
}

/* Whether the numbers of 'x', 'size' bytes with the hash 'hash', are those
   of a column that is planned already. The writer makes a reference to
   that one of 'x' where it keeps such bytes to refer to, so the codes of
   'x' would be in the table for nothing. If the bytes are gone by the time
   'x' is written, it is written as any vector is. */
static bool repeats_planned(const rws_writer* w, const rws_table_plan* plan, SEXP x, uint64_t hash, size_t size)
{
  if (!rws_tracks_payload(&w->histories.payloads, size))
    return false;

  for (unsigned j = 0; j < plan->count; j++) {
    const rws_planned_column* column = &plan->columns[j];
    if (column->hash == hash && TYPEOF(column->vector) == TYPEOF(x) &&
        memcmp(DATAPTR_RO(column->vector), DATAPTR_RO(x), size) == 0)
      return true;
  }
  return false;
}

static const uint64_t na_bits = UINT64_C(0x7ff00000000007a2);

/* The whole numbers that the doubles are, if all of them are one that a
   reader makes the same double of again, or R's NA. */
static bool whole_doubles(const double* data, size_t n, int64_t* values)
{
  for (size_t i = 0; i < n; i++) {
    uint64_t bits;
    memcpy(&bits, &data[i], sizeof(bits));
    if (bits == na_bits) {
      values[i] = RWS_TC_MISSING;
      continue;
    }

    double value = data[i];
    /* false for a NaN, which is not R's NA here */
    if (!(value >= -RWS_WHOLE_LIMIT && value <= RWS_WHOLE_LIMIT))
      return false;

    int64_t whole = (int64_t) value;
    double back = (double) whole;
    /* the bits, so that a negative zero is not taken for zero */
    if (memcmp(&back, &value, sizeof(back)) != 0)
      return false;
    values[i] = whole;
  }
  return true;
}

/* Integers as they are, or as codes from zero if all of them are from
   'first' to 'first' + 'labels' - 1: '*coded' then says so. */
static void whole_integers(const int* data, size_t n, int first, uint64_t labels, int64_t* values, bool* coded)
{
  *coded = labels != 0;
  for (size_t i = 0; i < n && *coded; i++) {
    int64_t code = (int64_t) data[i] - first;
    *coded = data[i] == NA_INTEGER || (code >= 0 && (uint64_t) code < labels);
  }

  int64_t bias = *coded ? first : 0;
  for (size_t i = 0; i < n; i++)
    values[i] = data[i] == NA_INTEGER ? RWS_TC_MISSING : (int64_t) data[i] - bias;
}

typedef struct label {
  SEXP string;
  uint32_t first; /* its place in the order of first use */
  uint32_t id;    /* what the writer has it as, if it was written before */
  bool written;
} label;

/* The strings that were written before come first, in the order that they
   were written in: each is then a reference a little further on than the
   last, which takes less than references in any other order. The others
   follow by their bytes, which puts those that begin alike side by side,
   and then in the order they first occur: two strings can have the same
   bytes in different encodings. */
static int compare_labels(const void* left, const void* right)
{
  const label* a = left;
  const label* b = right;
  if (a->written != b->written)
    return a->written ? -1 : 1;
  if (a->written)
    return a->id < b->id ? -1 : a->id > b->id;

  size_t la = (size_t) LENGTH(a->string), lb = (size_t) LENGTH(b->string);
  int order = memcmp(CHAR(a->string), CHAR(b->string), la < lb ? la : lb);
  if (order != 0)
    return order;
  if (la != lb)
    return la < lb ? -1 : 1;
  return a->first < b->first ? -1 : a->first > b->first;
}

/* A character column is coded if at most one row in this many has a
   string of its own. The others have ways of their own that suit them
   better: numbers, dates, keys. */
#define ROWS_PER_LABEL 4

/* The codes of the strings of a column in the order of its distinct
   strings that compare_labels() gives, which are left in '*sorted'.
   Returns false if there are too many of them, or no memory. */
static bool string_codes(
  rws_writer* w,
  const SEXP* strings,
  size_t n,
  int64_t* values,
  SEXP** sorted,
  uint64_t* count
) {
  size_t most = n / ROWS_PER_LABEL;
  if (most > RWS_TABLE_MAX_LABELS)
    most = RWS_TABLE_MAX_LABELS;

  /* as write_dictionary() has it, which is done with the table by now */
  rws_table* table = &w->dictionary;
  if (table->capacity > (size_t) 1 << (RWS_DICTIONARY_BITS + 2))
    rws_table_free(table);
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);

  for (size_t i = 0; i < n; i++) {
    if (i % RWS_BLOCK_SIZE == 0)
      rws_writer_poll(w);
    if (strings[i] == NA_STRING)
      continue;

    bool inserted;
    uint32_t* id = rws_table_insert(table, strings[i], &inserted);
    if (inserted) {
      if (table->count > most)
        return false;
      *id = (uint32_t) (table->count - 1);
    }
  }

  size_t distinct = table->count;
  label* labels = writer_allocate(w, distinct * sizeof(label));
  uint32_t* ranks = writer_allocate(w, distinct * sizeof(uint32_t));
  *sorted = writer_allocate(w, distinct * sizeof(SEXP));
  if (labels == NULL || ranks == NULL || *sorted == NULL)
    return false;

  for (size_t i = 0; i < table->capacity; i++) {
    if (table->keys[i] == NULL)
      continue;

    uint32_t id = 0;
    bool written = rws_table_get(&w->table, table->keys[i], &id);
    labels[table->ids[i]] = (label) { table->keys[i], table->ids[i], id, written };
  }
  qsort(labels, distinct, sizeof(label), compare_labels);
  for (size_t i = 0; i < distinct; i++) {
    ranks[labels[i].first] = (uint32_t) i;
    (*sorted)[i] = labels[i].string;
  }

  for (size_t i = 0; i < n; i++) {
    if (strings[i] == NA_STRING)
      values[i] = RWS_TC_MISSING;
    else
      values[i] = ranks[table->ids[rws_table_find(table, strings[i])]];
  }

  writer_release(w, ranks);
  writer_release(w, labels);
  *count = distinct;
  return true;
}

/* Let go of a plan, whether or not it is the writer's innermost yet. */
static void free_plan(rws_writer* w, rws_table_plan* plan, rws_tc_column* values)
{
  for (unsigned j = 0; j < plan->count; j++) {
    writer_release(w, plan->columns[j].strings);
    if (values != NULL)
      writer_release(w, values[j].values);
  }
  writer_release(w, values);
  writer_release(w, plan->coded);
  writer_release(w, plan->columns);
  writer_release(w, plan);
}

/*
 * The codes of a column of strings as the indices of a dictionary of its
 * strings are: each the number of different strings ahead of where its
 * own first occurs, a missing string counting as one. 'first' has room
 * for one index more than there are labels.
 */
static void first_use_indices(const int64_t* codes, size_t n, uint64_t labels, uint32_t* first, uint32_t* indices)
{
  memset(first, 0xff, ((size_t) labels + 1) * sizeof(uint32_t));

  uint32_t next = 0;
  for (size_t i = 0; i < n; i++) {
    uint32_t* index = &first[codes[i] == RWS_TC_MISSING ? labels : (uint64_t) codes[i]];
    if (*index == UINT32_MAX)
      *index = next++;
    indices[i] = *index;
  }
}

/* Whether 'x' is a vector of numbers that later columns of a table of
   'rows' rows can follow from as they are written one by one. */
static bool numbers_of_table(rws_writer* w, SEXP x, size_t rows)
{
  int type = TYPEOF(x);
  return (type == LGLSXP || type == INTSXP || type == REALSXP) && !ALTREP(x) && (size_t) XLENGTH(x) == rows &&
    rws_map_attributes(x, find_attribute, R_DimSymbol) == NULL &&
    !rws_has_class_wrapper(w, x, true);
}

static rws_literal literal_of(SEXP x, size_t rows, bool counted)
{
  rws_literal literal = { DATAPTR_RO(x), rows, sizeof(int), RWS_INT, counted, false };
  if (TYPEOF(x) == REALSXP) {
    literal.width = sizeof(double);
    literal.kind = RWS_REAL;
  } else if (TYPEOF(x) == LGLSXP) {
    literal.kind = RWS_LGL;
  }
  return literal;
}

/*
 * What the planned columns are estimated to take if they are written one
 * by one, as the 'n' elements of the table are: see rws_literals_cost().
 * Zero if there is no memory to find out.
 *
 * A character column counts as the indices of a dictionary of its
 * strings here, which is how it would be written and what the columns
 * after it would follow from. Its strings are left out on both sides:
 * they are written either way. The vectors of numbers between the planned
 * columns are there for those to follow from.
 */
static size_t ordinary_cost(
  rws_writer* w,
  const rws_table_plan* plan,
  const rws_tc_column* values,
  const SEXP* items,
  R_xlen_t n
) {
  /* no further than the last of the planned columns */
  R_xlen_t end = 0;
  for (unsigned j = 0; end < n && j < plan->count; end++) {
    if (items[end] == plan->columns[j].vector)
      j++;
  }

  rws_literal* literals = writer_allocate(w, (size_t) end * sizeof(rws_literal));
  size_t* sizes = writer_allocate(w, (size_t) end * sizeof(size_t));
  bool known = literals != NULL && sizes != NULL;

  unsigned count = 0;
  unsigned j = 0;
  for (R_xlen_t i = 0; known && i < end; i++) {
    SEXP x = items[i];
    if (x != plan->columns[j].vector) {
      /* an object that the writer has already is not written again */
      if (numbers_of_table(w, x, plan->rows) && !rws_column_is_shared(w, items, (unsigned) i, x))
        literals[count++] = literal_of(x, plan->rows, false);
      continue;
    }

    if (plan->columns[j].flags & RWS_TABLE_STRINGS) {
      uint64_t labels = plan->columns[j].labels;
      uint32_t* indices = writer_allocate(w, plan->rows * sizeof(uint32_t));
      uint32_t* first = writer_allocate(w, ((size_t) labels + 1) * sizeof(uint32_t));
      known = indices != NULL && first != NULL;
      if (known)
        first_use_indices(values[j].values, plan->rows, labels, first, indices);
      writer_release(w, first);
      literals[count++] = (rws_literal) { indices, plan->rows, sizeof(uint32_t), RWS_INT, true, true };
    } else {
      literals[count++] = literal_of(x, plan->rows, true);
    }
    j++;
  }

  size_t apart = 0;
  if (known)
    rws_literals_cost(w, literals, count, sizes);
  for (unsigned i = 0; i < count; i++) {
    if (known)
      apart += sizes[i];
    if (literals[i].indices)
      writer_release(w, (void*) literals[i].data);
  }
  writer_release(w, sizes);
  writer_release(w, literals);
  return apart;
}

/* What the coded bytes take with all that goes with them: the marker, the
   rows and the count, what describes each column and names it where it is
   written, and the headers of the blocks. */
static size_t coded_cost(const rws_table_plan* plan)
{
  return plan->coded_size + 3 * RWS_VARINT_MAX + plan->count * (2 * RWS_VARINT_MAX + 2) +
    (plan->coded_size / RWS_BLOCK_SIZE + 1) * 8;
}

/*
 * Planning a table takes from seconds to minutes, and gains no more than
 * its columns take as they are. So a table is left alone if they are
 * estimated to take less than this, or less than a bit for so many of
 * its cells: columns that follow from each other, that count rows, or
 * that an earlier table has.
 */
#define WORTH_PLANNING 4096
#define CELLS_PER_BIT 4

static bool worth_planning(const rws_table_plan* plan, size_t apart)
{
  return apart >= WORTH_PLANNING && apart >= plan->rows * plan->count / (8 * CELLS_PER_BIT);
}

/* Each element of a table is compared with those before it, to leave
   out a column that is another one again. A list of more elements than
   this is not planned: the coder takes RWS_TABLE_MAX_COLUMNS of them at
   most. */
#define TABLE_MAX_ELEMENTS (16 * RWS_TABLE_MAX_COLUMNS)

rws_table_plan* rws_plan_table(rws_writer* w, const SEXP* items, R_xlen_t n)
{
  if (n > TABLE_MAX_ELEMENTS)
    return NULL;

  /* The rows of the table are those of its first column that is a vector
     and can be asked how long it is without running code of a package. */
  size_t rows = 0;
  for (R_xlen_t i = 0; i < n && rows == 0; i++) {
    int type = TYPEOF(items[i]);
    if (!ALTREP(items[i]) && (type == LGLSXP || type == INTSXP || type == REALSXP || type == STRSXP))
      rows = (size_t) XLENGTH(items[i]);
  }
  if (rows < RWS_TABLE_MIN_ROWS || rows > RWS_TABLE_MAX_ROWS)
    return NULL;

  unsigned most = RWS_TABLE_MAX_CELLS / rows < RWS_TABLE_MAX_COLUMNS
    ? (unsigned) (RWS_TABLE_MAX_CELLS / rows) : RWS_TABLE_MAX_COLUMNS;
  rws_table_plan* plan = writer_allocate(w, sizeof(rws_table_plan));
  rws_planned_column* columns = writer_allocate(w, most * sizeof(rws_planned_column));
  rws_tc_column* values = writer_allocate(w, most * sizeof(rws_tc_column));
  if (plan == NULL || columns == NULL || values == NULL) {
    writer_release(w, values);
    writer_release(w, columns);
    writer_release(w, plan);
    return NULL;
  }
  *plan = (rws_table_plan) { .rows = rows, .columns = columns };

  bool failed = false;
  for (R_xlen_t i = 0; i < n && plan->count < most && !failed; i++) {
    rws_writer_poll(w);
    if (!codable(w, items, i, rows))
      continue;

    SEXP x = items[i];
    int64_t* numbers = writer_allocate(w, rows * sizeof(int64_t));
    if (numbers == NULL) {
      failed = true;
      break;
    }

    rws_planned_column column = { .vector = x, .type = (uint8_t) TYPEOF(x) };
    bool coded = false;
    bool takes = true;
    switch (TYPEOF(x)) {
    case LGLSXP:
      whole_integers(LOGICAL(x), rows, 0, 2, numbers, &coded);
      column.labels = coded ? 2 : 0;
      column.hash = rws_hash_bytes(LOGICAL(x), rows * sizeof(int));
      break;
    case INTSXP: {
      SEXP levels = factor_levels(x);
      uint64_t count = levels != NULL ? (uint64_t) XLENGTH(levels) : 0;
      if (count > RWS_TABLE_MAX_LABELS)
        count = 0;
      whole_integers(INTEGER(x), rows, 1, count, numbers, &coded);
      column.labels = coded ? count : 0;
      column.flags = coded ? RWS_TABLE_ONE_BASED : 0;
      column.hash = rws_hash_bytes(INTEGER(x), rows * sizeof(int));
      break;
    }
    case REALSXP:
      takes = whole_doubles(REAL(x), rows, numbers);
      if (takes)
        column.hash = rws_hash_bytes(REAL(x), rows * sizeof(double));
      break;
    default:
      takes = string_codes(w, STRING_PTR_RO(x), rows, numbers, &column.strings, &column.labels);
      column.flags = RWS_TABLE_STRINGS;
      /* of which strings they are, not of what the strings say */
      if (takes)
        column.hash = rws_hash_bytes(STRING_PTR_RO(x), rows * sizeof(SEXP));
      break;
    }

    size_t size = rows * (TYPEOF(x) == REALSXP ? sizeof(double) : sizeof(int));
    if (takes && TYPEOF(x) != STRSXP && repeats_planned(w, plan, x, column.hash, size))
      takes = false;

    if (!takes) {
      writer_release(w, column.strings);
      writer_release(w, numbers);
      continue;
    }
    columns[plan->count] = column;
    values[plan->count] = (rws_tc_column) { numbers, (int64_t) column.labels };
    plan->count++;
  }

  /* RWS_TABLES=1 has every table coded that the coder takes */
  bool compared = w->policy.try_tables != RWS_FULL;
  bool use = !failed && plan->count != 0 && rws_tc_plans(plan->count, rows);
  size_t apart = 0;
  if (use && compared) {
    apart = ordinary_cost(w, plan, values, items, n);
    use = worth_planning(plan, apart);
  }

  rws_tc_host host = { w, writer_allocate, writer_release, writer_poll };
  rws_tc_output out = { 0 };
  use = use && rws_tc_encode(&host, values, plan->count, rows, &out);
  plan->coded = out.bytes;
  plan->coded_size = out.size;

  /* what a reader asks of the coded bytes before it makes room for the
     columns: see rws_read_table() */
  use = use && out.size != 0 &&
    (uint64_t) rows * plan->count * sizeof(int64_t) <= (uint64_t) out.size * RWS_MAX_EXPANSION;
  if (use && compared)
    use = coded_cost(plan) < apart;
  if (!use) {
    free_plan(w, plan, values);
    return NULL;
  }

  /* the numbers are in the coded bytes now */
  for (unsigned j = 0; j < plan->count; j++)
    writer_release(w, values[j].values);
  writer_release(w, values);

  /* Looking at the columns runs no code, though it can ready the writer
     for some: see rws_plain_elements(). */
  plan->callbacks = w->callbacks;
  plan->outer = w->coded;
  w->coded = plan;
  return plan;
}

void rws_write_table(rws_writer* w, rws_table_plan* plan)
{
  if (w->stats != NULL)
    w->stats->values[RWS_STAT_tables]++;
  w->versions |= RWS_VERSION_TABLES;
  rws_put_varint(w, RWS_TABLE_MARKER);
  rws_put_varint(w, plan->rows);
  rws_put_varint(w, plan->count);
  for (unsigned j = 0; j < plan->count; j++) {
    rws_put_varint(w, plan->columns[j].labels);
    rws_put_u8(w, plan->columns[j].flags);
  }
  rws_put_varint(w, plan->coded_size);

  rws_category(w, RWS_STAT_numeric);
  rws_writer_flush(w, 1);
  rws_binary_blocks(w, plan->coded, plan->coded_size);
  rws_category(w, RWS_STAT_metadata);

  writer_release(w, plan->coded);
  plan->coded = NULL;
}

void rws_end_table_plan(rws_writer* w, rws_table_plan* plan)
{
  w->coded = plan->outer;
  free_plan(w, plan, NULL);
}

/* A column that is not taken leaves its codes in the table, where no
   reader looks for them: one that code changed after the table was
   planned, and one whose class has a wrapper by now that it had not then,
   which never comes here. The table is in the file before any such code
   runs, so the file is larger by those codes and right. */
rws_planned_column* rws_take_planned_column(rws_writer* w, SEXP vector, size_t size, unsigned* index)
{
  rws_table_plan* plan = w->coded;
  if (plan == NULL || plan->filling != w->filling)
    return NULL;

  for (unsigned j = 0; j < plan->count; j++) {
    rws_planned_column* column = &plan->columns[j];
    if (column->vector != vector)
      continue;

    /* The plan does not hold its vectors: code can have taken one out of
       the table since, and another vector, of any type, can be where it
       was. One of another type is no column of the table, whatever its
       bytes are. */
    if (TYPEOF(vector) != column->type)
      return NULL;

    bool strings = (column->flags & RWS_TABLE_STRINGS) != 0;
    size_t width = strings ? sizeof(SEXP) : column->type == REALSXP ? sizeof(double) : sizeof(int);
    if (column->taken || size != plan->rows * width || !rws_can_expand(w, size))
      return NULL;

    /* Code that ran since the columns were looked at can have changed
       them, so they are compared with what was coded: numbers by their
       values, strings by which ones they are. The writer holds the
       strings that were coded from the first such code on, so the same
       ones still say the same: see hold_planned_strings(). */
    if (plan->callbacks != w->callbacks) {
      const void* data = strings ? (const void*) STRING_PTR_RO(vector) : DATAPTR_RO(vector);
      if (rws_hash_bytes(data, size) != column->hash)
        return NULL;
    }

    if (w->stats != NULL)
      w->stats->values[RWS_STAT_table_columns]++;
    column->taken = true;
    *index = j;
    return column;
  }
  return NULL;
}

/*
 * A column of strings that was coded with its table enters the histories
 * as the indices of a dictionary do, counted in the order that its strings
 * first occur in, a missing one among them: the columns after it are
 * coded from it and looked up in it as they are after a dictionary. A
 * reader has the same of the column's codes: see
 * rws_remember_coded_strings().
 */
void rws_remember_table_strings(rws_writer* w, const SEXP* strings, size_t n)
{
  uint32_t* indices = writer_allocate(w, n * sizeof(uint32_t));
  if (indices == NULL)
    rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) (n * sizeof(uint32_t)));

  /* as write_dictionary() has it, which is done with the table by now */
  rws_table* table = &w->dictionary;
  if (table->capacity > (size_t) 1 << (RWS_DICTIONARY_BITS + 2))
    rws_table_free(table);
  rws_table_reset(table, RWS_DICTIONARY_BITS + 2);

  for (size_t i = 0; i < n; i++) {
    if (i % RWS_BLOCK_SIZE == 0)
      rws_writer_poll(w);

    bool inserted;
    uint32_t* id = rws_table_insert(table, strings[i], &inserted);
    if (inserted)
      *id = (uint32_t) (table->count - 1);
    indices[i] = *id;
  }

  rws_remember_dictionary_indices(&w->histories, indices, n, 0, n);
  writer_release(w, indices);
}

/* ---- reading a table ---- */

static void* reader_allocate(void* self, size_t bytes)
{
  rws_reader* r = self;
  void* block = rws_memory_allocate(&r->codec_memory, bytes);
  if (block == NULL)
    rws_no_memory("rws: cannot allocate a buffer of %.0f bytes", (double) bytes);
  return block;
}

static void reader_release(void* self, void* block)
{
  rws_reader* r = self;
  rws_memory_release(&r->codec_memory, block);
}

/* A decoder calls this every few thousand rows of a pass. Each call counts
   as this many bytes towards the next look for an interrupt, which is then
   one in so many calls. */
#define POLL_BYTES ((size_t) 1 << 20)

static void reader_poll(void* self)
{
  rws_reader* r = self;
  r->unpolled += POLL_BYTES;
  rws_reader_poll(r);
}

void rws_read_table(rws_reader* r)
{
  uint64_t rows = rws_get_varint(r);
  uint64_t count = rws_get_varint(r);
  if (rows < RWS_TABLE_MIN_ROWS || rows > RWS_TABLE_MAX_ROWS || count == 0 || count > RWS_TABLE_MAX_COLUMNS ||
      rows * count > RWS_TABLE_MAX_CELLS)
    rws_corrupt("invalid coded table");

  rws_coded_table* table = reader_allocate(r, sizeof(rws_coded_table));
  *table = (rws_coded_table) { (size_t) rows, 0, NULL, NULL, r->coded };
  r->coded = table;
  table->columns = reader_allocate(r, (size_t) count * sizeof(rws_coded_column));
  for (uint64_t j = 0; j < count; j++) {
    uint64_t labels = rws_get_varint(r);
    uint8_t flags = rws_get_u8(r);
    bool strings = (flags & RWS_TABLE_STRINGS) != 0;
    if (labels > RWS_TABLE_MAX_LABELS || (flags & ~(RWS_TABLE_ONE_BASED | RWS_TABLE_STRINGS)) != 0 ||
        (strings && (flags & RWS_TABLE_ONE_BASED)))
      rws_corrupt("invalid coded table");
    table->columns[j] = (rws_coded_column) { NULL, labels, flags };
    table->count++;
  }

  uint64_t size = rws_get_varint(r);
  if (size == 0 || size > r->input_size || rows * count * sizeof(int64_t) > size * (uint64_t) RWS_MAX_EXPANSION)
    rws_corrupt("invalid coded table");

  uint8_t* coded = reader_allocate(r, (size_t) size);
  rws_get_bytes(r, coded, (size_t) size);
  rws_tc_column* columns = reader_allocate(r, (size_t) count * sizeof(rws_tc_column));
  for (unsigned j = 0; j < table->count; j++) {
    table->columns[j].values = reader_allocate(r, (size_t) rows * sizeof(int64_t));
    columns[j] = (rws_tc_column) { table->columns[j].values, (int64_t) table->columns[j].labels };
  }

  rws_tc_host host = { r, reader_allocate, reader_release, reader_poll };
  if (!rws_tc_decode(&host, coded, (size_t) size, columns, table->count, (size_t) rows))
    rws_corrupt("invalid coded table");

  /* Codes are within their labels. A column of strings without any has
     nothing but missing ones. */
  for (unsigned j = 0; j < table->count; j++) {
    const rws_coded_column* column = &table->columns[j];
    if (column->labels == 0 && !(column->flags & RWS_TABLE_STRINGS))
      continue;
    for (size_t i = 0; i < (size_t) rows; i++) {
      int64_t value = column->values[i];
      if (value != RWS_TC_MISSING && (value < 0 || (uint64_t) value >= column->labels))
        rws_corrupt("invalid coded table");
    }
  }

  reader_release(r, columns);
  reader_release(r, coded);
}

void rws_end_table(rws_reader* r)
{
  rws_coded_table* table = r->coded;
  r->coded = table->outer;
  for (unsigned j = 0; j < table->count; j++)
    reader_release(r, table->columns[j].values);
  reader_release(r, table->columns);
  reader_release(r, table);
}

rws_coded_column* rws_coded_column_for(rws_reader* r, uint8_t kind)
{
  rws_coded_table* table = r->coded;
  if (!(r->block_versions & RWS_VERSION_TABLES) || table == NULL || table->filling == NULL ||
      table->filling != r->filling)
    rws_corrupt("unexpected coded column");

  uint64_t index = rws_get_varint(r);
  if (index >= table->count || table->columns[index].values == NULL)
    rws_corrupt("invalid coded column");

  rws_coded_column* column = &table->columns[index];
  bool strings = (column->flags & RWS_TABLE_STRINGS) != 0;
  if (strings != (kind == RWS_STR))
    rws_corrupt("invalid coded column");
  return column;
}

void rws_read_coded_column(rws_reader* r, rws_coded_column* column, uint8_t kind, void* data, size_t n)
{
  const int64_t* values = column->values;
  int64_t bias = column->flags & RWS_TABLE_ONE_BASED ? 1 : 0;
  if (kind == RWS_REAL) {
    const int64_t limit = (int64_t) RWS_WHOLE_LIMIT;
    double* out = data;
    for (size_t i = 0; i < n; i++) {
      if (values[i] == RWS_TC_MISSING) {
        memcpy(&out[i], &na_bits, sizeof(na_bits));
        continue;
      }
      if (values[i] < -limit - bias || values[i] > limit - bias)
        rws_corrupt("invalid coded column");
      out[i] = (double) (values[i] + bias);
    }
  } else {
    int* out = data;
    for (size_t i = 0; i < n; i++) {
      if (values[i] == RWS_TC_MISSING) {
        out[i] = NA_INTEGER;
        continue;
      }
      /* the least integer is NA */
      if (values[i] <= INT32_MIN - bias || values[i] > INT32_MAX - bias)
        rws_corrupt("invalid coded column");
      out[i] = (int) (values[i] + bias);
    }
  }

  r->unpolled += n * (kind == RWS_REAL ? sizeof(double) : sizeof(int));
  rws_take_coded_column(r, column);
}

void rws_remember_coded_strings(rws_reader* r, const rws_coded_column* column)
{
  size_t n = r->coded->rows;
  uint32_t* indices = reader_allocate(r, n * sizeof(uint32_t));
  uint32_t* first = reader_allocate(r, ((size_t) column->labels + 1) * sizeof(uint32_t));

  /* rws_read_table() has checked the codes against the labels */
  first_use_indices(column->values, n, column->labels, first, indices);
  rws_remember_dictionary_indices(&r->histories, indices, n, 0, n);
  reader_release(r, first);
  reader_release(r, indices);
}

void rws_take_coded_column(rws_reader* r, rws_coded_column* column)
{
  reader_release(r, column->values);
  column->values = NULL;
}

/* ---- blocks of the byte model ---- */

/* Look for the names a fit or plot is likely to have. Wait for a
   ggproto object before training on the structure of a plot: a mention
   of ggplot2 alone is common in code. A false hit costs time and can
   change the predictions, never the bytes decoded. */
static unsigned model_histories(const uint8_t* data, size_t n, unsigned used)
{
  unsigned flags = used;
  for (size_t i = 0; i + 7 <= n && flags != RWS_MODEL_HISTORIES; i++) {
    if (data[i] == 'g' && memcmp(data + i, "ggplot2", 7) == 0)
      flags |= RWS_MODEL_GGPLOT;
    if (data[i] == 'g' && memcmp(data + i, "ggproto", 7) == 0)
      flags |= RWS_MODEL_PLOT_STRUCTURE;
    if (data[i] == 'C' && i + 10 <= n && memcmp(data + i, "C_plot_new", 10) == 0)
      flags |= RWS_MODEL_GRAPHICS;
    if (data[i] == '(' && i + 11 <= n && memcmp(data + i, "(Intercept)", 11) == 0)
      flags |= RWS_MODEL_LINEAR;
    if (data[i] == 'c' && i + 12 <= n && memcmp(data + i, "coefficients", 12) == 0)
      flags |= RWS_MODEL_LINEAR;
  }
  return flags & ~used;
}

static void add_history(rws_bc_model* model, const uint8_t* packed, size_t size, size_t n, bool learn)
{
  uint8_t* bytes = malloc(n);
  if (bytes == NULL)
    rws_no_memory("rws: cannot allocate memory");
  rws_zstd_decoder* decoder = rws_zstd_decoder_create();
  bool ok = decoder != NULL && rws_zstd_decompress(decoder, packed, size, bytes, n);
  rws_zstd_decoder_free(decoder);
  if (ok) {
    if (learn)
      rws_bc_learn(model, RWS_BC_TEXT, bytes, n);
    else
      rws_bc_seed(model, bytes, n);
  }
  free(bytes);
  if (!ok)
    rws_no_memory("rws: cannot expand the byte model dictionary");
}

void rws_seed_byte_model(rws_bc_model* model, unsigned histories)
{
  if (histories & RWS_MODEL_LINEAR)
    add_history(model, linear_history, sizeof(linear_history), LINEAR_HISTORY_SIZE, false);
  if (histories & RWS_MODEL_GRAPHICS)
    add_history(model, graphics_history, sizeof(graphics_history), GRAPHICS_HISTORY_SIZE, false);
  if (histories & RWS_MODEL_GGPLOT)
    add_history(model, ggplot_history, sizeof(ggplot_history), GGPLOT_HISTORY_SIZE, false);
  if (histories & RWS_MODEL_PLOT_STRUCTURE)
    add_history(model, plot_structure_history, sizeof(plot_structure_history), PLOT_STRUCTURE_HISTORY_SIZE, true);
}

/*
 * A block of the writer's buffer is coded twice: as it would be without
 * the model, with all that compact mode tries, and by the model. It goes
 * out as whichever takes less, or as it is if that takes no more. The
 * model takes the block in each way, and so does a reader's: a block
 * that goes out the first way follows the header of an
 * RWS_CODEC_LEARNED_BLOCK block, which says that it is one of the
 * model's.
 */
void rws_begin_model_block(rws_writer* w)
{
  if (w->byte_model == NULL) {
    w->byte_model = rws_bc_create();
    if (w->byte_model == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }
  if (w->kept_block == NULL) {
    w->kept_block = malloc(RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX);
    if (w->kept_block == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }

  w->kept_size = 0;
  w->keeping = true;
}

size_t rws_end_model_block(rws_writer* w, const uint8_t* data, size_t n, bool* kept)
{
  w->keeping = false;
  w->versions |= RWS_VERSION_BYTE_MODEL;

  uint8_t header[RWS_BLOCK_HEADER_MAX];
  uint8_t* end = rws_encode_varint(header, n);

  /* the block that was kept has a header of its own, which the bytes as
     they are do without */
  *kept = w->kept_size < n;
  size_t least = *kept ? w->kept_size : n;

  unsigned histories = model_histories(data, n, w->model_histories);
  if (histories) {
    rws_seed_byte_model(w->byte_model, histories);
    w->model_histories |= histories;
  }
  /* The search for the block that was kept is done with the buffers,
     and only what takes less than the other ways is of use. */
  uint8_t* coded = w->workspace.second;
  size_t size = rws_bc_encode(w->byte_model, RWS_BC_TEXT, data, n, coded, least - 1);
  /* The model takes long over a block, and the last look was before it:
     after the last block of a write there is no other. */
  rws_writer_poll(w);

  uint8_t stored[RWS_VARINT_MAX];
  if (size != 0 && size + (size_t) (rws_encode_varint(stored, size) - stored) < least) {
    *kept = false;
    *end++ = (uint8_t) (histories | RWS_CODEC_MODEL);
    end = rws_encode_varint(end, size);
    rws_writer_write(w, header, (size_t) (end - header));
    rws_writer_write(w, coded, size);
    return (size_t) (end - header) + size;
  }

  *end++ = (uint8_t) (histories | (*kept ? RWS_CODEC_LEARNED_BLOCK : RWS_CODEC_LEARNED));
  rws_writer_write(w, header, (size_t) (end - header));
  if (*kept)
    rws_writer_write(w, w->kept_block, w->kept_size);
  else
    rws_writer_write(w, data, n);
  return (size_t) (end - header) + least;
}

rws_bc_model* rws_reader_byte_model(rws_reader* r)
{
  if (r->byte_model == NULL) {
    r->byte_model = rws_bc_create();
    if (r->byte_model == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }
  return r->byte_model;
}
