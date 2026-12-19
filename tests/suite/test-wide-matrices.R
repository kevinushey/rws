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
      expect_true(has_feature(bytes, 26))
      # Up to 16 rows, bit 26 alone stands for the layout.
      expect_false(has_feature(bytes, 42))
      expect_identical(written_bytes(m, mode), bytes)
      expect_identical(rws_unserialize(bytes), m)
      bytes[extension_bytes[3]] <- as.raw(0)
      expect_error(rws_unserialize(redigest(bytes)), "invalid wide matrix")

      # Keep the independent copy within the original 1 MiB payload limit.
      small <- m[1:3, ]
      obj <- list(small, small, small + 0L, as.vector(small) + 1L)
      shared <- rws_serialize(obj, mode)
      expect_true(has_feature(shared, 26))
      expect_true(has_feature(shared, 5))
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
    expect_true(has_feature(bytes, 26))
    expect_identical(writeBin(as.vector(rws_unserialize(bytes)), raw()), writeBin(as.vector(m), raw()))
    for (mode in c("none", "fast", "balanced"))
      expect_false(has_feature(rws_serialize(m, mode), 26))
  })
})

test_that("compact separates many rows that are each nearly constant", {
  compression_test({
    Sys.unsetenv(compression_switches)
    # The shape of Seurat's scaled data (#461): most values of a row are one
    # value, and the columns interleave 1,000 such rows. Blocks find too
    # few repeats a column apart, as they would with a few hundred rows.
    set.seed(461)
    m <- matrix(rnorm(1000L), 1000L, 1024L)
    changed <- sample(length(m), length(m) / 10)
    m[changed] <- m[changed] + rexp(length(changed))
    negative_zero <- readBin(as.raw(c(0, 0, 0, 0, 0, 0, 0, 128)), "double")
    m[1, 1:4] <- c(negative_zero, NA_real_, NaN, Inf)
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(m, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      bytes <- rws_serialize(m, mode)
      # Balanced mode tries the layout only when RWS_MATRIX_ROWS=1.
      if (mode == "balanced") {
        expect_false(has_feature(bytes, 26))
        next
      }

      expect_lt(length(bytes), 0.5 * length(before))
      expect_true(has_feature(bytes, 26))
      expect_true(has_feature(bytes, 42))
      expect_identical(written_bytes(m, mode), bytes)
      expect_identical(writeBin(as.vector(rws_unserialize(bytes)), raw()), writeBin(as.vector(m), raw()))

      # Without bit 42 more than 16 rows are corrupt, as they were to
      # readers before it.
      bytes[flags_byte + 5L] <- xor(bytes[flags_byte + 5L], as.raw(4))
      expect_error(rws_unserialize(redigest(bytes)), "invalid wide matrix dimensions")
    }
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
        expect_true(has_feature(enabled, 26))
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
    expect_true(has_feature(bytes, 26))
    expect_true(has_feature(bytes, 5))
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
    expect_true(has_feature(bytes, 26))
    expect_true(has_feature(bytes, 5))
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    expect_length(at, 1L)
    expect_identical(bytes[at + 1L], as.raw(2))
    expect_identical(rws_unserialize(bytes), x)
  })
})

test_that("wide matrix dimensions are checked before allocating scratch space", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[extension_bytes[3]] <- as.raw(4L)
  marker <- as.raw(c(253, rep(255, 8), 1))
  # Stored blocks of at most 64 KiB, as a block holds at most 256 KiB.
  stream <- function(rows = 2, columns = 2, tag = 12, values = 1:4, many = FALSE) {
    if (many)
      header[flags_byte + 5L] <- as.raw(4L)
    data <- c(as.raw(tag), marker, varints(c(rows, columns)), writeBin(values, raw()), as.raw(31))
    blocks <- split(data, (seq_along(data) - 1L) %/% 65536L)
    with_digest(c(header, unlist(lapply(blocks, function(b) c(varints(length(b)), as.raw(0), b)))))
  }
  expect_identical(rws_unserialize(stream()), c(1L, 3L, 2L, 4L))
  expect_error(rws_unserialize(stream(1)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(columns = 0)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(rows = 16, columns = 2^20 + 1)), "invalid wide matrix")
  expect_error(rws_unserialize(stream(tag = 15)), "invalid wide matrix")

  # More than 16 rows need bit 42, and then at most 65,536 of them within
  # the 64 MiB of a matrix.
  expect_identical(rws_unserialize(stream(16, 1, values = 1:16)), 1:16)
  expect_error(rws_unserialize(stream(17, 1, values = 1:17)), "invalid wide matrix dimensions")
  expect_identical(rws_unserialize(stream(17, 1, values = 1:17, many = TRUE)), 1:17)
  expect_identical(rws_unserialize(stream(65536, 1, values = 1:65536, many = TRUE)), 1:65536)
  expect_error(rws_unserialize(stream(65537, 1, many = TRUE)), "invalid wide matrix dimensions")
  expect_error(rws_unserialize(stream(65536, 2^8 + 1, many = TRUE)), "invalid wide matrix dimensions")

  # Bit 42 means nothing without bit 26.
  header[extension_bytes[3]] <- as.raw(0L)
  expect_error(rws_unserialize(stream(17, 1, values = 1:17, many = TRUE)), "require wide matrices")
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
    expect_true(has_feature(bytes, 26))
    expect_true(has_feature(bytes, 5))
    expect_lt(length(bytes), length(ordinary))
    expect_identical(rws_unserialize(bytes), obj)
  })
})
