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

test_that("a column is written from earlier vectors where the blocks of others lost to a dictionary", {
  scope_envvars(compression_switches)
  set.seed(820)
  n <- 200000L
  prices <- sample.int(60000L, 3000L)
  draw <- function() sample(prices, n, replace = TRUE)
  draws <- replicate(4, draw(), simplify = FALSE)
  added <- function(x) length(rws_serialize(x)) - length(rws_serialize(x[-length(x)]))
  expect_true(has_feature(rws_serialize(draws), "shared_dictionaries"))

  # One more than the difference of the two before it, which balanced mode
  # does not see in fewer than 8,192 rows.
  tax <- sample.int(5000L, n, replace = TRUE)
  net <- draw()
  x <- c(draws, list(net + tax - 1L, tax, net))
  expect_lt(added(x), 0.05 * added(draws))
  expect_identical(rws_unserialize(rws_serialize(x)), x)

  # A copy of the last but for its first block, which says nothing of that.
  copy <- replace(draws[[4L]], 1:65536, draw()[1:65536])
  x <- c(draws, list(copy))
  expect_lt(added(x), 0.5 * added(draws))
  expect_identical(rws_unserialize(rws_serialize(x)), x)
})

test_that("a shared dictionary spares the trial of the column's own where that has little to win with", {
  scope_envvars(compression_switches)
  set.seed(820)
  # one block of values, and one of the index
  n <- 30000L
  values <- rnorm(4000L)
  first <- sample(rep_len(values[1:3000], n))
  measured <- function(x) .Call(rws:::r_rws_diagnostics, list(first, x))[["blocks_measured"]]
  same <- sample(first)
  more <- sample(rep_len(values[501:3500], n))
  own <- sample(rep_len(rnorm(3000L), n))

  # the dictionary of its own takes its index and its values
  expect_identical(measured(own) - measured(same), 1)
  # the values that a shared one adds are measured as well
  expect_identical(measured(more) - measured(same), 1)
  # compact mode tries both unless they are the same
  Sys.setenv(RWS_MATRIX_ROWS = 1)
  expect_identical(measured(own) - measured(same), 1)
  expect_identical(measured(more) - measured(same), 1 + 2)
})

test_that("a column whose blocks each use a part of a shared dictionary can keep its own", {
  scope_envvars(compression_switches)
  set.seed(820)
  # Seven blocks draw from 2,048 values that are spread over most of the
  # shared dictionary, and next to each other in one of the column's own.
  pool <- sort(runif(8192))
  low <- sort(sample(pool[1:6143], 2048L))
  x <- c(sample(low, 7L * 65536L, TRUE), sample(pool[6144:8192], 65536L, TRUE))
  first <- sample(pool, 200000L, TRUE)
  added <- length(rws_serialize(list(first, x))) - length(rws_serialize(list(first)))
  expect_lt(added, 1.01 * length(rws_serialize(x)))
  expect_identical(rws_unserialize(rws_serialize(list(first, x))), list(first, x))
})
