#include <stdlib.h>

#include "rws-internal.h"

/*
 * What archive mode adds to compact mode, around the two coders that do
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
  return levels != NULL && TYPEOF(levels) == STRSXP ? levels : NULL;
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
} label;

/* By their bytes, and then in the order they first occur: two strings can
   have the same bytes in different encodings. */
static int compare_labels(const void* left, const void* right)
{
  const label* a = left;
  const label* b = right;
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

/* The codes of the strings of a column in the sorted order of its distinct
   strings, which are left in '*sorted'. Returns false if there are too
   many of them, or no memory. */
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
    if (table->keys[i] != NULL)
      labels[table->ids[i]] = (label) { table->keys[i], table->ids[i] };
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

/* Whether the coded bytes come to less than the columns are estimated to
   take one by one. A character column counts as its codes on both sides:
   its strings are written either way. */
static bool pays(rws_writer* w, const rws_table_plan* plan, const rws_tc_column* values)
{
  rws_literal* literals = writer_allocate(w, plan->count * sizeof(rws_literal));
  if (literals == NULL)
    return false;

  bool known = true;
  for (unsigned j = 0; j < plan->count; j++) {
    const rws_planned_column* column = &plan->columns[j];
    SEXP x = column->vector;
    literals[j] = (rws_literal) { NULL, plan->rows, sizeof(int), RWS_INT };
    if (column->flags & RWS_TABLE_STRINGS) {
      int* codes = writer_allocate(w, plan->rows * sizeof(int));
      known = known && codes != NULL;
      for (size_t i = 0; known && i < plan->rows; i++)
        codes[i] = values[j].values[i] == RWS_TC_MISSING ? NA_INTEGER : (int) values[j].values[i];
      literals[j].data = codes;
    } else {
      literals[j].data = DATAPTR_RO(x);
      if (TYPEOF(x) == REALSXP) {
        literals[j].width = sizeof(double);
        literals[j].kind = RWS_REAL;
      } else if (TYPEOF(x) == LGLSXP) {
        literals[j].kind = RWS_LGL;
      }
    }
  }

  size_t apart = known ? rws_literals_cost(w, literals, plan->count) : 0;
  for (unsigned j = 0; j < plan->count; j++) {
    if (plan->columns[j].flags & RWS_TABLE_STRINGS)
      writer_release(w, (void*) literals[j].data);
  }
  writer_release(w, literals);

  /* the marker, the rows and the count, what describes each column and
     names it where it is written, and the headers of the blocks */
  size_t together = plan->coded_size + 3 * RWS_VARINT_MAX + plan->count * (2 * RWS_VARINT_MAX + 2) +
    (plan->coded_size / RWS_BLOCK_SIZE + 1) * 8;
  return together < apart;
}

rws_table_plan* rws_plan_table(rws_writer* w, const SEXP* items, R_xlen_t n)
{
  /* the rows of the table are those of its first column that is a vector */
  size_t rows = 0;
  for (R_xlen_t i = 0; i < n && rows == 0; i++) {
    int type = TYPEOF(items[i]);
    if (type == LGLSXP || type == INTSXP || type == REALSXP || type == STRSXP)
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

    rws_planned_column column = { .vector = x };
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
      column.hash = rws_hash_bytes(REAL(x), rows * sizeof(double));
      break;
    default:
      takes = string_codes(w, STRING_PTR_RO(x), rows, numbers, &column.strings, &column.labels);
      column.flags = RWS_TABLE_STRINGS;
      break;
    }

    if (!takes) {
      writer_release(w, column.strings);
      writer_release(w, numbers);
      continue;
    }
    columns[plan->count] = column;
    values[plan->count] = (rws_tc_column) { numbers, (int64_t) column.labels };
    plan->count++;
  }

  rws_tc_host host = { w, writer_allocate, writer_release, writer_poll };
  rws_tc_output out = { 0 };
  bool use = !failed && plan->count != 0 && rws_tc_encode(&host, values, plan->count, rows, &out);
  plan->coded = out.bytes;
  plan->coded_size = out.size;

  /* what a reader asks of the coded bytes before it makes room for the
     columns: see rws_read_table() */
  use = use && out.size != 0 &&
    (uint64_t) rows * plan->count * sizeof(int64_t) <= (uint64_t) out.size * RWS_MAX_EXPANSION;
  if (use && w->policy.try_tables != RWS_FULL)
    use = pays(w, plan, values);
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

rws_planned_column* rws_take_planned_column(rws_writer* w, SEXP vector, size_t size, unsigned* index)
{
  rws_table_plan* plan = w->coded;
  if (plan == NULL || plan->filling != w->filling)
    return NULL;

  for (unsigned j = 0; j < plan->count; j++) {
    rws_planned_column* column = &plan->columns[j];
    if (column->vector != vector)
      continue;

    bool strings = (column->flags & RWS_TABLE_STRINGS) != 0;
    size_t width = strings ? sizeof(SEXP) : TYPEOF(vector) == REALSXP ? sizeof(double) : sizeof(int);
    if (column->taken || size != plan->rows * width || !rws_can_expand(w, size))
      return NULL;

    /* Code that ran since the columns were looked at can have changed
       them. Numbers are compared with what was coded. Strings are not:
       those that were coded may be gone. */
    if (plan->callbacks != w->callbacks &&
        (strings || rws_hash_bytes(DATAPTR_RO(vector), size) != column->hash))
      return NULL;

    column->taken = true;
    *index = j;
    return column;
  }
  return NULL;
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

void rws_take_coded_column(rws_reader* r, rws_coded_column* column)
{
  reader_release(r, column->values);
  column->values = NULL;
}

/* ---- blocks of the byte model ---- */

size_t rws_model_block(rws_writer* w, const uint8_t* data, size_t n, bool* learned)
{
  if (w->byte_model == NULL) {
    w->byte_model = rws_bc_create();
    if (w->byte_model == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }

  /* only what is smaller than the block is of use */
  uint8_t* coded = w->workspace.second;
  size_t size = rws_bc_encode(w->byte_model, RWS_BC_TEXT, data, n, coded, n - 1);

  uint8_t header[RWS_BLOCK_HEADER_MAX];
  uint8_t* end = rws_encode_varint(header, n);
  w->versions |= RWS_VERSION_BYTE_MODEL;

  /* the model has taken the block in either way */
  uint8_t stored[RWS_VARINT_MAX];
  *learned = size == 0 || size + (size_t) (rws_encode_varint(stored, size) - stored) >= n;
  if (*learned) {
    *end++ = RWS_CODEC_LEARNED;
    rws_writer_write(w, header, (size_t) (end - header));
    rws_writer_write(w, data, n);
    return (size_t) (end - header) + n;
  }

  *end++ = RWS_CODEC_MODEL;
  end = rws_encode_varint(end, size);
  rws_writer_write(w, header, (size_t) (end - header));
  rws_writer_write(w, coded, size);
  return (size_t) (end - header) + size;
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
