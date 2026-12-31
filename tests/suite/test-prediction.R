source("fixtures/values.R", local = TRUE)

test_that("byte alignment can help Zstandard without changing the format", {
  scope_compression_test()
  set.seed(531)
  x <- as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), 65536, TRUE))
  compare <- function(values, bits, method = NULL) {
    Sys.setenv(RWS_ALIGN = 0, RWS_PREDICT = 0)
    before <- rws_serialize(values, TRUE)
    Sys.setenv(RWS_ALIGN = 1)
    aligned <- rws_serialize(values, TRUE)
    expect_lt(length(aligned), length(before))
    expect_identical(file_header(aligned), file_header(before))
    expect_identical(utils::tail(packings(values)$bits, 2), rep(bits, 2))
    expect_true(identical(rws_unserialize(aligned), values, num.eq = FALSE, single.NA = FALSE))
    expect_serialized_as_written(values, TRUE)

    Sys.setenv(RWS_ALIGN = 0, RWS_PREDICT = 1)
    predicted <- rws_serialize(values, TRUE)
    Sys.setenv(RWS_ALIGN = 1)
    both <- rws_serialize(values, TRUE)
    blocks <- written_blocks(both)
    if (is.null(method)) {
      expect_lt(length(aligned), length(predicted))
      expect_true(identical(both, aligned))
      expect_identical(blocks$bits[blocks$filter == "pack"], rep(bits, 2))
    } else {
      expect_lt(length(predicted), length(aligned))
      expect_true(identical(both, predicted))
      at <- blocks$payload[blocks$filter == "predict"]
      expect_identical(as.integer(both[at]), rep(method, 2))
    }
    expect_true(identical(rws_unserialize(both), values, num.eq = FALSE, single.NA = FALSE))
    expect_serialized_as_written(values, TRUE)
  }
  compare(x, 8)
  compare(x * 10, 16, 1L)                # common stride
  compare(list(as.integer(x), x), 8, 3L) # keyed lookup
  Sys.unsetenv("RWS_PREDICT")
  expect_compressed_roundtrip(replace(x, c(2L, 15L), c(NA_real_, -0)))
})

check_prediction <- function(x, method) {
  Sys.setenv(RWS_PREDICT = 0)
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(x, TRUE)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_gt(stats[[method]], 0)
  expect_lt(length(bytes), length(before))
  expect_identical(sum(stats[c("adjacent", "stride", "difference", "lookup")]), stats[["predict_blocks"]])
  expect_identical(sum(stats[grepl("_bytes$", names(stats))]), length(without_digest(bytes)) - as.numeric(length(file_header(bytes))))
  blocks <- written_blocks(bytes)
  expect_identical(sum(blocks$written[blocks$filter == "predict"]), stats[["predict_bytes"]])
  expect_serialized_as_written(x, TRUE)
  Sys.unsetenv("RWS_PREDICT")
  y <- rws_unserialize(bytes)
  expect_true(identical(x, y, num.eq = FALSE, single.NA = FALSE))
  bytes <- set_features(bytes, "predict", value = FALSE)
  expect_error(rws_unserialize(redigest(bytes)), "unknown block filter")
  y
}

test_that("scaled and adjacent values retain signs, skips and block boundaries", {
  scope_compression_test()
  set.seed(532)
  x <- cumsum(sample(0:2, 131103, TRUE))
  x[c(1, 200, 65536, 65537)] <- NA_integer_
  check_prediction(x, "adjacent")
  times <- as.double(sample.int(10000L, 65539, TRUE)) * 3600
  times[seq(2, length(times), by = 2)] <- -times[seq(2, length(times), by = 2)]
  for (special in list(NA_real_, -0, NaN, Inf, pi, -2147483648)) {
    times[c(1, 32768, 32769)] <- special
    check_prediction(times, "stride")
  }

  a <- sample.int(2000L, 65539, TRUE)
  b <- sample.int(2000L, 65539, TRUE)
  check_prediction(list(a, b, replace(a - b, 3, NA_integer_)), "difference")
  check_prediction(list(as.double(a), as.double(b), as.double(a - b)), "difference")

  # The reserved residual pattern must disqualify a trial.
  x[1:2] <- c(1L, -2147483647L)
  Sys.setenv(RWS_PREDICT = 1)
  expect_compressed_roundtrip(x)
  expect_compressed_roundtrip(random_doubles(65536))
})

test_that("compact prediction skips weak differences and keeps useful ones", {
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(836)
  check <- function(a, b, target, expected) {
    x <- list(a, b, target)
    expect_identical(compact_trials(x)[["difference_trials"]], as.double(expected))
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    blocks <- written_blocks(bytes)
    methods <- bytes[blocks$payload[blocks$filter == "predict"]]
    expect_identical(as.raw(2) %in% methods, expected)
  }

  n <- 8192L
  a <- sample.int(1000000L, n, TRUE)
  b <- sample.int(1000000L, n, TRUE)
  check(a, b, sample.int(1000000L, n, TRUE), FALSE)

  # The keys retain only the low 16 bits. The high bits left in the
  # residual and a common offset still compress well.
  check(a, b, a - b + sample(0:1, n, TRUE), TRUE)
  check(a, b, a - b + 10000L, TRUE)

  # Only the first eighth varies. No pair of rows a third of the
  # block apart gives two nonmissing values in the first case, and
  # most pairs are two zeros in the second.
  a <- as.double(a %% 65536L)
  b <- as.double(b %% 65536L)
  rows <- 1025L:n
  check(a, b, replace(a - b, rows, NA_real_), TRUE)
  b[rows] <- a[rows]
  check(a, b, a - b, TRUE)

  # A constant first block leaves just the tail. The shortest block
  # tried for a filter has 4,096 bytes, or 512 doubles.
  Sys.setenv(RWS_PREDICT = 1)
  key <- numeric(32768L)
  for (size in 511:512) {
    rows <- seq_len(size)
    check(c(key, a[rows]), c(key, b[rows]), c(key, a[rows] - b[rows]), size == 512L)
  }
})

test_that("compact differences need hits on three eighths of the gaps", {
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(836)
  n <- 8192L
  b <- sample.int(1000L, n, TRUE)
  # Eight sampled values differ from their distant partners. The
  # other 56 pairs are zeros, correctly predicted but uninformative.
  rows <- 1L + 128L * 0:7
  values <- integer(n)
  values[rows] <- seq_along(rows)
  trials <- function(hits) {
    a <- b
    at <- rows[seq_len(hits)]
    a[at] <- b[at] + values[at]
    compact_trials(list(a, b, values))[["difference_trials"]]
  }
  expect_identical(trials(2L), 0)
  expect_identical(trials(3L), 1)

  # Measuring the literal against a context encoding should not
  # count the trial a second time.
  Sys.setenv(RWS_CONTEXTS = 1)
  a <- sample.int(1000L, n, TRUE)
  stats <- compact_trials(data.frame(a, b, value = a - b))
  expect_gt(stats[["measured_blocks"]], 0)
  expect_identical(stats[["difference_trials"]], 1)
})

test_that("a residual that would read as missing disqualifies an otherwise winning trial", {
  scope_compression_test(RWS_PREDICT = 1)
  set.seed(532)
  # Residuals are made 256 at a time, and those of the last 65 rows of this
  # one block apart.
  n <- 32065L
  a <- sample.int(2000L, n, TRUE)
  b <- sample.int(2000L, n, TRUE)
  a[c(5L, n)] <- b[c(5L, n)] + 1L
  steps <- cumsum(sample(0:2, n, TRUE))
  steps[c(4:6, n - 1L, n)] <- 1L
  cases <- list(
    difference = function(y) list(a, b, y),
    difference = function(y) list(as.double(a), as.double(b), as.double(y)),
    adjacent = function(y) list(y)
  )
  for (i in seq_along(cases)) {
    method <- names(cases)[i]
    y <- if (method == "difference") a - b else steps
    trials <- function(y) .Call(rws:::r_rws_diagnostics, cases[[i]](y))[[method]]
    for (row in c(5L, n)) {
      # one more has a residual of its own, and a missing value has none
      expect_gt(trials(replace(y, row, -2147483646L)), 0)
      if (method == "difference")
        expect_gt(trials(replace(y, row, NA_integer_)), 0)
      collides <- replace(y, row, -2147483647L)
      expect_identical(trials(collides), 0)
      for (mode in c("balanced", "compact")) {
        for (value in list(collides, replace(collides, 7L, NA_integer_))) {
          x <- cases[[i]](value)
          expect_identical(rws_unserialize(rws_serialize(x, mode)), x)
        }
      }
    }
  }
})

test_that("tuple keys preserve exceptions, dictionary ids, sharing and attributes", {
  scope_compression_test()
  set.seed(533)
  n <- 131075L
  a <- sample.int(5L, n, TRUE)
  b <- sample.int(5L, n, TRUE)
  third <- sample.int(5L, n, TRUE)
  id <- a + 5L * (b - 1L) + 25L * (third - 1L)
  values <- runif(125)[id]
  values[c(1, 10, 32769, 65536, 70000, n)] <- c(-0, NA_real_, NaN, -NaN, Inf, -Inf)
  attr(values, "key") <- a
  x <- list(a, c(letters[1:4], NA_character_)[b], as.double(third), values, values, values[])
  # Inspect the first values column in isolation from its later copies.
  # Method 3 uses the integer, dictionary and double keys, oldest first.
  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(x[1:4], TRUE)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[match("predict", blocks$filter)]
  expect_identical(bytes[at + 0:3], as.raw(c(3, 3, 2, 1)))

  y <- check_prediction(x, "lookup")
  expect_true(same_object(y[[4]], y[[5]]))
  expect_false(same_object(y[[4]], y[[6]]))
  expect_true(same_object(y[[1]], attr(y[[4]], "key")))

  # The integer and its high-bit variant share a 16-bit key.
  key <- a + sample(c(0L, 65536L), n, TRUE, prob = c(0.99, 0.01))
  check_prediction(list(key, as.integer(key %% 463L)), "lookup")

  path <- tempfile()
  on.exit(unlink(path), add = TRUE)
  Sys.setenv(RWS_PREDICT = 1)
  rws_save(path, envir = list2env(list(x = x, y = values)), compress = TRUE)
  Sys.unsetenv("RWS_PREDICT")
  out <- new.env()
  rws_load(path, envir = out)
  expect_true(same_object(out$x[[4]], out$y))
  expect_true(identical(x, out$x, num.eq = FALSE, single.NA = FALSE))
})

test_that("lookup resolves target collisions and keeps the first equally good key", {
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(541)
  # Keep the high word fixed. After mixing it into the low word,
  # the low words are multiples of 196418 and the high 14 bits of
  # all 16 products give slot 8108. Conflating these targets would
  # make the unrelated binary key win.
  high <- 0x3ff00000
  words <- as.integer(rbind(bitwXor(high, 196418L * (0:15)), high))
  values <- readBin(writeBin(words, raw(), endian = "little"), "double", 16L, endian = "little")
  id <- sample.int(16L, 16384L, TRUE)
  target <- values[id]

  # Both samples include this row. Make both good keys miss so the
  # first falls short of the early return and the other ties it.
  target[16321L] <- values[id[16321L] %% 16L + 1L]
  x <- list(id, id + 100L, sample.int(2L, length(id), TRUE), target)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    blocks <- written_blocks(bytes)
    at <- utils::tail(blocks$payload[blocks$filter == "predict"], 1L)
    expect_identical(bytes[at + 0:3], as.raw(c(3, 2, 0, 0)))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("compact lookup stops when too few targets can repeat", {
  scope_compression_test(RWS_PREDICT = 1)
  # The constant key misses all 64 alternating targets. Only 256
  # repeats remain, enough to tie the threshold but never beat it.
  # Counting all remaining rows would keep scoring until the end.
  target <- c(rep(1:2, 160L), 321:1024)
  key <- target
  key[1:64] <- 0L
  stats <- .Call(rws:::r_rws_diagnostics, list(key, target))
  expect_gt(stats[["lookup_rows_skipped"]], 0)
})

test_that("compact lookup keeps a triple that wins late in the sample", {
  scope_compression_test(RWS_PREDICT = 1)
  set.seed(537)
  n <- 32768L
  a <- sample.int(4L, n, TRUE)
  b <- sample.int(4L, n, TRUE)
  key <- sample.int(4L, n, TRUE)
  id <- a + 4L * (b - 1L) + 16L * (key - 1L)
  values <- runif(64L)[id]

  # The newest key alone predicts the first three quarters. The
  # triple needs the last quarter to make up for its extra misses.
  first <- seq_len(3L * n / 4L)
  values[first] <- runif(4L)[key[first]]
  x <- list(a, b, key, values)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_gt(stats[["lookup_rows_skipped"]], 0)
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  at <- utils::tail(blocks$payload[blocks$filter == "predict"], 1L)
  expect_identical(bytes[at + 0:3], as.raw(c(3, 3, 2, 1)))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a third key joins the best pair wherever it comes among the keys", {
  scope_compression_test(RWS_PREDICT = 1)
  set.seed(1)
  n <- 32768L
  for (minor in 1:3) {
    # Two keys give a value for most rows, and the third changes the rest.
    # A reader takes the keys of a tuple from the oldest to the newest only.
    keys <- replicate(3L, sample.int(8L, n, TRUE), simplify = FALSE)
    keys[[minor]] <- sample.int(3L, n, TRUE, prob = c(0.8, 0.1, 0.1))
    id <- do.call(paste, keys)
    x <- c(keys, list(runif(192L)[match(id, unique(id))]))
    bytes <- rws_serialize(x, "compact")
    blocks <- written_blocks(bytes)
    at <- utils::tail(blocks$payload[blocks$filter == "predict"], 1L)
    expect_identical(bytes[at + 0:3], as.raw(c(3, 3, 2, 1)))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a third key joins a pair that predicts nothing without it", {
  scope_compression_test(RWS_PREDICT = 1)
  set.seed(1)
  # Compact mode samples every 32nd row, which go through the combinations
  # of three keys in turn. Where two keys last had the same values, the third
  # then had the other one.
  n <- 32768L
  row <- sample.int(8L, n, TRUE)
  row[seq(1L, n, 32L)] <- 1:8
  keys <- as.list(expand.grid(1:2, 1:2, 1:2)[row, ])
  x <- c(unname(keys), list(runif(8L)[row]))
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  at <- utils::tail(blocks$payload[blocks$filter == "predict"], 1L)
  expect_identical(bytes[at + 0:3], as.raw(c(3, 3, 2, 1)))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a third key is added to the best pair only", {
  scope_compression_test(RWS_PREDICT = 1)
  set.seed(1)
  # The three oldest keys give every value, though any two of them only one
  # in four. The newest gives most, so the best pair has it, and the search
  # does not go through the triples without that pair.
  n <- 32768L
  keys <- replicate(3L, sample.int(4L, n, TRUE), simplify = FALSE)
  id <- keys[[1L]] + 4L * (keys[[2L]] - 1L) + 16L * (keys[[3L]] - 1L)
  most <- ifelse(runif(n) < 0.95, id, sample.int(64L, n, TRUE))
  x <- c(keys, list(most, runif(64L)[id]))
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  at <- utils::tail(blocks$payload[blocks$filter == "predict"], 1L)
  expect_identical(bytes[at], as.raw(3))
  expect_true(as.raw(1) %in% bytes[at + 1:3])
  expect_identical(rws_unserialize(bytes), x)
})

test_that("prediction competes with subdivision in both compression modes", {
  scope_compression_test()
  set.seed(98)
  key <- sample.int(31L, 65536, TRUE)
  values <- key + rep(c(0L, 1000000L), each = 32768)
  pair <- list(key, values)
  for (mode in list(TRUE, "compact")) {
    Sys.setenv(RWS_PREDICT = 0)
    split <- rws_serialize(values, mode)
    before <- rws_serialize(pair, mode)
    expect_identical(sum(written_blocks(before)$size == 32768), 8L)

    # The two ranges pack separately until the key makes a single
    # lookup cheaper. Trying the split must preserve the method byte.
    Sys.setenv(RWS_PREDICT = 1)
    expect_true(identical(rws_serialize(values, mode), split))
    bytes <- rws_serialize(pair, mode)
    expect_lt(length(bytes), length(before))
    blocks <- written_blocks(bytes)
    expect_identical(bytes[blocks$payload[blocks$filter == "predict"]], as.raw(3))
    expect_identical(rws_unserialize(bytes), pair)
    expect_serialized_as_written(pair, mode)
  }
  # The losing split leaves one key, followed by its attribute key.
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  attribute_key <- sample.int(16L, length(key), TRUE)
  attr(values, "key") <- attribute_key
  dependent <- runif(16L)[attribute_key]
  copy <- as.integer(values)
  # Only key, values, its attribute and dependent should move earlier.
  earlier <- sample.int(31L, 8192L, TRUE)
  later <- list(earlier, key, values, copy, dependent, runif(31L)[earlier])
  bytes <- rws_serialize(later)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(bytes[at + 1L], as.raw(c(1, 1, 1, 5)))
  expect_identical(bytes, written_bytes(later, TRUE))
  expect_identical(rws_unserialize(bytes), later)
  expect_identical(.Call(rws:::r_rws_diagnostics, pair)[["lookup"]], 1)
})

test_that("leading constants leave key selection to the first varying block", {
  scope_compression_test()
  set.seed(535)
  n <- 32768L
  key <- sample.int(32L, 2L * n, TRUE)
  values <- c(numeric(n), runif(32)[key[n + seq_len(n)]])
  x <- list(key, values)
  check_prediction(x, "lookup")
  Sys.setenv(RWS_PREDICT = 1)
  blocks <- written_blocks(rws_serialize(x, TRUE))
  blocks <- blocks[blocks$size == 2^18, ]
  expect_identical(utils::tail(blocks$filter, 2), c("pack", "predict"))
  expect_identical(utils::tail(blocks$bits, 2)[1], 0)
})

test_that("compact uses contexts for keys with few sampled repeats", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  set.seed(765)
  key <- sample.int(4000L, 65536L, TRUE)
  for (value in list(runif(4000L)[key], sprintf("type%04d", key))) {
    x <- list(key, value)
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(bytes, "contexts"))
    expect_identical(rws_unserialize(bytes), x)

    # Too few keys repeat in the sample for a block lookup.
    Sys.setenv(RWS_CONTEXTS = 0)
    blocks <- rws_serialize(x, "compact")
    expect_false(has_feature(blocks, "predict"))
    expect_lt(length(bytes), length(blocks))
    expect_identical(rws_unserialize(blocks), x)
    Sys.unsetenv("RWS_CONTEXTS")
  }
})

test_that("lookup samples the oldest dictionary key at the first varying block", {
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(536)
  start <- 32768L
  n <- start + 8193L
  id <- sample.int(16L, n, TRUE)
  values <- runif(16L)[id]
  values[seq_len(start)] <- 0

  # Fill every slot with an equal-length key. Only the dictionary
  # predicts the short block after the leading constant doubles.
  noise <- replicate(19L, sample.int(1000L, n, TRUE), simplify = FALSE)
  for (mode in c("compact", "balanced")) {
    slots <- if (mode == "compact") 20L else 4L
    x <- c(list(letters[id]), noise[seq_len(slots - 1L)], list(values))
    bytes <- rws_serialize(x, mode)
    blocks <- written_blocks(bytes)
    at <- utils::tail(blocks$payload[blocks$filter == "predict"], 1L)
    expect_identical(bytes[at + 0:3], as.raw(c(3, slots, 0, 0)))
    expect_identical(readBin(bytes[at + 4:7], integer(), n = 1L), start)
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("only the last twenty eligible literal payloads supply keys", {
  scope_compression_test()
  set.seed(536)
  key <- sample.int(10L, 4096, TRUE)
  values <- runif(10)[key]
  # Fill the history before inserting the only equal-length key.
  earlier <- lapply(1:20, function(i) integer(1024 + i))
  later <- lapply(1:20, function(i) integer(4096 + i))
  retained <- c(earlier, list(key), later[1:19], list(values))
  evicted <- c(earlier, list(key), later, list(values))
  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(retained, TRUE)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  expect_length(at, 1L)
  expect_identical(bytes[at + 0:3], as.raw(c(3, 20, 0, 0)))
  expect_identical(rws_unserialize(bytes), retained)
  expect_identical(.Call(rws:::r_rws_diagnostics, evicted)[["lookup"]], 0)
  expect_compressed_roundtrip(evicted)

  # Referencing a prior literal does not insert another key.
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  repeated <- c(earlier, list(key), later[1:19], list(later[[5]][], values))
  bytes <- rws_serialize(repeated, TRUE)
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(.Call(rws:::r_rws_diagnostics, repeated)[["lookup"]], 1)
  expect_identical(rws_unserialize(bytes), repeated)
  expect_serialized_as_written(repeated, TRUE)
})

test_that("the reader leaves a key in its vector until other code could change it", {
  scope_compression_test()
  set.seed(537)
  key <- sample.int(10L, 4096, TRUE)
  values <- runif(10)[key]
  unrelated <- lapply(1:25, function(i) sample.int(1000L, 2048L + i, TRUE))
  trigger <- structure(1L, class = "rws_read_handover")
  set_wrapper("rws_read_handover", unclass, function(value) structure(value, class = "rws_read_handover"))

  # How many vectors the reader still holds at the end, each for a key
  # that it has not converted.
  holds <- function(x, predicted = TRUE) {
    Sys.setenv(RWS_PREDICT = 1)
    bytes <- rws_serialize(x, TRUE)
    Sys.unsetenv("RWS_PREDICT")
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    expect_identical(any(as.integer(bytes[at]) == 3L), predicted)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    read_holds(bytes)
  }

  # The values are predicted from the key, whose codes are made a block at
  # a time: it is held as the others are, which nothing is predicted from.
  expect_identical(holds(list(key, values)), 2)
  expect_identical(holds(c(list(key), unrelated[1:3], list(values))), 5)

  # A file without a predicted block has no history of keys.
  expect_identical(holds(c(list(key), unrelated[1:3]), predicted = FALSE), 0)

  # A key that leaves the history of twenty lets go of its vector.
  expect_identical(holds(c(list(key, values), unrelated)), 20)
  expect_identical(holds(c(unrelated, list(key, values))), 20)

  # An unwrap method could change a vector that was read before it. Every
  # key is converted before the method runs, and each later one as it is
  # read.
  expect_identical(holds(list(key, values, trigger)), 0)
  expect_identical(holds(list(key, trigger, values)), 0)
  expect_identical(holds(c(list(trigger, key), unrelated[1:3], list(values))), 0)
})

test_that("the writer converts a key when R code could change it", {
  scope_compression_test()
  set.seed(753)
  n <- 8192L
  key <- sample.int(10L, n, TRUE)
  values <- runif(10)[key]
  a <- sample.int(5000L, n, TRUE)
  b <- sample.int(5000L, n, TRUE)
  near <- a - b + sample(0:1, n, TRUE)
  unrelated <- lapply(1:6, function(i) sample.int(1000L, n, TRUE))

  # How many rows the writer converts to keys, with the full history of
  # compact mode.
  key_rows <- function(x, method) {
    Sys.setenv(RWS_PREDICT = 1)
    on.exit(Sys.unsetenv("RWS_PREDICT"))
    bytes <- rws_serialize(x, TRUE)
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "predict"]
    expect_identical(sort(unique(as.integer(bytes[at]))), method)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    .Call(rws:::r_rws_diagnostics, x)[["predict_key_rows"]]
  }

  # A search samples the vectors that the keys are still in.
  expect_identical(key_rows(unrelated, integer()), 0)

  # The values are looked up by the key, of which a block takes the codes
  # of its own rows. A difference takes those of its block from two vectors.
  expect_identical(key_rows(c(unrelated, list(key, values)), 3L), 0)
  expect_identical(key_rows(c(list(key), unrelated[1:3], list(values)), 3L), 0)
  expect_identical(key_rows(c(unrelated, list(key + 0.5, values)), 3L), 0)
  expect_identical(key_rows(list(a, b, near), 2L), 0)
  expect_identical(key_rows(list(a + 0, b + 0, near), 2L), 0)

  # Numbers that the writer makes of strings are literals like any other:
  # it holds them until it is done, and their key stays in them until R
  # code runs.
  Sys.setenv(RWS_DIGITS = 1)
  ids <- sprintf("id%08d", a)
  expect_true(has_feature(rws_serialize(ids, "compact"), "digits"))
  expect_identical(key_rows(list(ids), integer()), 0)
  expect_identical(key_rows(list(ids, calls_back()), integer()), as.double(n))
  Sys.unsetenv("RWS_DIGITS")

  # R code could change a vector that was written before it runs, or
  # drop it: each key still in one is converted first, and none after it.
  expect_identical(key_rows(list(a, b, calls_back()), integer()), 2 * n)
  expect_identical(key_rows(list(a, calls_back(), b, near), 2L), as.double(n))
  expect_identical(key_rows(list(calls_back(), a, b, near), 2L), 0)
})

test_that("R code that runs during a write cannot change a key that a later block is predicted from", {
  scope_compression_test("RWS_PREDICT")
  set.seed(753)
  n <- 8192L
  group <- sample.int(10L, n, TRUE)
  a <- sample.int(5000L, n, TRUE)
  b <- sample.int(5000L, n, TRUE)
  cases <- list(
    list(key = group, values = runif(10L)[group], method = 3L),
    list(key = a, values = a - b + sample(0:1, n, TRUE), method = 2L)
  )

  # R's serialization of the vector in between changes a key, which has
  # gone out, where it is: what follows from it is coded with what went
  # out, by lookup or as a difference. Balanced mode samples the last
  # four keys, and compact mode searches the last twenty.
  for (mode in c("balanced", "compact")) {
    for (case in cases) {
      for (key in list(case$key + 0L, case$key + 0)) {
        written <- key[]
        x <- list(key, b, changing_when_written(key), case$values)
        bytes <- rws_serialize(x, mode)
        expect_identical(key[100L], as.vector(-1, typeof(key)))
        blocks <- written_blocks(bytes)
        expect_true(case$method %in% as.integer(bytes[blocks$payload[blocks$filter == "predict"]]))

        out <- rws_unserialize(bytes)
        expect_identical(out[[1L]], written)
        expect_identical(out[[4L]], case$values)
      }
    }
  }
})

test_that("prediction history stays synchronized on long tails", {
  scope_compression_test()
  set.seed(534)
  key <- sample.int(10L, 524288L + 65537L, TRUE)
  values <- runif(10L)[key]
  unrelated <- lapply(1:23, function(i) sample.int(10L, 1024L + i, TRUE))
  x <- c(list(key, values), unrelated, list(letters[key], as.integer(key * 10L)))
  check_prediction(x, "lookup")

  # Only values can use a previous column in this pair. Check every
  # keyed prediction through the last full block: the key keeps all its
  # rows, and not the first 524,288 alone (#770).
  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(list(key, values), TRUE)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  keyed <- at[as.integer(bytes[at]) %in% c(2L, 3L)]
  offsets <- vapply(keyed, function(i) {
    expect_identical(bytes[i + 0:3], as.raw(c(3, 1, 0, 0)))
    readBin(bytes[i + 4:7], integer(), n = 1L)
  }, integer(1))
  expect_identical(offsets, seq.int(0L, 524288L + 65535L, by = 32768L))
  expect_identical(rws_unserialize(bytes), list(key, values))

  Sys.unsetenv("RWS_PREDICT")
  noise <- runif(32768)
  plain <- rws_serialize(x, compress = FALSE)
  normal <- rws_serialize(noise, TRUE)
  Sys.setenv(RWS_PREDICT = 1, RWS_ALIGN = 1)
  expect_identical(rws_serialize(noise, TRUE), normal)
  expect_identical(rws_serialize(x, compress = FALSE), plain)
})

test_that("a prediction that keeps losing is tried on ever fewer blocks", {
  scope_compression_test("RWS_PREDICT")
  set.seed(561)
  rows <- 65536L
  # Each block of the vector goes up by a little on every row, which the
  # value before predicts; on the 64 rows that balanced mode samples alone,
  # so that it tries the value before and loses; or on none, which only
  # compact mode tries.
  tried <- function(blocks) {
    n <- rows * length(blocks)
    kind <- rep(blocks, each = rows)
    y <- sample.int(.Machine$integer.max, n, TRUE)
    y[kind == "win"] <- 1000000L + cumsum(sample.int(7L, sum(kind == "win"), TRUE))
    after <- which(kind == "lose" & seq_len(n) %% 1024L == 1L) + 1L
    y[after] <- y[after - 1L] + 1L

    stats <- .Call(rws:::r_rws_diagnostics, y)
    won <- list()
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(y, mode)
      expect_identical(rws_unserialize(bytes), y)
      blocks <- written_blocks(bytes)
      blocks <- blocks[blocks$size == 4 * rows, ]
      expect_identical(nrow(blocks), length(kind) %/% rows)
      at <- which(blocks$filter == "predict")
      expect_identical(bytes[blocks$payload[at]], as.raw(rep(0, length(at))))
      won[[mode]] <- at - 1L
    }
    expect_identical(stats[["adjacent"]], as.numeric(length(won$balanced)))
    c(list(lost = stats[["predict_lost"]], waited = stats[["predict_waited"]]), won)
  }

  # Three losses, then 1, 2 and 4 blocks passed over between tries. The
  # win at the thirteenth block ends it; the four before it were not tried.
  expect_identical(
    tried(rep(c("lose", "win"), c(8, 16))),
    list(lost = 5, waited = 7, balanced = 12:23, compact = 12:23)
  )

  # A block that balanced mode does not try neither counts nor starts the
  # count over: its third loss is at the fourth block, and it passes over
  # the fifth. Compact mode loses the third block, and passes over the
  # fourth.
  expect_identical(
    tried(c("lose", "lose", "none", "lose", "win", "win")),
    list(lost = 3, waited = 1, balanced = 5L, compact = 4:5)
  )

  # A win does start it over, so the last block here is the first passed over.
  expect_identical(
    tried(c("lose", "lose", "win", "lose", "lose", "lose", "win")),
    list(lost = 5, waited = 1, balanced = 2L, compact = 2L)
  )

  # No more than 16 blocks are passed over: blocks 0, 1, 2, 4, 7, 12, 21,
  # 38 and 55 are tried.
  expect_identical(
    tried(rep(c("lose", "win"), c(39, 18))),
    list(lost = 8, waited = 47, balanced = 55:56, compact = 55:56)
  )
})

test_that("prediction blocks require valid keys, strides and residuals", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "predict")
  block <- function(method = 0, keys = c(0, 0, 0), parameter = 1L,
                    special = raw(8), frame = zstd_frame(raw(64)), columns = list()) {
    # Precede the predicted vector with literal key columns in a list.
    items <- raw()
    if (length(columns)) {
      items <- as.raw(c(0x91, length(columns) + 1L))
      for (x in columns) {
        tag <- if (is.integer(x)) 0x0c else 0x0d
        items <- c(items, as.raw(tag), varints(length(x)), writeBin(x, raw()))
      }
    }
    items <- c(items, as.raw(c(0x8c, 16)))
    prefix <- c(varints(length(items)), as.raw(0), items)
    payload <- c(as.raw(c(method, keys)), writeBin(parameter, raw()), special, frame)
    with_digest(c(header, prefix, as.raw(c(64, 0xc0, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(block()), integer(16))
  # Pin the on-disk key hashes independently of the writer. The first
  # column hashes to 58882, 22985, 51258 and 41550. Subtract the second
  # key and add the zigzag-decoded residuals (+1, -1, +2, -2).
  a <- rep(c(0.5, -1.25, 0.1, -2.75), 256)
  b <- rep(30000L, 1024)
  frame <- zstd_frame(c(as.raw(rep(c(2, 1, 4, 3), 4)), raw(48)))
  bytes <- block(2, c(2, 1, 0), 0L, frame = frame, columns = list(a, b))
  expected <- rep(c(28883L, -7016L, 21260L, 11548L), 4)
  expect_identical(rws_unserialize(bytes), list(a, b, expected))

  # Only a double that converts exactly to and from [-2^31 + 1, 2^31 - 1]
  # keys by its low 16 bits. Zeros of both signs, NA_real_, NaN, infinities,
  # a subnormal and the ends of that range pin the boundary. A zero key and
  # zero residuals decode each code unchanged. The parser and the platform
  # can change the bits of -0, NaN and 5e-324, so those come from bytes.
  subnormal <- readBin(as.raw(c(1, 0, 0, 0, 0, 0, 0, 0)), "double", 1L, endian = "little")
  a <- c(0, fixture_negative_zero, NA, fixture_nan, Inf, -Inf, 2147483647,
         -2147483647, 2147483648, -2147483648, subnormal, -1, 65537,
         2147483646.5, -2147483647.5, 4294967297, numeric(1008))
  b <- integer(1024)
  bytes <- block(2, c(2, 1, 0), 0L, frame = zstd_frame(raw(64)), columns = list(a, b))
  expected <- c(0L, 16293L, 34348L, 37169L, 58045L, 8802L, 65535L, 1L,
                33537L, 49830L, 40503L, 65535L, 1L, 21270L, 42257L, 17489L)
  expect_identical(rws_unserialize(bytes), list(a, b, expected))

  # The tuples (0, 0, 0) and (1, 2, 16000) collide in slot zero.
  # A single nonzero residual therefore carries through both tuples.
  keys <- lapply(c(1L, 2L, 16000L), function(x) rep(c(0L, x), 512))
  frame <- zstd_frame(c(as.raw(1), raw(63)))
  bytes <- block(3, c(3, 2, 1), 0L, frame = frame, columns = keys)
  expect_identical(rws_unserialize(bytes), c(keys, list(rep(1L, 16))))

  expect_error(rws_unserialize(block(4)), "unknown prediction method")
  # Even with both features, decimal prediction requires an eight-byte target.
  wrong_width <- set_features(block(6), "decimal_prediction")
  expect_error(rws_unserialize(redigest(wrong_width)), "unknown prediction method")
  expect_error(rws_unserialize(block(1, parameter = 0L)), "prediction stride")
  expect_error(rws_unserialize(block(1, parameter = -1L)), "prediction stride")
  expect_error(rws_unserialize(block(0, c(1, 0, 0))), "prediction stride")
  expect_error(rws_unserialize(block(2, c(1, 0, 0))), "prediction keys")
  expect_error(rws_unserialize(block(3, c(2, 0, 1))), "prediction keys")
  expect_error(rws_unserialize(block(3, c(21, 0, 0))), "prediction key")
  expect_error(rws_unserialize(block(3, c(1, 0, 0))), "unavailable prediction key")
  expect_error(rws_unserialize(block(3, c(1, 0, 0), 524287L)), "unavailable prediction key")
  boundary <- block(3, c(1, 0, 0), 1008L, columns = list(integer(1024)))
  expect_identical(rws_unserialize(boundary), list(integer(1024), integer(16)))
  overrun <- block(3, c(1, 0, 0), 1009L, columns = list(integer(1024)))
  expect_error(rws_unserialize(overrun), "unavailable prediction key")
  unequal <- block(3, c(2, 1, 0), 0L, columns = list(integer(1024), integer(1025)))
  expect_error(rws_unserialize(unequal), "unavailable prediction key")
  expect_error(rws_unserialize(block(special = rep(as.raw(1), 8))), "prediction special")
  expect_error(rws_unserialize(block(frame = raw())), "short prediction header")
  expect_error(rws_unserialize(block(frame = raw(6))), "prediction frame")
  frame <- zstd_frame(c(rep(as.raw(4), 16), raw(48)))
  expect_error(rws_unserialize(block(1, parameter = 2147483647L, frame = frame)), "outside numeric range")
})
