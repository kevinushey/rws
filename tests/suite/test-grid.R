test_that("compact packs products and ratios only when every bit comes back", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    k <- sample.int(10000L, 32768L, TRUE) - 5000L
    payload <- readBin(as.raw(c(1, 2, 3, 4, 5, 6, 248, 127)), "double", 1)
    special <- c(NA_real_, -0, payload, -Inf, Inf, pi)
    for (x in list(k * 0.1, k * 0.01, k * 1e-9, k / 3, k / 7, k / 60)) {
      for (count in c(0L, 3L, 6L)) {
        y <- replace(x, 101L * seq_len(count), special[seq_len(count)])
        Sys.setenv(RWS_GRID = 0, RWS_PATCHES = 1)
        before <- rws_serialize(y, "compact")
        Sys.unsetenv("RWS_GRID")
        bytes <- rws_serialize(y, "compact")
        expect_lt(length(bytes), length(before))
        expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 4L)
        expect_identical(written_blocks(bytes)$filter[2], if (count > 3) "patches" else "pack")
        expect_true(identical(writeBin(rws_unserialize(bytes), raw()), writeBin(y, raw())))
        expect_true(identical(written_bytes(y, "compact"), bytes))
        bytes[12] <- as.raw(0)
        expect_error(rws_unserialize(bytes), if (count > 3) "invalid patch" else "invalid packing")
      }
    }
  })
})

test_that("the grid trial leaves ordinary decimals and unprofitable blocks alone", {
  compression_test({
    set.seed(203)
    k <- sample.int(10000L, 32768L, TRUE)
    x <- k * 0.1
    # All the sample positions can be regular while most of the block is not.
    y <- runif(length(x))
    y[seq(1, length(x), 1024)] <- x[seq(1, length(x), 1024)]
    for (v in list(k / 10, y, runif(length(k)), rep(0.1, length(k)))) {
      Sys.setenv(RWS_GRID = 0)
      before <- rws_serialize(v, "compact")
      Sys.setenv(RWS_GRID = 1)
      expect_true(identical(rws_serialize(v, "compact"), before))
    }
    skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
    Sys.unsetenv("RWS_GRID")
    before <- rws_serialize(x, "balanced")
    fast <- rws_serialize(x, "fast")
    Sys.setenv(RWS_GRID = 1)
    expect_lt(length(rws_serialize(x, "balanced")), length(before))
    expect_true(identical(rws_serialize(x, "fast"), fast))
  })
})

test_that("the reader checks grid scales even in a stream that announces them", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    x <- sample.int(10000L, 32768L, TRUE) * 0.1
    Sys.setenv(RWS_GRID = 1, RWS_PATCHES = 1)
    bytes <- rws_serialize(x, TRUE)
    blocks <- written_blocks(bytes)
    start <- length(file_header(bytes)) + blocks$written[1] + 1
    scale <- varint_at(bytes, start)[2] + 2
    expect_identical(bytes[scale], as.raw(10))
    bytes[scale] <- as.raw(81)
    expect_error(rws_unserialize(bytes), "invalid packing")

    x[1:4] <- c(Inf, NA_real_, -0, pi)
    bytes <- rws_serialize(x, TRUE)
    scale <- written_blocks(bytes)$payload[2] + 8
    expect_identical(bytes[scale], as.raw(10))
    bytes[scale] <- as.raw(81)
    expect_error(rws_unserialize(bytes), "invalid patch parameters")
  })
})
