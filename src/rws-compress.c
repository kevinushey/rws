#include <stdlib.h>

#include "rws-internal.h"

/*
 * The size of a whole block of 'n' bytes written this way. The headers
 * differ by up to some tens of bytes, which is what decides it for a block
 * of a few elements.
 */
static size_t block_size(size_t n, const rws_encoding* chosen, const rws_packing* packing)
{
  uint8_t header[RWS_BLOCK_HEADER_MAX];
  return rws_encode_block_header(header, n, chosen, packing) + chosen->size;
}

/* Make 'candidate' the way to write a block of 'n' bytes if it is the smaller. */
static void consider(rws_encoding* best, const rws_encoding* candidate, size_t n, const rws_packing* packing)
{
  if (block_size(n, candidate, packing) < block_size(n, best, packing))
    *best = *candidate;
}

/* The best encoding and its header stay together even when another
   trial reuses the original packing scratch. */
typedef struct block_search {
  rws_writer* writer;
  size_t n RWS_FIXED RWS_AT_MOST(RWS_BLOCK_SIZE);
  const uint8_t* data RWS_HAS(n);
  unsigned width RWS_FIXED;
  struct block_trial* trial;
  rws_diagnostics* stats;
  rws_encoding best;
  uint8_t header[RWS_BLOCK_HEADER_MAX];
  size_t length RWS_AT_MOST(RWS_BLOCK_HEADER_MAX);
  const rws_packing* plan;
  rws_packing alternative;
  bool have_alternative;
  bool grid_patches;
  size_t without_lattice; /* the best size but for a float32 lattice: 0 if none is used, or if it is not counted */
} block_search;

static size_t best_size(const block_search* search)
{
  return search->length + search->best.size;
}

static void choose_block(block_search* search, rws_encoding best, const rws_packing* packing)
{
  search->best = best;
  search->length = rws_encode_block_header(search->header, search->n, &best, packing);
}

/* A trial may need both a block and a frame. Keep the winner intact
   and use the middle buffer only for the one that needs it. */
RWS_RETURNS(RWS_BLOCK_SIZE)
static uint8_t* spare_block(const rws_block_workspace* space, const rws_encoding* best)
{
  return best->data == space->first ? space->second : space->first;
}

RWS_RETURNS(RWS_BLOCK_SIZE)
static uint8_t* candidate_buffer(const block_search* search)
{
  const rws_block_workspace* space = &search->writer->workspace;
  return search->best.data == space->second ? space->third : space->second;
}

typedef struct trial_buffers {
  uint8_t* block RWS_HAS(RWS_BLOCK_SIZE);
  uint8_t* frame RWS_HAS(RWS_BLOCK_SIZE);
} trial_buffers;

static trial_buffers spare_buffers(const block_search* search)
{
  const rws_block_workspace* space = &search->writer->workspace;
  uint8_t* block = spare_block(space, &search->best);
  uint8_t* frame = search->best.data == space->third ? space->second : space->third;
  return (trial_buffers) { block, frame };
}

/* One block in this many is tried every way, however the others did. */
#define RWS_TRIAL_INTERVAL 8

/* The most planes that a block has, which is the bytes of a double. */
#define RWS_MAX_PLANES 8

/*
 * The planes that did not compress in the last block of a payload that had
 * every one of its planes compressed. Zstandard finds out that a plane is
 * noise by looking through all of it, and then leaves it as it was, in a
 * frame that holds the bytes as they are. The same plane of the next block
 * is mostly noise again, and finding that out again is most of the time
 * that such a block takes.
 */
typedef struct plane_trial {
  const uint8_t* data RWS_ADDRESS_ONLY; /* the block, which is where it was */
  unsigned raw;        /* a bit for each plane that did not compress */
} plane_trial;

/* a trial is for full blocks, whose planes are of 4 or 8 to a block; see
   process_block() */
typedef char rws_plane_fits_a_raw_frame[
  RWS_BLOCK_SIZE / 8 >= RWS_ZSTD_RAW_FRAME_MIN_SIZE && RWS_BLOCK_SIZE / 4 <= RWS_ZSTD_RAW_FRAME_MAX_SIZE ? 1 : -1
];

/*
 * The planes of a block that are written as they are without a look at
 * them, a bit for each: those that have, on either side, a plane that did
 * not compress in the trial, and that did not compress there themselves.
 * None, if the trial is not one of the RWS_TRIAL_INTERVAL - 1 blocks ahead
 * of this one.
 *
 * The planes that do not compress are next to each other: the low bytes of
 * doubles with nothing to find in them, or the ones in the middle where
 * the lowest are all zero. What changes from block to block is where they
 * start and end. So the first and the last of them are still compressed,
 * and say whether the ones between them are still noise.
 */
static unsigned planes_between(const plane_trial* trial, const uint8_t* data)
{
  if (trial == NULL || trial->raw == 0)
    return 0;

  if ((size_t) (data - trial->data) >= RWS_TRIAL_INTERVAL * RWS_BLOCK_SIZE)
    return 0;

  return trial->raw & trial->raw << 1 & trial->raw >> 1;
}

/* On shorter blocks compact mode always tries both extra frames. */
#define RWS_FRAME_SAMPLE_MIN ((size_t) 65536)

/* A single frame can refer back to another plane. Look for matching
   runs at the same position in two planes, including partway through
   the block. Called only for large blocks of doubles. */
static bool matching_planes(const uint8_t* source, size_t plane)
{
  for (size_t i = 0; i < 16; i++) {
    const uint8_t* at = source + i * (plane - 4) / 15;
    for (unsigned a = 0; a < 8; a++)
      for (unsigned b = a + 1; b < 8; b++)
        if (memcmp(at + a * plane, at + b * plane, 4) == 0)
          return true;
  }
  return false;
}

/*
 * Compress 'n' bytes that are 'planes' parts of equal size into 'dest', and
 * return the size, or zero if that cannot be done. 'dest' and 'spare' each
 * have room for 'bound' bytes.
 *
 * The planes of shuffled elements have little in common. Those of the low
 * bytes of doubles are often noise, and those of their exponents are not.
 * Compressed as one frame, they are all coded with a table that fits none
 * of them, and a reader decodes the noise at the same cost as the rest. So
 * each plane is a frame of its own: Zstandard copies one that does not
 * compress, both ways, and fits its tables to one that does. A reader need
 * not know, because it decodes however many frames a block holds.
 *
 * A frame costs some tens of bytes, and planes that all compress well do
 * have something in common. Where the frames come to very little, the
 * planes are compressed as one frame as well, which is quick for data of
 * that kind, and the smaller of the two is kept.
 *
 * 'data' is the block that the bytes were shuffled from, and 'trial' what
 * the full blocks of its payload hand on to each other about their planes,
 * or NULL for any other block. A plane that planes_between() names is
 * written as the frame that Zstandard would make of it if it is still
 * noise, and is not compressed. Whether it is still noise is taken from
 * the planes on either side of it, which are compressed first. If one of
 * those has come to compress, the block is not like the block of the
 * trial, and every plane of it is compressed. Such a block is the trial
 * for those after it, as is any other that had every plane compressed.
 *
 * So a plane is written larger than it need be where it has come to
 * compress while the first and the last of the planes that did not are
 * still noise, until the next block that has every plane compressed.
 */
RWS_TAKES(dest, bound) RWS_TAKES(spare, bound) RWS_RETURNS_AT_MOST(bound)
RWS_REQUIRES(planes > 0 && planes <= RWS_MAX_PLANES)
static size_t compress_planes(
  rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* source,
  size_t n,
  unsigned planes,
  uint8_t* dest,
  uint8_t* spare,
  size_t bound,
  const uint8_t* data,
  plane_trial* trial,
  size_t budget
) {
  size_t plane = n / planes;
  if (planes == 1 || (w->policy.mode != RWS_COMPACT && plane < RWS_PLANE_MIN_SIZE))
    return rws_zstd_compress(w->workspace.encoder, source, n, dest, bound);

  unsigned between = planes_between(trial, data);
  unsigned around = (between << 1 | between >> 1) & ~between;

  /* The planes around go into 'spare', one frame after another, and are
     copied from there when their turn comes: where they go is not known
     until the planes ahead of them have been written. */
  size_t frames[RWS_MAX_PLANES] = { 0 };
  size_t held = 0;
  for (unsigned k = 0; k < planes; k++) {
    if ((around & 1u << k) == 0)
      continue;

    RWS_BOUND(held <= bound);
    frames[k] = rws_zstd_compress(w->workspace.encoder, source + k * plane, plane, spare + held, bound - held);
    if (frames[k] == 0)
      return 0;

    if (frames[k] < plane)
      between = 0;
    held += frames[k];
  }

  /* frames that do not fit are larger than the block, and so of no use */
  size_t size = 0;
  size_t taken = 0;
  unsigned raw = 0;
  for (unsigned k = 0; k < planes; k++) {
    RWS_BOUND(size <= bound);
    RWS_BOUND(taken <= size);
    size_t room = bound - size;
    const uint8_t* from = source + k * plane;
    uint8_t* to = dest + size;

    size_t frame;
    if (between & 1u << k) {
      frame = rws_zstd_raw_frame(from, plane, to, room);
    } else if (around & 1u << k) {
      if (frames[k] > room)
        return 0;
      frame = frames[k];
      memcpy(to, spare + taken, frame);
      taken += frame;
    } else {
      frame = rws_zstd_compress(w->workspace.encoder, from, plane, to, room);
    }

    if (frame == 0)
      return 0;

    if (frame >= plane)
      raw |= 1u << k;
    RWS_BOUND(frame <= room);
    size += frame;

    /* Below the threshold we still need to try a single frame. Never
       pass a partial set of raw planes on to the next block. */
    if (size >= budget && size >= planes * RWS_PLANE_MIN_SIZE && k + 1 < planes) {
      if (trial != NULL && between == 0)
        trial->raw = 0;
      if (stats != NULL)
        stats->values[RWS_STAT_shuffle_stopped]++;
      return 0;
    }
  }

  RWS_BOUND(size <= bound);
  if (trial != NULL && between == 0) {
    trial->data = data;
    trial->raw = raw;
  }

  if (size >= planes * RWS_PLANE_MIN_SIZE) {
    if (w->policy.mode != RWS_COMPACT)
      return size;

    /* When the separate frames save at most a plane, even a match
       at different positions can be worth more than all those savings. */
    if (planes == 8 && n >= RWS_FRAME_SAMPLE_MIN && size < 7 * plane && !matching_planes(source, plane))
      return size;
  }

  if (stats != NULL && planes == 8)
    stats->whole_trials++;
  size_t whole = rws_zstd_compress(w->workspace.encoder, source, n, spare, rws_trial_room(size, bound));
  if (whole == 0 || whole >= size)
    return size;

  memcpy(dest, spare, whole);
  return whole;
}

/*
 * Whether a block holds one element over and over, bit for bit: zero is not
 * negative zero here, and one NaN is not another.
 *
 * Such a block packs into its header, with no bits to an element, and the
 * ways of writing a block that are tried otherwise would come to the same
 * after shuffling and compressing all of it. A block that only starts out
 * like this costs the comparison up to the element that differs.
 *
 * A short block is left to be tried every way: a header that describes one
 * element can be longer than a few elements written as they are.
 */
static bool is_constant(const uint8_t* data, size_t n, unsigned width)
{
  if (!rws_is_element_width(width) || n < RWS_FILTER_MIN_SIZE)
    return false;

  /* each element against the one after it */
  return memcmp(data, data + width, n - width) == 0;
}

/*
 * What packing came to on the last full block of a payload that was
 * packed, for the blocks after it to be held against if shuffling won
 * there. See may_lose_like_before().
 */
typedef struct pack_loss {
  const uint8_t* data RWS_ADDRESS_ONLY; /* the block, which is where it was */
  size_t size;         /* of the packed elements, compressed if that was smaller */
  size_t probe;        /* zero unless shuffling won by far; see probe_packed() */
  bool final;          /* no full block follows the one being written; see put() */
} pack_loss;

/*
 * What the last block of a payload that was tried every way came to. The
 * blocks of one vector are mostly alike. Where packing won, the blocks
 * that follow are only packed: compressing a block as it is takes longer
 * than packing it, and would mostly lose again. Where compressing repeated
 * doubles without shuffling won, similar blocks can skip shuffling.
 */
typedef struct block_trial {
  const uint8_t* data RWS_HAS(RWS_BLOCK_SIZE); /* the block, which is where it was */
  bool packed;         /* packing came out smallest */
  bool plain;          /* repeated doubles compressed best without shuffling */
  unsigned codec;      /* what the packed elements were then given to */
  size_t packed_size;  /* of the packed elements, before that */
  size_t size;         /* of the block as it was written, header and all */
  size_t probe;        /* zero until a block needs it; see probe_block() */
  unsigned age;        /* the blocks since, counted until the trial expires */
  pack_loss lost;      /* kept from one trial to the next */
  plane_trial planes;  /* kept from one trial to the next; see compress_planes() */
} block_trial;

/* Stop counting as soon as the next block needs a new trial. Otherwise
   a run of constant blocks can wrap the age used by probe_doubles(). */
static bool recent_trial(const block_trial* trial)
{
  return trial != NULL && trial->age < RWS_TRIAL_INTERVAL - 1;
}

/* A zero size declines an optional filter. A tie keeps the earlier
   encoding. Pass the previous trial only if a win invalidates it. */
static void consider_filter(
  block_search* search,
  const uint8_t* data,
  size_t size,
  unsigned filter,
  block_trial* trial
) {
  if (size == 0)
    return;

  rws_encoding candidate = { data, size, RWS_CODEC_STORED, filter };
  uint8_t header[RWS_BLOCK_HEADER_MAX];
  size_t length = rws_encode_block_header(header, search->n, &candidate, NULL);
  if (length + size >= best_size(search))
    return;

  search->best = candidate;
  memcpy(search->header, header, length);
  search->length = length;
  if (trial != NULL)
    *trial = (block_trial) { 0 };
}

/* A block is like the block of a trial while what is measured of it is
   within a quarter of the same for that block: the most that may be, for
   'size' there. */
static size_t trial_limit(size_t size)
{
  return size + size / 4;
}

/* This much of a block stands for all of it in probe_block(). */
#define RWS_PROBE_SIZE ((size_t) 4096)

/* a trial is for full blocks; see process_block() */
typedef char rws_block_holds_a_probe[RWS_PROBE_SIZE <= RWS_BLOCK_SIZE ? 1 : -1];

/*
 * What the start of a block of elements compresses to as it is, or zero if
 * that cannot be found out.
 *
 * This is for telling whether a block that is only packed would be far
 * smaller compressed as it is, without doing that to all of it, which is
 * the time that only packing it saves. It says little about what the whole
 * block would come to. Next to the same for the block of a trial, which
 * packing won, it does say whether the values have since come to be in
 * runs or in order: they then compress far better than those did, and can
 * pack into the very same bits.
 */
RWS_TAKES(data, RWS_PROBE_SIZE)
static size_t probe_block(rws_writer* w, const uint8_t* data, unsigned width)
{
  uint8_t shuffled[RWS_PROBE_SIZE];
  uint8_t compressed[2 * RWS_PROBE_SIZE];

  rws_shuffle(data, shuffled, RWS_PROBE_SIZE, width);
  return rws_zstd_compress(w->workspace.encoder, shuffled, RWS_PROBE_SIZE, compressed, sizeof(compressed));
}

/*
 * Whether a block still looks like the block of a trial that packing won,
 * before any of it is packed: its elements take no more bits to speak of,
 * which the plan says, and its start does not compress much better than
 * the start of that one did.
 *
 * The block of the trial is probed here, by the first block that gets this
 * far, and not when it is written: many a vector is a single block, which
 * nothing follows.
 */
RWS_TAKES(data, RWS_PROBE_SIZE)
static bool packs_like_trial(
  rws_writer* w,
  block_trial* trial,
  const uint8_t* data,
  unsigned width,
  size_t packed_size
) {
  if (packed_size > trial_limit(trial->packed_size))
    return false;

  if (trial->probe == 0)
    trial->probe = probe_block(w, trial->data, width);

  return trial_limit(probe_block(w, data, width)) >= trial->probe;
}

/*
 * Whether a block that was only packed came out as the block of the trial
 * did: packed, with the packed elements compressed or left as they are as
 * they were then, and not much larger. A block that did not is no longer
 * like that one, and there is no telling which way is smallest for it.
 */
static bool packed_like_trial(const block_trial* trial, const rws_encoding* found, size_t size)
{
  return rws_is_pack_filter(found->filter) && found->codec == trial->codec && size <= trial_limit(trial->size);
}

/* a sample is of a full block, which a trial is for; see probe_packed() */
#define RWS_SAMPLE_STEP (RWS_BLOCK_SIZE / RWS_PROBE_SIZE)

/*
 * What a sample of a full block of elements compresses to once it is
 * packed, or zero if that cannot be found out.
 *
 * This is to packing what probe_block() is to shuffling: it tells whether
 * the bits that a block packs into would compress far better than those of
 * another block did, without packing and compressing all of it. Values that
 * are few and far apart do, where sorted ones do not, and both can take the
 * same bits and shuffle into as much.
 *
 * The sample is of elements at even steps through the block, and not its
 * start: the first of many sorted values are a few values too. And it is
 * packed into whole bytes, whatever bits the plan gives an element. Few
 * values make for few bytes then, which shows in a sample; across bytes
 * they make for strings that only come around again in a whole block.
 */
RWS_TAKES(data, RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
static size_t probe_packed(
  rws_writer* w,
  const uint8_t* data,
  unsigned width,
  const rws_packing* packing
) {
  uint8_t sample[RWS_PROBE_SIZE];
  int64_t wholes[RWS_PROBE_SIZE / sizeof(double)];

  /* an element packs into no more than its own bytes */
  uint8_t packed[RWS_PROBE_SIZE];
  uint8_t compressed[2 * RWS_PROBE_SIZE];

  size_t count = RWS_PROBE_SIZE / width;
  for (size_t i = 0; i < count; i++)
    memcpy(sample + i * width, data + i * RWS_SAMPLE_STEP * width, width);

  /* the plan left a number for each double, and nothing for integers */
  if (width == sizeof(double)) {
    for (size_t i = 0; i < count; i++)
      wholes[i] = w->workspace.wholes[i * RWS_SAMPLE_STEP];
  }

  rws_packing bytewise = *packing;
  bytewise.bits = (uint8_t) (8 * rws_packed_size(1, packing->bits));

  rws_pack(sample, RWS_PROBE_SIZE, width, &bytewise, wholes, w->workspace.codes, packed);
  return rws_zstd_compress(
    w->workspace.encoder,
    packed,
    rws_packed_size(count, bytewise.bits),
    compressed,
    sizeof(compressed)
  );
}

/* Whether shuffling beats packing by more than a block that is like
   another may differ from it, going by what each came to. */
static bool shuffles_far_smaller(size_t shuffled_size, size_t packed_size)
{
  return trial_limit(shuffled_size) <= packed_size;
}

/*
 * Whether packing the full block at 'data' may lose to shuffling it as it
 * did not long ago, on the block that 'lost' is of, going by what the
 * block came to shuffled and compressed. If so, a sample of it decides:
 * see encode_block().
 *
 * Values that are sorted or in long runs pack into bits that hardly
 * compress, and shuffle into far less, block after block. Packing such a
 * block and compressing the bits takes about as long as shuffling it did,
 * and is thrown away. So a block is not packed while packing would have
 * to do far better on it than on the last block it lost on by far, and
 * looks to do no better: the block shuffles into far less than packing
 * came to then, and a sample of the bits it would pack into compresses no
 * better than the same of that block did. The sample stands in for the
 * plan as well, since elements that take fewer bits compress into less.
 *
 * As with a trial, that holds for the RWS_TRIAL_INTERVAL - 1 blocks after
 * that one and no further, whatever they are. Until packing is tried
 * again, a block that would have packed into less after all is written
 * shuffled: one whose values come in phrases, say, which a sample tells
 * nothing of.
 */
static bool may_lose_like_before(const pack_loss* lost, const uint8_t* data, size_t shuffled_size)
{
  return lost->probe != 0
    && (size_t) (data - lost->data) < RWS_TRIAL_INTERVAL * RWS_BLOCK_SIZE
    && shuffles_far_smaller(shuffled_size, lost->size);
}

/*
 * Shuffling separates the bytes of a repeated double. Where the same
 * values turn up often, Zstandard can do better finding all eight bytes
 * together. This matters for sparse vectors and for measurements drawn
 * from a small set of values that do not pack.
 *
 * In a 4 KiB sample, ask for repeats at several different hashes,
 * or for a minimum number of repeats even at a single hash. Compact
 * mode compares only the low four bytes. For example, subtracting the
 * same fitted value from different integers can leave long matches in
 * the mantissa even when the residuals are distinct.
 *
 * Only the last value at each hash is kept, so a collision can hide
 * a repeat. A zero can count once too often.
 */
RWS_TAKES(data, RWS_PROBE_SIZE)
static bool sample_repeats(const uint8_t* data, bool compact, unsigned distinct)
{
  unsigned minimum = compact ? 24 : RWS_PROBE_SIZE / 16;
  uint64_t seen[256] = { 0 };
  bool matched[256] = { false };
  unsigned repeats = 0;
  unsigned matches = 0;
  for (size_t i = 0; i < RWS_PROBE_SIZE; i += 8) {
    uint64_t bits;
    memcpy(&bits, data + i, sizeof(bits));
    if (compact)
      bits &= UINT32_MAX;
    unsigned slot = (unsigned) ((bits * UINT64_C(0x9E3779B97F4A7C15)) >> 56);
    if (seen[slot] == bits) {
      repeats++;
      matches += !matched[slot];
      matched[slot] = true;
      if (matches >= distinct || repeats >= minimum)
        return true;
    }
    seen[slot] = bits;
  }

  return false;
}

/* Fast and balanced look only at the start. A few missing values
   among otherwise distinct numbers seldom justify a second frame. */
RWS_TAKES(data, n)
static bool repeated_doubles(const uint8_t* data, size_t n)
{
  return n >= RWS_PROBE_SIZE && sample_repeats(data, false, 8);
}

static bool same_element(const uint8_t* a, const uint8_t* b, unsigned width)
{
  switch (width) {
  case 8:
    return memcmp(a, b, 8) == 0;
  case 4:
    return memcmp(a, b, 4) == 0;
  case 2:
    return memcmp(a, b, 2) == 0;
  default:
    return *a == *b;
  }
}

/* Whether to compare an unshuffled frame of a block of elements. A
   sampled search, which a dictionary's index takes in compact mode, does
   only where at least a quarter of the elements repeat the one before:
   no frame stored a block of an index smaller with fewer. */
static bool try_unshuffled(const rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  if (w->policy.plain_frames != RWS_SAMPLE)
    return w->policy.plain_frames == RWS_FULL;

  size_t count = n / width;
  size_t repeats = 0;
  for (size_t i = 1; i < count; i++)
    repeats += same_element(data + (i - 1) * width, data + i * width, width);
  return repeats * 4 >= count;
}

/* In compact mode a sparser set of repeats can justify a trial. Check
   both ends and take short runs throughout the interior so that a
   concentration of repeats between the ends can qualify too. If the
   best encoding so far saves at most one byte per double, even a few
   repeated values can make the unshuffled frame smaller. */
RWS_TAKES(data, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
static bool try_plain_frame(const uint8_t* data, size_t n, unsigned width, size_t best)
{
  if (width != 8 || n < RWS_FRAME_SAMPLE_MIN)
    return true;

  unsigned distinct = best >= 7 * (n / 8) ? 2 : 8;
  if (sample_repeats(data, true, distinct) || sample_repeats(data + n - RWS_PROBE_SIZE, true, distinct))
    return true;

  uint8_t sample[RWS_PROBE_SIZE];
  size_t part = RWS_PROBE_SIZE / 32;
  for (size_t i = 0; i < 32; i++) {
    size_t offset = RWS_PROBE_SIZE + i * (n - 2 * RWS_PROBE_SIZE - part) / 31;
    offset -= offset % 8;
    memcpy(sample + i * part, data + offset, part);
  }
  return sample_repeats(sample, true, distinct);
}

/*
 * Whether a large block has sequences that repeat: of 1,024 pairs of
 * neighbours from all over it, over a third of those that come back do so
 * with the same element after them. A pair whose second element is the same
 * as the one after it says nothing about that. The places are pseudorandom,
 * as any regular steps can fall in with a period of the block, or miss it.
 * Only the last place of each hash is kept, so some repeats go unnoticed.
 */
RWS_TAKES(data, count * width) RWS_REQUIRES(count >= 3 && count <= RWS_BLOCK_SIZE)
RWS_REQUIRES(width == 4 || width == 8)
static bool repeats_sequences(const uint8_t* data, size_t count, unsigned width)
{
  uint32_t places[2048] = { 0 }; /* counted from one */
  unsigned repeats = 0;
  unsigned followed = 0;
  uint64_t random = 0;
  for (size_t i = 0; i < 1024; i++) {
    random = random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    size_t at = (size_t) ((random >> 32) * (count - 2) >> 32);
    const uint8_t* pair = data + at * width;
    const uint8_t* next = pair + 2 * width;
    if (same_element(next - width, next, width))
      continue;

    uint64_t first = 0, second = 0;
    memcpy(&first, pair, width);
    memcpy(&second, pair + width, width);
    uint64_t hash = (first * UINT64_C(0x9E3779B97F4A7C15) + second) * UINT64_C(0x9E3779B97F4A7C15);
    uint32_t* slot = &places[hash >> 53];
    size_t place = *slot;
    *slot = (uint32_t) at + 1;
    if (place == 0 || place == at + 1)
      continue;

    const uint8_t* earlier = data + (place - 1) * width;
    if (memcmp(earlier, pair, 2 * width) == 0) {
      repeats++;
      followed += same_element(earlier + 2 * width, next, width);
    }
  }
  return followed >= 6 && followed > repeats / 3;
}

/* This much of a large block stands for all of it in sample_loses(). */
#define RWS_PLAIN_SAMPLE_SIZE ((size_t) 32768)

/*
 * Whether an unshuffled frame of a large block is unlikely to come under
 * 'best', going by a frame of 8 KiB from the middle of each quarter, which
 * has to lose by more than a fifth. 'scratch' has room for a block.
 *
 * Sequences that repeat are what an unshuffled frame is for, and the sample
 * can be too small to have most of them twice. A block of those is not
 * judged by it. Nor is one that comes to very little already: compressing
 * all of that takes hardly longer than the sample does.
 */
RWS_TAKES(data, n) RWS_TAKES(scratch, RWS_BLOCK_SIZE) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(width == 4 || width == 8)
static bool sample_loses(
  rws_zstd_encoder* encoder,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t best,
  uint8_t* scratch
) {
  if (n <= RWS_FRAME_SAMPLE_MIN || best <= n / 32)
    return false;

  size_t part = RWS_PLAIN_SAMPLE_SIZE / 4;
  for (size_t i = 0; i < 4; i++) {
    size_t offset = (2 * i + 1) * (n - part) / 8;
    memcpy(scratch + i * part, data + (offset - offset % 8), part);
  }

  uint8_t* frame = scratch + RWS_PLAIN_SAMPLE_SIZE;
  size_t room = RWS_BLOCK_SIZE - RWS_PLAIN_SAMPLE_SIZE;
  size_t size = rws_zstd_compress(encoder, scratch, RWS_PLAIN_SAMPLE_SIZE, frame, room);
  bool loses = (uint64_t) size * n > (uint64_t) RWS_PLAIN_SAMPLE_SIZE * (best + best / 5);
  return loses && !repeats_sequences(data, n / width, width);
}

/* The first few repeats can hide a change further into the block.
   Sample a KiB from each quarter, keeping adjacent values together.
   Move the samples on successive blocks so that the same change
   between them does not go unnoticed all the way to the next trial. */
static size_t probe_doubles(rws_writer* w, const uint8_t* data, unsigned age)
{
  uint8_t sample[RWS_PROBE_SIZE];
  size_t part = RWS_PROBE_SIZE / 4;
  size_t quarter = RWS_BLOCK_SIZE / 4;
  size_t offset = age * ((quarter - part) / RWS_TRIAL_INTERVAL);
  for (size_t i = 0; i < 4; i++)
    memcpy(sample + i * part, data + i * quarter + offset, part);

  return probe_block(w, sample, 8);
}

/* Require similar shuffled sizes in both directions. A lower one can
   mean the values now share many bytes and a higher one that they no
   longer repeat as often. */
static bool plain_like_trial(rws_writer* w, block_trial* trial, const uint8_t* data, const rws_encoding* plain)
{
  size_t size = block_size(RWS_BLOCK_SIZE, plain, NULL);
  if (size >= RWS_BLOCK_SIZE || size > trial_limit(trial->size))
    return false;

  if (trial->probe == 0)
    trial->probe = probe_doubles(w, trial->data, 0);

  size_t probe = probe_doubles(w, data, trial->age);
  return probe != 0 && probe <= trial_limit(trial->probe) && trial->probe <= trial_limit(probe);
}

/* Recognize the bytes of one new 32-digit key, with or without UUID
   punctuation. The two-byte length and encoding are part of the match.
   Return its width including that header, or zero for a literal. */
RWS_TAKES(p, left) RWS_TAKES(packed, 16) RWS_TAKES(style, 1)
RWS_RETURNS_AT_MOST(left) RWS_RETURNS_ZERO_OR_AT_LEAST(34)
static unsigned hex_key(const uint8_t* p, size_t left, uint8_t* packed, uint8_t* style)
{
  if (left < 34 || (p[0] != 0x82 && p[0] != 0xa2) || p[1] != 2)
    return 0;
  bool dashed = p[0] == 0xa2;
  unsigned width = dashed ? 38 : 34;
  if (left < width)
    return 0;
  p += 2;

  uint8_t digits[32];
  if (dashed) {
    if (p[8] != '-' || p[13] != '-' || p[18] != '-' || p[23] != '-')
      return 0;
    memcpy(digits, p, 8);
    memcpy(digits + 8, p + 9, 4);
    memcpy(digits + 12, p + 14, 4);
    memcpy(digits + 16, p + 19, 4);
    memcpy(digits + 20, p + 24, 12);
    p = digits;
  }

  /* Bit 4 marks a valid digit, bits 5 and 6 mark lower and upper case. */
  static const uint8_t values[256] = {
    ['0'] = 0x10, ['1'] = 0x11, ['2'] = 0x12, ['3'] = 0x13, ['4'] = 0x14,
    ['5'] = 0x15, ['6'] = 0x16, ['7'] = 0x17, ['8'] = 0x18, ['9'] = 0x19,
    ['a'] = 0x3a, ['b'] = 0x3b, ['c'] = 0x3c, ['d'] = 0x3d, ['e'] = 0x3e, ['f'] = 0x3f,
    ['A'] = 0x5a, ['B'] = 0x5b, ['C'] = 0x5c, ['D'] = 0x5d, ['E'] = 0x5e, ['F'] = 0x5f
  };
  unsigned valid = 0x10;
  unsigned cases = 0;
  for (unsigned i = 0; i < 16; i++) {
    unsigned a = values[p[2 * i]];
    unsigned b = values[p[2 * i + 1]];
    valid &= a & b;
    cases |= a | b;
    packed[i] = (uint8_t) ((a << 4) | (b & 15));
  }

  if (!valid || (cases & 0x60) == 0x60)
    return 0;
  *style = (uint8_t) (dashed | ((cases & 0x40) >> 5));
  return width;
}

/* The high-entropy digits stay raw. Compress just their styles and the
   intervening bytes, including references or parts of a split literal.
   A missed key costs space only in this trial. */
RWS_TAKES(data, n) RWS_TAKES(dest, n) RWS_RETURNS_AT_MOST(n)
RWS_REQUIRES(n >= 1024 && n <= RWS_BLOCK_SIZE)
static size_t encode_hex(rws_block_workspace* space, const uint8_t* data, size_t n, uint8_t* dest)
{
  /* A length alone would also match ordinary text of that width.
     Look for complete keys in a KiB spread over the text block. */
  unsigned hits = 0;
  for (size_t i = 0; i < 8; i++) {
    size_t start = i * (n / 8);
    for (size_t j = start; j < start + 128; j++) {
      uint8_t style;
      if ((data[j] == 0x82 || data[j] == 0xa2) && hex_key(data + j, n - j, dest, &style))
        hits++;
    }
  }
  if (hits < 16)
    return 0;

  uint8_t* commands = (uint8_t*) space->codes;
  size_t used = 0;
  /* With at least 34 bytes consumed per 16-byte key, the keys plus
     their eight-byte header always fit in a block of at least 4 KiB. */
  size_t packed = 8;
  size_t run = 0; /* first byte of the literal run, just after its command */
  for (size_t i = 0; i < n;) {
    uint8_t style;
    if (used > n - 2 || packed > n - 16)
      return 0;
    unsigned width = hex_key(data + i, n - i, dest + packed, &style);
    if (width) {
      packed += 16;
      commands[used++] = style;
      i += width;
      run = 0;
    } else {
      if (!run) {
        commands[used++] = 3;
        run = used;
      }
      commands[run - 1]++;
      commands[used++] = data[i++];
      if (used - run == 252)
        run = 0;
    }
  }
  RWS_BOUND(packed <= n);
  if (packed == 8)
    return 0;
  uint32_t header[] = { (uint32_t) packed, (uint32_t) used };
  memcpy(dest, header, sizeof(header));
  size_t size = rws_zstd_compress(space->encoder, commands, used, dest + packed, n - packed);
  return size ? packed + size : 0;
}

/* Both level 6 trials allow small vectors to share a text block.
   Count only text and metadata towards the minimum. Blocks dominated
   by numeric payloads may already have a record layout to compare. */
static bool text_block(size_t payload_bytes, size_t n, unsigned width)
{
  return width == 1 && payload_bytes <= n / 4 && n - payload_bytes >= RWS_FILTER_MIN_SIZE;
}

/*
 * Find the smallest way of writing 'n' bytes, at most RWS_BLOCK_SIZE, as
 * one block:
 *
 *   - as it is, which a reader copies, or for the payload of a vector
 *     reads straight into the vector;
 *   - compressed, with its bytes shuffled first if it holds elements,
 *     and without shuffling too for repeated doubles that do not pack;
 *   - packed, if it holds elements that can be, and then compressed too
 *     if that still helps.
 *
 * Neither of the last two is a safe bet over the other. Packing does best
 * on values from a narrow range in no particular order, and worst on long
 * runs and sorted values, which leave a compressor far more to remove from
 * whole bytes than from bits. So both are tried, unless the block follows
 * a trial, 'follow': see process_block(). Such a block is not compressed as
 * it is, and is packed only if it looks like the block of the trial. If it
 * does not, what is found is the block as it is.
 *
 * 'trial' holds what packing last came to on a full block and which
 * planes compressed. A block that shuffling has made smaller is not
 * packed where may_lose_like_before() and a sample of it say that packing
 * would lose again, and one that is packed leaves what that came to.
 *
 * 'packing' is the plan for packing the block, which the writer still
 * holds the rest of, or NULL if the block cannot be packed. 'plain' is
 * the frame of repeated doubles, of size zero if there is none.
 * What is found is the block itself or in the writer's work area,
 * where it stays until the next block is looked at.
 */
RWS_TAKES(data, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(trial == 0 || n == RWS_BLOCK_SIZE) RWS_REQUIRES(follow == 0 || trial != 0)
RWS_REQUIRES(packing == 0 || width == 4 || width == 8)
static rws_encoding encode_block(
  rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  size_t n,
  unsigned width,
  block_trial* trial,
  bool follow,
  const rws_packing* packing,
  const rws_encoding* plain
) {
  rws_block_workspace* space = &w->workspace;
  pack_loss* lost = trial != NULL ? &trial->lost : NULL;
  plane_trial* planes = trial != NULL ? &trial->planes : NULL;

  /* Each candidate has room for the header in front of it, so that the
     two leave in one write. */
  size_t bound = RWS_BLOCK_SIZE + space->frame_extra;
  uint8_t* filtered = space->first;
  uint8_t* compressed = space->second;
  uint8_t* recompressed = space->third;

  rws_encoding best = { data, n, RWS_CODEC_STORED, RWS_FILTER_NONE };
  size_t shuffled_size = 0;
  size_t packed_size = packing ? rws_packed_size(n / width, packing->bits) : n;

  if (!follow) {
    const uint8_t* source = data;
    unsigned filter = RWS_FILTER_NONE;
    if (rws_is_element_width(width)) {
      /* When 'filtered' holds a plain frame there is no packing plan,
         so the block-sized code buffer is free for shuffling. */
      uint8_t* bytes = plain->size != 0 ? (uint8_t*) space->codes : filtered;
      rws_shuffle(data, bytes, n, width);
      source = bytes;
      filter = width == 4 ? RWS_FILTER_SHUFFLE4 : RWS_FILTER_SHUFFLE8;
    }

    /* Allow for the entire packed header. Compact may try a single
       frame at any size, and a previous loss can suppress packing
       based on the final shuffled size. Both need the full trial. */
    size_t budget = SIZE_MAX;
    if (packed_size < n && w->policy.mode != RWS_COMPACT && (lost == NULL || lost->probe == 0))
      budget = packed_size + RWS_BLOCK_HEADER_MAX;

    /* the room for packed and compressed bits is not in use yet */
    shuffled_size = compress_planes(
      w,
      stats,
      source,
      n,
      rws_is_element_width(width) ? width : 1,
      compressed,
      recompressed,
      bound,
      data,
      planes,
      budget
    );
    if (shuffled_size != 0) {
      rws_encoding shuffled = { compressed, shuffled_size, RWS_CODEC_ZSTD, filter };
      consider(&best, &shuffled, n, NULL);
    }

    if (plain->size != 0)
      consider(&best, plain, n, NULL);
  }

  if (packing != NULL) {
    rws_encoding packed = { filtered, packed_size, RWS_CODEC_STORED, width == 4 ? RWS_FILTER_PACK4 : RWS_FILTER_PACK8 };

    /* Where plain compression has already done twice as well as packing
       would, there are runs or an order to the values, and compressing the
       packed bits seldom catches up. That is not worth the time to try.
       Nor is there anything to find out about a block that packing would
       not make smaller. */
    bool worthwhile = packed.size < n;
    if (w->policy.mode == RWS_COMPACT)
      worthwhile = true;
    else if (worthwhile && !follow)
      worthwhile = packed.size / 2 < best.size;
    else if (worthwhile)
      worthwhile = packs_like_trial(w, trial, data, width, packed.size);

    size_t probe = 0;
    if (worthwhile && lost != NULL && best.data == compressed && may_lose_like_before(lost, data, shuffled_size)) {
      probe = probe_packed(w, data, width, packing);
      worthwhile = trial_limit(probe) < lost->probe;
    }

    if (stats != NULL && !worthwhile)
      stats->values[RWS_STAT_pack_skipped]++;

    /* Packing overwrites the shuffled bytes, which have served their
       purpose. */
    if (worthwhile) {
      rws_pack(data, n, width, packing, space->wholes, space->codes, filtered);
      consider(&best, &packed, n, packing);

      size_t size = rws_zstd_compress(space->encoder, filtered, packed.size, recompressed, bound);
      rws_encoding repacked = { recompressed, size, RWS_CODEC_ZSTD, packed.filter };
      if (repacked.size != 0)
        consider(&best, &repacked, n, packing);

      if (lost != NULL) {
        lost->data = data;
        lost->size = repacked.size != 0 && repacked.size < packed.size ? repacked.size : packed.size;

        /* No block is like one that packing lost on by less and shuffles
           into far less than that as well: there is nothing to sample
           for, as there is not where no block follows. A sample that was
           taken to get here is as good as new. */
        bool lost_by_far = best.data == compressed && shuffles_far_smaller(shuffled_size, lost->size);
        bool sampled = lost_by_far && !lost->final;
        if (sampled && probe == 0)
          probe = probe_packed(w, data, width, packing);
        lost->probe = sampled ? probe : 0;
      }
    }
  }

  return best;
}

typedef struct rws_records {
  uint32_t map[RWS_BLOCK_SIZE / 4];
  uint8_t gathered[RWS_BLOCK_SIZE];
  uint8_t encoded[RWS_BLOCK_SIZE];
  size_t size[RWS_RECORD_PARTS];
  size_t end;
  size_t count RWS_AT_MOST(RWS_BLOCK_SIZE / 4);
  rws_diagnostics stats;
} rws_records;

void rws_note_record(rws_writer* w, size_t n, unsigned kind)
{
  if (n > RWS_RECORD_LENGTH_MASK || kind < RWS_LGL || kind > RWS_REAL)
    return;

  /* Leave the first few payloads in place. A small list or data frame
     then needs neither an allocation nor a trial. */
  if (++w->small_payloads <= 16)
    return;
  if (w->records == NULL) {
    w->records = calloc(1, sizeof(rws_records));
    if (w->records == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }

  rws_records* records = w->records;
  unsigned part = kind == RWS_REAL ? RWS_RECORD_DOUBLE : RWS_RECORD_LOGICAL;
  if (kind == RWS_INT)
    part = n == 4 ? RWS_RECORD_ID : RWS_RECORD_INTEGER;
  if (records->count == RWS_BLOCK_SIZE / 4)
    rws_error("rws: internal error: too many records in a block");
  size_t gap = w->size - n - records->end;
  records->map[records->count++] = (uint32_t) ((gap << 12) | n | (part - RWS_RECORD_LOGICAL));
  records->size[part] += n;
  records->end = w->size;
}

/* Why the buffer has the bytes that an entry of the map says. */
#define RWS_RECORD_MAPPED "rws_note_record() put the gap and the length of each record in the map as it found them in the buffer"

/* Why a stream has room for what the map says goes there. */
#define RWS_RECORD_GATHERED "rws_note_record() added the length of each record to the size of its stream, and the gaps are the rest of the block"

/* Require a saving of at least one byte per integer, or five per
   double, before paying for the map and a second compression pass. */
RWS_TAKES(sample, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
static bool promising_sample(rws_writer* w, const uint8_t* sample, size_t n, unsigned width)
{
  rws_packing plan;
  return rws_pack_plan(sample, n, width, &plan, w->workspace.wholes) && plan.bits <= 24;
}

/* A list of short vectors can be dense enough for a record trial even
   when the numbers are noise. For a single stream of doubles or integer
   vectors, try the first 32 values before gathering the whole block.
   Mixed records, scalar ids and logicals keep the ordinary trial. */
static bool promising_records(rws_writer* w, size_t bytes)
{
  const rws_records* records = w->records;
  if (bytes != records->size[RWS_RECORD_DOUBLE] && bytes != records->size[RWS_RECORD_INTEGER])
    return true;

  unsigned width = records->size[RWS_RECORD_DOUBLE] ? 8 : 4;
  uint8_t sample[32 * 8];
  size_t n = 32 * width;
  size_t used = 0;
  const uint8_t* src = w->buffer;
  for (size_t i = 0; i < records->count && used < n; i++) {
    uint32_t entry = records->map[i];
    RWS_TRUSTED_BOUND(RWS_ROOM(src) >= (entry >> 12) + (entry & RWS_RECORD_LENGTH_MASK), RWS_RECORD_MAPPED);
    src += entry >> 12;
    size_t length = entry & RWS_RECORD_LENGTH_MASK;
    size_t take = length < n - used ? length : n - used;
    memcpy(sample + used, src, take);
    used += take;
    src += length;
  }

  return used == n && promising_sample(w, sample, n, width);
}

/* Nested record and subdivision blocks report packing outcomes only for
   a winning layout. Their other work uses the same scratch space. */
static void account_plan(rws_diagnostics* stats, const rws_packing* packing, bool packed, unsigned filter)
{
  if (!packed)
    stats->values[packing->failure]++;
  else {
    if (packing->exponent != 0)
      stats->values[RWS_STAT_decimal_plans]++;
    if (!rws_is_pack_filter(filter))
      stats->values[RWS_STAT_pack_lost]++;
  }
}

/* For a block of short integer columns, such as cumulative daily counts,
   sample one row of each pair before gathering the block. Require at least
   half the differences to be zero or bring a value down to a signed byte. */
static size_t adjacent_stride(const rws_writer* w, size_t n)
{
  const rws_records* records = w->records;
  if (records->count < 16 || records->size[RWS_RECORD_INTEGER] < (n + 1) / 2)
    return 0;

  size_t stride = records->map[0] & RWS_RECORD_LENGTH_MASK;
  size_t rows = stride / 4;
  /* A prime step visits every row unless it divides the row count. */
  size_t step = rows % 37 ? 37 : 1;
  const uint8_t* src = w->buffer;
  const uint8_t* previous = NULL;
  size_t small = 0;
  for (size_t i = 0; i < records->count; i++) {
    uint32_t entry = records->map[i];
    if ((entry & 3) + RWS_RECORD_LOGICAL != RWS_RECORD_INTEGER || (entry & RWS_RECORD_LENGTH_MASK) != stride)
      return 0;
    RWS_TRUSTED_BOUND(RWS_ROOM(src) >= (entry >> 12) + stride, RWS_RECORD_MAPPED);
    src += entry >> 12;
    if (previous) {
      size_t row = i * step % rows;
      uint32_t a, b;
      memcpy(&a, previous + 4 * row, 4);
      memcpy(&b, src + 4 * row, 4);
      small += a == b || (b + 128u >= 256u && b - a + 128u < 256u);
    }
    previous = src;
    src += stride;
  }
  return small >= records->count / 2 ? stride : 0;
}

/* Gather differences by row, keeping stretches of constant counts together.
   The map has already been emitted into records->encoded. Reuse its space
   and the packing scratch, leaving the literal candidate in place. */
RWS_TAKES(data, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
static bool try_adjacent(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  size_t stride,
  rws_encoding* best,
  const rws_packing* plan
) {
  uint8_t* differences = (uint8_t*) w->records->map;
  uint8_t* dest = differences;
  for (size_t i = 0; i < stride; i += 4) {
    uint32_t previous = 0;
    for (size_t j = i; j < n; j += stride) {
      uint32_t value;
      memcpy(&value, data + j, 4);
      uint32_t diff = value - previous;
      memcpy(dest, &diff, 4);
      previous = value;
      dest += 4;
    }
  }
  uint8_t* shuffled = (uint8_t*) w->workspace.codes;
  rws_shuffle(differences, shuffled, n, 4);
  uint8_t* frame = (uint8_t*) w->workspace.wholes;
  size_t size = rws_zstd_text(w->workspace.encoder, shuffled, n, frame, n);
  if (!size || size >= n)
    return false;
  rws_encoding candidate = { frame, size, RWS_CODEC_ZSTD, RWS_FILTER_SHUFFLE4 };
  consider(best, &candidate, n, plan);
  return best->data == frame;
}

/*
 * The streams of a gathered block of 'n' bytes, each a block of its own
 * behind the byte that says which there are. Returns what they take, or 0
 * if that is no less than the block. 'out' is NULL to measure them only.
 */
RWS_TAKES(stream, RWS_VALUE(RWS_RECORD_PARTS)) RWS_TAKES(size, RWS_VALUE(RWS_RECORD_PARTS))
RWS_TAKES(out, n) RWS_RETURNS_AT_MOST(n)
static size_t encode_streams(
  rws_writer* w,
  uint8_t* const* stream,
  const size_t* size,
  size_t n,
  size_t stride,
  uint8_t* out,
  rws_diagnostics* stats
) {
  uint8_t parts = 0;
  if (n <= 1)
    return 0;
  size_t used = 1;
  for (unsigned i = 0; i < RWS_RECORD_PARTS; i++) {
    if (!size[i])
      continue;

    parts |= (uint8_t) (1u << i);
    unsigned width = i < RWS_RECORD_LOGICAL ? 1 : i == RWS_RECORD_DOUBLE ? 8 : 4;
    rws_packing packing;
    bool packed = width != 1 && rws_pack_plan(stream[i], size[i], width, &packing, w->workspace.wholes);
    const rws_packing* plan = packed ? &packing : NULL;
    rws_encoding plain = { 0 };
    rws_encoding child = encode_block(w, stats, stream[i], size[i], width, NULL, false, plan, &plain);
    if (stride && i == RWS_RECORD_INTEGER && try_adjacent(w, stream[i], size[i], stride, &child, plan))
      parts |= RWS_RECORD_ADJACENT;
    if (stats != NULL && width != 1)
      account_plan(stats, &packing, packed, child.filter);
    uint8_t header[RWS_BLOCK_HEADER_MAX];
    size_t prefix = rws_encode_block_header(header, size[i], &child, plan);
    if (used >= n || prefix >= n - used || child.size >= n - used - prefix)
      return 0;
    if (out != NULL) {
      memcpy(out + used, header, prefix);
      memcpy(out + used + prefix, child.data, child.size);
    }
    used += prefix + child.size;
    RWS_BOUND(used < n);
  }

  if (out != NULL)
    out[0] = parts;
  return used;
}

/*
 * What encode_records() would make of a block of 'n' bytes of the buffer
 * whose streams are these, with the header of the block, for a trial that
 * has to know what short vectors take before any is written; 0 where it
 * would leave the block as it is. It asks what encode_records() asks, of the streams and not of the
 * buffer, and leaves out the differences of adjacent columns, which need
 * fewer vectors than this many bytes of them.
 */
size_t rws_records_cost(rws_writer* w, uint8_t* const* stream, const size_t* size, size_t n)
{
  size_t bytes = 0;
  for (unsigned i = RWS_RECORD_LOGICAL; i < RWS_RECORD_PARTS; i++)
    bytes += size[i];
  if (size[RWS_RECORD_MAP] / 4 < n / 96 || bytes < RWS_FILTER_MIN_SIZE)
    return 0;

  if (w->policy.try_records == RWS_SAMPLE &&
      (bytes == size[RWS_RECORD_DOUBLE] || bytes == size[RWS_RECORD_INTEGER])) {
    unsigned part = size[RWS_RECORD_DOUBLE] ? RWS_RECORD_DOUBLE : RWS_RECORD_INTEGER;
    unsigned width = part == RWS_RECORD_DOUBLE ? 8 : 4;
    if (size[part] < 32 * width || !promising_sample(w, stream[part], 32 * width, width))
      return 0;
  }

  rws_prediction saved = w->prediction;
  size_t used = encode_streams(w, stream, size, n, 0, NULL, NULL);
  w->prediction = saved;
  if (used == 0)
    return 0;

  rws_encoding gathered = { NULL, used, RWS_CODEC_RECORDS, RWS_FILTER_NONE };
  return block_size(n, &gathered, NULL);
}

RWS_REQUIRES(n <= RWS_BLOCK_SIZE) RWS_RETURNS_AT_MOST(n)
static size_t encode_records(rws_writer* w, size_t n, rws_diagnostics* stats)
{
  rws_records* records = w->records;
  /* Filtering a few larger vectors in a model list cost a second
     compression pass with no gain. Require one payload per 96 bytes
     unless the columns qualify for a trial of their differences. */
  size_t stride = 0;
  if (records->count < n / 96) {
    if (w->policy.try_adjacent)
      stride = adjacent_stride(w, n);
    if (!stride)
      return 0;
  }

  size_t* size = records->size;
  size_t bytes = 0;
  for (unsigned i = RWS_RECORD_LOGICAL; i < RWS_RECORD_PARTS; i++)
    bytes += size[i];
  if (bytes < RWS_FILTER_MIN_SIZE)
    return 0;
  if (w->policy.try_records == RWS_SAMPLE && !promising_records(w, bytes))
    return 0;

  size[RWS_RECORD_MAP] = records->count * 4;
  size[RWS_RECORD_BYTES] = n - bytes;

  uint8_t* stream[RWS_RECORD_PARTS];
  uint8_t* next[RWS_RECORD_PARTS];
  stream[RWS_RECORD_MAP] = (uint8_t*) records->map;
  size_t offset = 0;
  for (unsigned i = RWS_RECORD_BYTES; i < RWS_RECORD_PARTS; i++) {
    next[i] = stream[i] = records->gathered + offset;
    offset += size[i];
  }
  const uint8_t* src = w->buffer;
  for (size_t j = 0; j < records->count; j++) {
    uint32_t entry = records->map[j];
    size_t gap = entry >> 12;
    size_t length = entry & RWS_RECORD_LENGTH_MASK;
    unsigned i = (entry & 3) + RWS_RECORD_LOGICAL;
    RWS_TRUSTED_BOUND(RWS_ROOM(src) >= gap + length, RWS_RECORD_MAPPED);
    RWS_TRUSTED_BOUND(RWS_ROOM(next[RWS_RECORD_BYTES]) >= gap, RWS_RECORD_GATHERED);
    RWS_TRUSTED_BOUND(RWS_ROOM(next[i]) >= length, RWS_RECORD_GATHERED);
    memcpy(next[RWS_RECORD_BYTES], src, gap);
    next[RWS_RECORD_BYTES] += gap;
    src += gap;
    memcpy(next[i], src, length);
    next[i] += length;
    src += length;
  }
  RWS_TRUSTED_BOUND(RWS_ROOM(src) >= n - records->end, RWS_RECORD_MAPPED);
  RWS_TRUSTED_BOUND(RWS_ROOM(next[RWS_RECORD_BYTES]) >= n - records->end, RWS_RECORD_GATHERED);
  memcpy(next[RWS_RECORD_BYTES], src, n - records->end);

  return encode_streams(w, stream, size, n, stride, records->encoded, stats);
}

static void account_block(
  const rws_writer* w,
  rws_diagnostics* stats,
  const uint8_t* data,
  const rws_encoding* best,
  size_t size
) {
  unsigned category = stats->category;
  if (data == w->buffer) {
    rws_mark_category(stats, w->size, category);
    category = RWS_STAT_mixed;
    for (unsigned i = 0; i < RWS_STAT_mixed; i++) {
      if (stats->mask == (1u << i))
        category = i;
    }
    stats->start = 0;
    stats->mask = 0;
  }
  stats->values[category] += size;
  rws_account_method(stats, best, size);
}

#define MIN_SPLIT_STEP 8192

/* A split encodes every smaller block, so it is tried only where the
   whole block's winner leaves this much of the block to gain from. */
#define SPLIT_MIN_SHARE 32

/*
 * A failed plan can hide packable stretches. A wide one can cover
 * several different narrow ranges. Try a single subdivision only when
 * a local sample suggests one of those cases.
 *
 * 'winner' is what the whole block came to, header and all. A split
 * gains where a stretch packs into less than the winner takes for it, so
 * the sample has to pack into fewer bits to an element than the winner
 * takes on average. Zeros among other values pack into no bits wherever
 * they are sampled, and compress into as little in the whole block, so a
 * winner far smaller than the block is left alone as well. Most trials
 * that either test stops lost, and those that won saved little: see
 * tools/subdivision.md.
 */
RWS_RETURNS_ZERO_OR_AT_LEAST(MIN_SPLIT_STEP) RWS_RETURNS_AT_MOST(RWS_BLOCK_SIZE)
RWS_TAKES(data, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
static size_t subdivision(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  const rws_packing* plan,
  size_t winner
) {
  if (!rws_is_element_width(width) || n < 65536 || (plan != NULL && plan->bits < 8))
    return 0;

  if (winner < n / SPLIT_MIN_SHARE)
    return 0;

  /* With no plan, a single packable stretch seldom pays for trying
     every 8 KiB block. Balanced mode asks for a second one. */
  unsigned needed = plan == NULL && w->policy.mode == RWS_BALANCED ? 2 : 1;
  for (size_t i = 0; i < 4; i++) {
    size_t offset = i * (n / width / 4) * width;
    rws_packing local;
    if (!rws_pack_plan(data + offset, 2048, width, &local, w->workspace.wholes))
      continue;

    bool narrower = plan == NULL || local.bits + 4 < plan->bits;
    if (narrower && rws_packed_size(n / width, local.bits) < winner && --needed == 0)
      return plan == NULL ? MIN_SPLIT_STEP : 32768;
  }
  return 0;
}

/* The smallest step bounds the number of holes for borrowed spans. */
typedef struct split_blocks {
  uint8_t* children RWS_HAS(RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX);
  size_t size RWS_AT_MOST(RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX); /* excluding spans */
  size_t count RWS_AT_MOST(RWS_BLOCK_SIZE / MIN_SPLIT_STEP);
  bool unfiltered; /* whether any child has no filter */
  rws_borrowed spans[RWS_BLOCK_SIZE / MIN_SPLIT_STEP];
} split_blocks;

/* Preserve the whole block before reusing its buffers. Return the size
   of a strictly smaller layout or zero. Neither outcome emits bytes. */
RWS_TAKES(data, n) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(step >= MIN_SPLIT_STEP && step <= RWS_BLOCK_SIZE)
static size_t stage_split(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  size_t step,
  rws_encoding* best,
  size_t length,
  bool stable,
  rws_diagnostics* totals,
  split_blocks* split
) {
  rws_block_workspace* space = &w->workspace;
  if (space->split == NULL) {
    space->split = malloc(2 * (RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX));
    if (space->split == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }
  /* The whole block could always have been stored as it was. */
  if (length > RWS_BLOCK_HEADER_MAX || best->size > RWS_BLOCK_SIZE + RWS_BLOCK_HEADER_MAX - length)
    rws_error("rws: internal error: oversized block");
  size_t limit = length + best->size;
  if (best->data != data) {
    memcpy(space->split + length, best->data, best->size);
    best->data = space->split + length;
  }
  split->count = 0;
  size_t stored = 0;
  split->unfiltered = false;
  split->children = space->split + limit;
  rws_diagnostics staged;
  rws_diagnostics* stats = NULL;
  if (totals != NULL) {
    staged = *totals;
    stats = &staged;
  }
  size_t used = 0;
  for (size_t offset = 0; offset < n; offset += step) {
    const uint8_t* from = data + offset;
    size_t size = n - offset < step ? n - offset : step;
    rws_packing packing;
    bool packed = rws_pack_plan(from, size, width, &packing, space->wholes);
    size_t plain_size = 0;
    if (w->policy.mode != RWS_COMPACT && !packed && width == 8 && repeated_doubles(from, size))
      plain_size = rws_zstd_compress(space->encoder, from, size, space->first, size);
    rws_encoding plain = { space->first, plain_size, RWS_CODEC_ZSTD, RWS_FILTER_NONE };

    const rws_packing* plan = packed ? &packing : NULL;
    rws_encoding child = encode_block(w, stats, from, size, width, NULL, false, plan, &plain);
    if (try_unshuffled(w, from, size, width)) {
      uint8_t* dest = spare_block(space, &child);
      size_t bytes = rws_zstd_compress(space->encoder, from, size, dest, size);
      rws_encoding frame = { dest, bytes, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
      if (frame.size != 0)
        consider(&child, &frame, size, plan);
    }
    uint8_t prefix[RWS_BLOCK_HEADER_MAX];
    size_t bytes = rws_encode_block_header(prefix, size, &child, plan);
    if (used >= limit || bytes >= limit - used || child.size >= limit - used - bytes)
      return 0;
    RWS_BOUND(stored <= used);
    if (stats != NULL) {
      account_block(w, stats, data, &child, bytes + child.size);
      account_plan(stats, &packing, packed, child.filter);
    }
    memcpy(split->children + stored, prefix, bytes);
    if (child.filter == RWS_FILTER_NONE)
      split->unfiltered = true;
    stored += bytes;
    if (stable && child.data == from) {
      rws_borrowed span = { stored, from, size };
      split->spans[split->count++] = span;
    } else {
      memcpy(split->children + stored, child.data, child.size);
      stored += child.size;
    }
    used += bytes + child.size;
  }
  split->size = stored;
  if (totals != NULL)
    *totals = staged;
  return used;
}

/* A span starts after the bytes recorded for the spans before it. */
static void check_span_offset(size_t start, size_t offset, size_t size)
{
  if (offset < start || offset > size)
    rws_error("rws: internal error: inconsistent block span");
}

/* Write bytes that have the spans of a vector left out of them. Only a
   stable vector can lend the spans to the result. */
RWS_TAKES(bytes, size) RWS_TAKES(spans, count)
static void write_spans(
  rws_writer* w,
  const uint8_t* bytes,
  size_t size,
  const rws_borrowed* spans,
  size_t count
) {
  size_t start = 0;
  for (size_t i = 0; i < count; i++) {
    const rws_borrowed* span = &spans[i];
    size_t offset = span->offset;
    check_span_offset(start, offset, size);
    rws_writer_write(w, bytes + start, offset - start);
    if (rws_writer_borrows(w, span->n))
      rws_writer_borrow(w, span->data, span->n);
    else
      rws_writer_write(w, span->data, span->n);
    start = offset;
  }
  rws_writer_write(w, bytes + start, size - start);
}

/* Try one KiB of byte-aligned codes before committing to a second
   compression pass in balanced mode. Require an estimated saving of
   at least one sixteenth over the current winner, in bytes per value. */
RWS_RETURNS_AT_MOST(best)
RWS_TAKES(data, n) RWS_TAKES(packed, RWS_BLOCK_SIZE) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(aligned->bits == 8 || aligned->bits == 16)
static size_t compress_aligned(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  const rws_packing* aligned,
  uint8_t* packed,
  uint8_t* frame,
  size_t best
) {
  if (w->policy.try_aligned == RWS_SAMPLE) {
    const size_t sample = 1024;
    size_t rows = sample * 8 / aligned->bits;
    if (n / 8 < 4 * rows)
      return 0;
    rws_pack(data, rows * 8, 8, aligned, w->workspace.wholes, w->workspace.codes, packed);
    size_t limit = best * rows / (n / 8);
    size_t probe = rws_zstd_compress(w->workspace.encoder, packed, sample, frame, 2 * sample);
    if (!probe || probe > limit * 15 / 16)
      return 0;
  }

  rws_pack(data, n, 8, aligned, w->workspace.wholes, w->workspace.codes, packed);
  size_t bytes = rws_packed_size(n / 8, aligned->bits);
  return rws_zstd_compress(w->workspace.encoder, packed, bytes, frame, best);
}

/*
 * What an emitted block that is not text does to the run of text that a
 * prefix is taken from: see rws_read_block_data(). A reader takes a block
 * without a filter for text, or ends its run at a short one, so the
 * writer's run ends there. A block with a filter is outside the run, which
 * goes on after it (#432).
 */
static void pass_prefix_run(rws_writer* w, bool unfiltered)
{
  if (unfiltered)
    rws_end_text(&w->text);
}

/* Keep the smaller of an inner stream and its Zstandard frame,
   including both kinds of header. */
RWS_TAKES(scratch, RWS_BLOCK_SIZE) RWS_REQUIRES(bytes <= RWS_BLOCK_SIZE / 2)
RWS_REQUIRES(filter <= RWS_FILTER_PACK8)
static void try_frame(
  rws_block_workspace* space,
  rws_encoding* best,
  const uint8_t* data,
  size_t bytes,
  size_t n,
  unsigned filter,
  const rws_packing* packing,
  uint8_t* scratch
) {
  if (bytes <= 32)
    return;

  /* The dense stream takes at most a third of a block. Keep any
     frame that is still winning in the other half. */
  uint8_t* dest = best->data == scratch ? scratch + RWS_BLOCK_SIZE / 2 : scratch;
  size_t size = rws_zstd_compress(space->encoder, data, bytes, dest, bytes);
  if (size && size < bytes) {
    rws_encoding frame = { dest, size, RWS_CODEC_ZSTD, filter };
    consider(best, &frame, n, packing);
  }
}

/* An inner numeric block can use packing, shuffling and Zstandard,
   but never another pair of blocks. */
RWS_TAKES(values, n) RWS_TAKES(dest, RWS_BLOCK_SIZE / 2) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(width == 4 || width == 8)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE / 3) RWS_RETURNS_AT_MOST(n + RWS_BLOCK_HEADER_MAX)
static size_t encode_numeric(
  rws_writer* w,
  const uint8_t* values,
  size_t n,
  unsigned width,
  bool planes,
  uint8_t* dest,
  uint8_t* scratch
) {
  rws_block_workspace* space = &w->workspace;
  rws_encoding best = { values, n, RWS_CODEC_STORED, RWS_FILTER_NONE };
  rws_packing packing = { 0 };
  /* Whole values and codes each fit in half their usual buffers,
     leaving the other halves for the input and the packed result. */
  int64_t* wholes = space->wholes + RWS_BLOCK_SIZE / (2 * sizeof(int64_t));
  uint8_t* packed = (uint8_t*) space->codes + RWS_BLOCK_SIZE / 2;
  if (n > width && rws_pack_plan(values, n, width, &packing, wholes)) {
    size_t bytes = rws_packed_size(n / width, packing.bits);
    if (bytes < n) {
      unsigned filter = width == 4 ? RWS_FILTER_PACK4 : RWS_FILTER_PACK8;
      rws_pack(values, n, width, &packing, wholes, space->codes, packed);
      rws_encoding candidate = { packed, bytes, RWS_CODEC_STORED, filter };
      consider(&best, &candidate, n, &packing);
      try_frame(space, &best, packed, bytes, n, filter, &packing, scratch);
    }
  }

  if (n > 32 && best.size) {
    try_frame(space, &best, values, n, n, RWS_FILTER_NONE, &packing, scratch);
    uint8_t* shuffled = (uint8_t*) space->codes;
    rws_shuffle(values, shuffled, n, width);
    unsigned filter = width == 4 ? RWS_FILTER_SHUFFLE4 : RWS_FILTER_SHUFFLE8;
    if (planes) {
      /* Separate frames can keep the low bytes of noisy measurements
         raw. The output is free as spare until the winner is known. */
      uint8_t* frame = best.data == scratch ? scratch + RWS_BLOCK_SIZE / 2 : scratch;
      size_t size = compress_planes(
        w,
        NULL,
        shuffled,
        n,
        width,
        frame,
        dest,
        RWS_BLOCK_SIZE / 2,
        values,
        NULL,
        SIZE_MAX
      );
      rws_encoding candidate = { frame, size, RWS_CODEC_ZSTD, filter };
      if (size && size < n)
        consider(&best, &candidate, n, &packing);
    } else {
      try_frame(space, &best, shuffled, n, n, filter, &packing, scratch);
    }
  }

  RWS_BOUND(best.size <= n);
  size_t length = rws_encode_block_header(dest, n, &best, &packing);
  memcpy(dest + length, best.data, best.size);
  return length + best.size;
}

/* A majority vote over a sample only suggests a bit pattern. Count
   every difference, including between two zeros with different signs. */
static const uint8_t* dominant_value(const uint8_t* data, size_t count, unsigned width)
{
  const uint8_t* base = data;
  int votes = 0;
  for (size_t i = 0; i < 64; i++) {
    const uint8_t* p = data + ((i * count + count / 2) / 64) * width;
    if (!votes)
      base = p;
    votes += same_element(p, base, width) ? 1 : -1;
  }
  return votes < 12 ? NULL : base;
}

/* The default is either a single element or the corresponding element
   of an earlier vector. Only the header differs between the two. */
RWS_RETURNS_ZERO_OR_AT_LEAST(6)
RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
static size_t encode_sparse(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  bool changes,
  size_t budget,
  uint8_t* dest,
  uint8_t* scratch
) {
  rws_block_workspace* space = &w->workspace;
  size_t count = n / width;
  uint8_t id = 0;
  const uint8_t* base = changes ? rws_change_key(w, data, n, width, budget, &id) : dominant_value(data, count, width);
  if (!base)
    return 0;

  /* At most three bytes per gap, even for the last of 65,536
     integers. Together the two streams fit in the output buffer. */
  uint8_t* gaps = (uint8_t*) space->codes;
  uint8_t* end = gaps;
  uint8_t* values = (uint8_t*) space->wholes;
  uint16_t exceptions = 0;
  size_t next = 0;
  for (size_t i = 0; i < count; i++) {
    const uint8_t* p = data + i * width;
    if (same_element(p, changes ? base + i * width : base, width))
      continue;
    if (exceptions == count / 3)
      return 0;
    end = rws_encode_varint(end, i - next);
    next = i + 1;
    memcpy(values + exceptions * width, p, width);
    exceptions++;
  }
  if (!exceptions)
    return 0;

  size_t used;
  if (changes) {
    uint32_t start = (uint32_t) w->prediction.start;
    dest[0] = RWS_CHANGES_FIRST;
    dest[1] = id;
    memcpy(dest + 2, &exceptions, 2);
    memcpy(dest + 4, &start, 4);
    used = 8;
  } else {
    memcpy(dest, base, width);
    memcpy(dest + width, &exceptions, 2);
    used = width + 2;
  }
  size_t bytes = (size_t) (end - gaps);
  rws_encoding positions = { gaps, bytes, RWS_CODEC_STORED, RWS_FILTER_NONE };
  try_frame(space, &positions, gaps, bytes, bytes, RWS_FILTER_NONE, NULL, scratch);
  used += rws_encode_block_header(dest + used, bytes, &positions, NULL);
  memcpy(dest + used, positions.data, positions.size);
  used += positions.size;

  /* Identical replacements need just one element. */
  size_t size = exceptions * width;
  if (memcmp(values, values + width, size - width) == 0)
    size = width;
  return used + encode_numeric(w, values, size, width, false, dest + used, scratch);
}

/* Look for values that repeat locally but change across the block.
   Sparse exceptions to a common value also give many adjacent
   matches, but tend to start successive stretches on the same value. */
static bool sample_runs(const uint8_t* data, size_t count, unsigned width)
{
  unsigned changes = 0, repeats = 0, varying = 0;
  const uint8_t* previous = data;
  for (size_t i = 0; i < 8; i++) {
    const uint8_t* p = data + (i * (count - 17) / 7) * width;
    repeats += i && same_element(previous, p, width);
    if (repeats > 2)
      return false;
    previous = p;
    unsigned before = changes;
    for (unsigned j = 0; j < 16; j++, p += width)
      changes += !same_element(p, p + width, width);
    varying += before != changes;
    if (changes > 48)
      return false;
  }

  /* Look for boundaries throughout the block or for long runs,
     with at most one boundary in any one stretch. */
  return varying >= 6 || changes == varying;
}

RWS_TAKES(data, n) RWS_TAKES(dest, RWS_BLOCK_SIZE) RWS_TAKES(scratch, RWS_BLOCK_SIZE)
RWS_REQUIRES(n <= RWS_BLOCK_SIZE) RWS_REQUIRES(width == 4 || width == 8)
RWS_RETURNS_AT_MOST(RWS_BLOCK_SIZE)
static size_t encode_runs(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  uint8_t* dest,
  uint8_t* scratch
) {
  /* One third of a block for each stream leaves room for both
     headers. Encode lengths first, as only doubles need the upper
     half of the whole-number buffer for their packing plan. */
  uint8_t* values = (uint8_t*) w->workspace.wholes;
  uint8_t* lengths = values + RWS_BLOCK_SIZE / 2;
  size_t count = n / width;
  size_t runs = 0;
  for (size_t i = 0; i < count;) {
    RWS_BOUND(runs <= count / 3);
    if (runs == count / 3)
      return 0;
    const uint8_t* value = data + i * width;
    size_t start = i++;
    while (i < count && same_element(value, data + i * width, width))
      i++;
    uint32_t length = (uint32_t) (i - start);
    memcpy(lengths + runs * 4, &length, 4);
    memcpy(values + runs * width, value, width);
    runs++;
  }
  if (runs == 1)
    return 0;

  size_t used = encode_numeric(w, lengths, runs * 4, 4, false, dest, scratch);
  return used + encode_numeric(w, values, runs * width, width, width == 8, dest + used, scratch);
}

typedef enum block_target {
  MEASURE_PAYLOAD, /* no effect on the stream */
  EMIT_BLOCK,
  EMIT_STABLE,    /* the input may be borrowed until commit */
  EMIT_BINARY     /* no text, and so no text trial, as when measured */
} block_target;

/* Shared with the trials of fixed-width timestamp and date strings. */
size_t rws_string_planes(
  rws_block_workspace* space,
  const uint8_t* data,
  size_t n,
  size_t stride,
  uint8_t* dest
) {
  uint8_t* planes = (uint8_t*) space->codes;
  RWS_BOUND(n > 0);
  size_t at = 0;
  for (size_t j = 0; j < stride; j++)
    for (size_t i = j; i < n; i += stride)
      planes[at++] = data[i];
  dest[0] = (uint8_t) stride;
  return rws_zstd_compress(space->encoder, planes, n, dest + 1, n - 1);
}

/* What came of matching a block against the text before it. */
typedef struct prefix_trial {
  uint32_t length;    /* of that text */
  bool tried;
  bool suffices;      /* no other frame needs trying */
  rws_encoding found; /* its size is zero if there is none */
} prefix_trial;

/* The frame goes in the first buffer, which the ordinary encoding of a
   block of bytes leaves alone: it has no packed candidate. */
static void match_prefix(block_search* search, prefix_trial* prefix)
{
  uint8_t* buffer = search->writer->workspace.first;
  size_t n = search->n;
  prefix->tried = true;
  if (search->stats != NULL)
    search->stats->prefix_trials++;

  size_t header = sizeof(prefix->length);
  size_t size = rws_match_text(&search->writer->text, prefix->length, n, buffer + header, n - header);
  if (search->stats != NULL)
    search->stats->matcher_starts = rws_zstd_matcher_starts(search->writer->text.matcher);
  if (size == 0)
    return;

  /* A reader can have extra bytes from a direct raw block, which
     looks the same as text on disk. Name the exact suffix used. */
  memcpy(buffer, &prefix->length, header);
  prefix->found = (rws_encoding) { buffer, header + size, RWS_CODEC_PREFIX, RWS_FILTER_NONE };
}

/* Add a block to the text, even if it is then encoded without a prefix, so
   that the next can refer to it. After a block that a prefix won, start with
   a prefix. */
static prefix_trial start_text_block(block_search* search)
{
  rws_text_history* text = &search->writer->text;
  size_t n = search->n;
  prefix_trial prefix = { 0 };
  prefix.length = (uint32_t) text->size;
  rws_keep_text(text, search->data, n);

  if (rws_text_goes_on(text)) {
    match_prefix(search, &prefix);
    prefix.suffices = prefix.found.size != 0 && rws_text_matches_as_before(text, n, prefix.found.size);
  }
  return prefix;
}

/* Text trials only run on byte blocks. 'best' is the ordinary encoding, or
   that with a prefix if it suffices. */
static rws_encoding try_text_encodings(
  block_search* search,
  rws_encoding best,
  bool eligible,
  prefix_trial* prefix
) {
  rws_writer* w = search->writer;
  rws_block_workspace* space = &w->workspace;
  const uint8_t* data = search->data;
  size_t n = search->n;
  size_t ordinary_size = best.size;

  if (!prefix->tried && prefix->length != 0 && rws_text_may_match(&w->text, prefix->length, n, ordinary_size))
    match_prefix(search, prefix);
  if (prefix->found.size != 0)
    consider(&best, &prefix->found, n, NULL);

  /* Transpose the whole block, headers and all, when most bytes
     belong to literals of the same width. Their starting offset only
     rotates the planes. A partial row simply leaves shorter planes. */
  if (data == w->buffer && n >= RWS_FILTER_MIN_SIZE &&
      w->string_votes * w->string_stride > n / 2) {
    size_t stride = w->string_stride;
    /* The prefix frame, if it won, occupies the first buffer. */
    uint8_t* dest = spare_block(space, &best);
    size_t size = rws_string_planes(space, data, n, stride, dest);
    if (size != 0) {
      rws_encoding candidate = { dest, size + 1, RWS_CODEC_STRING_PLANES, RWS_FILTER_NONE };
      consider(&best, &candidate, n, NULL);
    }
  }

  /* Skip blocks already near 16 bytes per key. For string planes the
     first byte gives the stride, including the two literal header bytes. */
  if (w->policy.try_hex && eligible && n >= RWS_FILTER_MIN_SIZE &&
      data == w->buffer && best.size > n * 2 / 5 &&
      (best.codec != RWS_CODEC_STRING_PLANES || best.size * best.data[0] > n * 33 / 2)) {
    uint8_t* dest = spare_block(space, &best);
    size_t size = encode_hex(space, data, n, dest);
    if (size) {
      rws_encoding candidate = { dest, size, RWS_CODEC_HEX, RWS_FILTER_NONE };
      consider(&best, &candidate, n, NULL);
    }
  }

  /* Prefixes already use level 6, but the independent frame can still
     beat a prefix that saves a tenth on the ordinary frame (#494).
     Require an eighth from a prefix or a sixteenth from a specialized
     string layout to skip it. */
  size_t margin = best.codec == RWS_CODEC_PREFIX ? 8 : 16;
  if (!prefix->suffices && eligible && w->policy.text_zstd && best.size * margin > ordinary_size * (margin - 1)) {
    uint8_t* dest = spare_block(space, &best);
    if (search->stats != NULL)
      search->stats->text_trials++;
    size_t size = rws_zstd_text(space->encoder, data, n, dest, n);
    if (size) {
      rws_encoding candidate = { dest, size, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
      /* Both frames have the same header at equal sizes. Prefer the
         one that needs no prefix history on read. */
      if (best.codec == RWS_CODEC_PREFIX && size == best.size)
        best = candidate;
      else
        consider(&best, &candidate, n, NULL);
    }
  }

  bool won = best.codec == RWS_CODEC_PREFIX;
  if (prefix->tried && !prefix->suffices)
    rws_text_compared(&w->text, n, won ? best.size : ordinary_size, won);
  else if (prefix->suffices && !won)
    rws_forget_win(&w->text);
  return best;
}

/* Start with the ordinary encodings and update the trial that the next
   full block can follow. Later filters can invalidate it. Return whether
   the run sample also warrants trying a run-length block. */
RWS_REQUIRES(search->trial == 0 || search->n == RWS_BLOCK_SIZE)
RWS_REQUIRES(search->plan == 0 || search->width == 4 || search->width == 8)
static bool try_ordinary_block(block_search* search, bool eligible, bool text)
{
  rws_writer* w = search->writer;
  rws_block_workspace* space = &w->workspace;
  rws_diagnostics* stats = search->stats;
  block_trial* trial = search->trial;
  const uint8_t* data = search->data;
  size_t n = search->n;
  unsigned width = search->width;
  const rws_packing* plan = search->plan;
  bool recent = recent_trial(trial);
  bool follow = recent && trial->packed && plan != NULL;

  /* Keep this candidate for the full comparison if the trial fails.
     Only a frame smaller than the input can win. */
  uint8_t* buffer = space->first;
  size_t plain_size = 0;
  if (w->policy.mode != RWS_COMPACT && width == 8 && plan == NULL && repeated_doubles(data, n))
    plain_size = rws_zstd_compress(space->encoder, data, n, buffer, n);
  rws_encoding plain = { buffer, plain_size, RWS_CODEC_ZSTD, RWS_FILTER_NONE };

  bool use_plain = plain.size != 0 && recent && trial->plain && plain_like_trial(w, trial, data, &plain);
  prefix_trial prefix = { 0 };
  if (text)
    prefix = start_text_block(search);

  rws_encoding ordinary;
  if (prefix.suffices) {
    ordinary = prefix.found;
  } else {
    ordinary = use_plain ? plain : encode_block(w, stats, data, n, width, trial, follow, plan, &plain);
    if (text && stats != NULL)
      stats->ordinary_trials++;
  }
  if (width == 1)
    ordinary = try_text_encodings(search, ordinary, eligible, &prefix);
  choose_block(search, ordinary, plan);

  if (follow && !packed_like_trial(trial, &search->best, best_size(search))) {
    follow = false;
    ordinary = encode_block(w, stats, data, n, width, trial, follow, plan, &plain);
    choose_block(search, ordinary, plan);
  }

  /* The unshuffled frame is independent of whether the block packed.
     Use a buffer that the winner no longer needs. It comes after the
     packed trial's fallback, which would replace it, and a frame that
     wins ends that trial. */
  bool runs = w->policy.try_rle && rws_is_element_width(width) && n >= RWS_FILTER_MIN_SIZE &&
              sample_runs(data, n / width, width);
  uint8_t* dest = spare_block(space, &search->best);
  bool unshuffled = rws_is_element_width(width) && try_unshuffled(w, data, n, width) &&
                    (runs || try_plain_frame(data, n, width, search->best.size));
  if (unshuffled && !runs && w->policy.plain_frames == RWS_FULL &&
      sample_loses(space->encoder, data, n, width, best_size(search), dest)) {
    unshuffled = false;
    if (stats != NULL)
      stats->plain_skipped++;
  }
  if (unshuffled) {
    if (stats != NULL && width == 8)
      stats->plain_trials++;
    size_t bytes = rws_zstd_compress(space->encoder, data, n, dest, rws_trial_room(best_size(search), n));
    rws_encoding frame = { dest, bytes, RWS_CODEC_ZSTD, RWS_FILTER_NONE };
    if (frame.size != 0 && block_size(n, &frame, plan) < best_size(search)) {
      follow = false;
      choose_block(search, frame, plan);
    }
  }

  if (use_plain || follow) {
    trial->age++;
  } else if (trial != NULL) {
    trial->data = data;
    trial->packed = rws_is_pack_filter(search->best.filter);
    trial->plain = plain.size != 0 && search->best.data == plain.data;
    trial->codec = search->best.codec;
    trial->packed_size = trial->packed ? rws_packed_size(n / width, plan->bits) : 0;
    trial->size = best_size(search);
    trial->probe = 0;
    trial->age = 0;
  }
  return runs;
}

/* A little padding can give Zstandard whole bytes to match. Try only
   if compressing already beats straight packing on this block. 'plan' is
   the plan the search started with, and not that of its outliers. */
static void try_alignment(block_search* search, const rws_packing* plan)
{
  rws_writer* w = search->writer;
  const uint8_t* data = search->data;
  size_t n = search->n;
  if (!w->policy.try_aligned || !plan || n < RWS_FILTER_MIN_SIZE ||
      plan->bits < 5 || plan->bits >= 16 || plan->bits == 8 ||
      search->best.size >= rws_packed_size(n / 8, plan->bits))
    return;

  /* rws_pack() takes the integers of the plan from wholes, which the
     trials that run before this one in compact mode have written over.
     Planning again gives the same plan and puts them back. */
  rws_packing aligned = *plan;
  if (w->policy.mode == RWS_COMPACT && !rws_pack_plan(data, n, 8, &aligned, w->workspace.wholes))
    return;

  aligned.bits = aligned.bits < 8 ? 8 : 16;
  if (search->stats != NULL)
    search->stats->aligned_trials++;
  trial_buffers buffers = spare_buffers(search);
  size_t size = compress_aligned(w, data, n, &aligned, buffers.block, buffers.frame, search->best.size);
  rws_encoding candidate = { buffers.frame, size, RWS_CODEC_ZSTD, RWS_FILTER_PACK8 };
  if (size && block_size(n, &candidate, &aligned) < best_size(search)) {
    choose_block(search, candidate, &aligned);
    search->plan = plan;
  }
}

static void try_alternative_packing(block_search* search)
{
  rws_writer* w = search->writer;
  rws_block_workspace* space = &w->workspace;
  const uint8_t* data = search->data;
  size_t n = search->n;
  const rws_packing* plan = search->plan;
  block_trial* trial = search->trial;

  /* The original plan's integers are still in wholes. Outlier planning
     and the block filters reuse that space. */
  if (w->policy.try_decimal_prediction && n / 8 >= 4096 && plan && plan->exponent && plan->n_special <= 1) {
    trial_buffers buffers = spare_buffers(search);
    size_t size = rws_encode_decimal_prediction(w, data, n, plan, buffers.block, buffers.frame);
    if (size) {
      rws_encoding candidate = { buffers.block, size, RWS_CODEC_STORED, RWS_FILTER_PREDICT8 };
      /* In balanced mode a marginal win need not displace the
         packed trial or pay for division on every value at load. */
      size_t budget = best_size(search);
      if (w->policy.mode == RWS_BALANCED)
        budget -= budget / 16;
      if (block_size(n, &candidate, NULL) < budget) {
        choose_block(search, candidate, NULL);
        if (trial != NULL)
          *trial = (block_trial) { 0 };
      }
    }
  }

  rws_packing* alternative = &search->alternative;
  search->have_alternative = w->policy.mode != RWS_FAST &&
                             rws_plan_outliers(data, n, plan, alternative, space->wholes);
  if (w->policy.try_grid && n >= RWS_FILTER_MIN_SIZE && !plan && !search->have_alternative &&
      rws_exact_division()) {
    bool grid = rws_plan_grid(space, w->policy.try_patches, data, n, alternative, &search->grid_patches);
    search->have_alternative = grid && !search->grid_patches;
  }
  if (!search->have_alternative)
    return;

  trial_buffers buffers = spare_buffers(search);
  rws_pack(data, n, 8, alternative, space->wholes, space->codes, buffers.block);
  size_t size = rws_packed_size(n / 8, alternative->bits);
  rws_encoding candidate = { buffers.block, size, RWS_CODEC_STORED, RWS_FILTER_PACK8 };
  size_t compressed = rws_zstd_compress(space->encoder, buffers.block, size, buffers.frame, RWS_BLOCK_SIZE + space->frame_extra);
  if (compressed != 0) {
    rws_encoding smaller = { buffers.frame, compressed, RWS_CODEC_ZSTD, RWS_FILTER_PACK8 };
    consider(&candidate, &smaller, n, alternative);
  }
  if (block_size(n, &candidate, alternative) < best_size(search)) {
    choose_block(search, candidate, alternative);
    search->plan = alternative;
    /* The next block must try its own scale. */
    if (trial != NULL)
      *trial = (block_trial) { 0 };
  }
}

RWS_REQUIRES(search->n >= RWS_FILTER_MIN_SIZE) RWS_REQUIRES(search->width == 4 || search->width == 8)
static void try_local_filters(block_search* search)
{
  rws_writer* w = search->writer;
  rws_block_workspace* space = &w->workspace;
  const uint8_t* data = search->data;
  size_t n = search->n;
  unsigned width = search->width;
  rws_diagnostics* stats = search->stats;
  block_trial* trial = search->trial;
  const rws_packing* plan = search->plan;

  /* The digits alone take more than two bits per value where the values
     have use for a scale each. */
  if (w->policy.try_scales && width == 8 && !plan && !search->have_alternative && best_size(search) > n / 32) {
    if (stats != NULL)
      stats->scale_trials++;
    uint8_t* dest = candidate_buffer(search);
    size_t size = rws_encode_scales(space, data, n, dest);
    consider_filter(search, dest, size, RWS_FILTER_SCALES8, trial);
  }

  /* Keep the normal winner intact while testing a block-local alternative. */
  if (w->policy.try_delta) {
    uint8_t* dest = candidate_buffer(search);
    /* Preserve the balanced sample's savings target on the payload alone. */
    size_t budget = search->best.size;
    if (w->policy.try_delta == RWS_FULL)
      budget += search->length;
    size_t size = rws_encode_delta(space, stats, w->policy.try_delta, data, n, width, plan, budget, dest);
    unsigned filter = width == 4 ? RWS_FILTER_DELTA4 : RWS_FILTER_DELTA8;
    consider_filter(search, dest, size, filter, trial);
  }

  if (w->policy.try_patches) {
    uint8_t* dest = candidate_buffer(search);
    size_t budget = best_size(search);
    const rws_packing* grid = search->grid_patches ? &search->alternative : NULL;
    size_t size = rws_encode_patches(space, stats, data, n, width, grid, budget, dest);
    unsigned filter = width == 4 ? RWS_FILTER_PATCHES4 : RWS_FILTER_PATCHES8;
    consider_filter(search, dest, size, filter, trial);
  }
}

/* After this many blocks in a row that a trial lost, blocks are passed
   over: see rws_trial_due(). */
#define TRIAL_LOSSES 3

/* the most blocks passed over between two that are tried: two to this power */
#define TRIAL_WAIT_BITS 4

/*
 * Whether to run on this block the trial that 'b' counts for: numeric
 * prediction, the column trial or the derived plans. Each chooses what
 * to try on a sample of the block, or without looking at it, and trying
 * it is applying it to every row and compressing what is left, which
 * takes far longer. Where the block is small without it, as a column
 * that holds one amount on nearly every row is, the trial loses, and so
 * does that of the next block, which tries mostly the same. So after
 * TRIAL_LOSSES blocks in a row that lost, 1, 2, 4 and so on up to 16
 * blocks are passed over before each further block that is tried, until
 * one wins. A block that the trial finds nothing to compress for costs
 * little, and says nothing of the next: it leaves the count as it is.
 * tools/columns.md has more.
 *
 * The counts are kept with what else predicts the vector, which measuring
 * leaves as it found it: the blocks of a vector that is measured and then
 * written are tried alike.
 */
bool rws_trial_due(rws_backoff* b, rws_diagnostics* stats, unsigned waited)
{
  if (b->wait == 0)
    return true;

  b->wait--;
  if (stats != NULL)
    stats->values[waited]++;
  return false;
}

void rws_trial_tried(rws_backoff* b, bool won, rws_diagnostics* stats, unsigned lost)
{
  if (won) {
    b->lost = 0;
    return;
  }

  if (b->lost < TRIAL_LOSSES + TRIAL_WAIT_BITS)
    b->lost++;
  if (b->lost >= TRIAL_LOSSES)
    b->wait = 1u << (b->lost - TRIAL_LOSSES);
  if (stats != NULL)
    stats->values[lost]++;
}

RWS_REQUIRES(search->n >= RWS_FILTER_MIN_SIZE) RWS_REQUIRES(search->width == 4 || search->width == 8)
static void try_prediction_filters(block_search* search)
{
  rws_writer* w = search->writer;
  const uint8_t* data = search->data;
  size_t n = search->n;
  unsigned width = search->width;
  unsigned column = width == 4 ? RWS_FILTER_COLUMNS4 : RWS_FILTER_COLUMNS8;
  rws_diagnostics* stats = search->stats;
  if (w->prediction.key_rows && rws_trial_due(&w->prediction.predict_backoff, stats, RWS_STAT_predict_waited)) {
    bool tried;
    trial_buffers buffers = spare_buffers(search);
    size_t current = search->best.size, budget = best_size(search);
    size_t size = rws_encode_prediction(w, stats, data, n, width, current, budget, buffers.block, buffers.frame, &tried);
    unsigned filter = width == 4 ? RWS_FILTER_PREDICT4 : RWS_FILTER_PREDICT8;
    consider_filter(search, buffers.block, size, filter, NULL);

    bool won = size != 0 && search->best.data == buffers.block;
    if (tried)
      rws_trial_tried(&w->prediction.predict_backoff, won, stats, RWS_STAT_predict_lost);
  }
  if (w->prediction.column_rows && rws_trial_due(&w->prediction.column_backoff, stats, RWS_STAT_column_waited)) {
    bool tried;
    trial_buffers buffers = spare_buffers(search);
    size_t size = rws_encode_columns(w, data, n, width, best_size(search), buffers.block, buffers.frame, &tried);
    consider_filter(search, buffers.block, size, column, NULL);

    bool won = size != 0 && search->best.data == buffers.block;
    if (tried)
      rws_trial_tried(&w->prediction.column_backoff, won, stats, RWS_STAT_column_lost);
  }
  if (w->prediction.derived_rows && rws_trial_due(&w->prediction.derived_backoff, stats, RWS_STAT_derived_waited)) {
    bool tried, tried_sum;
    uint8_t* dest = spare_block(&w->workspace, &search->best);
    size_t size = rws_encode_derived(w, data, n, width, dest, &tried);
    consider_filter(search, dest, size, column, NULL);
    bool won = size != 0 && search->best.data == dest;

    dest = spare_block(&w->workspace, &search->best);
    size = rws_encode_sums(w, data, n, width, dest, &tried_sum);
    consider_filter(search, dest, size, column, NULL);
    won = won || (size != 0 && search->best.data == dest);

    if (tried || tried_sum)
      rws_trial_tried(&w->prediction.derived_backoff, won, stats, RWS_STAT_derived_lost);
  }
  if (w->prediction.logarithms.key) {
    uint8_t* dest = spare_block(&w->workspace, &search->best);
    size_t size = rws_encode_logarithms(w, data, n, width, dest);
    consider_filter(search, dest, size, column, NULL);
  }

  if (width != 8 || search->plan != NULL)
    return;

  if (w->policy.try_float32) {
    trial_buffers buffers = spare_buffers(search);
    /* Differences won most blocks of real grids. The keys themselves won
       some where time was the fastest dimension, for under 2% overall
       and about as much time again as the differences (tools/float32.md). */
    bool try_keys = w->policy.mode == RWS_COMPACT;
    /* A column measured against its coding is held to the margin of the
       blocks that it would have without a lattice, so what a lattice
       saves on them is counted. */
    rws_sample_savings* savings = w->prediction.sample_savings;
    size_t before = best_size(search);
    size_t plain = 0;
    size_t size = rws_encode_float32(
      &w->workspace,
      data,
      n,
      try_keys,
      w->policy.try_float32_lattice,
      &w->prediction.float32,
      w->policy.try_float32_strides,
      best_size(search),
      savings ? &plain : NULL,
      buffers.block,
      buffers.frame
    );
    consider_filter(search, buffers.block, size, RWS_FILTER_FLOAT32, search->trial);

    size_t after = best_size(search);
    if (savings && after < before && buffers.block[0] == RWS_FLOAT32_LATTICE)
      search->without_lattice = plain && after - size + plain < before ? after - size + plain : before;
  }

  /* Float32 has the same steps in half the bytes, and differences of the
     doubles took nothing more off real floats (tools/prediction.md). */
  if (w->policy.try_ordered && search->best.filter != RWS_FILTER_FLOAT32) {
    uint8_t* dest = spare_block(&w->workspace, &search->best);
    size_t size = rws_encode_ordered(w, stats, data, n, best_size(search), dest);
    consider_filter(search, dest, size, RWS_FILTER_PREDICT8, search->trial);
  }
}

/* A palette takes little to make and is given up at the first value too many
   for it to be smaller than the winner so far. So it comes after the trials
   whose winners leave it the least room: see tools/palette.md. */
RWS_REQUIRES(search->n >= RWS_FILTER_MIN_SIZE) RWS_REQUIRES(search->width == 4 || search->width == 8)
static void try_palette(block_search* search)
{
  rws_writer* w = search->writer;
  size_t without = search->without_lattice;
  if (w->policy.try_palette) {
    unsigned width = search->width;
    uint8_t* dest = candidate_buffer(search);
    /* What a lattice saves is counted from the smallest block without it,
       which can be a palette that the lattice beats. */
    size_t budget = without ? without : best_size(search);
    size_t size = rws_encode_palette(&w->workspace, search->stats, search->data, search->n, width, budget, dest);
    unsigned filter = width == 4 ? RWS_FILTER_PALETTE4 : RWS_FILTER_PALETTE8;
    consider_filter(search, dest, size, filter, search->trial);

    rws_encoding palette = { dest, size, RWS_CODEC_STORED, filter };
    if (without && size && block_size(search->n, &palette, NULL) < without)
      without = block_size(search->n, &palette, NULL);
  }
  if (without)
    w->prediction.sample_savings->lattice += without - best_size(search);
}

RWS_REQUIRES(search->width == 4 || search->width == 8)
static void try_sparse_filters(block_search* search, bool runs)
{
  rws_writer* w = search->writer;
  const uint8_t* data = search->data;
  size_t n = search->n;
  unsigned width = search->width;
  if (search->best.size && w->policy.try_dominant) {
    trial_buffers buffers = spare_buffers(search);
    size_t size = encode_sparse(w, data, n, width, false, best_size(search), buffers.block, buffers.frame);
    unsigned filter = width == 4 ? RWS_FILTER_DOMINANT4 : RWS_FILTER_DOMINANT8;
    consider_filter(search, buffers.block, size, filter, NULL);
  }
  if (search->best.size && w->policy.try_changes && w->prediction.derived_rows) {
    trial_buffers buffers = spare_buffers(search);
    size_t size = encode_sparse(w, data, n, width, true, best_size(search), buffers.block, buffers.frame);
    unsigned filter = width == 4 ? RWS_FILTER_COLUMNS4 : RWS_FILTER_COLUMNS8;
    consider_filter(search, buffers.block, size, filter, NULL);
  }

  /* A column already predicted from its neighbours seldom improves
     enough to pay for compressing two more streams. */
  if (runs && search->best.filter != RWS_FILTER_COLUMNS4 && search->best.filter != RWS_FILTER_COLUMNS8) {
    trial_buffers buffers = spare_buffers(search);
    size_t size = encode_runs(w, data, n, width, buffers.block, buffers.frame);
    unsigned filter = width == 4 ? RWS_FILTER_RLE4 : RWS_FILTER_RLE8;
    consider_filter(search, buffers.block, size, filter, NULL);
  }
}

/* What the chosen block needs of a reader. */
static rws_features needed_versions(const block_search* search)
{
  const rws_writer* w = search->writer;
  const rws_encoding* best = &search->best;
  rws_features needed = rws_block_version(best, search->plan);
  if (rws_has_feature(needed, RWS_VERSION_DERIVED) &&
      rws_derived_reaches_past(&w->histories, best->data, search->n / search->width))
    rws_add_feature(&needed, RWS_VERSION_LONG_KEYS);
  return needed;
}

static void emit_block(const block_search* search, bool stable, bool passes, bool split)
{
  rws_writer* w = search->writer;
  rws_block_workspace* space = &w->workspace;
  rws_diagnostics* stats = search->stats;
  const uint8_t* data = search->data;
  size_t n = search->n;
  const rws_encoding* best = &search->best;
  size_t length = search->length;
  rws_add_features(&w->versions, needed_versions(search));
  if (passes)
    pass_prefix_run(w, best->filter == RWS_FILTER_NONE);
  if (stats != NULL) {
    account_block(w, stats, data, best, best_size(search));
    if ((search->plan != NULL || search->have_alternative) && !rws_is_pack_filter(best->filter))
      stats->values[RWS_STAT_pack_lost]++;
  }

  if (best->data == data) {
    rws_writer_write(w, search->header, length);
    if (stable && rws_writer_borrows(w, n))
      rws_writer_borrow(w, data, n);
    else
      rws_writer_write(w, data, n);
  } else {
    /* A losing split preserved the winner with room for its header. */
    uint8_t* start = split ? space->split : space->work + (best->data - space->work) - length;
    memcpy(start, search->header, length);
    rws_writer_write(w, start, length + best->size);
  }
}

/* ---- measured blocks ---- */

/* The most memory that measured blocks take, both a power of two times
   RWS_BLOCK_SIZE: a literal that takes more is made again when it is
   written. A writer keeps no more than the second between vectors. */
#define MAX_MEASURED (64 * 1024 * 1024)
#define KEEP_MEASURED (4 * 1024 * 1024)

/* From here until rws_forget_measured(), measuring the whole of 'data',
   which has to be stable, keeps its blocks for rws_compress_payload(). */
void rws_measure_literal(rws_writer* w, const void* data, size_t n)
{
  rws_measured* m = &w->measured;
  m->complete = false;
  /* counters are of the blocks as they are made */
  m->data = w->stats == NULL ? data : NULL;
  m->n = n;
}

void rws_forget_measured(rws_writer* w)
{
  rws_measured* m = &w->measured;
  m->data = NULL;
  m->complete = false;
  if (m->capacity > KEEP_MEASURED) {
    free(m->bytes);
    m->bytes = NULL;
    m->size = 0;
    m->capacity = 0;
  }
}

static bool start_recording(rws_writer* w, const void* data, size_t n, unsigned width)
{
  rws_measured* m = &w->measured;
  if (m->data == NULL || m->data != data || m->n != n || !rws_is_element_width(width))
    return false;

  m->width = width;
  m->recording = true;
  m->complete = false;
  m->unfiltered = false;
  m->versions = RWS_NO_FEATURES;
  m->prediction = w->prediction;
  m->size = 0;
  m->n_spans = 0;
  return true;
}

/* The record only saves time. Without the memory for it, the literal is
   made again. */
RWS_TAKES(data, n)
static void record_bytes(rws_measured* m, const void* data, size_t n)
{
  size_t limit = m->limit ? m->limit : MAX_MEASURED;
  if (!m->recording || m->size > limit || n > limit - m->size) {
    m->recording = false;
    return;
  }

  RWS_BOUND(m->size <= RWS_ROOM(m->bytes));
  size_t needed = m->size + n;
  if (needed > m->capacity) {
    size_t capacity = m->capacity == 0 ? RWS_BLOCK_SIZE : m->capacity;
    while (capacity < needed)
      capacity *= 2;
    uint8_t* bytes = realloc(m->bytes, capacity);
    if (bytes == NULL) {
      m->recording = false;
      return;
    }
    m->capacity = capacity;
    m->bytes = bytes;
  }
  memcpy(m->bytes + m->size, data, n);
  m->size = needed;
}

/* The next 'n' bytes are those of the vector. */
RWS_TAKES(data, n)
static void record_span(rws_measured* m, const void* data, size_t n)
{
  if (!m->recording)
    return;

  RWS_BOUND(m->n_spans <= m->span_capacity);
  if (m->n_spans == m->span_capacity) {
    size_t capacity = m->span_capacity == 0 ? 16 : 2 * m->span_capacity;
    rws_borrowed* spans = realloc(m->spans, capacity * sizeof(*spans));
    if (spans == NULL) {
      m->recording = false;
      return;
    }
    m->span_capacity = capacity;
    m->spans = spans;
  }
  m->spans[m->n_spans++] = (rws_borrowed) { m->size, data, n };
}

/* What emit_block() would write. */
static void record_block(const block_search* search)
{
  rws_measured* m = &search->writer->measured;
  const rws_encoding* best = &search->best;
  rws_add_features(&m->versions, needed_versions(search));
  m->unfiltered |= best->filter == RWS_FILTER_NONE;
  record_bytes(m, search->header, search->length);
  if (best->data == search->data)
    record_span(m, best->data, best->size);
  else
    record_bytes(m, best->data, best->size);
}

static void record_split(rws_measured* m, const split_blocks* split)
{
  size_t start = 0;
  for (size_t i = 0; i < split->count; i++) {
    const rws_borrowed* span = &split->spans[i];
    size_t offset = span->offset;
    check_span_offset(start, offset, split->size);
    record_bytes(m, split->children + start, offset - start);
    record_span(m, span->data, span->n);
    start = offset;
  }
  record_bytes(m, split->children + start, split->size - start);
  m->unfiltered |= split->unfiltered;
}

/* Whether two literals have the same predictors to choose from. What the
   samples saved and the tables cost has no part in making a block. */
static bool same_backoff(const rws_backoff* a, const rws_backoff* b)
{
  return a->lost == b->lost && a->wait == b->wait;
}

static bool same_prediction(const rws_prediction* a, const rws_prediction* b)
{
  return a->key_rows == b->key_rows &&
         a->column_rows == b->column_rows &&
         a->derived_rows == b->derived_rows &&
         same_backoff(&a->predict_backoff, &b->predict_backoff) &&
         same_backoff(&a->column_backoff, &b->column_backoff) &&
         same_backoff(&a->derived_backoff, &b->derived_backoff) &&
         a->lookup_tried == b->lookup_tried &&
         memcmp(a->lookup, b->lookup, sizeof(a->lookup)) == 0 &&
         a->float32.count == b->float32.count &&
         memcmp(a->float32.strides, b->float32.strides, a->float32.count * sizeof(a->float32.strides[0])) == 0 &&
         a->recycled.subtract == b->recycled.subtract &&
         a->recycled.divide == b->recycled.divide &&
         a->recycled.step == b->recycled.step &&
         a->recycled.entries == b->recycled.entries &&
         a->recycled.key == b->recycled.key &&
         a->logarithms.key == b->logarithms.key &&
         a->logarithms.function == b->logarithms.function &&
         a->logarithms.lag == b->logarithms.lag &&
         a->logarithms.rows == b->logarithms.rows;
}

/* Write the blocks that measuring the literal made. Returns false if there
   are none, or if they are not those that would be made now. */
static bool replay_measured(rws_writer* w, const void* data, size_t n, unsigned width)
{
  rws_measured* m = &w->measured;
  if (!m->complete || m->data != data || m->n != n || m->width != width ||
      !same_prediction(&m->prediction, &w->prediction))
    return false;

  rws_writer_progress(w, n);
  m->complete = false;
  m->replayed += n;
  w->payload_size = m->size;
  for (size_t i = 0; i < m->n_spans; i++)
    w->payload_size += m->spans[i].n;
  rws_add_features(&w->versions, m->versions);
  pass_prefix_run(w, m->unfiltered);
  write_spans(w, m->bytes, m->size, m->spans, m->n_spans);
  return true;
}

/* ---- the parts of a layout ---- */

void rws_forget_parts(rws_writer* w)
{
  rws_measured_parts* kept = &w->parts;
  kept->data = NULL;
  kept->size = 0;
  if (kept->capacity > KEEP_MEASURED) {
    free(kept->bytes);
    kept->bytes = NULL;
    kept->capacity = 0;
  }
  if (kept->part.capacity > KEEP_MEASURED) {
    free(kept->part.bytes);
    kept->part.bytes = NULL;
    kept->part.size = 0;
    kept->part.capacity = 0;
  }
}

/* As rws_measure_literal(): counters are of the blocks as they are made. */
void rws_start_parts(rws_writer* w, const void* data, size_t n, size_t rows)
{
  rws_measured_parts* kept = &w->parts;
  kept->data = w->stats == NULL ? data : NULL;
  kept->n = n;
  kept->rows = rows;
  kept->start = 0;
  kept->unfiltered = false;
  kept->versions = RWS_NO_FEATURES;
  kept->size = 0;
}

/* The record only saves time, as that of a literal does. */
RWS_TAKES(data, n)
static bool keep_part_bytes(rws_measured_parts* kept, const void* data, size_t n, size_t limit)
{
  if (kept->size > limit || n > limit - kept->size)
    return false;

  RWS_BOUND(kept->size <= RWS_ROOM(kept->bytes));
  size_t needed = kept->size + n;
  if (needed > kept->capacity) {
    size_t capacity = kept->capacity == 0 ? RWS_BLOCK_SIZE : kept->capacity;
    while (capacity < needed)
      capacity *= 2;
    uint8_t* bytes = realloc(kept->bytes, capacity);
    if (bytes == NULL)
      return false;
    kept->capacity = capacity;
    kept->bytes = bytes;
  }
  memcpy(kept->bytes + kept->size, data, n);
  kept->size = needed;
  if (kept->size > kept->most)
    kept->most = kept->size;
  return true;
}

static void swap_measured(rws_measured* a, rws_measured* b)
{
  rws_measured other = *a;
  *a = *b;
  *b = other;
}

size_t rws_part_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  rws_measured_parts* kept = &w->parts;
  if (kept->data == NULL)
    return rws_payload_cost(w, data, n, width, SIZE_MAX);

  /* The part is measured as the literal of its own that it is written as,
     and the blocks of the matrix's own literal stay as they are. The two
     records change places, so that the writer owns each of them once
     wherever measuring ends the write: see rws_writer_poll(). */
  swap_measured(&w->measured, &kept->part);
  w->measured.limit = kept->part.limit;
  w->measured.complete = false;
  w->measured.data = data;
  w->measured.n = n;
  size_t cost = rws_payload_cost(w, data, n, width, SIZE_MAX);
  swap_measured(&w->measured, &kept->part);

  /* a block left as it is has its bytes in the part, which goes */
  const rws_measured* m = &kept->part;
  size_t limit = w->measured.limit ? w->measured.limit : MAX_MEASURED;
  bool whole = m->complete;
  size_t size = m->size;
  const uint8_t* bytes = m->bytes;
  size_t start = 0;
  for (size_t i = 0; i < m->n_spans && whole; i++) {
    const rws_borrowed* span = &m->spans[i];
    size_t offset = span->offset;
    check_span_offset(start, offset, size);
    whole = keep_part_bytes(kept, bytes + start, offset - start, limit) &&
      keep_part_bytes(kept, span->data, span->n, limit);
    start = offset;
  }
  whole = whole && keep_part_bytes(kept, bytes + start, size - start, limit);
  if (!whole) {
    kept->data = NULL;
    return cost;
  }
  kept->unfiltered |= m->unfiltered;
  rws_add_features(&kept->versions, m->versions);
  return cost;
}

/* The blocks of the rows only save time, and only if the rows win. The
   blocks of the literal that the rows have to beat are kept as well, so
   rows that end near the literal would have the matrix take twice its
   size in blocks, half of them for nothing. Rows that are behind keep no
   more than a writer keeps between vectors: the blocks kept start over
   after them, and the rows before those are made again if the rows win
   after all. */
void rws_doubt_parts(rws_writer* w, size_t done)
{
  rws_measured_parts* kept = &w->parts;
  if (kept->data == NULL || kept->size <= KEEP_MEASURED)
    return;

  kept->start = done;
  kept->unfiltered = false;
  kept->versions = RWS_NO_FEATURES;
  kept->size = 0;
}

bool rws_replay_parts(rws_writer* w, const void* data, size_t n, size_t rows, size_t done)
{
  rws_measured_parts* kept = &w->parts;
  if (kept->data == NULL || kept->data != data || kept->n != n || kept->rows != rows || kept->start != done)
    return false;

  rws_writer_progress(w, n - done);
  kept->replayed += n - done;
  rws_add_features(&w->versions, kept->versions);
  pass_prefix_run(w, kept->unfiltered);
  rws_writer_write(w, kept->bytes, kept->size);
  return true;
}

/*
 * Return the stored size of a block, including its header. Matrix
 * measurements share the search and its inter-block trial decisions.
 *
 * 'trial' is what the full blocks of one payload hand on to each other,
 * all zero ahead of the first, or NULL for any other block. The blocks
 * stay where they are for as long as it is handed on. A block is
 * tried every way, and is then the trial for those after it, unless it
 * follows a trial that packing or plain compression won. Repeated doubles
 * that still do not pack can skip shuffling if plain_like_trial() agrees.
 * A block following one that packed is only packed, and is
 * tried every way after all if it is not like the block of the trial,
 * going by packs_like_trial() before it is packed and by
 * packed_like_trial() after.
 *
 * Packing is looked at for every block, whichever way won the trial. A
 * vector whose blocks are of two kinds would otherwise grow by half. It is
 * not always gone through with: a block that shuffling has made far
 * smaller than packing made one like it not long ago is left at that, as
 * may_lose_like_before() has it.
 *
 * So the blocks that are tried every way are the first of a payload, those
 * that are not like the one before them, and one in RWS_TRIAL_INTERVAL of
 * the rest: a trial holds for the blocks right after it, and no further,
 * whatever they are. A change between the samples can leave blocks
 * larger than they need be until the next trial.
 */
RWS_TAKES(data, n) RWS_TAKES(trial, 1) RWS_REQUIRES(n <= RWS_BLOCK_SIZE)
RWS_REQUIRES(trial == 0 || n == RWS_BLOCK_SIZE)
static size_t process_block(
  rws_writer* w,
  const uint8_t* data,
  size_t n,
  unsigned width,
  block_trial* trial,
  block_target target
) {
  rws_block_workspace* space = &w->workspace;
  bool emit = target != MEASURE_PAYLOAD;
  bool stable = target == EMIT_STABLE;
  bool recording = !emit && w->measured.recording;
  rws_diagnostics* stats = emit ? w->stats : NULL;
  RWS_BOUND(emit || stats == NULL);
  if (emit) {
    rws_writer_progress(w, n);
  } else {
    rws_writer_poll(w);
    if (w->stats != NULL)
      w->stats->measured_blocks++;
  }

  /* Only a block that is emitted joins, ends or is passed over by the
     prefix run: see pass_prefix_run(). */
  size_t payload_bytes = data == w->buffer ? w->payload_bytes : stable || target == EMIT_BINARY ? n : 0;
  bool eligible = emit && text_block(payload_bytes, n, width);
  bool text = w->policy.try_prefix && !stable && eligible && n >= RWS_PREFIX_MIN_SIZE;
  bool passes = emit && !text;

  rws_packing packing;
  if (is_constant(data, n, width) && rws_pack_plan(data, width, width, &packing, space->wholes) && packing.bits == 0) {
    /* the header says what the element is, and nothing follows it */
    uint8_t header[RWS_BLOCK_HEADER_MAX];
    rws_encoding constant = { data, 0, RWS_CODEC_STORED, width == 4 ? RWS_FILTER_PACK4 : RWS_FILTER_PACK8 };
    size_t bytes = rws_encode_block_header(header, n, &constant, &packing);
    if (stats != NULL) {
      account_block(w, stats, data, &constant, bytes);
      if (packing.exponent != 0)
        stats->values[RWS_STAT_decimal_plans]++;
    }
    if (emit)
      rws_writer_write(w, header, bytes);
    else if (recording)
      record_bytes(&w->measured, header, bytes);
    if (passes)
      pass_prefix_run(w, constant.filter == RWS_FILTER_NONE);

    if (recent_trial(trial))
      trial->age++;
    return bytes;
  }

  /* Trials skip candidates on later blocks, including individual planes. */
  if (w->policy.mode == RWS_COMPACT)
    trial = NULL;

  /* planned once, for a block that is looked at twice */
  const rws_packing* plan = NULL;
  if (rws_is_element_width(width) && rws_pack_plan(data, n, width, &packing, space->wholes))
    plan = &packing;
  RWS_BOUND(plan == NULL || width == 4 || width == 8);

  if (stats != NULL && rws_is_element_width(width)) {
    if (plan == NULL)
      stats->values[packing.failure]++;
    else if (packing.exponent != 0)
      stats->values[RWS_STAT_decimal_plans]++;
  }

  size_t records = 0;
  if (emit && w->records != NULL && data == w->buffer && width == 1) {
    if (stats != NULL)
      w->records->stats = *stats;
    records = encode_records(w, n, stats != NULL ? &w->records->stats : NULL);
  }

  block_search search = {
    .writer = w,
    .n = n,
    .data = data,
    .width = width,
    .trial = trial,
    .stats = stats,
    .plan = plan
  };
  bool runs = try_ordinary_block(&search, eligible, text);
  size_t first = best_size(&search);
  if (width == 8) {
    if (w->policy.mode != RWS_COMPACT)
      try_alignment(&search, plan);
    try_alternative_packing(&search);
  }

  bool numeric = rws_is_element_width(width) && n >= RWS_FILTER_MIN_SIZE;
  if (numeric) {
    try_local_filters(&search);
    try_prediction_filters(&search);
    try_palette(&search);
  }

  /* The trials above take most of the blocks that alignment would make
     smaller, and it seldom wins one back that they shrank by much. So
     compact mode, which tries it without a sample, passes over a block
     that they have made an eighth smaller: see tools/prediction.md. The
     trials of sparse blocks and runs come after it, since exact runs of
     short codes often take less aligned than as lengths and values. */
  if (w->policy.mode == RWS_COMPACT && width == 8 && best_size(&search) > first - first / 8)
    try_alignment(&search, plan);

  /* Screen the context sample before sparse blocks and runs. The
     final comparison includes both. */
  size_t before_sample = best_size(&search);
  if (numeric)
    try_sparse_filters(&search, runs);

  /* Recycled tables come last. What they are tried against is then what
     the block takes without them, the trials above choose and remember
     the same with tables or without, and a block takes no more with
     tables than it would have: pays() counts on all three. A split is
     tried where the block would be split without them, too. */
  size_t ordinary = best_size(&search);
  if (w->prediction.recycled.key && n >= RWS_FILTER_MIN_SIZE) {
    uint8_t* dest = candidate_buffer(&search);
    size_t size = rws_encode_recycled(w, data, n, width, dest);
    consider_filter(&search, dest, size, RWS_FILTER_COLUMNS8, NULL);
  }

  if (records) {
    rws_encoding gathered = { w->records->encoded, records, RWS_CODEC_RECORDS, RWS_FILTER_NONE };
    size_t bytes = block_size(n, &gathered, NULL);
    if (bytes < best_size(&search)) {
      rws_add_features(&w->versions, rws_block_version(&gathered, NULL));
      if (stats != NULL) {
        /* The competing text trials ran after the record snapshot. */
        w->records->stats.text_trials = stats->text_trials;
        w->records->stats.prefix_trials = stats->prefix_trials;
        w->records->stats.ordinary_trials = stats->ordinary_trials;
        w->records->stats.matcher_starts = stats->matcher_starts;
        *stats = w->records->stats;
        account_block(w, stats, data, &gathered, bytes);
      }
      size_t length = rws_encode_block_header(search.header, n, &gathered, NULL);
      rws_writer_write(w, search.header, length);
      rws_writer_write(w, gathered.data, gathered.size);
      if (passes)
        pass_prefix_run(w, gathered.filter == RWS_FILTER_NONE);
      else
        rws_forget_win(&w->text);
      return bytes;
    }
  }

  /* Compare against the final whole-block winner, including outliers and
     any enabled filters. A winning grid must still compete with the
     subdivisions the failed decimal plan would have tried. */
  if (stats != NULL && search.have_alternative && search.alternative.exponent > 0 &&
      search.alternative.exponent <= RWS_MAX_EXPONENT)
    stats->values[RWS_STAT_decimal_plans]++;
  plan = search.plan;
  const rws_packing* split_plan = width == 8 && plan && plan->exponent > RWS_MAX_EXPONENT ? NULL : plan;
  size_t step = w->policy.mode == RWS_FAST ? 0 : subdivision(w, data, n, width, split_plan, ordinary);
  if (step != 0) {
    split_blocks split;
    size_t bytes = stage_split(w, data, n, width, step, &search.best, search.length, stable || recording, stats, &split);
    if (bytes) {
      if (trial != NULL)
        memset(trial, 0, sizeof(*trial));
      if (emit)
        write_spans(w, split.children, split.size, split.spans, split.count);
      else if (recording)
        record_split(&w->measured, &split);
      if (passes)
        pass_prefix_run(w, split.unfiltered);
      return bytes;
    }
  }

  if (!emit) {
    /* Count the savings only if they survived subdivision and
       recycled tables. */
    rws_sample_savings* savings = w->prediction.sample_savings;
    if (savings && best_size(&search) == ordinary)
      savings->bytes += before_sample - ordinary;
    if (recording)
      record_block(&search);
    return best_size(&search);
  }
  emit_block(&search, stable, passes, step != 0);
  return best_size(&search);
}

/* The buffer will be filled again. Never borrow it or carry its record
   offsets forward to the next block. */
void rws_compress_buffer(rws_writer* w, unsigned width)
{
  process_block(w, w->buffer, w->size, width, NULL, EMIT_BLOCK);
  if (w->records != NULL) {
    w->records->count = w->records->end = 0;
    memset(w->records->size, 0, sizeof(w->records->size));
  }
}

/* The blocks from '*offset' on, up to all or to more than 'limit' bytes when
   measuring. Use the same block trials when measuring a payload as when
   writing it. A trial can run while the previous metadata block is still
   buffered. '*trial' is what the blocks before had to say, zeroed at the
   first. */
RWS_TAKES(bytes, n) RWS_TAKES(trial, 1)
static size_t process_blocks(
  rws_writer* w,
  const uint8_t* bytes,
  size_t n,
  unsigned width,
  block_target target,
  size_t limit,
  size_t* offset,
  block_trial* trial
) {
  size_t total = 0;
  while (*offset < n) {
    size_t at = *offset;
    size_t size = n - at < RWS_BLOCK_SIZE ? n - at : RWS_BLOCK_SIZE;
    *offset += RWS_BLOCK_SIZE;

    /* the last full block has none to hand a trial on to, and is spared
       sampling itself for the next; many a vector is a single block */
    trial->lost.final = n - at < 2 * RWS_BLOCK_SIZE;

    if (w->prediction.key_rows || w->prediction.column_rows || w->prediction.derived_rows)
      w->prediction.start = at / width;

    /* a last block that is shorter is tried every way: its size says
       nothing next to that of the others */
    block_trial* current = size == RWS_BLOCK_SIZE ? trial : NULL;
    total += process_block(w, bytes + at, size, width, current, target);
    if (target == MEASURE_PAYLOAD && total > limit)
      break;
  }
  return total;
}

RWS_TAKES(data, n)
static size_t process_payload(
  rws_writer* w,
  const void* data,
  size_t n,
  unsigned width,
  block_target target,
  size_t limit
) {
  size_t offset = 0;
  block_trial trial = { 0 };
  return process_blocks(w, data, n, width, target, limit, &offset, &trial);
}

void rws_compress_payload(rws_writer* w, const void* data, size_t n, unsigned width, bool stable)
{
  if (stable && replay_measured(w, data, n, width))
    return;
  w->payload_size = process_payload(w, data, n, width, stable ? EMIT_STABLE : EMIT_BLOCK, SIZE_MAX);
}

/* The data may be a temporary index or column, so never borrow it. */
void rws_matrix_blocks(rws_writer* w, const uint8_t* data, size_t n, unsigned width)
{
  process_payload(w, data, n, width, EMIT_BLOCK, SIZE_MAX);
}

/* Bytes that are no text, such as a range coder's, which may be
   temporary, in the blocks that rws_payload_cost() measures for them. */
void rws_binary_blocks(rws_writer* w, const uint8_t* data, size_t n)
{
  process_payload(w, data, n, 1, EMIT_BINARY, SIZE_MAX);
}

/* What the block of a literal that starts 'offset' bytes into it comes
   to, tried every way, with the predictors as 'state' has them. The
   block leaves in 'state' what it chose for the blocks after it, as a
   block that is written does: measure the blocks of a literal in order. */
size_t rws_block_cost(
  rws_writer* w,
  rws_prediction* state,
  const uint8_t* data,
  size_t offset,
  size_t n,
  unsigned width
) {
  rws_prediction saved = w->prediction;
  w->prediction = *state;
  w->prediction.start = offset / width;
  size_t bytes = process_block(w, data + offset, n, width, NULL, MEASURE_PAYLOAD);
  *state = w->prediction;
  w->prediction = saved;
  return bytes;
}

/* What rws_binary_blocks() writes 'data' as, or more past 'limit'. Unlike
   rws_payload_cost(), it leaves out the tables recycled along the vector
   being written, which only its literal layout writes. */
size_t rws_binary_cost(rws_writer* w, const uint8_t* data, size_t n, size_t limit)
{
  rws_prediction saved = w->prediction;
  size_t bytes = process_payload(w, data, n, 1, MEASURE_PAYLOAD, limit);
  w->prediction = saved;
  return bytes;
}

/* Recycled tables are written only ahead of blocks that can use them, so
   a literal measured with them costs them as well. A layout that
   suspends the predictors is measured, and written, without. */
size_t rws_payload_cost(rws_writer* w, const uint8_t* data, size_t n, unsigned width, size_t limit)
{
  rws_prediction saved = w->prediction;
  bool recording = start_recording(w, data, n, width);
  size_t bytes = process_payload(w, data, n, width, MEASURE_PAYLOAD, limit);
  if (recording) {
    w->measured.complete = w->measured.recording && bytes <= limit;
    w->measured.recording = false;
  }
  w->prediction = saved;
  return bytes + saved.recycled.cost;
}

/* What rws_matrix_blocks() writes 'data' as, with the blocks kept for
   rws_write_kept() up to what a writer keeps between vectors. As in
   rws_part_cost(), the literal's own record stays as it is. */
size_t rws_keep_blocks(rws_writer* w, rws_measured* kept, const uint8_t* data, size_t n, unsigned width)
{
  size_t limit = w->measured.limit ? w->measured.limit : KEEP_MEASURED;
  swap_measured(&w->measured, kept);
  w->measured.limit = limit;
  rws_measure_literal(w, data, n);
  size_t cost = rws_matrix_cost(w, data, n, width);
  swap_measured(&w->measured, kept);
  return cost;
}

/* Write 'data', which has the bytes that rws_keep_blocks() last measured
   but can be a copy of them: a block left as it is is taken from there,
   and is written rather than lent. */
void rws_write_kept(rws_writer* w, rws_measured* kept, const uint8_t* data, size_t n, unsigned width)
{
  bool whole = kept->complete;
  kept->complete = false;
  if (!whole || kept->n != n || kept->width != width || !same_prediction(&kept->prediction, &w->prediction)) {
    rws_matrix_blocks(w, data, n, width);
    return;
  }

  rws_writer_progress(w, n);
  kept->replayed += n;
  rws_add_features(&w->versions, kept->versions);
  pass_prefix_run(w, kept->unfiltered);

  size_t start = 0;
  for (size_t i = 0; i < kept->n_spans; i++) {
    const rws_borrowed* span = &kept->spans[i];
    size_t offset = span->offset;
    check_span_offset(start, offset, kept->size);
    size_t at = (uintptr_t) span->data - (uintptr_t) kept->data;
    size_t length = span->n;
    if (at > n || length > n - at)
      rws_error("rws: internal error: inconsistent literal span");
    rws_writer_write(w, kept->bytes + start, offset - start);
    rws_writer_write(w, data + at, length);
    start = offset;
  }
  rws_writer_write(w, kept->bytes + start, kept->size - start);
}

typedef char rws_measure_holds_a_block_trial[
  sizeof(block_trial) <= RWS_MEASURE_STATE * sizeof(uint64_t) ? 1 : -1
];

void rws_start_measure(rws_writer* w, rws_measure* m, const uint8_t* data, size_t n, unsigned width)
{
  *m = (rws_measure) { data, n, width, 0, w->prediction.recycled.cost, w->prediction, false, { 0 } };
  m->recording = start_recording(w, data, n, width);
  w->measured.recording = false;
}

/* Go on until everything is measured, or takes more than 'limit' bytes.
   Returns whether everything is, which is then in the same record as
   rws_payload_cost() leaves. */
bool rws_measure_blocks(rws_writer* w, rws_measure* m, size_t limit)
{
  if (m->offset < m->n && m->size <= limit) {
    block_trial trial;
    memcpy(&trial, m->blocks, sizeof(trial));
    rws_prediction saved = w->prediction;
    w->prediction = m->prediction;
    w->measured.recording = m->recording;
    m->size += process_blocks(w, m->data, m->n, m->width, MEASURE_PAYLOAD, limit - m->size, &m->offset, &trial);
    memcpy(m->blocks, &trial, sizeof(trial));
    m->recording = w->measured.recording;
    m->prediction = w->prediction;
    w->measured.recording = false;
    w->prediction = saved;
    if (m->offset >= m->n && m->recording)
      w->measured.complete = true;
  }
  return m->offset >= m->n;
}

/* The same for contexts, which weigh all the blocks in balanced mode. */
bool rws_measure_to(rws_writer* w, rws_measure* m, size_t limit)
{
  return rws_measure_blocks(w, m, w->policy.mode == RWS_COMPACT ? limit : SIZE_MAX);
}
