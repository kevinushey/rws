/*
 * The byte model of experimental mode: a bit at a time, the chance that the
 * next bit of a block is a one, from everything before it in the blocks
 * that the model has taken in, and a range coder that spends on each bit
 * what that chance makes it cost.
 *
 * The chance is mixed from many predictions:
 *
 *   - counts in hashed contexts: the last bytes, the last bytes that are
 *     not zero, the bytes at the same place in the words before, the
 *     identifier being spelled, and what the parsers below say;
 *   - the bytes that followed the longest earlier occurrences of the last
 *     4, 16 and 32 bytes;
 *   - a parser for R's serialization, which a native item holds: closures
 *     with their bytecode, in a plot or a fit. It says what kind of field
 *     each byte is part of, which instruction and operand a word of
 *     bytecode is, and keeps a history of items in which a reference to a
 *     symbol stands for the symbol's name;
 *   - a parser for the pairlists that rws writes itself, which says what
 *     call an item is an argument of and what came before it;
 *   - guesses at the whole 32-bit word being read: what followed the same
 *     items before, as the reference numbers of this serialization; the
 *     next index into the constants of bytecode; the leaves of the
 *     expression that the constants of a bytecode object repeat.
 *
 * Each prediction is a logit. Eight sets of weights, each chosen by a
 * small context of its own, add them up, two more sets add up the eight
 * sums, and four tables that are indexed by the result and a context
 * correct it. Inside a long repeat none of that is asked: see code_bytes().
 *
 * The parsers read what has been coded, as the reader has it too, and say
 * only where to look for counts. One that loses its place, or is given
 * bytes that only look like what it reads, costs bytes of output, never
 * a wrong byte: nothing here trusts what it parses, and every table that
 * a parser fills has a fixed size.
 *
 * Everything is integer arithmetic on fixed widths, with no shift of a
 * negative number, so that a reader on any platform computes the chances
 * that the writer did.
 *
 * A model takes about 106 MiB, whatever it codes: 64 MiB of that are the
 * counts, and what a table of another size would do is in the comment on
 * SLOT_BITS.
 *
 * The mixing of logits, the bit histories behind a context and the
 * interpolated correction tables are Mahoney's (PAQ, lpaq), as are
 * buckets of the fifteen nodes of half a byte with a check of the context
 * they belong to. The range coder is the carry-propagating one of LZMA.
 */

#include <stdlib.h>
#include <string.h>

#include "rws-bytecoder.h"

/* ---- sizes ---- */

/* Buckets of 64 bytes for the counts of every context. Twice as many
   made the blocks of the flights workspace 1.1% smaller, and four times
   as many 2%. */
#define SLOT_BITS 20

/* The last bytes taken in, which the match models point into. */
#define RING_BITS 23
#define RING_SIZE ((uint32_t) 1 << RING_BITS)
#define RING_MASK (RING_SIZE - 1)

/* Where each hash of the last bytes was seen last, for each match model. */
#define MATCH_BITS 19

/* How far back an occurrence is compared when it is found. Its length
   grows past this for as long as it goes on. */
#define MATCH_VERIFY 4096

/* What followed a history of items, in three tables. */
#define ITEM_BITS 16

/* Symbols by name: their number in the serialization being read, and
   where each was first spelled. */
#define NAME_BITS 15

/* ---- the logistic function ---- */

/* Logits are in 1/256, and no further from zero than this. */
#define LOGIT_MAX 2815
#define LOGIT_SPAN (2 * LOGIT_MAX + 1)

/* v / 2^s rounded down, for |v| < 2^62: what >> gives for a negative
   number only where the compiler says so. */
static inline int64_t shift_down(int64_t v, unsigned s)
{
  return (int64_t) (((uint64_t) v + (UINT64_C(1) << 62)) >> s) - (INT64_C(1) << (62 - s));
}

static inline int clamp_logit(int64_t v)
{
  if (v > LOGIT_MAX)
    return LOGIT_MAX;
  if (v < -LOGIT_MAX)
    return -LOGIT_MAX;
  return (int) v;
}

/* ---- hashing ---- */

#define GOLDEN UINT64_C(0x9E3779B97F4A7C15)

static inline uint64_t mix(uint64_t h, uint64_t v)
{
  h ^= v + GOLDEN + (h << 6) + (h >> 2);
  h *= UINT64_C(0xff51afd7ed558ccd);
  h ^= h >> 32;
  return h;
}

static inline uint64_t mix2(uint64_t a, uint64_t b)
{
  return mix(mix(0x1234567, a), b);
}

static inline uint64_t mix3(uint64_t a, uint64_t b, uint64_t c)
{
  return mix(mix2(a, b), c);
}

static inline uint64_t mix4(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
  return mix(mix3(a, b, c), d);
}

static inline uint64_t mix5(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
  return mix(mix4(a, b, c, d), e);
}

/* ---- the range coder ---- */

enum { ENCODE, DECODE, LEARN };

typedef struct coder {
  int mode;
  uint32_t range;

  /* encoder: 'low' has a carry above its 32 bits, and the bytes that a
     carry can still reach wait in 'cache' and 'pending' */
  uint64_t low;
  uint8_t cache;
  uint64_t pending;
  bool started;
  uint8_t* out;
  size_t size;
  size_t capacity;
  bool full;

  /* decoder: bytes past the end are zeros, and 'taken' counts those too */
  uint32_t code;
  const uint8_t* in;
  size_t in_size;
  size_t taken;
} coder;

static void put(coder* c, uint8_t byte)
{
  /* the first byte out is the cache as it started, always zero */
  if (!c->started) {
    c->started = true;
    return;
  }

  /* a zero that does not fit is one that finish() leaves off, unless
     something follows it */
  if (c->size < c->capacity)
    c->out[c->size++] = byte;
  else if (byte != 0)
    c->full = true;
}

static void shift_low(coder* c)
{
  if ((uint32_t) c->low < 0xFF000000u || (c->low >> 32) != 0) {
    uint8_t carry = (uint8_t) (c->low >> 32);
    uint8_t byte = c->cache;
    do {
      put(c, (uint8_t) (byte + carry));
      byte = 0xFF;
    } while (--c->pending != 0);
    c->cache = (uint8_t) (c->low >> 24);
  }
  c->pending++;
  c->low = (c->low & 0x00FFFFFF) << 8;
}

static inline uint8_t take(coder* c)
{
  uint8_t byte = c->taken < c->in_size ? c->in[c->taken] : 0;
  c->taken++;
  return byte;
}

static coder encoder(uint8_t* out, size_t capacity)
{
  coder c;
  memset(&c, 0, sizeof c);
  c.mode = ENCODE;
  c.range = 0xFFFFFFFFu;
  c.pending = 1;
  c.out = out;
  c.capacity = capacity;
  return c;
}

static coder decoder(const uint8_t* in, size_t size)
{
  coder c;
  memset(&c, 0, sizeof c);
  c.mode = DECODE;
  c.range = 0xFFFFFFFFu;
  c.in = in;
  c.in_size = size;
  for (int i = 0; i < 4; i++)
    c.code = (c.code << 8) | take(&c);
  return c;
}

static coder learner(void)
{
  coder c;
  memset(&c, 0, sizeof c);
  c.mode = LEARN;
  return c;
}

/*
 * The coded size, or zero if the bytes did not fit. Any number in the
 * range that is left names the block, so the one with the most zero bytes
 * at its end is written, and the zeros at the end of the output are left
 * off: a decoder reads zeros past the end. One byte is always kept, since
 * a size of zero says that nothing fit.
 */
static size_t finish(coder* c)
{
  uint64_t last = c->low + c->range - 1;
  for (unsigned bits = 24; bits > 0; bits -= 8) {
    uint64_t rounded = ((c->low + (UINT64_C(1) << bits) - 1) >> bits) << bits;
    if (rounded <= last) {
      c->low = rounded;
      break;
    }
  }
  for (int i = 0; i < 5; i++)
    shift_low(c);

  if (c->full)
    return 0;
  while (c->size > 1 && c->out[c->size - 1] == 0)
    c->size--;
  return c->size;
}

/* 'p' is the chance of a one, out of 65536, and neither 0 nor 65536. */
static inline int code_bit(coder* c, int p, int bit)
{
  if (c->mode == LEARN)
    return bit;

  uint32_t bound = (c->range >> 16) * (uint32_t) p;
  if (c->mode == ENCODE) {
    if (bit) {
      c->range = bound;
    } else {
      c->low += bound;
      c->range -= bound;
    }
    while (c->range < (1u << 24)) {
      c->range <<= 8;
      shift_low(c);
    }
    return bit;
  }

  if (c->code < bound) {
    c->range = bound;
    bit = 1;
  } else {
    c->code -= bound;
    c->range -= bound;
    bit = 0;
  }
  while (c->range < (1u << 24)) {
    c->range <<= 8;
    c->code = (c->code << 8) | take(c);
  }
  return bit;
}

/* ---- counts ---- */

/*
 * What a context has seen at one bit: a chance that moves towards each
 * bit by less the more bits there were, and how many of each, where a bit
 * halves the count of the other. The chance is kept less 32768, so that
 * memory that was never written is a slot that has seen nothing.
 */
typedef struct slot {
  uint16_t chance;
  uint8_t zeros;
  uint8_t ones;
} slot;

/* The fifteen slots of the bits of half a byte, after one that holds a
   check of the context they belong to, or zero. */
typedef struct bucket {
  slot slots[16];
} bucket;

#define COUNT_LEVELS 20
#define COUNT_CLASSES (COUNT_LEVELS * COUNT_LEVELS)

static inline int slot_chance(const slot* s)
{
  return s->chance ^ 0x8000;
}

static inline void slot_update(slot* s, int bit)
{
  int n = s->zeros + s->ones;
  if (n > 255)
    n = 255;
  int p = slot_chance(s);
  int target = bit ? 65535 : 0;
  s->chance = (uint16_t) ((p + ((target - p) * 2) / (2 * n + 3)) ^ 0x8000);

  if (bit) {
    if (s->ones < 255)
      s->ones++;
    if (s->zeros > 2)
      s->zeros = (uint8_t) ((s->zeros + 3) >> 1);
  } else {
    if (s->zeros < 255)
      s->zeros++;
    if (s->ones > 2)
      s->ones = (uint8_t) ((s->ones + 3) >> 1);
  }
}

/* An adaptive chance: 22 bits of it above 10 bits of how often it has
   moved, up to a limit. */
#define MAP_START ((uint32_t) 1 << 31)

static inline int map_chance(uint32_t t)
{
  return (int) (t >> 16);
}

/* ---- the parser of R's serialization ---- */

/*
 * Version 3, binary, as a little-endian machine writes it, which is what
 * the header that starts it says. The parser keeps a stack of what is
 * still to come, and before each byte says what kind of field the byte is
 * part of.
 */
enum {
  K_OUT = 0, /* not in a serialization */
  K_HDR,
  K_HDRCHARS,
  K_LEN,
  K_CHARS,
  K_INTS,
  K_LGL,
  K_REALS,
  K_CPLX,
  K_RAW,
  K_BCODE,
  K_NCONST,
  K_CTYPE,
  K_REPIDX,
  K_REPS,
  K_ZERO,
  K_LOCKED,
  K_REFIDX,
  K_BCFLAGS,
  K_BCLANG,               /* and three more, by what the cell is to the one around it */
  K_FLAGS = K_BCLANG + 4, /* the flags of an item, one kind for each role below */
  K_COUNT = K_FLAGS + 16
};

/* What an item is to the one that it is part of. */
enum {
  R_TOP = 0,
  R_ATTR,
  R_TAG,
  R_CAR,
  R_CDR,
  R_ELEM,
  R_NAME,
  R_ENCLOS,
  R_FRAME,
  R_HASHTAB,
  R_CONST,
  R_BCLEAF,
  R_BCTAG,
  R_BCATTR,
  R_EXT,
  R_STR
};

/* What a frame of the stack reads: a word, bytes, words, or nothing
   itself but frames that it pushes. */
enum { F_WORD, F_BYTES, F_WORDS, F_ITEMS, F_BCCONSTS, F_BC1 };

/* What a word that was read means. */
enum {
  W_SKIP,
  W_FLAGS,
  W_LEN_CHARS,
  W_LEN_WORDS,
  W_LEN_ITEMS,
  W_LEN_RAW,
  W_NCONST,
  W_LEN_BCODE,
  W_CTYPE,
  W_BCLANG,
  W_BCLANG_TYPE,
  W_NELEN
};

/* What the last byte completed. */
enum { EV_NONE, EV_WORD, EV_SYMREF, EV_DEFSTART, EV_DEF, EV_CHARS };

typedef struct blob_frame {
  uint8_t type;
  uint8_t kind;
  uint8_t action;
  uint8_t role;
  uint8_t data_kind; /* of W_LEN_WORDS: the kind of the elements, and the words in one */
  uint8_t data_words;
  uint32_t n;
} blob_frame;

/* A serialization nested deeper than this, with more references or more
   words of bytecode that are open at once, is read without what is past
   these limits, or as bytes that nothing is known about. */
#define BLOB_STACK 8192
#define BLOB_REFS 65536
#define BLOB_CODE ((uint32_t) 1 << 17)
#define BLOB_CODES 64
#define BLOB_SCAN 16384 /* the words of code that are searched for where a constant is used */
#define BLOB_OPS 129

/* The operands of each instruction of bytecode version 12, as
   compiler:::Opcodes.argc has them. Another version makes the contexts
   worse and nothing else. */
static const char blob_operands[BLOB_OPS + 1] =
  "001200021003100010001111111101010010001111111111111111111111011202020202022000000000111121211101112100402211112222221122111200100";

static inline int operands(uint32_t op)
{
  return op < BLOB_OPS ? blob_operands[op] - '0' : 0;
}

/* Whether operand 'k' of 'op' is an index into the constants. */
static bool constant_operand(uint32_t op, int k)
{
  switch (op) {
  case 2: case 7: case 8: case 12: case 126:
    return false;
  case 11:
    return k < 2;
  case 3: case 63: case 65: case 67: case 69: case 71: case 88: case 90: case 104: case 105:
  case 110: case 111: case 112: case 113: case 114: case 115: case 118: case 119: case 123:
    return k == 0;
  default:
    return true;
  }
}

typedef struct blob_parser {
  bool active;
  blob_frame* stack;
  uint32_t depth;
  uint32_t word;
  int phase;
  uint8_t tail[6];

  /* for the model */
  int kind;       /* of the next byte */
  int parent;     /* the type of the item that the current one is part of */
  uint32_t index; /* of the next word in its vector */
  uint32_t count; /* the elements of that vector */

  /* The code of the bytecode objects that are open, so that the vectors
     that run beside the code can be read against it. */
  uint32_t* code;
  uint8_t* code_role; /* 0 the version, 1 an instruction, 2 + k its operand k */
  uint8_t* code_op;   /* the instruction that a word belongs to */
  uint32_t code_n;
  uint32_t code_start[BLOB_CODES];
  uint32_t code_length[BLOB_CODES];
  uint32_t constants[BLOB_CODES]; /* of each, those begun so far */
  uint32_t open;
  uint32_t constant;  /* the index of the one being read */
  int first_use;      /* 1 + 4 * instruction + operand of the first that uses it, or 0 */
  uint32_t next_shared; /* shared calls: the next to be defined, the last referred to */
  uint32_t last_shared;
  int word_role; /* of the next word of code */
  int word_op;
  int word_operand;
  uint32_t top_constant; /* the largest index into the constants so far */
  uint64_t op_history[5]; /* [k]: a hash of the last k instructions */
  uint32_t last_operand[BLOB_OPS][4];
  uint32_t int_last; /* in an integer vector: the element before, and the largest */
  uint32_t int_max;

  /* references: how many there are, and the name of each that is a symbol */
  uint32_t refs;
  uint64_t* ref_name;
  uint64_t name_hash;
  uint32_t chars;     /* in the string being read */
  uint32_t in_symbol; /* the reference whose name is being read, or 0 */

  int event;
  int event_kind;
  int event_role;
  int symbol_role;
  uint32_t event_constant;
  uint64_t event_token;
  uint32_t event_word;
  uint32_t event_ref;
  uint64_t blobs;
} blob_parser;

static void blob_fail(blob_parser* p)
{
  p->active = false;
  p->depth = 0;
  p->kind = K_OUT;
  p->open = 0;
  p->code_n = 0;
}

/* The frame that was pushed, or one that nothing reads if there was no
   room, after which the parser is not active. */
static blob_frame* blob_push(blob_parser* p, int type, int kind, int action, int role, uint32_t n)
{
  if (!p->active || p->depth >= BLOB_STACK) {
    blob_fail(p);
    return &p->stack[BLOB_STACK];
  }

  blob_frame* f = &p->stack[p->depth++];
  f->type = (uint8_t) type;
  f->kind = (uint8_t) kind;
  f->action = (uint8_t) action;
  f->role = (uint8_t) role;
  f->data_kind = 0;
  f->data_words = 1;
  f->n = n;
  return f;
}

static void blob_push_item(blob_parser* p, int role)
{
  blob_push(p, F_WORD, K_FLAGS + role, W_FLAGS, role, 0);
}

static void blob_new_ref(blob_parser* p, uint64_t name)
{
  if (p->refs < BLOB_REFS)
    p->ref_name[p->refs] = name;
  p->refs++;
}

/* Which instruction first uses the constant that is about to be read. */
static void blob_next_constant(blob_parser* p)
{
  p->first_use = 0;
  if (p->open == 0)
    return;

  uint32_t at = p->code_start[p->open - 1];
  uint32_t length = p->code_length[p->open - 1];
  if (length > BLOB_SCAN)
    length = BLOB_SCAN;
  p->constant = p->constants[p->open - 1]++;
  for (uint32_t i = 1; i < length && at + i < p->code_n; i++) {
    int role = p->code_role[at + i];
    if (role >= 2 && p->code[at + i] == p->constant && constant_operand(p->code_op[at + i], role - 2)) {
      p->first_use = 1 + 4 * p->code_op[at + i] + (role - 2);
      break;
    }
  }
}

/* Expand the frames that read nothing themselves, until the top one reads. */
static void blob_settle(blob_parser* p)
{
  while (p->active && p->depth > 0) {
    blob_frame* f = &p->stack[p->depth - 1];
    if (f->type == F_ITEMS) {
      if (f->n == 0) {
        p->depth--;
      } else {
        f->n--;
        blob_push_item(p, f->role);
      }
    } else if (f->type == F_BCCONSTS) {
      if (f->n == 0) {
        p->depth--;
        if (p->open > 0) {
          p->open--;
          p->code_n = p->code_start[p->open];
        }
      } else {
        f->n--;
        blob_push(p, F_WORD, K_CTYPE, W_CTYPE, 0, 0);
        blob_next_constant(p);
      }
    } else if (f->type == F_BC1) {
      p->depth--;
      blob_push(p, F_WORD, K_NCONST, W_NCONST, 0, 0);
      blob_push(p, F_WORD, K_LEN, W_LEN_BCODE, 0, 0);
      blob_push(p, F_WORD, K_BCFLAGS, W_SKIP, 0, 0);
    } else if ((f->type == F_BYTES || f->type == F_WORDS) && f->n == 0) {
      p->depth--;
    } else {
      break;
    }
  }
  if (!p->active)
    return;

  if (p->depth == 0) {
    p->active = false;
    p->kind = K_OUT;
    return;
  }
  p->kind = p->stack[p->depth - 1].kind;
}

/* The head of a cell of the expression that bytecode keeps beside it. */
static void blob_language_head(blob_parser* p, uint32_t type)
{
  if (type == 243) {
    blob_push(p, F_WORD, K_REPIDX, W_SKIP, 1, 0);
  } else if (type == 244) {
    blob_push(p, F_WORD, K_BCLANG + 3, W_BCLANG_TYPE, 0, 0);
    blob_push(p, F_WORD, K_REPIDX, W_SKIP, 0, 0);
  } else if (type == 6 || type == 2 || type == 240 || type == 239) {
    blob_push(p, F_WORD, K_BCLANG + 2, W_BCLANG, 2, 0);
    blob_push(p, F_WORD, K_BCLANG + 1, W_BCLANG, 1, 0);
    blob_push_item(p, R_BCTAG);
    if (type == 240 || type == 239)
      blob_push_item(p, R_BCATTR);
  } else if (type == 0) {
    blob_push_item(p, R_BCLEAF);
  } else {
    blob_fail(p);
  }
}

static void blob_flags(blob_parser* p, const blob_frame* f, uint32_t w)
{
  uint32_t type = w & 0xff;
  bool has_attr = (w >> 9) & 1;
  bool has_tag = (w >> 10) & 1;
  p->parent = (int) type;
  if (f->role == R_NAME)
    p->event = EV_NONE;

  switch (type) {
  case 255:
    if ((w >> 8) == 0) {
      blob_push(p, F_WORD, K_REFIDX, W_SKIP, 0, 0);
    } else if ((w >> 8) <= p->refs && (w >> 8) <= BLOB_REFS && p->ref_name[(w >> 8) - 1] != 0) {
      p->event = EV_SYMREF;
      p->event_token = p->ref_name[(w >> 8) - 1];
    } else {
      p->event_token = 0xFEFE;
    }
    break;
  case 254: case 253: case 252: case 251: case 250: case 242: case 241:
    break;
  case 247: case 248: case 249:
    blob_new_ref(p, 0);
    blob_push(p, F_WORD, K_LEN, W_LEN_ITEMS, R_STR, 0);
    blob_push(p, F_WORD, K_ZERO, W_SKIP, 0, 0);
    break;
  case 1:
    blob_new_ref(p, 0);
    p->in_symbol = p->refs;
    p->symbol_role = f->role;
    p->event = EV_DEFSTART;
    blob_push_item(p, R_NAME);
    break;
  case 4:
    blob_new_ref(p, 0);
    blob_push_item(p, R_ATTR);
    blob_push_item(p, R_HASHTAB);
    blob_push_item(p, R_FRAME);
    blob_push_item(p, R_ENCLOS);
    blob_push(p, F_WORD, K_LOCKED, W_SKIP, 0, 0);
    break;
  case 2: case 6: case 3: case 5: case 17:
    blob_push_item(p, R_CDR);
    blob_push_item(p, R_CAR);
    if (has_tag)
      blob_push_item(p, R_TAG);
    if (has_attr)
      blob_push_item(p, R_ATTR);
    break;
  case 22:
    blob_new_ref(p, 0);
    if (has_attr)
      blob_push_item(p, R_ATTR);
    blob_push_item(p, R_EXT);
    blob_push_item(p, R_EXT);
    break;
  case 23:
    blob_new_ref(p, 0);
    if (has_attr)
      blob_push_item(p, R_ATTR);
    break;
  case 7: case 8: case 9:
    blob_push(p, F_WORD, K_LEN, W_LEN_CHARS, 0, 0);
    break;
  case 10: case 13: case 14: case 15: {
    if (has_attr)
      blob_push_item(p, R_ATTR);
    blob_frame* length = blob_push(p, F_WORD, K_LEN, W_LEN_WORDS, 0, 0);
    length->data_kind = (uint8_t) (type == 10 ? K_LGL : type == 13 ? K_INTS : type == 14 ? K_REALS : K_CPLX);
    length->data_words = (uint8_t) (type == 14 ? 2 : type == 15 ? 4 : 1);
    break;
  }
  case 16: case 19: case 20:
    if (has_attr)
      blob_push_item(p, R_ATTR);
    blob_push(p, F_WORD, K_LEN, W_LEN_ITEMS, type == 16 ? R_STR : R_ELEM, 0);
    break;
  case 21:
    if (has_attr)
      blob_push_item(p, R_ATTR);
    blob_push(p, F_BC1, 0, 0, 0, 0);
    blob_push(p, F_WORD, K_REPS, W_SKIP, 0, 0);
    break;
  case 24:
    if (has_attr)
      blob_push_item(p, R_ATTR);
    blob_push(p, F_WORD, K_LEN, W_LEN_RAW, 0, 0);
    break;
  case 25:
    if (has_attr)
      blob_push_item(p, R_ATTR);
    break;
  case 238:
    blob_push_item(p, R_ATTR);
    blob_push_item(p, R_ELEM);
    blob_push_item(p, R_ELEM);
    break;
  default:
    blob_fail(p);
    break;
  }
}

/* A length that no vector in a block can have ends the parse. */
#define BLOB_MAX_LENGTH ((uint32_t) 1 << 28)

static void blob_word(blob_parser* p, uint32_t w)
{
  blob_frame f = p->stack[--p->depth];
  p->event = EV_WORD;
  p->event_kind = f.kind;
  p->event_role = f.role;
  p->event_constant = p->constant;
  p->event_word = w;
  p->event_token = ((uint64_t) w + 1) * GOLDEN + f.kind;

  if (f.action != W_SKIP && f.action != W_FLAGS && f.action != W_CTYPE && f.action != W_BCLANG &&
      f.action != W_BCLANG_TYPE && f.action != W_LEN_CHARS && w > BLOB_MAX_LENGTH) {
    blob_fail(p);
    return;
  }

  switch (f.action) {
  case W_SKIP:
    if (f.kind == K_REPS) {
      p->next_shared = 0;
      p->last_shared = 0;
    } else if (f.kind == K_REPIDX) {
      if (f.role)
        p->last_shared = w;
      else
        p->next_shared = w + 1;
    }
    break;
  case W_NELEN:
    if (w > 64) {
      blob_fail(p);
      return;
    }
    blob_push_item(p, R_TOP);
    if (w)
      blob_push(p, F_BYTES, K_HDRCHARS, 0, 0, w);
    break;
  case W_FLAGS:
    blob_flags(p, &f, w);
    break;
  case W_LEN_CHARS:
    if (w != 0xffffffffu && w > 0) {
      if (w > BLOB_MAX_LENGTH) {
        blob_fail(p);
        return;
      }
      blob_push(p, F_BYTES, K_CHARS, 0, 0, w);
      p->chars = w;
      p->name_hash = 0x5bd1e995;
      if (p->in_symbol)
        p->event = EV_NONE;
    } else {
      p->in_symbol = 0;
    }
    break;
  case W_LEN_WORDS:
    p->count = w;
    p->index = 0;
    p->int_last = 0;
    p->int_max = 0;
    blob_push(p, F_WORDS, f.data_kind, 0, 0, w * f.data_words);
    break;
  case W_LEN_ITEMS:
    blob_push(p, F_ITEMS, 0, 0, f.role, w);
    break;
  case W_LEN_RAW:
    blob_push(p, F_BYTES, K_RAW, 0, 0, w);
    break;
  case W_LEN_BCODE:
    if (p->open >= BLOB_CODES) {
      blob_fail(p);
      return;
    }
    p->count = w;
    p->index = 0;
    p->code_start[p->open] = p->code_n;
    p->code_length[p->open] = w;
    p->open++;
    p->word_role = 0;
    p->word_op = 0;
    p->word_operand = 0;
    p->top_constant = 0;
    memset(p->op_history, 0, sizeof p->op_history);
    blob_push(p, F_WORDS, K_BCODE, 0, 0, w);
    break;
  case W_NCONST:
    if (p->open > 0)
      p->constants[p->open - 1] = 0;
    blob_push(p, F_BCCONSTS, 0, 0, 0, w);
    break;
  case W_CTYPE:
    if (w == 21)
      blob_push(p, F_BC1, 0, 0, 0, 0);
    else if (w == 243)
      blob_push(p, F_WORD, K_REPIDX, W_SKIP, 2, 0); /* a constant that is a shared call */
    else if (w == 6 || w == 2 || w == 244 || w == 240 || w == 239)
      blob_language_head(p, w);
    else
      blob_push_item(p, R_CONST);
    break;
  case W_BCLANG:
  case W_BCLANG_TYPE:
    blob_language_head(p, w);
    break;
  }
}

static void blob_code_word(blob_parser* p, uint32_t w)
{
  int role = p->word_role;
  uint32_t op;
  if (role == 0) {
    op = 0;
    p->word_role = 1;
  } else if (role == 1) {
    op = w < BLOB_OPS ? w : 0;
    p->word_op = (int) op;
    p->word_operand = 0;
    for (int i = 4; i > 0; i--)
      p->op_history[i] = (p->op_history[i - 1] + op + 1) * GOLDEN;
    if (operands(op) > 0)
      p->word_role = 2;
  } else {
    op = (uint32_t) p->word_op;
    if (constant_operand(op, p->word_operand) && w > p->top_constant && w < p->top_constant + 64)
      p->top_constant = w;
    p->last_operand[op][p->word_operand] = w;
    if (++p->word_operand >= operands(op))
      p->word_role = 1;
    else
      p->word_role = 2 + p->word_operand;
  }

  /* code past what there is room for goes unrecorded */
  if (p->code_n < BLOB_CODE) {
    p->code[p->code_n] = w;
    p->code_role[p->code_n] = (uint8_t) role;
    p->code_op[p->code_n] = (uint8_t) op;
    p->code_n++;
  }
}

static void blob_byte(blob_parser* p, int c)
{
  p->event = EV_NONE;
  if (!p->active) {
    memmove(p->tail, p->tail + 1, 5);
    p->tail[5] = (uint8_t) c;
    if (memcmp(p->tail, "B\n\x03\x00\x00\x00", 6) == 0) {
      p->active = true;
      p->blobs++;
      p->depth = 0;
      p->refs = 0;
      p->open = 0;
      p->code_n = 0;
      p->in_symbol = 0;
      p->phase = 0;
      p->word = 0;
      memset(p->tail, 0, 6);
      blob_push(p, F_WORD, K_HDR, W_NELEN, 0, 0);
      blob_push(p, F_WORD, K_HDR, W_SKIP, 0, 0);
      blob_push(p, F_WORD, K_HDR, W_SKIP, 0, 0);
      blob_settle(p);
    }
    return;
  }

  blob_frame* f = &p->stack[p->depth - 1];
  if (f->type == F_BYTES) {
    if (f->kind == K_CHARS)
      p->name_hash = (p->name_hash ^ (uint64_t) (c + 1)) * UINT64_C(0x100000001b3);
    if (--f->n == 0) {
      p->depth--;
      if (f->kind == K_CHARS) {
        p->event = EV_CHARS;
        p->event_token = p->name_hash | 1;
        if (p->in_symbol) {
          p->event = EV_DEF;
          p->event_role = p->symbol_role;
          p->event_ref = p->in_symbol;
          if (p->in_symbol <= BLOB_REFS)
            p->ref_name[p->in_symbol - 1] = p->name_hash | 1;
          p->in_symbol = 0;
        }
      }
    }
  } else {
    p->word |= (uint32_t) c << (8 * p->phase);
    if (++p->phase == 4) {
      uint32_t w = p->word;
      p->phase = 0;
      p->word = 0;
      if (f->type == F_WORDS) {
        if (f->kind == K_BCODE) {
          blob_code_word(p, w);
        } else if (f->kind == K_INTS) {
          p->int_last = w;
          if (w > p->int_max && w < 0x80000000u)
            p->int_max = w;
        }
        p->index++;
        if (--f->n == 0)
          p->depth--;
      } else {
        blob_word(p, w);
      }
    }
  }
  if (p->active)
    blob_settle(p);
}

/* ---- the parser of pairlists ---- */

/*
 * The pairlists that rws writes itself, calls and their arguments, with
 * the items they hold. It starts at a byte that could be the tag of one,
 * and gives up at anything it does not know.
 */
enum { KQ_TAG, KQ_ID, KQ_STRHDR, KQ_CHARS, KQ_COUNT, KQ_SHAPE, KQ_CELLFLAG, KQ_PAYLOAD, KQ_KINDS };
enum { Q_ITEM, Q_VARINT, Q_BYTES, Q_CELLS, Q_ATTRS, Q_STRINGS, Q_ITEMS, Q_SHAPE, Q_CELLFLAG, Q_DONE, Q_PROMISE, Q_CLOSURE, Q_MARKER };
enum { V_ID, V_STRHDR, V_VECLEN, V_STRN, V_LISTN, V_CELLN };

#define K_ALL (K_COUNT + KQ_KINDS)

typedef struct item_frame {
  uint8_t type;
  uint8_t sub;
  uint8_t kind;
  bool open;
  uint32_t n;
  uint32_t index;
  uint64_t token;    /* Q_DONE: the item's; Q_CELLS: the first item's */
  uint64_t previous; /* Q_CELLS: of the items before */
  uint64_t previous2;
  uint32_t done;     /* Q_CELLS: where the Q_DONE of its pairlist is */
} item_frame;

#define ITEM_STACK 2048
#define ITEM_MAX_LENGTH ((uint32_t) 1 << 20)

typedef struct item_parser {
  bool active;
  item_frame stack[ITEM_STACK + 1];
  uint32_t depth;
  uint64_t value;
  unsigned shift;

  /* for the model */
  int kind;  /* KQ_* of the next byte */
  int phase; /* the bytes of the number so far */
  uint64_t head; /* of the list that the next byte is in, and of the one around it */
  uint64_t previous;
  uint64_t previous2;
  uint64_t head2;
  uint32_t index;
  uint32_t index2;
  uint64_t item_hash; /* the bytes of the item so far */
  uint32_t chars;     /* in the string being read */
} item_parser;

static void item_fail(item_parser* p)
{
  p->active = false;
  p->depth = 0;
}

static item_frame* item_push(item_parser* p, int type, int sub, int kind, uint32_t n)
{
  if (!p->active || p->depth >= ITEM_STACK) {
    item_fail(p);
    return &p->stack[ITEM_STACK];
  }

  item_frame* f = &p->stack[p->depth++];
  memset(f, 0, sizeof *f);
  f->type = (uint8_t) type;
  f->sub = (uint8_t) sub;
  f->kind = (uint8_t) kind;
  f->n = n;
  return f;
}

static void item_push_item(item_parser* p)
{
  item_frame* done = item_push(p, Q_DONE, 0, 0, 0);
  done->open = true;
  done->token = UINT64_C(0x243F6A8885A308D3);
  item_push(p, Q_ITEM, 0, KQ_TAG, 0);
}

/* An item is complete: tell the list that it is in. */
static void item_done(item_parser* p, uint64_t token)
{
  for (uint32_t i = p->depth; i-- > 0;) {
    item_frame* cells = &p->stack[i];
    if (cells->type != Q_CELLS)
      continue;

    if (cells->index == 1 && cells->token == 0) {
      cells->token = token | 1;
      /* a call is known by what it calls */
      if (cells->done < p->depth && p->stack[cells->done].type == Q_DONE)
        p->stack[cells->done].token = mix(0x13, token);
    }
    cells->previous2 = cells->previous;
    cells->previous = token;
    break;
  }
}

static void item_settle(item_parser* p)
{
  while (p->active && p->depth > 0) {
    item_frame* f = &p->stack[p->depth - 1];
    if (f->type == Q_DONE) {
      uint64_t token = f->token;
      bool tail = f->sub;
      p->depth--;
      if (!tail)
        item_done(p, token);
    } else if (f->type == Q_CELLS) {
      if (f->n == 0) {
        p->depth--;
      } else {
        f->n--;
        f->index++;
        item_push(p, Q_CELLFLAG, 0, KQ_CELLFLAG, 0);
      }
    } else if (f->type == Q_STRINGS) {
      if (f->n == 0) {
        p->depth--;
      } else {
        f->n--;
        item_push(p, Q_VARINT, V_STRHDR, KQ_STRHDR, 0);
      }
    } else if (f->type == Q_ITEMS) {
      if (f->n == 0) {
        p->depth--;
      } else {
        f->n--;
        item_push_item(p);
      }
    } else if (f->type == Q_BYTES && f->n == 0) {
      p->depth--;
    } else {
      break;
    }
  }
  if (!p->active)
    return;

  if (p->depth == 0) {
    p->active = false;
    return;
  }

  item_frame* f = &p->stack[p->depth - 1];
  p->kind = f->type == Q_ATTRS ? KQ_TAG : f->kind;
  if (f->type != Q_VARINT)
    p->phase = 0;

  /* the list that this byte is in, and the item that it belongs to */
  p->head = p->previous = p->previous2 = p->head2 = 0;
  p->index = p->index2 = 0;
  p->item_hash = 0;
  int found = 0;
  for (uint32_t i = p->depth; i-- > 0 && found < 2;) {
    const item_frame* cells = &p->stack[i];
    if (cells->type == Q_DONE && cells->open && found == 0 && p->item_hash == 0)
      p->item_hash = cells->token;
    if (cells->type != Q_CELLS)
      continue;

    if (found == 0) {
      p->head = cells->token;
      p->previous = cells->previous;
      p->previous2 = cells->previous2;
      p->index = cells->index;
    } else {
      p->head2 = cells->token;
      p->index2 = cells->index;
    }
    found++;
  }
}

static void item_tag(item_parser* p, int tag)
{
  int kind = tag & 31;
  bool attr = tag & 0x20;
  switch (kind) {
  case 0: case 2: case 3: case 4: case 5: case 6:
    break;
  case 1:
    item_push(p, Q_VARINT, V_ID, KQ_ID, 0);
    break;
  case 8: case 9: case 10:
    item_push(p, Q_VARINT, V_STRHDR, KQ_STRHDR, 0);
    break;
  case 7:
    item_push(p, Q_VARINT, V_STRN, KQ_COUNT, 0);
    break;
  case 20:
    /* flags, formals, body, environment, [marker], [attributes] */
    item_push(p, Q_CLOSURE, 0, KQ_CELLFLAG, (uint32_t) tag);
    break;
  case 28:
    /* flags, code, then the environment, or the value and perhaps the environment */
    item_push(p, Q_PROMISE, 0, KQ_CELLFLAG, (uint32_t) tag);
    break;
  case 11: case 12: case 13: case 14: case 15:
    if (attr)
      item_push(p, Q_ATTRS, 0, KQ_TAG, 0);
    item_push(p, Q_VARINT, V_VECLEN, KQ_COUNT, kind == 15 ? 1u : kind == 13 ? 8u : kind == 14 ? 16u : 4u);
    break;
  case 16:
    if (attr)
      item_push(p, Q_ATTRS, 0, KQ_TAG, 0);
    item_push(p, Q_VARINT, V_STRN, KQ_COUNT, 0);
    break;
  case 17: case 18:
    if (attr)
      item_push(p, Q_ATTRS, 0, KQ_TAG, 0);
    item_push(p, Q_VARINT, V_LISTN, KQ_COUNT, 0);
    break;
  case 19:
    if (attr)
      item_fail(p);
    else
      item_push(p, Q_VARINT, V_CELLN, KQ_COUNT, 0);
    break;
  default:
    item_fail(p);
    break;
  }
}

static void item_number(item_parser* p, const item_frame* f, uint64_t v)
{
  if (f->sub != V_ID && f->sub != V_STRHDR && v > ITEM_MAX_LENGTH) {
    item_fail(p);
    return;
  }

  switch (f->sub) {
  case V_ID:
    break;
  case V_STRHDR:
    if (v != 0 && !(v & 1)) {
      uint64_t length = ((v >> 1) - 1) >> 2;
      if (length > ((uint32_t) 1 << 24)) {
        item_fail(p);
      } else if (length) {
        item_push(p, Q_BYTES, 0, KQ_CHARS, (uint32_t) length);
        p->chars = (uint32_t) length;
      }
    }
    break;
  case V_VECLEN:
    item_push(p, Q_BYTES, 0, KQ_PAYLOAD, (uint32_t) v * f->n);
    break;
  case V_STRN:
    item_push(p, Q_STRINGS, 0, 0, (uint32_t) v);
    break;
  case V_LISTN:
    item_push(p, Q_ITEMS, 0, 0, (uint32_t) v);
    break;
  case V_CELLN:
    if (v == 0) {
      item_fail(p);
    } else {
      /* the Q_DONE of the pairlist is the frame below */
      uint32_t done = p->depth - 1;
      item_push_item(p); /* the tail */
      if (p->active)
        p->stack[p->depth - 2].sub = 1;
      item_frame* cells = item_push(p, Q_CELLS, 0, 0, (uint32_t) v);
      cells->done = done;
      item_push(p, Q_SHAPE, 0, KQ_SHAPE, (uint32_t) v);
    }
    break;
  }
}

static void item_byte(item_parser* p, int c)
{
  if (!p->active) {
    if (c != 0x13 && c != 0x93)
      return;
    p->active = true;
    p->depth = 0;
    p->value = 0;
    p->shift = 0;
    item_push_item(p);
  }

  /* the innermost open item takes the byte */
  for (uint32_t i = p->depth; i-- > 0;)
    if (p->stack[i].type == Q_DONE) {
      if (p->stack[i].open)
        p->stack[i].token = mix(p->stack[i].token, (uint64_t) c + 1);
      break;
    }

  item_frame* top = &p->stack[p->depth - 1];
  item_frame f = *top;
  switch (f.type) {
  case Q_ITEM:
    p->depth--;
    item_tag(p, c);
    break;
  case Q_ATTRS:
    if ((c & 31) == 0) {
      p->depth--;
    } else {
      /* a name, whose tag this byte is, then its value */
      item_push_item(p);
      item_push_item(p);
      if (p->active) {
        p->depth--;
        item_tag(p, c);
      }
    }
    break;
  case Q_VARINT:
    p->value |= (uint64_t) (c & 127) << p->shift;
    p->shift += 7;
    p->phase++;
    if (!(c & 128)) {
      uint64_t v = p->value;
      p->value = 0;
      p->shift = 0;
      p->phase = 0;
      p->depth--;
      item_number(p, &f, v);
    } else if (p->shift > 56) {
      item_fail(p);
    }
    break;
  case Q_BYTES:
    top->n--;
    break;
  case Q_SHAPE:
    p->depth--;
    if (c == 2)
      item_push(p, Q_BYTES, 0, KQ_SHAPE, f.n);
    else if (c > 3)
      item_fail(p);
    break;
  case Q_CLOSURE:
    p->depth--;
    if (f.n & 0x20)
      item_push(p, Q_ATTRS, 1, KQ_TAG, 0);
    if (f.n & 0x80)
      item_push(p, Q_MARKER, 0, KQ_SHAPE, 0);
    item_push_item(p);
    item_push_item(p);
    item_push_item(p);
    break;
  case Q_PROMISE:
    p->depth--;
    if (f.n & 0x20)
      item_push(p, Q_ATTRS, 0, KQ_TAG, 0);
    if ((c & 1) && (c & 2))
      item_push_item(p);
    item_push_item(p);
    item_push_item(p);
    break;
  case Q_MARKER:
    p->depth--;
    if (c == 1) {
      /* defined by one of its children: an id, and no attributes */
      if (p->depth > 0 && p->stack[p->depth - 1].type == Q_ATTRS && p->stack[p->depth - 1].sub == 1)
        p->depth--;
      item_push(p, Q_VARINT, V_ID, KQ_ID, 0);
    } else if (c != 0) {
      item_fail(p);
    }
    break;
  case Q_CELLFLAG:
    p->depth--;
    if (c & 0x08) {
      item_fail(p);
    } else {
      if (c & 2)
        item_push(p, Q_ATTRS, 0, KQ_TAG, 0);
      item_push_item(p);
      if (c & 1)
        item_push_item(p);
    }
    break;
  default:
    item_fail(p);
    break;
  }

  /* an item that begins inside another ends the token of the outer one */
  if (p->active && p->depth >= 3 && p->stack[p->depth - 1].type == Q_ITEM)
    for (uint32_t i = p->depth - 2; i-- > 0;)
      if (p->stack[i].type == Q_DONE) {
        p->stack[i].open = false;
        break;
      }

  if (p->active) {
    item_settle(p);
  } else {
    p->value = 0;
    p->shift = 0;
  }
}

/* ---- match models ---- */

typedef struct match_model {
  uint32_t* table; /* a hash of the last 'least' bytes to where they ended, or NULL */
  unsigned least;
  uint32_t at;     /* the position of the byte that is predicted next */
  uint32_t length; /* zero if none is */
  uint32_t maps[64 * 2]; /* by the length and the bit expected: the chance of a one */
  uint32_t* map;
  int expected; /* the byte, or -1 */
  bool missed;  /* this byte has departed from it already */
} match_model;

static int match_bucket(uint32_t length)
{
  if (length == 0)
    return 0;
  if (length < 16)
    return (int) length;
  if (length < 32)
    return 16 + (int) (length - 16) / 2;
  if (length < 64)
    return 24 + (int) (length - 32) / 4;
  if (length < 128)
    return 32 + (int) (length - 64) / 8;
  if (length < 512)
    return 40 + (int) (length - 128) / 32;
  if (length < 4096)
    return 52 + (int) (length - 512) / 512;
  return 59 + (length >= 16384) + (length >= 65536);
}

/* ---- the model ---- */

/* A guess at the whole 32-bit word being read, with a class that says
   where the guess is from. How far each class is right is learned. */
#define GUESSES 6
#define GUESS_CLASSES 1024

typedef struct guess {
  uint32_t word;
  bool valid;
  int source;
  uint32_t* map;
} guess;

/* What followed a history of items. */
typedef struct item_entry {
  uint64_t token;
  uint32_t word;
  uint32_t check;
  uint8_t symbol;
  uint8_t hits;
} item_entry;

#define ITEM_TABLES 3

typedef struct name_entry {
  uint64_t key;
  uint32_t value;
} name_entry;

/* The symbols at the leaves of the expression that the bytecode being
   read was compiled from, and where each of its shared calls starts
   among them. */
#define LEAVES 65536
#define SHARED 65536

enum { ORDERS = 6, NONZERO = 5, SPARSE = 5, WORDS = 2, PARSED = 5, SPECIAL = 6 };
#define CONTEXTS (ORDERS + NONZERO + SPARSE + WORDS + PARSED + SPECIAL)

#define MATCHES 3
#define EXTRA (2 * MATCHES + 1 + GUESSES)
#define INPUTS (2 * CONTEXTS + EXTRA + 1)

#define MIXERS 8
#define APMS 4

/* Weights are in 1/2^22. Those of a set are kept less what every set
   starts from, and the tables that correct the result are kept as the
   bits that differ from their start, so that memory that was never
   written is a set, or a table, that has learned nothing. */
#define WEIGHT_BITS 22
#define WEIGHT_MAX (1 << 30)
#define WEIGHT_START ((3 << WEIGHT_BITS) / (2 * INPUTS + 1))
#define FINAL_START ((1 << WEIGHT_BITS) / MIXERS)
#define MIXER_RATE 20
#define FINAL_RATE 16
#define APM_RATE 6

/* the largest product of an input and a step, in updating a weight */
typedef char step_fits[(int64_t) LOGIT_MAX * ((65536 * MIXER_RATE) >> 3) < INT32_MAX - (1 << 10) ? 1 : -1];

static inline int32_t clamp_weight(int64_t w)
{
  if (w > WEIGHT_MAX)
    return WEIGHT_MAX;
  if (w < -WEIGHT_MAX)
    return -WEIGHT_MAX;
  return (int32_t) w;
}

static const uint32_t mixer_sets[MIXERS] = { 1, 64 * 3, 256, 512, 256, K_ALL * 4, 81, 1024 };
static const uint32_t apm_sets[APMS] = { 65536, 65536, 64 * 256, K_ALL * 4 * 256 };
#define FINALS 2
static const uint32_t final_sets[FINALS] = { K_ALL * 4, 512 };

struct rws_bc_model {
  uint16_t squash[LOGIT_SPAN];
  int16_t stretch[65536];
  uint8_t count_level[256];
  int32_t map_rate[1024];
  uint16_t apm_start[33];

  bucket* buckets;
  uint32_t* maps; /* by context, bit and class of counts */
  int32_t* weights[MIXERS];
  int32_t* final_weights[FINALS];
  uint16_t* apms[APMS];

  uint8_t* ring;
  uint64_t n; /* bytes taken in */
  uint64_t contexts[CONTEXTS];

  match_model matches[MATCHES];
  match_model spelling; /* of a symbol that the history of items predicts */

  /* of the bytes */
  uint32_t zero_run;   /* zero bytes since the last that was not */
  uint64_t nonzero[8]; /* [k]: a hash of the last k bytes that were not zero */
  uint64_t word_hash;  /* of the identifier so far, and of the one before */
  uint64_t last_word_hash;
  uint64_t tokens[8]; /* [k]: a hash of the last k numbers as rws writes them */
  uint64_t token;
  int token_length;

  /* of the parsers */
  blob_parser blob;
  item_parser items;
  int kind;  /* of the next byte, and how many bytes of its word there are */
  int phase;
  uint32_t word;      /* those bytes */
  uint32_t words[8];  /* the words before */
  uint32_t kind_words[K_ALL][3];
  uint64_t string_hash; /* of the string being read, in either notation */

  /* items, with references to symbols replaced by names */
  uint64_t history[8]; /* [k]: a hash of the last k items */
  item_entry* followers[ITEM_TABLES];
  uint64_t pending[ITEM_TABLES];
  bool pending_valid;
  uint64_t predicted_name; /* a symbol that this serialization has not defined yet */
  uint32_t definition;     /* where the last symbol's began */

  uint64_t* leaves;
  uint32_t* leaf_shared; /* a leaf to one more than the shared call that starts there */
  uint32_t n_leaves;
  uint32_t* shared_leaf; /* a shared call to its first leaf */
  uint32_t n_shared;
  uint32_t leaf_at;   /* the leaf after the last that was a constant */
  uint32_t leaf_last;
  name_entry* numbers;   /* a name and a serialization to its reference */
  name_entry* spellings; /* a name to where it was first spelled */

  uint32_t repeat_map; /* the chance that a long repeat goes on */

  guess guesses[GUESSES];
  uint32_t* guess_maps;
  int selector; /* of the last set of weights */

  /* of the bit being coded */
  slot* found[CONTEXTS];
  slot* slots[CONTEXTS];
  uint32_t* slot_maps[CONTEXTS];
  int inputs[INPUTS];
};

static inline int squash(const rws_bc_model* m, int x)
{
  return m->squash[clamp_logit(x) + LOGIT_MAX];
}

static inline int stretch(const rws_bc_model* m, int p)
{
  return m->stretch[p];
}

static void init_tables(rws_bc_model* m)
{
  /* e^(-1/256) in 1/2^32 */
  const uint64_t step = UINT64_C(4278222805);
  const uint64_t one = UINT64_C(1) << 31;
  uint64_t e = one;
  m->squash[LOGIT_MAX] = 32768;
  for (int k = 1; k <= LOGIT_MAX; k++) {
    e = (e * step) >> 32;
    uint64_t p = ((e << 16) + (one + e) / 2) / (one + e);
    if (p < 1)
      p = 1;
    m->squash[LOGIT_MAX - k] = (uint16_t) p;
    m->squash[LOGIT_MAX + k] = (uint16_t) (65536 - p);
  }

  int at = 0;
  for (int x = -LOGIT_MAX; x <= LOGIT_MAX; x++) {
    int p = m->squash[x + LOGIT_MAX];
    for (; at <= p; at++)
      m->stretch[at] = (int16_t) x;
  }
  for (; at < 65536; at++)
    m->stretch[at] = LOGIT_MAX;

  static const int edges[COUNT_LEVELS] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 20, 24, 32, 48, 64, 96, 128, 192 };
  int level = 0;
  for (int n = 0; n < 256; n++) {
    while (level + 1 < COUNT_LEVELS && edges[level + 1] <= n)
      level++;
    m->count_level[n] = (uint8_t) level;
  }

  for (int i = 0; i < 1024; i++)
    m->map_rate[i] = 65536 / (i + i + 3);
  for (int i = 0; i < 33; i++)
    m->apm_start[i] = (uint16_t) squash(m, (i - 16) * 176);
}

static inline void map_update(const rws_bc_model* m, uint32_t* t, int bit, uint32_t limit)
{
  uint32_t n = *t & 1023;
  int64_t p = *t >> 10;
  p += shift_down((((int64_t) bit << 22) - p) * m->map_rate[n], 15);
  if (n < limit)
    n++;
  *t = ((uint32_t) p << 10) | n;
}

static inline int slot_class(const rws_bc_model* m, const slot* s)
{
  return m->count_level[s->zeros] * COUNT_LEVELS + m->count_level[s->ones];
}

/* The slots of a context, which takes the least used of three buckets if
   it has none. */
static slot* find_slots(rws_bc_model* m, uint64_t h)
{
  size_t i = (size_t) (h >> (64 - SLOT_BITS));
  uint16_t check = (uint16_t) ((h >> 8) | 1);
  bucket* b0 = &m->buckets[i];
  if (b0->slots[0].chance == check)
    return b0->slots;
  bucket* b1 = &m->buckets[i ^ 1];
  if (b1->slots[0].chance == check)
    return b1->slots;
  bucket* b2 = &m->buckets[i ^ 2];
  if (b2->slots[0].chance == check)
    return b2->slots;

  int u0 = b0->slots[1].zeros + b0->slots[1].ones;
  int u1 = b1->slots[1].zeros + b1->slots[1].ones;
  int u2 = b2->slots[1].zeros + b2->slots[1].ones;
  bucket* b = u0 <= u1 && u0 <= u2 ? b0 : u1 <= u2 ? b1 : b2;
  memset(b, 0, sizeof *b);
  b->slots[0].chance = check;
  return b->slots;
}

static inline uint8_t byte_back(const rws_bc_model* m, uint32_t k)
{
  return m->n >= k ? m->ring[((uint32_t) m->n - k) & RING_MASK] : 0;
}

/* ---- match models ---- */

static void match_init(match_model* mm, unsigned least)
{
  mm->least = least;
  for (int i = 0; i < 64 * 2; i++)
    mm->maps[i] = MAP_START;
  mm->expected = -1;
}

/* After a byte has been taken in. */
static void match_update(rws_bc_model* m, match_model* mm)
{
  const uint8_t* ring = m->ring;
  uint32_t n = (uint32_t) m->n;
  if (mm->length > 0 && ring[mm->at & RING_MASK] == ring[(n - 1) & RING_MASK]) {
    if (mm->length < 1000000)
      mm->length++;
    mm->at++;
  } else {
    mm->length = 0;
  }

  if (mm->table != NULL && m->n >= mm->least) {
    uint64_t h = GOLDEN;
    for (uint32_t k = 1; k <= mm->least; k++)
      h = (h + ring[(n - k) & RING_MASK] + 1) * UINT64_C(0xD6E8FEB86659FD93);
    h ^= h >> 29;
    uint32_t* entry = &mm->table[(h * GOLDEN) >> (64 - MATCH_BITS)];

    /* an entry may be from before the ring went round, or from nothing:
       what it points at is compared, not believed */
    uint32_t back = n - *entry;
    if (mm->length == 0 && back >= 1 && back <= RING_SIZE - 1 - MATCH_VERIFY && back <= m->n) {
      uint64_t before = m->n - back;
      uint32_t limit = before < MATCH_VERIFY ? (uint32_t) before : MATCH_VERIFY;
      uint32_t at = *entry;
      uint32_t length = 0;
      while (length < limit && ring[(at - 1 - length) & RING_MASK] == ring[(n - 1 - length) & RING_MASK])
        length++;
      if (length >= mm->least) {
        mm->length = length;
        mm->at = at;
      }
    }
    *entry = n;
  }

  mm->expected = mm->length > 0 ? ring[mm->at & RING_MASK] : -1;
  mm->missed = false;
}

/* The logit of the next bit, and that bit as expected or -1. 'so_far' is
   the bits of this byte under a leading one. */
static inline int match_predict(const rws_bc_model* m, match_model* mm, int so_far, int position, int* expected)
{
  mm->map = NULL;
  *expected = -1;
  if (mm->expected < 0 || mm->missed)
    return 0;

  if (((mm->expected | 256) >> (8 - position)) != so_far) {
    mm->missed = true;
    return 0;
  }
  int bit = (mm->expected >> (7 - position)) & 1;
  *expected = bit;
  mm->map = &mm->maps[match_bucket(mm->length) * 2 + bit];
  return stretch(m, map_chance(*mm->map));
}

/* ---- names and items ---- */

/* The value kept for a key, which is a new one of zero if 'found' is
   false: whatever was in its place is forgotten. */
static uint32_t* name_at(name_entry* table, uint64_t key, bool* found)
{
  if (key == 0)
    key = GOLDEN;
  name_entry* e = &table[(key * GOLDEN) >> (64 - NAME_BITS)];
  *found = e->key == key;
  if (!*found) {
    e->key = key;
    e->value = 0;
  }
  return &e->value;
}

static inline void set_guess(rws_bc_model* m, int i, uint32_t word, int source)
{
  m->guesses[i].word = word;
  m->guesses[i].valid = true;
  m->guesses[i].source = source;
}

/* A word that is an item of structure starts: what followed the items
   before it the last time? */
static void predict_item(rws_bc_model* m)
{
  m->predicted_name = 0;
  for (int j = 0; j < ITEM_TABLES; j++) {
    uint64_t h = mix3(900 + (uint64_t) j, (uint64_t) m->kind, m->history[j + 1]);
    m->pending[j] = h;
    const item_entry* e = &m->followers[j][h >> (64 - ITEM_BITS)];
    if (e->check != (uint32_t) h)
      continue;

    int hits = e->hits;
    if (!e->symbol) {
      set_guess(m, j, e->word, j * 12 + 8 + hits);
      continue;
    }

    /* a symbol is a reference to it if this serialization has had it,
       and otherwise its definition, which spells it */
    bool found;
    uint32_t* number = name_at(m->numbers, mix(e->token, m->blob.blobs), &found);
    if (found) {
      set_guess(m, j, 0xffu | (*number << 8), j * 12 + hits);
    } else {
      set_guess(m, j, 1, j * 12 + 4 + hits);
      m->predicted_name = e->token;
    }
  }
  m->pending_valid = true;
}

static void learn_item(rws_bc_model* m, uint64_t token, uint32_t word, bool symbol)
{
  if (!m->pending_valid)
    return;

  m->pending_valid = false;
  for (int j = 0; j < ITEM_TABLES; j++) {
    uint64_t h = m->pending[j];
    item_entry* e = &m->followers[j][h >> (64 - ITEM_BITS)];
    if (e->check == (uint32_t) h && e->token == token) {
      if (e->hits < 3)
        e->hits++;
      e->word = word;
    } else {
      e->check = (uint32_t) h;
      e->token = token;
      e->word = word;
      e->symbol = symbol;
      e->hits = 0;
    }
  }
}

static void push_item(rws_bc_model* m, uint64_t token)
{
  for (int i = 7; i > 0; i--)
    m->history[i] = mix(m->history[i - 1], token);
  m->history[0] = 0x1357;
}

/* A symbol was read, as a leaf of an expression or as a constant. */
static void symbol_item(rws_bc_model* m, uint64_t token, int role)
{
  if (role == R_BCLEAF || role == R_BCTAG) {
    if (m->n_leaves + 1 < LEAVES) {
      m->leaves[m->n_leaves++] = token;
      m->leaf_shared[m->n_leaves] = 0;
    }
  } else if (role == R_CONST) {
    for (uint32_t i = m->leaf_at; i < m->n_leaves && i < m->leaf_at + 16; i++)
      if (m->leaves[i] == token) {
        m->leaf_last = i;
        m->leaf_at = i + 1;
        break;
      }
  }
}

/* Guess a word that refers to a symbol. */
static void guess_symbol(rws_bc_model* m, int i, uint64_t name, int source)
{
  bool found;
  uint32_t* number = name_at(m->numbers, mix(name, m->blob.blobs), &found);
  if (found && *number > 0)
    set_guess(m, i, 0xffu | (*number << 8), source);
}

static inline bool kind_is_bytes(int kind)
{
  return kind == K_OUT || kind == K_HDRCHARS || kind == K_CHARS || kind == K_RAW || kind >= K_COUNT;
}

static inline bool kind_is_data(int kind)
{
  return kind == K_INTS || kind == K_LGL || kind == K_REALS || kind == K_CPLX || kind == K_BCODE;
}

/* The contexts that depend on what the parsers make of the next byte. */
static void special_contexts(rws_bc_model* m, uint64_t base, uint64_t* sp)
{
  const blob_parser* blob = &m->blob;
  int kind = m->kind;
  int phase = m->phase;
#define BACK(k) ((uint64_t) byte_back(m, k))

  if (kind == K_OUT) {
    uint64_t t = mix(mix(600, m->token), (uint64_t) (m->token_length < 4 ? m->token_length : 4));
    sp[0] = mix2(t, m->tokens[1]);
    sp[1] = mix2(t, m->tokens[2]);
    sp[2] = mix2(t, m->tokens[3]);
    sp[3] = mix2(t, m->tokens[4]);
    sp[4] = mix2(t, m->tokens[6]);
    sp[5] = mix3(t, m->tokens[1], BACK(1));
  } else if (kind >= K_COUNT) {
    const item_parser* q = &m->items;
    uint64_t k = (uint64_t) (kind - K_COUNT);
    uint64_t item = mix(q->item_hash, (uint64_t) q->phase);
    uint64_t index = q->index < 15 ? q->index : 15;
    uint64_t index2 = q->index2 < 15 ? q->index2 : 15;
    sp[0] = mix5(870, k, q->head, index, item);
    sp[1] = mix5(871, k, q->head, q->previous, item);
    sp[2] = mix5(872, k, q->previous, q->previous2, item);
    sp[3] = mix(mix5(873, k, q->head, q->head2, item), index | index2 << 8);
    sp[4] = mix4(874, k, q->previous, item);
    sp[5] = mix(mix5(875, k, q->head, q->previous, item), mix(q->previous2, index));
    if (k == KQ_CHARS)
      sp[5] = mix3(866, (uint64_t) q->chars, m->string_hash);
    m->selector = 950 + (int) k * 8 + (int) (index < 7 ? index : 7);
  } else if (kind == K_BCODE) {
    int role = blob->word_role;
    int op = role >= 2 ? blob->word_op : 0;
    int operand = role >= 2 ? blob->word_operand : 0;
    bool instruction = role <= 1;
    uint64_t b = mix4(820, (uint64_t) role, (uint64_t) op, base);
    sp[0] = b;
    sp[1] = mix2(b, blob->op_history[instruction ? 1 : 2]);
    sp[2] = mix2(b, blob->op_history[instruction ? 2 : 3]);
    sp[3] = mix2(b, blob->op_history[instruction ? 3 : 4]);
    sp[4] = mix2(b, instruction ? blob->op_history[4] : (uint64_t) blob->last_operand[op][operand]);
    sp[5] = mix3(b, m->words[0], instruction ? (uint64_t) m->words[1] : blob->op_history[2]);
    if (phase == 0) {
      m->selector = 1 + (instruction ? 0 : 130 + op * 4 + operand);
      if (role >= 2 && constant_operand((uint32_t) op, operand)) {
        int source = 100 + op * 4 + operand;
        set_guess(m, 0, blob->top_constant + 1, source);
        set_guess(m, 1, blob->top_constant + 2, source);
        set_guess(m, 2, blob->top_constant - 1, source);
        set_guess(m, 3, blob->top_constant, source);
      }
    }
  } else if (kind == K_INTS) {
    /* a vector as long as the code runs beside it: one element for each word */
    int role = 0;
    int op = 0;
    int last_op = 0;
    bool beside = false;
    uint32_t operand = 0;
    if (blob->open > 0 && blob->count == blob->code_length[blob->open - 1] && blob->index < blob->count) {
      uint32_t at = blob->code_start[blob->open - 1] + blob->index;
      if (at < blob->code_n) {
        role = blob->code_role[at];
        op = blob->code_op[at];
        beside = true;
        if (role == 1 && operands((uint32_t) op) > 0 && blob->index + 1 < blob->count && at + 1 < blob->code_n)
          operand = blob->code[at + 1];
        if (blob->index > 0)
          last_op = blob->code_op[at - 1];
      }
    }
    uint64_t b = mix5(840, (uint64_t) beside, (uint64_t) role, (uint64_t) op, base);
    uint32_t last = blob->int_last;
    uint32_t max = blob->int_max;
    int relation = (operand == last) + 2 * (operand == max + 1) + 4 * (last == max) + 8 * (operand > max);
    sp[0] = b;
    sp[1] = mix2(b, last);
    sp[2] = mix3(b, last, operand);
    sp[3] = mix2(b, (uint64_t) relation);
    sp[4] = mix3(b, (uint64_t) relation, (uint64_t) last_op);
    sp[5] = mix3(b, (uint64_t) last_op, last);
    if (phase == 0) {
      int source = beside ? (role == 1 ? 700 + op : 830 + (role < 5 ? role : 5)) : 840;
      m->selector = beside ? 700 + (role == 1 ? op : 130 + (role < 5 ? role : 5)) : 699;
      set_guess(m, 0, last, source);
      if (beside && role == 1) {
        set_guess(m, 1, max + 1, source);
        if (operands((uint32_t) op) > 0 && constant_operand((uint32_t) op, 0))
          set_guess(m, 2, operand, source);
        set_guess(m, 3, max + 2, source);
      }
    }
  } else if (kind == K_CHARS || kind == K_HDRCHARS || kind == K_RAW) {
    uint64_t name = blob->name_hash;
    sp[0] = mix3(860, (uint64_t) kind, name);
    sp[1] = mix4(861, (uint64_t) (blob->in_symbol != 0), name, m->history[1]);
    sp[2] = mix3(862, name, m->history[2]);
    sp[3] = mix3(863, BACK(1), m->history[1]);
    sp[4] = mix3(864, BACK(1) | BACK(2) << 8, m->history[2]);
    sp[5] = mix3(865, m->predicted_name, name);
    if (kind == K_CHARS)
      sp[5] = mix3(866, (uint64_t) blob->chars, m->string_hash);
  } else if (kind_is_data(kind)) {
    uint64_t b = mix3(880, base, (uint64_t) (blob->index & 1));
    uint64_t index = blob->index < 8 ? blob->index : 8;
    sp[0] = b;
    sp[1] = mix2(b, m->kind_words[kind][1]);
    sp[2] = mix2(b, m->words[1]);
    sp[3] = mix2(b, index);
    sp[4] = mix3(b, m->history[1], index);
    sp[5] = mix2(b, (uint64_t) blob->count);
  } else {
    /* an item of structure */
    bool constant = kind == K_CTYPE || kind == K_FLAGS + R_CONST || kind == K_REPIDX;
    if (phase == 0 && !blob->in_symbol) {
      predict_item(m);
      if (kind == K_FLAGS + R_CONST) {
        for (uint32_t i = 0; i < 3 && m->leaf_at + i < m->n_leaves; i++)
          guess_symbol(m, 3 + (int) i, m->leaves[m->leaf_at + i], 40 + (int) i);
      } else if (kind == K_REPIDX) {
        if (blob->stack[blob->depth - 1].role == 0) {
          set_guess(m, 3, blob->next_shared, 50);
        } else {
          set_guess(m, 3, blob->last_shared + 1, 51);
          set_guess(m, 4, blob->last_shared + 2, 52);
          if (m->leaf_last < m->n_leaves && m->leaf_shared[m->leaf_last])
            set_guess(m, 5, m->leaf_shared[m->leaf_last] - 1, 53);
          else if (m->leaf_at < m->n_leaves && m->leaf_shared[m->leaf_at])
            set_guess(m, 5, m->leaf_shared[m->leaf_at] - 1, 54);
        }
      }
    }
    uint64_t b = mix(800, base);
    if (constant)
      b = mix3(b, (uint64_t) blob->first_use, (uint64_t) (blob->constant < 2 ? blob->constant : 2));
    sp[0] = mix2(b, m->history[1]);
    sp[1] = mix2(b, m->history[2]);
    sp[2] = mix2(b, m->history[3]);
    sp[3] = mix2(b, m->history[4]);
    sp[4] = mix2(b, m->history[6]);
    sp[5] = mix4(b, (uint64_t) blob->parent, m->history[1], (uint64_t) (blob->in_symbol != 0));
    if (phase == 0) {
      if (constant)
        m->selector = 190 + (blob->first_use < 500 ? blob->first_use : 0);
      else
        m->selector = 900 + (blob->parent & 63) + (blob->in_symbol ? 64 : 0);
    }
  }
#undef BACK
}

/* The contexts of the next byte. */
static void set_contexts(rws_bc_model* m)
{
#define BACK(k) ((uint64_t) byte_back(m, k))
  uint64_t* ctx = m->contexts;
  int k = 0;

  uint64_t order[7];
  order[0] = 0x51ED270B;
  for (uint32_t i = 1; i <= 6; i++)
    order[i] = mix(order[i - 1], BACK(i) + 1);
  ctx[k++] = mix2(1, 0);
  ctx[k++] = mix(101, order[1]);
  ctx[k++] = mix(102, order[2]);
  ctx[k++] = mix(103, order[3]);
  ctx[k++] = mix(104, order[4]);
  ctx[k++] = mix(106, order[6]);

  /* the last bytes that are not zero: small integers as words */
  uint64_t zeros = m->zero_run < 12 ? m->zero_run : 12;
  ctx[k++] = mix3(201, zeros, m->nonzero[1]);
  ctx[k++] = mix3(202, zeros, m->nonzero[2]);
  ctx[k++] = mix3(203, zeros, m->nonzero[3]);
  ctx[k++] = mix3(204, zeros, m->nonzero[4]);
  ctx[k++] = mix3(206, zeros, m->nonzero[6]);

  /* the same place in the words before */
  ctx[k++] = mix3(301, BACK(4), BACK(8));
  ctx[k++] = mix4(302, BACK(1), BACK(4), BACK(8));
  ctx[k++] = mix4(303, BACK(4), BACK(8), BACK(12));
  ctx[k++] = mix4(304, BACK(2), BACK(3), BACK(4));
  ctx[k++] = mix5(305, BACK(1), BACK(2), BACK(4) | BACK(5) << 8, BACK(8));

  /* identifiers */
  ctx[k++] = mix3(401, m->word_hash, BACK(1));
  ctx[k++] = mix3(402, m->word_hash, m->last_word_hash);

  /* the kind of field, the bytes of its word so far, and the words before */
  int kind = m->kind;
  int phase = m->phase;
  uint64_t word = phase == 0 ? 0 : (uint64_t) (m->word & (((uint32_t) 1 << (8 * phase)) - 1));
  uint64_t base = mix(mix(500, (uint64_t) (kind * 4 + phase)), word);
  ctx[k++] = base;
  ctx[k++] = mix3(501, base, m->words[0]);
  ctx[k++] = mix3(504, base, m->kind_words[kind][0]);
  ctx[k++] = mix4(505, base, m->kind_words[kind][0], m->kind_words[kind][1]);
  ctx[k++] = mix4(506, base, m->words[0], m->kind_words[kind][0]);

  if (phase == 0) {
    for (int i = 0; i < GUESSES; i++)
      m->guesses[i].valid = false;
    m->selector = 0;
  }
  special_contexts(m, base, ctx + k);
#undef BACK
}

/* Take in a byte that has been coded. */
static void take_byte(rws_bc_model* m, int c)
{
  m->ring[(uint32_t) m->n & RING_MASK] = (uint8_t) c;
  m->n++;

  if (c == 0) {
    m->zero_run++;
  } else {
    m->zero_run = 0;
    for (int i = 7; i > 0; i--)
      m->nonzero[i] = mix(m->nonzero[i - 1], (uint64_t) c + 1);
    m->nonzero[0] = 0x77;
  }

  bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
  if (letter) {
    m->word_hash = mix(m->word_hash, (uint64_t) c + 1);
  } else if (m->word_hash != 0) {
    m->last_word_hash = m->word_hash;
    m->word_hash = 0;
  }

  if (c & 0x80) {
    m->token = mix(m->token, (uint64_t) c);
    /* no context tells more than four apart */
    if (m->token_length < 4)
      m->token_length++;
  } else {
    uint64_t token = mix(m->token, (uint64_t) c + 256);
    for (int i = 7; i > 0; i--)
      m->tokens[i] = mix(m->tokens[i - 1], token);
    m->tokens[0] = 0x99;
    m->token = 0;
    m->token_length = 0;
  }

  for (int j = 0; j < MATCHES; j++)
    match_update(m, &m->matches[j]);
  match_update(m, &m->spelling);

  int kind = m->kind;
  int phase = m->phase;
  m->word = phase == 0 ? (uint32_t) c : m->word | (uint32_t) c << (8 * phase);
  if (kind == K_OUT || kind >= K_COUNT || (!kind_is_bytes(kind) && phase == 3)) {
    for (int i = 7; i > 0; i--)
      m->words[i] = m->words[i - 1];
    m->words[0] = m->word;
    m->kind_words[kind][2] = m->kind_words[kind][1];
    m->kind_words[kind][1] = m->kind_words[kind][0];
    m->kind_words[kind][0] = m->word;
  }

  blob_parser* blob = &m->blob;
  bool was_active = blob->active;
  blob_byte(blob, c);
  if (blob->active)
    m->items.active = false;
  else if (!was_active)
    item_byte(&m->items, c);

  switch (blob->event) {
  case EV_WORD:
    learn_item(m, blob->event_token, blob->event_word, false);
    push_item(m, blob->event_token);
    if (blob->event_kind == K_REPS) {
      m->n_leaves = 0;
      m->n_shared = 0;
      m->leaf_at = 0;
      m->leaf_last = 0;
    } else if (blob->event_kind == K_REPIDX) {
      uint32_t shared = blob->event_word;
      if (blob->event_role) {
        if (blob->event_role == 2 && shared < m->n_shared &&
            (blob->event_constant == 0 || m->shared_leaf[shared] > m->leaf_at))
          m->leaf_at = m->shared_leaf[shared];
      } else if (shared < SHARED) {
        while (m->n_shared <= shared)
          m->shared_leaf[m->n_shared++] = m->n_leaves;
        m->shared_leaf[shared] = m->n_leaves;
        m->leaf_shared[m->n_leaves] = shared + 1;
      }
    }
    break;
  case EV_SYMREF:
    learn_item(m, blob->event_token, 0, true);
    push_item(m, blob->event_token);
    symbol_item(m, blob->event_token, blob->event_role);
    break;
  case EV_DEFSTART:
    m->definition = (uint32_t) m->n;
    if (m->predicted_name) {
      bool found;
      uint32_t* at = name_at(m->spellings, m->predicted_name, &found);
      uint32_t back = (uint32_t) m->n - *at;
      if (found && back >= 1 && back < RING_SIZE) {
        m->spelling.at = *at;
        m->spelling.length = 28;
        m->spelling.expected = m->ring[*at & RING_MASK];
        m->spelling.missed = false;
      } else {
        /* the name is not known yet, but this is where to look for one */
        *at = (uint32_t) m->n;
      }
    }
    break;
  case EV_DEF: {
    bool found;
    learn_item(m, blob->event_token, 0, true);
    *name_at(m->numbers, mix(blob->event_token, blob->blobs), &found) = blob->event_ref;
    uint32_t* at = name_at(m->spellings, blob->event_token, &found);
    if (!found)
      *at = m->definition;
    push_item(m, blob->event_token);
    symbol_item(m, blob->event_token, blob->event_role);
    break;
  }
  case EV_CHARS:
    push_item(m, blob->event_token);
    break;
  }

  if (blob->active) {
    m->kind = blob->kind;
    m->phase = kind_is_bytes(m->kind) ? 0 : blob->phase;
  } else if (m->items.active) {
    m->kind = K_COUNT + m->items.kind;
    m->phase = m->items.phase < 3 ? m->items.phase : 3;
  } else {
    m->kind = K_OUT;
    m->phase = 0;
  }

  /* a string is the same string whichever notation spells it */
  if (kind == K_CHARS || kind == K_COUNT + KQ_CHARS)
    m->string_hash = mix(m->string_hash, (uint64_t) c + 1);
  else
    m->string_hash = 0x2545F491;

  set_contexts(m);
}

/* ---- coding ---- */

/*
 * Code one bit from the slots in m->slots and the inputs past theirs,
 * which the caller has set. Each set of weights is chosen by a selector,
 * 'bit_index' is the bit's place in its byte, and the bit is returned.
 */
static int model_bit(
  rws_bc_model* m,
  coder* c,
  const int* selectors,
  const int* final_selectors,
  const int* apm_selectors,
  int bit_index,
  int bit
) {
  int* x = m->inputs;
  for (int k = 0; k < CONTEXTS; k++) {
    const slot* s = m->slots[k];
    uint32_t* map = &m->maps[((size_t) k * 8 + bit_index) * COUNT_CLASSES + slot_class(m, s)];
    m->slot_maps[k] = map;
    x[2 * k] = stretch(m, slot_chance(s));
    x[2 * k + 1] = stretch(m, map_chance(*map));
  }
  x[INPUTS - 1] = 256;

  int64_t sum = 0;
  for (int i = 0; i < INPUTS - 1; i++)
    sum += x[i];

  int32_t* weights[MIXERS];
  int logits[MIXERS + 1];
  int chances[MIXERS];
  int64_t logit_sum = 0;
  for (int j = 0; j < MIXERS; j++) {
    int32_t* w = m->weights[j] + ((size_t) selectors[j] * 8 + bit_index) * INPUTS;
    weights[j] = w;
    int64_t dot = sum * WEIGHT_START;
    for (int i = 0; i < INPUTS; i++)
      dot += (int64_t) w[i] * x[i];
    logits[j] = clamp_logit(shift_down(dot, WEIGHT_BITS));
    chances[j] = squash(m, logits[j]);
    logit_sum += logits[j];
  }
  logits[MIXERS] = 256;

  /* two sets add up the sums, each chosen its own way, and the result is
     halfway between theirs */
  int32_t* finals[FINALS];
  int final_chances[FINALS];
  int logit = 0;
  for (int f = 0; f < FINALS; f++) {
    int32_t* w = m->final_weights[f] + ((size_t) final_selectors[f] * 8 + bit_index) * (MIXERS + 1);
    finals[f] = w;
    int64_t dot = logit_sum * FINAL_START;
    for (int j = 0; j <= MIXERS; j++)
      dot += (int64_t) w[j] * logits[j];
    int summed = clamp_logit(shift_down(dot, WEIGHT_BITS));
    final_chances[f] = squash(m, summed);
    logit += summed;
  }
  logit /= FINALS;
  int mixed = squash(m, logit);

  /* each table corrects the result between the two entries nearest to
     its logit, and the corrections are averaged with it */
  int at = (logit + LOGIT_MAX) * 32;
  int low = at / LOGIT_SPAN;
  int weight = at % LOGIT_SPAN;
  uint16_t* entries[APMS];
  int64_t total = mixed;
  for (int a = 0; a < APMS; a++) {
    uint16_t* t = m->apms[a] + (size_t) apm_selectors[a] * 33 + low;
    entries[a] = t;
    int64_t below = t[0] ^ m->apm_start[low];
    int64_t above = t[1] ^ m->apm_start[low + 1];
    total += (below * (LOGIT_SPAN - weight) + above * weight) / LOGIT_SPAN;
  }
  int p = (int) (total / (APMS + 1));
  if (p < 1)
    p = 1;
  if (p > 65535)
    p = 65535;

  bit = code_bit(c, p, bit);

  /* each set of weights moves by its own error */
  for (int f = 0; f < FINALS; f++) {
    int64_t step = (int64_t) ((bit << 16) - final_chances[f]) * FINAL_RATE;
    for (int j = 0; j <= MIXERS; j++)
      finals[f][j] = clamp_weight(finals[f][j] + shift_down(logits[j] * step + (1 << 13), 14));
  }
  /* In 32 bits, which a compiler makes vector code of: the step has lost
     three bits that the product has no room for, and 2^31 is added before
     the shift and taken off after it so that no negative number is
     shifted. */
  for (int j = 0; j < MIXERS; j++) {
    int32_t* w = weights[j];
    int32_t step = (int32_t) shift_down((int64_t) ((bit << 16) - chances[j]) * MIXER_RATE, 3);
    for (int i = 0; i < INPUTS; i++) {
      int32_t change = (int32_t) (((uint32_t) (x[i] * step) + (1u << 10) + (1u << 31)) >> 11) - (1 << 20);
      int32_t moved = w[i] + change;
      if (moved > WEIGHT_MAX)
        moved = WEIGHT_MAX;
      if (moved < -WEIGHT_MAX)
        moved = -WEIGHT_MAX;
      w[i] = moved;
    }
  }

  for (int k = 0; k < CONTEXTS; k++) {
    map_update(m, m->slot_maps[k], bit, 1023);
    slot_update(m->slots[k], bit);
  }

  /* only the nearer entry moves */
  int target = bit ? 65535 : 0;
  int nearer = weight * 2 < LOGIT_SPAN ? 0 : 1;
  for (int a = 0; a < APMS; a++) {
    uint16_t* t = entries[a] + nearer;
    int start = m->apm_start[low + nearer];
    int value = *t ^ start;
    value += (int) shift_down(target - value, APM_RATE);
    *t = (uint16_t) (value ^ start);
  }
  return bit;
}

/* Code a byte, which is returned. */
static int model_byte(rws_bc_model* m, coder* c, int byte)
{
  int so_far = 1;
  int last = byte_back(m, 1);
  int last2 = byte_back(m, 2);
  int zeros = (int) (m->zero_run < 15 ? m->zero_run : 15);
  int phase = m->phase;
  int kind_phase = m->kind * 4 + phase;

  /* guesses at the word that its bytes so far have refuted */
  if (phase > 0)
    for (int i = 0; i < GUESSES; i++)
      if (m->guesses[i].valid && ((m->guesses[i].word ^ m->word) & (((uint32_t) 1 << (8 * phase)) - 1)) != 0)
        m->guesses[i].valid = false;
  if (m->selector > 1023)
    m->selector = 1023;

  for (int position = 0; position < 8; position++) {
    if ((position & 3) == 0)
      for (int k = 0; k < CONTEXTS; k++)
        m->found[k] = find_slots(m, mix(m->contexts[k], (uint64_t) (position ? so_far : 0x100)));
    int node = position < 4 ? so_far : (1 << (position - 4)) | (so_far & ((1 << (position - 4)) - 1));
    for (int k = 0; k < CONTEXTS; k++)
      m->slots[k] = m->found[k] + node;

    int* extra = m->inputs + 2 * CONTEXTS;
    int expected0 = -1;
    int bucket0 = 0;
    for (int j = 0; j < MATCHES; j++) {
      match_model* mm = &m->matches[j];
      int expected;
      *extra++ = match_predict(m, mm, so_far, position, &expected);
      int length = expected < 0 ? 0 : (int) (mm->length < 32 ? mm->length : 32);
      *extra++ = expected < 0 ? 0 : expected ? length * 32 : -length * 32;
      if (j == 0) {
        expected0 = expected;
        bucket0 = expected < 0 ? 0 : match_bucket(mm->length);
      }
    }
    int expected1 = -1;
    int bucket1 = 0;
    if (m->matches[1].map != NULL) {
      expected1 = (m->matches[1].expected >> (7 - position)) & 1;
      bucket1 = match_bucket(m->matches[1].length);
    }

    int spelled;
    *extra++ = match_predict(m, &m->spelling, so_far, position, &spelled);
    int guessed = spelled + 1;

    for (int i = 0; i < GUESSES; i++) {
      guess* g = &m->guesses[i];
      g->map = NULL;
      int logit = 0;
      if (g->valid) {
        int expected = (int) ((g->word >> (8 * phase)) & 255);
        if (((expected | 256) >> (8 - position)) == so_far) {
          int bit = (expected >> (7 - position)) & 1;
          g->map = &m->guess_maps[(((size_t) i * GUESS_CLASSES + g->source) * 8 + phase * 2 + (position > 0)) * 2 + bit];
          logit = stretch(m, map_chance(*g->map));
          if (i < 3)
            guessed += (i == 0 ? 3 : i == 1 ? 9 : 27) * (1 + bit);
        } else {
          g->valid = false;
        }
      }
      *extra++ = logit;
    }

    int selectors[MIXERS] = {
      0,
      bucket0 * 3 + (expected0 + 1),
      so_far,
      zeros * 32 + (bucket1 > 0) * 16 + (expected1 > 0) * 8 + position,
      last,
      kind_phase,
      guessed,
      m->selector
    };
    int apm_selectors[APMS] = {
      so_far | (last << 8),
      (int) (mix(mix(7, (uint64_t) last | (uint64_t) last2 << 8), (uint64_t) so_far) >> 48),
      bucket0 * 256 + so_far,
      kind_phase * 256 + so_far
    };
    int final_selectors[FINALS] = { kind_phase, selectors[3] };
    int bit = model_bit(m, c, selectors, final_selectors, apm_selectors, position, (byte >> (7 - position)) & 1);

    for (int j = 0; j < MATCHES; j++)
      if (m->matches[j].map != NULL)
        map_update(m, m->matches[j].map, bit, 1023);
    if (m->spelling.map != NULL)
      map_update(m, m->spelling.map, bit, 1023);
    for (int i = 0; i < GUESSES; i++)
      if (m->guesses[i].map != NULL)
        map_update(m, m->guesses[i].map, bit, 255);
    so_far = so_far * 2 + bit;
  }
  return so_far & 255;
}

/* ---- the interface ---- */

void rws_bc_free(rws_bc_model* m)
{
  if (m == NULL)
    return;

  free(m->buckets);
  free(m->maps);
  for (int j = 0; j < MIXERS; j++)
    free(m->weights[j]);
  for (int f = 0; f < FINALS; f++)
    free(m->final_weights[f]);
  for (int a = 0; a < APMS; a++)
    free(m->apms[a]);
  free(m->ring);
  for (int j = 0; j < MATCHES; j++)
    free(m->matches[j].table);
  free(m->blob.stack);
  free(m->blob.code);
  free(m->blob.code_role);
  free(m->blob.code_op);
  free(m->blob.ref_name);
  for (int j = 0; j < ITEM_TABLES; j++)
    free(m->followers[j]);
  free(m->leaves);
  free(m->leaf_shared);
  free(m->shared_leaf);
  free(m->numbers);
  free(m->spellings);
  free(m->guess_maps);
  free(m);
}

rws_bc_model* rws_bc_create(void)
{
  rws_bc_model* m = calloc(1, sizeof(rws_bc_model));
  if (m == NULL)
    return NULL;

  /* Zeros are a table that has learned nothing, for all but the small
     ones below: making a model takes no pass over 100 MiB. */
  bool ok = true;
#define ALLOCATE(target, count, size) ok = ((target) = calloc((count), (size))) != NULL && ok
  ALLOCATE(m->buckets, (size_t) 1 << SLOT_BITS, sizeof(bucket));
  ALLOCATE(m->maps, (size_t) CONTEXTS * 8 * COUNT_CLASSES, sizeof(uint32_t));
  for (int j = 0; j < MIXERS; j++)
    ALLOCATE(m->weights[j], (size_t) mixer_sets[j] * 8 * INPUTS, sizeof(int32_t));
  for (int f = 0; f < FINALS; f++)
    ALLOCATE(m->final_weights[f], (size_t) final_sets[f] * 8 * (MIXERS + 1), sizeof(int32_t));
  for (int a = 0; a < APMS; a++)
    ALLOCATE(m->apms[a], (size_t) apm_sets[a] * 33, sizeof(uint16_t));
  ALLOCATE(m->ring, RING_SIZE, 1);
  for (int j = 0; j < MATCHES; j++)
    ALLOCATE(m->matches[j].table, (size_t) 1 << MATCH_BITS, sizeof(uint32_t));
  ALLOCATE(m->blob.stack, BLOB_STACK + 1, sizeof(blob_frame));
  ALLOCATE(m->blob.code, BLOB_CODE, sizeof(uint32_t));
  ALLOCATE(m->blob.code_role, BLOB_CODE, 1);
  ALLOCATE(m->blob.code_op, BLOB_CODE, 1);
  ALLOCATE(m->blob.ref_name, BLOB_REFS, sizeof(uint64_t));
  for (int j = 0; j < ITEM_TABLES; j++)
    ALLOCATE(m->followers[j], (size_t) 1 << ITEM_BITS, sizeof(item_entry));
  ALLOCATE(m->leaves, LEAVES, sizeof(uint64_t));
  ALLOCATE(m->leaf_shared, LEAVES, sizeof(uint32_t));
  ALLOCATE(m->shared_leaf, SHARED, sizeof(uint32_t));
  ALLOCATE(m->numbers, (size_t) 1 << NAME_BITS, sizeof(name_entry));
  ALLOCATE(m->spellings, (size_t) 1 << NAME_BITS, sizeof(name_entry));
  ALLOCATE(m->guess_maps, (size_t) GUESSES * GUESS_CLASSES * 8 * 2, sizeof(uint32_t));
#undef ALLOCATE
  if (!ok) {
    rws_bc_free(m);
    return NULL;
  }

  init_tables(m);
  for (size_t i = 0; i < (size_t) CONTEXTS * 8 * COUNT_CLASSES; i++)
    m->maps[i] = MAP_START;
  for (size_t i = 0; i < (size_t) GUESSES * GUESS_CLASSES * 8 * 2; i++)
    m->guess_maps[i] = MAP_START;
  static const unsigned least[MATCHES] = { 4, 16, 32 };
  for (int j = 0; j < MATCHES; j++)
    match_init(&m->matches[j], least[j]);
  match_init(&m->spelling, 0);
  m->repeat_map = (uint32_t) 65000 << 16;
  set_contexts(m);
  return m;
}

/*
 * Inside a long repeat a byte is one decision, whether it is the byte that
 * the repeat goes on with, and the model of bits is neither asked nor
 * taught: a vector of a hundred thousand references to one string costs a
 * few bytes and little time. Only the byte that ends the repeat is coded
 * bit by bit, after the decision that it is another.
 */
#define REPEAT_MIN 1024

static void code_bytes(rws_bc_model* m, coder* c, const uint8_t* in, uint8_t* out, size_t n)
{
  match_model* longest = &m->matches[MATCHES - 1];
  for (size_t i = 0; i < n; i++) {
    int byte = in != NULL ? in[i] : 0;
    bool repeated = false;
    if (longest->length >= REPEAT_MIN) {
      int p = map_chance(m->repeat_map);
      if (p < 1)
        p = 1;
      repeated = code_bit(c, p, byte == longest->expected);
      map_update(m, &m->repeat_map, repeated, 1023);
      if (repeated) {
        byte = longest->expected;
      } else {
        /* what predicted the byte that it is not has nothing to say */
        for (int j = 0; j < MATCHES; j++)
          if (m->matches[j].expected == longest->expected)
            m->matches[j].missed = true;
      }
    }
    if (!repeated)
      byte = model_byte(m, c, byte);

    if (out != NULL)
      out[i] = (uint8_t) byte;
    take_byte(m, byte);
  }
}

void rws_bc_seed(rws_bc_model* m, const uint8_t* bytes, size_t n)
{
  for (size_t i = 0; i < n; i++) {
    m->ring[(uint32_t) m->n & RING_MASK] = bytes[i];
    m->n++;
    for (int j = 0; j < MATCHES; j++)
      match_update(m, &m->matches[j]);
  }
}

size_t rws_bc_encode(
  rws_bc_model* m,
  unsigned kind,
  const uint8_t* data,
  size_t n,
  uint8_t* dest,
  size_t capacity
) {
  (void) kind;
  coder c = encoder(dest, capacity);
  code_bytes(m, &c, data, NULL, n);
  return finish(&c);
}

bool rws_bc_decode(
  rws_bc_model* m,
  unsigned kind,
  const uint8_t* data,
  size_t size,
  uint8_t* dest,
  size_t n
) {
  (void) kind;
  /* as finish() leaves it */
  if (size == 0 || (size > 1 && data[size - 1] == 0))
    return false;

  coder c = decoder(data, size);
  /* an encoder's number is within the range that it starts from */
  if (c.code >= c.range)
    return false;
  code_bytes(m, &c, NULL, dest, n);

  /* an encoder writes no byte that its decoder does not read */
  return c.taken >= size;
}

void rws_bc_learn(rws_bc_model* m, unsigned kind, const uint8_t* data, size_t n)
{
  (void) kind;
  coder c = learner();
  code_bytes(m, &c, data, NULL, n);
}
