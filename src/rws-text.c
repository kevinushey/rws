#include <stdlib.h>

#include "rws-internal.h"

/*
 * The text that a writer has written, for compact mode to match the next
 * block of it against: see tools/text-prefixes.md. A reader keeps the same
 * bytes with rws_keep_prefix().
 */

/* Follow the text with a block, which rws_match_text() can then compress. */
void rws_keep_text(rws_text_history* text, const uint8_t* data, size_t n)
{
  RWS_BOUND(text->size <= text->end);
  if (text->bytes == NULL) {
    text->bytes = malloc(RWS_TEXT_HISTORY_SIZE);
    if (text->bytes == NULL)
      rws_no_memory("rws: cannot allocate text prefix");
  }

  if (text->end + n > RWS_TEXT_HISTORY_SIZE) {
    size_t distance = text->end - text->size;
    memmove(text->bytes, text->bytes + distance, text->size);
    rws_zstd_matcher_move(text->matcher, distance);
    text->marked = text->marked > distance ? text->marked - distance : 0;
    text->end = text->size;
  }

  memcpy(text->bytes + text->end, data, n);
  text->end += n;
  text->size += n;
  if (text->size > RWS_PREFIX_SIZE)
    text->size = RWS_PREFIX_SIZE;

  text->passed += n;
}

#define MARK_SIZE 16
#define MARK_BITS 17

static uint64_t hash_mark(const uint8_t* bytes)
{
  uint64_t words[2];
  memcpy(words, bytes, MARK_SIZE);
  uint64_t hash = (words[0] ^ (words[1] >> 29)) * 0x9e3779b97f4a7c15u;
  return (hash ^ (hash >> 32) ^ words[1]) * 0xc2b2ae3d27d4eb4fu;
}

/*
 * Whether some of the last 'n' bytes of the text are in the 'length' before
 * them. Every 16th place of the text is marked with a hash of the 16 bytes
 * there, so a repeat of 31 bytes has a mark in it. Look for one at 16
 * places in a row, which would not miss it, in 64 parts of the block. Text
 * from further back can leave a mark too, which costs a trial at most.
 */
RWS_REQUIRES(n >= 2 * MARK_SIZE && n <= text->end && length <= text->end - n)
static bool repeats_text(rws_text_history* text, size_t length, size_t n)
{
  if (text->marks == NULL) {
    text->marks = calloc((size_t) 1 << MARK_BITS, sizeof(uint32_t));
    if (text->marks == NULL)
      return true;
  }

  const uint8_t* block = text->bytes + (text->end - n);
  size_t start = text->end - n - length;
  if (text->marked < start)
    text->marked = start;
  for (; text->marked + MARK_SIZE <= text->end - n; text->marked += MARK_SIZE) {
    uint64_t hash = hash_mark(text->bytes + text->marked);
    text->marks[hash >> (64 - MARK_BITS)] = (uint32_t) hash;
  }

  size_t step = (n - 2 * MARK_SIZE) / 63;
  for (size_t i = 0; i < 64; i++) {
    for (size_t j = 0; j < MARK_SIZE; j++) {
      uint64_t hash = hash_mark(block + i * step + j);
      if (text->marks[hash >> (64 - MARK_BITS)] == (uint32_t) hash)
        return true;
    }
  }
  return false;
}

/* If a prefix won the last comparison, that says nothing of the next block.
   It was not what the last block was written with, or cannot be a prefix of
   the next. */
void rws_forget_win(rws_text_history* text)
{
  if (text->losses == 0)
    text->compared = 0;
}

/* Nothing written so far can be a prefix of what follows. */
void rws_end_text(rws_text_history* text)
{
  text->size = 0;
  rws_forget_win(text);
}

/* How many blocks of its own size a comparison speaks for, itself among them.
   Each loss in a row doubles them, up to this many times. A trial of a
   prefix first has to take in the text since the last, at most
   RWS_PREFIX_SIZE of it, so only those further apart than that save any of
   the work. */
#define TEXT_TRIAL_INTERVAL 8u
#define TEXT_TRIAL_DOUBLINGS 3u

/* Whether the last comparison speaks for the last block of the text. */
static bool in_reach(const rws_text_history* text)
{
  unsigned doublings = text->losses > 0 ? text->losses - 1 : 0;
  if (doublings > TEXT_TRIAL_DOUBLINGS)
    doublings = TEXT_TRIAL_DOUBLINGS;

  /* Full blocks differ by a few bytes. Half of one makes no difference. */
  size_t reach = text->compared * (TEXT_TRIAL_INTERVAL << doublings) - text->compared / 2;
  return text->compared != 0 && text->passed < reach;
}

/*
 * Whether to start with a prefix on the last block of the text. Text that a
 * prefix helps with tends to go on, and the frames without one, which took a
 * third as long as the prefix itself, then come to nothing.
 */
bool rws_text_goes_on(const rws_text_history* text)
{
  return text->losses == 0 && in_reach(text);
}

/* Whether that made as much of the block, which it takes 'size' bytes for,
   as of the last one that was compared. */
bool rws_text_matches_as_before(const rws_text_history* text, size_t n, size_t size)
{
  uint64_t expected = (uint64_t) text->compared_size * n;
  return size < n && (uint64_t) size * text->compared <= expected + expected / 16;
}

/*
 * Whether to try a prefix on the last block of the text, whose ordinary
 * encoding takes 'ordinary' bytes. Strings with nothing in common, such as
 * random keys, lose every trial, and searching the text before them took
 * several times as long as the rest of the save. So a block that comes soon
 * after one that lost is passed over, if it compresses as that one did and
 * repeats nothing.
 */
bool rws_text_may_match(rws_text_history* text, size_t length, size_t n, size_t ordinary)
{
  if (text->losses == 0 || !in_reach(text))
    return true;

  uint64_t size = (uint64_t) ordinary * text->compared;
  uint64_t expected = (uint64_t) text->compared_size * n;
  uint64_t difference = size > expected ? size - expected : expected - size;
  return difference > expected / 16 || repeats_text(text, length, n);
}

/* What came of a block of 'n' bytes that was encoded with a prefix and
   without. 'size' is that of its prefix encoding if that won, or else of its
   ordinary one. */
void rws_text_compared(rws_text_history* text, size_t n, size_t size, bool won)
{
  text->losses = won ? 0 : text->losses + 1;
  text->passed = 0;
  text->compared = n;
  text->compared_size = size;
}

/* Compress the last 'n' bytes of the text against the 'length' before
   them. Returns zero if there is no memory to do so, as other trials do. */
size_t rws_match_text(rws_text_history* text, size_t length, size_t n, uint8_t* dest, size_t capacity)
{
  if (text->matcher == NULL)
    text->matcher = rws_zstd_matcher_create();
  if (text->matcher == NULL)
    return 0;
  return rws_zstd_match(text->matcher, text->bytes + (text->end - n - length), length, n, dest, capacity);
}

void rws_free_text(rws_text_history* text)
{
  free(text->bytes);
  free(text->marks);
  rws_zstd_matcher_free(text->matcher);
}
