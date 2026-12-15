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
      reused <- mode %in% c("balanced", "compact")
      expect_identical(bitwAnd(as.integer(bytes[14]), 32L) != 0L, reused)
      expect_identical(bitwAnd(as.integer(workspace[14]), 32L) != 0L, reused)
      out <- new.env()
      rws_load(file, out)
      check(out$x)

      if (mode %in% c("none", "balanced")) {
        flag <- mode == "balanced"
        expect_true(identical(bytes, rws_serialize(x, flag)))
        expect_true(identical(bytes, written_bytes(x, flag)))
        expect_true(identical(workspace, save_bytes(flag)))
      }

      if (mode == "balanced") {
        expect_true(identical(rws_serialize(x), bytes))
        rws_write(x, file)
        expect_true(identical(readBin(file, "raw", file.size(file)), bytes))
        rws_save(file, env)
        expect_true(identical(readBin(file, "raw", file.size(file)), workspace))
      }
    }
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

test_that("balanced tries integer differences on promising blocks", {
  compression_test({
    set.seed(135)
    ids <- cumsum(sample.int(8L, 65536L, TRUE))
    # Drop the second value of 12 of the 24 sampled pairs. Exactly
    # half the pairs still have both values, enough for a full trial.
    second <- 2L + (0:12 * length(ids)) %/% 24L
    x <- replace(ids, second[1:12], NA_integer_)
    before <- rws_serialize(x, TRUE)
    Sys.unsetenv("RWS_DELTA")
    bytes <- rws_serialize(x, "balanced")
    expect_lt(length(bytes), length(before))
    expect_true(identical(rws_serialize(x, TRUE), bytes))
    expect_true(identical(written_bytes(x, TRUE), bytes))
    expect_true("delta" %in% written_blocks(bytes)$filter)
    expect_identical(rws_unserialize(bytes), x)
    expect_identical(.Call(rws:::r_rws_diagnostics, x)[["delta_blocks"]], 1)

    # Wide differences outside the sample must still rule out a delta block.
    jumps <- replace(ids, 5:6, c(-2147483647L, 2147483647L))
    plain <- rws_serialize(jumps, TRUE)
    expect_false("delta" %in% written_blocks(plain)$filter)
    expect_identical(rws_unserialize(plain), jumps)

    check_skipped <- function(y) {
      Sys.setenv(RWS_DELTA = 0)
      before <- rws_serialize(y, TRUE)
      Sys.unsetenv("RWS_DELTA")
      sampled <- rws_serialize(y, TRUE)
      expect_true(identical(sampled, before))
      expect_false("delta" %in% written_blocks(sampled)$filter)
      Sys.setenv(RWS_DELTA = 1)
      forced <- rws_serialize(y, TRUE)
      expect_lt(length(forced), length(sampled))
      expect_true("delta" %in% written_blocks(forced)$filter)
      expect_identical(rws_unserialize(sampled), y)
      expect_identical(rws_unserialize(forced), y)
      expect_false("delta" %in% written_blocks(rws_serialize(y, "fast"))$filter)
      Sys.unsetenv("RWS_DELTA")
      expect_true(identical(forced, rws_serialize(y, "compact")))
      1 - length(forced) / length(before)
    }

    # A first step of 200 makes both the sample and the full block need
    # eight bits per difference. This saves less than one eighth.
    small_gain <- replace(ids, 1L, ids[2] - 200L)
    expect_lt(check_skipped(small_gain), 1 / 8)

    # One more missing pair leaves too little evidence for a trial.
    check_skipped(replace(x, second[13], NA_integer_))

    # The full search also handles doubles and very small compressed blocks.
    check_skipped(as.double(ids))
    check_skipped(seq_len(65536L) * 11L)
  })
})

test_that("balanced samples byte alignment before comparing complete frames", {
  compression_test({
    set.seed(531)
    x <- as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 32768L, TRUE))
    y <- replace(x * 10, 1:512, 0)
    y[c(1511, 11111, 22001)] <- c(-0, NaN, NA_real_)
    check <- function(values, bits, align = TRUE) {
      Sys.setenv(RWS_ALIGN = 0)
      before <- rws_serialize(values, TRUE)
      Sys.setenv(RWS_ALIGN = 1)
      forced <- rws_serialize(values, TRUE)
      expect_lt(length(forced), length(before))
      expect_identical(file_header(forced), file_header(before))
      expect_identical(packings(values)$bits, bits)

      Sys.unsetenv("RWS_ALIGN")
      bytes <- rws_serialize(values, "balanced")
      expect_true(identical(bytes, if (align) forced else before))
      expect_true(identical(bytes, written_bytes(values, TRUE)))
      expect_true(identical(forced, rws_serialize(values, "compact")))
      expect_true(identical(rws_unserialize(bytes), values, num.eq = FALSE, single.NA = FALSE))
      expect_true(identical(rws_unserialize(forced), values, num.eq = FALSE, single.NA = FALSE))
    }
    check(x, 8)
    check(y, 16)

    # The 1 KiB sample may cover at most a quarter of the aligned codes.
    check(x[1:4095], 8, align = FALSE)
    check(x[1:4096], 8)
    check(y[1:2047], 16, align = FALSE)
    check(y[1:2048], 16)

    # A noisy prefix hides a saving that the full search finds.
    z <- replace(x, 1:1024, as.double(sample(0:59, 1024L, TRUE)))
    check(z, 8, align = FALSE)
  })
})

test_that("balanced samples related columns and skips short tables", {
  compression_test({
    set.seed(235)
    key <- sample.int(8192L, 65536L, TRUE)
    other <- sample.int(8192L, length(key), TRUE)
    id <- sample.int(20L, length(key), TRUE)
    cases <- list(
      linear = list(key, 3L * key),
      derived = list(key, key %% 100L),
      difference = list(key, other, key - other),
      lookup = list(letters[id], runif(20L)[id]),
      adjacent = list(cumsum(sample.int(7L, length(key), TRUE))),
      stride = list(as.double(key) * 3600)
    )
    for (method in names(cases)) {
      option <- switch(method, linear = "RWS_LINEAR", derived = "RWS_DERIVED", "RWS_PREDICT")
      x <- cases[[method]]
      short <- lapply(x, function(col) col[1:2048])
      plain <- rws_serialize(x, TRUE)
      small <- rws_serialize(short, TRUE)
      Sys.unsetenv(option)
      bytes <- rws_serialize(x, "balanced")
      expect_lt(length(bytes), length(plain))
      expect_gt(.Call(rws:::r_rws_diagnostics, x)[[method]], 0)
      expect_identical(bytes, written_bytes(x, TRUE))
      expect_identical(rws_unserialize(bytes), x)
      expect_identical(rws_serialize(short, TRUE), small)
      set_compression_switches("0", option)
    }
  })
})

test_that("short columns still advance the sampled prediction history", {
  compression_test({
    set.seed(236)
    id <- sample.int(20L, 65536L, TRUE)
    values <- runif(20L)[id]
    recent <- list(letters[id], runif(2048L), runif(4096L), runif(1024L), values)
    older <- append(recent, list(runif(4096L)), after = 4L)
    lookup <- function(x) .Call(rws:::r_rws_diagnostics, x)[["lookup"]]
    Sys.unsetenv("RWS_PREDICT")
    expect_gt(lookup(recent), 0)
    expect_identical(lookup(older), 0)
    expect_identical(rws_unserialize(rws_serialize(recent)), recent)
    Sys.setenv(RWS_PREDICT = 1)
    expect_gt(lookup(older), 0)
    expect_identical(rws_unserialize(rws_serialize(older)), older)
  })
})

test_that("the sampled length limit applies to each trailing block", {
  compression_test({
    set.seed(235)
    for (tail in 8191:8192) {
      n <- 32768L + tail
      key <- sample.int(8192L, n, TRUE)
      id <- sample.int(20L, n, TRUE)
      cases <- list(
        lookup = list(letters[id], runif(20L)[id]),
        linear = list(key, as.double(3L * key)),
        derived = list(key, as.double(key %% 100L))
      )
      for (method in names(cases)) {
        option <- switch(method, linear = "RWS_LINEAR", derived = "RWS_DERIVED", "RWS_PREDICT")
        Sys.unsetenv(option)
        x <- cases[[method]]
        expected <- if (tail == 8191L) 1 else 2
        expect_identical(.Call(rws:::r_rws_diagnostics, x)[[method]], expected)
        expect_identical(rws_unserialize(rws_serialize(x)), x)
        set_compression_switches("0", option)
      }
    }
  })
})

test_that("sampled prediction can reject a useful full trial", {
  compression_test({
    set.seed(2351)
    n <- 65536L
    check <- function(x, method, sampled = FALSE) {
      Sys.setenv(RWS_PREDICT = 0)
      plain <- rws_serialize(x)
      Sys.unsetenv("RWS_PREDICT")
      trial <- rws_serialize(x)
      if (sampled) {
        expect_gt(.Call(rws:::r_rws_diagnostics, x)[[method]], 0)
        expect_lt(length(trial), length(plain))
      } else {
        expect_identical(trial, plain)
      }
      expect_identical(rws_unserialize(trial), x)
      Sys.setenv(RWS_PREDICT = 1)
      full <- rws_serialize(x)
      expect_lt(length(full), length(plain))
      expect_gt(.Call(rws:::r_rws_diagnostics, x)[[method]], 0)
      expect_identical(rws_unserialize(full), x)
    }

    missed <- 1L + (0:32) * (n %/% 64L)
    walk <- cumsum(sample.int(5L, n, TRUE))
    check(replace(walk, missed, NA_integer_), "adjacent")
    a <- sample.int(2000L, n, TRUE)
    b <- sample.int(2000L, n, TRUE)
    check(list(a, b, replace(a - b, missed, NA_integer_)), "difference")

    a <- sample.int(4L, n, TRUE)
    b <- sample.int(4L, n, TRUE)
    d <- sample.int(4L, n, TRUE)
    pair <- a + 4L * (b - 1L)
    check(list(a, b, runif(16L)[pair]), "lookup", TRUE)
    check(list(a, b, d, runif(64L)[pair + 16L * (d - 1L)]), "lookup")

    # Fewer than half the 256 samples match. The full sample includes
    # three times as many unaffected rows.
    values <- runif(4L)[a]
    values[1L + (0:135) * (n %/% 256L)] <- runif(136L)
    check(list(a, values), "lookup")
  })
})

test_that("sampled linear limits hold when other column methods are enabled", {
  compression_test({
    set.seed(2352)
    key <- -sample.int(4096L, 32768L, TRUE)
    short <- key[1:2048]
    recent <- list(key, runif(1024L), runif(1024L), runif(1024L), 3L * key)
    older <- append(recent, list(runif(1024L)), after = 4L)
    linear <- function(x) .Call(rws:::r_rws_diagnostics, x)[["linear"]]
    for (radix in 0:1) {
      Sys.setenv(RWS_RADIX = radix)
      Sys.unsetenv("RWS_LINEAR")
      expect_gt(linear(recent), 0)
      expect_identical(rws_unserialize(rws_serialize(recent)), recent)
      for (x in list(older, list(short, 3L * short))) {
        Sys.unsetenv("RWS_LINEAR")
        expect_identical(linear(x), 0)
        expect_identical(rws_unserialize(rws_serialize(x)), x)
        Sys.setenv(RWS_LINEAR = 1)
        expect_gt(linear(x), 0)
        expect_identical(rws_unserialize(rws_serialize(x)), x)
      }
    }
  })
})

test_that("sampled derived prediction evicts older keys at 12 MiB", {
  compression_test({
    set.seed(2353)
    key <- sample.int(10000L, 32768L, TRUE)
    # A real 12 MiB literal fills the sampled budget on its own.
    x <- list(key, numeric(12L * 131072L), key %% 100L)
    Sys.unsetenv("RWS_DERIVED")
    expect_identical(.Call(rws:::r_rws_diagnostics, x)[["derived"]], 0)
    expect_identical(rws_unserialize(rws_serialize(x)), x)
    Sys.setenv(RWS_DERIVED = 1)
    expect_gt(.Call(rws:::r_rws_diagnostics, x)[["derived"]], 0)
    expect_identical(rws_unserialize(rws_serialize(x)), x)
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
      RWS_DOUBLE_DICTIONARY = sample(runif(5000L), 32768L, TRUE),
      # Each step flips just one bit. Small additive steps favour differences.
      RWS_XOR64 = 1 + Reduce(bitwXor, 2^sample(0:26, 32768, TRUE), accumulate = TRUE) * 2^-40,
      RWS_ORDERED = 1.7e9 + cumsum(rexp(32768, 10)),
      RWS_DELTA = cumsum(sample.int(8L, 65536L, TRUE)),
      RWS_PATCHES = counts,
      RWS_GRID = key * 0.1,
      RWS_PREDICT = as.double(sample.int(10000L, 32768L, TRUE)) * 3600,
      RWS_ALIGN = as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 65536L, TRUE)),
      RWS_LINEAR = list(key, as.double(2L * key)),
      RWS_DERIVED = list(key, key %% 100L),
      RWS_RADIX = list(clock(i), clock(j), as.double(i - j)),
      RWS_GROUP = list(group, runif(3000L)[group]),
      RWS_TEXT_ZSTD = paste(sample(c(letters, state.name), 40000, TRUE), collapse = " "),
      RWS_STRING_DELTAS = list(sprintf("key-%d", 1:20000), sprintf("key-%d", 20000:1)),
      RWS_LARGE_DICTIONARIES = sample(rep(sprintf("id-%05d", 1:5500), 11)),
      RWS_SCALES = signif(rlnorm(32768L, 0, 4), 3),
      RWS_DEDUP_PAYLOADS = list(noise, noise[]),
      RWS_MATRIX_ROWS = matrix(noise[1:1024], ncol = 8)[key[1:4096] %% 128L + 1L, ],
      RWS_RECORDS = lapply(1:2000, function(i) list(i, sample.int(100L, 5))),
      RWS_STRING_PLANES = sprintf("id-%07d", 1:20000),
      RWS_TEXT_PREFIX = strrep(paste(sample(letters, 2^18, TRUE), collapse = ""), 2)
    )
    expect_setequal(names(cases), compression_switches)
    if (!packs_decimals())
      cases$RWS_SCALES <- NULL
    for (option in names(cases)) {
      if (option == "RWS_GRID" && !packs_decimals())
        next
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
