test_that("large double dictionaries save full-precision values and preserve exact patterns", {
  compression_test({
    Sys.unsetenv(compression_switches)
    # A one-column row dictionary saves more on values that repeat this way.
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    set.seed(240)
    values <- rnorm(5000L)
    values[1:9] <- c(0, -0, NaN, -NaN, NA_real_, Inf, -Inf, random_doubles(2))
    x <- c(values, sample(values, 90001L, TRUE))
    attr(x, "unit") <- "kg"
    for (mode in c("balanced", "compact")) {
      Sys.unsetenv("RWS_DOUBLE_DICTIONARY")
      default <- rws_serialize(x, mode)
      Sys.setenv(RWS_DOUBLE_DICTIONARY = 0)
      before <- rws_serialize(x, mode)
      Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
      bytes <- rws_serialize(x, mode)
      expect_identical(default, if (mode == "compact") bytes else before)
      expect_lt(length(bytes), 0.65 * length(before))
      expect_true(has_feature(bytes, 27))
      expect_true(any(written_blocks(bytes)$method == 0x52))
      expect_identical(written_bytes(x, mode), bytes)
      restored <- rws_unserialize(bytes)
      expect_identical(attributes(restored), attributes(x))
      expect_true(identical(writeBin(as.vector(restored), raw()), writeBin(as.vector(x), raw())))
      bytes[extension_bytes[3]] <- as.raw(0)
      expect_error(rws_unserialize(redigest(bytes)), "unknown block filter")
    }
  })
})

test_that("the double dictionary keeps the smaller encoding and skips noise", {
  compression_test({
    Sys.unsetenv(compression_switches)
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    set.seed(241)
    for (x in list(rnorm(32768L), sample.int(128L, 32768L, TRUE) / 10,
                   rep(pi, 32768L), runif(256L), rep(c(pi, sqrt(2)), 16384L))) {
      for (mode in c("balanced", "compact")) {
        Sys.setenv(RWS_DOUBLE_DICTIONARY = 0)
        before <- rws_serialize(x, mode)
        Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
        expect_identical(rws_serialize(x, mode), before)
      }
    }
    # Two ordered copies compress better together than the dictionary
    # would. Shuffling them changes the indices but not the dictionary
    # or its total cost.
    x <- rep(rnorm(4096L), 2)
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 0)
    ordinary <- rws_serialize(x)
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
    shuffled <- rws_serialize(sample(x))
    expect_identical(written_blocks(shuffled)$method[2], 0x52L)
    expect_gt(written_blocks(ordinary)$written[2], 12 * length(x) / 8)
    expect_lt(length(ordinary), length(shuffled))
    expect_identical(rws_serialize(x), ordinary)
    x <- sample(rnorm(5000L), 32768L, TRUE)
    for (mode in c("none", "fast"))
      expect_false(has_feature(rws_serialize(x, mode), 27))
  })
})

test_that("a packing plan rules out a smaller double dictionary", {
  compression_test({
    set.seed(245)
    values <- as.double(sample.int(2^30, 3000L, useHash = TRUE))
    x <- sample(rep_len(values, 32768L))
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 0)
    before <- rws_serialize(x)
    blocks <- written_blocks(before)
    expect_identical(blocks$bits[2], 30)
    # Positive whole numbers sort in bit order. A dictionary needs
    # the shuffled frame, a two-byte count and 12 bits per index.
    patterns <- matrix(writeBin(sort(values), raw()), 8L)
    frame <- zstd_frame(as.vector(t(patterns)))
    expect_lt(length(frame) + 2L + 12 * length(x) / 8, blocks$written[2])
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
    expect_identical(rws_serialize(x), before)
  })
})

test_that("readers check the double dictionary and every packed index", {
  compression_test({
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
    set.seed(242)
    x <- sample(rnorm(3000L), 32768L, TRUE)
    bytes <- rws_serialize(x)
    blocks <- written_blocks(bytes)
    expect_identical(blocks$method[2], 0x52L)
    selected <- blocks$method == 0x52
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_identical(stats[["palette_blocks"]], as.numeric(sum(selected)))
    expect_identical(stats[["palette_bytes"]], as.numeric(sum(blocks$written[selected])))
    at <- blocks$payload[2]
    # Sort the little-endian patterns from the most significant byte
    # down, then compare the stored frame with the shuffled result.
    patterns <- matrix(writeBin(unique(x), raw()), 8L)
    ids <- do.call(order, lapply(8:1, function(i) as.integer(patterns[i, ])))
    frame <- zstd_frame(as.vector(t(patterns[, ids])))
    expect_true(identical(bytes[at + 1L + seq_along(frame)], frame))
    codes <- packed_codes(match(x, unique(x)[ids]) - 1L, 12L)
    expect_identical(bytes[at + 1L + length(frame) + seq_along(codes)], codes)

    # Change just the stored length before the dictionary. The remaining
    # bytes are still available, so the decoder sees a short payload.
    short <- function(size) {
      method <- length(file_header(bytes)) + blocks$written[1] + 1L
      method <- varint_at(bytes, method)[2]
      redigest(c(bytes[seq_len(method)], varints(size), bytes[at:length(bytes)]))
    }
    expect_error(rws_unserialize(short(1L)), "invalid double dictionary length")
    expect_error(rws_unserialize(short(2L + 12L * length(x) / 8L)), "invalid double dictionary frame")
    for (n in c(0L, 1L, 2048L, 16385L)) {
      bad <- bytes
      bad[at + 0:1] <- writeBin(n, raw(), size = 2)
      expect_error(rws_unserialize(redigest(bad)), "invalid double dictionary size")
    }
    bad <- bytes
    bad[at + 2L] <- as.raw(0)
    expect_error(rws_unserialize(redigest(bad)), "invalid double dictionary frame")
    # The same index width with one fewer value changes only the required
    # length of the decoded frame.
    bad <- bytes
    bad[at + 0:1] <- writeBin(length(unique(x)) - 1L, raw(), size = 2)
    expect_error(rws_unserialize(redigest(bad)), "invalid double dictionary frame")
    bad <- bytes
    # Keep the penultimate index valid. Only the last one is out of
    # bounds, by exactly one.
    last <- blocks$written[1] + blocks$written[2] + length(file_header(bytes))
    bad[last - 2:0] <- packed_codes(c(0L, length(unique(x))), 12L)
    expect_error(rws_unserialize(redigest(bad)), "invalid double dictionary index")
  })
})

test_that("double dictionaries respect both cardinality limits", {
  compression_test({
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
    set.seed(243)
    for (n in c(2048L, 2049L, 16384L, 16385L)) {
      values <- rnorm(n)
      x <- sample(rep_len(values, 32768L))
      bytes <- rws_serialize(x)
      expect_identical(any(written_blocks(bytes)$method == 0x52), n > 2048L && n <= 16384L)
      expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
    }
  })
})

test_that("the double dictionary needs four sampled matches and 4096 rows", {
  compression_test({
    set.seed(244)
    values <- rnorm(2049L)
    vector <- function(rows, matches) {
      # Only the initial run repeats at the sampled positions. Keep
      # every dictionary value in the rest of the block.
      at <- 1L + (0:1023 * rows) %/% 1024L
      x <- numeric(rows)
      x[at] <- values[pmax(1L, seq_along(at) - matches)]
      x[-at] <- sample(rep_len(values, rows - length(at)))
      x
    }
    for (x in list(vector(4095L, 4L), vector(4096L, 3L))) {
      Sys.setenv(RWS_DOUBLE_DICTIONARY = 0)
      before <- rws_serialize(x)
      Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
      expect_identical(rws_serialize(x), before)
    }
    x <- vector(4096L, 4L)
    bytes <- rws_serialize(x)
    blocks <- written_blocks(bytes)
    expect_identical(blocks$method[2], 0x52L)
    expect_identical(rws_unserialize(bytes), x)
    # Extra bytes that do not form a whole double must be rejected
    # before converting the decoded size to a row count.
    bad <- bytes
    size <- length(file_header(bytes)) + blocks$written[1] + 1L
    bad[size + 0:2] <- varints(32772L)
    expect_error(rws_unserialize(redigest(bad)), "invalid block\\)")
    bytes[blocks$payload[2] + 0:1] <- writeBin(4097L, raw(), size = 2)
    expect_error(rws_unserialize(redigest(bytes)), "invalid double dictionary size")
  })
})

test_that("the index must leave room for the dictionary frame", {
  compression_test({
    set.seed(246)
    x <- random_doubles(4096L)
    # Pass the sample with four repeats. Almost all of the dictionary
    # is noise, so it cannot fit alongside 4,096 twelve-bit indices.
    x[c(5L, 9L, 13L, 17L)] <- x[1L]
    before <- rws_serialize(x)
    Sys.setenv(RWS_DOUBLE_DICTIONARY = 1)
    bytes <- rws_serialize(x)
    expect_identical(bytes, before)
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
  })
})
