/*
 * Bins: the codes of a packed block, entropy coded.
 *
 * Packing gives every code of a block as many bits as the largest takes,
 * and Zstandard then looks at the bytes those bits fall into. Neither has
 * much to say about numbers that are spread over a wide range but crowd
 * part of it: measurements around a mean, counts with a long tail, steps
 * of a walk. Here the range is cut into bins, as Pcodec does it (Loncaric,
 * Jeppesen and Zinberg 2025, https://arxiv.org/abs/2502.06112). A bin is
 * a range of numbers, and a number is written as the bin it is in and its
 * distance from the bin's lowest number, in as many bits as the widest
 * distance in that bin takes. The bins are chosen so that each holds
 * about as many of the block's numbers, which makes them narrow where the
 * numbers crowd, and a number that turns up often is a bin of its own with
 * no bits to a distance. Which bin comes next is coded with a tabled
 * asymmetric numeral system (tANS; Duda 2013, https://arxiv.org/abs/1311.2540),
 * in close to the bits that the bin's share of the numbers calls for.
 *
 * The numbers are the codes themselves, or with order 1 the differences
 * between successive codes modulo 2^32, plus 2^31 so that a small step
 * down comes just below a small step up.
 *
 * The data of a block with RWS_CODEC_BINS:
 *
 *   1 byte   the order, 0 or 1
 *   1 byte   the base-2 logarithm of the table size, TABLE_LOG_MIN to
 *            TABLE_LOG_MAX
 *   1 byte   the number of bins, less one
 *   4 bytes  the first code (order 1 only)
 *   per bin  a varint, by how much its lowest number is above that of the
 *            bin before it (above zero for the first), modulo 2^32; a byte,
 *            the bits of a distance, at most 32; and a varint, its weight:
 *            how many of the table's states are its own. The weights sum to
 *            the table size.
 *   8 bytes  the state that each of the four lanes is left in, 16 bits
 *            each
 *   varint   the bits of distances that follow
 *   varint   the bits of bin indices that follow those
 *   distances  for each number in turn, the bits of its distance
 *   indices  for each number in turn, the bits that its lane is left with
 *            on taking it in. Number i is in lane i % 4.
 *
 * Bits fill each byte from the least significant up, and each stream
 * fills its last byte with zeros. The indices end the data.
 *
 * A lane starts in state zero and takes in its numbers first to last. A
 * reader goes the other way: from the state a lane was left in, which
 * names the bin of the lane's last number, back to state zero, taking the
 * bits of both streams from their ends.
 *
 * The table is that of Zstandard's FSE. State p belongs to the bin that
 * spread_bins() puts there. For the k-th state of a bin of weight w,
 * counting up from the lowest, let x = w + k and nb = log - floor(log2(x)).
 * A lane came to it from state (x << nb) - size plus the nb bits that it
 * was left with, which is the step that a reader takes back.
 */
#include <stdlib.h>

#include "rws-internal.h"

#define BINS_MAX 256
#define TABLE_LOG_MIN 4
#define TABLE_LOG_MAX 12
#define TABLE_MAX (1u << TABLE_LOG_MAX)
#define LANES 4
#define CENTER UINT32_C(0x80000000)

/* The most elements of a block: its four-byte integers. */
#define MAX_COUNT (RWS_BLOCK_SIZE / 4)

/* A block of fewer numbers than this has little for a table to describe. */
#define MIN_COUNT 256

/* The numbers that the bins are chosen from, and the few that say first
   whether a block is worth that many. */
#define SAMPLE 4096
#define GLANCE 512

/* The most ranges that a sample is cut into, each of about as many sampled
   numbers. With the gaps between them, they are no more than BINS_MAX. */
#define MAX_CORES (BINS_MAX / 2 - 1)

/* What a bin adds to the header, in bits, when weighing whether two
   are better off as one. */
#define BIN_COST 36

/* The cells that find a number's bin: see find_bins(). */
#define CELL_BITS 12
#define CELLS (1u << CELL_BITS)

/* ---- shared by both sides ---- */

/* The bits that 'value' takes: none for zero. */
static inline unsigned bit_length(uint32_t value)
{
#if defined(__GNUC__) || defined(__clang__)
  return value == 0 ? 0 : 32 - (unsigned) __builtin_clz(value);
#else
  unsigned bits = 0;
  for (; value != 0; value >>= 1)
    bits++;
  return bits;
#endif
}

/* Lay the bins out over the states so that each bin's states are spread
   evenly, as FSE does: the step is odd, so it reaches every state once. */
static void spread_bins(const uint16_t* weights, unsigned count, unsigned log, uint8_t* spread)
{
  uint32_t size = 1u << log;
  uint32_t step = (size >> 1) + (size >> 3) + 3;
  uint32_t at = 0;
  for (unsigned s = 0; s < count; s++) {
    for (unsigned k = 0; k < weights[s]; k++) {
      spread[at] = (uint8_t) s;
      at = (at + step) & (size - 1);
    }
  }
}

/* ---- writing ---- */

/* A range of numbers, and how many of the block's numbers it holds, or
   is expected to. */
typedef struct range {
  uint32_t lower;
  uint32_t upper;
  uint32_t count;
} range;

/* What a sample found of the block's numbers at one order. */
typedef struct sketch {
  range cores[MAX_CORES];
  unsigned count;
  size_t taken;  /* the numbers sampled */
  uint64_t cost; /* the least that the block's numbers may take, in bits */
} sketch;

/* What the pass over the numbers needs of a bin. A lane in state x, from
   the table's size up to twice that, writes (x + step_bits) >> 16 bits, as
   FSE has it, and goes on to the state at 'next' that 'step_state' plus
   the rest of x leads to. */
typedef struct coder {
  uint32_t step_bits;
  uint32_t step_state;
  uint32_t lower;
  uint32_t width; /* the bits of a distance */
} coder;

struct rws_bins {
  uint32_t codes[MAX_COUNT];
  uint8_t distances[MAX_COUNT * 4 + 16];
  uint8_t indices[MAX_COUNT / 8 * TABLE_LOG_MAX + 16];
  uint32_t sample[SAMPLE];
  uint32_t spare[SAMPLE];
  uint16_t next[TABLE_MAX];
  uint8_t spread[TABLE_MAX];
  uint8_t cells[CELLS];
  sketch sketches[2];
};

uint32_t* rws_bins_codes(rws_block_workspace* space)
{
  if (space->bins == NULL) {
    space->bins = malloc(sizeof(rws_bins));
    if (space->bins == NULL)
      rws_no_memory("rws: cannot allocate memory");
  }
  return space->bins->codes;
}

void rws_free_bins(rws_bins* bins)
{
  free(bins);
}

/* 65536 * log2(1 + i / 64) */
static const uint32_t log_fractions[65] = {
  0, 1466, 2909, 4331, 5732, 7112, 8473, 9814,
  11136, 12440, 13727, 14996, 16248, 17484, 18704, 19909,
  21098, 22272, 23433, 24579, 25711, 26830, 27936, 29029,
  30109, 31178, 32234, 33279, 34312, 35334, 36346, 37346,
  38336, 39316, 40286, 41246, 42196, 43137, 44068, 44990,
  45904, 46809, 47705, 48593, 49472, 50344, 51207, 52063,
  52911, 53751, 54584, 55410, 56229, 57040, 57845, 58643,
  59434, 60219, 60997, 61769, 62534, 63294, 64047, 64794,
  65536
};

/* 65536 * log2(value), for a value above zero. In whole numbers, so that
   every platform chooses the same bins. */
static uint32_t log2_q16(uint32_t value)
{
  unsigned exponent = bit_length(value) - 1;
  uint32_t fraction = (value << (31 - exponent)) & UINT32_C(0x7fffffff);
  unsigned index = fraction >> 25;
  uint32_t between = (fraction >> 9) & 0xffff;
  uint32_t low = log_fractions[index];
  uint32_t high = log_fractions[index + 1];
  return (exponent << 16) + low + (uint32_t) (((uint64_t) (high - low) * between) >> 16);
}

/* What 'count' of the numbers take, in 65536ths of a bit, in a bin of
   their own with 'bits' to a distance. 'log_total' is log2_q16() of all
   the numbers. */
static uint64_t bin_cost(uint32_t count, uint32_t log_total, unsigned bits)
{
  return (uint64_t) count * (((uint64_t) bits << 16) + log_total - log2_q16(count));
}

/* By bytes, least significant first, leaving out a byte that all the
   values share. */
static void sort_sample(uint32_t* values, uint32_t* spare, size_t n)
{
  uint32_t differ = 0;
  for (size_t i = 1; i < n; i++)
    differ |= values[i] ^ values[0];

  uint32_t* from = values;
  uint32_t* to = spare;
  for (unsigned shift = 0; shift < 32; shift += 8) {
    if (((differ >> shift) & 255) == 0)
      continue;
    size_t starts[256] = { 0 };
    for (size_t i = 0; i < n; i++)
      starts[(from[i] >> shift) & 255]++;
    size_t at = 0;
    for (unsigned digit = 0; digit < 256; digit++) {
      size_t count = starts[digit];
      starts[digit] = at;
      at += count;
    }
    for (size_t i = 0; i < n; i++)
      to[starts[(from[i] >> shift) & 255]++] = from[i];
    uint32_t* swap = from;
    from = to;
    to = swap;
  }
  if (from != values)
    memcpy(values, from, n * sizeof(*values));
}

static inline uint32_t latent_at(const uint32_t* codes, size_t i, unsigned order)
{
  return order == 0 ? codes[i] : codes[i + 1] - codes[i] + CENTER;
}

/*
 * Sample up to 'most' of the block's numbers at 'order' and cut the sample
 * into cores: ranges of about as many sampled numbers each, from the least
 * of them to the greatest. A number that makes up a core's worth of the
 * sample is a core of its own.
 *
 * The sample steps through the block unevenly: a block that repeats
 * with the period of an even step would show one number of each period.
 */
static void sketch_bins(rws_bins* b, size_t count, unsigned order, size_t most, sketch* found)
{
  size_t m = count - order;
  size_t taken = m < most ? m : most;
  uint32_t* sample = b->sample;
  uint32_t least = UINT32_MAX;
  uint64_t stride = ((uint64_t) m << 16) / taken;
  for (size_t i = 0; i < taken; i++) {
    size_t from = (size_t) ((i * stride) >> 16);
    size_t room = (size_t) (((i + 1) * stride) >> 16) - from;
    sample[i] = latent_at(b->codes, from + ((((i * 40503) & 0xffff) * room) >> 16), order);
    least = sample[i] < least ? sample[i] : least;
  }

  /* Differences are all around the centre, where their high bytes differ.
     Sorted as what each is above the least, they share those bytes. */
  for (size_t i = 0; i < taken; i++)
    sample[i] -= least;
  sort_sample(sample, b->spare, taken);
  for (size_t i = 0; i < taken; i++)
    sample[i] += least;

  size_t target = (taken + BINS_MAX / 4 - 1) / (BINS_MAX / 4);
  uint32_t log_taken = log2_q16((uint32_t) taken);
  uint64_t cost = 0;
  unsigned cores = 0;
  for (size_t i = 0; i < taken;) {
    size_t end = i + target;
    if (end >= taken || cores == MAX_CORES - 1) {
      end = taken;
    } else if (sample[end] == sample[end - 1]) {
      /* Equal numbers stay together. Enough of them for a core of their
         own start one, unless they are what this one starts with. */
      uint32_t value = sample[end];
      size_t first = end - 1;
      while (first > i && sample[first - 1] == value)
        first--;
      size_t last = end;
      while (last < taken && sample[last] == value)
        last++;
      end = first > i && last - first >= target ? first : last;
    }

    /* A core that spans a cliff, as between the last of a crowd and the
       outliers past it, charges the numbers on one side for the reach of
       those on the other. End it at its widest gap while one side takes a
       byte less than the whole, and that saves two bits for each of its
       numbers: naming one more core takes each less than one. A thinning
       tail has gaps everywhere, and no side that much narrower. */
    while (end - i > 1 && cores < MAX_CORES - 1) {
      size_t widest = i + 1;
      for (size_t j = i + 2; j < end; j++)
        if (sample[j] - sample[j - 1] > sample[widest] - sample[widest - 1])
          widest = j;
      unsigned whole = bit_length(sample[end - 1] - sample[i]);
      unsigned below = bit_length(sample[widest - 1] - sample[i]);
      unsigned above = bit_length(sample[end - 1] - sample[widest]);
      size_t saved = (widest - i) * (whole - below) + (end - widest) * (whole - above);
      if ((below + 8 > whole && above + 8 > whole) || saved < 2 * (end - i))
        break;
      end = widest;
    }
    /* As if a distance took the bits of a fraction that the core's
       numbers call for: bins that are joined come close to that. */
    uint32_t reach = sample[end - 1] - sample[i];
    uint32_t log_reach = reach == UINT32_MAX ? 32u << 16 : log2_q16(reach + 1);
    found->cores[cores++] = (range) { sample[i], sample[end - 1], (uint32_t) (end - i) };
    cost += (uint64_t) (end - i) * ((uint64_t) log_reach + log_taken - log2_q16((uint32_t) (end - i)));
    i = end;
  }
  /* Whole bits to a distance take more than this, bins that are joined
     more again, and bins that are not have a header entry each. So this
     is less than the bins come to, by more the fewer the numbers sampled,
     and join_ranges() says what they do. */
  found->count = cores;
  found->taken = taken;
  found->cost = (cost >> 16) * m / taken;
}

/* Whether neighbours are nearer each other than numbers half a block
   apart are, by half a bit or more: then differences are sampled too. */
static bool nearer_neighbours(const uint32_t* codes, size_t count)
{
  size_t half = count / 2;
  unsigned near = 0, far = 0;
  for (size_t k = 0; k < 64; k++) {
    size_t i = (k * (half - 1)) >> 6;
    uint32_t value = codes[i], next = codes[i + 1], other = codes[i + half];
    near += bit_length(next > value ? next - value : value - next);
    far += bit_length(other > value ? other - value : value - other);
  }
  return near + 32 <= far;
}

/*
 * The ranges that the bins are joined from: the cores, and with numbers
 * that the sample left out, the gaps between them and at either end, so
 * that every number is in one. No number of the block is below 'low' or
 * above 'high'.
 *
 * A core is given the numbers between its sampled ones as well as those,
 * and a gap as many as lie between two sampled numbers.
 */
static unsigned cover_range(const sketch* found, size_t m, uint32_t low, uint32_t high, range* ranges)
{
  if (found->taken == m) {
    memcpy(ranges, found->cores, found->count * sizeof(*ranges));
    return found->count;
  }

  /* in 256ths */
  uint64_t between = ((uint64_t) m << 8) / found->taken;
  uint32_t gap = between > 512 ? (uint32_t) ((between - 256) >> 8) : 1;
  unsigned count = 0;
  uint32_t next = low;
  for (unsigned c = 0; c < found->count; c++) {
    const range* core = &found->cores[c];
    if (core->lower > next)
      ranges[count++] = (range) { next, core->lower - 1, gap };
    ranges[count++] = (range) { core->lower, core->upper, (uint32_t) (((core->count - 1) * between) >> 8) + 1 };
    next = core->upper + 1;
  }
  if (high > found->cores[found->count - 1].upper)
    ranges[count++] = (range) { next, high, gap };
  return count;
}

/*
 * Join neighbouring ranges into bins wherever that takes fewer bits: one
 * bin for the ranges from 'i' to 'j' costs a header entry less than two,
 * and each of its numbers the bits of the wider range. Every way of
 * cutting the ranges into runs is weighed, by the least cost of the
 * ranges up to each. Returns the number of bins, and sets 'cost' to what
 * 'm' numbers are expected to take in them, in bits.
 */
static unsigned join_ranges(const range* ranges, unsigned count, size_t m, range* bins, uint64_t* cost)
{
  uint64_t least[BINS_MAX + 1];
  uint32_t before[BINS_MAX + 1];
  uint16_t from[BINS_MAX + 1];

  before[0] = 0;
  for (unsigned j = 0; j < count; j++)
    before[j + 1] = before[j] + ranges[j].count;
  uint32_t log_total = log2_q16(before[count]);

  least[0] = 0;
  for (unsigned j = 1; j <= count; j++) {
    least[j] = UINT64_MAX;
    uint32_t upper = ranges[j - 1].upper;
    for (unsigned i = j; i-- > 0;) {
      unsigned bits = bit_length(upper - ranges[i].lower);
      uint64_t joined = least[i] + ((uint64_t) BIN_COST << 16) + bin_cost(before[j] - before[i], log_total, bits);
      if (joined < least[j]) {
        least[j] = joined;
        from[j] = (uint16_t) i;
      }
    }
  }

  /* The runs come out last first. */
  unsigned found = 0;
  for (unsigned j = count; j != 0; j = from[j])
    found++;
  unsigned k = found;
  for (unsigned j = count; j != 0; j = from[j]) {
    unsigned i = from[j];
    bins[--k] = (range) { ranges[i].lower, ranges[j - 1].upper, before[j] - before[i] };
  }
  *cost = (least[count] >> 16) * m / before[count];
  return found;
}

/* Give each bin a share of the table's states in proportion to its
   numbers, and at least one. Then take from the bins that lose least by
   it, or give to those that gain most, until the shares fill the table. */
static void set_weights(const range* bins, unsigned count, unsigned log, uint16_t* weights)
{
  uint64_t total = 0;
  for (unsigned s = 0; s < count; s++)
    total += bins[s].count;

  uint32_t size = 1u << log;
  uint32_t sum = 0;
  for (unsigned s = 0; s < count; s++) {
    uint32_t weight = (uint32_t) ((uint64_t) bins[s].count * size / total);
    weights[s] = (uint16_t) (weight == 0 ? 1 : weight);
    sum += weights[s];
  }

  while (sum > size) {
    unsigned best = count;
    for (unsigned s = 0; s < count; s++) {
      if (weights[s] < 2)
        continue;
      if (best == count ||
          (uint64_t) bins[s].count * (weights[best] - 1u) < (uint64_t) bins[best].count * (weights[s] - 1u))
        best = s;
    }
    weights[best]--;
    sum--;
  }
  while (sum < size) {
    unsigned best = 0;
    for (unsigned s = 1; s < count; s++) {
      if ((uint64_t) bins[s].count * weights[best] > (uint64_t) bins[best].count * weights[s])
        best = s;
    }
    weights[best]++;
    sum++;
  }
}

/* A number's bin is that of its cell or one of this many after it. */
#define CELL_REACH 4

/*
 * Divide the numbers from 'low' up into CELLS cells of 2^shift numbers
 * each, and note for each cell the first bin that holds, or follows, the
 * least number of the cell. 'uppers' is the greatest number of each bin,
 * and UINT32_MAX past the last. Returns the most bins after its first
 * that a cell runs into.
 */
static unsigned find_bins(const uint32_t* uppers, unsigned count, uint32_t low, unsigned shift, uint8_t* cells)
{
  unsigned most = 0;
  unsigned s = 0;
  for (uint32_t cell = 0; cell < CELLS; cell++) {
    uint64_t first = (uint64_t) low + ((uint64_t) cell << shift);
    uint64_t last = first + (UINT64_C(1) << shift) - 1;
    while (s + 1 < count && uppers[s] < first)
      s++;
    cells[cell] = (uint8_t) s;
    unsigned reach = 0;
    for (unsigned t = s; t + 1 < count && uppers[t] < last; t++)
      reach++;
    most = reach > most ? reach : most;
  }
  return most;
}

/* The bin of a number that no cell finds: as many bins are below it. */
static unsigned search_bins(const uint32_t* uppers, unsigned count, uint32_t value)
{
  unsigned s = 0;
  for (unsigned k = 0; k + 1 < count; k++)
    s += uppers[k] < value;
  return s;
}

/* Bits go out least significant first. A writer has eight bytes of room
   past the last it has filled, and stores that many each time, of which
   the whole bytes stay. */
typedef struct bit_writer {
  uint8_t* at;
  uint64_t pending;
  unsigned filled;
} bit_writer;

#define ADD_BITS(out, value, bits) \
  do { \
    (out).pending |= (uint64_t) (value) << (out).filled; \
    (out).filled += (bits); \
  } while (0)

#define STORE_BITS(out) \
  do { \
    memcpy((out).at, &(out).pending, sizeof((out).pending)); \
    (out).at += (out).filled >> 3; \
    (out).pending >>= (out).filled & ~7u; \
    (out).filled &= 7; \
  } while (0)

/* What the pass leaves behind. */
typedef struct streams {
  uint64_t index_bits;
  uint64_t distance_bits;
  uint32_t states[LANES];
} streams;

/* Write number 'i': its distance, and the bits that its lane is left
   with on taking it in. A lane leaves at most TABLE_LOG_MAX bits, so the
   indices are stored once in four numbers. */
#define PUT_NUMBER(i, state) \
  do { \
    uint32_t value = latent_at(codes, (i), order); \
    uint32_t cell = (value - low) >> shift; \
    unsigned s; \
    if (cell < limit) { \
      s = cells[cell]; \
      if (reach >= 1) \
        s += uppers[s] < value; \
      if (reach >= 2) \
        s += (uppers[s] < value) + (uppers[s + 1] < value) + (uppers[s + 2] < value); \
    } else { \
      s = search_bins(uppers, n_bins, value); \
    } \
    const coder* bin = &bins[s]; \
    unsigned bits = (state + bin->step_bits) >> 16; \
    ADD_BITS(indices, state & ((1u << bits) - 1), bits); \
    state = next[(state >> bits) + bin->step_state]; \
    ADD_BITS(distances, value - bin->lower, bin->width); \
    STORE_BITS(distances); \
  } while (0)

/*
 * The pass over the numbers. 'reach' is how many bins after the one that
 * its cell names a number may be in, and a constant where this is called
 * from, so that each call has a loop of its own: none where a cell is a
 * single number, one, or CELL_REACH.
 */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline streams put_numbers(
  rws_bins* b,
  size_t m,
  unsigned order,
  const coder* bins,
  const uint32_t* uppers,
  unsigned n_bins,
  uint32_t low,
  unsigned shift,
  uint32_t limit,
  uint32_t size,
  const unsigned reach
) {
  const uint32_t* codes = b->codes;
  const uint16_t* next = b->next;
  const uint8_t* cells = b->cells;
  bit_writer indices = { b->indices, 0, 0 };
  bit_writer distances = { b->distances, 0, 0 };
  uint32_t s0 = size, s1 = size, s2 = size, s3 = size;
  size_t i = 0;
  for (; i + LANES <= m; i += LANES) {
    PUT_NUMBER(i, s0);
    PUT_NUMBER(i + 1, s1);
    PUT_NUMBER(i + 2, s2);
    PUT_NUMBER(i + 3, s3);
    STORE_BITS(indices);
  }
  if (i < m)
    PUT_NUMBER(i, s0);
  if (i + 1 < m)
    PUT_NUMBER(i + 1, s1);
  if (i + 2 < m)
    PUT_NUMBER(i + 2, s2);
  STORE_BITS(indices);

  streams written;
  written.index_bits = 8 * (uint64_t) (indices.at - b->indices) + indices.filled;
  written.distance_bits = 8 * (uint64_t) (distances.at - b->distances) + distances.filled;
  written.states[0] = s0 - size;
  written.states[1] = s1 - size;
  written.states[2] = s2 - size;
  written.states[3] = s3 - size;
  return written;
}

/*
 * Code the first 'count' codes in the workspace, where rws_bins_codes()
 * has them and none is above 'highest', into 'dest'. Returns the bytes
 * written, or zero if that would be 'budget' or more, or a sample says so.
 *
 * The bins and their weights are taken from a sample of the numbers. The
 * numbers are then written in one pass. Bins that fit the sample less
 * well than the block cost bits, never a number.
 */
size_t rws_encode_bins(rws_block_workspace* space, size_t count, uint32_t highest, size_t budget, uint8_t* dest)
{
  rws_bins* b = space->bins;
  if (count < MIN_COUNT || count > MAX_COUNT)
    return 0;

  /* A glance at a few numbers says which order to sample, and stops
     here for most blocks that bins do nothing for. Differences have to
     earn the pass that adds them up again on read. */
  unsigned order = 0;
  sketch* found = &b->sketches[0];
  sketch_bins(b, count, 0, GLANCE, found);
  if (nearer_neighbours(b->codes, count)) {
    sketch_bins(b, count, 1, GLANCE, &b->sketches[1]);
    if (b->sketches[1].cost < found->cost - found->cost / 16) {
      order = 1;
      found = &b->sketches[1];
    }
  }
  if (found->cost / 8 >= budget)
    return 0;

  if (count - order > GLANCE) {
    sketch_bins(b, count, order, SAMPLE, found);
    if (found->cost / 8 >= budget)
      return 0;
  }

  size_t m = count - order;
  uint32_t floor = 0, ceiling = highest;
  if (order == 1) {
    floor = highest < CENTER ? CENTER - highest : 0;
    ceiling = highest < CENTER ? CENTER + highest : UINT32_MAX;
  }

  range ranges[BINS_MAX];
  range joined[BINS_MAX];
  uint64_t cost;
  unsigned n_ranges = cover_range(found, m, floor, ceiling, ranges);
  unsigned n_bins = join_ranges(ranges, n_ranges, m, joined, &cost);
  if (cost / 8 >= budget)
    return 0;

  unsigned log = m >= TABLE_MAX ? TABLE_LOG_MAX : TABLE_LOG_MAX - 2;
  uint32_t size = 1u << log;
  uint16_t weights[BINS_MAX];
  set_weights(joined, n_bins, log, weights);

  /* The states of each bin, lowest first, one bin after another. */
  coder bins[BINS_MAX];
  uint32_t uppers[BINS_MAX + CELL_REACH];
  uint16_t starts[BINS_MAX];
  uint32_t start = 0;
  for (unsigned s = 0; s < n_bins; s++) {
    uint32_t weight = weights[s];
    unsigned most = weight == 1 ? log : log - (bit_length(weight - 1) - 1);
    bins[s].step_bits = (most << 16) - (weight << most);
    bins[s].step_state = start - weight;
    bins[s].lower = joined[s].lower;
    bins[s].width = bit_length(joined[s].upper - joined[s].lower);
    uppers[s] = joined[s].upper;
    starts[s] = (uint16_t) start;
    start += weight;
  }
  for (unsigned s = n_bins; s < n_bins + CELL_REACH; s++)
    uppers[s] = UINT32_MAX;
  spread_bins(weights, n_bins, log, b->spread);
  for (uint32_t at = 0; at < size; at++)
    b->next[starts[b->spread[at]]++] = (uint16_t) (size + at);

  /* The cells are of the range that the sample came from, where all but
     a few numbers are. Where they are too coarse to find a bin, as in a
     range that an outlier widens, every number is searched for. */
  uint32_t low = found->cores[0].lower;
  uint32_t span = found->cores[found->count - 1].upper - low;
  unsigned shift = bit_length(span) > CELL_BITS ? bit_length(span) - CELL_BITS : 0;
  unsigned reach = find_bins(uppers, n_bins, low, shift, b->cells);
  streams written;
  if (reach == 0)
    written = put_numbers(b, m, order, bins, uppers, n_bins, low, shift, CELLS, size, 0);
  else if (reach == 1)
    written = put_numbers(b, m, order, bins, uppers, n_bins, low, shift, CELLS, size, 1);
  else
    written = put_numbers(b, m, order, bins, uppers, n_bins, low, shift, reach <= CELL_REACH ? CELLS : 0, size, CELL_REACH);

  uint8_t header[16 + BINS_MAX * (5 + 1 + 2) + 2 * LANES + 2 * RWS_VARINT_MAX];
  uint8_t* at = header;
  *at++ = (uint8_t) order;
  *at++ = (uint8_t) log;
  *at++ = (uint8_t) (n_bins - 1);
  if (order == 1) {
    memcpy(at, b->codes, 4);
    at += 4;
  }
  uint32_t previous = 0;
  for (unsigned s = 0; s < n_bins; s++) {
    at = rws_encode_varint(at, bins[s].lower - previous);
    previous = bins[s].lower;
    *at++ = (uint8_t) bins[s].width;
    at = rws_encode_varint(at, weights[s]);
  }
  for (unsigned lane = 0; lane < LANES; lane++) {
    uint16_t state = (uint16_t) written.states[lane];
    memcpy(at, &state, 2);
    at += 2;
  }
  at = rws_encode_varint(at, written.distance_bits);
  at = rws_encode_varint(at, written.index_bits);

  size_t length = (size_t) (at - header);
  size_t distance_bytes = (size_t) ((written.distance_bits + 7) / 8);
  size_t index_bytes = (size_t) ((written.index_bits + 7) / 8);
  size_t total = length + distance_bytes + index_bytes;
  if (total >= budget)
    return 0;

  memcpy(dest, header, length);
  memcpy(dest + length, b->distances, distance_bytes);
  memcpy(dest + length + distance_bytes, b->indices, index_bytes);
  return total;
}

/* ---- reading ---- */

typedef struct cursor {
  const uint8_t* at;
  const uint8_t* end;
} cursor;

static uint8_t take_byte(cursor* in)
{
  if (in->at == in->end)
    rws_corrupt("short bins header");
  return *in->at++;
}

/* A number of at most 32 bits, in at most five bytes. */
static uint32_t take_varint(cursor* in)
{
  uint64_t value = 0;
  bool ended = false;
  for (unsigned shift = 0; shift < 35 && !ended; shift += 7) {
    uint8_t byte = take_byte(in);
    value |= (uint64_t) (byte & 0x7f) << shift;
    ended = (byte & 0x80) == 0;
  }
  if (!ended || value > UINT32_MAX)
    rws_corrupt("invalid bins header");
  return (uint32_t) value;
}

/* A state: where its lane was before it, less the bits that were left;
   how many those are; and of its bin, the bits of a distance and the
   lowest number. */
typedef struct entry {
  uint16_t base;
  uint8_t bits;
  uint8_t width;
  uint32_t lower;
} entry;

/* Read number 'i' and take its lane back a state. Bits are taken from
   the end of each stream: the eight bytes from the one that the first of
   them is in hold them all, and may run past the stream. */
#define TAKE_NUMBER(i, state) \
  do { \
    entry e = table[state]; \
    if (e.bits > index_bits || e.width > distance_bits) \
      rws_corrupt("short bins"); \
    index_bits -= e.bits; \
    distance_bits -= e.width; \
    uint64_t left, distance; \
    memcpy(&left, indices + (index_bits >> 3), sizeof(left)); \
    memcpy(&distance, distances + (distance_bits >> 3), sizeof(distance)); \
    state = e.base + ((uint32_t) (left >> (index_bits & 7)) & ((1u << e.bits) - 1)); \
    out[i] = e.lower + (uint32_t) ((distance >> (distance_bits & 7)) & ((UINT64_C(1) << e.width) - 1)); \
  } while (0)

/*
 * Decode 'count' codes from 'bytes' bytes at 'data', which has
 * RWS_PACK_SLACK readable bytes after it.
 */
void rws_decode_bins(const uint8_t* data, size_t bytes, size_t count, uint32_t* codes)
{
  cursor in = { data, data + bytes };
  unsigned order = take_byte(&in);
  unsigned log = take_byte(&in);
  unsigned n_bins = take_byte(&in) + 1u;
  if (order > 1 || log < TABLE_LOG_MIN || log > TABLE_LOG_MAX || n_bins > (1u << log) || count <= order)
    rws_corrupt("invalid bins header");
  uint32_t size = 1u << log;

  uint32_t first = 0;
  if (order == 1) {
    if ((size_t) (in.end - in.at) < sizeof(first))
      rws_corrupt("short bins header");
    memcpy(&first, in.at, sizeof(first));
    in.at += sizeof(first);
  }

  uint32_t lowers[BINS_MAX];
  uint16_t weights[BINS_MAX];
  uint8_t widths[BINS_MAX];
  uint32_t lower = 0;
  uint32_t sum = 0;
  for (unsigned s = 0; s < n_bins; s++) {
    lower += take_varint(&in);
    lowers[s] = lower;
    widths[s] = take_byte(&in);
    uint32_t weight = take_varint(&in);
    if (widths[s] > 32 || weight == 0 || weight > size - sum)
      rws_corrupt("invalid bin");
    weights[s] = (uint16_t) weight;
    sum += weight;
  }
  if (sum != size)
    rws_corrupt("invalid bin weights");

  uint32_t states[LANES];
  for (unsigned lane = 0; lane < LANES; lane++) {
    uint16_t state;
    if ((size_t) (in.end - in.at) < sizeof(state))
      rws_corrupt("short bins header");
    memcpy(&state, in.at, sizeof(state));
    in.at += sizeof(state);
    if (state >= size)
      rws_corrupt("invalid bins state");
    states[lane] = state;
  }

  uint64_t distance_bits = take_varint(&in);
  uint64_t index_bits = take_varint(&in);
  size_t distance_bytes = (size_t) ((distance_bits + 7) / 8);
  size_t index_bytes = (size_t) ((index_bits + 7) / 8);
  if (distance_bytes > (size_t) (in.end - in.at) || index_bytes != (size_t) (in.end - in.at) - distance_bytes)
    rws_corrupt("invalid bins size");
  const uint8_t* distances = in.at;
  const uint8_t* indices = distances + distance_bytes;

  uint8_t spread[TABLE_MAX];
  entry table[TABLE_MAX];
  uint16_t next[BINS_MAX];
  spread_bins(weights, n_bins, log, spread);
  memcpy(next, weights, n_bins * sizeof(*next));
  for (uint32_t p = 0; p < size; p++) {
    unsigned s = spread[p];
    uint32_t x = next[s]++;
    unsigned bits = log - (bit_length(x) - 1);
    table[p] = (entry) { (uint16_t) ((x << bits) - size), (uint8_t) bits, widths[s], lowers[s] };
  }

  size_t m = count - order;
  uint32_t* out = codes + order;
  uint32_t s0 = states[0], s1 = states[1], s2 = states[2], s3 = states[3];
  size_t i = m;
  switch (m % LANES) {
  case 3:
    i--;
    TAKE_NUMBER(i, s2);
    /* fall through */
  case 2:
    i--;
    TAKE_NUMBER(i, s1);
    /* fall through */
  case 1:
    i--;
    TAKE_NUMBER(i, s0);
  }
  while (i != 0) {
    i -= LANES;
    TAKE_NUMBER(i + 3, s3);
    TAKE_NUMBER(i + 2, s2);
    TAKE_NUMBER(i + 1, s1);
    TAKE_NUMBER(i, s0);
  }
  if (index_bits != 0 || distance_bits != 0 || (s0 | s1 | s2 | s3) != 0)
    rws_corrupt("invalid bins");

  if (order == 1) {
    uint32_t code = first;
    codes[0] = code;
    for (i = 1; i < count; i++) {
      code += codes[i] - CENTER;
      codes[i] = code;
    }
  }
}
