# Predictions past the first 524,288 rows of a vector (#770). The keys of
# prediction blocks keep that many rows each, and the newest of them all
# of their rows: see RWS_KEY_EXTRA_BYTES in src/rws-format.h.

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
  scope_compression_test(on = "RWS_PREDICT")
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
  for (mode in c("balanced", "compact")) {
    expect_identical(keyed_blocks(written(list(key, values), mode), "predict", 3L)$start, every(32768L))
    x <- c(list(key), if (mode == "compact") others else others[1:3], list(values))
    expect_identical(keyed_blocks(written(x, mode), "predict", 3L)$start, every(32768L))
  }

  # A block makes the codes of its own rows, whether they are past the
  # first 524,288 or not. Sixteen bytes say that a block is constant,
  # before any key is tried for it.
  key_rows <- function(x) .Call(rws:::r_rws_diagnostics, x)[["predict_key_rows"]]
  expect_identical(key_rows(list(key, values)), 0)
  partly <- list(key, replace(values, 524289:n, 0))
  expect_identical(key_rows(partly), 0)

  # R code can change the vector, so the key has the codes of all its rows
  # before a callback, as the key that the values are has all of its own.
  # A reader has them before it unwraps a value.
  expect_identical(key_rows(c(partly, calls_back())), 2 * n)
  expect_identical(read_holds(rws_serialize(partly, "balanced")), 2)
  set_wrapper("rws_long_key", unclass, function(value) structure(value, class = "rws_long_key"))
  wrapped <- structure(1L, class = "rws_long_key")
  expect_identical(read_holds(rws_serialize(c(partly, list(wrapped)), "balanced")), 0)
  set_wrapper("rws_long_key")

  # The difference of the two vectors before it, which a search of every
  # block finds in each.
  Sys.setenv(RWS_PREDICT = 1)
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
  bytes <- written(list(group, labels), "compact")
  blocks <- keyed_blocks(bytes, "predict", 3L)
  expect_identical(blocks$start, every(65536L))
  expect_identical(blocks$key, c(1L, rep(2L, length(blocks$key) - 1L)))

  # From their second block on they have a slot, and are no key before
  # the last of them is read, though the slot has their length by then.
  all <- written_blocks(bytes)
  at <- all$payload[all$filter == "predict"]
  second <- at[as.integer(bytes[at]) == 3L][2L]
  bytes[second + 1L] <- as.raw(1)
  expect_error(rws_unserialize(redigest(bytes)), "unavailable prediction key")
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

  # Nor does it once a block has named rows past those: a later key leaves
  # no room for them.
  bytes <- long_key_file("predict", zeros(most), looked_up(1, most - 16L), zeros(524289L), looked_up(2, 524272L))
  expect_identical(read_lengths(bytes), c(most, 16L, 524289L, 16L))
  bytes <- long_key_file("predict", zeros(most), looked_up(1, most - 16L), zeros(524289L), looked_up(2, 524273L))
  expect_error(rws_unserialize(bytes), "unavailable prediction key")
})

test_that("a key that has codes of its own keeps those of 524,288 rows once it loses the others", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(781)
  n <- 600000L
  key <- sample.int(10L, n, TRUE)
  values <- runif(10L)[key]

  # The callback has the key converted, and the zeros after it take the
  # room that its rows past 524,288 had.
  most <- 524288L + 33554432L
  x <- list(key, calls_back(), integer(most), values)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_identical(keyed_blocks(bytes, "predict", 3L)$start, seq.int(0L, 524288L - 32768L, by = 32768L))
    out <- rws_unserialize(bytes)
    expect_identical(out[c(1L, 4L)], x[c(1L, 4L)])
    rm(out)
  }
})

test_that("a writer looks up no row that a key has lost to a longer one", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(770)
  n <- 600000L
  key <- sample.int(10L, n, TRUE)
  values <- runif(10L)[key]

  # Two columns after the key have half of 64 MiB each in codes past row
  # 524,288, so with those of the values there is no room for the key's.
  # A writer that samples passes over the column of NA, and counts its rows
  # as the reader does.
  half <- 524288L + 16777216L
  files <- lapply(c("balanced", "compact"), function(mode) {
    rws_serialize(list(key, rep(NA_real_, half), integer(half), values), mode)
  })
  for (bytes in files) {
    expect_identical(keyed_blocks(bytes, "predict", 3L)$start, seq.int(0L, 524288L - 32768L, by = 32768L))
    out <- rws_unserialize(bytes)
    expect_identical(out[c(1L, 4L)], list(key, values))
    expect_identical(lengths(out[2:3]), c(half, half))
    rm(out)
  }
})

test_that("a key stays in its vector whichever of its rows a block names", {
  for (real in c(FALSE, TRUE)) {
    expect_identical(read_holds(long_key_file("predict", zeros(600000L, real), looked_up(1, 524272L))), 1)
    expect_identical(read_holds(long_key_file("predict", zeros(600000L, real), looked_up(1, 524273L))), 1)
    expect_identical(read_holds(long_key_file("predict", zeros(524288L, real), looked_up(1, 524272L))), 1)
  }

  # A column block is coded with the first 524,288 rows of a key, as it was.
  bytes <- long_key_file("columns", zeros(600000L, TRUE), fitted(1, 524272L))
  expect_identical(read_lengths(bytes), c(600000L, 16L))
  expect_identical(read_copies(bytes), 4 * 524288)
  expect_error(rws_unserialize(long_key_file("columns", zeros(600000L), fitted(1, 524273L))), "invalid column offset")
})
