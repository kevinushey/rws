#ifndef RWS_TABLECODEC_H
#define RWS_TABLECODEC_H

/*
 * The coder of the columns of a table, for experimental mode: rws-experimental.c
 * gives it the columns that a writer would otherwise write one by one, and
 * a reader the bytes it made of them.
 *
 * It includes no R headers and calls nothing of R. What a reader computes
 * from the bytes has to come out the same on every platform, so decoding
 * uses integers only: no floating point, no libm, nothing that depends on
 * the width of int or long or on how a compiler rounds.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RWS_TC_MISSING INT64_MIN

typedef struct rws_tc_column {
  int64_t* values; /* one for each row, RWS_TC_MISSING for a missing one */
  int64_t labels;  /* above zero: the values are codes from 0 to labels - 1; zero: they are numbers */
} rws_tc_column;

/*
 * What the coder asks of its caller. All of its memory comes from
 * 'allocate', and belongs to the caller: 'poll' need not return, when
 * there is an interrupt, and the caller then frees whatever the coder has.
 * So the coder holds nothing else that has to be let go of: no memory of
 * its own, no file, no lock.
 *
 * 'allocate' returns memory aligned as malloc() aligns, holding nothing
 * in particular, or NULL if there is none: the coder then returns false.
 * A reader's does not return in that case. What 'release' is not given
 * back is freed when the call ends.
 *
 * 'poll' is to be called every few thousand rows of each pass: it costs a
 * writer next to nothing, and a reader counts the calls.
 */
typedef struct rws_tc_host {
  void* self;
  void* (*allocate)(void* self, size_t bytes);
  void (*release)(void* self, void* memory);
  void (*poll)(void* self);
} rws_tc_host;

/* Bytes that grow at the end, in memory of the host's. */
typedef struct rws_tc_output {
  uint8_t* bytes;
  size_t size;
  size_t capacity;
} rws_tc_output;

/* Make room for 'n' more bytes. Returns false if there is no memory. */
bool rws_tc_reserve(const rws_tc_host* host, rws_tc_output* out, size_t n);

/*
 * Append what 'ncol' columns of 'nrow' rows are coded as to 'out', which
 * starts empty. Returns false to decline: the columns are then written as
 * they would be without the coder, and 'out' holds nothing of use.
 *
 * Planning takes minutes for a table of some hundred thousand rows. A
 * table that would take more than half an hour or so is declined, some by
 * their shape before any work and the others once that much is done: see
 * shape_is_planned() and plan_work_limit(). What is returned has been
 * decoded and compared with the columns.
 */
bool rws_tc_encode(
  const rws_tc_host* host,
  const rws_tc_column* columns,
  size_t ncol,
  size_t nrow,
  rws_tc_output* out
);

/* Whether rws_tc_encode() plans a table of this shape at all. Where it
   does not, a caller can spare itself what it would do before asking. */
bool rws_tc_plans(size_t ncol, size_t nrow);

/*
 * Fill the values of 'ncol' columns of 'nrow' rows from the 'size' bytes
 * that rws_tc_encode() made of them. The caller has allocated the values
 * and set the labels. Returns false if the bytes are not what the encoder
 * makes for such columns. Whatever the bytes are, it reads none but
 * those, writes nothing but the values and its own memory, and ends.
 *
 * The shape bounds the memory and the time, and the bytes do not: no more
 * than nrow * (32 * ncol + 2,400) bytes and 800 MiB are allocated, and
 * far less for what an encoder makes. See decode_table().
 *
 * The caller checks that the codes of a column with labels are within
 * them, so the decoder need not.
 */
bool rws_tc_decode(
  const rws_tc_host* host,
  const uint8_t* bytes,
  size_t size,
  rws_tc_column* columns,
  size_t ncol,
  size_t nrow
);

/*
 * For tests: what rws_tc_encode() and rws_tc_decode() may compute, in the
 * units of their limits, where that is less than the limit a call has
 * anyway; zero for no such bound. A test can make a table take too long
 * with these, and nothing can give one more time. 'before' gets the two
 * as they were.
 */
void rws_tc_test_work(uint64_t plan, uint64_t decode, uint64_t before[2]);

#endif /* RWS_TABLECODEC_H */
