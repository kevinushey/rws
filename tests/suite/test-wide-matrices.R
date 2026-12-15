test_that("wide matrices separate rows when their ranges differ", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(5)
    k <- 70001L
    m <- rbind(seq_len(k), rpois(k, 10), sample.int(5L, k, TRUE), cumsum(rpois(k, 2)))
    m[2, 5] <- NA_integer_
    rownames(m) <- letters[1:4]
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(m, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      bytes <- rws_serialize(m, mode)
      expect_lt(length(bytes), 0.7 * length(before))
      expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
      expect_identical(written_bytes(m, mode), bytes)
      expect_identical(rws_unserialize(bytes), m)
      bytes[13] <- as.raw(0)
      expect_error(rws_unserialize(bytes), "invalid wide matrix")

      # Keep the independent copy within the 1 MiB payload cache limit.
      small <- m[1:3, ]
      obj <- list(small, small, small + 0L, as.vector(small) + 1L)
      shared <- rws_serialize(obj, mode)
      expect_identical(bitwAnd(as.integer(shared[13]), 4L), 4L)
      expect_identical(bitwAnd(as.integer(shared[14]), 32L), 32L)
      out <- rws_unserialize(shared)
      expect_identical(out, obj)
      expect_true(same_object(out[[1]], out[[2]]))
      expect_false(same_object(out[[1]], out[[3]]))
    }
  })
})

test_that("compact can separate double rows without changing any bits", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(5)
    m <- rbind(cumsum(rnorm(100000, sd = 1e-4)) - 73, cumsum(rnorm(100000, sd = 1e-4)) + 40)
    m[1, 1:6] <- c(0, -0, NA_real_, NaN, -Inf, Inf)
    bytes <- rws_serialize(m, "compact")
    expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
    expect_identical(writeBin(as.vector(rws_unserialize(bytes)), raw()), writeBin(as.vector(m), raw()))
    for (mode in c("none", "fast", "balanced"))
      expect_identical(bitwAnd(as.integer(rws_serialize(m, mode)[13]), 4L), 0L)
  })
})

test_that("balanced samples fractional range thresholds from the first full block", {
  compression_test({
    Sys.unsetenv("RWS_MATRIX_ROWS")
    set.seed(58)
    m <- matrix(sample(0:1, 65536L, TRUE), 4L) + c(0L, 4L, 0L, 4L)
    expect_identical(bitwAnd(as.integer(rws_serialize(m)[13]), 4L), 4L)
    short <- m[, -1L]
    for (mode in c("balanced", "compact")) {
      Sys.unsetenv("RWS_MATRIX_ROWS")
      bytes <- rws_serialize(short, mode)
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      expect_identical(bytes, rws_serialize(short, mode))
    }
  })
})

test_that("the full trial can override the balanced row sample", {
  compression_test({
    set.seed(59)
    m <- matrix(sample(0:1, 65536L, TRUE), 4L) + c(0L, 3L, 0L, 3L)
    ordinary <- rws_serialize(m)
    Sys.unsetenv("RWS_MATRIX_ROWS")
    expect_identical(rws_serialize(m), ordinary)
    Sys.setenv(RWS_MATRIX_ROWS = 1)
    bytes <- rws_serialize(m)
    expect_lt(length(bytes), length(ordinary))
    expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
    expect_identical(rws_unserialize(bytes), m)
  })
})

test_that("similar rows and short matrices retain ordinary encodings", {
  compression_test({
    set.seed(8)
    for (m in list(matrix(sample.int(1024L, 512L, TRUE), 4),
                   matrix(sample.int(2L, 3 * 50000L, TRUE), 3))) {
      for (mode in c("balanced", "compact")) {
        Sys.setenv(RWS_MATRIX_ROWS = 0)
        before <- rws_serialize(m, mode)
        Sys.unsetenv("RWS_MATRIX_ROWS")
        expect_identical(rws_serialize(m, mode), before)
      }
    }
  })
})

test_that("wide matrix dimensions are checked before allocating scratch space", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[13] <- as.raw(4L)
  marker <- as.raw(c(253, rep(255, 8), 1))
  stream <- function(rows = 2, columns = 2, tag = 12) {
    data <- c(as.raw(tag), marker, varints(c(rows, columns)), writeBin(1:4, raw()), as.raw(31))
    c(header, varints(length(data)), as.raw(0), data)
  }
  expect_identical(rws_unserialize(stream()), c(1L, 3L, 2L, 4L))
  expect_error(rws_unserialize(stream(1)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(17)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(columns = 0)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(rows = 16, columns = 2^20 + 1)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(tag = 15)), "invalid wide matrix")
})

test_that("speculative row encodings do not consume the interrupt budget", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(60)
    x <- random_raw(2^20)
    m <- matrix(rep(c(1L, 100L), 2^20), 2)
    obj <- list(x, m, x[])
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    ordinary <- rws_serialize(obj)
    Sys.unsetenv("RWS_MATRIX_ROWS")
    bytes <- rws_serialize(obj)
    expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
    expect_identical(bitwAnd(as.integer(bytes[14]), 32L), 32L)
    expect_lt(length(bytes), length(ordinary))
    expect_identical(rws_unserialize(bytes), obj)
  })
})
