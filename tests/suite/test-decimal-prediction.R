test_that("adjacent prices use their differences in cents", {
  # Without the differences, bins of them take less in compact mode.
  scope_envvars(compression_switches, RWS_BINS = "0")
  if (!packs_decimals())
    return()
  set.seed(549)
  prices <- (100000L + cumsum(sample(-4L:4L, 100000L, replace = TRUE))) / 100
  prices[c(3, 70000)] <- NA_real_
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_DECIMAL_PREDICTION = 0)
    before <- rws_serialize(prices, mode)
    Sys.unsetenv("RWS_DECIMAL_PREDICTION")
    bytes <- rws_serialize(prices, mode)
    expect_lt(length(bytes), length(before))
    expect_true(has_feature(bytes, "decimal_prediction"))
    expect_false(has_feature(before, "decimal_prediction"))
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(prices, raw()))
  }
  expect_false(has_feature(rws_serialize(prices, "fast"), "decimal_prediction"))
})

test_that("decimal differences preserve special bits and decline unsupported blocks", {
  scope_compression_test(on = "RWS_DECIMAL_PREDICTION")
  if (!packs_decimals())
    return()
  set.seed(1549)
  digits <- cumsum(sample(-3L:3L, 8192L, replace = TRUE))
  nan <- readBin(as.raw(c(13, 0, 0, 0, 0, 0, 248, 127)), "double", 1L, endian = "little")
  source("fixtures/values.R", local = TRUE)
  for (special in list(fixture_negative_zero, nan, NA_real_, Inf)) {
    x <- digits / 1e9
    x[c(7L, 4096L)] <- special
    bytes <- rws_serialize(x, "balanced")
    expect_true(has_feature(bytes, "decimal_prediction"))
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
  }
  # A scale of zero, a scaled integer outside the range, the reserved
  # missing code as a regular value, or two distinct special patterns.
  unsupported <- list(
    as.double(digits),
    (digits + 3e9) / 100,
    replace(digits / 100, 11L, -(2^31) / 100),
    # Both terms fit but the zigzag step collides with the missing code.
    replace(digits / 100, 11:12, c(1, -.Machine$integer.max) / 100),
    replace(digits / 100, 1:2, c(NA_real_, nan))
  )
  for (x in unsupported) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "decimal_prediction"))
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
  }
})

test_that("decimal prediction requires a supported exponent and no keys", {
  scope_compression_test(on = "RWS_DECIMAL_PREDICTION")
  if (!packs_decimals())
    return()
  set.seed(549)
  x <- cumsum(sample(-5L:5L, 16384L, replace = TRUE)) / 100
  bytes <- rws_serialize(x, "balanced")
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  expect_identical(bytes[at], as.raw(6L))
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(stats[["adjacent"]], as.double(length(at)))
  expect_identical(stats[["predict_blocks"]], as.double(length(at)))
  expect_identical(stats[["predict_bytes"]], sum(blocks$written[blocks$filter == "predict"]))
  expect_false(has_feature(bytes, "predict"))
  other <- set_features(set_features(bytes, "decimal_prediction", value = FALSE), "predict")
  expect_error(rws_unserialize(redigest(other)), "unknown prediction method")
  bad <- function(offset, value) {
    bytes[at + offset] <- as.raw(value)
    rws_unserialize(redigest(bytes))
  }
  for (offset in 1:3)
    expect_error(bad(offset, 1L), "invalid decimal prediction")
  expect_error(bad(4L, 0L), "invalid decimal prediction")
  expect_error(bad(4L, 10L), "invalid decimal prediction")
  expect_error(bad(16L, 0L), "invalid prediction frame")
})

test_that("unrelated decimals keep their packed blocks", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(49)
  x <- round(runif(65536L, 0, 100), 2)
  for (mode in c("balanced", "compact")) {
    Sys.unsetenv("RWS_DECIMAL_PREDICTION")
    bytes <- rws_serialize(x, mode)
    expect_false(has_feature(bytes, "decimal_prediction"))
    Sys.setenv(RWS_DECIMAL_PREDICTION = 0)
    expect_identical(bytes, rws_serialize(x, mode))
  }
})

test_that("sorted dictionary entries can use decimal prediction", {
  scope_envvars(compression_switches)
  if (!packs_decimals())
    return()
  set.seed(49)
  x <- round(runif(32768L, 0, 100), 2)
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_feature(bytes, "matrix_column"))
  expect_true(has_feature(bytes, "decimal_prediction"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_DECIMAL_PREDICTION = 0)
  expect_lt(length(bytes), length(rws_serialize(x, "balanced")))
})

test_that("decimal prediction needs 4096 elements and 24 small sampled steps", {
  skip_if_not(packs_decimals())
  scope_compression_test(on = "RWS_DECIMAL_PREDICTION")
  set.seed(549)
  cents <- cumsum(sample.int(7L, 8192L, replace = TRUE))
  check <- function(x, expected) {
    bytes <- rws_serialize(x, "balanced")
    expect_identical(has_feature(bytes, "decimal_prediction"), expected)
    expect_identical(rws_unserialize(bytes), x)
  }
  check(cents[1:4095] / 100, FALSE)
  check(cents[1:4096] / 100, TRUE)

  # The increasing series passes every comparison. Copy the distant
  # value over the neighbour on all but the chosen number of rows.
  for (hits in 23:24) {
    x <- cents
    at <- 128L * (seq_len(64L - hits) - 1L)
    x[at + 2L] <- cents[at + 1L + length(cents) %/% 3L]
    check(x / 100, hits == 24L)
  }
})

test_that("only compact accepts a decimal win below one sixteenth", {
  skip_if_not(packs_decimals())
  scope_compression_test(on = "RWS_DECIMAL_PREDICTION")
  set.seed(458)
  # Wrapping the walk limits the range of ordinary packing while
  # leaving enough adjacent steps small for prediction to win narrowly.
  x <- (cumsum(sample(-511L:511L, 8192L, TRUE)) %% (511L * 9L)) / 100
  balanced <- rws_serialize(x, "balanced")
  compact <- rws_serialize(x, "compact")
  Sys.setenv(RWS_DECIMAL_PREDICTION = 0)
  expect_identical(balanced, rws_serialize(x, "balanced"))
  expect_false(has_feature(balanced, "decimal_prediction"))
  expect_true(has_feature(compact, "decimal_prediction"))
  before <- rws_serialize(x, "compact")
  expect_identical(length(before), length(balanced))
  expect_lt(length(compact), length(before))
  expect_true(length(compact) * 16L > length(before) * 15L)
  expect_identical(rws_unserialize(balanced), x)
  expect_identical(rws_unserialize(compact), x)
})
