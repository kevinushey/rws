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
  scope_envvars(compression_switches)
  x <- fixture_contexts()
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_false(has_contexts(bytes$without))
  expect_false(has_feature(bytes$with, 47)) # no more labels than a local dictionary holds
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

test_that("only columns of a table of enough rows are coded", {
  scope_envvars(compression_switches)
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

test_that("a coded column is a key for the columns after it, and a mask for the vectors after it", {
  scope_envvars(compression_switches)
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

test_that("indices that prediction leaves nothing of are not coded", {
  scope_envvars(compression_switches)
  # The labels' first uses number them as the key does, so that linear
  # prediction makes their indices zeros, which take less than coding.
  set.seed(127)
  n <- 131072L
  key <- c(0:511, sample(0:511, n - 512L, TRUE))
  x <- data.frame(key = key, labels = sprintf("code%04d", key), stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_identical(bytes$with, bytes$without)
})

test_that("indices are measured piece by piece, as they are written", {
  scope_envvars(compression_switches)
  # Labels that follow a key of 32 values, which 18 long vectors and the
  # column before the labels push to the oldest of the keys a lookup
  # takes. The first block of indices finds the key there, and the
  # second does not: the first piece of the labels pushes it out. Coded,
  # the labels take some hundred bytes, and in blocks 41 KB.
  set.seed(1)
  n <- 131072L
  key <- sample.int(32L, n, TRUE) - 1L
  others <- lapply(1:19, function(i) sample.int(1000L, n, TRUE))
  table <- data.frame(other = others[[19]], labels = sprintf("lab%02d", key), stringsAsFactors = FALSE)
  x <- c(list(key), others[1:18], list(table))
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_lt(length(bytes$with), length(bytes$without) - 40000)
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("a vector written as a reference to an earlier one is a key again", {
  scope_envvars(compression_switches)
  # The 24 vectors after the key push it out of the keys, but not out of
  # the payloads that a vector can refer to. Its copy in the table is
  # written as such a reference, and is the newest key again for the
  # values that follow from it.
  set.seed(4)
  n <- 8192L
  key <- sample.int(40L, n, TRUE) - 1L
  step <- sample(0:2, n, TRUE, prob = c(0.7, 0.2, 0.1))
  others <- lapply(1:24, function(k) seq_len(2048L) + 2048L * k)
  x <- c(list(key), others, list(data.frame(key = key + 0L, value = 10L * key + step)))
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_true(has_feature(bytes$with, 5))
  expect_lt(length(bytes$with), length(bytes$without) - 400)
  expect_identical(rws_unserialize(bytes$with), x)
})

has_large_contexts <- function(bytes) has_feature(bytes, 47)

test_that("a column of more labels than a local dictionary holds is coded from the columns before it", {
  scope_envvars(compression_switches)
  x <- fixture_large_contexts()
  expect_gt(length(unique(x$id)), 4096L)
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_true(has_large_contexts(bytes$with))
  expect_false(has_large_contexts(bytes$without))
  expect_lt(length(bytes$with), 0.7 * length(bytes$without))
  expect_identical(written_bytes(x, "compact"), bytes$with)
  out <- rws_unserialize(bytes$with)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$id), Encoding(x$id))

  for (mode in c("none", "fast", "balanced")) {
    expect_false(has_large_contexts(rws_serialize(x, mode)))
    Sys.setenv(RWS_CONTEXTS = 1)
    enabled <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_CONTEXTS")
    expect_identical(has_large_contexts(enabled), mode == "balanced")
    expect_true(same_bits(rws_unserialize(enabled), x))
  }

  # Labels more than a quarter of the rows are not coded, and the column
  # is written as with no contexts.
  fewer <- fixture_large_contexts(16000L)
  expect_gt(length(unique(fewer$id)), 4000L)
  bytes <- with_and_without_contexts(fewer)
  expect_identical(bytes$with, bytes$without)
})

test_that("a column of many labels that chunks write in fewer bytes is left to them", {
  scope_envvars(compression_switches)
  # Players in runs of their seasons, as in a table of batting lines.
  # The labels' first uses number them in order, so that their indices
  # take far less as blocks than coded, and chunks write them so. Coded,
  # they still beat the strings written one by one, which is what the
  # column is written as without chunks.
  lengths <- 1L + fixture_keys(6000L) %% 10L
  x <- data.frame(
    season = sequence(lengths),
    player = rep(sprintf("player-%05d", seq_along(lengths)), lengths),
    stringsAsFactors = FALSE
  )
  bytes <- rws_serialize(x, "compact")
  expect_false(has_large_contexts(bytes))
  expect_true(has_feature(bytes, 2) && has_feature(bytes, 4)) # chunked dictionaries
  expect_identical(rws_unserialize(bytes), x)

  scope_envvars(RWS_LARGE_DICTIONARIES = "0")
  bytes <- with_and_without_contexts(x)
  expect_true(has_large_contexts(bytes$with))
  expect_lt(length(bytes$with), 0.7 * length(bytes$without))
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("indices that blocks would take nothing for are weighed against chunks", {
  scope_envvars(compression_switches)
  # Labels that the key numbers as their first uses do, so that indices as
  # blocks take next to nothing and the coded ones do not beat them. More
  # labels than a region of chunks holds make chunks write the rest as
  # strings, and save little. Chunks were kept while they saved anything,
  # at twice the bytes of the table coded.
  set.seed(485)
  key <- c(0:17219, sample(0:17219, 72000L - 17220L, TRUE))
  x <- data.frame(key = key, labels = sprintf("code%05d", key), stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_true(has_large_contexts(bytes$with))
  expect_true(has_feature(bytes$without, 4)) # chunks
  expect_lt(length(bytes$with), 0.6 * length(bytes$without))
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("a column of earlier strings in small steps is left to the steps", {
  scope_envvars(compression_switches)
  # Labels that walk through 6,000 strings written before them, nearly
  # always one at a time. Written as steps from one reference to the next,
  # the column takes less than its labels alone do in a dictionary, which
  # coding its indices would add. Measured with every reference written
  # in full, coding them won and wrote 2.75 times the bytes.
  earlier <- sprintf("name-%05d", 0:29999)
  walk <- cumsum(1L + (fixture_keys(24000L) %% 10L == 0L)) %% 6000L
  x <- list(earlier, data.frame(block = walk %/% 2L, label = earlier[walk + 1L], stringsAsFactors = FALSE))
  bytes <- with_and_without_contexts(x)
  expect_true(has_feature(bytes$without, 25)) # string deltas
  expect_identical(bytes$with, bytes$without)
})

test_that("a column that repeats itself further apart than a block is weighed with the blocks before it", {
  scope_envvars(compression_switches)
  # 38,100 labels in a sequence of 100,000 rows, four times over. Compact
  # mode matches each block of the strings against the blocks before it,
  # so that the sequence takes little after its first time. Weighed block
  # by block, the coded indices won, and wrote 51% more bytes.
  ids <- rep(1L + fixture_keys(100000L) %% 50000L, 4L)
  x <- data.frame(key = (ids - 1L) %/% 64L, label = sprintf("label-%06d", ids), stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_identical(bytes$with, bytes$without)
})

test_that("a column whose strings an earlier vector has in the same order keeps them", {
  scope_envvars(compression_switches)
  scope_envvars(RWS_LARGE_DICTIONARIES = "0")
  # The strings match the earlier vector's in the writer's text prefix.
  # Coded, the list took 12% more.
  ids <- 1L + fixture_keys(50000L) %% 5000L
  labels <- sprintf("label-%05d", ids)
  x <- data.frame(key = (ids - 1L) %/% 16L, label = labels, stringsAsFactors = FALSE)
  alone <- with_and_without_contexts(x)
  expect_true(has_large_contexts(alone$with))

  y <- list(paste0(labels, ""), x)
  bytes <- with_and_without_contexts(y)
  expect_false(has_large_contexts(bytes$with))
  expect_identical(bytes$with, bytes$without)
  expect_identical(rws_unserialize(bytes$with), y)
})

test_that("a coded dictionary can have more labels than a region of chunks", {
  scope_envvars(compression_switches)
  # More labels than RWS_CHUNK_LABELS, which take the dictionary's table
  # past its first size, then a column of seven labels that takes a local
  # dictionary from the table again.
  group <- fixture_keys(72000L) %% 17500L
  x <- data.frame(
    group = group,
    id = sprintf("id-%05d", group),
    kind = sprintf("k%d", group %% 7L),
    stringsAsFactors = FALSE
  )
  x$id[group == 5L] <- NA
  x$id[group == 9L] <- iconv("caf\u00e9", "UTF-8", "latin1")
  expect_gt(length(unique(x$id)), 16384L)

  bytes <- rws_serialize(x, "compact")
  expect_true(has_large_contexts(bytes))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$id), Encoding(x$id))
})

test_that("a write looks for an interrupt after coded string columns as after ordinary ones", {
  scope_envvars(compression_switches)
  # The key's 4 MiB, and each column of labels the 4 MiB its indices
  # would have taken, which make 20 and one look. One label in twenty
  # does not follow from the key, which keeps the coded bytes above
  # what a reader takes for so many rows.
  set.seed(476)
  n <- 2^20
  key <- sample.int(40L, n, TRUE) - 1L
  noise <- runif(n) < 0.05
  other <- sample.int(5L, n, TRUE)
  labels <- c("north", "south", "east", "west", "up")
  x <- data.frame(
    key = key,
    a = labels[ifelse(noise, other, key %% 5L + 1L)],
    b = labels[ifelse(noise, other, (key + 1L) %% 5L + 1L)],
    c = labels[ifelse(noise, other, key %/% 8L + 1L)],
    d = labels[ifelse(noise, other, (key %/% 8L + 2L) %% 5L + 1L)],
    stringsAsFactors = FALSE
  )
  expect_identical(coded_columns(x), 4)

  taken <- 0
  result <- withCallingHandlers(
    .Call(rws:::r_rws_serialize_interrupted, x, "compact", FALSE),
    interrupt = function(condition) {
      taken <<- taken + 1
      invokeRestart("resume")
    }
  )
  expect_identical(taken, 1)
  expect_false(result[[2]])
  expect_identical(rws_unserialize(result[[1]]), x)
})

# The bytes of 'symbols' coded with the row before as each of 'levels'
# contexts, as a writer codes them.
context_bytes <- function(symbols, distinct, model = 1L, levels = 1L) {
  .Call(rws:::r_rws_context_bytes, as.integer(symbols), distinct, model, levels)
}

test_that("the numbers of a coded vector are its values in order of first use", {
  expect_error(context_bytes(c(0, 2, 1), 3L), "order of first use")
  expect_error(context_bytes(c(0, 1, 2), 2L), "order of first use")
  expect_error(context_bytes(c(1, 0), 2L), "order of first use")

  # Besides the eight bytes the coder ends with, 1,024 rows of one value
  # cost a byte, and of two that the row before gives, a few.
  expect_length(context_bytes(integer(1024L), 1L), 9L)
  expect_lt(length(context_bytes(rep(0:1, 512L), 2L)), 24L)
})

# A stream of one vector of the kind 'tag' says, or of a list of the
# items in 'before' and then it, in blocks that are stored as they are.
# The vector is coded from 'symbols' with the row before as each of
# 'levels' contexts. Its distinct values are 'payload', which for a
# dictionary are its strings. What is given in place of what the coder
# gives goes into the stream as it is.
context_stream <- function(symbols, values, levels = 1L, model = 1L, tag = 12L, feature = 0x40,
                           rows = varints(length(symbols)), distinct = varints(length(values)),
                           picks = rep(0L, levels), coded = NULL, size = NULL, before = list(),
                           payload = writeBin(as.integer(values), raw(), endian = "little")) {
  header <- file_header(rws_serialize(1L, TRUE))
  header[flags_byte + 5L] <- as.raw(feature)
  if (tag == 29L)
    header[flags_byte] <- header[flags_byte] | as.raw(0x04)
  if (is.null(coded))
    coded <- context_bytes(symbols, length(values), model, levels)
  if (is.null(size))
    size <- varints(length(coded))

  marker <- as.raw(c(243, rep(255, 8), 1))
  item <- c(as.raw(tag), marker, rows, distinct, as.raw(c(model, length(picks))), varints(picks), size, payload, coded)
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

read_context_stream <- function(...) {
  rws_unserialize(context_stream(...))
}

# The strings of a dictionary, each its length and native encoding, then
# its bytes.
dictionary_strings <- function(strings) {
  bytes <- lapply(strings, charToRaw)
  unlist(Map(c, lapply(lengths(bytes), function(n) varints((4 * n + 1) * 2)), bytes))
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

  # A key whose values part the rows as the row before does: the number
  # before each row, one up, and nothing before the first. The newest key
  # is of other rows, so the vector names the one before it.
  key <- c(0L, symbols[-length(symbols)] + 1L)
  stream <- context_stream(symbols, values, picks = 2L, before = list(plain_item(key), plain_item(1:2048)))
  expect_identical(rws_unserialize(stream), list(key, 1:2048, expected))
})

test_that("a reader keeps the newest 24 vectors as keys", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  expected <- values[symbols + 1L]

  # Of 25 vectors, the second parts the rows as the row before does, and
  # each of the others has a value of its own in every row. The second is
  # then the oldest key, the 24th.
  key <- c(0L, symbols[-length(symbols)] + 1L)
  others <- lapply(1:24, function(k) seq_len(1500L) + 1500L * k)
  vectors <- c(others[1], list(key), others[-1])
  before <- lapply(vectors, plain_item)
  expect_identical(read_context_stream(symbols, values, picks = 24L, before = before), c(vectors, list(expected)))
  expect_error(read_context_stream(symbols, values, picks = 25L, before = before), "invalid context key")
})

test_that("a context with more numbers than it searches one at a time keeps a tree of them", {
  # The first number is followed by 40 others in turn, then by one of
  # them, early or late, a thousand times.
  x <- c(as.vector(rbind(0L, 1:40)), as.vector(rbind(0L, fixture_keys(1000L) %% 40L + 1L)))
  values <- x[!duplicated(x)] * 7L
  for (model in c(1L, 4L, 5L)) {
    for (levels in 1:2)
      expect_identical(read_context_stream(x, values, levels, model), values[x + 1L])
  }
})

test_that("a model that has made as many contexts as it can makes no more", {
  # Every value of the first 760,000 rows is new, so each row makes three
  # contexts until there are 2^21. Then every other value is one of the
  # first thousand, whose contexts exist, and the others are 500 values
  # first seen after that, whose contexts the model never makes.
  i <- seq_len(2^20) - 1L
  late <- i >= 760000L
  x <- ifelse(!late, i, ifelse(i %% 2L == 0L, i %% 1000L, 800000L + i %/% 2L %% 500L))
  values <- unique(x)
  symbols <- match(x, values) - 1L
  expect_identical(read_context_stream(symbols, values, levels = 3L), x)

  # The bytes are the format's: a model that made more contexts codes
  # them in 153,877 bytes, and one that stopped using those it has in
  # 620,183, each other bytes.
  coded <- context_bytes(symbols, length(values), 1L, 3L)
  expect_length(coded, 385122L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "751f6d745ec75436")
})

test_that("a reader rejects a coded vector that its stream cannot have", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  coded <- context_bytes(symbols, 5L)
  invalid <- "invalid coded column"

  # the feature, and a vector of a kind that has no coded layout
  expect_error(read_context_stream(symbols, values, feature = 0), invalid)
  expect_error(read_context_stream(symbols, values, tag = 14), invalid)
  expect_error(read_context_stream(symbols, values, tag = 15), invalid)

  # rows outside 1,024 to 2^21
  expect_error(read_context_stream(symbols, values, rows = varints(1023)), invalid)
  expect_error(read_context_stream(symbols, values, rows = as.raw(c(0x81, 0x80, 0x80, 0x01))), invalid)

  # no distinct values, more than the rows, more than the numbers or
  # fewer, the last of which is a number outside the dictionary
  expect_error(read_context_stream(symbols, values, distinct = varints(0)), invalid)
  expect_error(read_context_stream(symbols, values, distinct = varints(1501)), invalid)
  expect_error(rws_unserialize(context_stream(symbols, c(values, 99L), coded = coded)), invalid)
  expect_error(rws_unserialize(context_stream(symbols, values[-5L], coded = coded)), "invalid coded column|corrupt")

  # a model byte with a bit no model has, or a weight of eight
  expect_error(read_context_stream(symbols, values, model = 8L), invalid)
  expect_error(read_context_stream(symbols, values, model = 3L), invalid)

  # more contexts than three, and keys that are not there or are of
  # another length
  expect_error(read_context_stream(symbols, values, picks = integer(4L)), invalid)
  expect_error(read_context_stream(symbols, values, picks = 1L), "invalid context key")
  expect_error(read_context_stream(symbols, values, picks = 2L, before = list(plain_item(1:1500))), "invalid context key")
  expect_error(read_context_stream(symbols, values, picks = 1L, before = list(plain_item(1:2048))), "invalid context key")

  # fewer coded bytes than the coder flushes, fewer than the rows need,
  # and a stream that ends early or late
  expect_error(read_context_stream(symbols, values, size = varints(7), coded = coded[1:7]), invalid)
  huge <- as.raw(c(0x80, 0x80, 0x80, 0x01))
  expect_error(read_context_stream(symbols, values, rows = huge, size = varints(100), coded = coded[1:100]), invalid)
  expect_error(read_context_stream(symbols, values, size = varints(length(coded) - 1L), coded = coded[-length(coded)]), invalid)
  expect_error(read_context_stream(symbols, values, size = varints(length(coded) + 1L), coded = c(coded, as.raw(0))), invalid)
  expect_error(read_context_stream(symbols, values, size = varints(length(coded) + 100L)), "corrupt or truncated")
})

test_that("a reader takes a coded dictionary of more strings than any other dictionary only with its feature", {
  labels <- sprintf("lab%d", fixture_keys(1500L) %% 5L)
  strings <- unique(labels)
  symbols <- match(labels, strings) - 1L
  payload <- dictionary_strings(strings)
  expect_identical(read_context_stream(symbols, strings, tag = 29L, payload = payload), labels)

  # 4,097 strings, in a stream long enough for as many rows
  expect_error(
    read_context_stream(
      symbols,
      strings,
      tag = 29L,
      payload = payload,
      rows = varints(5000),
      distinct = varints(4097),
      before = list(plain_item(seq_len(4096L)))
    ),
    "invalid string dictionary size"
  )

  # and with bit 47 as well as bit 46
  strings <- sprintf("s%04d", 0:4096)
  symbols <- c(0:4096, fixture_keys(903L) %% 4097L)
  payload <- dictionary_strings(strings)
  labels <- strings[symbols + 1L]
  expect_identical(read_context_stream(symbols, strings, tag = 29L, payload = payload, feature = 0xc0), labels)
  expect_error(
    read_context_stream(symbols, strings, tag = 29L, payload = payload),
    "invalid string dictionary size"
  )

  # A dictionary that is not coded keeps its limit with bit 47.
  most <- c(
    as.raw(29),
    varints(4096),
    varints(4096),
    dictionary_strings(strings[1:4096]),
    writeBin(0:4095, raw(), endian = "little")
  )
  more <- c(
    as.raw(29),
    varints(4097),
    varints(4097),
    dictionary_strings(strings),
    writeBin(0:4096, raw(), endian = "little")
  )
  expect_identical(
    read_context_stream(symbols, strings, tag = 29L, payload = payload, feature = 0xc0, before = list(most)),
    list(strings[1:4096], labels)
  )
  expect_error(
    read_context_stream(symbols, strings, tag = 29L, payload = payload, feature = 0xc0, before = list(more)),
    "invalid string dictionary size"
  )
})
