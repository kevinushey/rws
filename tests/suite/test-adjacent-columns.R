test_that("short integer columns share a predictor while keeping their original objects", {
  scope_compression_test("RWS_RECORDS")
  set.seed(552)
  column <- sample.int(10^6, 281L)
  x <- lapply(seq_len(550L), function(i) {
    column <<- column + sample(-2:4, length(column), TRUE)
    column
  })
  x <- structure(
    x,
    class = "data.frame",
    row.names = seq_along(column),
    names = paste0("day", seq_along(x))
  )
  # Cross both ends of the signed range, the NA bit pattern, and shared
  # references inside and after the table.
  x[[101L]][1:4] <- c(-2147483647L, 2147483647L, NA_integer_, 0L)
  x[[102L]][1:4] <- c(2147483647L, -2147483647L, 0L, NA_integer_)
  attr(x[[101L]], "units") <- "people"
  x[[301L]] <- x[[101L]]
  object <- list(x, x[[101L]], x[[401L]])
  plain <- rws_serialize(object, "compact")
  Sys.unsetenv("RWS_ADJACENT")
  bytes <- rws_serialize(object, "compact")
  expect_lt(length(bytes), length(plain) * 0.9)
  expect_true(has_feature(bytes, "adjacent"))
  expect_identical(bytes, written_bytes(object, "compact"))
  out <- rws_unserialize(bytes)
  expect_identical(out, object)
  expect_true(same_object(out[[1L]][[101L]], out[[1L]][[301L]]))
  expect_true(same_object(out[[1L]][[101L]], out[[2L]]))
  expect_true(same_object(out[[1L]][[401L]], out[[3L]]))
})

test_that("adjacent columns require compact record trials and a promising run", {
  source("fixtures/values.R", local = TRUE)
  scope_envvars(compression_switches, RWS_ADJACENT = 1)
  x <- fixture_adjacent()
  for (mode in c("none", "fast", "balanced"))
    expect_false(has_feature(rws_serialize(x, mode), "adjacent"))
  Sys.setenv(RWS_RECORDS = 0)
  expect_false(has_feature(rws_serialize(x, "compact"), "adjacent"))
  Sys.unsetenv("RWS_RECORDS")

  set.seed(552)
  unrelated <- as.data.frame(lapply(1:400, function(i) sample.int(10^6, 289L)), optional = TRUE)
  long <- lapply(x, rep, length.out = 1024L)
  uneven <- mixed <- x
  uneven[[41L]] <- integer(100L)
  mixed[[41L]] <- logical(length(x[[41L]]))
  # The first 16 payloads stay in the byte stream. Small ones isolate
  # the minimum count of 16 mapped columns from the density test.
  prefix <- lapply(1:16, function(i) integer(1L))
  expect_true(has_feature(rws_serialize(c(prefix, x[1:16]), "compact"), "adjacent"))
  # With the same mapped columns, a full prefix of independent copies
  # lets the ordinary frame reuse the bytes of the first 16 columns.
  expect_true(has_feature(rws_serialize(c(prefix, x[1:17]), "compact"), "adjacent"))
  copies <- c(lapply(x[1:16], function(v) v[]), x[1:17])
  # Of 16 adjacent pairs, allow exactly half to change by at least 1,000.
  sampled <- function(small) {
    a <- 65536L + fixture_keys(83L)
    columns <- lapply(0:16, function(i) a + (a %% 11L) * i + 1000L * max(0L, i - small))
    c(prefix, columns)
  }
  expect_true(has_feature(rws_serialize(sampled(8L), "compact"), "adjacent"))
  for (control in list(unrelated, long, c(prefix, x[1:15]), copies, sampled(7L), uneven, mixed)) {
    before <- rws_serialize(control, "compact")
    expect_false(has_feature(before, "adjacent"))
    Sys.setenv(RWS_ADJACENT = 0)
    expect_identical(rws_serialize(control, "compact"), before)
    expect_identical(rws_unserialize(before), control)
    Sys.unsetenv("RWS_ADJACENT")
  }
})

test_that("a narrower range can favor grouped literals over differences", {
  scope_envvars(compression_switches)
  set.seed(552)
  x <- lapply(1:160, function(i) 65536L + sample.int(7L, 80L, TRUE))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "records"))
  expect_false(has_feature(bytes, "adjacent"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_ADJACENT = 0)
  expect_lt(length(bytes), length(rws_serialize(x, "compact")))
})

test_that("a losing adjacent trial leaves no requirement on the reader", {
  scope_envvars(compression_switches)
  x <- lapply(1:200, function(i) integer(96L))
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "adjacent"))
  Sys.setenv(RWS_ADJACENT = 0)
  expect_identical(rws_serialize(x, "compact"), bytes)
})

test_that("the sample visits other rows when one row changes rapidly", {
  scope_envvars(compression_switches)
  set.seed(552)
  column <- sample.int(10^6, 37L)
  x <- lapply(1:300, function(i) {
    column <<- column + c(1000L, sample(-2:4, 36L, TRUE))
    column
  })
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "adjacent"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("mapped integer columns must occupy at least half the block", {
  source("fixtures/values.R", local = TRUE)
  scope_envvars(compression_switches)
  # Pad the first 16 unmapped payloads so the mapped columns occupy
  # exactly half the block, then add a single byte.
  prefix <- lapply(1:16, function(i) integer(81L))
  columns <- fixture_adjacent()[1:16]
  encode <- function(n) rws_serialize(c(prefix, columns, list(raw(n))), "compact")
  mapped <- 4L * sum(lengths(columns))
  pad <- 2L * mapped - written_blocks(encode(0L))$size
  expect_true(has_feature(encode(pad), "adjacent"))
  expect_false(has_feature(encode(pad + 1L), "adjacent"))
})
