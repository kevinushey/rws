source("fixtures/values.R", local = TRUE)

has_contexts <- function(bytes) has_feature(bytes, "contexts")
has_steps <- function(bytes) has_feature(bytes, "context_steps")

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

# How many vectors are coded from their values, and not their steps or
# differences. The diagnostics write in balanced mode, which tries
# contexts only when the switch asks.
coded_columns <- function(x) {
  Sys.setenv(RWS_CONTEXTS = 1)
  on.exit(Sys.unsetenv("RWS_CONTEXTS"))
  diagnostics <- .Call(rws:::r_rws_diagnostics, x)
  diagnostics[["contexts"]] - diagnostics[["context_steps"]] - diagnostics[["context_differences"]]
}

test_that("compact mode codes the columns of a table from the columns before them", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_false(has_contexts(bytes$without))
  expect_false(has_feature(bytes$with, "large_contexts")) # no more labels than a local dictionary holds
  expect_lt(length(bytes$with), 0.8 * length(bytes$without))
  expect_identical(written_bytes(x, "compact"), bytes$with)
  out <- rws_unserialize(bytes$with)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$label), Encoding(x$label))

  # the unit, the flag, the value, the result, the label and the state,
  # each after what it follows from
  for (j in seq_along(x))
    expect_identical(coded_columns(x[seq_len(j)]), max(j - 2, 0))

  # Balanced mode writes some of these columns as a key's own
  # dictionaries, which take bit 43 as well: see the tests of those below.
  Sys.setenv(RWS_STATIC_DICTIONARIES = 0)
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
  expect_true(has_feature(bytes, "missing_masks"))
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
  expect_true(has_feature(bytes$with, "payloads"))
  expect_lt(length(bytes$with), length(bytes$without) - 400)
  expect_identical(rws_unserialize(bytes$with), x)
})

# Count steps and differences with just contexts enabled on top of
# the balanced defaults. Differences use the derived keys.
coded_transforms <- function(x) {
  scope_envvars(RWS_CONTEXTS = "1")
  diagnostics <- .Call(rws:::r_rws_diagnostics, x)
  c(steps = diagnostics[["context_steps"]], differences = diagnostics[["context_differences"]])
}

test_that("compact mode codes the steps of a column, and its differences from an earlier one", {
  scope_envvars(compression_switches)
  x <- fixture_context_steps()
  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  without <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_CONTEXT_STEPS")
  bytes <- rws_serialize(x, "compact")
  expect_true(has_steps(bytes))
  expect_true(has_feature(bytes, "derived"))
  expect_false(has_steps(without))
  expect_lt(length(bytes), 0.8 * length(without))
  expect_identical(written_bytes(x, "compact"), bytes)
  expect_true(same_bits(rws_unserialize(bytes), x))

  # the start from its steps, the end from the start, the minutes from
  # the integers planned, the total, with NA, from the visits, and the
  # admissions from their steps
  expect_identical(coded_transforms(x), c(steps = 2, differences = 3))
  expect_identical(coded_transforms(x[c("start", "end")]), c(steps = 1, differences = 1))
  expect_identical(coded_transforms(x[c("planned", "minutes")]), c(steps = 0, differences = 1))
  expect_identical(coded_transforms(x[c("visits", "total")]), c(steps = 0, differences = 1))
  expect_identical(coded_transforms(x[c("visits", "admitted")]), c(steps = 1, differences = 0))

  for (mode in c("none", "fast", "balanced")) {
    ordinary <- rws_serialize(x, mode)
    expect_false(has_steps(ordinary))
    Sys.setenv(RWS_CONTEXTS = 1)
    enabled <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_CONTEXTS")
    expect_identical(has_steps(enabled), mode == "balanced")
    expect_true(same_bits(rws_unserialize(enabled), x))
  }
})

test_that("only doubles that are whole numbers of at most 2^52 are coded from steps or differences", {
  scope_envvars(compression_switches)
  # Only the start and the end can be coded from steps or differences,
  # in a table of more than one column.
  x <- fixture_context_steps()
  group <- c("a", "b", "c")[fixture_keys(nrow(x)) %% 3L + 1L]
  start <- unclass(x$start) - 1.6e9
  end <- unclass(x$end) - 1.6e9
  expect_identical(coded_transforms(data.frame(group, start)), c(steps = 1, differences = 0))
  expect_identical(coded_transforms(data.frame(group, start, end)), c(steps = 1, differences = 1))

  # The ends of that range are in it, and the step of 2^53 between them
  # is exact.
  table <- data.frame(group, start = replace(start, 1:2, c(-2^52, 2^52)), end)
  expect_identical(coded_transforms(table), c(steps = 1, differences = 1))
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))

  # A fraction, NA, -0 or a magnitude past 2^52 in the start takes it
  # out, as a column and as a key.
  for (value in list(0.5, NA_real_, fixture_negative_zero, 2^52 + 1, -2^52 - 1)) {
    broken <- replace(start, 1L, value)
    expect_identical(coded_transforms(data.frame(group, start = broken)), c(steps = 0, differences = 0))
    table <- data.frame(group, start = broken, end)
    expect_identical(coded_transforms(table)[["differences"]], 0)
    bytes <- rws_serialize(table, "compact")
    expect_true(same_bits(rws_unserialize(bytes), table))
  }
})

test_that("a key that is whole on the sample but not on every row is not taken", {
  scope_envvars(compression_switches)
  # 50,000 rows, of which the sample takes eight runs: row 3,001 is in
  # none of them.
  n <- 50000L
  k <- fixture_keys(n)
  start <- 1.6e9 + cumsum(c(0, 60, 60, 120, 300, 3600)[k %% 6L + 1L])
  end <- start + c(300, 600, 900, 1800)[k %/% 7L %% 4L + 1L] + k %% 13L
  expect_identical(coded_transforms(data.frame(start, end))[["differences"]], 1)

  near <- replace(start, 3001L, start[3001L] + 0.5)
  table <- data.frame(start = near, end)
  expect_identical(coded_transforms(table)[["differences"]], 0)
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))

  # The newer key ties with 'start' on the sample, and gives way to it.
  table <- data.frame(start, near, end)
  expect_identical(coded_transforms(table)[["differences"]], 1)
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("a double column takes its differences from an integer key with negatives and NA as -2^31", {
  scope_envvars(compression_switches)
  k <- fixture_keys(3000L)
  group <- c("a", "b", "c")[k %% 3L + 1L]
  key <- replace(k %% 2000L - 1000L, k %% 97L == 0L, NA)
  value <- ifelse(is.na(key), -2^31, key) + c(0, 0, 1, 2)[k %/% 5L %% 4L + 1L]
  table <- data.frame(group, key, value)
  expect_identical(coded_transforms(table), c(steps = 0, differences = 1))
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("differences are taken only where derived columns are", {
  # Row maps keep the derived history without them, so that its keys
  # are there to take.
  scope_envvars(compression_switches, RWS_DERIVED = "0")
  x <- fixture_context_steps()
  expect_identical(coded_transforms(x)[["differences"]], 0)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_steps(bytes))
  expect_false(has_feature(bytes, "derived"))
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("a coded column of doubles takes no fewer bytes than the reader allows for its length", {
  # Steps of 1 but for 58 of 2^21 rows code into 128 to 255 bytes, few
  # enough for integers and too few for doubles: a reader takes no
  # vector of more than 65,536 times the bytes of its stream.
  scope_envvars(compression_switches, RWS_DELTA = "0", RWS_PREDICT = "0")
  steps <- rep(1, 2^21)
  steps[round(seq(3000, 2^21 - 3000, length.out = 58))] <- 2
  x <- cumsum(steps)
  table <- data.frame(a = x, b = x)
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("a column is not coded into blocks of fewer bytes than the reader allows for its length", {
  # The steps code into more than the 256 bytes that 2^21 doubles take,
  # and their blocks into fewer: the coder writes zeros for the long run
  # of steps of 1 after the last of 2 or 3, and zstd takes them out.
  scope_envvars(compression_switches, RWS_DELTA = "0", RWS_PREDICT = "0")
  steps <- rep(1, 2^21)
  steps[round(seq(40, 8000, length.out = 200))] <- rep(c(2, 3, 2, 2, 3), length.out = 200)
  x <- cumsum(steps)
  table <- data.frame(a = x, b = x)
  bytes <- rws_serialize(table, "compact")
  expect_false(has_contexts(bytes))
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("a column can be coded from its differences from a column written through a row map", {
  scope_envvars(compression_switches)
  tables <- fixture_mapped_steps()
  bytes <- rws_serialize(tables, "compact")
  expect_true(has_steps(bytes))
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(same_bits(rws_unserialize(bytes), tables))

  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  expect_false(has_feature(rws_serialize(tables, "compact"), "mapped_keys"))
})

has_large_contexts <- function(bytes) has_feature(bytes, "large_contexts")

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

  # Nor are the same vectors outside a data frame.
  bytes <- with_and_without_contexts(as.list(x))
  expect_false(has_large_contexts(bytes$with))
  expect_identical(bytes$with, bytes$without)
  out <- rws_unserialize(bytes$with)
  expect_true(same_bits(out, as.list(x)))
  expect_identical(Encoding(out$id), Encoding(x$id))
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
  expect_true(has_feature(bytes, "dictionaries") && has_feature(bytes, "chunks")) # chunked dictionaries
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
  expect_true(has_feature(bytes$without, "chunks")) # chunks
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
  expect_true(has_feature(bytes$without, "string_deltas")) # string deltas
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

# The bytes of 'symbols' coded as a writer codes them, with 'levels'
# contexts that are each the row before, or with a list of them, each
# NULL for the row before or the ids of a key.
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

test_that("the levels of a coded vector are the row before or keys as long as it", {
  symbols <- rep(0:1, 512L)
  key <- rep(0:3, 256L)
  expect_identical(context_bytes(symbols, 2L, levels = list(NULL)), context_bytes(symbols, 2L))
  expect_false(identical(context_bytes(symbols, 2L, levels = list(key)), context_bytes(symbols, 2L)))

  invalid_key <- "a key of 'levels' must be an integer vector as long as 'symbols'"
  expect_error(context_bytes(symbols, 2L, levels = list(as.double(key))), invalid_key)
  expect_error(context_bytes(symbols, 2L, levels = list(key[-1])), invalid_key)
  expect_error(context_bytes(symbols, 2L, levels = list(key, NULL, key, NULL)), "invalid 'distinct', 'model' or 'levels'")
})

# A stream of one vector of the kind 'tag' says, or of a list of the
# items in 'before' and then it, in blocks that are stored as they are.
# The vector is coded from 'symbols' with the row before as each of
# 'levels' contexts. Its distinct values are 'payload', which for a
# dictionary are its strings. What is given in place of what the coder
# gives goes into the stream as it is. 'transform' goes into the model
# byte, with 'key' after the contexts if it is not NULL, as a number or
# as the bytes of one; 'derived' sets bit 25.
context_stream <- function(symbols, values, levels = 1L, model = 1L, tag = 12L, features = "contexts",
                           rows = varints(length(symbols)), distinct = varints(length(values)),
                           picks = rep(0L, levels), coded = NULL, size = NULL, before = list(),
                           payload = writeBin(as.integer(values), raw(), endian = "little"), transform = 0L,
                           key = NULL, derived = FALSE, steps = FALSE) {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, features)
  if (steps)
    header <- set_features(header, "context_steps")
  if (derived)
    header <- set_features(header, "derived")
  if (tag == 29L)
    header <- set_features(header, "dictionaries")
  if (is.null(coded))
    coded <- context_bytes(symbols, length(values), model, levels)
  if (is.null(size))
    size <- varints(length(coded))

  marker <- as.raw(c(244, rep(255, 8), 1))
  byte <- as.raw(model + 8L * transform)
  key <- if (is.raw(key)) key else varints(key)
  item <- c(as.raw(tag), marker, rows, distinct, byte, as.raw(length(picks)), varints(picks), key, size, payload, coded)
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

test_that("a model with keys makes its last contexts in the order of the rows", {
  # Each of the first 760,000 rows makes a context at each of three levels
  # until there are 2^21, part way through the 699,051st. The later rows
  # come back to the keys of the 512 rows from the 698,881st. The contexts
  # of levels with keys are found a run of rows ahead of the rest: had
  # that made the last of them in another order, the model would have
  # other ones for those rows, and code them in other bytes.
  i <- seq_len(2^20) - 1L
  k1 <- ifelse(i < 760000L, i, 698880L + (i - 760000L) %% 512L)
  k2 <- k1 %% 3L
  x <- k1 %% 5L
  values <- unique(x)
  symbols <- match(x, values) - 1L

  coded <- context_bytes(symbols, length(values), 1L, list(k1, k2, k1 %% 7L))
  expect_length(coded, 276647L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "782454341a37e79c")
  before <- lapply(list(k1, k2, k1 %% 7L), plain_item)
  stream <- context_stream(symbols, values, picks = 3:1, coded = coded, before = before)
  expect_identical(rws_unserialize(stream), list(k1, k2, k1 %% 7L, x))

  coded <- context_bytes(symbols, length(values), 1L, list(k1, k2, NULL))
  expect_length(coded, 276646L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "6b86b35ffd977811")
  stream <- context_stream(symbols, values, picks = c(2L, 1L, 0L), coded = coded, before = before[1:2])
  expect_identical(rws_unserialize(stream), list(k1, k2, x))
})

test_that("the contexts of keys found ahead lead on to the row before", {
  # Each number follows from its key and the number before it, so only a
  # model whose level of the row before extends the contexts of the keys
  # codes it in so few bytes. Those contexts are found a run of rows
  # ahead, and the last run of the 3,000 rows is cut short.
  n <- 3000L
  i <- seq_len(n) - 1L
  k1 <- (i * 7L) %% 13L
  k2 <- i %% 5L
  x <- integer(n)
  for (t in 2:n)
    x[t] <- (k1[t] + x[t - 1L]) %% 4L
  values <- unique(x)
  symbols <- match(x, values) - 1L
  before <- list(plain_item(k1), plain_item(k2))

  coded <- context_bytes(symbols, length(values), 1L, list(k1, NULL))
  expect_length(coded, 38L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "27c003118e7baf74")
  stream <- context_stream(symbols, values, picks = c(1L, 0L), coded = coded, before = before[1])
  expect_identical(rws_unserialize(stream), list(k1, x))

  coded <- context_bytes(symbols, length(values), 1L, list(k1, k2, NULL))
  expect_length(coded, 118L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "d06a130d1ab87b95")
  stream <- context_stream(symbols, values, picks = c(2L, 1L, 0L), coded = coded, before = before)
  expect_identical(rws_unserialize(stream), list(k1, k2, x))
})

test_that("a reader rejects a coded vector that its stream cannot have", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  coded <- context_bytes(symbols, 5L)
  invalid <- "invalid coded column"

  # the feature, and a vector of a kind that has no coded layout
  expect_error(read_context_stream(symbols, values, features = NULL), invalid)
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

  # a model byte with a bit no model has, or a weight of eight; 0x20 is
  # the static dictionaries' below
  for (model in c(64L, 128L, 3L))
    expect_error(read_context_stream(symbols, values, model = model), invalid)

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

# A double vector as an item, written as it is.
plain_doubles <- function(x) {
  c(as.raw(13), varints(length(x)), writeBin(as.double(x), raw(), endian = "little"))
}

# The numbers and distinct values of 't', in order of first use.
numbered <- function(t) {
  values <- unique(t)
  list(symbols = match(t, values) - 1L, values = values)
}

test_that("a reader adds up steps, and adds back the key of differences", {
  k <- fixture_keys(1500L)
  steps <- k %% 5L
  x <- cumsum(steps)
  s <- numbered(steps)
  expect_identical(read_context_stream(s$symbols, s$values, steps = TRUE, transform = 1L), x)

  # integers modulo 2^32: a step past the largest is NA, and one more the
  # smallest after it
  wrapped <- c(.Machine$integer.max - 1L, 1L, 1L, 1L, k[-(1:4)] %% 3L)
  expected <- c(.Machine$integer.max - 1L, .Machine$integer.max, NA, -.Machine$integer.max,
                -.Machine$integer.max + cumsum(k[-(1:4)] %% 3L))
  s <- numbered(wrapped)
  expect_identical(read_context_stream(s$symbols, s$values, steps = TRUE, transform = 1L), expected)

  doubles <- (k %% 7L) * 60
  s <- numbered(doubles)
  payload <- writeBin(s$values, raw(), endian = "little")
  out <- read_context_stream(s$symbols, s$values, tag = 13L, payload = payload, steps = TRUE, transform = 1L)
  expect_identical(out, cumsum(doubles))

  # Differences from the newest key, an integer one for integers and for
  # doubles, and a double one for doubles. The key is an earlier vector of
  # as many rows, in a file with bit 25.
  key <- k %% 1000L
  d <- k %% 4L
  s <- numbered(d)
  stream <- context_stream(s$symbols, s$values, steps = TRUE, transform = 2L, key = 1L, derived = TRUE,
                           before = list(plain_item(key)))
  expect_identical(rws_unserialize(stream), list(key, key + d))

  # An integer key of doubles is signed, and counts NA as -2^31.
  doubles <- d * 1.0
  payload <- writeBin(doubles[!duplicated(doubles)], raw(), endian = "little")
  signed <- replace(key - 500L, k %% 97L == 0L, NA)
  for (before in list(signed, key * 60)) {
    item <- if (is.integer(before)) plain_item(before) else plain_doubles(before)
    stream <- context_stream(s$symbols, s$values, tag = 13L, payload = payload, steps = TRUE, transform = 2L,
                             key = 1L, derived = TRUE, before = list(item))
    expect_identical(rws_unserialize(stream), list(before, ifelse(is.na(before), -2^31, before) + doubles))
  }
})

test_that("a reader rejects steps and differences that its stream cannot have", {
  k <- fixture_keys(1500L)
  s <- numbered(k %% 4L)
  invalid <- "invalid coded column"

  # without bit 45, of a kind other than integer or double, as the
  # indices of a dictionary, or a transform that is none of the two
  expect_error(read_context_stream(s$symbols, s$values, transform = 1L), invalid)
  expect_error(read_context_stream(s$symbols, s$values, tag = 11L, steps = TRUE, transform = 1L,
                                   payload = writeBin(c(TRUE, FALSE, NA, FALSE), raw(), endian = "little")), invalid)
  strings <- sprintf("lab%d", s$values)
  expect_error(read_context_stream(s$symbols, strings, tag = 29L, payload = dictionary_strings(strings),
                                   steps = TRUE, transform = 1L), invalid)
  expect_error(read_context_stream(s$symbols, s$values, steps = TRUE, transform = 3L), invalid)

  # a key in a file without bit 25, none, one that is not there, one that
  # is there only modulo 2^32, one of other rows, and a double key for
  # integers
  key <- list(plain_item(k))
  bad_key <- "invalid derived key"
  differences <- function(..., features = "contexts") {
    read_context_stream(s$symbols, s$values, features = features, steps = TRUE, transform = 2L, ...)
  }
  expect_identical(differences(key = 1L, derived = TRUE, before = key), list(k, k + k %% 4L))
  expect_error(differences(key = 1L, before = key), bad_key)
  # Matrix selections, bit 41, keep the derived history as well, which
  # does not stand in for bit 25.
  selected <- c("contexts", "matrix_selections")
  expect_identical(differences(key = 1L, derived = TRUE, before = key, features = selected), list(k, k + k %% 4L))
  expect_error(differences(key = 1L, before = key, features = selected), bad_key)
  expect_error(differences(key = 0L, derived = TRUE, before = key), bad_key)
  expect_error(differences(key = 2L, derived = TRUE, before = key), bad_key)
  expect_error(differences(key = 17L, derived = TRUE, before = key), bad_key)
  expect_error(differences(key = as.raw(c(0x81, 0x80, 0x80, 0x80, 0x10)), derived = TRUE, before = key), bad_key)
  expect_error(differences(key = 1L, derived = TRUE, before = list(plain_item(1:2048))), bad_key)
  expect_error(differences(key = 1L, derived = TRUE, before = list(plain_doubles(k))), bad_key)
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

  # and with the feature for large dictionaries
  large <- c("contexts", "large_contexts")
  strings <- sprintf("s%04d", 0:4096)
  symbols <- c(0:4096, fixture_keys(903L) %% 4097L)
  payload <- dictionary_strings(strings)
  labels <- strings[symbols + 1L]
  expect_identical(read_context_stream(symbols, strings, tag = 29L, payload = payload, features = large), labels)
  expect_error(
    read_context_stream(symbols, strings, tag = 29L, payload = payload),
    "invalid string dictionary size"
  )

  # A dictionary that is not coded keeps its limit with bit 44.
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
    read_context_stream(symbols, strings, tag = 29L, payload = payload, features = large, before = list(most)),
    list(strings[1:4096], labels)
  )
  expect_error(
    read_context_stream(symbols, strings, tag = 29L, payload = payload, features = large, before = list(more)),
    "invalid string dictionary size"
  )
})

# ---- a key's own dictionaries (#534) ----

has_static <- function(bytes) has_feature(bytes, "static_dictionaries")

# The numbers of 'x' most frequent first, then in order of first use, as
# the writer orders a dictionary.
frequent_first <- function(x) {
  numbers <- unique(x)
  numbers[order(-tabulate(match(x, numbers)), seq_along(numbers))]
}

# The coded bytes of 'symbols', the numbers of 'distinct' values, as a
# dictionary of them for each id of 'key', each in the order 'order' gives
# its numbers.
static_bytes <- function(symbols, key, distinct, order = frequent_first) {
  ids <- match(key, unique(key)) - 1L
  dictionaries <- lapply(split(symbols, factor(ids, 0:max(ids))), order)
  positions <- widths <- integer(length(symbols))
  for (k in seq_along(dictionaries)) {
    rows <- ids == k - 1L
    positions[rows] <- match(symbols[rows], dictionaries[[k]]) - 1L
    widths[rows] <- ceiling(log2(length(dictionaries[[k]])))
  }

  bytes <- if (distinct <= 2^8) 1L else if (distinct <= 2^16) 2L else 3L
  numbers <- as.raw(outer(seq_len(bytes) - 1L, unlist(dictionaries), function(b, x) x %/% 256^b %% 256))
  bits <- unlist(Map(function(p, w) as.integer(intToBits(p))[seq_len(w)], positions, widths))
  bits <- c(bits, integer(-length(bits) %% 8L))
  c(varints(length(dictionaries)), varints(lengths(dictionaries)), numbers, packBits(bits, "raw"))
}

# A stream of the vectors of 'before', by default 'key', and then a vector
# of 'values' coded as dictionaries of its 'symbols' for the ids of the
# newest of them. Others of context_stream()'s arguments go to it.
static_stream <- function(symbols, values, key, coded = static_bytes(symbols, key, length(values)),
                          before = list(plain_item(key)), features = c("contexts", "static_dictionaries"),
                          model = 32L, picks = 1L, ...) {
  context_stream(symbols, values, model = model, picks = picks, features = features, coded = coded,
                 before = before, ...)
}

read_static_stream <- function(...) {
  rws_unserialize(static_stream(...))
}

test_that("a reader decodes a column of a key's own dictionaries", {
  k <- fixture_keys(1500L)
  key <- k %% 37L
  s <- numbered(ifelse(k %% 29L == 0L, k %% 5L, key %% 5L))
  values <- s$values * 10L - 7L
  expected <- values[s$symbols + 1L]
  expect_identical(rws_unserialize(static_stream(s$symbols, values, key)), list(key, expected))

  # ids too far apart for a table of them all, ids of a double key, and
  # dictionaries in an order other than the writer's
  wide <- key * 1000003L
  expect_identical(rws_unserialize(static_stream(s$symbols, values, wide)), list(wide, expected))
  doubles <- key + 0.5
  stream <- static_stream(s$symbols, values, doubles, before = list(plain_doubles(doubles)))
  expect_identical(rws_unserialize(stream), list(doubles, expected))
  coded <- static_bytes(s$symbols, key, length(values), order = unique)
  expect_false(identical(coded, static_bytes(s$symbols, key, length(values))))
  expect_identical(rws_unserialize(static_stream(s$symbols, values, key, coded = coded)), list(key, expected))

  # Dictionaries of one number each, which need no positions: fewer coded
  # bytes than contexts ever take.
  ids <- rep(1:2, 512L)
  coded <- static_bytes(rep(0:1, 512L), ids, 2L)
  expect_identical(coded, as.raw(c(2, 1, 1, 0, 1)))
  expect_identical(read_static_stream(rep(0:1, 512L), c(10L, 20L), ids, coded = coded), list(ids, rep(c(10L, 20L), 512L)))

  # Over 256 values take two bytes each, and a key of one id puts them all
  # in one dictionary, whose positions take nine bits.
  s <- numbered(k %% 300L)
  one <- rep(7L, 1500L)
  expect_identical(rws_unserialize(static_stream(s$symbols, s$values, one)), list(one, s$values[s$symbols + 1L]))
})

test_that("a reader rejects a key's own dictionaries that its stream cannot have", {
  k <- fixture_keys(1500L)
  key <- k %% 37L
  s <- numbered(ifelse(k %% 29L == 0L, k %% 5L, key %% 5L))
  coded <- static_bytes(s$symbols, key, 5L)
  invalid <- "invalid coded column"
  expect_identical(read_static_stream(s$symbols, s$values, key), list(key, s$values[s$symbols + 1L]))

  # the feature, and a model byte or contexts other than the one key
  expect_error(read_static_stream(s$symbols, s$values, key, features = "contexts"), invalid)
  for (model in c(33L, 36L, 40L, 48L))
    expect_error(read_static_stream(s$symbols, s$values, key, model = model), invalid)
  expect_error(read_static_stream(s$symbols, s$values, key, picks = integer()), invalid)
  expect_error(read_static_stream(s$symbols, s$values, key, picks = c(1L, 1L)), invalid)
  expect_error(read_static_stream(s$symbols, s$values, key, picks = 0L), "invalid context key")
  expect_error(read_static_stream(s$symbols, s$values, key, picks = 2L), "invalid context key")
  longer <- list(plain_item(c(key, 1L)))
  expect_error(read_static_stream(s$symbols, s$values, key, before = longer), "invalid context key")

  # Fewer than two coded bytes, no ids or fewer than the key has, a
  # dictionary of no numbers or more than the values, and a number outside
  # the values: the 37 ids and their counts take a byte each.
  expect_error(read_static_stream(s$symbols, s$values, key, coded = coded[1], size = varints(1)), invalid)
  expect_identical(coded[1], as.raw(37))
  for (change in list(c(1, 0), c(1, 36), c(2, 0), c(2, 6), c(39, 5))) {
    changed <- replace(coded, change[1], as.raw(change[2]))
    expect_error(read_static_stream(s$symbols, s$values, key, coded = changed), invalid)
  }

  # A dictionary for an id that the key does not have.
  ids <- rep(1:2, 512L)
  two <- as.raw(c(2, 1, 1, 0, 1))
  expect_identical(read_static_stream(rep(0:1, 512L), 1:2, ids, coded = two), list(ids, rep(1:2, 512L)))
  three <- as.raw(c(3, 1, 1, 1, 0, 1, 0))
  expect_error(read_static_stream(rep(0:1, 512L), 1:2, ids, coded = three), invalid)

  # A number outside the values in a dictionary that no row reaches: the
  # first id's positions take a bit each and are all 0.
  unused <- as.raw(c(2, 2, 1, 0, 2, 1, integer(64L)))
  expect_error(read_static_stream(rep(0:1, 512L), 1:2, ids, coded = unused), invalid)
  expect_identical(
    read_static_stream(rep(0:1, 512L), 1:2, ids, coded = replace(unused, 5L, as.raw(1))),
    list(ids, rep(1:2, 512L))
  )

  # coded bytes that end early or late
  shorter <- coded[-length(coded)]
  expect_error(read_static_stream(s$symbols, s$values, key, coded = shorter, size = varints(length(shorter))), invalid)
  longer <- c(coded, as.raw(0))
  expect_error(read_static_stream(s$symbols, s$values, key, coded = longer, size = varints(length(longer))), invalid)

  # More numbers in all than rows: 1,024 ids of a dictionary of both
  # values each, whose positions give every row the next value in turn.
  ids <- seq_len(1024L)
  rows <- rep(0:1, 512L)
  more <- c(varints(1024L), varints(rep(2L, 1024L)), rep(as.raw(0:1), 1024L), rep(as.raw(0xaa), 128L))
  expect_error(read_static_stream(rows, 1:2, ids, coded = more), invalid)

  # One id of three numbers, whose 1,025 positions take two bits each
  # from the sixth byte: a first position past the dictionary, and padding
  # that is not zero.
  rows <- rep(0:2, length.out = 1025L)
  one <- rep(1L, 1025L)
  coded <- static_bytes(rows, one, 3L, order = unique)
  expect_identical(coded[1:6], as.raw(c(1, 3, 0, 1, 2, 0x24)))
  expect_identical(read_static_stream(rows, 1:3, one, coded = coded), list(one, rows + 1L))
  past <- replace(coded, 6, coded[6] | as.raw(3))
  expect_error(read_static_stream(rows, 1:3, one, coded = past), invalid)
  last <- length(coded)
  padded <- replace(coded, last, coded[last] | as.raw(0x80))
  expect_error(read_static_stream(rows, 1:3, one, coded = padded), invalid)

  # Numbers that are not in order of first use, and that skip one of the
  # values though they use the last.
  for (rows in list(rep(c(1L, 0L, 2L), length.out = 1025L), rep(c(0L, 2L), length.out = 1025L))) {
    coded <- static_bytes(rows, one, 3L, order = unique)
    expect_error(read_static_stream(rows, 1:3, one, coded = coded), invalid)
  }
})

# How many vectors the writer gives a key's own dictionaries in balanced
# mode.
static_columns <- function(x) {
  .Call(rws:::r_rws_diagnostics, x)[["static_dictionaries"]]
}

test_that("balanced mode writes columns that a column before them all but gives as its dictionaries", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_static(bytes))
  expect_true(has_contexts(bytes))
  expect_false(has_feature(bytes, "large_contexts"))
  expect_identical(written_bytes(x, "balanced"), bytes)
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$label), Encoding(x$label))

  # an integer, doubles with NA, NaN and signed zero, a factor and strings
  # in two encodings with NA, but not the logical with NA, which its blocks
  # already write in fewer bytes
  counts <- vapply(seq_along(x), function(j) static_columns(x[seq_len(j)]), 0)
  expect_identical(names(x)[diff(c(0, counts)) == 1], c("unit", "value", "result", "label"))

  Sys.setenv(RWS_STATIC_DICTIONARIES = 0)
  without <- rws_serialize(x, "balanced")
  expect_false(has_static(without))
  expect_false(has_contexts(without))
  expect_lt(length(bytes), 0.7 * length(without))

  # nothing of fewer rows than a key has
  Sys.unsetenv("RWS_STATIC_DICTIONARIES")
  expect_false(has_contexts(rws_serialize(fixture_contexts(1000L), "balanced")))
})

test_that("a writer sorts and writes dictionaries of many numbers", {
  scope_envvars(compression_switches)
  # 20 ids of 30 numbers each, at frequencies that fall by a fifth from
  # one to the next, so that each dictionary has more than 16 numbers to
  # sort and the column more than 256 values, of two bytes each.
  set.seed(534)
  n <- 20000L
  id <- sample.int(20L, n, TRUE)
  rank <- sample.int(30L, n, TRUE, prob = 0.8^(0:29))
  values <- sample.int(1e6L, 600L)
  x <- data.frame(id = id, value = values[(id - 1L) * 30L + rank])
  expect_gt(min(tapply(x$value, x$id, function(v) length(unique(v)))), 16L)
  expect_gt(length(unique(x$value)), 256L)
  bytes <- rws_serialize(x, "balanced")
  expect_identical(static_columns(x), 1)
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("a writer keeps a key's own dictionaries within the reader's expansion limit", {
  scope_envvars(compression_switches)
  Sys.setenv(RWS_DERIVED = 0, RWS_PREDICT = 0)
  # A column that two ids give takes five coded bytes, which a reader
  # expands to at most 5 * 2^16 bytes: 81,920 integers.
  set.seed(534)
  for (n in c(81920L, 81921L)) {
    id <- sample.int(2L, n, TRUE)
    x <- data.frame(id = id, value = c(10L, 3L)[id])
    bytes <- rws_serialize(x, "balanced")
    expect_identical(has_static(bytes), n == 81920L)
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("columns that contexts code in fewer bytes keep what contexts coded", {
  scope_envvars(compression_switches)
  # With both trials on, the dictionaries are tried after contexts and
  # lose every column of the fixture, so the writer puts back what
  # contexts coded each time.
  x <- fixture_contexts()
  Sys.setenv(RWS_CONTEXTS = 1)
  diagnostics <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(diagnostics[["contexts"]], 6)
  expect_identical(diagnostics[["static_dictionaries"]], 0)
  Sys.setenv(RWS_STATIC_DICTIONARIES = 1)
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(x, mode))
    expect_true(same_bits(out, x))
    expect_identical(Encoding(out$label), Encoding(x$label))
  }
})

test_that("only balanced mode tries a key's own dictionaries unless asked", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()
  for (mode in c("none", "fast")) {
    expect_false(has_contexts(rws_serialize(x, mode)))
    Sys.setenv(RWS_STATIC_DICTIONARIES = 1)
    expect_false(has_contexts(rws_serialize(x, mode)))
    Sys.unsetenv("RWS_STATIC_DICTIONARIES")
  }

  # Compact mode codes these columns from their contexts in fewer bytes.
  expect_false(has_static(rws_serialize(x, "compact")))
  Sys.setenv(RWS_STATIC_DICTIONARIES = 1, RWS_CONTEXTS = 0)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_static(bytes))
  expect_true(same_bits(rws_unserialize(bytes), x))
})
