test_that("a total and two recent parts predict the last count across blocks", {
  scope_envvars(compression_switches)
  if (!packs_decimals())
    return()
  set.seed(553)
  counts <- function() sample.int(200L, 150000L, replace = TRUE) - 100L
  a <- counts()
  b <- counts()
  last <- counts()
  total <- a + b + last
  # An unrelated column between the total and the two parts, a missing
  # value in each position and errors outside the evenly spaced sample.
  total[2:3] <- c(NA_integer_, .Machine$integer.max)
  a[3:4] <- c(-.Machine$integer.max, NA_integer_)
  b[5] <- NA_integer_
  last[6:7] <- c(NA_integer_, -101L)
  x <- list(total, counts(), a, b, last, a, last)
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_PARTITIONS = 0)
    before <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_PARTITIONS")
    if (mode == "compact") {
      expect_identical(rws_serialize(x, mode), before)
      Sys.setenv(RWS_PARTITIONS = 1)
    }
    bytes <- rws_serialize(x, mode)
    expect_lt(length(bytes), length(before) - 100000L)
    expect_true(has_feature(bytes, "partitions"))
    expect_true(has_feature(bytes, "derived"))
    expect_false(has_feature(before, "partitions"))
    out <- rws_unserialize(bytes)
    expect_identical(out, x)
    expect_true(same_object(out[[3]], out[[6]]))
    expect_true(same_object(out[[5]], out[[7]]))
  }
  expect_false(has_feature(rws_serialize(x, "fast"), "partitions"))
})

test_that("a partition needs nonzero hits and three integer keys", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_PARTITIONS"))
  set.seed(386)
  n <- 8192L
  sparse <- function() {
    x <- integer(n)
    x[sample(seq(2L, n, 2L), 400L)] <- sample.int(10L, 400L, replace = TRUE)
    x
  }
  x <- replicate(4, sparse(), simplify = FALSE)
  bytes <- rws_serialize(x, "balanced")
  expect_false(has_feature(bytes, "partitions"))
  expect_identical(rws_unserialize(bytes), x)

  if (!packs_decimals())
    return()
  a <- sample.int(n)
  b <- sample.int(n)
  last <- sample.int(n)
  value <- list(sample.int(1024L), runif(n), a + b + last, a, b, last)
  bytes <- rws_serialize(value, "balanced")
  expect_true(has_feature(bytes, "partitions"))
  expect_identical(rws_unserialize(bytes), value)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  at <- at[bytes[at] == as.raw(14)]
  expect_length(at, 1L)
  missing <- set_features(bytes, "partitions", value = FALSE)
  expect_error(rws_unserialize(redigest(missing)), "invalid column transform")
  bad <- function(offset, id) {
    bytes[at + offset] <- as.raw(id)
    rws_unserialize(redigest(bytes))
  }
  for (offset in 1:3) {
    expect_error(bad(offset, 0), "invalid .*key")
    expect_error(bad(offset, 4), "invalid partition key")
    expect_error(bad(offset, 5), "invalid derived column offset")
  }
  expect_error(bad(4L, 1), "invalid derived column offset")
  Sys.setenv(RWS_DERIVED = 0)
  expect_false(has_feature(rws_serialize(value, "balanced"), "partitions"))
})
