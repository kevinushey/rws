test_that("all writers accept the same modes and logical aliases", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(132)
    key <- sample.int(4096L, 32768L, TRUE)
    values <- as.double(2L * key)
    values[1:5] <- c(NA_real_, NaN, -0, Inf, -Inf)
    x <- list(key, values, values, values[])
    env <- list2env(list(x = x))
    file <- tempfile()
    on.exit(unlink(file))
    save_bytes <- function(mode) {
      rws_save(file, env, mode)
      readBin(file, "raw", file.size(file))
    }

    check <- function(y) {
      expect_true(identical(x, y, num.eq = FALSE, single.NA = FALSE))
      expect_true(same_object(y[[2]], y[[3]]))
      expect_false(same_object(y[[2]], y[[4]]))
    }

    for (mode in c("none", "fast", "balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(identical(written_bytes(x, mode), bytes))
      expect_identical(bitwAnd(as.integer(bytes[14]), 1L), as.integer(mode != "none"))
      check(rws_unserialize(bytes))
      rws_write(x, file, mode)
      check(rws_read(file))
      workspace <- save_bytes(mode)
      # Only compact should detect the separate copy of the values.
      expect_identical(bitwAnd(as.integer(workspace[14]), 32L) != 0L, mode == "compact")
      out <- new.env()
      rws_load(file, out)
      check(out$x)

      if (mode %in% c("none", "balanced")) {
        flag <- mode == "balanced"
        expect_true(identical(bytes, rws_serialize(x, flag)))
        expect_true(identical(bytes, written_bytes(x, flag)))
        expect_true(identical(workspace, save_bytes(flag)))
      }
    }
    expect_true(identical(rws_serialize(x), rws_serialize(x, "none")))
  })
})

test_that("fast skips secondary outlier and subdivision searches", {
  compression_test({
    set.seed(133)
    ranges <- c(sample.int(31L, 32768L, TRUE), 1000000L + sample.int(31L, 32768L, TRUE))
    outliers <- sample.int(100000L, 32768L, TRUE) + 0
    outliers[12345] <- -1e10
    for (x in list(ranges, outliers)) {
      fast <- rws_serialize(x, "fast")
      balanced <- rws_serialize(x, "balanced")
      expect_lt(length(balanced), length(fast))
      expect_true(identical(written_bytes(x, "fast"), fast))
      expect_identical(rws_unserialize(fast), x)
      expect_true(any(written_blocks(fast)$size == 2^18))
      expect_true(any(written_blocks(balanced)$filter == "pack"))
    }
    expect_false(any(written_blocks(rws_serialize(ranges, "balanced"))$size == 2^18))
  })
})

test_that("compact enables each size optimization by default", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(134)
    counts <- sample.int(511L, 65536L, TRUE)
    counts[1:2] <- c(1L, 511L)
    counts[c(101, 30001, 60001)] <- c(NA_integer_, -2000000000L, 2000000000L)
    key <- sample.int(4096L, 32768L, TRUE)
    group <- sample.int(3000L, 65536L, TRUE)
    i <- sample.int(1440L, 32768L, TRUE) - 1L
    j <- sample.int(1440L, 32768L, TRUE) - 1L
    clock <- function(m) m %/% 60L * 100L + m %% 60L
    noise <- runif(32768L)
    cases <- list(
      RWS_PALETTE = sample(runif(1000L), 32768L, TRUE),
      RWS_XOR64 = 1 + cumsum(sample.int(8L, 32768L, TRUE)) * 2^-40,
      RWS_DELTA = cumsum(sample.int(8L, 65536L, TRUE)),
      RWS_PATCHES = counts,
      RWS_PREDICT = as.double(sample.int(10000L, 32768L, TRUE)) * 3600,
      RWS_ALIGN = as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 65536L, TRUE)),
      RWS_LINEAR = list(key, as.double(2L * key)),
      RWS_RADIX = list(clock(i), clock(j), as.double(i - j)),
      RWS_GROUP = list(group, runif(3000L)[group]),
      RWS_TEXT_ZSTD = paste(sample(c(letters, state.name), 40000, TRUE), collapse = " "),
      RWS_LARGE_DICTIONARIES = sample(rep(sprintf("id-%05d", 1:5500), 11)),
      RWS_DEDUP_PAYLOADS = list(noise, noise[])
    )
    expect_setequal(names(cases), compression_switches)
    for (option in names(cases)) {
      x <- cases[[option]]
      bytes <- rws_serialize(x, "compact")
      set_compression_switches("0", option)
      without <- rws_serialize(x, "compact")
      Sys.unsetenv(option)
      expect_lt(length(bytes), length(without))
      expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    }

    # Explicit fast mode must stay fast even when experiments are enabled.
    fast <- rws_serialize(cases, "fast")
    compact <- rws_serialize(cases, "compact")
    set_compression_switches("1")
    expect_true(identical(rws_serialize(cases, "fast"), fast))
    expect_true(identical(rws_serialize(cases, "compact"), compact))
    expect_true(identical(rws_serialize(cases, "balanced"), rws_serialize(cases, TRUE)))
    expect_true(identical(rws_unserialize(compact), cases, num.eq = FALSE, single.NA = FALSE))
  })
})
