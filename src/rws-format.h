#ifndef RWS_FORMAT_H
#define RWS_FORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * File layout
 * -----------
 *
 *   header   8 magic bytes, 1 content byte, version byte
 *   features 1 byte giving the length in bytes of the required feature
 *            bitmap, then the bitmap, least significant byte first
 *   writer   1 byte for its length, then the version of rws that wrote the
 *            file and that of its R, each as major, minor and patch in a
 *            byte each. It is there to be looked at, and a reader skips
 *            it, with whatever a later writer puts after the six bytes.
 *   encoding with RWS_HEADER_ENCODING: 1 byte for its length, and the name
 *            of the native encoding of the session that wrote the file
 *   content  a binding block (workspace) or one item (object)
 *   RWS_END  last decoded byte of the last block, or last byte before
 *            the digest without blocks
 *   digest   RWS_DIGEST_SIZE bytes after the last block, never inside one.
 *            No bytes follow it.
 *
 * Counts and IDs outside vector payloads are LEB128 varints.
 *
 * An element of a logical or integer payload is a 32-bit two's complement
 * integer, least significant byte first, and the least such integer is NA.
 * That width is the format's, whatever the width of R's integers: a
 * reader for an R with wider ones widens what it reads, and a vector with
 * a value outside this range needs an item kind of its own.
 *
 * With RWS_HEADER_BLOCKS, everything between the header and the digest is
 * a sequence of blocks, which decode to the content and RWS_END:
 *
 *   block    decoded size, method byte, [packing], [stored size], data
 *
 * The method byte holds RWS_CODEC_* in its low four bits and RWS_FILTER_*
 * in its high four. With RWS_CODEC_EXTENSION the high four bits select
 * an extra filter. RWS_METHOD_SCALES8 packs doubles with a different
 * scale for each element, with a stored length and its own header.
 * DOMINANT4 and DOMINANT8 store one element, a 16-bit exception count
 * (at most a third of the elements), then two ordinary blocks. The first
 * holds varint counts of unchanged elements before each exception. The
 * second holds the replacements in order, or one for all exceptions.
 * RLE4 and RLE8 store two ordinary numeric blocks, first positive
 * 32-bit lengths, then one value per run. The lengths must sum to
 * the element count, with at most one run per three elements.
 * Neither inner block can require an extension.
 * A filter is what was done to the block's elements
 * before the codec saw them, and is undone after it; see rws-filter.c. A
 * packing filter says how in the block's header:
 *
 *   packing  1 byte: bits per element, and the number of special elements
 *                    in the top two bits
 *            1 byte: scale (RWS_FILTER_PACK8 only)
 *            base, a zigzag varint
 *            8 bytes for each special element (RWS_FILTER_PACK8 only)
 *
 * Stored blocks with a variable-length filter payload include its byte count.
 * PREDICT4 and PREDICT8 contain a prediction header and one or more
 * Zstandard frames of shuffled residuals. They may refer to earlier payloads by
 * position in a bounded history. See rws-predict.c for the layout.
 * FLOAT32 stores exact floats and one exceptional double pattern.
 * A method byte, the pattern and an optional stride precede Zstandard
 * frames of byte planes. See rws-filter.c.
 * COLUMNS4 and COLUMNS8 carry a separate header and frame for linear
 * residuals, mixed-radix values or derived columns. Method 11
 * replaces the frame with the two exception blocks of DOMINANT, using
 * the corresponding elements of an earlier numeric key as defaults. See
 * rws-columns.c and rws-derived.c.
 * A compressed block includes its stored size, smaller than the input
 * to the codec. The data of RWS_CODEC_ZSTD is one
 * Zstandard frame or several, one after another, which together decode to
 * what the codec was given. Every frame in a block has data, and gives the
 * size of it. RWS_CODEC_RECORDS contains a presence byte
 * followed by blocks for a scatter map, the intervening bytes and up to
 * four numeric streams. See encode_records().
 * RWS_CODEC_HEX stores the offset and decoded size of a compressed
 * command frame as two uint32_t values, then 16 bytes per key. Commands
 * 0..3 give dashes in bit 0 and uppercase in bit 1. A larger command
 * copies that value minus three literal bytes from the frame.
 * RWS_CODEC_PREFIX stores a four-byte little-endian prefix length and
 * a frame using that many bytes from the end of the preceding unfiltered
 * blocks. These blocks each have at least RWS_PREFIX_MIN_SIZE decoded
 * bytes. A shorter unfiltered block ends their run. A block with a
 * filter does not: the run goes on after it, without it. The prefix
 * length counts towards the stored size when comparing encodings. A
 * block decodes to at most RWS_BLOCK_SIZE bytes.
 * RWS_CODEC_MODEL stores what the byte coder of rws-bytecoder.h makes of
 * the block, with a stored size like RWS_CODEC_ZSTD. Its model has taken in
 * every earlier block of this codec, of RWS_CODEC_LEARNED and of
 * RWS_CODEC_LEARNED_BLOCK. The first of those stores a block as it is,
 * without a stored size, for the model to take in as well. The second has
 * no stored size and no bytes of its own: one block follows its header,
 * of the same decoded size, without a filter and of none of these three
 * codecs, and what that decodes to is the block, which the model takes in
 * as well. None of the three has a filter. Blocks of RWS_CODEC_MODEL and
 * RWS_CODEC_LEARNED count as unfiltered blocks for the run that a prefix
 * is taken from, and so does the block that follows the header of one of
 * RWS_CODEC_LEARNED_BLOCK.
 * On any of those three codecs the method byte may also name histories
 * to add to the byte model before this block. Each may be used once,
 * in the order linear models, graphics, ggplot, plot structure when
 * several are used together. The first three supply matches only. The
 * last trains the model as if the bytes had come from a LEARNED block.
 * They are fixed bytes of the format, never objects to deserialize.
 * The payload of a vector starts a block of its own
 * unless it is small, so a reader can decode most of it straight into the
 * vector.
 *
 * An item starts with a tag byte: an item kind in the low five bits and
 * RWS_FLAG_* in the rest. An item with RWS_FLAG_SHARED is given the next
 * object id, and later occurrences of the same object are written as
 * RWS_REF to that id. RWS_NULL, RWS_REF, RWS_MISSING_ARG, the four
 * environments and RWS_CHAR have no flags. RWS_SYMBOL, RWS_NAMESPACE,
 * RWS_PACKAGE_ENV, RWS_NATIVE and RWS_CUSTOM have RWS_FLAG_SHARED alone,
 * and RWS_ENV, RWS_EXTPTR, RWS_WEAKREF and RWS_PROMISE always have it.
 * Most kinds take their id as soon as the tag is read;
 * RWS_CLOSURE, RWS_ENV, RWS_WRAP and RWS_NATIVE can only be created once their
 * children are known, so they take it after those children, and write a
 * byte there saying whether a child already defined the object (see
 * write_postorder_marker()).
 *
 * The parent of an RWS_ENV, the environment of an RWS_CLOSURE and that of
 * an RWS_PROMISE or a binding yet to be evaluated are environments. For
 * one that C code had left as R_NilValue, rws 0.3.0 wrote RWS_NULL, which
 * a reader takes for the environment that R's unserialize() would put
 * there. See read_environment().
 *
 * RWS_CUSTOM stores the class and package of a wrapper (an empty package
 * for the session option, "rws" for a built-in) and one item for the
 * representation it returned. The restored object takes the next id after
 * that item. A representation cannot refer back to it. See rws-wrappers.c.
 *
 * RWS_SAME_DATA is a vector with the contents of the object with the given
 * id, sharing its data, and attributes of its own: what was a vector and a
 * wrapper around it, in whichever order they were written; see
 * write_item().
 *
 * Strings have their own id space; see write_string(). With
 * RWS_HEADER_BLOCKS and RWS_HEADER_DICTIONARIES a character vector can
 * also be RWS_STR_DICT.
 * Its entries are ordinary strings (including NA), written once in
 * order of first use. Each element is a 32-bit index into that
 * dictionary, starting at zero, compressed like an integer payload.
 */

#define RWS_MAGIC "\x89RWS\r\n\x1a\n"
#define RWS_MAGIC_SIZE 8

#define RWS_CONTENT_WORKSPACE 'w'
#define RWS_CONTENT_OBJECT 'o'

/* Bits 0..7 are flags. Higher bits identify extensions. Missing high
   bytes are zero. Only set bits require reader support. The wire length
   is independent of the integer used to track features in this build. */
typedef uint64_t rws_features;
#define RWS_FEATURE(bit) (UINT64_C(1) << (bit))

#define RWS_CONTENT_OFFSET RWS_MAGIC_SIZE
#define RWS_VERSION_OFFSET (RWS_CONTENT_OFFSET + 1)
#define RWS_LENGTH_OFFSET (RWS_VERSION_OFFSET + 1)
#define RWS_BITMAP_OFFSET (RWS_LENGTH_OFFSET + 1)

/* The most bytes up to the end of the bitmap that a reader accepts. */
#define RWS_HEADER_MAX (RWS_BITMAP_OFFSET + 255)

/*
 * The digest that ends every stream: XXH64 with seed 0, little-endian, of
 * all the bytes before it as they are stored. It hashes them in two parts:
 * first everything after the bitmap, then the bytes from the magic to the
 * end of the bitmap. A writer to a file rewrites the bitmap once the last
 * block is out, so it could not hash the stream in order without reading
 * the file back.
 */
#define RWS_DIGEST_SIZE 8

typedef struct rws_header {
  rws_features extensions;
  uint8_t flags;
  uint8_t content;
} rws_header;

/*
 * Required features
 * -----------------
 * Set each bit only when the stream needs it. The reader checks the
 * dependencies in rws_decode_header() before restoring any bindings.
 */
#define RWS_HEADER_BLOCKS 0x01
#define RWS_HEADER_ENCODING 0x02
#define RWS_HEADER_DICTIONARIES 0x04
#define RWS_HEADER_CUSTOM 0x08
#define RWS_HEADER_CHUNKS 0x10
#define RWS_HEADER_PAYLOADS 0x20
#define RWS_HEADER_SHADOWED 0x40
#define RWS_HEADER_FRAME_CELLS 0x80

#define RWS_BASE_FLAGS ( \
  RWS_HEADER_BLOCKS | RWS_HEADER_ENCODING | RWS_HEADER_DICTIONARIES | RWS_HEADER_CUSTOM | \
  RWS_HEADER_CHUNKS | RWS_HEADER_PAYLOADS | RWS_HEADER_SHADOWED | RWS_HEADER_FRAME_CELLS \
)

/* Like frame cells, nonzero promise states can occur without blocks. */
#define RWS_VERSION_PROMISE_STATE RWS_FEATURE(8)

/* Block codecs and string references. ADJACENT permits differences
   between adjacent short integer columns in record blocks. */
#define RWS_VERSION_PREFIX RWS_FEATURE(9)
#define RWS_VERSION_ADJACENT RWS_FEATURE(10)
#define RWS_VERSION_RECORDS RWS_FEATURE(11)
#define RWS_VERSION_STRING_PLANES RWS_FEATURE(12)
#define RWS_VERSION_HEX RWS_FEATURE(13)
#define RWS_VERSION_STRING_DELTAS RWS_FEATURE(14)

/* Numeric filters */
#define RWS_VERSION_GRID RWS_FEATURE(15)
#define RWS_VERSION_PATCHES RWS_FEATURE(16)
#define RWS_VERSION_PALETTE RWS_FEATURE(17)
#define RWS_VERSION_DELTA RWS_FEATURE(18)
#define RWS_VERSION_FLOAT32 RWS_FEATURE(19)
#define RWS_VERSION_FLOAT32_STRIDES RWS_FEATURE(20)
#define RWS_VERSION_SCALES RWS_FEATURE(21)
#define RWS_VERSION_PREDICT RWS_FEATURE(22)
#define RWS_VERSION_ORDERED RWS_FEATURE(23)
#define RWS_VERSION_DECIMAL_PREDICTION RWS_FEATURE(29)

/* Column transforms. COLUMNS and DERIVED share filter tags. The first
   byte of the payload selects the method and history. */
#define RWS_VERSION_COLUMNS RWS_FEATURE(24)
#define RWS_VERSION_DERIVED RWS_FEATURE(25)
#define RWS_VERSION_SUMS RWS_FEATURE(26)
#define RWS_VERSION_RATIOS RWS_FEATURE(27)

/* Histories. SHARED_DICTIONARIES reuses a one-column row dictionary.
   Payload references, including transposes, are keys of the column
   history.
   MAPPED_KEYS extends the derived history with columns from row maps. */
#define RWS_VERSION_SHARED_DICTIONARIES RWS_FEATURE(28)
#define RWS_VERSION_MAPPED_KEYS RWS_FEATURE(30)
#define RWS_VERSION_LONG_KEYS RWS_FEATURE(31)

/* Vector layouts */
#define RWS_VERSION_RECYCLED RWS_FEATURE(32)
#define RWS_VERSION_TRANSPOSE RWS_FEATURE(33)
#define RWS_VERSION_MISSING_MASKS RWS_FEATURE(34)
#define RWS_VERSION_ROW_MAPS RWS_FEATURE(35)
#define RWS_VERSION_ROW_PINS RWS_FEATURE(36)

/* Matrices. MATRIX_COLUMN permits one-column row dictionaries.
   WIDE_ROWS extends the wide layout past RWS_WIDE_FEW_ROWS. */
#define RWS_VERSION_MATRIX_ROWS RWS_FEATURE(37)
#define RWS_VERSION_MATRIX_COLUMN RWS_FEATURE(38)
#define RWS_VERSION_WIDE RWS_FEATURE(39)
#define RWS_VERSION_WIDE_ROWS RWS_FEATURE(40)
#define RWS_VERSION_MATRIX_SELECTIONS RWS_FEATURE(41)
#define RWS_VERSION_QR RWS_FEATURE(42)

/* Context coding. LARGE_CONTEXTS permits more than RWS_DICTIONARY_MAX
   labels. CONTEXT_STEPS permits steps and differences from a key. */
#define RWS_VERSION_CONTEXTS RWS_FEATURE(43)
#define RWS_VERSION_LARGE_CONTEXTS RWS_FEATURE(44)
#define RWS_VERSION_CONTEXT_STEPS RWS_FEATURE(45)

/* Numeric blocks with a dominant value. */
#define RWS_VERSION_DOMINANT RWS_FEATURE(46)
/* Changes to a derived key of the same element width. */
#define RWS_VERSION_CHANGES RWS_FEATURE(47)
/* Numeric run lengths and values. */
#define RWS_VERSION_RLE RWS_FEATURE(48)
/* Two adjacent spans of a list written in reverse span order. */
#define RWS_VERSION_COLUMN_ORDER RWS_FEATURE(49)
/* Character vectors of wall-clock timestamps at whole seconds. */
#define RWS_VERSION_TIMESTAMPS RWS_FEATURE(50)
/* Vectors replayed from other elements of the list that holds them. */
#define RWS_VERSION_FIT RWS_FEATURE(51)
/* Vectors of a glm() fit computed from other elements of its list, and
   what a replayed QR matrix keeps for them. */
#define RWS_VERSION_GLM RWS_FEATURE(52)
/* Double matrices that are the product of an earlier matrix and another. */
#define RWS_VERSION_PRODUCTS RWS_FEATURE(53)
/* Character vectors that spell whole numbers. */
#define RWS_VERSION_DIGITS RWS_FEATURE(54)
/* Character vectors of dates, as years and days within them. */
#define RWS_VERSION_DATES RWS_FEATURE(55)
/* Derived blocks that say what they predict where a term is missing. */
#define RWS_VERSION_MISSING_TERMS RWS_FEATURE(56)
/* Corrections of a vector that RWS_VERSION_FIT replays. */
#define RWS_VERSION_FIT_CORRECTIONS RWS_FEATURE(57)
/* Character vectors that are rows of an earlier one. */
#define RWS_VERSION_STRING_ROWS RWS_FEATURE(58)
/* Columns of the model matrix of a replayed QR matrix that are looked up in
   the model frame of the fit, and lists written in any order. */
#define RWS_VERSION_QR_LOOKUPS RWS_FEATURE(59)
/* Derived blocks of the logarithms of an earlier column, or of their
   differences. */
#define RWS_VERSION_LOGARITHMS RWS_FEATURE(60)
/* Double columns replayed from earlier columns and named coefficients. */
#define RWS_VERSION_PREDICTIONS RWS_FEATURE(61)
/* The columns of a table coded together: RWS_TABLE_MARKER. Also the
   selection of a row map coded from what the reader knows of each row of
   the source: see rws-rows.c. */
#define RWS_VERSION_TABLES RWS_FEATURE(62)
/* Blocks coded by a model that lasts from one to the next:
   RWS_CODEC_MODEL, RWS_CODEC_LEARNED and RWS_CODEC_LEARNED_BLOCK. Also
   derived blocks that are a header alone, for want of a bit of their
   own: one whose key gives every element. */
#define RWS_VERSION_BYTE_MODEL RWS_FEATURE(63)

#define RWS_BLOCK_VERSIONS ( \
  RWS_VERSION_PREFIX | RWS_VERSION_ADJACENT | RWS_VERSION_RECORDS | \
  RWS_VERSION_STRING_PLANES | RWS_VERSION_HEX | RWS_VERSION_STRING_DELTAS | \
  RWS_VERSION_GRID | RWS_VERSION_PATCHES | RWS_VERSION_PALETTE | RWS_VERSION_DELTA | \
  RWS_VERSION_FLOAT32 | RWS_VERSION_FLOAT32_STRIDES | RWS_VERSION_SCALES | \
  RWS_VERSION_PREDICT | RWS_VERSION_ORDERED | RWS_VERSION_DECIMAL_PREDICTION | \
  RWS_VERSION_COLUMNS | RWS_VERSION_DERIVED | RWS_VERSION_SUMS | RWS_VERSION_RATIOS | \
  RWS_VERSION_SHARED_DICTIONARIES | RWS_VERSION_MAPPED_KEYS | RWS_VERSION_LONG_KEYS | \
  RWS_VERSION_RECYCLED | RWS_VERSION_TRANSPOSE | RWS_VERSION_MISSING_MASKS | \
  RWS_VERSION_ROW_MAPS | RWS_VERSION_ROW_PINS | \
  RWS_VERSION_MATRIX_ROWS | RWS_VERSION_MATRIX_COLUMN | RWS_VERSION_WIDE | \
  RWS_VERSION_WIDE_ROWS | RWS_VERSION_MATRIX_SELECTIONS | RWS_VERSION_QR | \
  RWS_VERSION_CONTEXTS | RWS_VERSION_LARGE_CONTEXTS | RWS_VERSION_CONTEXT_STEPS | \
  RWS_VERSION_DOMINANT | RWS_VERSION_CHANGES | RWS_VERSION_RLE | RWS_VERSION_COLUMN_ORDER | \
  RWS_VERSION_TIMESTAMPS | RWS_VERSION_FIT | RWS_VERSION_GLM | RWS_VERSION_PRODUCTS | \
  RWS_VERSION_DIGITS | RWS_VERSION_DATES | \
  RWS_VERSION_MISSING_TERMS | RWS_VERSION_FIT_CORRECTIONS | RWS_VERSION_STRING_ROWS | \
  RWS_VERSION_QR_LOOKUPS | RWS_VERSION_LOGARITHMS | RWS_VERSION_PREDICTIONS | \
  RWS_VERSION_TABLES | RWS_VERSION_BYTE_MODEL \
)

#define RWS_KNOWN_FEATURES (RWS_BASE_FLAGS | RWS_VERSION_PROMISE_STATE | RWS_BLOCK_VERSIONS)

/* Reserve the same space before and after the last block is flushed.
   A writer with more features can grow the bitmap without moving data
   already written or changing the format version. */
#define RWS_BITMAP_BYTES 8
#if RWS_KNOWN_FEATURES > (UINT64_MAX >> (64 - 8 * RWS_BITMAP_BYTES))
# error "Increase RWS_BITMAP_BYTES to hold all the known extensions"
#endif
#define RWS_HEADER_SIZE (RWS_BITMAP_OFFSET + RWS_BITMAP_BYTES)

/* The bytes of the versions of rws and R that follow the bitmap. */
#define RWS_WRITER_BYTES 6

/*
 * Block methods
 * -------------
 * The low nibble selects a codec. Only STORED and ZSTD can be combined
 * with ordinary filters. EXTENSION uses the high nibble to number the
 * filters past the first sixteen.
 */
#define RWS_CODEC_STORED 0
#define RWS_CODEC_ZSTD 1
#define RWS_CODEC_EXTENSION 2
#define RWS_CODEC_PREFIX 3
#define RWS_CODEC_RECORDS 4
#define RWS_CODEC_STRING_PLANES 5
#define RWS_CODEC_HEX 6
#define RWS_CODEC_MODEL 7
#define RWS_CODEC_LEARNED 8
#define RWS_CODEC_LEARNED_BLOCK 9
#define RWS_CODEC_MASK 0x0f
#define RWS_MODEL_LINEAR 0x10
#define RWS_MODEL_PLOT_STRUCTURE 0x20
#define RWS_MODEL_GRAPHICS 0x40
#define RWS_MODEL_GGPLOT 0x80
#define RWS_MODEL_HISTORIES (RWS_MODEL_LINEAR | RWS_MODEL_PLOT_STRUCTURE | RWS_MODEL_GRAPHICS | RWS_MODEL_GGPLOT)

#define RWS_FILTER_NONE 0
#define RWS_FILTER_SHUFFLE4 1 /* bytes of 4-byte elements, shuffled */
#define RWS_FILTER_SHUFFLE8 2
#define RWS_FILTER_PACK4 3    /* 32-bit integers, bit-packed */
#define RWS_FILTER_PACK8 4    /* doubles, bit-packed */
#define RWS_FILTER_PATCHES4 5
#define RWS_FILTER_PATCHES8 6
#define RWS_FILTER_PALETTE4 7
#define RWS_FILTER_PALETTE8 8
#define RWS_FILTER_DELTA4 9
#define RWS_FILTER_DELTA8 10
#define RWS_FILTER_FLOAT32 11
#define RWS_FILTER_PREDICT4 12
#define RWS_FILTER_PREDICT8 13
#define RWS_FILTER_COLUMNS4 14
#define RWS_FILTER_COLUMNS8 15

/* The block header translates extended methods to these filters. */
#define RWS_METHOD_SCALES8 0x02
#define RWS_FILTER_SCALES8 16
#define RWS_METHOD_DOMINANT4 0x12
#define RWS_METHOD_DOMINANT8 0x22
#define RWS_FILTER_DOMINANT4 17
#define RWS_FILTER_DOMINANT8 18
#define RWS_METHOD_RLE4 0x32
#define RWS_METHOD_RLE8 0x42
#define RWS_FILTER_RLE4 19
#define RWS_FILTER_RLE8 20

/* String planes carry a one-byte stride and one frame in stride order. */
#define RWS_MAX_STRING_STRIDE 64

/*
 * Gather short numeric payloads within a block. The decoder restores the
 * original byte order before reading any items, so objects, attributes and
 * references keep their positions. Scalar integer ids often have a very
 * different range from the other integers in the same record.
 *
 * A presence byte selects the parts below, each an independent block with
 * no column history. A map entry holds the gap after the preceding payload
 * in its high 20 bits, the byte length (a multiple of four below 4096)
 * and the numeric stream relative to RWS_RECORD_LOGICAL in its low two bits.
 *
 * With bit 6 set, the only numeric stream holds equal-length integer
 * columns in row order. Each row starts with a literal, then differences
 * from the column to its left modulo 2^32, including the bits of NA_INTEGER.
 */
#define RWS_RECORD_ADJACENT 0x40u
#define RWS_RECORD_LENGTH_MASK 0xffcu
enum {
  RWS_RECORD_MAP,
  RWS_RECORD_BYTES,
  RWS_RECORD_LOGICAL,
  RWS_RECORD_INTEGER,
  RWS_RECORD_DOUBLE,
  RWS_RECORD_ID,
  RWS_RECORD_PARTS
};

#define RWS_PACK_BITS_MASK 0x3f
#define RWS_PACK_SPECIAL_SHIFT 6

/* The most that a packed block can have of elements kept as they are. */
#define RWS_MAX_SPECIAL 3

/* The highest power of ten that packed doubles are divided by. */
#define RWS_MAX_EXPONENT 9

/* PACK8 and PATCHES8 share a scale byte. Codes 10..18 multiply by
   10^-1..10^-9, and 19..80 divide by the integers 3..64. */
#define RWS_GRID_OFFSET 16
#define RWS_MAX_GRID (RWS_GRID_OFFSET + 64)

/* Whole numbers up to 2^53 are doubles exactly. */
#define RWS_WHOLE_LIMIT 9007199254740992.0

/* Unpacking may read this far past the packed elements. */
#define RWS_PACK_SLACK 8

/* The first byte of a float32, prediction or column payload selects
   the method within its filter. See rws_block_version() for the features
   each method requires. */
#define RWS_FLOAT32_STRIDE 2
#define RWS_ORDERED_FIRST 4
#define RWS_DECIMAL_PREDICTION 6
#define RWS_DERIVED_FIRST 4
#define RWS_SUMS_FIRST 7
#define RWS_RECYCLED_FIRST 9
#define RWS_RATIO_FIRST 10
#define RWS_CHANGES_FIRST 11
#define RWS_LOGARITHMS_FIRST 12
/* A derived method is the low nibble of its byte. The high one is zero, or
   the block's fill with RWS_VERSION_MISSING_TERMS: see rws-derived.c. */
#define RWS_DERIVED_METHOD 0x0f

/*
 * Vector lengths
 * --------------
 * A reserved length introduces another representation of the payload.
 * Attributes still follow the vector in the usual order.
 *
 * PAYLOAD and TRANSPOSE name a slot in the payload history. TRANSPOSE
 * adds the number of rows in the result. MASK names a slot of missing
 * positions, followed by the non-missing elements in order.
 *
 * MATRIX stores a row dictionary, WIDE the dimensions and row-major
 * data (rws-matrix.c). QR stores a model matrix and the data needed to
 * replay its factorization (rws-qr.c). FIT stores what replays the
 * effects or the residuals of a fit from other elements of its list.
 * GLM stores what computes a vector of a glm() fit from other elements
 * of its list (rws-glm.c).
 *
 * STRING_DELTA precedes the length of an RWS_STR. References are zigzag
 * differences from the last non-missing string id, initially zero.
 * New strings and NA retain their usual representation.
 *
 * ROW_PIN precedes a numeric literal's length with a varint mask of
 * keys to keep until the enclosing list ends. ROW_MAP selects elements
 * of an earlier column. SELECTION selects rows or columns of an earlier
 * matrix. All three require the row map history from the start of the
 * stream (rws-rows.c), and so does PRODUCT, which multiplies an earlier
 * matrix by another (rws-product.c).
 *
 * ROW_MAP in place of an RWS_STR length selects elements of an earlier
 * character vector instead. Its slot is one in the history of those, and
 * the map is the one that numeric columns use. The strings all have ids,
 * and take no others.
 *
 * CONTEXT replaces a logical, integer or double vector's length or the
 * row count of RWS_STR_DICT. The rows, distinct count, model, contexts,
 * optional derived key and coded size precede the distinct values in
 * first-use order and the range-coded indices (rws-contexts.c).
 */
#define RWS_PAYLOAD_MARKER UINT64_MAX
#define RWS_MATRIX_MARKER (UINT64_MAX - 1)
#define RWS_WIDE_MARKER (UINT64_MAX - 2)
#define RWS_STRING_DELTA_MARKER (UINT64_MAX - 3)
#define RWS_ROW_PIN_MARKER (UINT64_MAX - 4)
#define RWS_ROW_MAP_MARKER (UINT64_MAX - 5)
#define RWS_MASK_MARKER (UINT64_MAX - 6)
#define RWS_TRANSPOSE_MARKER (UINT64_MAX - 7)
#define RWS_RECYCLED_MARKER (UINT64_MAX - 8)
#define RWS_SELECTION_MARKER (UINT64_MAX - 9)
#define RWS_QR_MARKER (UINT64_MAX - 10)
#define RWS_CONTEXT_MARKER (UINT64_MAX - 11)

/* In place of a list length, followed by the length (at most 256) and
   three zero-based bytes: first, middle and last, with first < middle
   <= last. Write middle through last before first through middle - 1. */
#define RWS_COLUMN_ORDER_MARKER (UINT64_MAX - 12)

/* In place of a list length, followed by the length (at most 256) and a
   byte for each element: its zero-based position, in the order that the
   elements are written in. */
#define RWS_LIST_ORDER_MARKER (UINT64_MAX - 19)

/* In place of a STR length, an unshared INT item without attributes.
   Seconds since 1970-01-01 00:00:00, days of exactly 86400 seconds.
   NA_INTEGER stands for NA_STRING. The result uses the native ASCII
   spelling YYYY-MM-DD HH:MM:SS. Every nonmissing element takes a
   string id, even if it repeats an earlier string. */
#define RWS_TIMESTAMP_MAX (1024 * 1024)
#define RWS_TIMESTAMP_MARKER (UINT64_MAX - 13)

/* In place of a STR length, two unshared INT items of the same length
   without attributes: years from 0 to 9999, and days within them from
   zero. NA_INTEGER in both stands for NA_STRING, and in the year alone,
   with a day of zero, for an empty string. The result uses the native
   ASCII spelling YYYY-MM-DD. Each date takes a string id where the
   vector first has it, even if an earlier vector had the string. No more
   than RWS_TIMESTAMP_MAX elements. */
#define RWS_DATE_MARKER (UINT64_MAX - 18)
#define RWS_DATE_YEARS 10000

/*
 * In place of the length of an RWS_REAL that is an element of a list:
 * that length, a byte of RWS_FIT_*, the number of steps, the places of
 * the QR matrix, of its auxiliary vector, of the response and, with their
 * flags, of the weights and of the offset, the scalars of the steps as
 * doubles, as many again with RWS_FIT_RESIDUALS, corrections as those of
 * RWS_GLM_MARKER with RWS_FIT_CORRECTED, and the XXH64 of the bytes of the
 * vector, with seed 0. RWS_FIT_CORRECTED needs
 * RWS_VERSION_FIT_CORRECTIONS, and at least one correction.
 *
 * A place is a count from 1 to RWS_FIT_DEPTH and that many varint
 * positions: the first in the list whose elements are being read, which
 * has that element already, and each later one in the list that the one
 * before it led to. See rws-qr.c.
 */
#define RWS_FIT_MARKER (UINT64_MAX - 14)
#define RWS_FIT_FUSED 0x01
#define RWS_FIT_RESIDUALS 0x02
#define RWS_FIT_WEIGHTED 0x04
#define RWS_FIT_OFFSET 0x08
#define RWS_FIT_CORRECTED 0x10
#define RWS_FIT_DEPTH 4

/*
 * In place of the length of an RWS_REAL that is an element of a list:
 * that length, a byte of RWS_GLM_*, and
 *
 *   for RWS_GLM_FITTED and RWS_GLM_RESIDUALS, a byte of RWS_LINK_* and
 *     the place of its linear predictors, as for RWS_FIT_MARKER; for
 *     RWS_GLM_RESIDUALS, the place of the response too. Each leads to a
 *     vector of that length: of doubles, or for the response of doubles
 *     or integers
 *   a varint count of corrections and, for each, the varint distance in
 *     elements from the one before it (from the first element for the
 *     first) and the 8 bytes of the element
 *   the XXH64 of the bytes of the vector, with seed 0
 *
 * Both of the first two come from the last replayed QR matrix with
 * RWS_QR_PRODUCT or RWS_QR_KEEPS_SCALES, which ends what the one before
 * it kept: RWS_GLM_PRODUCT is the product that it kept, and
 * RWS_GLM_WEIGHTS zero for each of the first p elements and then the
 * squares of the scales that it kept. Either is kept for one vector. The
 * other two are functions of elements that the list has already: see
 * rws-glm.c.
 */
#define RWS_GLM_MARKER (UINT64_MAX - 15)

enum {
  RWS_GLM_PRODUCT,
  RWS_GLM_WEIGHTS,
  RWS_GLM_FITTED,
  RWS_GLM_RESIDUALS,
  RWS_GLM_KINDS
};

/* The link functions that a reader computes as R does, with rws_exp()
   for the C library's exp(). */
enum {
  RWS_LINK_IDENTITY,
  RWS_LINK_LOG,
  RWS_LINK_LOGIT,
  RWS_LINK_INVERSE,
  RWS_LINKS
};

/* In place of the length of a double vector: a matrix that is an earlier
   matrix times another, as prcomp() computes its scores. The rows and
   columns of the result as varints, a byte of RWS_PRODUCT_*, and the slot
   of the source in the history of row maps, whose length over the rows
   gives its columns. Then the factor, with a row for each column of the
   source: its slot in that history with RWS_PRODUCT_FACTOR_KEY, and
   otherwise its doubles. Then a center and a scale for each column of the
   source, as doubles, where the flags name them, and the XXH64 of the
   bytes of the result, with seed 0. See rws-product.c. */
#define RWS_PRODUCT_MARKER (UINT64_MAX - 16)
#define RWS_PRODUCT_FUSED 0x01
#define RWS_PRODUCT_CENTER 0x02
#define RWS_PRODUCT_SCALE 0x04
#define RWS_PRODUCT_FACTOR_KEY 0x08

/* A double column, followed by its row count, a byte each for the
   rounding and number of terms, the terms (see rws-predictions.c),
   their double coefficients and the XXH64 of the resulting column. */
#define RWS_PREDICTION_MARKER (UINT64_MAX - 20)

/*
 * Ahead of the length of an RWS_LIST, or of what comes in its place: the
 * number of rows, from RWS_TABLE_MIN_ROWS to RWS_TABLE_MAX_ROWS, the number
 * of coded columns, from 1 to RWS_TABLE_MAX_COLUMNS, for each of them the
 * number of its labels and a byte of RWS_TABLE_*, and the size of the
 * coded bytes, which follow and are what rws-tablecodec.h makes of the
 * columns. The rows times the columns are no more than
 * RWS_TABLE_MAX_CELLS, and eight bytes for each no more than
 * RWS_MAX_EXPANSION times the coded bytes.
 *
 * A coded column holds whole numbers, with one value for a missing
 * element. With labels, of which it has no more than RWS_TABLE_MAX_LABELS,
 * each number is a code from zero to one less than their count.
 *
 * In place of the length of an RWS_LGL, RWS_INT or RWS_REAL that is an
 * element of that list, followed by the position of a coded column: the
 * vector has the numbers of that column, and one more than each with
 * RWS_TABLE_ONE_BASED. A missing element is NA. The numbers are within
 * what an integer holds, or within RWS_WHOLE_LIMIT either side of zero
 * for a double. The vector enters the histories as a literal does, but
 * for those of missing masks, which it leaves alone.
 *
 * In place of the length of an RWS_STR that is an element of that list,
 * followed by the position of a coded column that has RWS_TABLE_STRINGS:
 * the strings that its labels are, in the order of their codes, each as
 * an element of a character vector is written. None is NA. A missing
 * element is NA. The vector enters the histories as the indices of a
 * dictionary do: the index of an element is the number of different
 * strings ahead of where its own first occurs, NA counting as one.
 *
 * A column is taken at most once, and one that is not taken is ignored.
 */
#define RWS_TABLE_MARKER (UINT64_MAX - 21)
#define RWS_TABLE_ONE_BASED 0x01
#define RWS_TABLE_STRINGS 0x02
#define RWS_TABLE_MIN_ROWS 4096
#define RWS_TABLE_MAX_ROWS (1u << 24)
#define RWS_TABLE_MAX_COLUMNS 256
#define RWS_TABLE_MAX_CELLS (1u << 26)
#define RWS_TABLE_MAX_LABELS (1u << 20)

/* In place of a STR length, a byte with the least number of digits (1 to
   RWS_DIGITS_MAX) and perhaps RWS_DIGITS_REPEAT, a byte each for the sizes
   of a prefix and a suffix, their ASCII bytes, and an unshared INT or REAL
   item without attributes of at most RWS_DIGITS_ROWS whole numbers. Each
   stands for the prefix, its digits, with zeros in front up to the least
   number, and the suffix. NA_INTEGER, or a double with the bits of
   RWS_DIGITS_NA, stands for NA_STRING.

   With RWS_DIGITS_REPEAT, each number takes a string id where it first
   occurs. Without it, every nonmissing element takes one. Either way
   that is so even for a string that has an id already. */
#define RWS_DIGITS_ROWS (1024 * 1024)
#define RWS_DIGITS_MARKER (UINT64_MAX - 17)
#define RWS_DIGITS_MAX 15
#define RWS_DIGITS_AFFIX_MAX 64
#define RWS_DIGITS_REPEAT 0x80
#define RWS_DIGITS_NA UINT64_C(0x7ff00000000007a2)

/* A derived key less, or over, a table that is recycled along it, as
   sweep() and scale() compute an array. The tables come in place of the
   length of the double vector whose blocks use them: a byte of
   RWS_RECYCLED_*, how many consecutive elements share an entry, the
   number of entries, that length (no marker), and one payload holding
   the entries of
   each table as doubles, those subtracted first. See rws-derived.c. */
#define RWS_RECYCLED_SUBTRACT 0x01
#define RWS_RECYCLED_DIVIDE 0x02

/* A zero dictionary size introduces chunks of at most 65536 rows.
   Each starts with its label count. Zero means ordinary strings.
   Otherwise the count itself is the escape index, with escaped strings
   in row order after all indices. */
#define RWS_CHUNK_ROWS 65536
#define RWS_CHUNK_LABELS 16384

/* The most entries in the dictionary of one character vector, but for a
   coded one with RWS_VERSION_LARGE_CONTEXTS. */
#define RWS_DICTIONARY_BITS 12
#define RWS_DICTIONARY_MAX (1u << RWS_DICTIONARY_BITS)

/* The longest name of an encoding that is written or read. */
#define RWS_ENCODING_MAX 63

/* Item tags and flags */
enum {
  RWS_NULL = 0,
  RWS_REF = 1,         /* id */
  RWS_MISSING_ARG = 2,
  RWS_GLOBAL_ENV = 3,
  RWS_BASE_ENV = 4,
  RWS_EMPTY_ENV = 5,
  RWS_ROOT_ENV = 6,    /* the environment being saved, or loaded into */
  RWS_NAMESPACE = 7,   /* n, n strings: the namespace spec */
  RWS_PACKAGE_ENV = 8, /* string: the environment's name */
  RWS_SYMBOL = 9,      /* string */
  RWS_CHAR = 10,       /* string */
  RWS_LGL = 11,        /* n, payload */
  RWS_INT = 12,
  RWS_REAL = 13,
  RWS_CPLX = 14,
  RWS_RAW = 15,
  RWS_STR = 16,        /* n, n strings */
  RWS_LIST = 17,       /* n, n items */
  RWS_EXPR = 18,
  RWS_PAIRLIST = 19,   /* n, shape, [n cell types], n cells, tail item */
  RWS_CLOSURE = 20,    /* RWS_CLOSURE_*, formals, body, env, [marker] */
  RWS_ENV = 21,        /* parent, marker, RWS_ENV_*, [hash table size, chains], binding block or frame cells */
  RWS_EXTPTR = 22,     /* tag, protected */
  RWS_WEAKREF = 23,
  RWS_OBJECT = 24,
  RWS_WRAP = 25,       /* RWS_WRAP_*, wrapped vector, [marker] */
  RWS_NATIVE = 26,     /* n, n hook items, marker, size, R serialization */
  RWS_SAME_DATA = 27,  /* id */
  RWS_PROMISE = 28,    /* RWS_PROMISE_*, code, then env, or value and [env] */
  RWS_STR_DICT = 29,   /* n, k, k strings, n indices */
  RWS_CUSTOM = 30,     /* class string, package string, item */
  RWS_END = 31
};

#define RWS_KIND_MASK 0x1f
#define RWS_FLAG_ATTR 0x20   /* attributes follow, ended by RWS_NULL */
#define RWS_FLAG_S4 0x40
#define RWS_FLAG_SHARED 0x80

/* Reserve this exact byte in item position for future kinds.
   It introduces an unsigned LEB128 kind ID >= 32, a byte of RWS_FLAG_*
   with the low five bits clear, then the kind's payload. Each new kind
   requires its own feature bit. No such kind is assigned yet.
   Only 0x1f ends a stream. See vignettes/development.Rmd. */
#define RWS_ITEM_ESCAPE 0x3f

/* Flags on the RWS_NULL ending the attributes. */
#define RWS_NULL_GROWABLE 0x20
#define RWS_NULL_INVERT_OBJECT 0x40 /* object bit differs from what setting class gives */

#define RWS_MARKER_NEW 0
#define RWS_MARKER_DEFINED 1 /* followed by the object's id */

/* Which cells of a pairlist are LANGSXP or DOTSXP rather than LISTSXP. */
#define RWS_SHAPE_LIST 0  /* none */
#define RWS_SHAPE_CALL 1  /* the first is LANGSXP */
#define RWS_SHAPE_MIXED 2 /* given by a byte per cell: one of the other three */
#define RWS_SHAPE_DOTS 3  /* the first is DOTSXP */

/* The high four bits of a cell's flag byte hold what rws_cell_note() returns.
   Its attributes and S4 bit are here, never on the run's tag. A reader
   refuses the unassigned bit. */
#define RWS_CELL_TAG 0x01
#define RWS_CELL_ATTR 0x02
#define RWS_CELL_S4 0x04
#define RWS_CELL_UNASSIGNED 0x08
#define RWS_CELL_NOTE_SHIFT 4

/*
 * The low bits of a binding's flag byte hold its rws_binding_type. Two
 * more hold what rws_binding_missing() returns. A forced binding with
 * RWS_BINDING_PROMISE_ENV is followed, after its value, by the environment
 * that its promise still holds.
 *
 * The value of an RWS_BINDING_VALUE binding can be an RWS_PROMISE, which
 * makes the binding a delayed or a forced one. A shared default argument
 * is an RWS_BINDING_DELAYED with the missing bits set, the promise as
 * its code and RWS_EMPTY_ENV as its environment. See share_promise().
 */
#define RWS_BINDING_TYPE_MASK 0x07
#define RWS_BINDING_LOCKED 0x08
#define RWS_BINDING_MISSING_SHIFT 4
#define RWS_BINDING_MISSING_MASK 0x03
#define RWS_BINDING_PROMISE_ENV 0x40
#define RWS_BINDING_SHADOWED 0x80

/* Only when names repeat, the count of bindings is followed by this
   otherwise invalid flags byte and the count of shadowed bindings. */
#define RWS_BINDING_DUPLICATES 0xff

/*
 * A promise that has its value is followed by that after its code, and
 * with RWS_PROMISE_ENV by the environment it still holds. One that has
 * no value is followed by its environment. The remaining bits hold
 * PRSEEN, zero unless RWS_VERSION_PROMISE_STATE is set.
 */
#define RWS_PROMISE_FORCED 0x01
#define RWS_PROMISE_ENV 0x02
#define RWS_PROMISE_SEEN_SHIFT 2

/* Whether R's JIT compiler has decided about a closure; see rws_closure_jit(). */
#define RWS_CLOSURE_NOJIT 0x01
#define RWS_CLOSURE_MAYBEJIT 0x02

/* RWS_ENV_HASHED is followed by the size of the hash table, and by how
   many of its chains have a binding. */
#define RWS_ENV_LOCKED 0x01
#define RWS_ENV_HASHED 0x02
#define RWS_ENV_CELLS 0x04

/* RWS_ENV_CELLS is followed by a count and that many cells in frame
   order. Each has a flags byte, a symbol or NULL, its value (including
   a promise as such) and, with RWS_FRAME_ATTR, its attributes. */
#define RWS_FRAME_NOTE_MASK 0x0f
#define RWS_FRAME_S4 0x10
#define RWS_FRAME_ATTR 0x20
#define RWS_FRAME_LOCKED 0x40
#define RWS_FRAME_ACTIVE 0x80

/*
 * What a wrapper knows about its vector; see rws_wrapper_metadata(). The
 * low bits are 0 if nothing is known about its order, and R's code for
 * the order plus three otherwise.
 */
#define RWS_WRAP_SORTED_MASK 0x07
#define RWS_WRAP_SORTED_BIAS 3
#define RWS_WRAP_NO_NA 0x08

/* In the encoding that the header names, which matters for other than ASCII. */
#define RWS_ENC_NATIVE 0
#define RWS_ENC_UTF8 1
#define RWS_ENC_LATIN1 2
#define RWS_ENC_BYTES 3

/*
 * Shared payload limits
 * ---------------------
 * Some of these bounds are checked on input. Others determine the meaning
 * of an index into history that is never written out. Changing either can
 * require a new format feature. Keep search thresholds and I/O buffer
 * sizes separate: a writer can change its choices without changing these.
 */
#define RWS_VARINT_MAX 10
#define RWS_BLOCK_SIZE ((size_t) 1 << 18)

/* Even a constant block with no payload takes at least four bytes
   when it decodes to more than one byte. */
#define RWS_MAX_EXPANSION (RWS_BLOCK_SIZE / 4)

/* Keep the suffix of a run of unfiltered blocks of at least this size:
   a shorter one ends the run. A prefix reference names at least this many
   bytes as well. */
#define RWS_PREFIX_MIN_SIZE ((size_t) 4096)
#define RWS_PREFIX_SIZE (8 * RWS_BLOCK_SIZE)

/* A payload reference has RWS_PAYLOAD_MARKER in place of the length,
   followed by a slot byte. Both sides advance the ring on eligible
   literals only, before attributes: those of RWS_PAYLOAD_MIN through
   RWS_PAYLOAD_BUDGET bytes, inclusive. Before a literal takes the next
   slot, the oldest entries leave until a slot is free and the literal
   fits within the budget together with those that remain. */
#define RWS_PAYLOAD_MIN 16384
#define RWS_PAYLOAD_SLOTS 256
#define RWS_PAYLOAD_BUDGET (16u << 20)
#if RWS_PAYLOAD_SLOTS != 256
# error "The reader takes every slot byte as a valid slot"
#endif

/* Prediction keys are numbered newest first. The 16-bit keys in
   rws-predict.c and fixed-point keys in rws-columns.c retain only the
   first RWS_KEY_ROWS rows. Key conversion, lookup hashing and collision
   handling must agree even when a writer changes how it picks a method. */
#define RWS_KEY_MIN_ROWS 1024
#define RWS_KEY_ROWS 524288
#define RWS_KEY_COLUMNS 20
#define RWS_LOOKUP_BITS 14
#define RWS_COLUMN_KEYS 10
#define RWS_COLUMN_SCALE 1024
#define RWS_SLOPE_SCALE 65536

/* Full-precision keys in rws-derived.c have a separate history. Evict
   oldest first until both limits hold. A key counts no more than the
   whole budget, and keeps only that much of itself unless the file sets
   RWS_VERSION_LONG_KEYS: then it keeps up to RWS_DERIVED_KEY_MAX bytes. */
#define RWS_DERIVED_KEYS 16
#define RWS_DERIVED_BUDGET (24u * 1024 * 1024)
#define RWS_DERIVED_KEY_MAX (64u << 20)
#define RWS_DERIVED_SEGMENTS 16

/* Row maps extend the same history. Earlier derived blocks can only
   refer to the prefix that fits the original limits. */
#define RWS_ROW_KEYS 32
#define RWS_ROW_BUDGET (48u * 1024 * 1024)
#define RWS_ROW_MAX_ROWS 524288

/* The most rows, or columns, of a matrix that a selection takes its
   lines from. */
#define RWS_SELECTION_MAX_LINES 524288

/* The selections that a later one of the rows of as long a source is
   coded from: those of the row maps written last. */
#define RWS_ROW_SELECTIONS 4

/* Columns written through a row map have their own history, evicted
   oldest first, so they never push a row map's source out of the other. */
#define RWS_MAPPED_KEYS 32
#define RWS_MAPPED_BUDGET (24u * 1024 * 1024)

/* The character vectors that a row map can select from: every one of
   RWS_KEY_MIN_ROWS to RWS_ROW_MAX_ROWS elements that is not a reference
   and not written through a row map itself. Each enters once its elements
   are complete and before its attributes, and the oldest leave first, until
   no more than this many are left with no more than this many elements.
   Nothing pins them, so a table with more character columns than keys would
   lose every one: each that misses its source evicts that of the next. */
#define RWS_STRING_KEYS 128
#define RWS_STRING_KEY_ROWS (6u * 1024 * 1024)

/* Both sides derive the mask slots from ordinary literals in stream order.
   The row limits are inclusive. */
#define RWS_MASK_SLOTS 8
#define RWS_MASK_MIN_ROWS 4096
#define RWS_MASK_MAX_ROWS 1048576

/* Patches and per-element decimal scales share the bound on verbatim
   exceptions. Scale codes bias the exponent by RWS_SCALE_LIMIT. */
#define RWS_PALETTE_LIMIT 2048
#define RWS_PATCH_LIMIT 1024
#define RWS_SCALE_LIMIT 22
#define RWS_SCALE_EXCEPTION (2 * RWS_SCALE_LIMIT + 1)

/* Row dictionaries and wide matrices share the decoded byte limit. */
#define RWS_MATRIX_MIN_ROWS 1024
#define RWS_MATRIX_MAX_ROWS 524288
#define RWS_MATRIX_MAX_COLUMNS 256
#define RWS_WIDE_FEW_ROWS 16
#define RWS_WIDE_MAX_ROWS 65536
#define RWS_MATRIX_MAX_BYTES (64u << 20)

/* Independent one-column dictionaries of at most 512 KiB take successive
   slots starting at zero, wrapping after the fourth. With bit 28, a zero
   distinct count for one column introduces a slot byte and a varint
   count of additional values. The index addresses the slot followed by
   those values. Only the additional values follow the index. Neither a
   reference nor its extension changes the slots. */
#define RWS_DICTIONARY_SLOTS 4
#define RWS_DICTIONARY_BYTES (512u << 10)

/* A reader of a replayed QR matrix runs a step on every element for each
   earlier column. */
#define RWS_QR_MAX_COLUMNS 256

/* Context keys: the newest RWS_CONTEXT_KEYS logical, integer and double
   vectors and dictionary indices of RWS_CONTEXT_MIN_ROWS to
   RWS_CONTEXT_MAX_ROWS elements, four bytes each, evicted oldest first
   until both limits hold. A payload reference, transposed or not, is
   one of them. A coded vector has as many rows, and no more than
   RWS_CONTEXT_LEVELS contexts. Its model has at most RWS_CONTEXT_MAX_CONTEXTS contexts:
   one more is one that has not been seen. A vector whose model makes
   more than RWS_CONTEXTS_PER_BYTE for each of its coded bytes is
   invalid (#557). A context that codes nothing, as each of a key of
   distinct ids makes, takes no coded bytes and up to about 170 bytes of
   a reader's model, so that 256 of them take less than the
   RWS_MAX_EXPANSION bytes a coded byte can stand for; numbers a context
   has seen beyond its first cost coded bits. Changing any of these
   changes what a file means. */
#define RWS_CONTEXT_KEYS 24
#define RWS_CONTEXT_BUDGET (48u << 20)
#define RWS_CONTEXT_MIN_ROWS 1024
#define RWS_CONTEXT_MAX_ROWS (1u << 21)
#define RWS_CONTEXT_LEVELS 3
#define RWS_CONTEXT_MAX_CONTEXTS (1u << 21)
#define RWS_CONTEXTS_PER_BYTE 256

/* Room for everything a block has ahead of its data. */
#define RWS_BLOCK_HEADER_MAX 64

/* How the elements of one block are packed; see rws-filter.c. */
typedef struct rws_packing {
  unsigned failure;  /* diagnostic counter for a rejected plan */
  int64_t base;
  uint8_t bits;      /* per element, at most 32 */
  uint8_t exponent;  /* decimal exponent or grid scale */
  uint8_t n_special;
  uint64_t special[RWS_MAX_SPECIAL]; /* the bits of each special double */
} rws_packing;

/* One way of writing a block, and the size it comes to. */
typedef struct rws_encoding {
  const uint8_t* data;
  size_t size;
  unsigned codec;
  unsigned filter;
} rws_encoding;

typedef struct rws_block {
  size_t size;          /* decoded */
  size_t filtered_size; /* what the codec was given */
  size_t stored_size;
  unsigned codec;
  unsigned filter;
  unsigned histories;
  rws_packing packing;
} rws_block;

static inline bool rws_is_pack_filter(unsigned filter)
{
  return filter == RWS_FILTER_PACK4 || filter == RWS_FILTER_PACK8;
}

#endif /* RWS_FORMAT_H */
