test_that("short decimals at different magnitudes keep their exact bits", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test()
  set.seed(204)
  x <- signif(rlnorm(32768L, 0, 4), 3)
  y <- signif(rnorm(32768L) * 10^runif(32768L, -8, 8), 4)
  payload <- readBin(as.raw(c(1, 2, 3, 4, 5, 6, 248, 127)), "double", 1)
  y[1:13] <- c(NA_real_, Inf, -Inf, -0, payload, pi, 0, 1e-22, 1e22, 1e-23, 1e100, 1e-200, -1e200)
  for (value in list(x, y, c(x, y, x[1:1025]), 10^sample(-22:22, 32768L, TRUE))) {
    Sys.setenv(RWS_SCALES = 0)
    before <- rws_serialize(value, "compact")
    Sys.unsetenv("RWS_SCALES")
    bytes <- rws_serialize(value, "compact")
    expect_lt(length(bytes), length(before))
    expect_true(has_feature(bytes, "scales"))
    expect_true(any(written_blocks(bytes)$method == 0x02))
    expect_true(identical(writeBin(rws_unserialize(bytes), raw()), writeBin(value, raw())))
    expect_true(identical(written_bytes(value, "compact"), bytes))
    bytes <- set_features(bytes, "scales", value = FALSE)
    expect_error(rws_unserialize(redigest(bytes)), "unknown block filter")
  }
})

test_that("the scale trial respects the mode and falls back without changing the stream", {
  scope_compression_test()
  set.seed(204)
  x <- signif(rlnorm(32768L, 0, 4), 3)
  # Each sampled value is a short decimal and all 384 exceptions
  # fit. A complete scale trial still loses to plain compression.
  repeated <- rep(c(1e20, 2e20, 3e20, 4e20, rep(pi, 12)), 32)
  for (value in list(runif(32768L), sample.int(10000L, 32768L, TRUE) / 100, repeated)) {
    Sys.setenv(RWS_SCALES = 0)
    before <- rws_serialize(value, "compact")
    Sys.setenv(RWS_SCALES = 1)
    expect_true(identical(rws_serialize(value, "compact"), before))
  }
  Sys.unsetenv("RWS_SCALES")
  before <- rws_serialize(x, TRUE)
  fast <- rws_serialize(x, "fast")
  Sys.setenv(RWS_SCALES = 1)
  expect_true(identical(rws_serialize(x, "fast"), fast))
  if (packs_decimals()) {
    bytes <- rws_serialize(x, TRUE)
    expect_lt(length(bytes), length(before))
    blocks <- written_blocks(bytes)
    scales <- blocks$method == 0x02
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_identical(stats[["repacked_blocks"]], as.double(sum(scales)))
    expect_identical(stats[["repacked_bytes"]], sum(blocks$written[scales]))
  }
})

test_that("a block with a scale per double must describe every value and exception", {
  header <- file_header(rws_serialize(0.5, TRUE))
  header <- set_features(header, "scales")
  plain <- rws_serialize(0.5, FALSE)
  tag <- plain[length(file_header(plain)) + 1L]
  block <- function(
    first = 22, bits = 1, code = 1, base = 5L, exceptions = numeric(),
    count = 8, truncate = FALSE
  ) {
    offsets <- if (bits > 0) code else NULL
    frame <- zstd_frame(as.raw(c(offsets, first, rep(22, count - 1))))
    payload <- c(
      writeBin(base, raw()), as.raw(c(bits, length(exceptions), 0)),
      writeBin(exceptions, raw()), frame
    )
    if (truncate)
      payload <- payload[1:6]
    with_digest(c(
      header, as.raw(c(2, 0)), tag, as.raw(c(count, 8 * count, 0x02, length(payload))),
      payload, as.raw(c(1, 0, 31))
    ))
  }
  if (!packs_decimals()) {
    expect_error(rws_unserialize(block()), "cannot be read exactly")
  } else {
    expect_identical(rws_unserialize(block()), c(6, rep(5, 7)))
    expect_identical(rws_unserialize(block(bits = 0)), rep(5, 8))
    expect_error(rws_unserialize(block(bits = 0, count = 7)), "invalid scale parameters")
    expect_error(rws_unserialize(block(truncate = TRUE)), "invalid scale header")
    expect_identical(rws_unserialize(block(45, code = 0, exceptions = pi)), c(pi, rep(5, 7)))
    expect_error(rws_unserialize(block(bits = 33)), "invalid scale parameters")
    expect_error(rws_unserialize(block(bits = 2)), "invalid scale stream")
    expect_error(rws_unserialize(block(46)), "invalid scaled decimal")
    expect_error(rws_unserialize(block(base = .Machine$integer.max)), "invalid scaled decimal")
    expect_error(rws_unserialize(block(45, code = 0)), "invalid scale exception")
    expect_error(rws_unserialize(block(45, exceptions = pi)), "invalid scale exception")
    expect_error(rws_unserialize(block(exceptions = pi)), "invalid scale exception count")
  }
})

test_that("the smallest signed digit needs no exceptions at any scale", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test()
  set.seed(204)
  x <- -2^31 * 10^sample(-22:22, 32768L, TRUE)
  Sys.setenv(RWS_SCALES = 1)
  bytes <- rws_serialize(x, TRUE)
  blocks <- written_blocks(bytes)
  expect_identical(blocks$method[2], 0x02L)
  expect_identical(bytes[blocks$payload[2] + 4:6], raw(3))
  expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
})

test_that("scale sampling and exception limits are inclusive", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test()
  set.seed(204)
  x <- signif(rlnorm(32768L, 0, 4), 3)
  # A sample takes the first value of every 1,024. Miss three of
  # them and 1,021 unsampled values, then exceed each limit alone.
  at <- c(1L, 1025L, 2049L, 2:1022)
  y <- replace(x, at, runif(1024L))
  Sys.setenv(RWS_SCALES = 1)
  bytes <- rws_serialize(y, "compact")
  blocks <- written_blocks(bytes)
  expect_identical(blocks$method[2], 0x02L)
  expect_identical(bytes[blocks$payload[2] + 5:6], as.raw(c(0, 4)))
  expect_true(identical(writeBin(y, raw()), writeBin(rws_unserialize(bytes), raw())))

  for (value in list(replace(y, 1023, pi), replace(y, c(1022, 3073), c(x[1022], pi)))) {
    Sys.setenv(RWS_SCALES = 0)
    before <- rws_serialize(value, "compact")
    Sys.setenv(RWS_SCALES = 1)
    expect_true(identical(rws_serialize(value, "compact"), before))
  }
})

test_that("a block of at most two bits for each double is not tried for scales", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test(RWS_SCALES = 1)
  set.seed(1)
  # Mostly zeros, which have any scale, and a trial would lose either way.
  n <- 32768L
  for (share in c(0.1, 0.01)) {
    x <- ifelse(runif(n) < share, runif(n), 0)
    bytes <- rws_serialize(x, "compact")
    expect_identical(written_blocks(bytes)$written[2] > n / 4, share == 0.1)
    expect_identical(compact_trials(x)[["scale_trials"]], if (share == 0.1) 1 else 0)
    expect_false(has_feature(bytes, "scales"))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("digit offsets span the full unsigned 32-bit range", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test()
  set.seed(204)
  x <- 10^sample(-22:22, 32768L, TRUE)
  x[1:2] <- c(-2^31, 2^31 - 1)
  Sys.setenv(RWS_SCALES = 1)
  bytes <- rws_serialize(x, TRUE)
  blocks <- written_blocks(bytes)
  expect_identical(blocks$method[2], 0x02L)
  expect_identical(bytes[blocks$payload[2] + 4], as.raw(32))
  expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
})

test_that("costing repeated decimals preserves the choice between blocks and a dictionary", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_envvars(compression_switches)
  set.seed(494)
  for (k in c(5000L, 90000L)) {
    # The same decimal and exception codes recur in different blocks.
    x <- signif(rlnorm(k, 0, 4), 4)[sample.int(k, 200000L, TRUE)]
    x[c(2:7, 32770:32775)] <- rep(c(Inf, NA_real_, -0, 0, NaN, pi), 2)
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    literal <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_MATRIX_ROWS")
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(literal, "scales"))
    if (k == 5000L) {
      expect_true(has_feature(bytes, "matrix_column"))
      expect_lt(length(bytes), length(literal))
    } else {
      expect_true(identical(bytes, literal))
      # The losing dictionary priced all blocks. Count one conversion
      # per bit pattern, even for exceptions. unique() merges 0 and -0.
      conversions <- compact_trials(x)[["decimal_conversions"]]
      expect_identical(conversions, length(unique(x)) + 1)
    }
    expect_true(identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw())))
  }
})

test_that("the scale sample reuses a repeated exception before rejecting a block", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test(c("RWS_MATRIX_ROWS", "RWS_SCALES"))
  set.seed(494)
  x <- runif(5000L)[sample.int(5000L, 32768L, TRUE)]
  # The first four samples miss, so only the sample makes conversions.
  x[1L + (0:3) * 1024L] <- pi
  expect_identical(compact_trials(x)[["decimal_conversions"]], 1)
})

test_that("a block with too many exceptions is given up on after a part of it", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test(c("RWS_MATRIX_ROWS", "RWS_SCALES"))
  set.seed(831)
  # Each value comes back four times, so pricing the block for a dictionary
  # counts the conversions. An eighth of the values have no short decimal,
  # four times what a block may have, but the first sample misses none.
  n <- 32768L
  distinct <- signif(rlnorm(n / 4, 0, 4), 3)
  distinct[seq_len(n / 32)] <- runif(n / 32)
  x <- sample(rep(distinct, 4))
  x[1L + (0:31) * 1024L] <- 2.5
  conversions <- compact_trials(x)[["decimal_conversions"]]
  expect_gt(conversions, 1) # the sample alone needs one
  expect_lt(conversions, length(distinct) / 4)
})

test_that("exceptions just under the limit are found wherever they are", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  scope_compression_test(RWS_SCALES = 1)
  set.seed(831)
  n <- 32768L
  x <- signif(rlnorm(n, 0, 4), 3)
  sampled <- 1L + (0:31) * 1024L
  places <- list(
    spread = sample(setdiff(seq_len(n), sampled), 1000L),
    first = setdiff(seq_len(1010L), sampled)[1:1000],
    last = n - 999:0,
    every_32nd = seq(2L, n, 32L)[1:1000]
  )
  for (at in places) {
    y <- replace(x, at, runif(1000L))
    bytes <- rws_serialize(y, "compact")
    blocks <- written_blocks(bytes)
    expect_identical(blocks$method[2], 0x02L)
    expect_identical(bytes[blocks$payload[2] + 5:6], as.raw(c(0xe8, 0x03)))
    expect_true(identical(writeBin(y, raw()), writeBin(rws_unserialize(bytes), raw())))
  }
})
