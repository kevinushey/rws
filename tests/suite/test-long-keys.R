# Predictions past the first 524,288 rows of a vector (#770). The keys of
# prediction blocks and those of column blocks keep that many rows each,
# and the newest of them all of their rows: see RWS_KEY_EXTRA_BYTES in
# src/rws-format.h.

# Where the blocks of 'filter' whose method is one of 'methods' start in
# their vectors, and the key that each names first.
keyed_blocks <- function(bytes, filter, methods) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == filter]
  at <- at[as.integer(bytes[at]) %in% methods]
  list(
    start = vapply(at, function(i) readBin(bytes[i + 4:7], integer(), n = 1L), integer(1)),
    key = as.integer(bytes[at + 1L])
  )
}

# A file written by hand: a list of 'pieces', each a key of zeros() or
# sixteen integers that a block makes from one.
long_key_file <- function(feature, ...) {
  pieces <- list(...)
  header <- set_features(file_header(rws_serialize(1L, TRUE)), feature)
  with_digest(c(header, stored_block(as.raw(c(0x91, length(pieces)))), unlist(pieces), as.raw(c(1, 0, 31))))
}

stored_block <- function(data) {
  c(varints(length(data)), as.raw(0), data)
}

# A vector of 'n' zeros, integers or doubles, which is a key once it is
# read. Constant blocks hold all but the elements of a last partial block,
# so that a file with tens of millions of them is a few kilobytes.
zeros <- function(n, real = FALSE) {
  size <- if (real) 8L else 4L
  full <- 262144L %/% size
  c(
    stored_block(c(as.raw(if (real) 0x0d else 0x0c), varints(n))),
    rep(c(varints(262144), as.raw(c(48, 0, 0))), n %/% full),
    if (n %% full) stored_block(raw(size * (n %% full)))
  )
}

# Sixteen integers looked up by the key in slot 'id' from its row 'start'.
looked_up <- function(id, start) {
  payload <- c(as.raw(c(3, id, 0, 0)), writeBin(as.integer(start), raw()), raw(8), zstd_frame(raw(64)))
  c(stored_block(as.raw(c(0x8c, 16))), as.raw(c(64, 0xc0, length(payload))), payload)
}

# Sixteen integers that are once the key in slot 'id' from its row 'start'.
fitted <- function(id, start) {
  payload <- c(as.raw(c(0, id, 0, 0)), writeBin(c(as.integer(start), 65536L, 0L), raw()), zstd_frame(raw(64)))
  c(stored_block(as.raw(c(0x8c, 16))), as.raw(c(64, 0xe0, length(payload))), payload)
}

# The lengths of what a file written by hand reads as, all of it zeros.
read_lengths <- function(bytes) {
  out <- rws_unserialize(bytes)
  expect_identical(out[[length(out)]], integer(16))
  lengths(out)
}

test_that("blocks past the first 524,288 rows are predicted from keys", {
  scope_compression_test()
  set.seed(770)
  n <- 524288L + 98304L
  every <- function(size) seq.int(0L, n - 1L, by = size)
  written <- function(x, mode) {
    bytes <- rws_serialize(x, mode)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    bytes
  }

  # Values that only their key determines, in a writer that samples the
  # last four keys and in one that searches the last twenty.
  key <- sample.int(10L, n, TRUE)
  values <- runif(10L)[key]
  others <- lapply(1:5, function(i) sample.int(1000L, n, TRUE))
  Sys.setenv(RWS_PREDICT = 1)
  for (mode in c("balanced", "compact")) {
    expect_identical(keyed_blocks(written(list(key, values), mode), "predict", 3L)$start, every(32768L))
    x <- c(list(key), if (mode == "compact") others else others[1:3], list(values))
    expect_identical(keyed_blocks(written(x, mode), "predict", 3L)$start, every(32768L))
  }

  # The difference of the two vectors before it.
  a <- sample.int(1000000L, n, TRUE)
  b <- sample.int(1000000L, n, TRUE)
  near <- a - b + sample(0:1, n, TRUE)
  expect_identical(keyed_blocks(written(list(a, b, near), "balanced"), "predict", 2L)$start, every(65536L))

  # The indices of a dictionary are a key once the last of them is written,
  # and the values after them are looked up by it.
  labels <- sprintf("code%02d", key)
  blocks <- keyed_blocks(written(list(labels, values), "balanced"), "predict", 3L)
  expect_identical(blocks$start, every(32768L))
  expect_identical(unique(blocks$key), 1L)

  # They are looked up themselves by the groups of a key with thousands.
  Sys.setenv(RWS_GROUP_LOOKUP = 1)
  group <- sample.int(3000L, n, TRUE)
  labels <- sprintf("type%04d", group)
  blocks <- keyed_blocks(written(list(group, labels), "compact"), "predict", 3L)
  expect_identical(blocks$start, every(65536L))
})

test_that("column blocks past the first 524,288 rows are coded with keys", {
  scope_compression_test()
  set.seed(771)
  n <- 524288L + 98304L
  every <- function(size) seq.int(0L, n - 1L, by = size)
  written <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    bytes
  }

  # A multiple of a key of integers, and one of a key of doubles.
  key <- sample.int(50000L, n, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  expect_identical(keyed_blocks(written(list(key, as.double(2L * key))), "column", 0L)$start, every(32768L))
  expect_identical(keyed_blocks(written(list(key / 2, -key)), "column", 0L)$start, every(65536L))

  # The minutes between two times of day.
  Sys.setenv(RWS_LINEAR = 0, RWS_RADIX = 1)
  m <- 0:1439
  codes <- m %/% 60L * 100L + m %% 60L
  i <- sample.int(1440L, n, TRUE)
  j <- sample.int(1440L, n, TRUE)
  expect_identical(keyed_blocks(written(list(codes[i], codes[j], as.double(i - j))), "column", 3L)$start, every(32768L))
})

test_that("a prediction key keeps its rows past 524,288 while those of the keys up to it fit in 64 MiB", {
  skip_if(under_valgrind(), "too slow")
  # 64 MiB of 16-bit codes past the first 524,288
  most <- 524288L + 33554432L

  # A reader that kept no rows past 524,288 took each block that starts
  # there or later for an invalid one, with a key of any length.
  one <- function(n, start) long_key_file("predict", zeros(n), looked_up(1, start))
  expect_identical(read_lengths(one(600000L, 524288L)), c(600000L, 16L))
  expect_identical(read_lengths(one(600000L, 599984L)), c(600000L, 16L))
  expect_error(rws_unserialize(one(600000L, 599985L)), "unavailable prediction key")
  expect_identical(read_lengths(one(most, most - 16L)), c(most, 16L))

  # One row more is one too many. The key keeps the first 524,288.
  expect_error(rws_unserialize(one(most + 1L, 524273L)), "unavailable prediction key")
  expect_error(rws_unserialize(one(most + 1L, most - 15L)), "unavailable prediction key")
  expect_identical(read_lengths(one(most + 1L, 524272L)), c(most + 1L, 16L))

  # The newest key comes first: with one row past 524,288 of a key after
  # it, the long key keeps none of its own.
  older <- function(id, start) long_key_file("predict", zeros(most), zeros(524289L), looked_up(id, start))
  expect_identical(read_lengths(older(1, 524273L)), c(most, 524289L, 16L))
  expect_error(rws_unserialize(older(2, 524273L)), "unavailable prediction key")
  expect_identical(read_lengths(older(2, 524272L)), c(most, 524289L, 16L))
  newer <- function(id, start) long_key_file("predict", zeros(524289L), zeros(most), looked_up(id, start))
  expect_identical(read_lengths(newer(1, most - 16L)), c(524289L, most, 16L))
  expect_error(rws_unserialize(newer(2, 524273L)), "unavailable prediction key")

  # A key of no more than 524,288 rows takes nothing, wherever it is, and
  # every key after one that is cut short is.
  between <- function(n, id, start) {
    long_key_file("predict", zeros(n), zeros(most - 1L), zeros(524288L), zeros(524289L), looked_up(id, start))
  }
  expect_identical(read_lengths(between(4096L, 3, most - 17L)), c(4096L, most - 1L, 524288L, 524289L, 16L))
  expect_identical(read_lengths(between(524290L, 3, most - 17L)), c(524290L, most - 1L, 524288L, 524289L, 16L))
  expect_error(rws_unserialize(between(524290L, 4, 524273L)), "unavailable prediction key")
  cut <- function(id, start) {
    long_key_file("predict", zeros(524289L), zeros(most + 1L), zeros(4096L), looked_up(id, start))
  }
  expect_error(rws_unserialize(cut(3, 524273L)), "unavailable prediction key")
  expect_identical(read_lengths(cut(3, 524272L)), c(524289L, most + 1L, 4096L, 16L))

  # A key that a block has taken codes from past its first 524,288 rows
  # gives those back when a later key leaves no room for them.
  bytes <- long_key_file("predict", zeros(most), looked_up(1, most - 16L), zeros(524289L), looked_up(2, 524272L))
  expect_identical(read_lengths(bytes), c(most, 16L, 524289L, 16L))
  bytes <- long_key_file("predict", zeros(most), looked_up(1, most - 16L), zeros(524289L), looked_up(2, 524273L))
  expect_error(rws_unserialize(bytes), "unavailable prediction key")
})

test_that("a column key keeps its rows past 524,288 while those of the keys up to it fit in 64 MiB", {
  skip_if(under_valgrind(), "too slow")
  # 64 MiB of 32-bit numbers past the first 524,288
  most <- 524288L + 16777216L

  one <- function(n, start, real = FALSE) long_key_file("columns", zeros(n, real), fitted(1, start))
  expect_identical(read_lengths(one(600000L, 524288L)), c(600000L, 16L))
  expect_identical(read_lengths(one(600000L, 599984L, real = TRUE)), c(600000L, 16L))
  expect_error(rws_unserialize(one(600000L, 599985L)), "unavailable column key")
  expect_identical(read_lengths(one(most, most - 16L)), c(most, 16L))
  expect_error(rws_unserialize(one(most + 1L, 524273L)), "unavailable column key")
  expect_identical(read_lengths(one(most + 1L, 524272L)), c(most + 1L, 16L))

  older <- function(id, start) long_key_file("columns", zeros(most), zeros(524289L), fitted(id, start))
  expect_identical(read_lengths(older(1, 524273L)), c(most, 524289L, 16L))
  expect_error(rws_unserialize(older(2, 524273L)), "unavailable column key")
  expect_identical(read_lengths(older(2, 524272L)), c(most, 524289L, 16L))
  newer <- function(id, start) long_key_file("columns", zeros(524289L), zeros(most), fitted(id, start))
  expect_identical(read_lengths(newer(1, most - 16L)), c(524289L, most, 16L))
  expect_error(rws_unserialize(newer(2, 524273L)), "unavailable column key")

  # A key of doubles is made into numbers of its own for the blocks that
  # read it, and gives back those past its first 524,288 rows when a later
  # key leaves no room for them.
  half <- 524288L + 8388608L
  bytes <- long_key_file("columns", zeros(half, TRUE), fitted(1, half - 16L), zeros(half + 1L), fitted(2, 524272L))
  expect_identical(read_lengths(bytes), c(half, 16L, half + 1L, 16L))
  expect_identical(read_copies(bytes), 4 * half)
  bytes <- long_key_file("columns", zeros(half, TRUE), fitted(1, half - 16L), zeros(half + 1L), fitted(2, 524273L))
  expect_error(rws_unserialize(bytes), "unavailable column key")
  bytes <- long_key_file("columns", zeros(half, TRUE), fitted(1, half - 16L), zeros(half), fitted(2, half - 16L))
  expect_identical(read_lengths(bytes), c(half, 16L, half, 16L))
})

test_that("a block within the first 524,288 rows of a key converts no more of it", {
  # as much as a reader converted when a key kept no more: the files that
  # a writer made then name no row past them
  early <- long_key_file("columns", zeros(600000L, TRUE), fitted(1, 524272L))
  expect_identical(read_copies(early), 4 * 524288)
  late <- long_key_file("columns", zeros(600000L, TRUE), fitted(1, 524272L), fitted(1, 524273L))
  expect_identical(read_copies(late), 4 * 600000)

  # A key with codes for its first rows alone is still in its vector, which
  # the reader holds for it.
  expect_identical(read_holds(early), 1)
  expect_identical(read_holds(late), 0)
  expect_identical(read_holds(long_key_file("predict", zeros(600000L), looked_up(1, 524272L))), 1)
  expect_identical(read_holds(long_key_file("predict", zeros(600000L), looked_up(1, 524273L))), 0)
  expect_identical(read_holds(long_key_file("predict", zeros(524288L), looked_up(1, 524272L))), 0)
})

test_that("a column key that loses its rows past 524,288 leaves the copy it shared", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test()
  Sys.unsetenv(compression_switches)

  # A callback makes the writer copy the first vector, and its key shares
  # the copy while it keeps all of it. The second leaves the keys 64 MiB
  # past their first 524,288 rows between them, or four bytes less: then
  # the first key is its first 524,288 rows, and would keep all of the
  # copy for them.
  half <- 524288L + 8388608L
  first <- integer(half)
  fits <- history_copies(list(first, calls_back(), integer(half)), "compact")
  cut <- history_copies(list(first, calls_back(), integer(half + 1L)), "compact")
  expect_identical(cut - fits, 4 * 524288)

  x <- list(first, calls_back(), integer(half + 1L), first + 0L)
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})
