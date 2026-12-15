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
    Sys.setenv(RWS_GRID = 0)
    fast <- rws_serialize(x, "fast")
    before <- rws_serialize(x, "balanced")
    Sys.unsetenv("RWS_GRID")
    bytes <- rws_serialize(x, "balanced")
    expect_lt(length(bytes), length(before))
    expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 4L)
    expect_identical(rws_serialize(x, TRUE), bytes)
    expect_identical(written_bytes(x, TRUE), bytes)
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
    Sys.setenv(RWS_GRID = 1)
    expect_identical(rws_serialize(x, TRUE), bytes)
    expect_identical(rws_serialize(x, "fast"), fast)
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

test_that("a winning grid still competes with each ordinary subdivision", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    narrow <- unlist(lapply(1:32, function(i) (3 * i + sample(0:3, 1024, TRUE)) / 3))
    mixed <- unlist(lapply(1:32, function(i) {
      c(rep((i %% 4 + 1) / 11, 64), sample.int(3900L, 960, TRUE))
    }))
    for (x in list(narrow, mixed)) {
      Sys.setenv(RWS_GRID = 0)
      before <- rws_serialize(x, "compact")
      expect_identical(sum(written_blocks(before)$size == 8192), 32L)
      Sys.setenv(RWS_GRID = 1)
      bytes <- rws_serialize(x, "compact")
      expect_true(identical(bytes, before))
      expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 0L)
      expect_identical(rws_unserialize(bytes), x)
    }
  })
})

test_that("a wider grid patch loses to the ordinary patch", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    # Fit the full range into each hint and stay below the split cutoff.
    x <- as.double(sample.int(512L, 4096L, TRUE)) - 1
    x[seq(1, 4096, 512)] <- 0
    x[seq(2, 4096, 512)] <- 511
    x[c(5, 830, 1638, 2461)] <- c(NA_real_, -0, Inf, pi)
    Sys.setenv(RWS_GRID = 0, RWS_PATCHES = 1)
    before <- rws_serialize(x, "compact")
    expect_identical(written_blocks(before)$filter[2], "patches")
    Sys.setenv(RWS_GRID = 1)
    bytes <- rws_serialize(x, "compact")
    expect_true(identical(bytes, before))
    expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 0L)
    expect_true(identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw())))
  })
})

test_that("the grid patch can also beat a valid ordinary patch", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    x <- as.double(sample.int(512L, 4096L, TRUE)) - 1
    # Keep the first 64 values whole so a nine-bit ordinary patch
    # competes with eleven-bit thirds and just four exceptions.
    x[1:2] <- c(0, 511)
    at <- c(seq(129, 4096, 128), seq(73, 4096, 48))
    x[at] <- (3 * sample.int(510L, length(at), TRUE) + 1) / 3
    x[c(105, 830, 1638, 2461)] <- c(NA_real_, -Inf, Inf, pi)
    Sys.setenv(RWS_GRID = 0, RWS_PATCHES = 1)
    before <- rws_serialize(x, "compact")
    expect_identical(written_blocks(before)$filter[2], "patches")
    Sys.setenv(RWS_GRID = 1)
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes), length(before))
    expect_identical(written_blocks(bytes)$filter[2], "patches")
    expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 4L)
    expect_true(identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw())))
  })
})

test_that("grid scales do not count as decimal plans", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    Sys.setenv(RWS_GRID = 1)
    plans <- function(x) .Call(rws:::r_rws_diagnostics, x)[["decimal_plans"]]
    expect_identical(plans(seq_len(4096L) / 3), 0)
    set.seed(203)
    x <- sample.int(10000L, 32768L, TRUE) / 100
    x[100] <- 1e-9
    expect_gt(plans(x), 0)
  })
})

test_that("a sampled grid too wide for packing leaves room for a coarser ratio", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    x <- sample.int(999999L, 4096L, TRUE) / 64
    x[seq(1, 4096, 128)] <- rep(c(1, 999999) / 64, 16)
    Sys.setenv(RWS_GRID = 0)
    before <- rws_serialize(x, "compact")
    Sys.setenv(RWS_GRID = 1)
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes), length(before))
    expect_identical(written_blocks(bytes)$exponent[2], 80)
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
  })
})

test_that("both grid forms require exact arithmetic", {
  header <- file_header(rws_serialize(0.5, TRUE))
  header[12] <- as.raw(4)
  plain <- rws_serialize(0.5, FALSE)
  tag <- plain[length(file_header(plain)) + 1L]
  start <- c(header, as.raw(c(2, 0)), tag, as.raw(c(8, 64)))
  end <- as.raw(c(1, 0, 31))
  # Eight sixty-fourths with zero-bit offsets. One patch replaces the first.
  packed <- c(start, as.raw(c(0x40, 0, 80, 2)), end)
  start[11] <- as.raw(1)
  patch <- c(as.raw(1), raw(7), as.raw(c(80, 0, 1, 0)), raw(2), writeBin(pi, raw()))
  patched <- c(start, as.raw(c(0x60, length(patch))), patch, end)
  if (packs_decimals()) {
    expect_identical(rws_unserialize(packed), rep(1 / 64, 8))
    expect_identical(rws_unserialize(patched), c(pi, rep(1 / 64, 7)))
  } else {
    expect_error(rws_unserialize(packed), "cannot be read exactly")
    expect_error(rws_unserialize(patched), "invalid patch parameters")
  }
})

test_that("grid patches take at most 1,024 exceptional elements", {
  skip_if_not(packs_decimals(), "a build with binary64 arithmetic")
  compression_test({
    set.seed(203)
    x <- sample.int(3000L, 32768L, TRUE) / 3
    # Every sampled position is 1 modulo 1,024.
    x[seq(2, 32768, 32)] <- runif(1024)
    Sys.setenv(RWS_GRID = 1, RWS_PATCHES = 1)
    bytes <- rws_serialize(x, "compact")
    blocks <- written_blocks(bytes)
    expect_identical(blocks$filter[2], "patches")
    expect_identical(bytes[blocks$payload[2] + 10:11], as.raw(c(0, 4)))
    expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 4L)
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))

    x[3] <- pi
    bytes <- rws_serialize(x, "compact")
    expect_identical(bitwAnd(as.integer(bytes[12]), 4L), 0L)
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
    Sys.setenv(RWS_GRID = 0)
    expect_true(identical(rws_serialize(x, "compact"), bytes))
  })
})
