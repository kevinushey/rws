test_that("compact separates scattered exceptions beyond the patch limit", {
  # Without a dominant value, bins take less than the integers do with one.
  scope_envvars(compression_switches, RWS_BINS = "0")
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
    trials <- compact_trials(v)
    blocks <- written_blocks(bytes)
    dominant <- blocks$filter == "dominant"
    expect_identical(trials[["dominant_bytes"]], sum(blocks$written[dominant]))
    expect_identical(trials[["dominant_blocks"]], as.double(sum(dominant)))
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
  at <- sample.int(length(x), 1600L)
  # The sign bit alone makes these two values exceptions to +0.
  replacements <- rnorm(length(at))
  replacements[c(1L, 10L)] <- readBin(as.raw(c(rep(0, 7), 128)), "double", 1L, endian = "little")
  for (values in list(NA_real_, replacements)) {
    x[at] <- values
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(bytes, "dominant"))
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))

    # Skip the default double and count. The block after the gaps
    # holds one double for repeated exceptions, otherwise all of them.
    blocks <- written_blocks(bytes)
    first <- blocks$payload[blocks$method == 0x22] + 10L
    inner <- written_blocks(c(file_header(bytes), bytes[first:length(bytes)]))
    expect_true(inner$compressed[1L])
    expect_identical(inner$size[2L], 8 * length(values))
  }
  expect_false(has_feature(rws_serialize(numeric(length(x)), "compact"), "dominant"))
})

test_that("the writer permits at most one exception in three", {
  scope_envvars(compression_switches)
  set.seed(503)
  x <- numeric(32766L)
  # Keep every sampled position at zero so the full count decides.
  sampled <- 1L + floor((0:63 + 0.5) * length(x) / 64)
  positions <- sample(setdiff(seq_along(x), sampled), 10923L)
  x[positions] <- rnorm(length(positions))
  for (over in c(TRUE, FALSE)) {
    if (!over)
      x[positions[1L]] <- 0
    bytes <- rws_serialize(x, "compact")
    expect_identical(has_feature(bytes, "dominant"), !over)
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("group lookup must save 4 KiB over dominant values or runs", {
  scope_envvars(compression_switches)
  Sys.setenv(RWS_MATRIX_ROWS = 0, RWS_RLE = 0, RWS_DOMINANT = 0)
  set.seed(503)
  key <- sample.int(4000L, 32768L, TRUE)
  values <- numeric(4000L)
  values[1:480] <- rnorm(480L)
  inputs <- list(dominant = list(key, values[key]))

  # For runs, let the common value change from one group of keys
  # to the next. Shuffle the labels so the key itself avoids prediction.
  set.seed(505)
  key <- rep(0:15 * 125L, each = 2048L) + sample.int(125L, 32768L, TRUE)
  values <- rep(1:16, each = 125L)
  values[sample.int(2000L, 240L)] <- rnorm(240L)
  inputs$rle <- list(sample.int(2000L)[key], values[key])

  # Each trial alone brings the literal close enough to lookup
  # to keep the reader's key history off.
  switches <- c(dominant = "RWS_DOMINANT", rle = "RWS_RLE")
  for (feature in names(switches)) {
    x <- inputs[[feature]]
    lookup <- rws_serialize(x, "compact")
    expect_true(has_feature(lookup, "predict"))
    switch <- switches[[feature]]
    Sys.unsetenv(switch)
    Sys.setenv(RWS_GROUP_LOOKUP = 0)
    literal <- rws_serialize(x, "compact")
    expect_true(has_feature(literal, feature))
    expect_false(has_feature(literal, "predict"))
    expect_lt(length(lookup), length(literal))
    expect_lt(length(literal) - length(lookup), 4096)
    Sys.unsetenv("RWS_GROUP_LOOKUP")
    expect_identical(rws_serialize(x, "compact"), literal)
    set_compression_switches("0", switch)
  }
})

test_that("context coding has to beat dominant values and dictionary indices", {
  scope_envvars(compression_switches)
  set.seed(503)
  n <- 65536L
  observed <- runif(n) < 0.1
  x <- integer(n)
  x[observed] <- sample.int(1000L, sum(observed), TRUE)
  key <- ifelse(runif(n) < 0.3, observed, runif(n) < 0.1)
  for (v in list(x, paste0("label", x))) {
    frame <- data.frame(key, v, stringsAsFactors = FALSE)
    Sys.setenv(RWS_CONTEXTS = 0)
    literal <- rws_serialize(frame, "compact")
    Sys.unsetenv("RWS_CONTEXTS")
    # Both the key and the sparse column have a dominant value.
    expect_identical(sum(written_blocks(literal)$filter == "dominant"), 2L)
    bytes <- rws_serialize(frame, "compact")
    expect_identical(bytes, literal)
    expect_identical(rws_unserialize(bytes), frame)
  }
})

test_that("the literal competes with a row dictionary on the same terms", {
  scope_envvars(compression_switches)
  set.seed(503)
  x <- matrix(0L, 65536L, 2L)
  x[sample.int(nrow(x), 3000L)] <- 1:3000
  # The sorted dictionary's index is the first column itself.
  bytes <- rws_serialize(x, "compact")
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  literal <- rws_serialize(x, "compact")
  expect_true(has_feature(literal, "dominant"))
  expect_identical(bytes, literal)
  expect_false(has_feature(bytes, "matrix_rows"))
})

test_that("a dominant row index cannot exceed the reader's expansion limit", {
  scope_envvars(compression_switches)
  set.seed(503)
  rows <- numeric(524288L)
  rows[sample.int(65536L, 550L)] <- 1
  # The ordinary index takes the dictionary past 1,024 bytes. Storing
  # just the exceptions would leave too few bytes for this 64 MiB matrix.
  x <- matrix(rows, length(rows), 16L)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "matrix_rows"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("dominant blocks require matching gaps and replacements", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "dominant")
  block <- function(gaps = c(0, 6), count = 2, values = c(100L, -7L), extra = raw(),
                    positions = c(length(gaps), 0), replacements = c(4 * length(values), 0)) {
    # Eight integers, zero by default. Both inner blocks are stored.
    payload <- c(
      raw(4), as.raw(c(count, 0, positions, gaps)),
      as.raw(replacements), writeBin(values, raw()), extra
    )
    with_digest(c(header, as.raw(c(2, 0, 0x8c, 8, 32, 0x12, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_false(written_blocks(block())$compressed[2L])
  expect_identical(rws_unserialize(block()), c(100L, integer(6), -7L))
  expect_identical(rws_unserialize(block(values = 9L)), c(9L, integer(6), 9L))
  expect_error(rws_unserialize(block(count = 0)), "invalid exception count")
  expect_error(rws_unserialize(block(count = 3)), "invalid exception count")
  expect_error(rws_unserialize(block(0)), "invalid exception gaps")
  expect_error(rws_unserialize(block(positions = c(4, 0x30, 16, 0))), "invalid exception gaps")
  expect_error(rws_unserialize(block(c(0, 128))), "unexpected end of input")
  expect_error(rws_unserialize(block(replacements = c(8, 0x40, 32, 0, 0), values = 1L)), "invalid exception values")
  expect_error(rws_unserialize(block(c(0, 7))), "invalid exception position")
  expect_error(rws_unserialize(block(c(0, 6, 0))), "unused exception gaps")
  expect_error(rws_unserialize(block(values = 1:3)), "invalid exception values")
  expect_error(rws_unserialize(block(extra = raw(1))), "invalid exception values")
})
