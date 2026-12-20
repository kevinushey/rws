dfor_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  at[bytes[at] == as.raw(14)]
}

test_that("interleaved devices take one byte per reading and one minimum per device", {
  scope_envvars(compression_switches)
  set.seed(502)
  id <- sample.int(256L, 65536L, TRUE)
  offsets <- sample.int(1000000000L, 256L, TRUE)
  y <- offsets[id] + sample.int(256L, length(id), TRUE) - 1L
  x <- data.frame(id, y)
  bytes <- rws_serialize(x, "compact")
  expect_true(identical(written_bytes(x, "compact"), bytes))
  Sys.setenv(RWS_DFOR = 0)
  before <- rws_serialize(x, "compact")
  expect_lt(length(bytes), length(before))
  expect_lt(length(bytes) - length(rws_serialize(data.frame(id), "compact")), length(id) + 4L * 256L + 64L)
  expect_true(has_feature(bytes, "columns"))
  expect_true(has_feature(bytes, "dfor"))
  at <- dfor_headers(bytes)
  expect_length(at, 1L)
  expect_identical(bytes[at + 1:3], as.raw(c(1, 8, 0)))
  minima <- as.integer(tapply(y, id, min))
  expect_identical(readBin(bytes[at + 7L + 1:1024], integer(), 256L), minima)
  expect_identical(bytes[at + 1031L + seq_along(y)], as.raw(y - minima[id]))
  expect_identical(rws_unserialize(bytes), x)
  Sys.unsetenv("RWS_DFOR")
  expect_false(has_feature(rws_serialize(x, "balanced"), "dfor"))
  expect_false(has_feature(rws_serialize(x, "fast"), "dfor"))
  Sys.setenv(RWS_GROUP = 1)
  expect_true(has_feature(rws_serialize(x, "balanced"), "dfor"))
  expect_identical(.Call(rws:::r_rws_diagnostics, x)[["grouped"]], 1)
})

test_that("group minima preserve integer limits, missing keys and missing readings across blocks", {
  scope_envvars(compression_switches)
  set.seed(502)
  n <- 100003L
  id <- sample.int(256L, n, TRUE)
  id[1:4] <- 1:4
  base <- sample.int(1000000000L, 256L)
  base[1:2] <- c(-2147483647L, 2147483393L)
  y <- base[id] + sample(0:254, n, TRUE)
  y[c(1, 2, 4)] <- c(-2147483647L, 2147483647L, NA_integer_)
  y[id == 3L] <- NA_integer_
  id[id == 1L] <- NA_integer_
  x <- list(id, sample(id), y)
  bytes <- rws_serialize(x, "compact")
  at <- dfor_headers(bytes)
  expect_length(at, 2L)
  expect_identical(bytes[at + 1L], as.raw(c(2, 2)))
  expect_identical(bytes[at + 3L], as.raw(c(1, 1)))
  expect_identical(readBin(bytes[at[2] + 4:7], integer()), 65536L)
  expect_identical(rws_unserialize(bytes), x)
})

test_that("group minima stop at the group limit and leave losing trials alone", {
  scope_compression_test(c("RWS_GROUP", "RWS_DFOR"))
  set.seed(502)
  check <- function(x, wins) {
    Sys.unsetenv("RWS_DFOR")
    bytes <- rws_serialize(x, "compact")
    Sys.setenv(RWS_DFOR = 0)
    before <- rws_serialize(x, "compact")
    expect_identical(has_feature(bytes, "dfor"), wins)
    if (wins)
      expect_lt(length(bytes), length(before))
    else
      expect_true(identical(bytes, before))
    expect_identical(rws_unserialize(bytes), x)
  }
  for (groups in 4096:4097) {
    key <- sample(rep(seq_len(groups), length.out = 65536L))
    y <- sample.int(1000000000L, groups)[key] + sample.int(256L, length(key), TRUE)
    check(list(key, y), groups == 4096L)
  }
  key <- sample.int(64L, 8192L, TRUE)
  y <- sample.int(1000000000L, 64L)[key]
  check(list(key, y), TRUE) # zero bits per reading
  check(list(sample(key), y), FALSE)
  # One group's full span needs 32 bits, even with no missing readings.
  y[which(key == 1L)[1:2]] <- c(-2147483647L, 2147483647L)
  check(list(key, y), FALSE)
  # Saving two bits per value cannot pay for four bytes per group.
  key <- sample(rep(1:1024, 8L))
  y <- sample(0:767, 1024L, TRUE)[key] + sample(0:255, length(key), TRUE)
  check(list(key, y), FALSE)
})

test_that("group minima require a valid key, one minimum per group and offsets in range", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "columns", "dfor")
  key <- rep(c(7L, NA_integer_, -1L, 7L), 256L)
  items <- c(as.raw(c(0x91, 2, 0x0c)), varints(length(key)), writeBin(key, raw()), as.raw(c(0x8c, 16)))
  prefix <- c(varints(length(items)), as.raw(0), items)
  block <- function(minima = c(-5L, 42L, 9L), slot = 1, bits = 2, missing = 1, start = 0L) {
    # Codes 0, 1, 3 (NA), 2 in row order. The minima are in signed key order.
    payload <- c(as.raw(c(14, slot, bits, missing)), writeBin(c(start, minima), raw()), rep(as.raw(0xb4), 4))
    with_digest(c(header, prefix, as.raw(c(64, 0xe0)), varints(length(payload)), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(block()), list(key, rep(c(9L, -4L, NA_integer_, 11L), 4L)))
  unmarked <- set_features(block(), "dfor", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid group minima header")
  expect_error(rws_unserialize(block(slot = 0)), "invalid column keys")
  expect_error(rws_unserialize(block(start = 1024L)), "unavailable column key")
  expect_error(rws_unserialize(block(bits = 32)), "invalid group minima packing")
  expect_error(rws_unserialize(block(missing = 2)), "invalid group minima packing")
  expect_error(rws_unserialize(block(1:2)), "missing group minimum")
  expect_error(rws_unserialize(block(1:4)), "unused group minima")
  expect_error(rws_unserialize(block(c(1L, NA_integer_, 2L))), "invalid group minimum")
  expect_error(rws_unserialize(block(c(1L, 2L, 2147483647L))), "outside integer range")
})
