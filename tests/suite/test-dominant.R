test_that("compact separates scattered exceptions beyond the patch limit", {
  scope_envvars(compression_switches)
  set.seed(503)
  x <- rep(pi, 32768L)
  x[sample.int(length(x), 1800L)] <- rnorm(1800L)
  x[1:7] <- c(0, -0, Inf, -Inf, NA_real_, NaN, -NaN)
  y <- rep(-9999L, 65536L)
  y[sample.int(length(y), 3000L)] <- sample.int(10000L, 3000L, TRUE)
  y[c(1L, length(y))] <- c(NA_integer_, -1L)
  for (v in list(x, y)) {
    bytes <- rws_serialize(v, "compact")
    Sys.setenv(RWS_DOMINANT = "0")
    without <- rws_serialize(v, "compact")
    Sys.unsetenv("RWS_DOMINANT")
    expect_lt(length(bytes), length(without))
    expect_true(has_feature(bytes, "dominant"))
    expect_false(has_feature(without, "dominant"))
    stats <- .Call(rws:::r_rws_diagnostics, v)
    expect_identical(stats[["dominant_bytes"]], 0)
    expect_identical(stats[["dominant_blocks"]], 0)
    for (mode in c("fast", "balanced"))
      expect_false(has_feature(rws_serialize(v, mode), "dominant"))
    missing <- set_features(bytes, "dominant", value = FALSE)
    expect_error(rws_unserialize(redigest(missing)), "unknown block filter")
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(v, raw()))
    expect_identical(written_bytes(v, "compact"), bytes)
  }
})

test_that("dominant blocks preserve repeated exceptions and leave constants alone", {
  scope_envvars(compression_switches)
  set.seed(500)
  x <- numeric(32768L)
  x[sample.int(length(x), 1600L)] <- NA_real_
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "dominant"))
  expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
  expect_false(has_feature(rws_serialize(numeric(length(x)), "compact"), "dominant"))
})

test_that("dominant blocks require matching gaps and replacements", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "dominant")
  block <- function(gaps = c(0, 6), count = 2, values = c(100L, -7L), extra = raw()) {
    # Eight integers, zero by default. Both inner blocks are stored.
    payload <- c(
      raw(4), as.raw(c(count, 0, length(gaps), 0, gaps)),
      as.raw(c(4 * length(values), 0)), writeBin(values, raw()), extra
    )
    with_digest(c(header, as.raw(c(2, 0, 0x8c, 8, 32, 0x12, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(block()), c(100L, integer(6), -7L))
  expect_identical(rws_unserialize(block(values = 9L)), c(9L, integer(6), 9L))
  expect_error(rws_unserialize(block(count = 0)), "invalid exception count")
  expect_error(rws_unserialize(block(count = 3)), "invalid exception count")
  expect_error(rws_unserialize(block(0)), "invalid exception gaps")
  expect_error(rws_unserialize(block(c(0, 7))), "invalid exception position")
  expect_error(rws_unserialize(block(c(0, 6, 0))), "unused exception gaps")
  expect_error(rws_unserialize(block(values = 1:3)), "invalid exception values")
  expect_error(rws_unserialize(block(extra = raw(1))), "invalid exception values")
})
