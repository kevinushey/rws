test_that("compact finds repeated groups in dictionary and numeric columns", {
  scope_compression_test()
  set.seed(276)
  n <- 2L * 65536L + 12000L
  id <- sample.int(4000L, n, TRUE)
  labels <- sprintf("group%04d", id)
  values <- runif(4000L)[id]
  kinds <- sprintf("item%03d", sample.int(500L, 4000L, TRUE)[id])
  labels[id == 1L] <- NA_character_
  kinds[id == 2L] <- NA_character_
  # The first block of ids sees the original key in slot one.
  # Publishing the partial dictionary pushes it to slot two.
  Sys.setenv(RWS_PREDICT = 1)
  check <- function(x) {
    Sys.setenv(RWS_GROUP_LOOKUP = 0)
    before <- rws_serialize(x, "compact")
    Sys.setenv(RWS_GROUP_LOOKUP = 1)
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes), length(before))
    expect_true(has_feature(bytes, "predict"))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    expect_serialized_as_written(x, "compact")
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    at <- at[bytes[at] == as.raw(3)]
    as.integer(bytes[at + 1L])
  }
  expect_identical(check(list(labels, kinds)), c(1L, 2L, 2L))
  expect_identical(check(list(labels, values)), rep(1L, 5L))

  # Both keys predict the target. Split half the sampled repeats
  # in the newer key so slot two has 32 repeats and slot one has 16.
  rows <- 1L + (0:1023) * 32L
  older <- id[1:32768]
  older[rows] <- c(1:992, 1:32)
  older[utils::tail(rows, 32L) - 1L] <- 4000L
  newer <- older + sample(0:1, length(older), TRUE) * 4000L
  newer[rows] <- c(1:992, 1:16, 4017:4032)
  expect_identical(check(list(older, newer, runif(4000L)[older])), 2L)

  # First visits fill the table, then every remaining row repeats.
  # Both samples have enough repeats, but a block needs 4,096 values.
  set.seed(2765)
  key <- c(1:2000, sample.int(2000L, 2096L, TRUE))
  target <- rnorm(2000L)[key]
  short <- list(key[-4096L], target[-4096L])
  Sys.setenv(RWS_GROUP_LOOKUP = 0)
  before <- rws_serialize(short, "compact")
  Sys.setenv(RWS_GROUP_LOOKUP = 1)
  expect_true(identical(rws_serialize(short, "compact"), before))
  expect_identical(check(list(key, target)), 1L)
})

test_that("group lookup preserves exceptions, attributes and shared columns", {
  scope_compression_test()
  set.seed(2761)
  key <- sample.int(3500L, 131072L, TRUE)
  y <- runif(3500L)[key]
  label <- sprintf("id%04d", key)
  # All of these exceptions are off the first sample. Including a
  # conflicting value must still preserve every byte in the result.
  key[2L] <- key[3L] <- NA_integer_
  y[2:7] <- c(NA_real_, NaN, -0, Inf, -Inf, pi)
  label[8L] <- NA_character_
  frame <- data.frame(key = key, label = label, value = y, stringsAsFactors = FALSE)
  row.names(frame) <- sprintf("r%d", rev(seq_along(y)))
  attr(frame, "units") <- "metres"
  x <- list(frame, frame$label, frame$value, frame$value[])
  Sys.setenv(RWS_PREDICT = 1, RWS_GROUP_LOOKUP = 1)
  # Isolate the first numeric block so no dictionary or later block
  # can account for the lookup that handles the exceptions.
  first <- list(key[1:32768], y[1:32768])
  bytes <- rws_serialize(first, "compact")
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  expect_identical(bytes[at], as.raw(3))
  expect_true(identical(rws_unserialize(bytes), first, num.eq = FALSE, single.NA = FALSE))

  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "predict"))
  out <- rws_unserialize(bytes)
  expect_true(identical(out, x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  expect_true(same_object(out[[1]]$label, out[[2]]))
  expect_true(same_object(out[[1]]$value, out[[3]]))
  expect_false(same_object(out[[3]], out[[4]]))
  expect_serialized_as_written(x, "compact")

  # An explicit full prediction search also permits the new trial
  # in balanced mode, with the existing lookup diagnostics.
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_gt(stats[["lookup"]], 0)
  expect_identical(sum(stats[1:6]), as.numeric(length(rws_serialize(x, TRUE))))
})

test_that("dictionary lookup respects history eviction and reaches the last rows of a long key", {
  scope_compression_test()
  set.seed(2762)
  Sys.setenv(RWS_PREDICT = 1, RWS_GROUP_LOOKUP = 1)
  slots <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    at <- at[bytes[at] == as.raw(3)]
    as.integer(bytes[at + 1L])
  }
  key <- sample.int(3000L, 9L * 65536L, TRUE)
  labels <- sprintf("type%04d", key)
  # The ninth block is past the first 524,288 rows of the key (#770).
  expect_identical(slots(list(key, labels)), c(1L, rep(2L, 8L)))
  key <- key[1:131072]
  labels <- labels[1:131072]
  gap <- lapply(1:20, function(i) integer(1024 + i))
  # The oldest key is present for the first block only.
  expect_identical(slots(c(list(key), gap[1:19], list(labels))), 20L)
  expect_length(slots(c(list(key), gap, list(labels))), 0L)
})

test_that("a marginal dictionary win does not activate prediction history", {
  scope_envvars(compression_switches, RWS_CONTEXTS = "0", RWS_DIGITS = "0")
  # Lookup saves 3,910 bytes with three words, just short of 4 KiB.
  for (words in 3:4) {
    set.seed(761)
    key <- sample.int(4000L, 32768L, TRUE)
    word <- sprintf("s%03d", sample.int(words, 4000L, TRUE)[key])
    x <- list(sprintf("k%04d", key), word)
    Sys.setenv(RWS_GROUP_LOOKUP = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_GROUP_LOOKUP")
    bytes <- rws_serialize(x, "compact")
    expect_identical(has_feature(bytes, "predict"), words == 4L)
    expect_identical(identical(bytes, before), words == 3L)
  }
})

test_that("group lookup needs a full history and skips sorted and unrelated values", {
  scope_compression_test()
  set.seed(2763)
  key <- sample.int(4000L, 65536L, TRUE)
  values <- rnorm(4000L)[key]
  unchanged <- function(x, mode) {
    Sys.setenv(RWS_GROUP_LOOKUP = 0)
    before <- rws_serialize(x, mode)
    Sys.setenv(RWS_GROUP_LOOKUP = 1)
    expect_true(identical(rws_serialize(x, mode), before))
  }

  unchanged(list(key, values), "compact") # RWS_PREDICT disabled
  Sys.unsetenv("RWS_PREDICT")
  unchanged(list(key, values), "balanced")
  unchanged(list(key, sample(values)), "compact")
  i <- order(key)
  unchanged(list(key[i], values[i]), "compact")
})

test_that("sampled repeats within runs do not count toward the lookup threshold", {
  scope_compression_test()
  set.seed(2764)
  key <- sample.int(4000L, 32768L, TRUE)
  values <- rnorm(4000L)
  # A full double block samples every 32nd row. Give it exactly
  # 16 repeats and make each a continuation of a run.
  rows <- 1L + (0:1023) * 32L
  key[rows] <- c(1:1008, 1:16)
  previous <- utils::tail(rows, 16L) - 1L
  key[previous] <- 1:16
  Sys.setenv(RWS_PREDICT = 1, RWS_GROUP_LOOKUP = 1)
  lookup <- function(key) {
    bytes <- rws_serialize(list(key, values[key]), "compact")
    blocks <- written_blocks(bytes)
    bytes[blocks$payload[blocks$filter == "predict"]]
  }
  # The key is sampled in its vector, and stays there for a lookup.
  key_rows <- function(key) {
    .Call(rws:::r_rws_diagnostics, list(key, values[key]))[["predict_key_rows"]]
  }
  expect_length(lookup(key), 0L)
  expect_identical(key_rows(key), 0)

  # Changing only the preceding rows makes all 16 repeats eligible.
  key[previous] <- 2:17
  expect_identical(lookup(key), as.raw(3))
  expect_identical(key_rows(key), 0)
})

test_that("a group lookup win on blocks leaves room for better column contexts", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  set.seed(494)
  id <- sample.int(8000L, 131072L, TRUE)
  value <- sample.int(3000L, 8000L, TRUE)[id]

  compare <- function(x, contexts = FALSE) {
    Sys.setenv(RWS_GROUP_LOOKUP = 0)
    without <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_GROUP_LOOKUP")
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    if (contexts) {
      expect_true(has_feature(bytes, "contexts"))
      if (is.data.frame(x))
        expect_gt(compact_trials(x)[["context_allowance"]], 0)
    }
    length(bytes) - length(without)
  }

  # With enough repeats the whole column beats per-block lookup, for
  # numbers and for the indices of a string dictionary alike.
  labels <- data.frame(id, label = sprintf("k%04d", value), stringsAsFactors = FALSE)
  expect_identical(compare(data.frame(id, value), contexts = TRUE), 0L)
  expect_identical(compare(labels, contexts = TRUE), 0L)

  # The same goes for fewer rows.
  set.seed(494)
  id <- sample.int(8000L, 65536L, TRUE)
  value <- sample.int(3000L, 8000L, TRUE)[id]
  expect_identical(compare(data.frame(id, value), contexts = TRUE), 0L)

  # and for the elements of a list, which lookup is left only without them
  key <- id %% 4000L + 1L
  x <- list(key, runif(4000L)[key])
  expect_identical(compare(x, contexts = TRUE), 0L)
  Sys.setenv(RWS_CONTEXTS = 0)
  expect_lt(compare(x), 0L)
})

test_that("a split that beats lookup leaves the context sample's budget alone", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test(c("RWS_PREDICT", "RWS_GROUP_LOOKUP", "RWS_CONTEXTS"))
  set.seed(494)
  # Each eighth has its own keys and a narrow range of tenths.
  # Lookup beats the other whole-block trials but loses to eight packs.
  id <- rep(0:7, each = 4096L) * 1200L + sample.int(1200L, 32768L, TRUE)
  values <- rep(0:7, each = 1200L) * 1e7 + sample.int(1024L, 9600L, TRUE) / 10
  x <- data.frame(id, value = values[id])
  Sys.setenv(RWS_CONTEXTS = 0)
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(sum(blocks$filter == "pack" & blocks$size == 32768L), 8L)
  Sys.unsetenv("RWS_CONTEXTS")
  expect_identical(compact_trials(x)[["context_allowance"]], 0)
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})

test_that("a key can predict a column better without the preceding row", {
  scope_envvars(compression_switches)

  # Blocks determine tracts. Within each batch they occur in tract
  # order, so the tract of the preceding row predicts the next one too.
  compare <- function(batches, labels = TRUE) {
    set.seed(499)
    batch <- sort(sample.int(batches, 131072L, TRUE))
    block <- sample.int(16384L, length(batch), TRUE)
    block <- block[order(batch, block)]
    id <- sample.int(16384L)[block]
    tract <- (block - 1L) %/% 64L
    # With integer codes the writer must also keep the first row of
    # each value when it switches plans. Scramble the codes to break the sort order.
    tract <- if (labels) sprintf("t%03d", tract) else sample.int(256L)[tract + 1L]
    x <- data.frame(id, tract, stringsAsFactors = FALSE)
    Sys.setenv(RWS_GROUP_LOOKUP = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_GROUP_LOOKUP")
    bytes <- rws_serialize(x, "compact")
    expect_identical(compact_trials(x)[["single_key_trials"]], 1)
    expect_identical(rws_unserialize(bytes), x)
    list(before = before, after = bytes)
  }

  # In short batches the key alone cuts the tract column from about
  # 51 KB to 20 KB. In long ones keeping both contexts costs less.
  for (labels in c(TRUE, FALSE)) {
    short <- compare(2048L, labels)
    expect_gt(length(short$before) - length(short$after), 20000L)
  }
  long <- compare(341L)
  expect_identical(long$after, long$before)
})

test_that("a key is tried alone when a lookup first wins after coding has lost", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  set.seed(499)
  # The table of the test above, but that the first four of eight blocks are
  # noise where the sample does not look. They take more than the sample says
  # the column does, so measuring stops there. The contexts then lose, and
  # lookup wins the blocks that are measured next.
  n <- 8L * 65536L
  batch <- sort(sample.int(n %/% 64L, n, TRUE))
  block <- sample.int(16384L, n, TRUE)
  block <- block[order(batch, block)]
  id <- sample.int(16384L)[block]
  tract <- (block - 1L) %/% 64L
  noisy <- setdiff(seq_len(4L * 65536L), sampled_rows(n))
  id[noisy] <- 0L
  tract[noisy] <- sample.int(2000L, length(noisy), TRUE) - 1L
  for (column in list(sample.int(2000L)[tract + 1L], sprintf("t%04d", tract))) {
    x <- data.frame(id, tract = column, stringsAsFactors = FALSE)
    bytes <- rws_serialize(x, "compact")
    expect_identical(compact_trials(x)[["single_key_trials"]], 1)
    expect_true(has_feature(bytes, "contexts"))
    expect_identical(rws_unserialize(bytes), x)
    # with both contexts the column takes more than its blocks
    Sys.setenv(RWS_CONTEXTS = 0)
    expect_lt(length(bytes), 0.9 * length(rws_serialize(x, "compact")))
    Sys.unsetenv("RWS_CONTEXTS")
  }
})
