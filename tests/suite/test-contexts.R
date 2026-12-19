source("fixtures/values.R", local = TRUE)

has_contexts <- function(bytes) has_feature(bytes, 46)

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

# What compact mode makes of 'x' with and without contexts.
with_and_without_contexts <- function(x) {
  Sys.setenv(RWS_CONTEXTS = 0)
  without <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_CONTEXTS")

  list(with = rws_serialize(x, "compact"), without = without)
}

# How many vectors are coded from their contexts. The diagnostics write
# in balanced mode, which tries contexts only when the switch asks.
coded_columns <- function(x) {
  Sys.setenv(RWS_CONTEXTS = 1)
  on.exit(Sys.unsetenv("RWS_CONTEXTS"))
  .Call(rws:::r_rws_diagnostics, x)[["contexts"]]
}

test_that("compact mode codes the columns of a table from the columns before them", {
  compression_test({
    Sys.unsetenv(compression_switches)
    x <- fixture_contexts()
    bytes <- with_and_without_contexts(x)
    expect_true(has_contexts(bytes$with))
    expect_false(has_contexts(bytes$without))
    expect_lt(length(bytes$with), 0.8 * length(bytes$without))
    expect_identical(written_bytes(x, "compact"), bytes$with)
    out <- rws_unserialize(bytes$with)
    expect_true(same_bits(out, x))
    expect_identical(Encoding(out$label), Encoding(x$label))

    # the unit, the flag, the value, the result, the label and the state,
    # each after what it follows from
    for (j in seq_along(x))
      expect_identical(coded_columns(x[seq_len(j)]), max(j - 2, 0))

    for (mode in c("none", "fast", "balanced")) {
      ordinary <- rws_serialize(x, mode)
      expect_false(has_contexts(ordinary))
      Sys.setenv(RWS_CONTEXTS = 1)
      enabled <- rws_serialize(x, mode)
      Sys.unsetenv("RWS_CONTEXTS")
      expect_identical(has_contexts(enabled), mode == "balanced")
      expect_true(same_bits(rws_unserialize(enabled), x))
    }
  })
})

test_that("only columns of a table of enough rows are coded", {
  compression_test({
    Sys.unsetenv(compression_switches)
    x <- fixture_contexts()

    # the same vectors outside a table
    expect_identical(coded_columns(as.list(x)), 0)
    expect_false(has_contexts(rws_serialize(as.list(x), "compact")))

    # fewer rows than a key has, and one row
    for (rows in c(1023L, 1L)) {
      short <- x[seq_len(rows), ]
      bytes <- rws_serialize(short, "compact")
      expect_false(has_contexts(bytes))
      expect_true(same_bits(rws_unserialize(bytes), short))
    }

    # a column with more distinct values than a quarter of its rows
    many <- data.frame(key = x$test, value = rep_len(seq_len(751L), 3000L) + x$test * 1000L)
    expect_identical(coded_columns(many), 0)
  })
})

test_that("a coded column is a key for the columns after it, and a mask for the vectors after it", {
  compression_test({
    Sys.unsetenv(compression_switches)
    x <- fixture_contexts()

    # The value follows from the coded unit, which is a key for the
    # value in a table written after it.
    pair <- list(x[c("test", "unit")], data.frame(value = x$value, other = x$value * 2))
    expect_identical(coded_columns(pair), 3)
    bytes <- rws_serialize(pair, "compact")
    expect_true(same_bits(rws_unserialize(bytes), pair))

    # A vector with the missing values of a coded flag refers to the
    # flag's mask, which the reader has from the coded column.
    k <- fixture_keys(4096L)
    missing <- k %% 4L == 1L
    visit <- k %% 9L
    flag <- replace(ifelse(k %% 13L == 0L, visit < 3L, visit >= 5L), missing, NA)
    masked <- list(data.frame(visit, flag), replace(k %% 1000L, missing, NA))
    expect_identical(coded_columns(masked), 1)
    bytes <- rws_serialize(masked, "compact")
    expect_true(has_contexts(bytes))
    expect_true(has_feature(bytes, 20))
    expect_true(same_bits(rws_unserialize(bytes), masked))
  })
})

test_that("the numbers of a coded vector are its values in order of first use", {
  bytes <- function(symbols, distinct, model = 1L, levels = 1L) {
    .Call(rws:::r_rws_context_bytes, as.integer(symbols), distinct, model, levels)
  }
  expect_error(bytes(c(0, 2, 1), 3L), "order of first use")
  expect_error(bytes(c(0, 1, 2), 2L), "order of first use")
  expect_error(bytes(c(1, 0), 2L), "order of first use")

  # Besides the eight bytes the coder ends with, 1,024 rows of one value
  # cost a byte, and of two that the row before gives, a few.
  expect_length(bytes(integer(1024L), 1L), 9L)
  expect_lt(length(bytes(rep(0:1, 512L), 2L)), 24L)
})

# A stream of one vector of the kind 'tag' says, or of a list of the
# items in 'before' and then it, in blocks that are stored as they are.
# The vector is coded from 'symbols' with the row before as each of
# 'levels' contexts. What is given in place of what the coder gives
# goes into the stream as it is.
context_stream <- function(symbols, values, levels = 1L, model = 1L, tag = 12L, feature = 0x40,
                           rows = varints(length(symbols)), distinct = varints(length(values)),
                           picks = rep(0L, levels), coded = NULL, size = NULL, before = list()) {
  header <- file_header(rws_serialize(1L, TRUE))
  header[flags_byte + 5L] <- as.raw(feature)
  if (is.null(coded))
    coded <- .Call(rws:::r_rws_context_bytes, as.integer(symbols), length(values), model, levels)
  if (is.null(size))
    size <- varints(length(coded))

  marker <- as.raw(c(243, rep(255, 8), 1))
  item <- c(
    as.raw(tag), marker, rows, distinct, as.raw(c(model, length(picks))), varints(picks), size,
    writeBin(as.integer(values), raw(), endian = "little"), coded
  )
  data <- item
  if (length(before))
    data <- c(as.raw(17), varints(length(before) + 1L), unlist(before), item)
  data <- c(data, as.raw(31))

  block <- 2^18
  starts <- seq(1, length(data), by = block)
  blocks <- lapply(starts, function(at) {
    part <- data[at:min(at + block - 1, length(data))]
    c(varints(length(part)), as.raw(0), part)
  })
  with_digest(c(header, unlist(blocks)))
}

# An integer vector as an item, written as it is.
plain_item <- function(x) {
  c(as.raw(12), varints(length(x)), writeBin(as.integer(x), raw(), endian = "little"))
}

test_that("a reader decodes a coded vector as its stream says", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels) * 10L - 7L
  expected <- values[symbols + 1L]

  for (levels in 0:3) {
    for (model in c(0L, 1L, 2L, 4L, 5L, 6L))
      expect_identical(rws_unserialize(context_stream(symbols, values, levels, model)), expected)
  }

  # the keys of the list before it are kept
  stream <- context_stream(symbols, values, before = list(plain_item(1:1500), plain_item(1:2048)))
  expect_identical(rws_unserialize(stream), list(1:1500, 1:2048, expected))
})

test_that("a model with as many contexts as it can have codes rows from those it has", {
  # Nearly every value is new, so each of the three levels finds a new
  # context in nearly every row, and the last of 2^21 is made before the
  # last row.
  i <- seq_len(2^20) - 1L
  x <- ifelse(i %% 4L == 3L, i %/% 7L, i)
  values <- unique(x)
  symbols <- match(x, values) - 1L
  expect_gt(3 * length(values), 2^21)
  expect_identical(rws_unserialize(context_stream(symbols, values, levels = 3L)), x)
})

test_that("a reader rejects a coded vector that its stream cannot have", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  coded <- .Call(rws:::r_rws_context_bytes, symbols, 5L, 1L, 1L)
  read <- function(...) rws_unserialize(context_stream(symbols, values, ...))
  invalid <- "invalid coded column"

  # the feature, and a vector of a kind that has no coded layout
  expect_error(read(feature = 0), invalid)
  expect_error(read(tag = 14), invalid)
  expect_error(read(tag = 15), invalid)

  # rows outside 1,024 to 2^21
  expect_error(read(rows = varints(1023)), invalid)
  expect_error(read(rows = as.raw(c(0x81, 0x80, 0x80, 0x01))), invalid)

  # no distinct values, more than the rows, more than the numbers or
  # fewer, the last of which is a number outside the dictionary
  expect_error(read(distinct = varints(0)), invalid)
  expect_error(read(distinct = varints(1501)), invalid)
  expect_error(rws_unserialize(context_stream(symbols, c(values, 99L), coded = coded)), invalid)
  expect_error(rws_unserialize(context_stream(symbols, values[-5L], coded = coded)), "invalid coded column|corrupt")

  # a model byte with a bit no model has, or a weight of eight
  expect_error(read(model = 8L), invalid)
  expect_error(read(model = 3L), invalid)

  # more contexts than three, and keys that are not there or are of
  # another length
  expect_error(read(picks = integer(4L)), invalid)
  expect_error(read(picks = 1L), "invalid context key")
  expect_error(read(picks = 2L, before = list(plain_item(1:1500))), "invalid context key")
  expect_error(read(picks = 1L, before = list(plain_item(1:2048))), "invalid context key")

  # fewer coded bytes than the coder flushes, fewer than the rows need,
  # and a stream that ends early or late
  expect_error(read(size = varints(7), coded = coded[1:7]), invalid)
  huge <- as.raw(c(0x80, 0x80, 0x80, 0x01))
  expect_error(read(rows = huge, size = varints(100), coded = coded[1:100]), invalid)
  expect_error(read(size = varints(length(coded) - 1L), coded = coded[-length(coded)]), invalid)
  expect_error(read(size = varints(length(coded) + 1L), coded = c(coded, as.raw(0))), invalid)
  expect_error(read(size = varints(length(coded) + 100L)), "corrupt or truncated")
})
