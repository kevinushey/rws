test_that("a cleaned copy stores scattered replacements across blocks", {
  scope_envvars(compression_switches)
  set.seed(1)
  x <- rnorm(100000L)
  y <- x
  y[sample.int(length(x), 1000L)] <- NA_real_
  attr(x, "label") <- "original"
  attr(y, "label") <- "cleaned"
  value <- list(x, y, x, y)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(value, mode)
    Sys.setenv(RWS_CHANGES = 0)
    before <- rws_serialize(value, mode)
    Sys.unsetenv("RWS_CHANGES")
    expect_lt(length(bytes), length(before))
    expect_lt(length(bytes) - length(rws_serialize(x, mode)), 2500L)
    expect_true(has_feature(bytes, "changes"))
    expect_true(has_feature(bytes, "derived"))
    expect_false(has_feature(before, "changes"))
    expect_identical(written_bytes(value, mode), bytes)
    out <- rws_unserialize(bytes)
    expect_true(same_object(out[[1]], out[[3]]))
    expect_true(same_object(out[[2]], out[[4]]))
    expect_false(same_object(out[[1]], out[[2]]))
    expect_identical(out, value)
  }
  expect_false(has_feature(rws_serialize(value, "fast"), "changes"))
  Sys.setenv(RWS_DERIVED = 0)
  expect_false(has_feature(rws_serialize(value, "compact"), "changes"))
})

change_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  at[bytes[at] == as.raw(11)]
}

test_that("compact needs 38 matches in the sample to try scattered changes", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_CHANGES"))
  set.seed(501)
  x <- rnorm(32768L)
  # The first 27 one-based positions from scatter() for a block of
  # 32,768 elements. All 64 sampled positions are distinct at this size.
  at <- c(
    13355, 28099, 1552, 24560, 25124, 492, 15026, 13193, 16982,
    17479, 28599, 7563, 21105, 30051, 29531, 28076, 24968, 2872,
    32735, 3752, 22833, 22783, 28619, 14390, 9398, 9442, 32381
  )
  for (misses in 26:27) {
    value <- list(x, replace(x, at[seq_len(misses)], NA_real_))
    bytes <- rws_serialize(value, "compact")
    expect_length(change_headers(bytes), 27L - misses)
    expect_identical(has_feature(bytes, "changes"), misses == 26L)
    expect_identical(rws_unserialize(bytes), value)
  }
})

test_that("a newer double key cannot win on its bytes alone", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_CHANGES"))
  set.seed(501)
  n <- 8192L
  x <- sample.int(100000000L, n, TRUE)
  y <- replace(x, sample.int(n, 500L), 42L)
  # The first half of this double vector matches every byte of y.
  # Only the older integer key is eligible.
  doubles <- readBin(writeBin(c(y, integer(n)), raw()), "double", n)
  value <- list(x, doubles, y)
  bytes <- rws_serialize(value, "compact")
  expect_identical(bytes[change_headers(bytes) + 1L], as.raw(2))
  expect_identical(rws_unserialize(bytes), value)
})

test_that("changes use the best compatible key and preserve every bit", {
  scope_envvars(compression_switches)
  set.seed(501)
  nan <- function(byte) readBin(as.raw(c(byte, rep(0, 5), 248, 127)), "double", 1L, endian = "little")
  negative <- readBin(as.raw(c(rep(0, 7), 128)), "double", 1L, endian = "little")
  x <- rnorm(32768L)
  x[1:6] <- c(0, negative, nan(1), NA_real_, nan(2), negative)
  y <- x
  y[1:4] <- c(negative, 0, nan(2), nan(1))
  y[32768L] <- NA_real_
  # The newest key agrees on most rows.
  other <- replace(x, sample.int(length(x), 5000), 42)
  value <- list(x, other, y)
  bytes <- rws_serialize(value, "compact")
  at <- tail(change_headers(bytes), 1L)
  expect_identical(bytes[at + 1L], as.raw(2))
  expect_identical(bytes[at + 2L], as.raw(5))
  out <- rws_unserialize(bytes)
  expect_identical(lapply(out, writeBin, raw()), lapply(value, writeBin, raw()))
  expect_false(has_feature(bytes, "ratios"))
  expect_false(has_feature(bytes, "mapped_keys"))
})

test_that("changed keys are complete before reuse and leave the bounded history", {
  scope_envvars(compression_switches)
  set.seed(501)
  x <- sample.int(10000000L, 65536L, TRUE)
  y <- replace(x, c(1L, 65536L), NA_integer_)
  z <- replace(y, sample.int(length(x), 2000L), sample.int(100000L, 2000L))
  chain <- list(x, y, z)
  bytes <- rws_serialize(chain, "balanced")
  expect_length(change_headers(bytes), 2L)
  expect_identical(bytes[change_headers(bytes) + 1L], as.raw(c(1, 1)))
  expect_identical(rws_unserialize(bytes), chain)
  gap <- lapply(1:32, function(i) integer(1024 + i))
  kept <- rws_serialize(c(list(x), gap[1:15], list(y)), "balanced")
  expect_identical(kept[change_headers(kept) + 1L], as.raw(16))
  # Past the sixteenth, the numbers go on after those of mapped columns.
  kept <- rws_serialize(c(list(x), gap[1:31], list(y)), "balanced")
  expect_identical(kept[change_headers(kept) + 1L], as.raw(64))
  expect_false(has_feature(kept, "mapped_keys"))
  expect_identical(rws_unserialize(kept), c(list(x), gap[1:31], list(y)))
  lost <- rws_serialize(c(list(x), gap, list(y)), "balanced")
  expect_false(has_feature(lost, "changes"))
})

test_that("a losing changes block leaves the stream and its features alone", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_CHANGES"))
  set.seed(501)
  # The key agrees on nearly every row, but the alternating target
  # compresses to less than the gaps alone.
  y <- rep(0:1, 32768L)
  x <- replace(y, sample.int(length(y), 2000L), 42L)
  value <- list(x, y)
  bytes <- rws_serialize(value, "compact")
  Sys.setenv(RWS_CHANGES = 0)
  expect_identical(bytes, rws_serialize(value, "compact"))
  expect_false(has_feature(bytes, "changes"))
  expect_identical(rws_unserialize(bytes), value)
})

test_that("balanced compares estimated gap bytes with the current block", {
  scope_envvars(compression_switches)
  set.seed(501)
  x <- sample.int(2L, 65536L, TRUE)
  y <- replace(x, sample.int(length(x), length(x) / 4), NA_integer_)
  value <- list(x, y)
  balanced <- rws_serialize(value, "balanced")
  compact <- rws_serialize(value, "compact")
  expect_false(has_feature(balanced, "changes"))
  Sys.setenv(RWS_CHANGES = 1)
  expect_identical(rws_serialize(value, "balanced"), balanced)
  expect_true(has_feature(compact, "changes"))
  expect_identical(rws_unserialize(balanced), value)
  expect_identical(rws_unserialize(compact), value)
})

test_that("changes require the advertised method, key, range and exception count", {
  scope_envvars(compression_switches)
  set.seed(501)
  x <- rnorm(4096L)
  y <- replace(x, c(1L, length(x)), NA_real_)
  bytes <- rws_serialize(list(x, integer(length(x)), y), "compact")
  at <- change_headers(bytes)
  expect_length(at, 1L)
  bad <- function(offset, value) {
    bytes[at + offset] <- as.raw(value)
    rws_unserialize(redigest(bytes))
  }
  missing <- set_features(bytes, "changes", value = FALSE)
  expect_error(rws_unserialize(redigest(missing)), "invalid column transform")
  expect_error(bad(1L, 0), "invalid derived column key")
  expect_error(bad(1L, 1), "invalid change key width")
  expect_error(bad(1L, 3), "invalid derived column key")
  expect_error(bad(4L, 1), "invalid derived column offset")
  expect_error(bad(2L, 0), "invalid derived column transform")
  expect_error(bad(3L, 255), "invalid exception count")
})
