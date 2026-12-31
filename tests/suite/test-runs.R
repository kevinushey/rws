test_that("compact separates numeric run lengths from their values", {
  scope_envvars(compression_switches)
  set.seed(1)
  x <- rep(rnorm(10000), times = sample(5:20, 10000, replace = TRUE))
  # Drop sort()'s wrapper before comparing the file and memory writers.
  sorted <- sort(sample.int(10000L, length(x), TRUE)) + 0L
  observed <- c(TRUE, runif(length(x) - 1L) < 0.1)
  carried <- rnorm(sum(observed))[cumsum(observed)]
  fixed <- rep(rnorm(10000), each = 12L)
  y <- rep(sample.int(1000000L, 10000L), each = 9L)
  for (v in list(x, y, sorted, carried, fixed)) {
    bytes <- rws_serialize(v, "compact")
    Sys.setenv(RWS_RLE = 0)
    without <- rws_serialize(v, "compact")
    Sys.unsetenv("RWS_RLE")
    expect_lt(length(bytes), length(without))
    expect_true(has_feature(bytes, "rle"))
    expect_false(has_feature(without, "rle"))
    blocks <- written_blocks(bytes)
    runs <- blocks$filter == "rle"
    expect_gt(sum(runs), 1L)
    trials <- compact_trials(v)
    expect_identical(trials[["rle_bytes"]], sum(blocks$written[runs]))
    expect_identical(trials[["rle_blocks"]], as.double(sum(runs)))
    expect_identical(rws_unserialize(bytes), v)
    expect_identical(written_bytes(v, "compact"), bytes)
    for (mode in c("fast", "balanced"))
      expect_false(has_feature(rws_serialize(v, mode), "rle"))
    missing <- set_features(bytes, "rle", value = FALSE)
    expect_error(rws_unserialize(redigest(missing)), "unknown block filter")
  }

  # All lengths in the first block are between 5 and 20, including
  # the last run, cut short by the block boundary.
  bytes <- rws_serialize(x, "compact")
  start <- written_blocks(bytes)$payload[2L]
  inner <- written_blocks(c(file_header(bytes), bytes[start:length(bytes)]))
  expect_identical(inner$bits[1L], 4)
  expect_identical(inner$base[1L], 5)
  expect_identical(inner$size[2L], inner$size[1L] * 2)
})

test_that("packing whole doubles can reuse the buffer of encoded lengths", {
  scope_compression_test(on = "RWS_RLE")
  set.seed(505)
  x <- rep(as.double(sample.int(1000000L, 2000L)), sample(5:20, 2000L, TRUE))
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  expect_identical(blocks$method[2L], 0x42L)
  inner <- written_blocks(c(file_header(bytes), bytes[blocks$payload[2L]:length(bytes)]))
  expect_identical(inner$method[1:2] %/% 16L, c(3L, 4L))
  expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
})

test_that("runs compare bits and restart at each block", {
  scope_envvars(compression_switches)
  set.seed(505)
  bits <- function(low, high) {
    readBin(as.raw(c(low, rep(0, 5), high)), "double", 1L, endian = "little")
  }
  zero <- bits(0, c(0, 128))
  nan <- function(low) bits(low, c(248, 127))
  x <- rep(rnorm(8000L), each = 9L)
  # The second NaN spans the first boundary. Its two neighbours
  # are identical to one another, but have a different payload.
  x[32760:32777] <- rep(c(0, zero, nan(1), nan(2), nan(1), NA_real_), c(2, 2, 2, 6, 2, 4))
  bytes <- rws_serialize(x, "compact")
  expect_identical(sum(written_blocks(bytes)$method == 0x42), 3L)
  expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
})

test_that("runs end where their elements do", {
  scope_envvars(compression_switches, RWS_CONTEXTS = 0)
  set.seed(830)
  # The writer compares 32 bytes at a time. Split in the wrong place, a run
  # would still come back, but as more runs than there are.
  lengths <- c(sample(rep(1:40, 25L)), 1L, 2L, 7L, 8L, 9L, 1L)
  for (values in list(sample.int(1000000L, length(lengths)), rnorm(length(lengths)))) {
    x <- rep(values, lengths)
    blocks <- written_blocks(bytes <- rws_serialize(x, "compact"))
    expect_identical(blocks$filter[2L], "rle")
    inner <- written_blocks(c(file_header(bytes), bytes[blocks$payload[2L]:length(bytes)]))
    expect_identical(as.double(inner$size[1L]), 4 * length(lengths))
    expect_identical(as.double(inner$size[2L]), length(values) * if (is.integer(x)) 4 else 8)
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a third as many runs as integers fits the block buffers", {
  scope_compression_test(on = "RWS_RLE")
  set.seed(505)
  x <- rep(sample.int(1000000L, 21845L), each = 3L)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "rle"))
  expect_identical(rws_unserialize(bytes), x)
  # One more run still fits in the block, but exceeds the count limit.
  expect_false(has_feature(rws_serialize(c(x, NA_integer_), "compact"), "rle"))
})

test_that("the run sample also admits an unshuffled frame at 80 matches", {
  scope_compression_test()
  plain <- function(x) compact_trials(x)[["plain_trials"]]

  # Distinct low words except in six stretches of the run sample
  # that the usual unshuffled frame probes miss at this block size.
  n <- 16384L
  x <- 1 + seq_len(n) * 2^-52
  starts <- 1L + floor((1:6) * (n - 17L) / 7)
  for (at in starts[1:5])
    x[at + 1:15] <- x[at]
  x[starts[6] + 1:5] <- x[starts[6]]
  expect_identical(plain(x), 0)
  Sys.unsetenv("RWS_RLE")
  expect_identical(plain(x), 1)

  # The same number of matches can come from a single common value.
  # Allow two matches between successive starts, but skip the third.
  sparse <- x
  for (at in starts[2:3])
    sparse[at + 0:15] <- x[starts[1]]
  expect_identical(plain(sparse), 1)
  sparse[starts[4] + 0:15] <- x[starts[1]]
  expect_identical(plain(sparse), 0)

  # Concentrating the changes in just five stretches fails the sample
  # even though more pairs now match.
  clustered <- x
  clustered[starts[1:2] + 16L] <- x[starts[1:2]]
  expect_identical(plain(clustered), 1)
  clustered[starts[3] + 16L] <- x[starts[3]]
  expect_identical(plain(clustered), 0)

  x[starts[1] + 15L] <- 0
  expect_identical(plain(x), 0)
})

test_that("long runs qualify even when most stretches miss their boundaries", {
  scope_envvars(compression_switches)
  set.seed(505)
  # The sample catches one boundary in the integers and none in the doubles.
  for (x in list(rep(1:1024, each = 64L), rep(rnorm(100L), each = 256L))) {
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(bytes, "rle"))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a losing run trial leaves the winning bytes alone", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(505)
  # Repeated measurements from a small pool also repeat far apart.
  # Unshuffled Zstandard can find both kinds of match.
  repeats <- rep(sample(rnorm(3000L), 8192L, TRUE), each = 4L)
  expect_identical(written_blocks(rws_serialize(repeats, "compact"))$method[2L], 1L)

  # The short cycle passes the sample but packs and compresses better
  # without the two inner headers.
  cycle <- rep(rep(c(2L, 4L), each = 4L), 8000L)
  for (x in list(repeats, cycle, rep(1:2, 32768L), rnorm(32768L), numeric(32768L))) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "rle"))
    Sys.setenv(RWS_RLE = 0)
    expect_identical(bytes, rws_serialize(x, "compact"))
    Sys.unsetenv("RWS_RLE")
  }
})

test_that("run values are not tried once the lengths alone lose", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0, RWS_CONTEXTS = 0)
  set.seed(505)
  id <- sample.int(1000000L, 200L)[sample.int(200L, 5000L, TRUE)]
  lengths <- sample(5:20, 5000L, TRUE)
  # The first column says where the runs of the second end, so that takes
  # less than their lengths would.
  frame <- data.frame(id = rep(id, lengths), third = rep(id %/% 3L, lengths))
  trials <- function(x) unname(compact_trials(x)[c("rle_blocks", "rle_skipped")])
  expect_identical(trials(frame), c(1, 1))
  expect_identical(trials(frame$id), c(1, 0))
  expect_identical(rws_unserialize(rws_serialize(frame, "compact")), frame)
})

test_that("contexts keep their sample budget but have to beat the run block", {
  scope_compression_test(on = c("RWS_RLE", "RWS_CONTEXTS"))
  set.seed(505)
  n <- 65536L
  x <- sample.int(16L, n, TRUE)[cumsum(c(TRUE, runif(n - 1L) < 0.1))]
  key <- ifelse(runif(n) < 0.5, sample.int(16L, n, TRUE), x)
  frame <- data.frame(key, x)
  allowance <- function() compact_trials(frame)[["context_allowance"]]

  Sys.setenv(RWS_RLE = 0)
  coded <- rws_serialize(frame, "compact")
  expect_true(has_feature(coded, "contexts"))
  expect_identical(allowance(), 0)

  # Coding x from the noisy key saves less than a byte per 64 rows
  # over the run block, so the faster literal wins.
  Sys.unsetenv("RWS_RLE")
  expect_gt(allowance(), 0)
  # Savings from runs alone do not justify a second context trial.
  expect_identical(compact_trials(frame)[["single_key_trials"]], 0)
  bytes <- rws_serialize(frame, "compact")
  expect_true(has_feature(bytes, "rle"))
  expect_lt(length(coded), length(bytes))
  expect_lt(length(bytes) - length(coded), n / 64)
  Sys.setenv(RWS_CONTEXTS = 0)
  expect_identical(bytes, rws_serialize(frame, "compact"))
  expect_identical(rws_unserialize(bytes), frame)
})

test_that("run blocks require two bounded numeric streams and an exact total", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "rle")
  runs <- function(payload) {
    with_digest(c(header, as.raw(c(2, 0, 0x8c, 12, 48, 0x32, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  block <- function(lengths = c(4L, 3L, 5L), values = 1:3, first = 0, second = 0, extra = raw()) {
    payload <- c(
      as.raw(c(4 * length(lengths), first)), writeBin(lengths, raw()),
      as.raw(c(4 * length(values), second)), writeBin(values, raw()), extra
    )
    runs(payload)
  }
  expect_identical(rws_unserialize(block()), rep(1:3, c(4L, 3L, 5L)))
  expect_error(rws_unserialize(block(c(0L, 7L, 5L))), "invalid run length")
  expect_error(rws_unserialize(block(c(4L, -1L, 9L))), "invalid run length")
  expect_error(rws_unserialize(block(c(4L, 4L, 5L))), "invalid run length")
  expect_error(rws_unserialize(block(c(4L, 2L, 5L))), "incomplete runs")
  expect_error(rws_unserialize(block(1:5, 1:5)), "invalid run lengths")
  expect_error(rws_unserialize(block(values = 1:2)), "invalid run values")
  expect_error(rws_unserialize(block(extra = raw(1))), "invalid run values")
  expect_error(rws_unserialize(block(first = 0x32)), "unknown block filter")
  expect_error(rws_unserialize(block(second = 0x32)), "unknown block filter")

  # Two runs of six integers need eight bytes of values. A constant
  # double has the right size but the wrong element width.
  lengths <- c(as.raw(c(8, 0)), writeBin(c(6L, 6L), raw()))
  double <- as.raw(c(8, 0x40, 0, 0, 0))
  expect_error(rws_unserialize(runs(c(lengths, double))), "invalid run values")
  expect_error(rws_unserialize(runs(c(as.raw(c(7, 0)), raw(7), double))), "invalid run lengths")
})
