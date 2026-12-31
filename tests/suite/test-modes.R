test_that("all writers accept the same modes and logical aliases", {
  scope_envvars(compression_switches)
  set.seed(132)
  key <- sample.int(4096L, 32768L, TRUE)
  values <- as.double(2L * key)
  values[1:5] <- c(NA_real_, NaN, -0, Inf, -Inf)
  x <- list(key, values, values, values[])
  env <- list2env(list(x = x))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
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
    expect_identical(bitwAnd(as.integer(bytes[flags_byte]), 1L), as.integer(mode != "none"))
    check(rws_unserialize(bytes))
    rws_write(x, file, mode)
    check(rws_read(file))
    workspace <- save_bytes(mode)
    reused <- mode != "none"
    expect_identical(has_feature(bytes, "payloads"), reused)
    expect_identical(has_feature(workspace, "payloads"), reused)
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

test_that("fast skips secondary outlier and subdivision searches", {
  scope_compression_test()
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

test_that("balanced needs two promising samples to split a block that did not pack", {
  scope_compression_test()
  set.seed(496)
  x <- random_doubles(32768L)
  for (n in c(8192L, 16384L)) {
    # One sample at the start of each quarter. Even the first quarter
    # alone would save space if split off, as compact mode shows.
    x[seq_len(n)] <- sample.int(100000L, n, TRUE)
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      whole <- any(written_blocks(bytes)$size == 2^18)
      expect_identical(whole, mode == "balanced" && n == 8192L)
      expect_identical(bytes, written_bytes(x, mode))
      expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
    }
  }
})

test_that("balanced tries integer differences on promising blocks", {
  scope_compression_test()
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

test_that("balanced samples byte alignment before comparing complete frames", {
  scope_compression_test()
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

test_that("compact aligns only blocks that other encodings have not made much smaller", {
  scope_compression_test()
  set.seed(531)
  x <- as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 32768L, TRUE))
  compact <- function(values) {
    bytes <- rws_serialize(values, "compact")
    expect_true(identical(rws_unserialize(bytes), values, num.eq = FALSE, single.NA = FALSE))
    bytes
  }

  # Dividing by the common stride beats padding from 9 bits or more to 16.
  strides <- x * 10
  ordinary <- compact(strides)
  expect_identical(compact_trials(strides)[["aligned_trials"]], 0)
  Sys.setenv(RWS_ALIGN = 1)
  aligned <- compact(strides)
  expect_lt(length(aligned), length(ordinary))
  expect_identical(compact_trials(strides)[["aligned_trials"]], 1)
  Sys.setenv(RWS_PREDICT = 1)
  predicted <- compact(strides)
  expect_lt(length(predicted), length(aligned))
  expect_identical(compact_trials(strides)[["aligned_trials"]], 0)

  # The lengths and values of runs shrink this block by far more than an
  # eighth, but not by as much as alignment, which has to come first.
  Sys.setenv(RWS_PREDICT = 0, RWS_ALIGN = 0)
  runs <- rep(x[1:2048], each = 16L)
  ordinary <- length(compact(runs))
  Sys.setenv(RWS_RLE = 1)
  lengths <- length(compact(runs))
  expect_lt(lengths, ordinary * 7 / 8)
  Sys.setenv(RWS_ALIGN = 1)
  expect_lt(length(compact(runs)), lengths)
})

test_that("compact aligns by the plan of the whole block, not that of its outliers", {
  scope_envvars(compression_switches)
  aligned <- c(0, 0)
  for (seed in 1:12) {
    set.seed(seed)
    common <- sample(0:699, 6L)
    x <- sample(0:699, 8192L, TRUE)
    x <- ifelse(runif(8192L) < 0.9, sample(common, 8192L, TRUE), x)
    # The values take 10 bits but for one outlier. With it, the whole block
    # takes 15 bits or 20, and padding 20 to 16 would cut the codes off.
    for (i in 1:2) {
      x[[4096]] <- c(30000, 1e6)[[i]]
      for (values in list(as.double(x), x / 10)) {
        bytes <- rws_serialize(values, "compact")
        expect_true(identical(rws_unserialize(bytes), values))
        aligned[[i]] <- aligned[[i]] + compact_trials(values)[["aligned_trials"]]
      }
    }
  }
  expect_gt(aligned[[1]], 0)
  expect_identical(aligned[[2]], 0)
})

test_that("compact aligns decimals after trials that write over their integers", {
  skip_if_not(packs_decimals())
  scope_compression_test()
  set.seed(531)
  x <- sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 32768L, TRUE) / 10

  Sys.setenv(RWS_ALIGN = 1)
  aligned <- rws_serialize(x, "compact")
  Sys.setenv(RWS_ALIGN = 0)
  expect_lt(length(aligned), length(rws_serialize(x, "compact")))

  Sys.unsetenv(compression_switches)
  bytes <- rws_serialize(x, "compact")
  expect_identical(compact_trials(x)[["aligned_trials"]], 1)
  expect_true(identical(bytes, aligned))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("balanced samples related columns and skips short tables", {
  scope_compression_test()
  set.seed(235)
  key <- sample.int(8192L, 65536L, TRUE)
  other <- sample.int(8192L, length(key), TRUE)
  id <- sample.int(20L, length(key), TRUE)
  cases <- list(
    difference = list(key, other, key - other),
    lookup = list(letters[id], runif(20L)[id]),
    adjacent = list(cumsum(sample.int(7L, length(key), TRUE))),
    stride = list(as.double(key) * 3600)
  )
  for (method in names(cases)) {
    x <- cases[[method]]
    short <- lapply(x, function(col) col[1:2048])
    plain <- rws_serialize(x, TRUE)
    small <- rws_serialize(short, TRUE)
    Sys.unsetenv("RWS_PREDICT")
    bytes <- rws_serialize(x, "balanced")
    expect_lt(length(bytes), length(plain))
    expect_gt(.Call(rws:::r_rws_diagnostics, x)[[method]], 0)
    expect_identical(bytes, written_bytes(x, TRUE))
    expect_identical(rws_unserialize(bytes), x)
    expect_identical(rws_serialize(short, TRUE), small)
    Sys.setenv(RWS_PREDICT = 0)
  }
})

test_that("short columns still advance the sampled prediction history", {
  scope_compression_test()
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

test_that("sampled lookup keeps repeated fractional keys across skipped keys", {
  scope_compression_test()
  set.seed(240)
  id <- sample.int(20L, 65536L, TRUE)
  x <- list(id + 0.125, runif(length(id)), rnorm(20L)[id])
  Sys.unsetenv("RWS_PREDICT")
  expect_gt(.Call(rws:::r_rws_diagnostics, x)[["lookup"]], 0)
  expect_identical(rws_unserialize(rws_serialize(x)), x)
})

test_that("a writer converts no key for the blocks that are coded with it", {
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(253)
  stats <- function(x) .Call(rws:::r_rws_diagnostics, x)
  n <- 131072L
  noise <- replicate(6L, sample.int(5000L, n, TRUE), simplify = FALSE)
  expect_identical(stats(noise)[["predict_key_rows"]], 0)

  # A data.table lends its columns too.
  table <- structure(noise, class = "data.table")
  expect_identical(stats(table)[["predict_key_rows"]], 0)

  # Only the last key is useful. Each block makes the codes of its own rows.
  id <- sample.int(20L, n, TRUE)
  x <- c(noise, list(id, runif(20L)[id]))
  counts <- stats(x)
  expect_gt(counts[["lookup"]], 1)
  expect_identical(counts[["predict_key_rows"]], 0)
  expect_identical(rws_unserialize(rws_serialize(x)), x)

  # A difference takes the codes of each block from the two vectors.
  # First use of a pair on a later block must include the row offset.
  a <- noise[[1L]]
  b <- noise[[2L]]
  difference <- list(a, b, replace(a - b, seq_len(n / 2), 0L))
  counts <- stats(difference)
  expect_gt(counts[["difference"]], 0)
  expect_identical(counts[["predict_key_rows"]], 0)
  expect_identical(rws_unserialize(rws_serialize(difference)), difference)

  # The full history of compact mode leaves its keys in their vectors
  # as well.
  Sys.setenv(RWS_PREDICT = 1)
  expect_identical(stats(noise)[["predict_key_rows"]], 0)
  expect_identical(stats(difference)[["predict_key_rows"]], 0)
  counts <- stats(x)
  expect_gt(counts[["lookup"]], 1)
  expect_identical(counts[["predict_key_rows"]], 0)
})

test_that("missing values alone do not qualify a fractional key", {
  scope_compression_test(on = "RWS_PREDICT")
  # A callback forces the writer to finish pending keys.
  key_rows <- function(x) .Call(rws:::r_rws_diagnostics, list(x, calls_back()))[["predict_key_rows"]]
  x <- seq_len(65536L) + 0.125
  sample_rows <- 1L + (0:255) * 256L
  for (missing in list(NA_real_, NaN)) {
    x[sample_rows[1:12]] <- missing
    expect_identical(key_rows(x), 0)
    x[sample_rows[1:3]] <- 0.25
    expect_identical(key_rows(x), 65536)
  }
})

test_that("the sampled length limit applies to each trailing block", {
  scope_compression_test()
  set.seed(235)
  for (tail in 8191:8192) {
    n <- 32768L + tail
    id <- sample.int(20L, n, TRUE)
    Sys.unsetenv("RWS_PREDICT")
    x <- list(letters[id], runif(20L)[id])
    expected <- if (tail == 8191L) 1 else 2
    expect_identical(.Call(rws:::r_rws_diagnostics, x)[["lookup"]], expected)
    expect_identical(rws_unserialize(rws_serialize(x)), x)
  }
})

test_that("sampled prediction can reject a useful full trial", {
  scope_compression_test()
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

  sample_rows <- 1L + (0:63) * (n %/% 64L)
  walk <- cumsum(sample.int(5L, n, TRUE))
  # Adjacent trials need 48 hits. Column differences need only 24.
  check(replace(walk, sample_rows[1:16], NA_integer_), "adjacent", TRUE)
  check(replace(walk, sample_rows[1:17], NA_integer_), "adjacent")
  a <- sample.int(2000L, n, TRUE)
  b <- sample.int(2000L, n, TRUE)
  check(list(a, b, replace(a - b, sample_rows[1:40], NA_integer_)), "difference", TRUE)
  check(list(a, b, replace(a - b, sample_rows[1:41], NA_integer_)), "difference")

  a <- sample.int(4L, n, TRUE)
  b <- sample.int(4L, n, TRUE)
  d <- sample.int(4L, n, TRUE)
  # The second column is predictable, but already takes two bits per value.
  check(list(a, 5L - a), "lookup")
  pair <- a + 4L * (b - 1L)
  check(list(a, b, runif(16L)[pair]), "lookup", TRUE)
  check(list(a, b, d, runif(64L)[pair + 16L * (d - 1L)]), "lookup")

  # Fewer than half the 256 samples match. The full sample includes
  # three times as many unaffected rows.
  values <- runif(4L)[a]
  values[1L + (0:135) * (n %/% 256L)] <- runif(136L)
  check(list(a, values), "lookup")
})

test_that("compact enables every size optimization by default", {
  scope_envvars(compression_switches)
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
  frame <- data.frame(id = key, value = noise)
  named <- cbind(frame, name = state.name[key %% 50L + 1L], stringsAsFactors = FALSE)
  source("fixtures/values.R", local = TRUE)
  cases <- list(
    RWS_COLUMN_ORDER = fixture_column_order(),
    RWS_TIMESTAMPS = fixture_timestamps(),
    RWS_DATES = fixture_dates(),
    RWS_DIGITS = fixture_digits()$padded,
    RWS_PARTITIONS = fixture_partitions()$scattered,
    RWS_ADJACENT = fixture_adjacent(),
    RWS_DECIMAL_PREDICTION = fixture_decimal_prediction(),
    RWS_PALETTE = sample(runif(1000L), 32768L, TRUE),
    RWS_ORDERED = 1.7e9 + cumsum(rexp(32768, 10)),
    RWS_FLOAT32 = as_float32((28000L + cumsum(key %% 21L - 10L)) / 100),
    # Rows that jump and columns that change little, as in a grid with
    # time first.
    RWS_FLOAT32_STRIDES = matrix(as_float32(as.vector(28000L + outer(key[1:64], 3L * 1:512, "+") + key %% 5L) / 100), 64L),
    RWS_FLOAT32_LATTICE = as_float32((2800L + cumsum(key %% 21L - 10L)) / 10),
    RWS_DELTA = cumsum(sample.int(8L, 65536L, TRUE)),
    RWS_PATCHES = counts,
    RWS_DOMINANT = replace(numeric(length(noise)), noise > 0.95, noise[noise > 0.95]),
    RWS_RLE = rep(key[1:3000], each = 9L),
    RWS_GRID = key * 0.1,
    RWS_PREDICT = as.double(sample.int(10000L, 32768L, TRUE)) * 3600,
    RWS_ALIGN = as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 65536L, TRUE)),
    RWS_LINEAR = list(key, as.double(2L * key)),
    RWS_DERIVED = list(key, key %% 100L),
    RWS_MISSING_TERMS = list(replace(noise, noise < 0.25, NA_real_), key, replace(noise, noise < 0.25, NA_real_) - key),
    RWS_CHANGES = list(noise, replace(noise, noise > 0.99, NA_real_)),
    RWS_LOG = list(noise + 1, diff(log(noise + 1))),
    RWS_RADIX = list(clock(i), clock(j), as.double(i - j)),
    RWS_GROUP_LOOKUP = list(group, noise[1:3000][group]),
    RWS_ROW_MAPS = list(frame, frame[-1L, ]),
    RWS_STRING_ROW_MAPS = list(named, named[-1L, ]),
    RWS_HEX = hex_keys(5000L),
    RWS_TEXT_ZSTD = paste(sample(c(letters, state.name), 40000, TRUE), collapse = " "),
    RWS_STRING_DELTAS = list(sprintf("key-%d", 1:20000), sprintf("key-%d", 20000:1)),
    RWS_LARGE_DICTIONARIES = sample(rep(sprintf("id-%05d", 1:5500), 11)),
    RWS_SCALES = signif(rlnorm(32768L, 0, 4), 3),
    RWS_DEDUP_PAYLOADS = list(noise, noise[]),
    RWS_TRANSPOSE = list(matrix(noise, 128), t(matrix(noise, 128))),
    RWS_MISSING_MASKS = list(replace(key, noise < 0.25, NA_integer_), replace(i, noise < 0.25, NA_integer_)),
    RWS_MATRIX_ROWS = matrix(noise[1:1024], ncol = 8)[key[1:4096] %% 128L + 1L, ],
    RWS_SHARED_DICTIONARIES = list(sample(rep(noise[1:4096], 4)), sample(rep(noise[1:4096], 4))),
    RWS_MATRIX_SELECTIONS = list(matrix(rev(noise), 128), matrix(rev(noise), 128)[1:100, ]),
    RWS_QR = qr(cbind(1, key[1:4096] %% 2L, key[1:4096] %% 97L, round(noise[1:4096], 2)))$qr,
    RWS_QR_LOOKUPS = fixture_qr_lookups()$plain,
    RWS_FIT = fixture_fit()$plain,
    RWS_GLM = fixture_glm()$inverse,
    RWS_PRODUCTS = fixture_products()[c("counts", "loadings", "plain")],
    RWS_PREDICTIONS = fixture_predictions()[c("fit", "data", "held")],
    RWS_CONTEXTS = data.frame(test = key %% 40L, unit = ifelse(noise < 0.9, key %% 40L %% 7L, key %% 7L)),
    RWS_CONTEXT_STEPS = data.frame(start = 1.7e9 + cumsum(60 * (key %% 7L)), end = 1.7e9 + cumsum(60 * (key %% 7L)) + key %% 300L),
    RWS_RECORDS = lapply(1:2000, function(i) list(i, sample.int(100L, 5))),
    RWS_STRING_PLANES = sprintf("id-%07d", 1:20000),
    RWS_TEXT_PREFIX = strrep(paste(sample(letters, 2^18, TRUE), collapse = ""), 2)
  )
  expect_setequal(names(cases), compression_switches)
  if (!packs_decimals())
    cases[c("RWS_SCALES", "RWS_FLOAT32_LATTICE")] <- NULL
  if (!replays_qr() || !own_blas())
    cases$RWS_QR <- NULL
  if (!replays_qr())
    cases[c("RWS_QR_LOOKUPS", "RWS_FIT")] <- NULL
  if (!computes_glm())
    cases$RWS_GLM <- NULL
  if (!qr_roundings()[["twice"]])
    cases[c("RWS_PRODUCTS", "RWS_PREDICTIONS")] <- NULL
  if (!computes_logarithms())
    cases$RWS_LOG <- NULL
  # A one-column row dictionary finds these values too, since they
  # repeat far apart. Without it, each switch still has to pay.
  overlapping <- c("RWS_PREDICT", "RWS_MISSING_MASKS")
  # and these strings are written as the numbers in them
  digits <- c("RWS_LARGE_DICTIONARIES", "RWS_STRING_DELTAS", "RWS_STRING_PLANES")
  # and contexts take these values from their groups in fewer bytes
  grouped <- "RWS_GROUP_LOOKUP"
  for (option in names(cases)) {
    if (option %in% c("RWS_GRID", "RWS_DECIMAL_PREDICTION", "RWS_MISSING_TERMS") && !packs_decimals())
      next
    if (option %in% overlapping)
      Sys.setenv(RWS_MATRIX_ROWS = 0)
    if (option %in% digits)
      Sys.setenv(RWS_DIGITS = 0)
    if (option %in% grouped)
      Sys.setenv(RWS_CONTEXTS = 0)
    x <- cases[[option]]
    bytes <- rws_serialize(x, "compact")
    set_compression_switches("0", option)
    without <- rws_serialize(x, "compact")
    Sys.unsetenv(c(option, "RWS_MATRIX_ROWS", "RWS_DIGITS", "RWS_CONTEXTS"))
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

test_that("a wrapper changing a compression switch affects only subsequent writes", {
  scope_compression_test()
  wrap <- function(x) {
    Sys.setenv(RWS_PALETTE = "0")
    NULL
  }
  set_wrapper("change_palette", wrap, identity)

  set.seed(27)
  x <- list(structure(list(), class = "change_palette"), sample(runif(1000L), 32768L, TRUE))
  filters <- function() written_blocks(rws_serialize(x, "balanced"))$filter

  Sys.setenv(RWS_PALETTE = "1")
  expect_true("palette" %in% filters())
  expect_identical(Sys.getenv("RWS_PALETTE"), "0")
  expect_false("palette" %in% filters())
})
