#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#include "rws-internal.h"

static SEXP read_item(rws_reader* r);

/* ---- roots ---- */

/*
 * An object that has to stay alive while other items are read is kept in
 * a list of the reader's own, and not on R's protection stack. That stack
 * has a fixed size, which a few thousand objects nested inside one another
 * would use up; how deep a writer can go is bounded by the C stack, which
 * is far larger, and what was written has to be readable.
 *
 * PROTECT() is still the thing to use for an object that no read_item()
 * happens under, and costs less.
 */
static void keep(rws_reader* r, SEXP x)
{
  R_xlen_t capacity = XLENGTH(r->roots);
  if (r->n_roots == capacity) {
    PROTECT(x);
    SEXP roots = PROTECT(Rf_allocVector(VECSXP, capacity * 2));
    for (R_xlen_t i = 0; i < capacity; i++) {
      SET_VECTOR_ELT(roots, i, VECTOR_ELT(r->roots, i));

      /* see grow_table() for why the old list lets go */
      SET_VECTOR_ELT(r->roots, i, R_NilValue);
    }

    SET_VECTOR_ELT(r->tables, 2, roots);
    r->roots = roots;
    UNPROTECT(2);
  }

  SET_VECTOR_ELT(r->roots, r->n_roots++, x);
}

/* Let go of the last 'n' objects kept. */
static void release(rws_reader* r, int n)
{
  for (int i = 0; i < n; i++)
    SET_VECTOR_ELT(r->roots, --r->n_roots, R_NilValue);
}

/* ---- ids ---- */

/* Make room for another page. Only the directory moves, so the entries
   on earlier pages keep their single reference from the table. */
RWS_REQUIRES(n > 0 && n <= R_XLEN_T_MAX / RWS_PAGE_SIZE)
RWS_REQUIRES(table->capacity >= RWS_PAGE_SIZE && table->room <= n)
RWS_ENSURES(n < table->room) RWS_PRESERVES(table, count)
static void grow_directory(rws_reader* r, rws_id_table* table, R_xlen_t n)
{
  R_xlen_t capacity = n == 1 ? 4 : 2 * n;
  SEXP pages = PROTECT(Rf_allocVector(VECSXP, capacity));
  if (n == 1)
    SET_VECTOR_ELT(pages, 0, table->page);
  else {
    for (R_xlen_t i = 0; i < n; i++)
      SET_VECTOR_ELT(pages, i, VECTOR_ELT(table->pages, i));
  }

  rws_string_page* pointers = NULL;
  if (table == &r->strings) {
    pointers = realloc(table->directory, (size_t) capacity * sizeof(*pointers));
    if (pointers == NULL)
      rws_no_memory("rws: cannot allocate memory");

    pointers[0].strings = table->first;
  }
  RWS_BOUND((size_t) table->capacity <= (size_t) capacity * RWS_PAGE_SIZE);
  table->room = (size_t) capacity;
  table->directory = pointers;

  SET_VECTOR_ELT(r->tables, table == &r->strings ? 1 : 0, pages);
  table->pages = pages;
  UNPROTECT(1);
}

RWS_TAKES(pages, index + 1) RWS_REQUIRES(index <= R_XLEN_T_MAX / RWS_PAGE_SIZE)
RWS_REQUIRES(XLENGTH(page) == RWS_PAGE_SIZE)
static inline void cache_string_page(rws_string_page* pages, size_t index, SEXP page)
{
  pages[index].strings = STRING_PTR_RO(page);
}

RWS_ENSURES(table->count < table->capacity)
static void grow_table(rws_reader* r, rws_id_table* table)
{
  SEXPTYPE type = table == &r->strings ? STRSXP : VECSXP;
  R_xlen_t n = table->count;
  if (n < RWS_PAGE_SIZE) {
    /* Small inputs need just one short vector and no directory. */
    R_xlen_t size = n == 0 ? 64 : 2 * n;
    if (size > RWS_PAGE_SIZE)
      size = RWS_PAGE_SIZE;
    SEXP page = PROTECT(Rf_allocVector(type, size));
    const SEXP* first = NULL;
    if (type == STRSXP) {
      for (R_xlen_t i = 0; i < n; i++)
        SET_STRING_ELT(page, i, table->first[i]);
      first = STRING_PTR_RO(page);
    } else {
      for (R_xlen_t i = 0; i < n; i++) {
        SET_VECTOR_ELT(page, i, VECTOR_ELT(table->page, i));

        /* R does not drop references when it collects the old table.
           A second reference would cause a copy on first modification. */
        SET_VECTOR_ELT(table->page, i, R_NilValue);
      }
    }

    SET_VECTOR_ELT(r->tables, type == STRSXP ? 1 : 0, page);
    table->page = page;
    table->capacity = size;
    table->first = first;
    UNPROTECT(1);
    return;
  }

  if (n > R_XLEN_T_MAX - RWS_PAGE_SIZE)
    rws_corrupt("too many table entries");

  R_xlen_t index = n / RWS_PAGE_SIZE;
  if ((size_t) index >= table->room)
    grow_directory(r, table, index);

  SEXP page = PROTECT(Rf_allocVector(type, RWS_PAGE_SIZE));
  SET_VECTOR_ELT(table->pages, index, page);
  if (type == STRSXP)
    cache_string_page(table->directory, (size_t) index, page);

  table->page = page;
  table->capacity = (index + 1) * RWS_PAGE_SIZE;
  UNPROTECT(1);
}

void rws_reader_init_tables(rws_reader* r)
{
  grow_table(r, &r->objects);
  grow_table(r, &r->strings);
  SET_VECTOR_ELT(r->tables, 2, r->roots = Rf_allocVector(VECSXP, 64));
}

static inline SEXP object_page(const rws_reader* r, R_xlen_t index)
{
  return r->objects.pages == NULL ? r->objects.page : VECTOR_ELT(r->objects.pages, index);
}

/* 'x' must be protected or kept: growing the table allocates. */
static void register_object(rws_reader* r, SEXP x)
{
  rws_id_table* table = &r->objects;
  if (RWS_UNLIKELY(table->count == table->capacity))
    grow_table(r, table);

  SET_VECTOR_ELT(table->page, table->count++ % RWS_PAGE_SIZE, x);
}

/* Two bits for each object id in 'object_bits'. */
#define RWS_OPEN_BIT 1u
#define RWS_NODE_BIT 2u /* see settle_reach() */

static inline unsigned object_bits(const rws_reader* r, R_xlen_t id)
{
  size_t byte = (size_t) id / 4;
  return byte < r->object_bits_size ? (r->object_bits[byte] >> (2 * (id % 4))) & 3u : 0;
}

static inline bool is_open(const rws_reader* r, R_xlen_t id)
{
  return (object_bits(r, id) & RWS_OPEN_BIT) != 0;
}

RWS_GHOST(RWS_NOINLINE) RWS_PRESERVES(r, n_open) RWS_PRESERVES(r, open_capacity)
static void set_object_bit(rws_reader* r, R_xlen_t id, unsigned bit)
{
  size_t byte = (size_t) id / 4;
  size_t old = r->object_bits_size;
  if (byte >= old) {
    size_t size = byte < 32 ? 64 : 2 * (byte + 1);
    uint8_t* bits = realloc(r->object_bits, size);
    if (bits == NULL)
      rws_no_memory("rws: cannot allocate memory");
    memset(bits + old, 0, size - old);
    r->object_bits_size = size;
    r->object_bits = bits;
  }

  r->object_bits[byte] |= (uint8_t) (bit << (2 * (id % 4)));
}

/*
 * A shared object needs its id before its contents are read so an
 * environment among them can refer back to it. Without a reference
 * object in between, that would put the object inside itself, which R
 * takes to be impossible: identical(), length() and `[[<-` then recurse
 * or loop until R dies. So an object is open while what it contains is
 * read, and a reference to it is refused unless a reference object has
 * been entered since; see open_from. A completed object can lead to an
 * open one as well; see settle_reach().
 *
 * Check by id so a reference to a completed sibling takes constant
 * time even in a deeply nested list. The ids are on a stack as well,
 * for a pairlist to close the heads of all its runs of cells at once.
 */
static size_t open_object(rws_reader* r, R_xlen_t id)
{
  size_t mark = r->n_open;
  if (id < 0)
    return mark;

  if (r->n_open == r->open_capacity) {
    size_t capacity = r->open_capacity == 0 ? 64 : 2 * r->open_capacity;
    R_xlen_t* ids = realloc(r->open_ids, capacity * sizeof(*ids));
    if (ids == NULL)
      rws_no_memory("rws: cannot allocate memory");
    size_t* reach = realloc(r->open_reach, capacity * sizeof(*reach));
    if (reach == NULL) {
      r->open_ids = ids; /* for cleanup on the way out */
      rws_no_memory("rws: cannot allocate memory");
    }
    r->open_capacity = capacity;
    r->open_ids = ids;
    r->open_reach = reach;
  }

  set_object_bit(r, id, RWS_OPEN_BIT);
  r->open_ids[r->n_open] = id;
  r->open_reach[r->n_open++] = r->reach.n_pending;
  return mark;
}

/* Close what was opened since open_object() returned 'mark'. */
static void close_objects(rws_reader* r, size_t mark)
{
  while (r->n_open > mark) {
    R_xlen_t id = r->open_ids[--r->n_open];
    RWS_TRUSTED_BOUND(
      id >= 0 && (size_t) id / 4 < r->object_bits_size,
      "open_object() set a bit for each id that it put here, and the bits are never fewer"
    );
    r->object_bits[id / 4] &= (uint8_t) ~(RWS_OPEN_BIT << (2 * (id % 4)));
  }
}

static void* grow_array(void* data, size_t* capacity, size_t size)
{
  size_t n = *capacity == 0 ? 64 : 2 * *capacity;
  if (n > SIZE_MAX / size)
    rws_no_memory("rws: cannot allocate memory");
  void* grown = realloc(data, n * size);
  if (grown == NULL)
    rws_no_memory("rws: cannot allocate memory");
  *capacity = n;
  return grown;
}

/*
 * An object completed inside a reference object can hold an open one
 * outside it, since the reference object is on that cycle. Once the
 * reference object is complete too, a reference to the completed object
 * from inside the open one would close the cycle without it. So an
 * object that reaches an open one other than through a reference object
 * keeps the ids it reaches it by, and a reference to it is refused as one
 * to the open object would be.
 *
 * While objects are read, 'reach.pending' holds the ids that what has
 * been read of them reaches open objects by: open objects referred to,
 * and completed objects that reach one. An object without an id leaves
 * them to what holds it. One with an id moves them to a node of its own
 * and leaves its own id in their place. A reference object drops them.
 */
static void note_reach(rws_reader* r, R_xlen_t id)
{
  rws_reach* reach = &r->reach;
  if (reach->n_pending == reach->pending_capacity)
    reach->pending = grow_array(reach->pending, &reach->pending_capacity, sizeof(*reach->pending));
  reach->pending[reach->n_pending++] = id;
}

/* For an id with RWS_NODE_BIT set. */
static rws_reach_node* find_node(const rws_reach* reach, R_xlen_t id)
{
  RWS_TRUSTED_BOUND(
    id >= 0 && (size_t) id < reach->places_capacity,
    "add_node() gave the id a place before make_node() set RWS_NODE_BIT"
  );
  RWS_TRUSTED_BOUND(reach->places[id] < reach->n_nodes, "and the place is that of its node, which stays");
  return &reach->nodes[reach->places[id]];
}

/* An array by id finds a node, and not a hash table: a file chooses the
   ids, and could pick ones that all start at one slot (#725). */
static void add_node(rws_reach* reach, R_xlen_t id, rws_reach_node node)
{
  while ((size_t) id >= reach->places_capacity)
    reach->places = grow_array(reach->places, &reach->places_capacity, sizeof(*reach->places));
  if (reach->n_nodes == reach->node_capacity)
    reach->nodes = grow_array(reach->nodes, &reach->node_capacity, sizeof(*reach->nodes));

  reach->places[id] = reach->n_nodes;
  reach->nodes[reach->n_nodes++] = node;
}

/* Whether 'highest' still names an open object; see reached(). */
static inline bool is_current(const rws_reader* r, const rws_reach_node* node)
{
  return node->highest < 0 || is_open(r, node->highest);
}

/* Find what 'node' reaches now that the object it named is complete. A
   node met again is up to date; a cycle among them would have been
   refused. Iterative, since they can lead from one to the next for as
   long as the input does. */
RWS_REQUIRES(node != 0)
static void update_reach(rws_reader* r, rws_reach_node* node)
{
  rws_reach* reach = &r->reach;
  size_t depth = 0;
  rws_reach_node* push = node;

  RWS_GHOST(size_t room = reach->stack_capacity;)

  for (;;) {
    RWS_TRUSTED_BOUND(
      reach->stack_capacity == room,
      "the loop stores to the stack, the nodes and the entries, which are memory of their own, and not to the reader"
    );
    RWS_BOUND(depth <= reach->stack_capacity);
    RWS_BOUND(push != NULL || depth > 0);
    if (push != NULL) {
      if (depth == reach->stack_capacity)
        reach->stack = grow_array(reach->stack, &reach->stack_capacity, sizeof(*reach->stack));
      RWS_GHOST(room = reach->stack_capacity;)
      reach->stack[depth++] = (rws_reach_frame) { (size_t) (push - reach->nodes), 0 };
      push->highest = -1;
      push = NULL;
    }

    RWS_TRUSTED_BOUND(reach->stack_capacity == room, "as above: a push stores to the stack and to a node");
    rws_reach_frame* frame = &reach->stack[depth - 1];
    RWS_TRUSTED_BOUND(frame->slot < reach->n_nodes, "each frame was pushed with the place of a node");
    rws_reach_node* current = &reach->nodes[frame->slot];
    if (frame->next == current->count) {
      if (--depth == 0)
        return;
      RWS_TRUSTED_BOUND(reach->stack[depth - 1].slot < reach->n_nodes, "each frame was pushed with the place of a node");
      rws_reach_node* parent = &reach->nodes[reach->stack[depth - 1].slot];
      if (current->highest > parent->highest)
        parent->highest = current->highest;
      continue;
    }

    RWS_TRUSTED_BOUND(
      current->start + frame->next < reach->n_entries,
      "make_node() added the node with 'count' entries from 'start' on, and 'next' is short of 'count'"
    );
    R_xlen_t entry = reach->entries[current->start + frame->next++];
    unsigned bits = object_bits(r, entry);
    if (bits & RWS_OPEN_BIT) {
      if (entry > current->highest)
        current->highest = entry;
      continue;
    }
    if (!(bits & RWS_NODE_BIT))
      continue;

    rws_reach_node* child = find_node(reach, entry);
    if (!is_current(r, child))
      push = child;
    else if (child->highest > current->highest)
      current->highest = child->highest;
  }
}

static RWS_NOINLINE R_xlen_t reached_through_node(rws_reader* r, R_xlen_t id)
{
  rws_reach_node* node = find_node(&r->reach, id);
  if (!is_current(r, node))
    update_reach(r, node);
  return node->highest;
}

/*
 * The highest id of an open object that object 'id' reaches other than
 * through a reference object, or -1. Open objects are the ones that hold
 * what is being read, and have higher ids the closer they are to it, so
 * the highest of them alone says whether a reference object is between.
 * A node keeps that id until its object is complete.
 */
static inline R_xlen_t reached(rws_reader* r, R_xlen_t id)
{
  unsigned bits = object_bits(r, id);
  if (RWS_UNLIKELY(bits != 0))
    return bits & RWS_OPEN_BIT ? id : reached_through_node(r, id);
  return -1;
}

static RWS_NOINLINE void make_node(rws_reader* r, R_xlen_t id, size_t mark)
{
  rws_reach* reach = &r->reach;
  rws_reach_node node = { -1, reach->n_entries, 0 };

  for (size_t i = mark; i < reach->n_pending; i++) {
    R_xlen_t entry = reach->pending[i];
    if (i > mark && entry == reach->pending[i - 1])
      continue;

    R_xlen_t highest = reached(r, entry);
    if (highest < 0)
      continue;
    if (highest > node.highest)
      node.highest = highest;

    if (reach->n_entries == reach->entries_capacity)
      reach->entries = grow_array(reach->entries, &reach->entries_capacity, sizeof(*reach->entries));
    reach->entries[reach->n_entries++] = entry;
    node.count++;
  }

  RWS_TRUSTED_BOUND(
    mark <= reach->pending_capacity,
    "'mark' was n_pending once, and so no more than the capacity, which only note_reach() changes, to more"
  );
  reach->n_pending = mark;
  if (node.count == 0)
    return;

  add_node(reach, id, node);
  set_object_bit(r, id, RWS_NODE_BIT);
  note_reach(r, id);
}

/* Once the object 'id' (-1 for one without an id) is complete. 'mark' is
   reach.n_pending from before anything it holds was read. */
static inline void settle_reach(rws_reader* r, R_xlen_t id, size_t mark)
{
  if (RWS_UNLIKELY(r->reach.n_pending != mark) && id >= 0)
    make_node(r, id, mark);
}

static inline SEXP referenced_object(rws_reader* r, uint64_t id)
{
  SEXP page = object_page(r, (R_xlen_t) (id / RWS_PAGE_SIZE));
  SEXP x = VECTOR_ELT(page, (R_xlen_t) (id % RWS_PAGE_SIZE));
  rws_mark_shared(x);

  return x;
}

/* Keep the ids in order. A shared pairlist gets its id before we
   know whether its tail will be left packed, so reserve its place. */
static void note_unrestored(rws_reader* r, SEXP detail)
{
  if (r->n_unrestored == r->unrestored_capacity)
    r->unrestored = grow_array(r->unrestored, &r->unrestored_capacity, sizeof(*r->unrestored));

  rws_unrestored entry = { r->objects.count - 1, detail, 0, NULL };
  r->unrestored[r->n_unrestored++] = entry;
}

static rws_unrestored* find_unrestored(const rws_reader* r, R_xlen_t id)
{
  size_t low = 0;
  size_t high = r->n_unrestored;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (r->unrestored[middle].id < id)
      low = middle + 1;
    else
      high = middle;
  }

  if (low >= r->n_unrestored || r->unrestored[low].id != id)
    return NULL;

  /* Usually a single link. A second one can arise when the first
     reached an open pairlist whose own tail was still to come. */
  rws_unrestored* entry = &r->unrestored[low];
  while (entry->tail != 0) {
    RWS_TRUSTED_BOUND(
      entry->tail <= r->n_unrestored,
      "a tail is the place, from one, of an entry that stays: only the last is dropped, and none leads to that one"
    );
    rws_unrestored* next = &r->unrestored[entry->tail - 1];
    if (next->tail != 0)
      entry->tail = next->tail;
    entry = next;
  }
  return entry;
}

static SEXP read_ref(rws_reader* r)
{
  uint64_t id = rws_get_varint(r);
  if (id >= (uint64_t) r->objects.count)
    rws_corrupt("reference to an unknown object");
  r->item_id = (R_xlen_t) id;

  R_xlen_t highest = reached(r, (R_xlen_t) id);
  if (RWS_UNLIKELY(highest >= 0)) {
    if (highest >= r->open_from)
      rws_corrupt("object contains itself");
    note_reach(r, (R_xlen_t) id);
  }

  return referenced_object(r, id);
}

/* Whether a child already defined the object being read; see write_postorder_marker(). */
static bool read_postorder_marker(rws_reader* r, uint8_t tag, SEXP* defined)
{
  if ((tag & RWS_FLAG_SHARED) == 0)
    return false;

  uint8_t marker = rws_get_u8(r);
  if (marker == RWS_MARKER_NEW)
    return false;
  if (marker != RWS_MARKER_DEFINED)
    rws_corrupt("invalid marker");

  *defined = read_ref(r);
  return true;
}

/* ---- strings ---- */

static bool is_ascii(const char* data, size_t n)
{
  size_t i = 0;

  for (; i + 8 <= n; i += 8) {
    uint64_t word;
    memcpy(&word, data + i, 8);
    if (word & UINT64_C(0x8080808080808080))
      return false;
  }

  for (; i < n; i++) {
    if ((unsigned char) data[i] & 0x80)
      return false;
  }

  return true;
}

/* R has no string with a zero byte in it, and signals an error of its own
   when asked to make one. */
static bool has_zero_byte(const char* data, size_t n)
{
  size_t i = 0;

  for (; i + 8 <= n; i += 8) {
    uint64_t word;
    memcpy(&word, data + i, 8);
    if ((word - UINT64_C(0x0101010101010101)) & ~word & UINT64_C(0x8080808080808080))
      return true;
  }

  for (; i < n; i++) {
    if (data[i] == '\0')
      return true;
  }

  return false;
}

static void* open_converter(rws_reader* r, const char* to)
{
  /* as R does it: what is called Latin-1 is Windows-1252 more often than not */
  void* converter = (void*) -1;
  if (strcmp(r->encoding, "ISO-8859-1") == 0)
    converter = Riconv_open(to, "CP1252");
  if (converter == (void*) -1)
    converter = Riconv_open(to, r->encoding);

  if (converter == (void*) -1)
    Rf_warning("rws: unsupported conversion from '%s' to '%s'", r->encoding, to);

  return converter;
}

/* The string that 'data' converts to, or NULL if it does not convert. */
static SEXP convert_string(rws_reader* r, void* converter, const char* data, size_t n, cetype_t mark)
{
  size_t capacity = n + 16;

  for (;;) {
    if (r->translated_capacity < capacity) {
      char* translated = realloc(r->translated, capacity);
      if (translated == NULL)
        rws_no_memory("rws: cannot allocate memory");

      r->translated = translated;
      r->translated_capacity = capacity;
    }

    const char* in = data;
    size_t in_left = n;
    char* out = r->translated;
    size_t out_left = capacity;

    /* the first call puts the converter back in its initial state */
    Riconv(converter, NULL, NULL, &out, &out_left);
    if (Riconv(converter, &in, &in_left, &out, &out_left) != (size_t) -1) {
      size_t size = capacity - out_left;
      return size <= INT_MAX ? Rf_mkCharLenCE(r->translated, (int) size, mark) : NULL;
    }

    if (errno != E2BIG)
      return NULL;
    capacity *= 2;
  }
}

/*
 * A string in the native encoding of the session that wrote it, read in a
 * session whose native encoding is another one. What R's unserialize()
 * does is done here: the string is converted to this session's encoding,
 * or to UTF-8 if it has characters that encoding lacks, and is left as it
 * is if that fails too.
 */
static SEXP read_native_string(rws_reader* r, const char* data, size_t n)
{
  if (r->to_native == NULL)
    r->to_native = open_converter(r, "");

  if (r->to_native != (void*) -1) {
    SEXP string = convert_string(r, r->to_native, data, n, r->native_mark);
    if (string != NULL)
      return string;
  }

  /* this session's encoding is UTF-8, so there is nothing else to try */
  if (r->native_mark == CE_UTF8 && r->to_native != (void*) -1)
    r->to_utf8 = (void*) -1;
  if (r->to_utf8 == NULL)
    r->to_utf8 = open_converter(r, "UTF-8");

  if (r->to_utf8 != (void*) -1) {
    SEXP string = convert_string(r, r->to_utf8, data, n, CE_UTF8);
    if (string != NULL)
      return string;
  }

  if (r->to_native == (void*) -1 && r->to_utf8 == (void*) -1) {
    if (!r->warned_untranslatable) {
      r->warned_untranslatable = true;
      Rf_warning("rws: strings not representable in native encoding will not be translated");
    }
  } else {
    Rf_warning(
      "rws: input string '%.*s' cannot be translated to UTF-8, is it valid in '%s'?",
      (int) n,
      data,
      r->encoding
    );
  }
  return Rf_mkCharLenCE(data, (int) n, CE_NATIVE);
}

/* While there is just one page, there is no directory to consult. */
RWS_REQUIRES(id < n && n <= R_XLEN_T_MAX)
RWS_TAKES(first, n < RWS_PAGE_SIZE ? n : RWS_PAGE_SIZE)
RWS_TAKES(pages, room) RWS_REQUIRES(n <= RWS_PAGE_SIZE || n <= room * RWS_PAGE_SIZE)
static inline SEXP string_at(
  const SEXP* first,
  const rws_string_page* pages,
  uint64_t id,
  uint64_t n RWS_GHOST(, size_t room)
) {
  if (n <= RWS_PAGE_SIZE)
    return first[id];
  return pages[id / RWS_PAGE_SIZE].strings[id % RWS_PAGE_SIZE];
}

static void remember_string(rws_reader* r, SEXP string, uint32_t* previous)
{
  rws_id_table* table = &r->strings;
  if (RWS_UNLIKELY(table->count == table->capacity))
    grow_table(r, table);

  if (previous != NULL)
    *previous = (uint32_t) table->count;
  SET_STRING_ELT(table->page, table->count++ % RWS_PAGE_SIZE, string);
}

static SEXP read_string_id(rws_reader* r, uint32_t* previous)
{
  rws_reader_poll(r);

  uint64_t value = rws_get_varint(r);
  if (value == 0)
    return NA_STRING;

  if (value & 1) {
    uint64_t id = value >> 1;
    if (previous != NULL) {
      if (id > UINT32_MAX)
        rws_corrupt("invalid string difference");
      uint32_t code = (uint32_t) id;
      *previous += (code >> 1) ^ (0u - (code & 1));
      id = *previous;
    }
    const rws_id_table* table = &r->strings;
    if (id >= (uint64_t) table->count)
      rws_corrupt("reference to an unknown string");

    return string_at(table->first, table->directory, id, (uint64_t) table->count RWS_GHOST(, table->room));
  }

  value = (value >> 1) - 1;
  uint64_t n = value >> 2;
  if (n > INT_MAX || n > r->input_size)
    rws_corrupt("string too long");

  cetype_t encoding;
  switch (value & 3) {
  case RWS_ENC_UTF8:
    encoding = CE_UTF8;
    break;
  case RWS_ENC_LATIN1:
    encoding = CE_LATIN1;
    break;
  case RWS_ENC_BYTES:
    encoding = CE_BYTES;
    break;
  default:
    encoding = CE_NATIVE;
    break;
  }

  const char* data = rws_get_span(r, (size_t) n);
  if (has_zero_byte(data, (size_t) n))
    rws_corrupt("zero byte in a string");

  SEXP string;
  if (r->translate && encoding == CE_NATIVE && !is_ascii(data, (size_t) n))
    string = read_native_string(r, data, (size_t) n);
  else
    string = Rf_mkCharLenCE(data, (int) n, encoding);
  PROTECT(string);

  remember_string(r, string, previous);
  UNPROTECT(1);
  return string;
}

static SEXP read_string(rws_reader* r)
{
  return read_string_id(r, NULL);
}

/* ---- attributes ---- */

/* Like R's unserialize(), build the attribute pairlist in order and
   attach it once. Attribute values are ordinary items. Even the length
   of the object they describe may be unknown until a shared tail arrives. */
static void read_attributes(rws_reader* r, SEXP x, R_xlen_t id)
{
  SEXP head = R_NilValue;
  SEXP tail = R_NilValue;
  bool object = Rf_isObject(x) != 0;
  for (;;) {
    uint8_t tag = rws_peek_u8(r);
    uint8_t kind = tag & RWS_KIND_MASK;
    if (kind == RWS_NULL) {
      if (tag & RWS_FLAG_SHARED)
        rws_corrupt("invalid attribute terminator");
      r->cur++;
      if (tag & RWS_NULL_GROWABLE) {
        if (!rws_vector_type(TYPEOF(x)))
          rws_corrupt("growable flag on a non-vector");
        /* Like R, restore the bit alone. The vector has no spare capacity. */
        if (rws_serializes_growable())
          rws_set_growable(x);
      }
      if (tag & RWS_NULL_INVERT_OBJECT)
        object = !object;
      break;
    }

    /* Names never carry these two bits. They keep their meanings on the
       RWS_NULL that ends the list. */
    if ((kind != RWS_SYMBOL && kind != RWS_REF) || (tag & (RWS_FLAG_ATTR | RWS_FLAG_S4)))
      rws_corrupt("invalid attribute name");
    SEXP name = read_item(r);
    if (TYPEOF(name) != SYMSXP)
      rws_corrupt("attribute name is not a symbol");

    /* Link the cell before reading its value, as in read_cells(). */
    SEXP cell = Rf_cons(R_NilValue, R_NilValue);
    if (head == R_NilValue) {
      head = cell;
      keep(r, head);
    } else {
      SETCDR(tail, cell);
    }
    tail = cell;
    SET_TAG(cell, name);
    size_t mark = open_object(r, id);
    SEXP value = read_item(r);
    close_objects(r, mark);
    SETCAR(cell, value);

    if (name == R_ClassSymbol)
      object = rws_class_sets_object(value);
  }

  rws_attach_attributes(x, head, object);
  if (head != R_NilValue)
    release(r, 1);
}

/*
 * Rf_asS4() copies an object that has more than one reference, so this must
 * be called on a new object before anything that could refer back to it is
 * read.
 */
static void set_s4(SEXP x, bool s4)
{
  if (s4 == (Rf_isS4(x) != 0))
    return;

  if (Rf_asS4(x, s4 ? TRUE : FALSE, 0) != x)
    rws_error("rws: internal error: object was copied while being read");
}

/* Give a new object its S4 bit and its id. 'x' must be protected or kept. */
static R_xlen_t begin(rws_reader* r, SEXP x, uint8_t tag)
{
  /* first, while the object has no more than the one reference that
     keeping it gives it; see set_s4() */
  set_s4(x, (tag & RWS_FLAG_S4) != 0);

  if (!(tag & RWS_FLAG_SHARED))
    return -1;

  register_object(r, x);
  return r->objects.count - 1;
}

static void finish(rws_reader* r, SEXP x, uint8_t tag, R_xlen_t id)
{
  if (tag & RWS_FLAG_ATTR)
    read_attributes(r, x, id);
}

/*
 * finish() for an object that nothing was read under so far, and that is
 * therefore not kept. Most vectors have no attributes, and keeping every
 * one of them shows in the time it takes to read a list of small vectors.
 */
static void finish_leaf(rws_reader* r, SEXP x, uint8_t tag, R_xlen_t id)
{
  if ((tag & RWS_FLAG_ATTR) == 0)
    return;

  size_t reach = r->reach.n_pending;
  keep(r, x);
  read_attributes(r, x, id);
  release(r, 1);
  settle_reach(r, id, reach);
}

/* finish_leaf() for a character vector, which row maps can select from once
   its strings are complete. */
static void finish_strings(rws_reader* r, SEXP x, uint8_t tag, R_xlen_t id)
{
  rws_cache_strings(&r->histories, STRING_PTR_RO(x), (size_t) XLENGTH(x), 0, x);
  finish_leaf(r, x, tag, id);
}

/* ---- vectors ---- */

RWS_CONSTANT(RWS_LGL)
RWS_CONSTANT(RWS_INT)
RWS_CONSTANT(RWS_REAL)

/*
 * Call this ahead of allocating 'n' elements of 'size' bytes each, with
 * what the caller holds protected. A damaged length can ask for more memory
 * than there is, and R's error would then hide that the file is damaged.
 */
static void check_large(rws_reader* r, R_xlen_t n, size_t size)
{
  uint64_t count = (uint64_t) n;
  if (count > RWS_LARGE_VECTOR / size && count / 4 > r->stream_size / size)
    rws_reader_check_ahead(r);
}

typedef struct atomic_result {
  uint8_t tag RWS_FIXED;
  SEXPTYPE type RWS_FIXED;
  unsigned width RWS_FIXED RWS_AT_MOST(16)
    RWS_WHERE(type == LGLSXP || type == INTSXP || type == REALSXP || type == CPLXSXP || type == RAWSXP)
    RWS_WHERE(type != LGLSXP || width == 4) RWS_WHERE(type != INTSXP || width == 4)
    RWS_WHERE(type != REALSXP || width == 8) RWS_WHERE(type != CPLXSXP || width == 16)
    RWS_WHERE(type == LGLSXP || type >= INTSXP) RWS_WHERE(type <= CPLXSXP || width == 1)
    RWS_WHERE((tag & RWS_KIND_MASK) != RWS_VALUE(RWS_LGL) || width == 4)
    RWS_WHERE((tag & RWS_KIND_MASK) != RWS_VALUE(RWS_INT) || width == 4)
    RWS_WHERE((tag & RWS_KIND_MASK) != RWS_VALUE(RWS_REAL) || width == 8);
  size_t length RWS_AT_MOST(R_XLEN_T_MAX);
  void* data RWS_HAS(length * width);
  SEXP x;
  R_xlen_t id;
} atomic_result;

/* Allocate and protect the vector after reading the dimensions of its
   layout. read_atomic() releases it once its histories are complete. */
RWS_RETURNS(length * v->width) RWS_ENSURES(length <= R_XLEN_T_MAX)
static void* allocate_atomic(rws_reader* r, atomic_result* v, uint64_t length, bool literal)
{
  unsigned width = v->width;
  SEXPTYPE type = v->type;
  R_xlen_t n = literal ? rws_claim_count(r, length, width) : rws_check_count(r, length, width);
  RWS_BOUND((uint64_t) n == length);
  check_large(r, n, width);
  SEXP x = PROTECT(Rf_allocVector(type, n));
  v->x = x;
  v->id = begin(r, x, v->tag);

  void* data;
  switch (type) {
  case LGLSXP:
    data = LOGICAL(x);
    break;
  case INTSXP:
    data = INTEGER(x);
    break;
  case REALSXP:
    data = REAL(x);
    break;
  case CPLXSXP:
    data = COMPLEX(x);
    break;
  default:
    RWS_BOUND(type > CPLXSXP);
    RWS_BOUND(width == 1);
    data = RAW(x);
    break;
  }
  v->length = (size_t) n;
  v->data = data;
  return data;
}

static void remember_atomic(rws_reader* r, const atomic_result* v, bool remember, bool mask)
{
  unsigned width = v->width;
  uint8_t tag = v->tag, kind = tag & RWS_KIND_MASK;
  size_t n = v->length;
  void* data = v->data;
  RWS_GHOST(size_t context_width = 4 * (kind == RWS_LGL || kind == RWS_INT) + 8 * (kind == RWS_REAL);)
  RWS_BOUND(context_width <= width);
  RWS_BOUND(n * context_width <= n * width);
  if (n && mask && rws_has_feature(r->block_versions, RWS_VERSION_MISSING_MASKS))
    rws_remember_mask(r, data, n, kind);
  if (n && remember)
    rws_remember_literal(&r->histories, tag, data, n * width, 0, 0, 0, v->x);
  rws_remember_context(&r->histories, kind, data, n, false, v->x);
}

RWS_REQUIRES(!transposed || v->width == 4 || v->width == 8)
static void read_payload_reference(rws_reader* r, atomic_result* v, bool transposed)
{
  uint8_t kind = v->tag & RWS_KIND_MASK;
  unsigned width = v->width;
  void* data;
  const rws_payloads* cache = &r->histories.payloads;
  unsigned slot = rws_get_u8(r);
  if ((!transposed && cache->transposes_only) || !cache->slots || cache->slots[slot].kind != kind)
    rws_corrupt("invalid payload reference");
  uint64_t rows = transposed ? rws_get_varint(r) : 0;
  const rws_payload* source = &cache->slots[slot];
  size_t length = source->size / width;
  RWS_BOUND(length * width <= source->size);
  size_t size = length * width;
  if (transposed) {
    RWS_BOUND(width == 4 || width == 8);
    if (rows < 2 || rows > length / 2 || length % rows)
      rws_corrupt("invalid transpose dimensions");
    RWS_BOUND(length == rows * (length / rows));
    data = allocate_atomic(r, v, length, false);
    rws_read_transpose(source->data, data, length, (size_t) rows, width);
  } else {
    data = allocate_atomic(r, v, length, false);
    if (length)
      memcpy(data, source->data, size);
  }
  if (length) {
    rws_remember_reference(&r->histories, kind, data, size, v->x);
    r->unpolled += size;
    rws_reader_poll(r);
  }
}

/* Keep each shape next to the allocation and the call that consumes it.
   Only payload references and row maps have their own history rules. */
RWS_REQUIRES(type == LGLSXP || type == INTSXP || type == REALSXP || type == CPLXSXP || type == RAWSXP)
RWS_REQUIRES(type != LGLSXP || width == 4) RWS_REQUIRES(type != INTSXP || width == 4)
RWS_REQUIRES(type != REALSXP || width == 8) RWS_REQUIRES(type != CPLXSXP || width == 16)
RWS_REQUIRES(type == LGLSXP || type >= INTSXP) RWS_REQUIRES(type <= CPLXSXP || width == 1)
RWS_REQUIRES(width <= 16)
RWS_REQUIRES((tag & RWS_KIND_MASK) != RWS_VALUE(RWS_LGL) || width == 4)
RWS_REQUIRES((tag & RWS_KIND_MASK) != RWS_VALUE(RWS_INT) || width == 4)
RWS_REQUIRES((tag & RWS_KIND_MASK) != RWS_VALUE(RWS_REAL) || width == 8)
RWS_REQUIRES(
  (tag & RWS_KIND_MASK) < RWS_VALUE(RWS_LGL) || (tag & RWS_KIND_MASK) > RWS_VALUE(RWS_REAL) || width == 4 || width == 8
)
static SEXP read_atomic(rws_reader* r, uint8_t tag, SEXPTYPE type, unsigned width)
{
  uint64_t marker = rws_get_varint(r);
  if (marker == RWS_ROW_PIN_MARKER) {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_ROW_PINS) || (type != REALSXP && type != INTSXP))
      rws_corrupt("invalid row pin");
    rws_read_pins(r);
    marker = rws_get_varint(r);
  }
  int protected = 1;
  if (marker == RWS_RECYCLED_MARKER) {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_RECYCLED) || type != REALSXP)
      rws_corrupt("invalid recycled table");
    PROTECT(rws_read_recycled(r, &marker));
    protected++;
  }
  uint8_t kind = tag & RWS_KIND_MASK;
  atomic_result v;
  v.tag = tag;
  v.type = type;
  v.width = width;
  void* data;
  uint64_t length;
  bool remember = true;
  bool mask = false;
  bool numeric = kind == RWS_INT || kind == RWS_REAL;
  RWS_BOUND(!numeric || width == 4 || width == 8);
  switch (marker) {
  case RWS_CONTEXT_MARKER: {
    if (kind < RWS_LGL || kind > RWS_REAL)
      rws_corrupt("invalid coded column");
    rws_context_plan plan;
    rws_context_shape(r, &plan, kind);
    length = plan.rows;
    data = allocate_atomic(r, &v, length, false);
    rws_read_contexts(r, &plan, data, width);
    mask = true;
    break;
  }
  case RWS_SELECTION_MARKER: {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_MATRIX_SELECTIONS) || !numeric)
      rws_corrupt("invalid matrix selection");
    rws_selection selection;
    length = rws_selection_shape(r, width, &selection);
    RWS_BOUND(selection.lines * selection.across == length);
    RWS_BOUND(selection.width == width);
    RWS_BOUND(selection.lines <= selection.source_lines && selection.source_lines <= RWS_SELECTION_MAX_LINES);
    data = allocate_atomic(r, &v, length, false);
    rws_read_selection(r, data, &selection, width);
    break;
  }
  case RWS_ROW_MAP_MARKER: {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_ROW_MAPS) || !numeric)
      rws_corrupt("invalid row map");
    const rws_source* mapped;
    length = rws_row_shape(r, width, &mapped);
    data = allocate_atomic(r, &v, length, false);
    if (length) {
      rws_read_rows(r, data, mapped, (size_t) length, width);
      if (rws_has_feature(r->block_versions, RWS_VERSION_MAPPED_KEYS))
        rws_cache_mapped(&r->histories, data, (size_t) length, width, v.x);
    }
    remember = false;
    break;
  }
  case RWS_MASK_MARKER: {
    const rws_mask* m = rws_mask_shape(r, kind);
    length = m->rows;
    data = allocate_atomic(r, &v, length, false);
    rws_read_masked(r, data, m, width);
    break;
  }
  case RWS_WIDE_MARKER: {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_WIDE) || !numeric)
      rws_corrupt("invalid wide matrix");
    rws_matrix_dimensions shape;
    length = rws_wide_shape(r, &shape, width);
    size_t rows = shape.rows;
    data = allocate_atomic(r, &v, length, false);
    rws_read_wide(r, data, (size_t) length, width, rows);
    break;
  }
  case RWS_MATRIX_MARKER: {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_MATRIX_ROWS) || !numeric)
      rws_corrupt("invalid matrix row dictionary");
    rws_matrix_dimensions shape;
    length = rws_matrix_shape(r, &shape, width);
    size_t rows = shape.rows, columns = shape.columns, distinct = shape.distinct;
    RWS_BOUND(length <= RWS_MATRIX_MAX_BYTES && length == rows * columns);
    data = allocate_atomic(r, &v, length, false);
    rws_read_matrix(r, data, (size_t) length, width, rows, columns, distinct);
    break;
  }
  case RWS_QR_MARKER: {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_QR) || kind != RWS_REAL)
      rws_corrupt("invalid QR matrix");
    rws_matrix_dimensions shape;
    length = rws_qr_shape(r, &shape);
    size_t rows = shape.rows, columns = shape.columns;
    data = allocate_atomic(r, &v, length, false);
    rws_read_qr(r, data, rows, columns);
    break;
  }
  case RWS_FIT_MARKER:
    if (!rws_has_feature(r->block_versions, RWS_VERSION_FIT) || kind != RWS_REAL)
      rws_corrupt("invalid fit vector");
    /* At least one step and more elements than steps. */
    length = rws_get_varint(r);
    if (length < 2)
      rws_corrupt("invalid fit vector");
    data = allocate_atomic(r, &v, length, false);
    rws_read_fit(r, data, (size_t) length);
    break;
  case RWS_GLM_MARKER:
    if (kind != RWS_REAL)
      rws_corrupt("invalid glm vector");
    length = rws_glm_shape(r);
    data = allocate_atomic(r, &v, length, false);
    if (length)
      rws_read_glm(r, data, (size_t) length);
    break;
  case RWS_PREDICTION_MARKER:
    if (!rws_has_feature(r->block_versions, RWS_VERSION_PREDICTIONS) || kind != RWS_REAL)
      rws_corrupt("invalid linear prediction");
    length = rws_get_varint(r);
    if (length < RWS_KEY_MIN_ROWS || length > RWS_PREDICTION_MAX_ROWS)
      rws_corrupt("invalid linear prediction length");
    data = allocate_atomic(r, &v, length, false);
    rws_read_prediction(r, data, (size_t) length);
    break;
  case RWS_PRODUCT_MARKER: {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_PRODUCTS) || kind != RWS_REAL)
      rws_corrupt("invalid matrix product");
    rws_product shape;
    unsigned flags;
    length = rws_product_shape(r, &shape, &flags);
    RWS_BOUND(shape.rows * shape.columns == length);
    RWS_BOUND(shape.terms <= RWS_DERIVED_BUDGET / 4);
    RWS_BOUND(shape.columns > 0 && shape.columns <= RWS_PRODUCT_MAX_COLUMNS);
    RWS_BOUND(shape.rows <= R_XLEN_T_MAX / shape.columns);
    data = allocate_atomic(r, &v, length, false);
    rws_read_product(r, data, &shape, flags RWS_GHOST(, (size_t) length));
    break;
  }
  case RWS_PAYLOAD_MARKER:
  case RWS_TRANSPOSE_MARKER: {
    if (!r->histories.payloads.enabled)
      goto literal;
    bool transposed = marker == RWS_TRANSPOSE_MARKER;
    if (transposed && (!rws_has_feature(r->block_versions, RWS_VERSION_TRANSPOSE) || !numeric))
      rws_corrupt("invalid transpose reference");
    read_payload_reference(r, &v, transposed);
    remember = false;
    break;
  }
  default:
  literal:
    length = marker;
    data = allocate_atomic(r, &v, length, true);
    if (length)
      rws_get_bytes(r, data, (size_t) length * width);
    mask = true;
    break;
  }

  remember_atomic(r, &v, remember, mask);
  r->recycled = (rws_recycled) { 0 };
  UNPROTECT(protected);
  finish_leaf(r, v.x, tag, v.id);
  return v.x;
}

/*
 * The varint at 'p', if all of it is before 'end' and it has no more bytes
 * than a reference to a string can take: a writer has no more than
 * UINT32_MAX strings. Returns where it ends, or NULL.
 */
static inline const uint8_t* peek_varint(const uint8_t* p, const uint8_t* end, uint64_t* value)
{
  uint64_t result = 0;

  for (int shift = 0; shift < 35; shift += 7) {
    RWS_BOUND(p <= end);
    if (p == end)
      return NULL;

    uint8_t byte = *p++;
    result |= (uint64_t) (byte & 0x7f) << shift;
    if (byte < 0x80) {
      *value = result;
      return p;
    }
  }

  return NULL;
}

/* With a large table the strings themselves can be far apart in memory.
   Ask for each before R needs it in SET_STRING_ELT(), and give it the
   time it takes to look up the rest of a batch. For a small table the
   extra stores cost more than the prefetch saves. */
#define RWS_STRING_BATCH 32
#define RWS_PREFETCH_STRINGS_AFTER 65536

/* A column with few labels can follow a large table of strings. Skip
   prefetching if the first few references are all close together. This
   is only a hint: the reader still checks every id before using it. */
static bool scattered_strings(const uint8_t* cur, const uint8_t* end)
{
  uint64_t low = UINT64_MAX;
  uint64_t high = 0;
  for (int i = 0; i < 4; i++) {
    RWS_BOUND(cur <= end);
    uint64_t value;
    cur = peek_varint(cur, end, &value);
    if (cur == NULL || (value != 0 && !(value & 1)))
      break;
    if (value == 0)
      continue;

    uint64_t id = value >> 1;
    low = id < low ? id : low;
    high = id > high ? id : high;
    if (high - low >= RWS_PAGE_SIZE)
      return true;
  }

  return false;
}

/*
 * Read the elements of 'x' from 'start' on, for as long as they are
 * strings that read_string() would not have to create, which are NA and
 * those that were read before, and are in the input that is at hand.
 * Returns how many that was, which is none if the first of them is new.
 *
 * This is read_string() for a column of labels, without a look for more
 * input at every byte. Whatever it can make nothing of, it leaves where it
 * is for read_string(): that is how a string is created or rejected, and
 * how more input is decoded. 'x' is protected.
 */
static R_xlen_t read_repeated_strings(rws_reader* r, SEXP x, R_xlen_t start, R_xlen_t n)
{
  /* Once for all of them, as nothing is decoded while this runs. It is
     not left to read_string(), which decodes after it has looked, and may
     not be called again for this vector. */
  rws_reader_poll(r);

  const uint8_t* cur = r->cur;
  const uint8_t* end = r->end;
  const SEXP* first = r->strings.first;
  const rws_string_page* pages = r->strings.directory;
  RWS_GHOST(size_t room = r->strings.room;)
  const uint64_t n_strings = (uint64_t) r->strings.count;
  const SEXP na = NA_STRING;

  /* Near each change of width the next reference can easily be of
     either width. Once there are eight times as many strings, uniform
     draws use the longer width at least seven times in eight and the
     ordinary loop does well. This is only a hint about the widths. */
  if ((n_strings > 64 && n_strings <= 8 * 64) || (n_strings > 8192 && n_strings <= 8 * 8192)) {
    R_xlen_t i = start;
    for (; i < n && end - cur >= (ptrdiff_t) sizeof(uint32_t); i++) {
      /* Undo encode_reference(). A continuation bit counts only if all
         the earlier bytes had one too. Leave longer varints to read_string(). */
      uint32_t bytes;
      memcpy(&bytes, cur, sizeof(bytes));
      if ((bytes & 0x808080) == 0x808080)
        break;

      unsigned second = (bytes >> 7) & 1;
      unsigned third = (bytes >> 15) & second;
      uint32_t value = (bytes & 0x7f) |
                       (second ? (bytes >> 1) & 0x3f80 : 0) |
                       (third ? (bytes >> 2) & 0x1fc000 : 0);
      if (value != 0 && (!(value & 1) || (value >> 1) >= n_strings))
        break;

      SET_STRING_ELT(x, i, value == 0 ? na : string_at(first, pages, value >> 1, n_strings RWS_GHOST(, room)));
      cur += 1 + second + third;
    }
    r->cur = cur;
    return i - start;
  }

  /* A single page needs neither a directory lookup nor prefetching.
     Make that choice once for the whole run. */
  if (n_strings <= RWS_PAGE_SIZE) {
    R_xlen_t i = start;
    for (; i < n; i++) {
      RWS_BOUND(cur <= end);
      uint64_t value;
      const uint8_t* next = peek_varint(cur, end, &value);
      if (next == NULL || (value != 0 && (!(value & 1) || (value >> 1) >= n_strings)))
        break;
      SET_STRING_ELT(x, i, value == 0 ? na : first[value >> 1]);
      cur = next;
    }
    r->cur = cur;
    return i - start;
  }

  /* The table keeps the strings alive until they are assigned. */
  SEXP batch[RWS_STRING_BATCH];
  bool prefetch = n_strings > RWS_PREFETCH_STRINGS_AFTER &&
                  n - start >= RWS_STRING_BATCH &&
                  scattered_strings(cur, end);
  int used = 0;
  R_xlen_t i = start;
  for (; i < n; i++) {
    RWS_BOUND(cur <= end);
    uint64_t value;
    const uint8_t* next = peek_varint(cur, end, &value);
    if (next == NULL)
      break;

    SEXP string;
    if (value == 0)
      string = na;
    else if ((value & 1) != 0 && value >> 1 < n_strings)
      string = string_at(first, pages, value >> 1, n_strings RWS_GHOST(, room));
    else
      break;

    cur = next;
    if (!prefetch) {
      SET_STRING_ELT(x, i, string);
      continue;
    }

    RWS_PREFETCH(string);
    batch[used++] = string;
    if (used == RWS_STRING_BATCH) {
      for (int j = 0; j < RWS_STRING_BATCH; j++)
        SET_STRING_ELT(x, i + 1 - RWS_STRING_BATCH + j, batch[j]);
      used = 0;
    }
  }

  /* Also when a new string or the end of the buffer cut the run short. */
  for (int j = 0; j < used; j++)
    SET_STRING_ELT(x, i - used + j, batch[j]);

  r->cur = cur;
  return i - start;
}

static void read_chunks(rws_reader* r, SEXP x, R_xlen_t n)
{
  SEXP ids = PROTECT(Rf_allocVector(INTSXP, RWS_CHUNK_ROWS));
  for (R_xlen_t start = 0; start < n; ) {
    size_t rows = n - start > RWS_CHUNK_ROWS ? RWS_CHUNK_ROWS : (size_t) (n - start);
    uint64_t count = rws_get_varint(r);
    if (count > rows || count > RWS_CHUNK_LABELS)
      rws_corrupt("invalid chunk dictionary size");
    SEXP labels = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) count));
    for (size_t i = 0; i < count; i++)
      SET_STRING_ELT(labels, i, read_string(r));

    /* Reading the escapes may reuse the block buffers. */
    if (count != 0)
      rws_get_bytes(r, INTEGER(ids), rows * sizeof(uint32_t));
    for (size_t i = 0; i < rows; i++) {
      uint32_t id = count == 0 ? 0 : (uint32_t) INTEGER(ids)[i];
      if (id > count)
        rws_corrupt("invalid chunk dictionary index");
      SEXP value = id == count ? read_string(r) : STRING_ELT(labels, id);
      SET_STRING_ELT(x, start + i, value);
    }
    UNPROTECT(1);
    start += (R_xlen_t) rows;
    rws_reader_poll(r);
  }
  UNPROTECT(1);
}

/* Read the dictionary through the ordinary string table. Only the
   indices that follow are local to this vector. */
static void read_dictionary(rws_reader* r, SEXP x, R_xlen_t n)
{
  uint64_t count = rws_get_varint(r);
  if (count == 0 && r->chunks && n != 0) {
    read_chunks(r, x, n);
    return;
  }
  if (count == 0 || count > RWS_DICTIONARY_MAX || count > (uint64_t) n)
    rws_corrupt("invalid string dictionary size");

  SEXP labels = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) count));
  for (uint32_t i = 0; i < count; i++)
    SET_STRING_ELT(labels, i, read_string(r));

  const SEXP* strings = STRING_PTR_RO(labels);
  for (R_xlen_t i = 0; i < n; ) {
    size_t take = (size_t) (n - i);
    if (take > RWS_INDEX_PIECE)
      take = RWS_INDEX_PIECE;
    const uint8_t* data = rws_get_span(r, take * sizeof(uint32_t));
    rws_remember_dictionary_indices(&r->histories, data, (size_t) n, (size_t) i, take);
    rws_reader_poll(r);
    /* Keep the loop at a stable offset as the surrounding code moves.
       Its placement affects dictionary reads on Apple silicon. */
#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
# if __has_attribute(code_align)
    __attribute__((code_align(64)))
# endif
#endif
    for (size_t j = 0; j < take; j++) {
      uint32_t id;
      memcpy(&id, data + j * sizeof(id), sizeof(id));
      if (id >= count)
        rws_corrupt("invalid string dictionary index");
      SET_STRING_ELT(x, i + j, strings[id]);
    }
    i += (R_xlen_t) take;
  }
  UNPROTECT(1);
}

/* A dictionary whose indices are coded from their contexts: its strings,
   then the coded indices. */
static void read_coded_dictionary(rws_reader* r, SEXP x, const rws_context_plan* shape)
{
  if (shape->distinct > RWS_DICTIONARY_MAX && !rws_has_feature(r->block_versions, RWS_VERSION_LARGE_CONTEXTS))
    rws_corrupt("invalid string dictionary size");

  SEXP labels = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) shape->distinct));
  for (size_t i = 0; i < shape->distinct; i++)
    SET_STRING_ELT(labels, i, read_string(r));

  size_t n = shape->rows;
  const uint32_t* ids = rws_read_context_symbols(r, shape);
  r->unpolled += n * sizeof(uint32_t);
  rws_reader_poll(r);

  const SEXP* strings = STRING_PTR_RO(labels);
  uint32_t highest = 0;

  /* A look as often as read_dictionary() has one, whose indices come a
     piece at a time: these were all counted above. */
  const size_t piece = RWS_INTERRUPT_BYTES / sizeof(uint32_t);
  for (size_t start = 0; start < n; start += piece) {
    if (start != 0)
      R_CheckUserInterrupt();

    size_t end = n - start > piece ? start + piece : n;
    for (size_t i = start; i < end; i++) {
      uint32_t id = ids[i];
      if (id >= shape->distinct)
        rws_corrupt("invalid coded column");
      if (id > highest)
        highest = id;
      SET_STRING_ELT(x, (R_xlen_t) i, strings[id]);
    }
  }
  /* A writer uses the last label. */
  if (highest + 1 != shape->distinct)
    rws_corrupt("invalid coded column");
  rws_remember_dictionary_indices(&r->histories, ids, n, 0, n);
  UNPROTECT(1);
}

static SEXP read_date_numbers(rws_reader* r)
{
  if (rws_get_u8(r) != RWS_INT)
    rws_corrupt("invalid date vector");
  return read_atomic(r, RWS_INT, INTSXP, sizeof(int));
}

/* Keep the 20,000 bytes of 'rows' off the stack while finish_strings()
   reads the attributes, which can themselves be dates. */
RWS_TAKES(year, n) RWS_TAKES(day, n)
static RWS_NOINLINE void fill_dates(rws_reader* r, SEXP x, const int* year, const int* day, R_xlen_t n)
{
  /* Each date is made once, and found here after. The table has a row of
     days for each year of the vector, 29 MiB if it has all of them. */
  uint16_t rows[RWS_DATE_YEARS] = { 0 };
  for (R_xlen_t i = 0; i < n; i++) {
    if (year[i] == NA_INTEGER)
      continue;
    if (year[i] < 0 || year[i] >= RWS_DATE_YEARS)
      rws_corrupt("invalid date");
    rows[year[i]] = 1;
  }
  uint16_t used = 0;
  for (unsigned i = 0; i < RWS_DATE_YEARS; i++) {
    if (rows[i])
      rows[i] = used++;
  }
  size_t size = (size_t) used * 366 * sizeof(SEXP);
  SEXP table = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) size));
  SEXP* known = (SEXP*) RAW(table);
  if (size)
    memset(known, 0, size);

  SEXP empty = NULL;
  for (R_xlen_t i = 0; i < n; i++) {
    if (i % 4096 == 0) {
      r->unpolled += 10 * 4096;
      rws_reader_poll(r);
    }
    if (year[i] == NA_INTEGER && day[i] == NA_INTEGER) {
      SET_STRING_ELT(x, i, NA_STRING);
      continue;
    }
    if (year[i] == NA_INTEGER) {
      if (day[i] != 0)
        rws_corrupt("invalid date");
      if (empty == NULL) {
        empty = Rf_mkCharLenCE("", 0, CE_NATIVE);
        SET_STRING_ELT(x, i, empty);
        remember_string(r, empty, NULL);
      } else {
        SET_STRING_ELT(x, i, empty);
      }
      continue;
    }
    if (day[i] < 0 || day[i] >= 366)
      rws_corrupt("invalid date");
    RWS_TRUSTED_BOUND(
      year[i] >= 0 && year[i] < RWS_DATE_YEARS,
      "the first loop checked the year of each date, and the years have not changed since"
    );
    RWS_TRUSTED_BOUND(rows[year[i]] < used, "the first loop saw the year, which was then given one of the rows in use");
    SEXP* string = &known[(size_t) rows[year[i]] * 366 + (size_t) day[i]];
    if (*string == NULL) {
      *string = rws_date_string((rws_day) { year[i], day[i] });
      if (*string == NULL)
        rws_corrupt("invalid date");
      SET_STRING_ELT(x, i, *string);
      remember_string(r, *string, NULL);
    } else {
      SET_STRING_ELT(x, i, *string);
    }
  }

  UNPROTECT(1);
}

static RWS_NOINLINE SEXP read_dates(rws_reader* r, uint8_t tag)
{
  if (!rws_has_feature(r->block_versions, RWS_VERSION_DATES))
    rws_corrupt("invalid date vector");
  SEXP years = PROTECT(read_date_numbers(r));
  SEXP days = PROTECT(read_date_numbers(r));
  R_xlen_t n = XLENGTH(years);
  if (n > RWS_TIMESTAMP_MAX || XLENGTH(days) != n)
    rws_corrupt("invalid date length");
  SEXP x = PROTECT(Rf_allocVector(STRSXP, n));
  R_xlen_t id = begin(r, x, tag);

  const int* year = INTEGER(years);
  const int* day = INTEGER(days);
  fill_dates(r, x, year, day, n);
  UNPROTECT(3);
  finish_strings(r, x, tag, id);
  return x;
}

/* The strings of the numbers that a vector has had so far. The vector keeps
   them alive, and 'slots' is the data of an R vector. */
typedef struct digits_entry {
  uint64_t bits; /* of the number */
  SEXP string;   /* NULL for a slot without one */
} digits_entry;

typedef struct digits_table {
  digits_entry* slots RWS_HAS(capacity);
  size_t capacity;    /* a power of two */
  size_t count;
  size_t steps;       /* from slot to slot, in all lookups so far */
  size_t limit;       /* of the steps before the table goes by the seed */
  unsigned shift
    RWS_WHERE(shift < 64 && (capacity == 0 || capacity - 1 == (0xffffffffffffffffULL >> shift)));
  bool seeded;
  PROTECT_INDEX held; /* protects 'slots' */
} digits_table;

/*
 * The slot that a lookup starts at in a table that goes by the seed. The
 * seed comes ahead of two rounds. After one, numbers of 32 bits that were
 * picked for one slot stay close to each other with many a seed. And a
 * first round without the seed can be undone, to pick doubles that the
 * second keeps close with any seed.
 */
RWS_RETURNS_AT_MOST(0xffffffffffffffffULL >> shift) RWS_REQUIRES(shift < 64)
static RWS_NOINLINE size_t seeded_slot(uint64_t bits, unsigned shift)
{
  bits = (bits ^ rws_hash_seed) * UINT64_C(0x9e3779b97f4a7c15);
  return rws_value_slot(bits ^ (bits >> 32), shift);
}

/*
 * The slot that a lookup of a number starts at. The numbers of a column
 * are often consecutive or evenly spaced, and the multiplication alone
 * keeps most such numbers further apart than chance would. It does badly
 * with some spacings though, and numbers can be picked that all start at
 * one slot (#717), so a table that takes too many steps goes by the seed.
 */
RWS_RETURNS_AT_MOST(0xffffffffffffffffULL >> shift) RWS_REQUIRES(shift < 64)
static inline size_t digits_slot(uint64_t bits, unsigned shift, bool seeded)
{
  if (RWS_UNLIKELY(seeded))
    return seeded_slot(bits, shift);
  return (size_t) ((bits * UINT64_C(0x9e3779b97f4a7c15)) >> shift);
}

RWS_REQUIRES(table->capacity > 0) RWS_RETURNS(1) RWS_PRESERVES(table, capacity)
static inline digits_entry* probe_digits(digits_table* table, uint64_t bits)
{
  size_t at = digits_slot(bits, table->shift, table->seeded);
  RWS_BOUND(at < table->capacity);
  while (table->slots[at].string != NULL && table->slots[at].bits != bits) {
    at = (at + 1) & (table->capacity - 1);
    table->steps++;
  }
  return &table->slots[at];
}

/* The high bits of the hash select one of the new slots. */
RWS_ENSURES(table->capacity > 0)
static RWS_NOINLINE void move_digits(digits_table* table, unsigned shift, bool seeded)
{
  size_t capacity = rws_slot_capacity(shift, sizeof(digits_entry));
  size_t bytes = capacity * sizeof(digits_entry);
  SEXP room = Rf_allocVector(RAWSXP, (R_xlen_t) bytes);
  digits_entry* slots = (digits_entry*) RAW(room);
  digits_entry* old = table->slots;
  size_t previous = table->capacity;
  table->capacity = capacity;
  table->shift = shift;
  table->slots = slots;
  table->seeded = seeded;
  memset(slots, 0, bytes);

  for (size_t i = 0; i < previous; i++) {
    if (old[i].string != NULL)
      *probe_digits(table, old[i].bits) = old[i];
  }
  REPROTECT(room, table->held);
}

/* Set up a table, whose 'held' is an index already, for 'n' lookups. A
   column with few numbers keeps one that fits the cache, however long it
   is. The limit is well over the step or so that a lookup takes from a
   random slot. */
RWS_ENSURES(table->capacity > 0)
static void start_digits(digits_table* table, size_t n)
{
  table->limit = 8 * n;
  move_digits(table, 64 - 10, false);
}

/* The entry of a number, without a string if this is its first use. */
RWS_REQUIRES(table->capacity > 0) RWS_ENSURES(table->capacity > 0) RWS_RETURNS(1)
static inline digits_entry* find_digits(digits_table* table, uint64_t bits)
{
  if (RWS_UNLIKELY(table->steps > table->limit) && !table->seeded)
    move_digits(table, table->shift, true);
  return probe_digits(table, bits);
}

/* Fill the entry that find_digits() gave for a number's first use. */
RWS_REQUIRES(table->capacity > 0) RWS_ENSURES(table->capacity > 0)
static inline void add_digits(digits_table* table, digits_entry* entry, uint64_t bits, SEXP string)
{
  *entry = (digits_entry) { bits, string };
  if (++table->count * 2 > table->capacity)
    move_digits(table, table->shift - 1, table->seeded);
}

/* The bits of number 'i' of a column: an int's, or a double's. */
RWS_TAKES(data, 4 * n + 4 * n * real) RWS_REQUIRES(i < n)
static inline uint64_t digits_bits(const uint8_t* data, size_t i, bool real RWS_GHOST(, size_t n))
{
  if (real) {
    uint64_t bits;
    memcpy(&bits, data + i * sizeof(bits), sizeof(bits));
    return bits;
  }

  uint32_t half;
  memcpy(&half, data + i * sizeof(half), sizeof(half));
  return half;
}

/* For tests: the steps that a table takes for a column of these numbers. */
RWS_TAKES(data, 4 * n + 4 * n * real)
double rws_digits_steps(const uint8_t* data, size_t n, bool real)
{
  digits_table table = { 0 };
  PROTECT_WITH_INDEX(R_NilValue, &table.held);
  start_digits(&table, n);

  for (size_t i = 0; i < n; i++) {
    RWS_BOUND(table.capacity > 0);
    uint64_t bits = digits_bits(data, i, real RWS_GHOST(, n));
    digits_entry* entry = find_digits(&table, bits);
    if (entry->string == NULL)
      add_digits(&table, entry, bits, NA_STRING);
  }

  UNPROTECT(1);
  return (double) table.steps;
}

/* The string of a number with the bits that digits_bits() gives. */
RWS_REQUIRES(shape->width <= RWS_DIGITS_MAX)
RWS_REQUIRES(shape->prefix <= RWS_DIGITS_AFFIX_MAX && shape->suffix <= RWS_DIGITS_AFFIX_MAX)
static SEXP make_digits(const rws_digits* shape, uint64_t bits, bool real)
{
  if (bits == (real ? RWS_DIGITS_NA : (uint32_t) NA_INTEGER))
    return NA_STRING;

  uint64_t number;
  if (real) {
    /* Check the range of exact integers before the cast. This excludes
       NaNs, and the sign bit excludes minus zero as well. */
    double value;
    memcpy(&value, &bits, sizeof(value));
    if (!(value >= 0 && value < 0x1p53) || bits >> 63)
      rws_corrupt("invalid number for a string of digits");
    number = (uint64_t) value;
    if ((double) number != value)
      rws_corrupt("invalid number for a string of digits");
  } else {
    number = (uint64_t) (int32_t) (uint32_t) bits;
  }

  /* 10^RWS_DIGITS_MAX. A negative int is larger still as an unsigned. */
  if (number >= UINT64_C(1000000000000000))
    rws_corrupt("invalid number for a string of digits");
  return rws_digits_string(shape, number);
}

RWS_TAKES(data, 4 * n + 4 * n * real) RWS_REQUIRES(n <= RWS_DIGITS_ROWS)
RWS_REQUIRES(shape->width <= RWS_DIGITS_MAX)
RWS_REQUIRES(shape->prefix <= RWS_DIGITS_AFFIX_MAX && shape->suffix <= RWS_DIGITS_AFFIX_MAX)
static void fill_digits(rws_reader* r, SEXP x, const uint8_t* data, size_t n, const rws_digits* shape, bool real,
                        bool repeat)
{
  digits_table table = { 0 };
  PROTECT_WITH_INDEX(R_NilValue, &table.held);
  if (repeat)
    start_digits(&table, n);

  for (size_t i = 0; i < n; i++) {
    r->unpolled += shape->prefix + RWS_DIGITS_MAX + shape->suffix;
    rws_reader_poll(r);

    uint64_t bits = digits_bits(data, i, real RWS_GHOST(, n));
    digits_entry* entry = NULL;
    if (table.capacity != 0) {
      entry = find_digits(&table, bits);
      if (entry->string != NULL) {
        SET_STRING_ELT(x, (R_xlen_t) i, entry->string);
        continue;
      }
    }

    SEXP string = make_digits(shape, bits, real);
    SET_STRING_ELT(x, (R_xlen_t) i, string);
    if (string != NA_STRING)
      remember_string(r, string, NULL);
    if (entry != NULL)
      add_digits(&table, entry, bits, string);
  }
  UNPROTECT(1);
}

/* Keep the digit buffers out of the frame of ordinary character vectors. */
static RWS_NOINLINE SEXP read_digits(rws_reader* r, uint8_t tag)
{
  if (!rws_has_feature(r->block_versions, RWS_VERSION_DIGITS))
    rws_corrupt("unexpected strings of digits");

  uint8_t form = rws_get_u8(r);
  bool repeat = (form & RWS_DIGITS_REPEAT) != 0;
  unsigned width = form & ~RWS_DIGITS_REPEAT;
  unsigned prefix = rws_get_u8(r);
  unsigned suffix = rws_get_u8(r);
  if (width < 1 || width > RWS_DIGITS_MAX || prefix > RWS_DIGITS_AFFIX_MAX || suffix > RWS_DIGITS_AFFIX_MAX)
    rws_corrupt("invalid shape for strings of digits");
  rws_digits shape;
  rws_get_bytes(r, shape.affix, prefix + suffix);
  for (unsigned i = 0; i < prefix + suffix; i++) {
    if (shape.affix[i] == 0 || (unsigned char) shape.affix[i] > 127)
      rws_corrupt("invalid text around digits");
  }

  uint8_t kind = rws_get_u8(r);
  if (kind != RWS_INT && kind != RWS_REAL)
    rws_corrupt("invalid numbers for strings of digits");
  bool real = kind == RWS_REAL;
  SEXP numbers = PROTECT(read_atomic(r, kind, real ? REALSXP : INTSXP, real ? sizeof(double) : sizeof(int)));
  R_xlen_t n = XLENGTH(numbers);
  if (n > RWS_DIGITS_ROWS)
    rws_corrupt("too many strings of digits");

  SEXP x = PROTECT(Rf_allocVector(STRSXP, n));
  R_xlen_t id = begin(r, x, tag);
  const uint8_t* data = real ? (const uint8_t*) REAL(numbers) : (const uint8_t*) INTEGER(numbers);
  shape.width = width;
  shape.prefix = prefix;
  shape.suffix = suffix;
  fill_digits(r, x, data, (size_t) n, &shape, real, repeat);
  UNPROTECT(2);
  finish_strings(r, x, tag, id);
  return x;
}

/* A character vector after RWS_ROW_MAP_MARKER. */
static SEXP read_string_rows(rws_reader* r, uint8_t tag)
{
  if (!rws_has_feature(r->block_versions, RWS_VERSION_STRING_ROWS))
    rws_corrupt("invalid row map");

  const rws_source* key = rws_string_row_shape(r);
  const rws_row_map* map = &r->histories.derived->map;
  size_t n = map->rows, rows = map->source_rows;
  if (rows > key->bytes / sizeof(SEXP))
    rws_corrupt("invalid row map dimensions");
  const uint32_t* index = map->index;
  const SEXP* source = (const SEXP*) key->data;
  SEXP x = PROTECT(Rf_allocVector(STRSXP, (R_xlen_t) n));
  R_xlen_t id = begin(r, x, tag);
  for (size_t i = 0; i < n; i++) {
    bool ahead = i + 16 < n;
    /* as RWS_STRING_BATCH does: the strings can be far apart in memory */
    if (ahead)
      RWS_PREFETCH(source[index[i + 16]]);
    SET_STRING_ELT(x, (R_xlen_t) i, source[index[i]]);
  }
  r->unpolled += n * sizeof(SEXP);
  rws_reader_poll(r);

  UNPROTECT(1);
  finish_leaf(r, x, tag, id);
  return x;
}

/* The batch in read_repeated_strings() can go off the stack before
   finish_strings() reads the attributes, which can themselves be strings. */
static RWS_NOINLINE void read_plain_strings(rws_reader* r, SEXP x, R_xlen_t n)
{
  R_xlen_t i = 0;
  while (i < n) {
    /* A nonzero even first byte starts a new string. */
    if (r->cur != r->end && (*r->cur == 0 || (*r->cur & 1)))
      i += read_repeated_strings(r, x, i, n);
    if (i == n)
      break;

    SET_STRING_ELT(x, i, read_string(r));
    i++;
  }
}

static RWS_NOINLINE SEXP read_character(rws_reader* r, uint8_t tag)
{
  bool dictionary = (tag & RWS_KIND_MASK) == RWS_STR_DICT;
  if (dictionary && !r->dictionaries)
    rws_corrupt("unexpected string dictionary");
  uint64_t length = rws_get_varint(r);
  if (!dictionary && length == RWS_TIMESTAMP_MARKER) {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_TIMESTAMPS) || rws_get_u8(r) != RWS_INT)
      rws_corrupt("invalid timestamp vector");
    SEXP seconds = PROTECT(read_atomic(r, RWS_INT, INTSXP, sizeof(int)));
    R_xlen_t n = XLENGTH(seconds);
    if (n > RWS_TIMESTAMP_MAX)
      rws_corrupt("invalid timestamp length");
    SEXP x = PROTECT(Rf_allocVector(STRSXP, n));
    R_xlen_t id = begin(r, x, tag);
    const int* values = INTEGER(seconds);
    for (R_xlen_t i = 0; i < n; i++) {
      r->unpolled += 19;
      rws_reader_poll(r);
      SEXP string = rws_timestamp_string(values[i]);
      SET_STRING_ELT(x, i, string);
      if (string != NA_STRING)
        remember_string(r, string, NULL);
    }
    UNPROTECT(2);
    finish_strings(r, x, tag, id);
    return x;
  }
  if (!dictionary && length == RWS_DATE_MARKER)
    return read_dates(r, tag);
  if (!dictionary && length == RWS_DIGITS_MARKER)
    return read_digits(r, tag);
  if (!dictionary && length == RWS_ROW_MAP_MARKER)
    return read_string_rows(r, tag);
  bool deltas = !dictionary && length == RWS_STRING_DELTA_MARKER;
  if (deltas) {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_STRING_DELTAS))
      rws_corrupt("unexpected string differences");
    length = rws_get_varint(r);
  }
  rws_context_plan coded = { 0 };
  if (dictionary && length == RWS_CONTEXT_MARKER)
    length = rws_context_shape(r, &coded, RWS_STR_DICT);
  R_xlen_t n = coded.rows ? rws_check_count(r, length, 1) :
                            rws_claim_count(r, length, dictionary && !r->chunks ? sizeof(uint32_t) : 1);
  check_large(r, n, sizeof(SEXP));
  SEXP x = PROTECT(Rf_allocVector(STRSXP, n));
  R_xlen_t id = begin(r, x, tag);

  if (coded.rows) {
    read_coded_dictionary(r, x, &coded);
  } else if (dictionary) {
    read_dictionary(r, x, n);
  } else if (deltas) {
    /* The ordinary fast path assumes absolute ids. */
    uint32_t previous = 0;
    for (R_xlen_t i = 0; i < n; i++)
      SET_STRING_ELT(x, i, read_string_id(r, &previous));
  } else {
    read_plain_strings(r, x, n);
  }

  UNPROTECT(1);
  finish_strings(r, x, tag, id);
  return x;
}

/* The positions of the elements of a list, after RWS_LIST_ORDER_MARKER. */
RWS_ENSURES(XLENGTH(result) == length)
static RWS_NOINLINE SEXP read_list_order(rws_reader* r, uint64_t length)
{
  if (length == 0 || length > 256)
    rws_corrupt("invalid list order");

  SEXP places = PROTECT(Rf_allocVector(RAWSXP, (R_xlen_t) length));
  rws_get_bytes(r, RAW(places), (size_t) length);
  bool seen[256] = { false };
  for (size_t i = 0; i < length; i++) {
    uint8_t place = RAW(places)[i];
    if (place >= length || seen[place])
      rws_corrupt("invalid list order");
    seen[place] = true;
  }
  UNPROTECT(1);
  return places;
}

/* The count made on the first pass becomes the capacity of a group.
   On the second pass 'used' counts how many rows have been placed. */
typedef struct row_slot {
  int* data RWS_HAS(capacity);
  uint32_t capacity;
  uint32_t used;
} row_slot;

/*
 * Counting the rows of each group, and then giving each row its place in
 * its group, go a run at a time where the runs are long, as in a table
 * that is sorted by its groups: row by row, each row of a run would wait
 * for the count or the place that the row before it stored. Where they are
 * short, a loop over each run would end unpredictably, and the rows go one
 * by one.
 */
RWS_TAKES(group, end) RWS_TAKES_RANGE(group, 1, n) RWS_TAKES(slots, n)
static void count_rows(const int* group, size_t start, size_t end, bool by_run, row_slot* slots RWS_GHOST(, size_t n))
{
  if (!by_run) {
    for (size_t i = start; i < end; i++)
      slots[(uint32_t) group[i] - 1].used++;
    return;
  }

  for (size_t i = start; i < end;) {
    int g = group[i];
    size_t from = i++;
    while (i < end && group[i] == g)
      i++;
    slots[(uint32_t) g - 1].used += (uint32_t) (i - from);
  }
}

RWS_TAKES(group, end) RWS_TAKES_RANGE(group, 1, n) RWS_TAKES(slots, n)
static void place_rows(const int* group, size_t start, size_t end, bool by_run, row_slot* slots RWS_GHOST(, size_t n))
{
  if (!by_run) {
    for (size_t i = start; i < end; i++) {
      row_slot* slot = &slots[(uint32_t) group[i] - 1];
      if (RWS_UNLIKELY(slot->used >= slot->capacity))
        rws_corrupt("invalid group of a row");
      slot->data[slot->used++] = (int) (i + 1);
    }
    return;
  }

  for (size_t i = start; i < end;) {
    int g = group[i];
    row_slot* slot = &slots[(uint32_t) g - 1];
    uint32_t used = slot->used;
    if (RWS_UNLIKELY(used >= slot->capacity))
      rws_corrupt("invalid group of a row");
    size_t limit = i + (slot->capacity - used);
    if (limit > end)
      limit = end;
    do {
      slot->data[used++] = (int) ++i;
    } while (i < limit && group[i] == g);
    slot->used = used;
  }
}

/* Check the group of every row as we count runs. Both subsequent
   passes take only rows of the same, checked array. */
RWS_TAKES(group, rows) RWS_CHECKS_RANGE(group, 1, n)
RWS_REQUIRES(rows <= INT_MAX && n <= rows)
static SEXP partition(rws_reader* r, uint8_t tag, uint8_t flags, const int* group, size_t rows, uint32_t n)
{
  size_t runs = 0;
  int previous = 0;
  size_t i = 0;
  while (i < rows) {
    size_t start = i;
    size_t end = rows - start < RWS_BLOCK_SIZE ? rows : start + RWS_BLOCK_SIZE;
    bool valid = true;
    do {
      /* one comparison for both ends and for the missing value */
      valid &= (uint32_t) group[i] - 1 < n;
      RWS_CHECKED_AT(group, i, valid);
      runs += group[i] != previous;
      previous = group[i];
    } while (++i < end);
    if (!valid)
      rws_corrupt("invalid group of a row");

    r->unpolled += (end - start) * sizeof(int);
    rws_reader_poll(r);
  }
  bool by_run = runs <= rows / 8;

  SEXP places = PROTECT(Rf_allocVector(RAWSXP, n * (R_xlen_t) sizeof(row_slot)));
  row_slot* slots = (row_slot*) RAW(places);
  if (n != 0)
    memset(slots, 0, (size_t) n * sizeof(row_slot));
  for (size_t start = 0; start < rows; start += RWS_BLOCK_SIZE) {
    size_t end = rows - start < RWS_BLOCK_SIZE ? rows : start + RWS_BLOCK_SIZE;
    count_rows(group, start, end, by_run, slots RWS_GHOST(, (size_t) n));
    r->unpolled += (end - start) * sizeof(int);
    rws_reader_poll(r);
  }

  SEXP x = Rf_allocVector(VECSXP, n);
  keep(r, x);
  R_xlen_t id = begin(r, x, tag);

  bool growable = (flags & RWS_PARTITION_GROWABLE) && rws_serializes_growable();
  for (R_xlen_t g = 0; g < n; g++) {
    row_slot* slot = &slots[g];
    uint32_t count = slot->used;
    SEXP element = Rf_allocVector(INTSXP, count);
    SET_VECTOR_ELT(x, g, element);
    if (flags & RWS_PARTITION_IDS)
      begin(r, element, RWS_INT | RWS_FLAG_SHARED);
    if (growable)
      rws_set_growable(element);
    int* data = INTEGER(element);
    slot->capacity = count;
    slot->data = data;
    slot->used = 0;

    /* an empty one has no rows to count, and takes as long to make */
    r->unpolled += sizeof(SEXP);
    rws_reader_poll(r);
  }

  for (size_t start = 0; start < rows; start += RWS_BLOCK_SIZE) {
    size_t end = rows - start < RWS_BLOCK_SIZE ? rows : start + RWS_BLOCK_SIZE;
    place_rows(group, start, end, by_run, slots RWS_GHOST(, (size_t) n));
    r->unpolled += (end - start) * sizeof(int);
    rws_reader_poll(r);
  }
  UNPROTECT(1);

  size_t reach = r->reach.n_pending;
  finish(r, x, tag, id);
  settle_reach(r, id, reach);
  release(r, 1);
  return x;
}

/* A list of row numbers, after RWS_PARTITION_MARKER: see write_partition(). */
static RWS_NOINLINE SEXP read_partition(rws_reader* r, uint8_t tag, SEXPTYPE type)
{
  if (!rws_has_feature(r->block_versions, RWS_VERSION_PARTITIONS) || type != VECSXP)
    rws_corrupt("unexpected list of row numbers");
  uint8_t flags = rws_get_u8(r);
  if (flags & ~(RWS_PARTITION_IDS | RWS_PARTITION_GROWABLE))
    rws_corrupt("invalid list of row numbers");
  uint64_t length = rws_get_varint(r);
  if (rws_get_u8(r) != RWS_INT)
    rws_corrupt("invalid groups of rows");

  /* The item has what its own length asks of the input, and the elements
     together are as long: no more of them than rows, or the empty ones
     would take memory that nothing in the input stands for. */
  SEXP groups = PROTECT(read_atomic(r, RWS_INT, INTSXP, sizeof(int)));
  size_t rows = (size_t) XLENGTH(groups);
  if (rows > INT_MAX || length > rows)
    rws_corrupt("invalid length of a list of row numbers");
  SEXP x = partition(r, tag, flags, INTEGER(groups), rows, (uint32_t) length);
  UNPROTECT(1);
  return x;
}

static SEXP read_list(rws_reader* r, uint8_t tag, SEXPTYPE type)
{
  uint64_t length = rws_get_varint(r);
  if (length == RWS_PARTITION_MARKER)
    return read_partition(r, tag, type);
  rws_column_order order = { 0 };
  SEXP places = R_NilValue;
  if (length == RWS_COLUMN_ORDER_MARKER) {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_COLUMN_ORDER) || type != VECSXP || !(tag & RWS_FLAG_ATTR))
      rws_corrupt("unexpected column order");
    length = rws_get_varint(r);
    order.first = rws_get_u8(r);
    order.middle = rws_get_u8(r);
    order.end = rws_get_u8(r) + 1u;
    if (length > 256 || order.first >= order.middle || order.middle >= order.end || order.end > length)
      rws_corrupt("invalid column order");
  } else if (length == RWS_LIST_ORDER_MARKER) {
    if (!rws_has_feature(r->block_versions, RWS_VERSION_QR_LOOKUPS) || type != VECSXP || !(tag & RWS_FLAG_ATTR))
      rws_corrupt("unexpected list order");
    length = rws_get_varint(r);
    places = read_list_order(r, length);
    RWS_GHOST(order.length = length;)
    order.places = RAW(places);
    keep(r, places);
  }
  R_xlen_t n = rws_claim_count(r, length, 1);
  check_large(r, n, sizeof(SEXP));
  SEXP x = Rf_allocVector(type, n);
  keep(r, x);
  R_xlen_t id = begin(r, x, tag);

  size_t reach = r->reach.n_pending;
  size_t mark = open_object(r, id);
  rws_filling filling = { x, r->filling };
  r->filling = &filling;
  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(x, rws_column_at(order, i), read_item(r));
  r->filling = filling.previous;
  rws_end_pins(r->histories.derived, &filling);
  close_objects(r, mark);

  finish(r, x, tag, id);
  settle_reach(r, id, reach);
  release(r, places == R_NilValue ? 1 : 2);
  return x;
}

/* ---- pairlists ---- */

static SEXP new_cell(uint8_t type)
{
  switch (type) {
  case RWS_SHAPE_CALL:
    return Rf_lcons(R_NilValue, R_NilValue);
  case RWS_SHAPE_DOTS:
    return rws_dots_cons(R_NilValue);
  default:
    return Rf_cons(R_NilValue, R_NilValue);
  }
}

RWS_TAKES(types, n) RWS_REQUIRES(n > 0 && n <= R_XLEN_T_MAX)
static SEXP fill_cells(rws_reader* r, uint8_t tag, uint8_t shape, const uint8_t* types, R_xlen_t n, SEXP* last)
{
  /* Register the head before reading its contents, then make later cells
     as their contents are read. A truncated run creates only a short list. */
  SEXP x = PROTECT(new_cell(types ? types[0] : shape));
  keep(r, x);
  UNPROTECT(1);

  SEXP cell = x;
  for (R_xlen_t i = 0; i < n; i++) {
    uint8_t flags = rws_get_u8(r);
    if (flags & RWS_CELL_UNASSIGNED)
      rws_corrupt("invalid pairlist cell flags");
    set_s4(cell, (flags & RWS_CELL_S4) != 0);
    if (flags >> RWS_CELL_NOTE_SHIFT)
      rws_set_cell_note(cell, flags >> RWS_CELL_NOTE_SHIFT, RWS_USE_CELLS);

    /* after its S4 bit, as in begin(), and ahead of anything in the list
       that could refer back to it; read_pairlist() closes it */
    if (cell == x && (tag & RWS_FLAG_SHARED)) {
      register_object(r, x);
      open_object(r, r->objects.count - 1);
      if (r->custom)
        note_unrestored(r, NULL);
    }

    /* a tag is a symbol nearly always, but need not be: the hash tables
       of utils::hashtab() keep their keys there */
    if (flags & RWS_CELL_TAG)
      SET_TAG(cell, read_item(r));

    SETCAR(cell, read_item(r));
    if (flags & RWS_CELL_ATTR)
      read_attributes(r, cell, -1);
    *last = cell;
    if (i + 1 < n) {
      uint8_t type = types ? types[i + 1] : RWS_SHAPE_LIST;
      SEXP next = new_cell(type);
      SETCDR(cell, next);
      cell = next;
    }
  }
  return x;
}

/* Read one run of cells, keeping the first alive until the caller links it. */
static SEXP read_cells(rws_reader* r, uint8_t tag, SEXP* last)
{
  if (tag & (RWS_FLAG_ATTR | RWS_FLAG_S4))
    rws_corrupt("invalid item flags");

  R_xlen_t n = rws_get_count(r, 2);
  if (n == 0)
    rws_corrupt("empty pairlist");

  uint8_t shape = rws_get_u8(r);
  if (shape > RWS_SHAPE_DOTS)
    rws_corrupt("invalid pairlist shape");

  uint8_t* types = NULL;
  if (shape == RWS_SHAPE_MIXED) {
    types = RAW(PROTECT(Rf_allocVector(RAWSXP, n)));
    rws_get_bytes(r, types, (size_t) n);

    for (R_xlen_t i = 0; i < n; i++) {
      if (types[i] > RWS_SHAPE_DOTS || types[i] == RWS_SHAPE_MIXED)
        rws_corrupt("invalid pairlist shape");
    }
  }

  SEXP x = fill_cells(r, tag, shape, types, n, last);
  if (types)
    UNPROTECT(1);
  return x;
}

static void require_restored(rws_reader* r, rws_unrestored* entry, const char* role);

static RWS_NOINLINE SEXP read_pairlist(rws_reader* r, uint8_t tag)
{
  /* The head of each run contains every later run and the tail, so all
     the heads stay open until the tail is read. */
  size_t mark = r->n_open;
  SEXP last;
  SEXP x = read_cells(r, tag, &last);

  /* A shared tail starts another run. As on write, don't recurse even
     when every cell has its own id. */
  uint8_t kind;
  for (;;) {
    kind = rws_peek_u8(r) & RWS_KIND_MASK;
    if (kind != RWS_PAIRLIST)
      break;

    SEXP previous = last;
    SEXP next = read_cells(r, rws_get_u8(r), &last);
    SETCDR(previous, next);
    release(r, 1);
  }

  SEXP tail = read_item(r);
  if (tail != R_NilValue)
    SETCDR(last, tail);

  /* A function can use any of the shared heads as its formals later.
     Pass the tail's id to read_required() for an inline pairlist too.
     Objects read for the tags, attributes and defaults don't count. */
  if (kind != RWS_REF && kind != RWS_CUSTOM)
    r->item_id = -1;
  rws_unrestored* packed = r->item_id >= 0 ? find_unrestored(r, r->item_id) : NULL;

  /* each head is complete once the heads after it are */
  while (r->n_open > mark) {
    size_t head = r->n_open - 1;
    RWS_GHOST(size_t capacity = r->open_capacity;)
    R_xlen_t id = r->open_ids[head];
    if (packed != NULL) {
      rws_unrestored* entry = find_unrestored(r, id);
      if (entry->role != NULL)
        require_restored(r, packed, entry->role);
      entry->tail = (size_t) (packed - r->unrestored) + 1;
    } else if (r->n_unrestored > 0 && r->unrestored[r->n_unrestored - 1].id == id) {
      /* Drop the reservation when nothing has been recorded since. */
      r->n_unrestored--;
    }
    RWS_TRUSTED_BOUND(
      r->open_capacity == capacity,
      "the stores since are to 'unrestored', which is memory of its own, and to n_unrestored"
    );
    size_t reach = r->open_reach[head];
    close_objects(r, head);
    settle_reach(r, id, reach);
  }

  release(r, 1);
  return x;
}

/* ---- where R needs the object itself ---- */

/*
 * A skipped or failed unwrap leaves the packed value in place. A variable,
 * list element or attribute can hold that value. Some positions require
 * the original object, such as the environment of a function or promise, the
 * parent of an environment, the function of an active binding, the formals
 * of a function, or what R's own serialization of compiled code or of an
 * ALTREP vector refers to. Use read_required() for those positions so
 * the error names the role the object plays.
 *
 * Do not put something else in its place. An empty environment for the
 * lost one, or an ordinary binding for the active one, gives a workspace
 * whose functions run and return something else. Each such place also took
 * code of its own to keep every reference to the object the same, through
 * R's own serialization and across a second load. See "When a wrapper
 * fails" in vignettes/implementation.Rmd.
 *
 * Go by the id and not by the type: an object can be wrapped as a value of
 * the type that is needed, and different objects as the same value.
 */
RWS_PRESERVES(r, open_capacity)
static void require_restored(rws_reader* r, rws_unrestored* entry, const char* role)
{
  /* An environment in a default can hold the function itself. In that
     case read_pairlist() checks the tail when it gets to it. */
  if (is_open(r, entry->id))
    entry->role = role;
  SEXP detail = entry->detail;
  if (detail != NULL) {
    if (r->no_unwrap) {
      if (r->variable != NULL)
        rws_error(
          "rws: cannot load '%s' with unwrapping disabled: class '%s' is needed as %s",
          r->variable, CHAR(detail), role
        );
      rws_error(
        "rws: cannot read with unwrapping disabled: class '%s' is needed as %s",
        CHAR(detail), role
      );
    }
    rws_error(
      "rws: cannot load '%s', which needs an object of class '%s' as %s, and it could not be unwrapped: %s",
      r->variable != NULL ? r->variable : CHAR(STRING_ELT(detail, 0)),
      CHAR(STRING_ELT(detail, 1)),
      role,
      CHAR(STRING_ELT(detail, 2))
    );
  }
}

static SEXP read_required(rws_reader* r, const char* role)
{
  uint8_t kind = rws_peek_u8(r) & RWS_KIND_MASK;
  SEXP x = read_item(r);
  if (kind == RWS_REF || kind == RWS_CUSTOM || kind == RWS_PAIRLIST) {
    rws_unrestored* entry = find_unrestored(r, r->item_id);
    if (entry != NULL)
      require_restored(r, entry, role);
  }
  return x;
}

/* An environment, where an object has to have one: see write_environment(). */
static SEXP read_environment(rws_reader* r, const char* problem)
{
  SEXP x = read_required(r, "an environment");
  if (TYPEOF(x) != ENVSXP)
    rws_corrupt(problem);

  return x;
}

/* ---- promises ---- */

static RWS_NOINLINE SEXP read_promise(rws_reader* r, uint8_t tag)
{
  uint8_t flags = rws_get_u8(r);
  bool forced = (flags & RWS_PROMISE_FORCED) != 0;
  int seen = flags >> RWS_PROMISE_SEEN_SHIFT;
  if (seen && (!r->promise_state || forced || seen > 2))
    rws_corrupt("invalid promise flags");
  if ((flags & RWS_PROMISE_ENV) && !forced)
    rws_corrupt("invalid promise flags");

  /* it has its id before what is under it is read, which can lead back
     to it through the environment it is to be evaluated in */
  SEXP x = rws_new_promise();
  keep(r, x);
  R_xlen_t id = begin(r, x, tag);
  if (seen)
    rws_set_promise_seen(x, seen);

  size_t reach = r->reach.n_pending;
  size_t mark = open_object(r, id);
  rws_binding promise = { forced ? RWS_BINDING_FORCED : RWS_BINDING_DELAYED, R_NilValue, R_NilValue, R_NilValue, 0 };
  promise.code = read_item(r);
  keep(r, promise.code);
  if (forced) {
    promise.value = read_item(r);
    keep(r, promise.value);
  }
  /* a forced promise without an environment does not have RWS_PROMISE_ENV */
  if (!forced || (flags & RWS_PROMISE_ENV))
    promise.env = read_environment(r, "invalid promise environment");
  close_objects(r, mark);

  rws_set_promise(x, &promise);
  release(r, forced ? 2 : 1);

  finish(r, x, tag, id);
  settle_reach(r, id, reach);
  release(r, 1);
  return x;
}

/* ---- closures ---- */

/* R_mkClosure() follows the formals to R_NilValue without checking the
   type of each cell, so a tail that is not a pairlist, or that leads
   back into the list, crashes it or never returns; R before 4.5 checks
   nothing at all. Find a cycle with two pointers, one going at half
   the speed of the other. */
static bool valid_formals(SEXP formals)
{
  SEXP slow = formals;
  SEXP fast = formals;
  for (;;) {
    for (int i = 0; i < 2; i++) {
      if (fast == R_NilValue)
        return true;
      if (TYPEOF(fast) != LISTSXP || TYPEOF(TAG(fast)) != SYMSXP)
        return false;
      fast = CDR(fast);
    }

    slow = CDR(slow);
    if (slow == fast)
      return false;
  }
}

static RWS_NOINLINE SEXP read_closure(rws_reader* r, uint8_t tag)
{
  uint8_t flags = rws_get_u8(r);
  if (flags & ~(RWS_CLOSURE_NOJIT | RWS_CLOSURE_MAYBEJIT))
    rws_corrupt("invalid closure flags");

  size_t reach = r->reach.n_pending;
  SEXP formals = read_required(r, "the formals of a function");
  keep(r, formals);
  SEXP body = read_item(r);
  keep(r, body);
  SEXP env = read_environment(r, "invalid closure environment");
  keep(r, env);

  if (!valid_formals(formals))
    rws_corrupt("invalid closure formals");

  SEXP x;
  if (!read_postorder_marker(r, tag, &x)) {
    x = rws_new_closure(formals, body, env);
    keep(r, x);
    R_xlen_t id = begin(r, x, tag);

    int jit = 0;
    if (flags & RWS_CLOSURE_NOJIT)
      jit |= RWS_LEVELS_NOJIT;
    if (flags & RWS_CLOSURE_MAYBEJIT)
      jit |= RWS_LEVELS_MAYBEJIT;
    if (jit != 0)
      rws_set_closure_jit(x, jit);

    finish(r, x, tag, id);
    settle_reach(r, id, reach);
    release(r, 1);
  }

  release(r, 3);
  return x;
}

/* ---- environments ---- */

/* The hash table of an environment that is to come out as it was written; see write_env(). */
typedef struct hash_layout {
  uint64_t size;
  uint64_t chains; /* how many have a binding */
  bool fitted;     /* use the chain count only for validation */
} hash_layout;

/*
 * Whether the target binds 'sym' more than once, under an R without the
 * internal that finds a binding's cell: the names of its bindings then
 * have 'sym' twice. They are listed once, as only R's internals can shadow
 * a binding, and so an unwrap method cannot without them either.
 */
static bool shadowed_by_name(rws_reader* r, SEXP sym)
{
  if (r->target_names == NULL) {
    SEXP env = r->root_env;
    SEXP frame = rws_has_frames() ? rws_frame(env, RWS_USE_SHADOWED) : R_NilValue;
    SEXP names;
    if (frame != R_NilValue) {
      /* not R_lsInternal3(), which fails on a cell without a name */
      R_xlen_t n = 0;
      for (SEXP cell = frame; cell != R_NilValue; cell = CDR(cell))
        n += TAG(cell) != R_NilValue;

      names = PROTECT(Rf_allocVector(STRSXP, n));
      R_xlen_t i = 0;
      for (SEXP cell = frame; cell != R_NilValue; cell = CDR(cell))
        if (TAG(cell) != R_NilValue)
          SET_STRING_ELT(names, i++, PRINTNAME(TAG(cell)));
    } else {
      /* a hashed table, whose cells all have names; under an R without
         FRAME this fails on a frame with a cell without one */
      names = PROTECT(R_lsInternal3(env, TRUE, FALSE));
    }

    if (Rf_any_duplicated(names, FALSE) == 0)
      names = Rf_allocVector(STRSXP, 0);
    SET_VECTOR_ELT(r->tables, 3, r->target_names = names);
    UNPROTECT(1);
  }

  int count = 0;
  for (R_xlen_t i = 0; i < XLENGTH(r->target_names) && count < 2; i++)
    count += STRING_ELT(r->target_names, i) == PRINTNAME(sym);

  return count == 2;
}

/*
 * Make way in 'env' for a binding of 'sym' that is not an active one, if it
 * has an active one. R gives what is assigned to an active binding to the
 * binding's function, which does with it what it likes, and what was read
 * is to be what the variable is bound to. In a new environment, such a
 * function can only come from input that binds a name twice, and reading
 * would run it. See assign_binding() for an environment loaded into.
 *
 * R refuses to change a binding that is still locked and to remove
 * one from a locked environment.
 */
static void make_way(SEXP sym, SEXP env)
{
  if (!rws_has_binding(sym, env) || !R_BindingIsActive(sym, env) || R_BindingIsLocked(sym, env))
    return;

  rws_remove_binding(sym, env);
}

/*
 * Stop unless assign_binding() can put a binding of 'sym' with these
 * flags in place of whatever 'env' has. Replacing one of several
 * bindings of a name would leave the others where restore_shadowed()
 * cannot account for them. A second load meets the locks that the
 * first restored, so a locked binding can be replaced by another locked
 * one of the same kind, in place. Switching to or from an active
 * binding removes the old binding, which would discard its lock.
 */
static void check_assignable(rws_reader* r, SEXP env, SEXP sym, uint8_t flags)
{
  const char* name = CHAR(PRINTNAME(sym));
  bool shadowed = false;
  if (rws_has_binding_cells()) {
    SEXP cell = rws_binding_cell(sym, env, RWS_USE_SHADOWED);
    if (cell != NULL) {
      for (SEXP next = CDR(cell); next != R_NilValue && !shadowed; next = CDR(next))
        shadowed = TAG(next) == sym;
    }
  } else if (rws_has_binding(sym, env)) {
    shadowed = shadowed_by_name(r, sym);
  }
  if (shadowed)
    rws_error("rws: target already has shadowed bindings for '%s'", name);

  bool locked_env = R_EnvironmentIsLocked(env);
  if (!rws_has_binding(sym, env)) {
    if (locked_env)
      rws_error("rws: cannot add binding of '%s' to a locked environment", name);
    return;
  }

  bool active = (flags & RWS_BINDING_TYPE_MASK) == RWS_BINDING_ACTIVE;
  bool same_kind = active == (bool) R_BindingIsActive(sym, env);
  if (R_BindingIsLocked(sym, env)) {
    if (!(flags & RWS_BINDING_LOCKED) || !same_kind || locked_env)
      rws_error("rws: cannot replace locked binding for '%s'", name);
  } else if (!same_kind && locked_env) {
    rws_error("rws: cannot remove binding of '%s' from a locked environment", name);
  }
}

/*
 * Bind 'sym' in 'env' as the binding that 'flags' describe, made of what
 * was read for it: 'x' is its value, or the function of an active
 * binding, and 'code' and 'eval_env' are a promise's. The caller has
 * made way for it.
 */
static void make_binding(SEXP sym, uint8_t flags, SEXP x, SEXP code, SEXP eval_env, SEXP env)
{
  int missing = (flags >> RWS_BINDING_MISSING_SHIFT) & RWS_BINDING_MISSING_MASK;
  switch (flags & RWS_BINDING_TYPE_MASK) {
  case RWS_BINDING_VALUE:
  case RWS_BINDING_MISSING:
    Rf_defineVar(sym, x, env);
    break;
  case RWS_BINDING_DELAYED:
    /* A shared default carries its own environment. See share_promise(). */
    if (missing != 0 && eval_env == R_EmptyEnv && TYPEOF(code) == PROMSXP)
      Rf_defineVar(sym, code, env);
    else
      rws_make_delayed_binding(sym, code, eval_env, env);
    break;
  case RWS_BINDING_FORCED:
    rws_make_forced_binding(sym, code, x, env);
    if (eval_env != R_NilValue)
      rws_set_promise_env(sym, env, eval_env);
    break;
  case RWS_BINDING_ACTIVE:
    R_MakeActiveBinding(sym, x, env);
    break;
  }

  if (missing != 0)
    rws_set_binding_missing(sym, env, missing);
  if (flags & RWS_BINDING_LOCKED)
    R_LockBinding(sym, env);
}

/*
 * Bind 'sym' in 'env' as make_binding() does, once check_assignable() has
 * passed. Returns whether it removed the old binding, which can run R
 * code: where R has no R_removeVarFromFrame(), rws_remove_binding()
 * calls rm().
 */
static bool assign_binding(rws_reader* r, SEXP env, SEXP sym, uint8_t flags, SEXP x, SEXP code, SEXP eval_env)
{
  bool active = (flags & RWS_BINDING_TYPE_MASK) == RWS_BINDING_ACTIVE;
  bool removed = false;
  if (rws_has_binding(sym, env)) {
    if (R_BindingIsLocked(sym, env)) {
      R_unLockBinding(sym, env);
      r->unlocked = sym; /* read_cleanup() restores the lock on error */
    }
    if (active != (bool) R_BindingIsActive(sym, env)) {
      rws_remove_binding(sym, env);
      removed = true;
    }
  }

  make_binding(sym, flags, x, code, eval_env, env);
  r->unlocked = NULL;
  return removed;
}

/*
 * The visible bindings are in frame order now. Splice each shadowed
 * binding in after its predecessor. In a workspace the names are sorted
 * and the target can have a different table, so follow the same name.
 */
static void restore_shadowed(SEXP env, SEXP names, SEXP cells, bool workspace)
{
  R_xlen_t n = XLENGTH(names);
  SEXP first = PROTECT(Rf_match(names, names, 0));
  RWS_TRUSTED_BOUND(XLENGTH(first) == n, "Rf_match() gives a place for each of the names that it is asked for");
  /* a workspace follows the same name, whatever the table */
  bool hashed = !workspace && rws_env_hash_size(env) != 0;
  /* Methods run while reading values can lock the destination. */
  if (R_EnvironmentIsLocked(env))
    rws_error("rws: cannot add shadowed bindings to a locked environment");
  SEXP previous = R_NilValue;
  for (R_xlen_t i = 0; i < n; i++) {
    R_xlen_t j = INTEGER(first)[i] - 1;
    SEXP cell = VECTOR_ELT(cells, i);
    if ((cell == R_NilValue) != (i == j))
      rws_corrupt("invalid shadowed binding");

    if (i == j) {
      cell = rws_binding_cell(Rf_installTrChar(STRING_ELT(names, i)), env, RWS_USE_SHADOWED);
      if (cell == NULL)
        rws_corrupt("no binding for shadowed name");
    } else {
      SEXP same = VECTOR_ELT(cells, j);
      SEXP after = previous;
      if (workspace) {
        after = same;
      } else if (hashed) {
        /* Never splice into another chain, even if the table was
           resized or two names hash differently here. */
        SEXP scan = same;
        while (scan != R_NilValue && scan != previous)
          scan = CDR(scan);
        if (scan == R_NilValue)
          after = same;
      }
      SETCDR(cell, CDR(after));
      SETCDR(after, cell);
    }
    SET_VECTOR_ELT(cells, j, cell);
    previous = cell;
  }
  UNPROTECT(1);
}

typedef struct staged_bindings {
  SEXP list;
  SEXP flags;
  R_xlen_t count RWS_WHERE(count <= XLENGTH(flags) && XLENGTH(flags) > 0);
} staged_bindings;

/*
 * Add the next visible binding of a workspace to 'staged', as what
 * make_binding() makes it of: a cell tagged with its name, holding 'x',
 * and for a promise also its code and environment. Its flags go in a
 * list of their own. The lists start short and double, so a count that
 * corrupt input claims costs memory only as its bindings are read.
 */
static void stage_binding(staged_bindings* staged, SEXP sym, uint8_t flags, SEXP x, SEXP code, SEXP eval_env)
{
  SEXP cells = VECTOR_ELT(staged->list, 1);
  R_xlen_t i = staged->count;
  R_xlen_t capacity = XLENGTH(staged->flags);
  Rbyte* held = RAW(staged->flags);
  if (i == capacity) {
    SEXP grown = PROTECT(Rf_allocVector(VECSXP, 2 * capacity));
    for (R_xlen_t j = 0; j < capacity; j++)
      SET_VECTOR_ELT(grown, j, VECTOR_ELT(cells, j));
    SET_VECTOR_ELT(staged->list, 1, grown);
    UNPROTECT(1);
    cells = grown;

    SEXP grown_flags = Rf_allocVector(RAWSXP, 2 * capacity);
    Rbyte* dest = RAW(grown_flags);
    memcpy(dest, held, (size_t) capacity);
    SET_VECTOR_ELT(staged->list, 3, grown_flags);
    staged->flags = grown_flags;
    held = dest;
  }
  staged->count = i + 1;

  unsigned type = flags & RWS_BINDING_TYPE_MASK;
  bool promise = type == RWS_BINDING_DELAYED || type == RWS_BINDING_FORCED;
  SEXP parts = promise ? Rf_cons(code, Rf_cons(eval_env, R_NilValue)) : R_NilValue;
  SEXP cell = Rf_cons(x, parts);
  SET_TAG(cell, sym);
  SET_VECTOR_ELT(cells, i, cell);
  held[i] = flags;
}

/* The hash table space that the input allows the tables it makes; see
   read_named_frame(). */
static uint64_t hash_allowance(const rws_reader* r)
{
  return r->raw_size > ((uint64_t) 1 << 20) ? r->raw_size : ((uint64_t) 1 << 20);
}

/*
 * Read 'n' bindings into 'env', and return their names. Unless the
 * table was resized to fit, keep the recorded layout and the number
 * of chains in use that R's unserialize() would leave it with. See
 * rws_env_hash_move().
 *
 * A workspace is read into 'staged' instead, and 'env' is left alone
 * until rws_assign_workspace(). The visible bindings are kept as what
 * they are made of, in the order read; see stage_binding(). Each
 * shadowed one is read into a new environment of its own, and its cell
 * is kept at the position of its name, as restore_shadowed() takes them.
 */
static SEXP read_bindings(rws_reader* r, SEXP env, R_xlen_t n, const hash_layout* layout, SEXP staged)
{
  bool workspace = staged != R_NilValue;
  check_large(r, n, sizeof(SEXP));
  SEXP names = Rf_allocVector(STRSXP, n);
  keep(r, names);

  staged_bindings bindings = { 0 };
  if (workspace) {
    SET_VECTOR_ELT(staged, 0, names);
    SET_VECTOR_ELT(staged, 1, Rf_allocVector(VECSXP, n < 64 ? n : 64));
    SEXP flags = Rf_allocVector(RAWSXP, n < 64 ? n : 64);
    SET_VECTOR_ELT(staged, 3, flags);
    if (n > 0)
      bindings = (staged_bindings) { staged, flags, 0 };
  }

  SEXP cells = R_NilValue;

  SEXP seen = R_NilValue;
  R_xlen_t shadowed = 0;
  if (r->shadowed && n > 0 && rws_peek_u8(r) == RWS_BINDING_DUPLICATES) {
    rws_get_u8(r);
    /* these are among the 'n' that were claimed */
    shadowed = rws_check_count(r, rws_get_varint(r), 2);
    if (shadowed == 0 || shadowed >= n || n > INT_MAX ||
        (layout != NULL && layout->chains > (uint64_t) (n - shadowed)))
      rws_corrupt("invalid shadowed binding count");
    if (R_EnvironmentIsLocked(env))
      rws_error("rws: cannot add shadowed bindings to a locked environment");
    /* what restoring them needs, before a binding is made */
    if (!rws_has_binding_cells())
      rws_lacks_internal("R_findVarLocInFrame", RWS_USE_SHADOWED);
    cells = Rf_allocVector(VECSXP, n);
    if (workspace)
      SET_VECTOR_ELT(staged, 2, cells);
    else
      keep(r, cells);
  }

  /* Translation can give two distinct names the same symbol. A fitted
     table also needs this check because it has no scratch table to catch
     duplicates. Track visible names before assigning them, while allowing
     explicitly shadowed bindings after their visible names. A workspace
     always tracks them, in a table sized for them so R need not grow it. */
  if (workspace) {
    uint64_t size = (uint64_t) n;
    if (size > hash_allowance(r))
      size = hash_allowance(r);
    seen = rws_new_env(R_EmptyEnv, true, size < INT_MAX ? (int) size : INT_MAX);
    keep(r, seen);
  } else if (n > 1 && (r->translate || (layout != NULL && layout->fitted))) {
    seen = rws_new_env(R_EmptyEnv, true, 29);
    keep(r, seen);
  }
  R_xlen_t visible = n - shadowed;

  /* The last bindings are added to 'env' itself, as many as its count is
     to end at, and the ones before them to 'scratch', which is emptied
     into 'env' whenever it has as many as a table takes. */
  uint64_t room = 0;
  uint64_t direct = (uint64_t) n;
  if (layout != NULL && !layout->fitted) {
    room = rws_env_hash_room(layout->size);
    direct = layout->chains < room ? layout->chains : room;
  }
  SEXP scratch = NULL;
  uint64_t count = 0;

  /* whether a name can have an active binding by the time it is bound: a
     new environment has none until one is read, and looking costs every
     binding a lookup */
  bool may_be_active = false;

  for (R_xlen_t i = 0; i < n; i++) {
    uint8_t flags = rws_get_u8(r);
    unsigned type = flags & RWS_BINDING_TYPE_MASK;
    int missing = (flags >> RWS_BINDING_MISSING_SHIFT) & RWS_BINDING_MISSING_MASK;
    bool hidden = (flags & RWS_BINDING_SHADOWED) != 0;
    if ((hidden ? shadowed : visible) == 0)
      rws_corrupt("invalid binding flags");
    if (missing != 0 && (type == RWS_BINDING_VALUE || type == RWS_BINDING_ACTIVE))
      rws_corrupt("invalid binding flags");
    /* see rws_binding_missing() */
    if (missing > 2)
      rws_corrupt("invalid binding flags");
    if ((flags & RWS_BINDING_PROMISE_ENV) && type != RWS_BINDING_FORCED)
      rws_corrupt("invalid binding flags");

    /* what is done to the binding once it is made, checked before anything
       changes: rws_set_binding_missing() and rws_set_promise_env() below */
    if (missing != 0)
      rws_check_binding_missing();
    if (flags & RWS_BINDING_PROMISE_ENV)
      rws_check_promise_env();

    SEXP sym = read_item(r);
    if (TYPEOF(sym) != SYMSXP || sym == R_MissingArg)
      rws_corrupt("binding name is not a symbol");
    R_xlen_t pos = cells != R_NilValue && !workspace ? n - 1 - i : i;
    SET_STRING_ELT(names, pos, PRINTNAME(sym));

    if (workspace)
      r->variable = CHAR(PRINTNAME(sym));
    if (seen != R_NilValue && (!hidden || workspace)) {
      if (hidden != rws_has_binding(sym, seen)) {
        if (!hidden && r->translate)
          rws_error("rws: binding names coincide in the current locale at '%s'", CHAR(PRINTNAME(sym)));
        rws_corrupt(hidden ? "invalid shadowed binding" : "duplicate binding");
      }
      if (!hidden)
        Rf_defineVar(sym, R_NilValue, seen);
    }

    /* Stop before reading a value that could not be assigned. */
    if (workspace && !hidden)
      check_assignable(r, env, sym, flags);

    bool is_direct = (uint64_t) visible <= direct;
    if (scratch != NULL && (is_direct || count == room)) {
      rws_env_hash_move(scratch, env);
      release(r, 1);
      scratch = NULL;
    }
    if (scratch == NULL && !is_direct) {
      scratch = rws_new_env(R_EmptyEnv, true, (int) layout->size);
      keep(r, scratch);
      count = 0;
    }

    SEXP target = env;
    if (hidden) {
      /* Let R make a normal binding cell, including its lock and any
         promise, without assigning to the visible one. */
      target = rws_new_env(R_EmptyEnv, false, 0);
      keep(r, target);
      shadowed--;
    } else {
      visible--;
    }
    if (!hidden && scratch != NULL) {
      /* a name moved over twice would be bound twice */
      if (rws_has_binding(sym, env))
        rws_corrupt("duplicate binding");

      target = scratch;
      count++;
    }

    /* what the binding is made of; see make_binding() */
    SEXP x = R_NilValue;
    SEXP code = R_NilValue;
    SEXP eval_env = R_NilValue;
    int kept = 0;
    switch (type) {
    case RWS_BINDING_VALUE:
      x = read_item(r);
      break;
    case RWS_BINDING_MISSING:
      x = R_MissingArg;
      break;
    case RWS_BINDING_DELAYED:
      code = read_item(r);
      keep(r, code);
      kept = 1;
      eval_env = read_environment(r, "invalid promise environment");
      break;
    case RWS_BINDING_FORCED:
      code = read_item(r);
      keep(r, code);
      x = read_item(r);
      keep(r, x);
      kept = 2;
      if (flags & RWS_BINDING_PROMISE_ENV)
        eval_env = read_environment(r, "invalid promise environment");
      break;
    case RWS_BINDING_ACTIVE:
      x = read_required(r, "the function of an active binding");
      if (!Rf_isFunction(x))
        rws_corrupt("active binding is not a function");
      break;
    default:
      rws_corrupt("invalid binding type");
    }
    PROTECT(x);
    PROTECT(code);
    PROTECT(eval_env);
    release(r, kept);

    if (workspace && !hidden) {
      stage_binding(&bindings, sym, flags, x, code, eval_env);
    } else {
      if (type == RWS_BINDING_ACTIVE) {
        /* R refuses to turn an ordinary binding into an active one,
           but removing the old binding would discard its lock. */
        if (rws_has_binding(sym, target) && !R_BindingIsActive(sym, target)) {
          if (R_BindingIsLocked(sym, target))
            rws_error("rws: cannot replace locked binding for '%s'", CHAR(PRINTNAME(sym)));
          rws_remove_binding(sym, target);
        }
        may_be_active = true;
      } else if (may_be_active) {
        make_way(sym, target);
      }
      make_binding(sym, flags, x, code, eval_env, target);
    }
    UNPROTECT(3);

    if (hidden) {
      SEXP cell = rws_binding_cell(sym, target, RWS_USE_SHADOWED);
      if (cell == NULL)
        rws_corrupt("invalid shadowed binding");
      SET_VECTOR_ELT(cells, pos, cell);
      release(r, 1);
    }

    if (workspace)
      r->variable = NULL;
  }

  /* only if the input gave fewer chains than it has bindings for */
  if (scratch != NULL) {
    rws_env_hash_move(scratch, env);
    release(r, 1);
  }

  if (seen != R_NilValue)
    release(r, 1);
  if (cells != R_NilValue && !workspace) {
    restore_shadowed(env, names, cells, false);
    release(r, 1);
  }
  release(r, 1);
  return names;
}

SEXP rws_read_workspace(rws_reader* r)
{
  R_xlen_t n = rws_get_count(r, 2);
  SEXP staged = PROTECT(Rf_allocVector(VECSXP, 4));
  read_bindings(r, r->root_env, n, NULL, staged);
  UNPROTECT(1);
  return staged;
}

/* 'names' in the order ls() lists them, as before the writer put tables
   first; see rws_write_workspace(). */
static SEXP listed_order(SEXP names)
{
  R_xlen_t n = XLENGTH(names);
  if (n < 2 || n > INT_MAX)
    return names;

  SEXP order = PROTECT(Rf_allocVector(INTSXP, n));
  R_orderVector1(INTEGER(order), (int) n, names, TRUE, FALSE);
  SEXP sorted = Rf_allocVector(STRSXP, n);
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(sorted, i, STRING_ELT(names, INTEGER(order)[i]));
  UNPROTECT(1);
  return sorted;
}

/*
 * Check every binding that rws_read_workspace() read before assigning
 * any. Methods run while reading values can have changed r->root_env
 * since the checks made as each name was read. Past the checks, the
 * assignments can stop partway only for want of memory, or where R code
 * run by a removal changes r->root_env; see assign_binding(). R runs
 * finalizers only from eval() and gc(), not from the allocations here.
 */
SEXP rws_assign_workspace(rws_reader* r, SEXP staged)
{
  SEXP env = r->root_env;
  SEXP names = VECTOR_ELT(staged, 0);
  SEXP cells = VECTOR_ELT(staged, 1);
  SEXP shadowed = VECTOR_ELT(staged, 2);
  const Rbyte* flags = RAW(VECTOR_ELT(staged, 3));
  RWS_TRUSTED_BOUND(
    RWS_ROOM(flags) >= (size_t) XLENGTH(cells),
    "read_bindings() makes the cells and the flags equally long, and stage_binding() doubles the two together"
  );

  /* past the last cell is room that the list grew into but did not use */
  R_xlen_t n = 0;
  while (n < XLENGTH(cells) && VECTOR_ELT(cells, n) != R_NilValue)
    n++;

  for (R_xlen_t i = 0; i < n; i++)
    check_assignable(r, env, TAG(VECTOR_ELT(cells, i)), flags[i]);
  if (shadowed != R_NilValue && R_EnvironmentIsLocked(env))
    rws_error("rws: cannot add shadowed bindings to a locked environment");

  /* allocated before any binding is assigned */
  SEXP listed = PROTECT(listed_order(names));

  bool check_again = false;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP cell = VECTOR_ELT(cells, i);
    SEXP sym = TAG(cell);
    if (check_again)
      check_assignable(r, env, sym, flags[i]);

    /* Move the value out of the cell it was staged in. R does not drop
       that reference when it collects the cell, and a second reference
       would cause a copy on first modification. */
    SEXP x = PROTECT(CAR(cell));
    SETCAR(cell, R_NilValue);
    SEXP parts = CDR(cell);
    SEXP code = parts != R_NilValue ? CAR(parts) : R_NilValue;
    SEXP eval_env = parts != R_NilValue ? CADR(parts) : R_NilValue;

    if (assign_binding(r, env, sym, flags[i], x, code, eval_env))
      check_again = true;
    UNPROTECT(1);
  }

  if (shadowed != R_NilValue)
    restore_shadowed(env, names, shadowed, true);

  /* see the note on the value above */
  SET_VECTOR_ELT(staged, 0, R_NilValue);
  UNPROTECT(1);
  return listed;
}

/* A copy of 'cells' with room for more of them, but for no more than 'n'. */
static SEXP grow_cells(SEXP cells, R_xlen_t n)
{
  R_xlen_t length = XLENGTH(cells);
  R_xlen_t size = length < n - length ? 2 * length : n;
  SEXP grown = PROTECT(Rf_allocVector(VECSXP, size));
  for (R_xlen_t i = 0; i < length; i++) {
    SET_VECTOR_ELT(grown, i, VECTOR_ELT(cells, i));

    /* see grow_table() for why the old list lets go */
    SET_VECTOR_ELT(cells, i, R_NilValue);
  }

  UNPROTECT(1);
  return grown;
}

/* Rf_NewEnvironment takes ownership of the list of values without
   retagging it when the names list is NULL. A value can refer to the
   environment itself, so make the environment with the first cell, then
   make later cells as their contents are read. A truncated frame creates
   only a short list. */
static SEXP read_frame_cells(rws_reader* r, SEXP parent, uint8_t tag)
{
  R_xlen_t n = rws_get_count(r, 3);
  if (n == 0)
    rws_corrupt("empty frame");

  /* An unwrap method can see the environment through a back reference.
     Root each cell independently of links the method might remove. */
  SEXP cells = Rf_allocVector(VECSXP, n < 64 ? n : 64);
  PROTECT_INDEX index;
  PROTECT_WITH_INDEX(cells, &index);
  SEXP cell = Rf_cons(R_NilValue, R_NilValue);
  SET_VECTOR_ELT(cells, 0, cell);
  SEXP env = rws_new_frame_env(cell, parent, RWS_USE_FRAME_CELLS);
  keep(r, env);
  begin(r, env, tag);

  for (R_xlen_t i = 0; i < n; i++) {
    uint8_t flags = rws_get_u8(r);
    int levels = flags & RWS_FRAME_NOTE_MASK;
    if (flags & RWS_FRAME_S4)
      levels |= RWS_LEVELS_S4;
    if (flags & RWS_FRAME_LOCKED)
      levels |= RWS_LEVELS_LOCKED;
    if (flags & RWS_FRAME_ACTIVE)
      levels |= RWS_LEVELS_ACTIVE;

    SEXP sym = read_item(r);
    if (sym != R_NilValue && (TYPEOF(sym) != SYMSXP || sym == R_MissingArg))
      rws_corrupt("invalid frame tag");
    SET_TAG(cell, sym);
    bool active = (flags & RWS_FRAME_ACTIVE) != 0;
    SEXP value = active ? read_required(r, "the function of an active binding") : read_item(r);
    if (active) {
      if (sym == R_NilValue || !Rf_isFunction(value))
        rws_corrupt("invalid active binding");
    } else if (flags & RWS_FRAME_LOCKED) {
      MARK_NOT_MUTABLE(value);
    }
    SETCAR(cell, value);
    rws_setlevels(cell, levels, RWS_USE_FRAME_CELLS);

    /* Removing a binding can leave dim and dimnames on an earlier
       cell. Like R, restore them as metadata on the frame. */
    if (flags & RWS_FRAME_ATTR)
      read_attributes(r, cell, -1);

    if (i + 1 < n) {
      /* Linking the next cell would drop one spliced in after this one. */
      if (CDR(cell) != R_NilValue)
        rws_error("rws: frame changed while reading");
      if (i + 1 == XLENGTH(cells))
        REPROTECT(cells = grow_cells(cells, n), index);
      SEXP next = Rf_cons(R_NilValue, R_NilValue);
      SET_VECTOR_ELT(cells, i + 1, next);
      SETCDR(cell, next);
      cell = next;
    }
  }

  SEXP next = rws_frame(env, RWS_USE_FRAME_CELLS);
  for (R_xlen_t i = 0; i < n; i++) {
    if (next != VECTOR_ELT(cells, i))
      rws_error("rws: frame changed while reading");
    next = CDR(next);
  }
  if (next != R_NilValue)
    rws_error("rws: frame changed while reading");
  UNPROTECT(1);
  return env;
}

static SEXP read_named_frame(rws_reader* r, SEXP parent, uint8_t tag, uint8_t flags)
{
  hash_layout layout = { 0 };
  if (flags & RWS_ENV_HASHED) {
    layout.size = rws_get_varint(r);
    layout.chains = rws_get_varint(r);
    if (layout.size == 0 || layout.size > INT_MAX || layout.chains > layout.size)
      rws_corrupt("invalid hash table");
  }

  /* a chain in use has a binding, and a binding is in a chain */
  R_xlen_t n = rws_get_count(r, 2);
  if (layout.size > 0 && (layout.chains > (uint64_t) n || (n > 0 && layout.chains == 0)))
    rws_corrupt("invalid hash table");

  /* R makes a table larger as soon as it has a binding, if it has no room for one */
  layout.fitted = layout.size > 0 && rws_env_hash_room(layout.size) == 0;

  /* Empty environments can have large tables. Bound their combined table
     space by the input, while allowing room for each environment's actual
     bindings. The allowance is shared across the whole stream. */
  uint64_t limit = hash_allowance(r);
  uint64_t remaining = r->hash_table_used < limit ? limit - r->hash_table_used : 0;
  uint64_t needed = (uint64_t) n + 1;
  if (layout.size > remaining) {
    /* A chain for each binding that was claimed keeps all such tables
       within the input together. However many one environment claims, do
       not start its table past the allowance: R makes it larger as the
       bindings are read. */
    uint64_t fitted = needed < limit ? needed : limit;
    if (fitted < layout.size) {
      layout.size = fitted;
      layout.fitted = true;
    }
  }
  if (UINT64_MAX - r->hash_table_used < layout.size)
    r->hash_table_used = UINT64_MAX;
  else
    r->hash_table_used += layout.size;

  SEXP x = rws_new_env(parent, layout.size > 0, (int) layout.size);
  keep(r, x);
  begin(r, x, tag);

  read_bindings(r, x, n, layout.size > 0 ? &layout : NULL, R_NilValue);
  return x;
}

static RWS_NOINLINE SEXP read_env(rws_reader* r, uint8_t tag)
{
  SEXP parent = read_environment(r, "invalid parent environment");
  keep(r, parent);

  SEXP x;
  if (read_postorder_marker(r, tag, &x)) {
    release(r, 1);
    return x;
  }

  /* what it holds leads back out through it; see open_object() and
     settle_reach() */
  R_xlen_t outer = r->open_from;
  size_t reach = r->reach.n_pending;
  r->open_from = r->objects.count;
  uint8_t flags = rws_get_u8(r);
  if (flags & RWS_ENV_CELLS) {
    if (!r->frame_cells || (flags & ~(RWS_ENV_LOCKED | RWS_ENV_CELLS)))
      rws_corrupt("invalid environment flags");
    x = read_frame_cells(r, parent, tag);
  } else {
    if (flags & ~(RWS_ENV_LOCKED | RWS_ENV_HASHED))
      rws_corrupt("invalid environment flags");
    x = read_named_frame(r, parent, tag, flags);
  }
  if (flags & RWS_ENV_LOCKED)
    R_LockEnvironment(x, FALSE);

  finish(r, x, tag, -1);
  r->open_from = outer;
  RWS_TRUSTED_BOUND(
    reach <= r->reach.pending_capacity,
    "'reach' was n_pending once, and so no more than the capacity, which only note_reach() changes, to more"
  );
  r->reach.n_pending = reach;
  release(r, 2);
  return x;
}

static RWS_NOINLINE SEXP read_namespace(rws_reader* r)
{
  R_xlen_t n = rws_get_count(r, 1);
  SEXP spec = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(spec, i, read_string(r));

  /* What R's unserialize() calls, and not R_FindNamespace(): this one
     gives the global environment for a namespace that cannot be loaded,
     with a warning if it knows which variable was being read. It loads
     one that is not loaded yet. */
  SEXP variable = PROTECT(Rf_mkString(r->variable != NULL ? r->variable : "<unknown>"));
  SEXP call = PROTECT(Rf_lang3(Rf_install("..getNamespace"), spec, variable));
  rws_reader_check_ahead(r);
  SEXP x = PROTECT(Rf_eval(call, R_BaseEnv));
  if (TYPEOF(x) != ENVSXP)
    rws_error("rws: cannot find a namespace");

  register_object(r, x);
  UNPROTECT(4);
  return x;
}

static RWS_NOINLINE SEXP read_package_env(rws_reader* r)
{
  SEXP name = PROTECT(Rf_ScalarString(read_string(r)));

  /* what R's own unserialization calls to find an attached package, which
     attaches one that is not */
  SEXP call = PROTECT(Rf_lang2(Rf_install("findPackageEnv"), name));
  rws_reader_check_ahead(r);
  SEXP x = PROTECT(Rf_eval(call, R_BaseEnv));
  if (TYPEOF(x) != ENVSXP)
    rws_error("rws: cannot find a package environment");

  register_object(r, x);
  UNPROTECT(3);
  return x;
}

/* ---- other objects with identity ---- */

static RWS_NOINLINE SEXP read_extptr(rws_reader* r, uint8_t tag)
{
  /* an address means nothing outside the process that saved it */
  SEXP x = R_MakeExternalPtr(NULL, R_NilValue, R_NilValue);
  R_xlen_t outer = r->open_from;
  size_t reach = r->reach.n_pending;
  r->open_from = r->objects.count;
  keep(r, x);
  begin(r, x, tag);

  R_SetExternalPtrTag(x, read_item(r));
  R_SetExternalPtrProtected(x, read_item(r));

  finish(r, x, tag, -1);
  r->open_from = outer;
  RWS_TRUSTED_BOUND(
    reach <= r->reach.pending_capacity,
    "'reach' was n_pending once, and so no more than the capacity, which only note_reach() changes, to more"
  );
  r->reach.n_pending = reach;
  release(r, 1);
  return x;
}

static RWS_NOINLINE SEXP read_weakref(rws_reader* r, uint8_t tag)
{
  SEXP x = R_MakeWeakRef(R_NilValue, R_NilValue, R_NilValue, FALSE);
  R_xlen_t outer = r->open_from;
  size_t reach = r->reach.n_pending;
  r->open_from = r->objects.count;
  keep(r, x);
  begin(r, x, tag);

  finish(r, x, tag, -1);
  r->open_from = outer;
  RWS_TRUSTED_BOUND(
    reach <= r->reach.pending_capacity,
    "'reach' was n_pending once, and so no more than the capacity, which only note_reach() changes, to more"
  );
  r->reach.n_pending = reach;
  release(r, 1);
  return x;
}

static RWS_NOINLINE SEXP read_bare_object(rws_reader* r, uint8_t tag)
{
  SEXP x = Rf_allocS4Object();
  keep(r, x);
  R_xlen_t id = begin(r, x, tag);

  size_t reach = r->reach.n_pending;
  finish(r, x, tag, id);
  settle_reach(r, id, reach);
  release(r, 1);
  return x;
}

/*
 * A vector with the contents of 'data', sharing them where rws_wrap() can.
 * Under an R without R_tryWrap() it copies them, as it does a list under
 * an R before 4.4.0, and a list whose elements are still being read, as
 * are those of one that holds an environment that holds the wrapper,
 * would be copied without what is still to come. The writer wraps a twin
 * of such a list instead: see write_wrapper_data().
 */
static SEXP wrap_data(rws_reader* r, SEXP data)
{
  if (!rws_wraps_lists())
    for (const rws_filling* f = r->filling; f != NULL; f = f->previous)
      if (f->list == data)
        rws_lacks_internal(
          rws_r.try_wrap == NULL ? "R_tryWrap" : "wrappers for lists",
          RWS_USE_WRAPPERS
        );

  return rws_wrap(data);
}

static RWS_NOINLINE SEXP read_wrapper(rws_reader* r, uint8_t tag)
{
  uint8_t flags = rws_get_u8(r);
  unsigned sorted = flags & RWS_WRAP_SORTED_MASK;
  if ((flags & ~(RWS_WRAP_SORTED_MASK | RWS_WRAP_NO_NA)) || sorted > 2 + RWS_WRAP_SORTED_BIAS)
    rws_corrupt("invalid wrapper flags");

  size_t reach = r->reach.n_pending;
  SEXP wrapped = read_item(r);
  keep(r, wrapped);
  switch (TYPEOF(wrapped)) {
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
    break;
  default:
    rws_corrupt("wrapped object is not a vector");
  }

  SEXP x;
  if (!read_postorder_marker(r, tag, &x)) {
    x = wrap_data(r, wrapped);
    keep(r, x);
    R_xlen_t id = begin(r, x, tag);

    /* For a wrapper, R_tryWrap() makes a shallow copy with the same
       data and metadata. The outer wrapper must point to the inner one
       and keep only what it knew itself. */
    int* metadata = rws_wrapper_metadata(x);
    if (metadata != NULL) {
      metadata[0] = sorted == 0 ? NA_INTEGER : (int) sorted - RWS_WRAP_SORTED_BIAS;
      metadata[1] = (flags & RWS_WRAP_NO_NA) != 0;
      if (R_altrep_data1(x) != wrapped) {
        R_set_altrep_data1(x, wrapped);
        rws_mark_shared(wrapped);
      }
    }

    finish(r, x, tag, id);
    settle_reach(r, id, reach);
    release(r, 1);
  }

  release(r, 1);
  return x;
}

/*
 * A vector that shares the data of one read earlier; see RWS_SAME_DATA.
 * It is a wrapper around that object, so it holds the object's attributes
 * as well, and is refused where a reference to the object would be. That
 * is R's own object when the one read earlier is the vector inside. When
 * it was the wrapper, the writer gives it the data only if its attributes
 * are plain values, which cannot lead back: see write_held().
 *
 * R_tryWrap() wraps what a wrapper wraps instead, so around an object read
 * as one, the vector holds less than it is refused for. The writer gives
 * the data only to an object it writes as a vector.
 */
static RWS_NOINLINE SEXP read_same_data(rws_reader* r, uint8_t tag)
{
  size_t reach = r->reach.n_pending;
  SEXP data = read_ref(r);
  switch (TYPEOF(data)) {
  case LGLSXP:
  case INTSXP:
  case REALSXP:
  case CPLXSXP:
  case RAWSXP:
  case STRSXP:
  case VECSXP:
    break;
  default:
    rws_corrupt("invalid shared data");
  }

  SEXP x = wrap_data(r, data);
  keep(r, x);
  R_xlen_t id = begin(r, x, tag);
  finish(r, x, tag, id);
  settle_reach(r, id, reach);
  release(r, 1);
  return x;
}

/* ---- other code ---- */

/*
 * Called before other code is given anything that was read: an unwrap
 * method its argument, and the Unserialize method of a package's ALTREP
 * class the objects that the state of its vector refers to; see
 * watch_for_altrep(). Such code can change a vector by reference,
 * as data.table::set() does, and can put what it was given where code
 * that runs later finds it, an environment whose variables are still to
 * be read included. From here on, then, any R code could change a vector
 * that a key points into: the R code of a later call, of a namespace that
 * is loaded, or of an event handler that R runs when the reader looks
 * for an interrupt. So the histories are copied now, and each later
 * entry as it is read.
 *
 * Until here no R code can reach what the reader has made, and what
 * runs in the meantime is given none of it: the lookup of a namespace or
 * of an unwrap method gets names, R's unserialization hands on what it is
 * given to no other code than such a method, and a workspace's variables
 * are assigned at the end.
 */
static void before_handover(rws_reader* r)
{
  if (r->histories.lenders == NULL)
    return;

  rws_share_copies(&r->histories);
  rws_snapshot_payloads(&r->histories);
  /* all of a vector before the keys that may keep only a prefix of it */
  rws_snapshot_contexts(&r->histories);
  rws_snapshot_derived(&r->histories);
  rws_snapshot_keys(&r->histories);
  rws_snapshot_columns(&r->histories);
  rws_copies_made(&r->histories);
  r->histories.lenders = NULL;
}

/* ---- objects written with R's own serialization ---- */

typedef struct native_input {
  rws_reader* r;
  uint64_t remaining;
  SEXP hooks;
  int class_reads; /* since what may be an ALTREP vector began: see watch_for_altrep() */
  int name_size;
} native_input;

/* The type of an ALTREP vector in R's serialization: ALTREP_SXP there. */
#define RWS_NATIVE_ALTREP 238

/*
 * The bits of an item's flags that give its type, and those that say it is
 * an object, and has attributes and a tag.
 */
#define RWS_NATIVE_ITEM 0x7ff

/* The bit that marks a string as ASCII, which R reads as it is, and not in
   the encoding that the stream names. */
#define RWS_NATIVE_ASCII (1u << 18)

/*
 * Looks out for a vector of a package's ALTREP class in what R's
 * unserialization reads. The Unserialize method of that class is the only
 * code that is given any of 'hooks': R looks namespaces and packages up by
 * name, and only stores what else it is handed.
 *
 * R reads the four bytes that give the type of an object by themselves,
 * before it acts on them. Any four that may say ALTREP, in either byte
 * order, are taken to. The class follows: a list of two symbols, its name
 * and its package, and a number. The classes of R's own are those of the
 * package 'base' that rws_own_altrep_name() knows, and their methods run no
 * other code. Both names have to be spelled out: R writes a symbol for the
 * second time as a number, and only a parser of all of R's format could
 * tell which symbol that is. Nor may an item of the class have attributes
 * or a tag, which R never writes there: it would read them in between, and
 * they could hold the name in place of the package. A name that is not
 * marked as ASCII could be converted to another. In every other case the
 * histories are copied, at worst for nothing.
 */
RWS_TAKES(data, n)
static void watch_for_altrep(native_input* in, const void* data, int n)
{
  uint32_t word = 0;
  if (n == sizeof(word))
    memcpy(&word, data, sizeof(word));

  bool altrep = (word & 0xff) == RWS_NATIVE_ALTREP || word >> 24 == RWS_NATIVE_ALTREP;
  if (in->class_reads == 0) {
    in->class_reads = altrep;
    return;
  }

  uint32_t item = word & RWS_NATIVE_ITEM;
  bool own = !altrep && n == sizeof(word);
  switch (in->class_reads++) {
  case 1:
  case 6:
    own = own && item == LISTSXP;
    break;
  case 2:
  case 7:
    own = own && item == SYMSXP;
    break;
  case 3:
  case 8:
    own = own && item == CHARSXP && (word & RWS_NATIVE_ASCII) != 0;
    break;
  case 4:
    in->name_size = (int) word;
    break;
  case 5:
    own = n == in->name_size && rws_own_altrep_name(data, (size_t) n);
    break;
  case 9:
    own = own && word == strlen("base");
    break;
  default:
    own = own && memcmp(data, "base", sizeof(word)) == 0;
    in->class_reads = 0;
    break;
  }

  if (!own)
    before_handover(in->r);
}

RWS_TAKES(data, n)
static void native_get_bytes(R_inpstream_t stream, void* data, int n)
{
  native_input* in = stream->data;
  if (n < 0 || (uint64_t) n > in->remaining)
    rws_corrupt("embedded serialization overruns its size");

  rws_get_bytes(in->r, data, (size_t) n);
  in->remaining -= (uint64_t) n;
  if (in->r->histories.lenders != NULL && XLENGTH(in->hooks) > 0)
    watch_for_altrep(in, data, n);
}

/* R reads its text formats this way, which no writer of rws uses. */
static int native_get_char(R_inpstream_t stream)
{
  native_input* in = stream->data;
  if (XLENGTH(in->hooks) > 0)
    before_handover(in->r);

  unsigned char byte;
  native_get_bytes(stream, &byte, 1);
  return byte;
}

/* The inverse of native_persistent_name(). */
static SEXP native_persistent_object(SEXP name, SEXP handle)
{
  native_input* in = R_ExternalPtrAddr(handle);
  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1)
    rws_corrupt("invalid persistent name");

  SEXP string = STRING_ELT(name, 0);
  const char* text = CHAR(string);
  char* end;
  unsigned long long index = strtoull(text, &end, 10);
  if (end == text || end != text + LENGTH(string) || index >= (unsigned long long) XLENGTH(in->hooks))
    rws_corrupt("invalid persistent name");

  return VECTOR_ELT(in->hooks, (R_xlen_t) index);
}

static RWS_NOINLINE SEXP read_native(rws_reader* r)
{
  native_input in = { r, 0, R_NilValue, 0, 0 };

  size_t reach = r->reach.n_pending;
  R_xlen_t n = rws_get_count(r, 1);
  in.hooks = Rf_allocVector(VECSXP, n);
  keep(r, in.hooks);
  /* R takes each for the environment or other reference object that it
     wrote the name of, and does not check. An attribute of an ALTREP
     vector comes this way too, where any value would do, but the file does
     not tell the two apart: see native_subject() in rws-write.c. */
  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(in.hooks, i, read_required(r, "a part of compiled code or of an ALTREP vector"));

  SEXP x;
  if (read_postorder_marker(r, RWS_FLAG_SHARED, &x)) {
    release(r, 1);
    return x;
  }

  /* R's reader can crash on bytes that R did not write, and can allocate
     whatever a length in them asks for. */
  rws_reader_check_ahead(r);

  in.remaining = rws_get_varint(r);
  SEXP handle = PROTECT(R_MakeExternalPtr(&in, R_NilValue, R_NilValue));

  struct R_inpstream_st stream;
  R_InitInPStream(
    &stream,
    (R_pstream_data_t) &in,
    R_pstream_any_format,
    native_get_char,
    native_get_bytes,
    native_persistent_object,
    handle
  );

  x = PROTECT(R_Unserialize(&stream));
  if (in.remaining != 0)
    rws_corrupt("embedded serialization is shorter than its size");

  register_object(r, x);
  settle_reach(r, r->objects.count - 1, reach);
  UNPROTECT(2);
  release(r, 1);
  return x;
}

/* ---- class-specific representations ---- */

typedef struct unwrap_call {
  SEXP class;
  SEXP package;
  SEXP method;
  SEXP value;
  SEXP failure; /* what rws_note_failure() made of it, or NULL */
} unwrap_call;

static SEXP find_unwrap(void* data)
{
  unwrap_call* call = data;
  return rws_find_unwrap(call->class, call->package);
}

static SEXP call_unwrap(void* data)
{
  unwrap_call* call = data;
  return rws_call_method(call->method, call->value);
}

/* What 'fn' returns, or NULL if it fails and the object is to be read as
   what its wrapper made of it: see rws_note_failure(). */
static SEXP try_unwrap(rws_reader* r, SEXP (*fn)(void*), unwrap_call* call)
{
  if (r->wrapper_failures == NULL)
    return fn(call);

  bool failed;
  SEXP value = rws_try(fn, call, &failed);
  if (!failed)
    return value;

  PROTECT(value);
  call->failure = rws_note_failure(r->wrapper_failures, r->variable, call->class, value);
  UNPROTECT(1);
  return NULL;
}

static RWS_NOINLINE SEXP read_custom(rws_reader* r, uint8_t tag)
{
  if (!r->custom || tag != (RWS_CUSTOM | RWS_FLAG_SHARED))
    rws_corrupt("invalid wrapped object");

  SEXP name = read_string(r);
  SEXP package = read_string(r);
  if (name == NA_STRING || LENGTH(name) == 0 || package == NA_STRING)
    rws_corrupt("invalid wrapper name");

  /* Lookup can load a package. Skip it entirely when reading packed
     values. Otherwise resolve the method before reading its data. The
     digest is compared outside of try_unwrap(), which would take damage
     for a failure of the wrapper and go on. */
  unwrap_call call = { name, package, R_NilValue, R_NilValue, NULL };
  if (!r->no_unwrap)
    rws_reader_check_ahead(r);
  SEXP method = r->no_unwrap ? NULL : try_unwrap(r, find_unwrap, &call);
  call.method = method != NULL ? method : R_NilValue;
  keep(r, call.method);

  /* What the method returns can hold any part of its argument. */
  size_t reach = r->reach.n_pending;
  SEXP value = PROTECT(read_item(r));
  /* Try the outer method even if an inner object is still wrapped.
     Skipping it on failures seen by read_item() would make the result
     depend on whether a shared list was read here or in an earlier binding. */
  SEXP x = NULL;
  if (method != NULL) {
    before_handover(r);
    call.value = value;
    x = try_unwrap(r, call_unwrap, &call);
  }
  bool restored = x != NULL;
  if (!restored)
    x = value;
  PROTECT(x);
  register_object(r, x);
  if (!restored)
    note_unrestored(r, r->no_unwrap ? name : call.failure);
  r->item_id = r->objects.count - 1;
  settle_reach(r, r->objects.count - 1, reach);
  UNPROTECT(2);
  release(r, 1);
  return x;
}

/* ---- items ---- */

static SEXP read_symbol(rws_reader* r)
{
  SEXP name = read_string(r);
  /* R refuses to translate a name marked as bytes, with an error of its own */
  if (name == NA_STRING || LENGTH(name) == 0 || Rf_getCharCE(name) == CE_BYTES)
    rws_corrupt("invalid symbol name");

  /* a symbol is never collected, so it needs no protection */
  SEXP x = Rf_installTrChar(name);
  register_object(r, x);
  return x;
}

/*
 * The readers of kinds that are not read in great numbers are RWS_NOINLINE.
 * As parts of this function, each made its frame as large as the largest
 * of them needs, read_native() above all, and that frame is there once or
 * twice for each level that items are nested to: closures nested as deep
 * as a writer had the stack to write them could not be read.
 */
static SEXP read_item(rws_reader* r)
{
  rws_reader_poll(r);

  uint8_t tag = rws_get_u8(r);

  /* The whole tag: a writer gives these kinds no flags (#556). */
  switch (tag) {
  case RWS_NULL:
    return R_NilValue;
  case RWS_REF:
    return read_ref(r);
  case RWS_MISSING_ARG:
    return R_MissingArg;
  case RWS_GLOBAL_ENV:
    return R_GlobalEnv;
  case RWS_BASE_ENV:
    return R_BaseEnv;
  case RWS_EMPTY_ENV:
    return R_EmptyEnv;
  case RWS_ROOT_ENV:
    if (r->root_env == NULL)
      rws_corrupt("no environment is being loaded into");
    return r->root_env;
  case RWS_CHAR:
    return read_string(r);
  default:
    break;
  }

  R_CheckStack();

  /* A break is for flags that no writer gives the kind: see "An item
     starts with a tag byte" in rws-format.h, and always_shared() in
     rws-write.c. */
  switch (tag & RWS_KIND_MASK) {
  case RWS_SYMBOL:
    if (tag != (RWS_SYMBOL | RWS_FLAG_SHARED))
      break;
    return read_symbol(r);
  case RWS_LGL:
    return read_atomic(r, tag, LGLSXP, sizeof(int));
  case RWS_INT:
    return read_atomic(r, tag, INTSXP, sizeof(int));
  case RWS_REAL:
    return read_atomic(r, tag, REALSXP, sizeof(double));
  case RWS_CPLX:
    return read_atomic(r, tag, CPLXSXP, sizeof(Rcomplex));
  case RWS_RAW:
    return read_atomic(r, tag, RAWSXP, 1);
  case RWS_STR:
  case RWS_STR_DICT:
    return read_character(r, tag);
  case RWS_LIST:
    return read_list(r, tag, VECSXP);
  case RWS_EXPR:
    return read_list(r, tag, EXPRSXP);
  case RWS_PAIRLIST:
    return read_pairlist(r, tag);
  case RWS_PROMISE:
    if (!(tag & RWS_FLAG_SHARED))
      break;
    return read_promise(r, tag);
  case RWS_CLOSURE:
    return read_closure(r, tag);
  case RWS_ENV:
    if (!(tag & RWS_FLAG_SHARED))
      break;
    return read_env(r, tag);
  case RWS_NAMESPACE:
    if (tag != (RWS_NAMESPACE | RWS_FLAG_SHARED))
      break;
    return read_namespace(r);
  case RWS_PACKAGE_ENV:
    if (tag != (RWS_PACKAGE_ENV | RWS_FLAG_SHARED))
      break;
    return read_package_env(r);
  case RWS_EXTPTR:
    if (!(tag & RWS_FLAG_SHARED))
      break;
    return read_extptr(r, tag);
  case RWS_WEAKREF:
    if (!(tag & RWS_FLAG_SHARED))
      break;
    return read_weakref(r, tag);
  case RWS_OBJECT:
    return read_bare_object(r, tag);
  case RWS_WRAP:
    return read_wrapper(r, tag);
  case RWS_SAME_DATA:
    return read_same_data(r, tag);
  case RWS_NATIVE:
    if (tag != (RWS_NATIVE | RWS_FLAG_SHARED))
      break;
    return read_native(r);
  case RWS_CUSTOM:
    return read_custom(r, tag);
  case RWS_END:
    if (tag == RWS_ITEM_ESCAPE)
      rws_corrupt("unannounced extended item");
    rws_corrupt("unknown item kind");
  default:
    /* a kind of the first switch */
    break;
  }

  rws_corrupt("invalid item flags");
}

/* ---- entry points ---- */

static bool same_name(const char* a, const char* b)
{
  RWS_GHOST(size_t left = strlen(b);)
  for (; *a != '\0' && *b != '\0'; a++, b++) {
    RWS_BOUND(left > 0);
    RWS_BOUND(RWS_ROOM(b) > left);
    RWS_GHOST(--left;)
    char x = *a >= 'a' && *a <= 'z' ? (char) (*a - 'a' + 'A') : *a;
    char y = *b >= 'a' && *b <= 'z' ? (char) (*b - 'a' + 'A') : *b;
    if (x != y)
      return false;
  }

  return *a == *b;
}

/* Whether native strings need converting, and what mark a converted one gets. */
static void set_translation(rws_reader* r)
{
  char native[RWS_ENCODING_MAX + 1];
  rws_native_encoding(native, sizeof(native));

  r->translate = native[0] != '\0' && strcmp(native, r->encoding) != 0;

  /* R marks a string that it converts if this session's encoding is one
     that it has a mark for, and goes by these names to tell */
  r->native_mark = CE_NATIVE;
  if (same_name(native, "UTF-8"))
    r->native_mark = CE_UTF8;
  else if (same_name(native, "ISO-8859-1") || same_name(native, "ISO8859-1") || same_name(native, "CP1252"))
    r->native_mark = CE_LATIN1;
}

RWS_TAKES(versions, RWS_WRITER_BYTES)
void rws_read_writer(rws_reader* r, uint8_t flags, uint8_t* versions)
{
  uint8_t writer[UINT8_MAX];
  size_t writer_size = rws_get_u8(r);
  if (writer_size < RWS_WRITER_BYTES)
    rws_corrupt("invalid writer version");
  rws_get_bytes(r, writer, writer_size);
  memcpy(versions, writer, RWS_WRITER_BYTES);

  if (!(flags & RWS_HEADER_ENCODING))
    return;

  size_t size = rws_get_u8(r);
  if (size == 0 || size > RWS_ENCODING_MAX)
    rws_corrupt("invalid encoding name");

  rws_get_bytes(r, r->encoding, size);
  r->encoding[size] = '\0';

  /* The name goes into the text of a warning and into rws_file_info, so
     it is of characters that print: no encoding has a name with others. */
  for (size_t i = 0; i < size; i++) {
    if (r->encoding[i] < 0x20 || r->encoding[i] > 0x7e)
      rws_corrupt("invalid encoding name");
  }
}

RWS_REQUIRES(r != 0)
uint8_t rws_read_header(rws_reader* r)
{
  rws_header header = rws_decode_header(r);
  if (r->file == NULL)
    rws_reader_check_memory(r);

  /* Configure the reader once, after validating the complete feature set. */
  uint8_t flags = header.flags;
  r->frame_cells = (flags & RWS_HEADER_FRAME_CELLS) != 0;
  r->promise_state = rws_has_feature(header.extensions, RWS_VERSION_PROMISE_STATE);
  r->shadowed = (flags & RWS_HEADER_SHADOWED) != 0;
  r->dictionaries = (flags & RWS_HEADER_DICTIONARIES) != 0;
  r->chunks = (flags & RWS_HEADER_CHUNKS) != 0;

  r->block_versions = header.extensions;
  r->histories.predict = rws_has_feature(r->block_versions, RWS_VERSION_PREDICT);
  r->histories.transform = rws_has_feature(r->block_versions, RWS_VERSION_COLUMNS);
  r->histories.derive = rws_has_feature(r->block_versions, RWS_VERSION_DERIVED);
  r->histories.row_maps = rws_has_feature(r->block_versions, RWS_VERSION_ROW_MAPS) ||
                          rws_has_feature(r->block_versions, RWS_VERSION_ROW_PINS);
  r->histories.extended_keys = rws_has_feature(r->block_versions, RWS_VERSION_MATRIX_SELECTIONS) ||
                               rws_has_feature(r->block_versions, RWS_VERSION_PRODUCTS) ||
                               rws_has_feature(r->block_versions, RWS_VERSION_PREDICTIONS);
  r->histories.string_rows = rws_has_feature(r->block_versions, RWS_VERSION_STRING_ROWS);
  r->histories.long_keys = rws_has_feature(r->block_versions, RWS_VERSION_LONG_KEYS);
  r->histories.context_keys = rws_has_feature(r->block_versions, RWS_VERSION_CONTEXTS);
  bool plain = (flags & RWS_HEADER_PAYLOADS) != 0;
  r->histories.payloads.enabled = plain || rws_has_feature(r->block_versions, RWS_VERSION_TRANSPOSE);
  r->histories.payloads.transposes_only = !plain;

  /* A place for each payload or key, even if several share a vector. */
  if (r->histories.payloads.enabled || r->histories.derive || r->histories.extended_keys || r->histories.row_maps ||
      r->histories.string_rows || r->histories.predict || r->histories.transform ||
      r->histories.context_keys) {
    r->histories.lenders = Rf_allocVector(VECSXP, RWS_LENDERS);
    SET_VECTOR_ELT(r->tables, 4, r->histories.lenders);
  }

  uint8_t versions[RWS_WRITER_BYTES];
  rws_read_writer(r, flags, versions);
  if (flags & RWS_HEADER_ENCODING)
    set_translation(r);

  r->custom = (flags & RWS_HEADER_CUSTOM) != 0;
  if (flags & RWS_HEADER_BLOCKS)
    rws_reader_start_blocks(r);

  return header.content;
}

SEXP rws_read_object(rws_reader* r)
{
  return read_item(r);
}

void rws_read_end(rws_reader* r)
{
  if (rws_get_u8(r) != RWS_END)
    rws_corrupt("missing end marker");
  rws_reader_check_end(r);

  /* See grow_table() for why the references are dropped. */
  R_xlen_t left = r->objects.count;
  for (R_xlen_t index = 0; left > 0; index++) {
    SEXP page = object_page(r, index);
    R_xlen_t n = left < RWS_PAGE_SIZE ? left : RWS_PAGE_SIZE;
    for (R_xlen_t i = 0; i < n; i++)
      SET_VECTOR_ELT(page, i, R_NilValue);
    left -= n;
  }

  /* Likewise the vectors that keys still point into: nothing is decoded
     after this. */
  SEXP lenders = VECTOR_ELT(r->tables, 4);
  for (R_xlen_t i = 0; i < Rf_xlength(lenders); i++)
    SET_VECTOR_ELT(lenders, i, R_NilValue);
}
