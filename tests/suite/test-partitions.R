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
  # A double with the same value cannot supply an integer key or target.
  for (j in 3:6) {
    mixed <- value
    mixed[[j]] <- as.double(mixed[[j]])
    other <- rws_serialize(mixed, "balanced")
    expect_false(has_feature(other, "partitions"))
    expect_identical(rws_unserialize(other), mixed)
  }
  # The single byte before the header is the payload length.
  expect_identical(bytes[at - 1L], as.raw(8L))
  changed <- value
  changed[[6L]][2L] <- NA_integer_
  corrected <- rws_serialize(changed, "balanced")
  expect_true(has_feature(corrected, "partitions"))
  expect_lt(length(bytes), length(corrected))
  expect_identical(rws_unserialize(corrected), changed)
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
  # The writer tolerates up to eight misses among 64 sampled rows.
  for (misses in 8:9) {
    noisy <- value
    rows <- 1L + 128L * (seq_len(misses) - 1L)
    noisy[[6L]][rows] <- -1L
    stream <- rws_serialize(noisy, "balanced")
    expect_identical(has_feature(stream, "partitions"), misses == 8L)
    expect_identical(rws_unserialize(stream), noisy)
  }
  Sys.setenv(RWS_DERIVED = 0)
  expect_false(has_feature(rws_serialize(value, "balanced"), "partitions"))
})

test_that("partitions require at least two nonzero hits in the sample", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_PARTITIONS"))
  skip_if_not(packs_decimals())
  set.seed(553)
  n <- 8192L
  a <- sample.int(n)
  b <- sample.int(n)
  last <- sample.int(n)
  sample_rows <- 1L + (0:63) * (n / 64)
  for (hits in 1:2) {
    target <- replace(last, sample_rows[-seq_len(hits)], 0L)
    x <- list(a + b + target, a, b, target)
    bytes <- rws_serialize(x, "balanced")
    expect_identical(has_feature(bytes, "partitions"), hits == 2L)
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("either partition part can come from a row map", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_ROW_MAPS"), RWS_PARTITIONS = 1)
  skip_if_not(packs_decimals())
  set.seed(392)
  d <- data.frame(id = sample.int(40000L), a = sample.int(40000L))
  sub <- d[d$id <= 20000L, ]
  row.names(sub) <- NULL
  sub$b <- sample.int(nrow(sub))
  last <- sample.int(nrow(sub))
  total <- sub$a + sub$b + last
  for (mapped in 2:3) {
    parts <- if (mapped == 2L) sub[c("id", "b", "a")] else sub
    x <- list(d, total, parts, last)
    bytes <- rws_serialize(x, "compact")
    blocks <- written_blocks(bytes)
    at <- tail(blocks$payload[blocks$filter == "column"], 1L)
    expect_identical(bytes[at], as.raw(14L))
    expect_true(as.integer(bytes[at + mapped]) > 16L)
    expect_true(all(as.integer(bytes[at + (1:3)[-mapped]]) <= 16L))
    expect_true(has_feature(bytes, "mapped_keys"))
    expect_identical(rws_unserialize(bytes), x)
    unmarked <- set_features(bytes, "mapped_keys", value = FALSE)
    expect_error(rws_unserialize(redigest(unmarked)), "invalid partition key")
  }
})

test_that("a missing source can give an exact partition with zero predictions", {
  skip_if_not(packs_decimals())
  scope_compression_test(on = c("RWS_DERIVED", "RWS_PARTITIONS"))
  set.seed(1543)
  n <- 8192L
  a <- sample.int(n)
  b <- sample.int(n)
  last <- sample.int(n)
  total <- a + b + last
  rows <- seq_len(n / 4)
  total[rows] <- NA_integer_
  last[rows] <- 0L
  x <- list(total, a, b, last)
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_feature(bytes, "partitions"))
  blocks <- written_blocks(bytes)
  at <- tail(blocks$payload[blocks$filter == "column"], 1L)
  expect_identical(bytes[at + c(-1, 0)], as.raw(c(8, 14)))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a header-only partition predicts zero for missing and out-of-range counts", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "derived", "partitions")
  m <- .Machine$integer.max
  total <- rep(c(NA_integer_, 5L, 5L, m, -m, m, -m, 9L), 128L)
  a <- rep(c(1L, NA_integer_, 1L, -1L, 1L, 0L, 0L, 2L), 128L)
  b <- rep(c(1L, 1L, NA_integer_, 0L, 0L, 0L, 0L, 4L), 128L)
  vector <- function(x) c(as.raw(0x0c), varints(length(x)), writeBin(x, raw()))
  block <- function(double, bytes = 8L) {
    items <- c(as.raw(c(0x91, 4)), vector(total), vector(a), vector(b), as.raw(c(if (double) 0x8d else 0x8c, 16)))
    prefix <- c(varints(length(items)), as.raw(0), items)
    # The optional ninth byte is only the start of a Zstandard frame.
    payload <- c(as.raw(c(14, 3, 2, 1)), raw(4), as.raw(0x28))[seq_len(bytes)]
    tag <- c(varints(if (double) 128 else 64), as.raw(if (double) 0xf0 else 0xe0))
    with_digest(c(header, prefix, tag, as.raw(bytes), payload, as.raw(c(1, 0, 31))))
  }
  expected <- rep(c(integer(5), m, -m, 3L), 2L)
  expect_identical(rws_unserialize(block(FALSE)), list(total, a, b, expected))
  expect_error(rws_unserialize(block(FALSE, 7L)), "short derived column header")
  expect_error(rws_unserialize(block(FALSE, 9L)), "invalid derived column frame")
  expect_error(rws_unserialize(block(TRUE)), "invalid derived column transform")
})

test_that("a partition must beat a qualifying pair over the whole block", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_PARTITIONS"))
  skip_if_not(packs_decimals())
  set.seed(553)
  n <- 8192L
  last <- sample.int(n)
  a <- sample.int(n)
  total <- a + last
  total[1L] <- total[1L] + 1L
  # The sampled rows are all odd. Subtracting b looks perfect there
  # but misses on every even row, whereas total - a misses only once.
  b <- integer(n)
  b[1L] <- 1L
  b[seq(2L, n, 2L)] <- sample.int(n, n / 2L)
  x <- list(total, a, b, last)
  bytes <- rws_serialize(x, "balanced")
  Sys.setenv(RWS_PARTITIONS = 0)
  before <- rws_serialize(x, "balanced")
  expect_true(has_feature(before, "sums"))
  expect_identical(bytes, before)
  expect_identical(rws_unserialize(bytes), x)
})
