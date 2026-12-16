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
      default <- rws_serialize(m, mode)
      Sys.setenv(RWS_MATRIX_ROWS = 1)
      bytes <- rws_serialize(m, mode)
      expect_identical(default, if (mode == "compact") bytes else before)
      expect_lt(length(bytes), 0.7 * length(before))
      expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
      expect_identical(written_bytes(m, mode), bytes)
      expect_identical(rws_unserialize(bytes), m)
      bytes[13] <- as.raw(0)
      expect_error(rws_unserialize(bytes), "invalid wide matrix")

      # Keep the independent copy within the original 1 MiB payload limit.
      small <- m[1:3, ]
      obj <- list(small, small, small + 0L, as.vector(small) + 1L)
      shared <- rws_serialize(obj, mode)
      expect_identical(bitwAnd(as.integer(shared[13]), 4L), 4L)
      expect_identical(bitwAnd(as.integer(shared[14]), 32L), 32L)
      expect_identical(written_bytes(obj, mode), shared)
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

test_that("only the full search separates wide rows from the first full block", {
  compression_test({
    set.seed(58)
    m <- matrix(sample(0:1, 65536L, TRUE), 4L) + c(0L, 4L, 0L, 4L)
    short <- m[, -1L]
    for (mode in c("none", "fast", "balanced", "compact")) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      ordinary <- rws_serialize(m, mode)
      small <- rws_serialize(short, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      default <- rws_serialize(m, mode)
      Sys.setenv(RWS_MATRIX_ROWS = 1)
      enabled <- rws_serialize(m, mode)
      expect_identical(default, if (mode == "compact") enabled else ordinary)
      expect_identical(rws_serialize(short, mode), small)
      if (mode %in% c("balanced", "compact")) {
        expect_lt(length(enabled), length(ordinary))
        expect_identical(bitwAnd(as.integer(enabled[13]), 4L), 4L)
        expect_identical(rws_unserialize(enabled), m)
      } else {
        expect_identical(enabled, ordinary)
      }
    }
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

test_that("a wide layout enters prediction history as one original vector", {
  compression_test({
    set.seed(262)
    Sys.setenv(RWS_MATRIX_ROWS = 1, RWS_PREDICT = 1, RWS_DEDUP_PAYLOADS = 1)
    m <- matrix(sample.int(8L, 65536L, TRUE), 2L) + c(0L, 1000L)
    x <- list(m, m[], runif(1008L)[as.vector(m)])
    bytes <- rws_serialize(x)
    expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
    expect_identical(bitwAnd(as.integer(bytes[14]), 32L), 32L)
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    expect_identical(bytes[at + 1L], as.raw(c(1, 1)))
    expect_identical(bytes, written_bytes(x, TRUE))
    expect_identical(rws_unserialize(bytes), x)

    # The earlier key moves exactly one slot. Temporary rows, a duplicate
    # insertion of m or its payload reference would move it further.
    earlier <- sample.int(31L, 8192L, TRUE)
    x <- list(earlier, m, m[], runif(31L)[earlier])
    bytes <- rws_serialize(x)
    expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
    expect_identical(bitwAnd(as.integer(bytes[14]), 32L), 32L)
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    expect_length(at, 1L)
    expect_identical(bytes[at + 1L], as.raw(2))
    expect_identical(rws_unserialize(bytes), x)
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
    Sys.setenv(RWS_MATRIX_ROWS = 1)
    bytes <- rws_serialize(obj)
    expect_identical(bitwAnd(as.integer(bytes[13]), 4L), 4L)
    expect_identical(bitwAnd(as.integer(bytes[14]), 32L), 32L)
    expect_lt(length(bytes), length(ordinary))
    expect_identical(rws_unserialize(bytes), obj)
  })
})
