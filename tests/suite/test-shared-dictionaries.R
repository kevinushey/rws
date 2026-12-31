test_that("independent draws from one price list share the observed values", {
  scope_envvars(compression_switches)
  set.seed(1)
  prices <- runif(20000)
  x <- replicate(3, sample(prices, 100000, replace = TRUE), simplify = FALSE)
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_SHARED_DICTIONARIES = 0)
    independent <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_SHARED_DICTIONARIES")
    bytes <- rws_serialize(x, mode)
    expect_lt(length(bytes), 0.9 * length(independent))
    expect_true(has_feature(bytes, "shared_dictionaries"))
    expect_identical(written_bytes(x, mode), bytes)
    expect_identical(rws_unserialize(bytes), x)
    expect_false(has_feature(independent, "shared_dictionaries"))
    expect_error(rws_unserialize(redigest(set_features(bytes, "shared_dictionaries", value = FALSE))),
                 "invalid matrix row counts")
  }
})

test_that("a shared dictionary distinguishes bit patterns and belongs to no one vector", {
  scope_envvars(compression_switches)
  set.seed(506)
  nan <- function(low) readBin(as.raw(c(low, rep(0, 5), 248, 127)), "double", 1L)
  for (values in list(c(0, NA_real_, nan(1), Inf, -Inf, rnorm(4091)), c(NA_integer_, sample.int(2^30, 4095)))) {
    a <- sample(rep(values, 6))
    b <- sample(rep(values, 5))
    # New bit patterns just beyond a power of two, then a vector
    # that needs only the original values again.
    extra <- if (is.double(values)) c(-1 / Inf, nan(2)) else -1L
    extended <- sample(c(b, extra))
    attr(a, "unit") <- "first"
    attr(b, "unit") <- "second"
    for (x in list(list(a, b), list(a, extended), list(a, extended, b))) {
      bytes <- rws_serialize(x, "compact")
      expect_true(has_feature(bytes, "shared_dictionaries"))
      out <- rws_unserialize(bytes)
      expect_identical(out, x)
      expect_false(same_object(out[[1]], out[[2]]))
      for (i in seq_along(x))
        expect_identical(writeBin(as.vector(out[[i]]), raw()), writeBin(as.vector(x[[i]]), raw()))
    }
  }
})

test_that("integers and doubles share slots and a local extension leaves them in place", {
  scope_envvars(compression_switches)
  set.seed(3506)
  doubles <- function() sample(rep(rnorm(4096), 4))
  integers <- function() sample(rep(sample.int(2^30, 4096), 4))
  a <- doubles()
  b <- integers()
  e <- doubles()
  # Fill slots 0 through 3. Extend slot 0, then replace it with e.
  # Slot 1 must still hold b, and the next use of e must name slot 0.
  x <- list(a, b, doubles(), integers(), sample(replace(a, 1L, -1 / Inf)), e, sample(b), sample(e))
  bytes <- rws_serialize(x)
  marker <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(length(a), 1, 0)))
  at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE) + length(marker)
  expect_identical(bytes[at], as.raw(c(0, 1, 0)))
  expect_identical(bytes[at + 1L], as.raw(c(1, 0, 0)))
  out <- rws_unserialize(bytes)
  for (i in seq_along(x))
    expect_identical(writeBin(out[[i]], raw()), writeBin(x[[i]], raw()))
})

test_that("more sampled matches win, then the smaller dictionary", {
  scope_envvars(compression_switches)
  set.seed(6506)
  # After sorting, the negative values come first. The 32 samples split
  # exactly 8/24, 16/16 and 24/8 between the two dictionaries.
  a <- -runif(8192)
  b <- runif(4096)
  draw <- function(x) sample(rep(x, 4))
  mix <- function(n) draw(c(a[seq_len(n)], b[seq_len(4096 - n)]))
  x <- list(draw(a), draw(b), mix(1024), mix(2048), mix(3072))
  bytes <- rws_serialize(x)
  marker <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(length(x[[3]]), 1, 0)))
  at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE) + length(marker)
  expect_identical(bytes[at], as.raw(c(1, 1, 0)))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a subset with the same code width remaps its index without adding values", {
  scope_envvars(compression_switches)
  set.seed(4506)
  values <- sort(rnorm(4096))
  # Removing the middle 1,024 values leaves 12-bit codes, but changes
  # every code above the gap.
  subset <- values[-(1537:2560)]
  x <- list(sample(rep(values, 4)), sample(rep(subset, 4)))
  bytes <- rws_serialize(x)
  expect_true(has_feature(bytes, "shared_dictionaries"))
  marker <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(length(x[[2]]), 1, 0)))
  at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE) + length(marker)
  expect_identical(bytes[at + 1L], as.raw(0))
  out <- rws_unserialize(bytes)
  expect_identical(writeBin(out[[2]], raw()), writeBin(x[[2]], raw()))
})

test_that("a dictionary can be evicted or lose to a narrower index", {
  scope_envvars(compression_switches)
  set.seed(1506)
  values <- rnorm(8192)
  first <- sample(rep(values, 4))
  next_draw <- function() sample(rep(values, 4))
  other <- function() sample(rep(rnorm(8192), 4))
  intervening <- replicate(4, other(), simplify = FALSE)

  # Even a subset can cost more if all its codes grow by two bits.
  subset <- sample(rep(values[seq(1, 8192, 4)], 64))
  for (x in list(list(first, subset), c(list(first), intervening, list(next_draw())))) {
    Sys.setenv(RWS_SHARED_DICTIONARIES = 0)
    independent <- rws_serialize(x)
    Sys.unsetenv("RWS_SHARED_DICTIONARIES")
    expect_true(has_feature(independent, "matrix_column"))
    expect_identical(rws_serialize(x), independent)
  }
})

test_that("a dictionary of exactly 512 KiB takes a slot, a larger one does not", {
  scope_envvars(compression_switches)
  set.seed(2506)
  for (n in 65536:65537) {
    values <- rnorm(n)
    x <- list(sample(rep(values, 3)), sample(rep(values, 3)))
    bytes <- rws_serialize(x)
    expect_true(has_feature(bytes, "matrix_column"))
    expect_identical(has_feature(bytes, "shared_dictionaries"), n == 65536L)
    expect_identical(rws_unserialize(bytes), x)

    # Make the reader keep slots in both cases. The next dictionary
    # takes slot one after 512 KiB, slot zero after anything larger.
    y <- sample(rep(rnorm(4096), 4))
    more <- list(x[[1]], y, sample(y))
    bytes <- rws_serialize(more)
    marker <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(length(y), 1, 0)))
    at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE) + length(marker)
    expect_identical(bytes[at], as.raw(n == 65536L))
    expect_identical(rws_unserialize(bytes), more)
  }
})

test_that("a shared dictionary needs an occupied slot of the right width and valid codes", {
  header <- set_features(file_header(rws_serialize(1L)), "matrix_rows", "matrix_column", "shared_dictionaries")
  marker <- as.raw(c(254, rep(255, 8), 1))
  stream <- function(slot = 0, count = 1, code = 1L, tag = 12, columns = 1) {
    payload <- c(
      as.raw(c(17, 2, 12)), marker, varints(c(1024, 1, 1)),
      writeBin(integer(1024), raw()), writeBin(2L, raw()),
      as.raw(tag), marker, varints(c(1024, columns, 0)), as.raw(slot), varints(count),
      writeBin(rep(code, 1024), raw()), if (count) writeBin(3L, raw()), as.raw(31)
    )
    with_digest(c(header, varints(length(payload)), as.raw(0), payload))
  }
  a <- rep(2L, 1024)
  expect_identical(rws_unserialize(stream()), list(a, rep(3L, 1024)))
  expect_identical(rws_unserialize(stream(count = 0, code = 0L)), list(a, a))
  expect_error(rws_unserialize(stream(slot = 1)), "invalid dictionary reference")
  expect_error(rws_unserialize(stream(slot = 255)), "invalid dictionary reference")
  expect_error(rws_unserialize(stream(tag = 13)), "invalid dictionary reference")
  expect_error(rws_unserialize(stream(count = 1025)), "invalid dictionary extension")
  expect_error(rws_unserialize(stream(columns = 2)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(code = -1L)), "invalid matrix row index")
  expect_error(rws_unserialize(stream(code = 2L)), "invalid matrix row index")
  expect_error(rws_unserialize(stream(code = 1L, count = 0)), "invalid matrix row index")
})

test_that("a column that waits but takes a dictionary of its own has its blocks measured", {
  scope_envvars(compression_switches)
  set.seed(821)
  prices <- runif(50000)
  x <- replicate(4, sample(rep(prices, 2)), simplify = FALSE)
  # so few of the values that an index into them alone is narrower
  few <- sample(prices[1:3000], 100000, replace = TRUE)
  stats <- function(x) .Call(rws:::r_rws_diagnostics, x)[c("literal_waited", "blocks_measured")]

  on_time <- stats(c(x[1:3], list(few))) - stats(x[1:3])
  waits <- stats(c(x, list(few))) - stats(x)
  expect_identical(on_time[["literal_waited"]], 0)
  expect_identical(waits[["literal_waited"]], 1)
  # and one more, of the first rows, for what the rest may take
  expect_identical(waits[["blocks_measured"]], on_time[["blocks_measured"]] + 1)
})

test_that("blocks that keep losing to a shared dictionary are measured only now and then", {
  scope_envvars(compression_switches)
  set.seed(820)
  prices <- runif(5000)
  x <- replicate(12, sample(prices, 30000, replace = TRUE), simplify = FALSE)
  waited <- function(x) .Call(rws:::r_rws_diagnostics, x)[["literal_waited"]]

  # The first takes the slot, the blocks of three then lose, and 1, 2 and 4
  # columns wait with one that is measured after each run of them.
  expect_identical(waited(x[1:4]), 0)
  expect_identical(waited(x), 1 + 2 + 3)
  bytes <- rws_serialize(x)
  expect_true(has_feature(bytes, "shared_dictionaries"))
  expect_identical(written_bytes(x, TRUE), bytes)
  expect_identical(rws_unserialize(bytes), x)

  # each of them still takes the dictionary
  shares <- diff(vapply(4:12, function(i) length(rws_serialize(x[1:i])), 0))
  expect_lt(max(shares), 1.02 * min(shares))

  # One that waits and is all but a copy of an earlier vector is written
  # from that and not from the dictionary.
  copy <- c(x[1:11], list(replace(x[[11]], 77L, prices[1])))
  expect_identical(waited(copy), 1 + 2 + 3)
  expect_lt(length(rws_serialize(copy)) - length(rws_serialize(x[1:11])), 0.1 * min(shares))
  expect_identical(rws_unserialize(rws_serialize(copy)), copy)

  # Its blocks won, so those of the next columns are measured again.
  expect_identical(waited(c(copy, x[12], lapply(x[1:2], rev))), 1 + 2 + 3)

  # The blocks of one that waits are not made. It has five blocks of codes,
  # and one of its first rows is made for what the rest may take.
  long <- sample.int(1e6L, 5000L) + 0
  y <- replicate(5, sample(long, 300000L, replace = TRUE), simplify = FALSE)
  measured <- vapply(3:5, function(i) .Call(rws:::r_rws_diagnostics, y[1:i])[["blocks_measured"]], 0)
  expect_identical(waited(y), 1)
  expect_identical(diff(measured)[[2L]], 5 + 1)
  expect_gt(diff(measured)[[1L]], 5 + 1)

  # The first rows of a short one are all of it, so it is measured.
  pool <- rnorm(4000)
  short <- function(n) c(list(sample(rep(pool, 5))), replicate(12, sample(pool, n, replace = TRUE), simplify = FALSE))
  expect_gt(waited(short(8193L)), 0)
  expect_identical(waited(short(8192L)), 0)

  # Without a slot to share, all are measured.
  Sys.setenv(RWS_SHARED_DICTIONARIES = 0)
  expect_identical(waited(x), 0)
})

test_that("a column that waits is still predicted from the two before it", {
  scope_envvars(compression_switches)
  set.seed(820)
  n <- 100000L
  prices <- sample.int(60000L, 3000L)
  draw <- function() sample(prices, n, replace = TRUE)
  net <- draw()
  tax <- sample.int(5000L, n, replace = TRUE)
  # one more than their difference, which would need no prediction
  x <- list(net + tax - 1L, tax, net)
  alone <- length(rws_serialize(x)) - length(rws_serialize(x[1:2]))
  expect_lt(alone, 1000)

  # the blocks of three columns have lost to the dictionary by then
  x <- c(replicate(4, draw(), simplify = FALSE), x)
  expect_identical(length(rws_serialize(x)) - length(rws_serialize(x[1:6])), alone)
  expect_identical(rws_unserialize(rws_serialize(x)), x)
})

test_that("a column takes a shared dictionary before any of its blocks is measured", {
  scope_envvars(compression_switches)
  set.seed(820)
  columns <- 2500L
  base <- c(1, 54)
  # 52 random bits each, which nothing makes smaller
  offsets <- floor(runif(columns) * 2^26) * 2^26 + floor(runif(columns) * 2^26)
  # a few repeats for the dictionary to be tried
  offsets[1:100] <- offsets[columns - 0:99]
  pool <- as.vector(outer(base, offsets, `+`))

  # The second matrix follows from the first and an offset for every column.
  # Those offsets alone take more than an index into the dictionary, which
  # by then has beaten the blocks of three vectors.
  first <- matrix(sample(base, 4L * columns, TRUE), 4L)
  second <- first + rep(offsets, each = 4L)
  x <- c(replicate(4, sample(rep(pool, 3)), simplify = FALSE), list(first, second))
  bytes <- rws_serialize(x)
  expect_identical(numbered_rows(x) - numbered_rows(x[1:5]), as.numeric(length(second)))
  expect_lt(length(bytes) - length(rws_serialize(x[1:5])), 6 * columns)
  expect_identical(rws_unserialize(bytes), x)
})
