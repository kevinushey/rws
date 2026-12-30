column_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  blocks$payload[blocks$filter == "column"]
}

check_column <- function(x, option, stat, methods = NULL) {
  if (is.null(methods))
    methods <- switch(stat, linear = 0L, radix = 1:3)
  compare <- function(mode) {
    set_compression_switches("0", option)
    before <- rws_serialize(x, mode)
    set_compression_switches("1", option)
    bytes <- rws_serialize(x, mode)
    expect_lt(length(bytes), length(before))
    expect_true(has_feature(bytes, "columns"))
    expect_true(any(as.integer(bytes[column_headers(bytes)]) %in% methods))
    expect_true(identical(bytes, written_bytes(x, mode)))
    set_compression_switches("0", option)
    y <- rws_unserialize(bytes)
    expect_true(identical(y, x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    unmarked <- set_features(bytes, "columns", value = FALSE)
    expect_error(rws_unserialize(redigest(unmarked)), "unknown block filter")
    bytes
  }
  bytes <- compare(TRUE)
  compare("compact")
  set_compression_switches("1", option)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  set_compression_switches("0", option)
  blocks <- written_blocks(bytes)
  expect_gt(stats[[stat]], 0)
  expect_identical(sum(stats[c("linear", "radix")]), stats[["column_blocks"]])
  expect_identical(sum(blocks$written[blocks$filter == "column"]), stats[["column_bytes"]])
  expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
  bytes
}

test_that("dictionary indices can use linear and radix prediction", {
  scope_compression_test()
  set.seed(127)
  # First occurrences give the same ids as the integer key. After
  # the first block the partial dictionary occupies history slot one.
  n <- 131072L
  key <- c(0:511, sample(0:511, n - 512L, TRUE))
  labels <- sprintf("code%04d", key)
  bytes <- check_column(list(key, labels), "RWS_LINEAR", "linear")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(c(1, 2)))

  clock <- function(m) m %/% 60L * 100L + m %% 60L
  m <- sample(0:900, n, TRUE)
  x <- list(clock(m + key), clock(m), labels)
  bytes <- check_column(x, "RWS_RADIX", "radix", 3L)
  at <- column_headers(bytes)
  at <- at[bytes[at] == as.raw(3)]
  expect_identical(bytes[at + 1L], as.raw(c(2, 3)))
  expect_identical(bytes[at + 2L], as.raw(c(1, 2)))
})

test_that("ordinary and context-coded dictionaries leave the same key for prediction", {
  scope_compression_test(c("RWS_CONTEXTS", "RWS_LINEAR"))
  set.seed(812)
  key <- sample.int(64L, 131075L, TRUE)
  labels <- sprintf("code%02d", key)
  index <- match(labels, unique(labels)) - 1L
  x <- list(data.frame(key, labels, stringsAsFactors = FALSE), 3L * index + 21L)

  # The dictionary spans two full blocks and a tail. Only the indices
  # in first-use order predict the last vector linearly, from slot one.
  for (coded in c(FALSE, TRUE)) {
    Sys.setenv(RWS_CONTEXTS = as.integer(coded))
    bytes <- rws_serialize(x, "compact")
    expect_identical(has_feature(bytes, "contexts"), coded)
    expect_identical(bytes[column_headers(bytes) + 1L], as.raw(c(1, 1)))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("linear selection handles large offsets and ignores slopes that round to zero", {
  scope_compression_test()
  set.seed(122)
  b <- sample(0:1, 65536, TRUE)
  # The residual is zero modulo 2^32, even with a large key offset.
  bytes <- check_column(list(1073741824L + b, 4L * b), "RWS_LINEAR", "linear")
  at <- column_headers(bytes)
  expect_identical(readBin(bytes[at + 8:11], integer(), 1L), 4L * 65536L)

  # The same key bits mean -2097152 for doubles and NA for integers.
  # Only the double key has two usable values.
  target <- -2097152L * b
  bytes <- check_column(list(as.double(target), target), "RWS_LINEAR", "linear")
  expect_identical(readBin(bytes[column_headers(bytes) + 8:11], integer(), 1L), 64L)
  x <- list(c(0L, NA_integer_)[b + 1L], target)
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  expect_true(identical(rws_serialize(x, TRUE), before))
  Sys.unsetenv("RWS_LINEAR")

  # Both keys are perfectly correlated. Only the older one has a
  # nonzero coefficient at the precision of the header.
  y <- sample.int(4096L, 65536, TRUE)
  bytes <- check_column(list(y + 1L, y * 262144L, y), "RWS_LINEAR", "linear")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(2))
})

test_that("linear selection accepts the lowest signed slope and ranks usable keys", {
  scope_compression_test()
  set.seed(129)
  key <- sample.int(32768L)
  # The coefficient -32768 in units of 1/65536 has the same bits
  # as R's integer NA. The positive counterpart is out of range.
  bytes <- check_column(list(key, -32768L * key), "RWS_LINEAR", "linear")
  at <- column_headers(bytes)
  expect_length(at, 1L)
  expect_identical(bytes[at + 8:11], writeBin(NA_integer_, raw()))
  x <- list(key, 32768L * key)
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  expect_true(identical(rws_serialize(x, TRUE), before))
  Sys.unsetenv("RWS_LINEAR")

  # The newer key wins on its own. With both keys available, only
  # the final double block can use the older key from slot two.
  weak <- key + sample(-200:200, length(key), TRUE)
  target <- as.double(2L * key)
  check_column(list(weak, target), "RWS_LINEAR", "linear")
  bytes <- check_column(list(key, weak, target), "RWS_LINEAR", "linear")
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$size == 2^18 & blocks$filter == "column"]
  expect_length(at, 1L)
  expect_identical(bytes[at + 0:2], as.raw(c(0, 2, 0)))
})

test_that("a reserved double residual discards an otherwise winning linear trial", {
  scope_compression_test()
  set.seed(123)
  key <- sample.int(32768L)
  key[2] <- 1L
  y <- as.double(key)
  bytes <- check_column(list(key, y), "RWS_LINEAR", "linear")
  expect_identical(readBin(bytes[column_headers(bytes) + 8:11], integer(), 1L), 65536L)

  # Row two is outside the sample. Its residual is now INT32_MIN,
  # whose zigzag code would be mistaken for a verbatim exception.
  y[2] <- -2147483647
  x <- list(key, y)
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  after <- rws_serialize(x, TRUE)
  expect_true(identical(after, before))
  expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("an unsampled collision leaves the next linear key available", {
  scope_compression_test()
  set.seed(124)
  y <- sample.int(32768L)
  y[2] <- 0L
  # The newer key predicts INT32_MIN at row two. The older key
  # gives residual -1 throughout, including the unsampled row.
  x <- list(y + 1L, replace(y, 2L, NA_integer_), as.double(y))
  bytes <- check_column(x, "RWS_LINEAR", "linear")
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$size == 2^18 & blocks$filter == "column"]
  expect_length(at, 1L)
  expect_identical(bytes[at + 0:2], as.raw(c(0, 2, 0)))
})

test_that("the exception limit admits exactly one eighth of a double block", {
  scope_compression_test()
  set.seed(126)
  key <- sample.int(32768L)
  # Keep both the decimal and regression samples free of exceptions.
  y <- replace(as.double(key), seq.int(2L, length(key), by = 8L), pi)
  bytes <- check_column(list(key, y), "RWS_LINEAR", "linear")
  at <- column_headers(bytes)
  expect_identical(readBin(bytes[at + 12:15], integer(), 1L), 4096L)
  x <- list(key, replace(y, 3L, pi))
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  after <- rws_serialize(x, TRUE)
  expect_true(identical(after, before))
  expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("column trials compete with the earlier numeric predictor on the same payload", {
  scope_compression_test()
  set.seed(128)
  key <- sample.int(128L, 32768L, TRUE)
  x <- list(key, as.double(2L * key))
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_PREDICT = 1)
  predicted <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_PREDICT = 0, RWS_LINEAR = 1)
  linear <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_PREDICT = 1)
  both <- rws_serialize(x, TRUE)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_serialized_as_written(x, TRUE)
  Sys.unsetenv(c("RWS_LINEAR", "RWS_PREDICT"))

  # Only the second column occupies a full 256 KiB block.
  target <- function(bytes) {
    blocks <- written_blocks(bytes)
    blocks$filter[blocks$size == 2^18]
  }
  expect_lt(length(predicted), length(before))
  expect_identical(target(predicted), "predict")
  expect_lt(length(linear), length(predicted))
  expect_true(identical(both, linear))
  expect_identical(target(both), "column")
  expect_identical(both[column_headers(both)], as.raw(0))
  expect_identical(stats[["predict_blocks"]], 0)
  expect_identical(stats[["linear"]], 1)
  expect_identical(sum(stats[1:6]), as.numeric(length(both)))
  expect_true(identical(rws_unserialize(both), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("later column trials preserve the smaller frame and its diagnostics", {
  scope_compression_test()
  set.seed(125)
  switches <- c("RWS_LINEAR", "RWS_RADIX")
  compare <- function(x, winner, method) {
    separate <- lapply(switches, function(option) {
      Sys.unsetenv(switches)
      do.call(Sys.setenv, as.list(setNames("1", option)))
      rws_serialize(x, TRUE)
    })
    do.call(Sys.setenv, as.list(setNames(rep("1", 2), switches)))
    bytes <- rws_serialize(x, TRUE)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_serialized_as_written(x, TRUE)
    Sys.unsetenv(switches)
    expect_lt(length(bytes), min(lengths(separate[-winner])))
    expect_true(identical(bytes, separate[[winner]]))
    expect_identical(bytes[column_headers(bytes)], as.raw(method))
    expect_identical(unname(stats[c("linear", "radix")]), as.numeric(1:2 == winner))
    expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  }
  key <- sample.int(4096L, 32768L, TRUE)
  compare(list(key, as.double(2L * key)), 1L, 0L)
  i <- sample.int(1440L, 32768L, TRUE) - 1L
  j <- sample.int(1440L, 32768L, TRUE) - 1L
  clock <- function(m) m %/% 60L * 100L + m %% 60L
  compare(list(clock(i), clock(j), as.double(i - j)), 2L, 3L)
})

test_that("linear residuals preserve decimal exceptions and negative slopes", {
  scope_compression_test()
  set.seed(118)
  n <- 65536L
  a <- sample.int(50000L, n, TRUE)
  b <- -3L * a + sample(-2:2, n, TRUE)
  b[1:3] <- c(NA_integer_, -2147483647L, 2147483647L)
  bytes <- check_column(list(a, b), "RWS_LINEAR", "linear")
  expect_lt(readBin(bytes[column_headers(bytes)[1] + 8:11], integer(), 1L), 0)

  if (packs_decimals()) {
    x <- sample.int(30000L, n, TRUE) / 100
    y <- (round(x * 100) * 3 + sample(-2:2, n, TRUE)) / 100
    y[c(1L, 102L, 222L, 32768L, 32770L, 41111L)] <- c(NA_real_, NaN, pi, Inf, -Inf, -0)
    bytes <- check_column(list(x, y), "RWS_LINEAR", "linear")
    expect_true(any(bytes[column_headers(bytes) + 3L] == as.raw(2)))
  }
})

test_that("mixed-radix transforms preserve large values, missing rows and differences", {
  scope_compression_test()
  set.seed(119)
  m <- 0:1439
  codes <- m %/% 60L * 100L + m %% 60L
  x <- rep_len(c(codes, 2400L), 65536L)
  # After zero, NA gives the all-ones residual reserved only for doubles.
  x[2:4] <- c(NA_integer_, 2147483647L, 0L)
  check_column(x, "RWS_RADIX", "radix", 2L)
  shuffled <- sample(0:127, 65536L, TRUE) * 128L
  direct <- shuffled %/% 60L * 100L + shuffled %% 60L
  check_column(direct, "RWS_RADIX", "radix", 1L)
  i <- sample.int(1440L, 65536L, TRUE)
  j <- sample.int(1440L, 65536L, TRUE)
  check_column(list(codes[i], codes[j], as.double(i - j)), "RWS_RADIX", "radix", 3L)

  # An intervening integer column is ineligible if even its final
  # code cannot be recoded. Missing clock keys still contribute zero.
  a <- codes[i]
  b <- codes[j]
  a[1] <- b[2] <- NA_integer_
  delay <- as.double(i - j)
  delay[1:2] <- c(1L - j[1], i[2] - 1L)
  bad_key <- replace(b, c(32768L, 65536L), -1L)
  bytes <- check_column(list(a, bad_key, b, delay), "RWS_RADIX", "radix", 3L)
  at <- column_headers(bytes)
  at <- at[bytes[at] == as.raw(3)]
  expect_identical(bytes[at + 1L], as.raw(c(3, 3)))
  expect_identical(bytes[at + 2L], as.raw(c(1, 1)))

  for (bad in c(60L, 199L, -1L)) {
    z <- replace(x, length(x), bad)
    before <- rws_serialize(z, TRUE)
    Sys.setenv(RWS_RADIX = 1)
    expect_true(identical(rws_serialize(z, TRUE), before))
    Sys.unsetenv("RWS_RADIX")
  }
})

test_that("mixed radix is left to values that have hours", {
  scope_compression_test(RWS_RADIX = 1)
  set.seed(1)
  minutes <- cumsum(sample(0:1, 32768L, TRUE))
  clock <- (minutes %/% 60L) * 100L + minutes %% 60L
  expect_true(has_feature(rws_serialize(clock, "compact"), "columns"))
  # these are their own numbers of minutes
  expect_false(has_feature(rws_serialize(minutes %% 60L, "compact"), "columns"))
})

test_that("one value decides whether a column can be clock times, wherever it is", {
  scope_compression_test(RWS_RADIX = 1)
  set.seed(1)
  # The values are looked at in groups of 256, and these end in part of one.
  n <- 32768L + 77L
  minutes <- cumsum(sample(0:1, n, TRUE)) %% 60L
  tried <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    has_feature(bytes, "columns")
  }
  expect_false(tried(minutes))
  expect_false(tried(replace(minutes, 5L, NA)))

  for (at in c(1L, 256L, 257L, 32768L, 32769L, n)) {
    hour <- replace(minutes, at, 100L)
    expect_true(tried(hour))
    for (other in setdiff(c(2L, 300L, n - 1L), at)) {
      expect_true(tried(replace(hour, other, NA)))
      expect_true(tried(replace(hour, other, 59L)))
      for (bad in c(60L, 99L, 160L, -1L, -100L))
        expect_false(tried(replace(hour, other, bad)))
    }
  }
})

test_that("the difference of two clock times has to come near 24 of 128 sampled values", {
  scope_compression_test(RWS_RADIX = 1)
  set.seed(1)
  n <- 65536L
  i <- sample.int(1440L, n, TRUE) - 1L
  j <- sample.int(1440L, n, TRUE) - 1L
  clock <- function(m) m %/% 60L * 100L + m %% 60L
  sampled <- seq(1L, n, n / 128L)
  for (near in 23:24) {
    # All other rows are the difference, and make up for these.
    x <- i - j
    x[sampled[-seq_len(near)]] <- 10000L
    keys <- list(clock(i), clock(j))
    bytes <- rws_serialize(c(keys, list(x)), "compact")
    expect_identical(as.raw(3) %in% bytes[column_headers(bytes)], near == 24L)
    expect_identical(rws_unserialize(bytes), c(keys, list(x)))
  }
})

test_that("column history is bounded and only emitted trials change the format", {
  scope_compression_test()
  set.seed(120)
  key <- sample.int(50000L, 524288L + 65536L, TRUE)
  x <- list(key, as.double(2L * key))
  bytes <- check_column(x, "RWS_LINEAR", "linear")
  starts <- vapply(column_headers(bytes), function(i) {
    readBin(bytes[i + 4:7], integer(), n = 1L)
  }, integer(1))
  expect_identical(starts, seq.int(0L, 524287L, by = 32768L))
  key <- key[1:4096]
  gap <- lapply(1:10, function(i) integer(4096 + i))
  kept <- c(list(key), gap[1:9], list(-key))
  lost <- c(list(key), gap, list(-key))
  bytes <- check_column(kept, "RWS_LINEAR", "linear")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(10))

  # A payload reference is the newest key, as a literal is: after
  # eight columns and one, the oldest key is in slot ten.
  repeated <- c(list(key), gap[1:8], list(gap[[5]][], -key))
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  bytes <- check_column(repeated, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(10))

  # After nine columns and one, the key has left the history.
  evicted <- c(list(key), gap[1:9], list(gap[[5]][], -key))
  without <- rws_serialize(evicted, "compact")
  Sys.setenv(RWS_LINEAR = 1)
  bytes <- rws_serialize(evicted, "compact")
  expect_true(identical(bytes, without))
  expect_identical(rws_unserialize(bytes), evicted)

  # A reference to the key itself brings it back, in slot one (#432).
  returned <- c(list(key), gap, list(key[], -key))
  Sys.setenv(RWS_LINEAR = 0)
  bytes <- check_column(returned, "RWS_LINEAR", "linear")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))

  # A reference to a vector that is no key takes no slot.
  flags <- key %% 3L == 0L
  logical <- c(list(key, flags), gap, list(key[], flags[], -key))
  bytes <- check_column(logical, "RWS_LINEAR", "linear")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))

  # A double key is kept as fixed-point, as a literal's is. The column
  # after it is whole numbers, for builds that pack no decimals.
  half <- key / 2
  doubles <- c(list(half), gap, list(half + 0, -key))
  bytes <- check_column(doubles, "RWS_LINEAR", "linear")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))

  # So does a transposed reference, with its elements in its own order.
  m <- matrix(key, 64L)
  turned <- c(list(m), gap, list(t(m), -as.vector(t(m))))
  Sys.setenv(RWS_TRANSPOSE = 1)
  bytes <- check_column(turned, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "transpose"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))
  Sys.unsetenv(c("RWS_DEDUP_PAYLOADS", "RWS_TRANSPOSE"))

  base <- rws_serialize(lost, TRUE)
  old <- rws_serialize(x, compress = FALSE)
  noise <- runif(32768)
  plain <- rws_serialize(noise, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  expect_true(identical(rws_serialize(lost, TRUE), base))
  Sys.setenv(RWS_RADIX = 1)
  expect_true(identical(rws_serialize(x, compress = FALSE), old))
  expect_true(identical(rws_serialize(noise, TRUE), plain))
})

test_that("the reader leaves column keys in its vectors until a block reads one of doubles", {
  scope_compression_test("RWS_LINEAR")
  set.seed(743)
  key <- sample.int(50000L, 8192L, TRUE)
  half <- key / 2
  others <- lapply(1:12, function(i) runif(4096L + i))

  linear <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_true(length(column_headers(bytes)) > 0L)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    bytes
  }

  # Both vectors are keys. The elements of the integers are the key's.
  bytes <- linear(list(key, -key))
  expect_identical(read_holds(bytes), 2)
  expect_identical(read_copies(bytes), 0)

  # Of the doubles only those that a block reads are converted, once.
  bytes <- linear(c(list(half), others[1:3], list(-key, 2L * key)))
  expect_identical(read_holds(bytes), 5)
  expect_identical(read_copies(bytes), 4 * 8192)

  # A key that leaves the history of ten lets go of its vector.
  expect_identical(read_holds(linear(c(list(key, -key), others))), 10)
  expect_identical(read_holds(linear(c(others, list(key, -key)))), 10)

  # The indices of a dictionary are in no vector: their key is a copy.
  labels <- sprintf("code%03d", sample.int(512L, 8192L, TRUE))
  bytes <- linear(list(labels, match(labels, unique(labels)) * -3L))
  expect_identical(read_holds(bytes), 1)

  # A long key counts its first 524,288 rows, and is held whole.
  long <- sample.int(50000L, 524288L + 8192L, TRUE)
  bytes <- linear(list(long / 2, -long))
  expect_identical(read_holds(bytes), 1)
  expect_identical(read_copies(bytes), 4 * 524288)

  # A payload reference is a key of its own. The payloads hold the other
  # twelve vectors as well, and the column history the last ten.
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  bytes <- linear(c(list(key), others[1:10], list(key[], -key)))
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))
  expect_identical(read_holds(bytes), 12 + 10)
  expect_identical(read_copies(bytes), 0)
})

test_that("an unwrap method cannot change a column key that a later block reads", {
  scope_compression_test("RWS_LINEAR")
  set.seed(743)
  whole <- sample.int(50000L, 8192L, TRUE)
  trigger <- structure(1L, class = "rws_edit_column_key")
  unwrap <- function(value) {
    gc()
    serialize(changing_when_written(value[[1L]]$key), NULL)
    NULL
  }
  set_wrapper("rws_edit_column_key", function(value) list(first), unwrap)

  # Follows from the key, and is a worse key itself for what comes later.
  noisy <- -whole + sample(0:3, 8192L, TRUE)
  for (key in list(whole + 0L, whole / 2)) {
    # The first block that reads the key comes after the method, or before
    # it, and then another does after it.
    first <- data.frame(key)
    for (before in list(NULL, list(noisy))) {
      x <- c(list(first), before, list(trigger, 2L * whole))
      bytes <- rws_serialize(x, "compact")
      expect_identical(bytes[column_headers(bytes) + 1L], as.raw(seq_len(1L + length(before))))
      out <- rws_unserialize(bytes)
      expect_identical(out[[1L]]$key[100L], as.vector(-1, typeof(key)))
      expect_identical(out[-c(1L, length(out) - 1L)], x[-c(1L, length(x) - 1L)])

      # Each key is copied once, one read after the method at once.
      expect_identical(read_holds(bytes), 0)
      expect_identical(read_copies(bytes), 4 * 8192 * (2 + length(before)))
    }
  }
})

test_that("the writer leaves column keys in its vectors until a block is coded with one of doubles", {
  scope_compression_test(RWS_LINEAR = "1")
  set.seed(753)
  key <- sample.int(50000L, 8192L, TRUE)
  half <- key / 2
  others <- lapply(1:12, function(i) runif(4096L + i))

  # How many rows the writer converts or copies for keys of its own.
  key_rows <- function(x, linear = TRUE) {
    bytes <- rws_serialize(x, "compact")
    if (!is.na(linear))
      expect_identical(length(column_headers(bytes)) > 0L, linear)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    .Call(rws:::r_rws_diagnostics, x)[["column_key_rows"]]
  }

  # Both vectors are keys. The elements of the integers are the key's.
  expect_identical(key_rows(list(key, -key)), 0)

  # Doubles that no block is coded with are sampled where they are: the
  # integers after these are tried against them, and follow from none.
  unrelated <- sample.int(50000L, 8192L, TRUE)
  expect_identical(key_rows(c(others, others), linear = FALSE), 0)
  expect_identical(key_rows(list(half, runif(8192L)), linear = FALSE), 0)
  expect_identical(key_rows(list(half, unrelated), linear = FALSE), 0)
  expect_identical(key_rows(list(half, half / 3, unrelated, 2L * unrelated)), 0)

  # Those that a block is coded with are converted, once.
  expect_identical(key_rows(c(list(half), others[1:3], list(-key, 2L * key))), 8192)
  expect_identical(key_rows(list(half, -key, -half)), 8192)

  # A long key counts its first 524,288 rows.
  long <- sample.int(50000L, 524288L + 8192L, TRUE)
  expect_identical(key_rows(list(long / 2, -long)), 524288)

  # The indices of a dictionary are in no vector: their key is a copy.
  labels <- sprintf("code%03d", sample.int(512L, 8192L, TRUE))
  expect_identical(key_rows(list(labels, match(labels, unique(labels)) * -3L)), 8192)

  # So is that of a payload reference, which the writer may have only
  # for the moment.
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  expect_identical(key_rows(c(list(key), others[1:10], list(key[], -key))), 8192)
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")

  # Numbers that the writer makes of strings are literals like any other:
  # it holds them until it is done, and their keys stay in them until R
  # code runs. A date is a year and a day.
  Sys.setenv(RWS_DIGITS = 1, RWS_DATES = 1, RWS_TIMESTAMPS = 1)
  made <- list(
    digits = sprintf("id%08d", key),
    dates = format(as.Date("1990-01-01") + sample.int(20000L, 8192L)),
    timestamps = format(.POSIXct(1.5e9 + sample.int(5e7L, 8192L), tz = "UTC"))
  )
  for (feature in names(made)) {
    expect_true(has_feature(rws_serialize(made[[feature]], "compact"), feature))
    expect_identical(key_rows(list(made[[feature]], -key), linear = NA), 0)
    expect_identical(
      key_rows(list(made[[feature]], calls_back(), -key), linear = NA),
      8192 * (1 + (feature == "dates"))
    )
  }
  expect_identical(key_rows(list(made$digits, -key)), 0)
  Sys.unsetenv(c("RWS_DIGITS", "RWS_DATES", "RWS_TIMESTAMPS"))

  # R code could change a vector that was written before it runs, or
  # drop it: each key still in one is copied first, and none after it.
  expect_identical(key_rows(list(key, runif(8192L), calls_back()), linear = FALSE), 2 * 8192)
  expect_identical(key_rows(list(key, calls_back(), half, -key)), 2 * 8192)
  expect_identical(key_rows(list(calls_back(), key, -key)), 0)
})

test_that("R code that runs during a write cannot change a column key that a later block is coded with", {
  scope_compression_test("RWS_LINEAR")
  set.seed(753)
  whole <- sample.int(50000L, 8192L, TRUE)
  # Follows from the key, and is a worse key itself for what comes later.
  noisy <- -whole + sample(0:3, 8192L, TRUE)
  for (key in list(whole + 0L, whole / 2)) {
    # The first block that is coded with the key comes after R's
    # serialization of the vector that changes it, or before it, and then
    # another does after it.
    for (before in list(NULL, list(noisy))) {
      written <- key[]
      x <- c(list(key), before, list(changing_when_written(key), 2L * whole))
      bytes <- rws_serialize(x, "compact")
      expect_identical(key[100L], as.vector(-1, typeof(key)))
      expect_identical(bytes[column_headers(bytes) + 1L], as.raw(seq_len(1L + length(before))))

      out <- rws_unserialize(bytes)
      expect_identical(out[[1L]], written)
      expect_identical(out[-c(1L, length(out) - 1L)], x[-c(1L, length(x) - 1L)])
      key[100L] <- written[100L]
    }
  }
})

test_that("a method of a package's ALTREP class cannot change a column key that a later block reads", {
  scope_compression_test("RWS_LINEAR")
  set.seed(743)
  whole <- sample.int(50000L, 8192L, TRUE)
  size <- 4 * 8192

  # The method changes the doubles that the last vector is predicted from.
  state <- new.env(parent = emptyenv())
  state$value <- whole / 2
  bytes <- rws_serialize(list(state, changing_state(state), 2L * whole), "compact")
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))
  out <- rws_unserialize(bytes)
  expect_identical(out[[1L]]$value[100L], -1)
  expect_identical(out[[3L]], 2L * whole)

  # A key of integers is copied before such a method as well, and stays in
  # its vector where R reads a class of its own.
  between <- function(value) {
    bytes <- rws_serialize(list(whole, value, -whole), "compact")
    expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))
    c(read_holds(bytes), read_copies(bytes))
  }
  expect_identical(between(fresh_state(1:3)), c(0, 2 * size))
  expect_identical(between(as.character(seq_len(1000L) + 0.5)), c(2, 0))
})

test_that("a column trial that keeps losing is run on ever fewer blocks", {
  scope_compression_test()
  set.seed(613)
  Sys.setenv(RWS_LINEAR = 1)
  rows <- 32768L
  # Each block of the second vector is twice the first on every row, which
  # wins; on the 512 rows the writer fits alone, whose fit loses; or on
  # none, for which there is no fit.
  tried <- function(blocks) {
    n <- rows * length(blocks)
    key <- sample(-50000:50000, n, TRUE)
    y <- as.numeric(sample.int(.Machine$integer.max, n, TRUE))
    kind <- rep(blocks, each = rows)
    double <- kind == "win" | (kind == "lose" & seq_len(n) %% 64L == 1L)
    y[double] <- 2 * key[double]
    x <- list(key, y)

    stats <- .Call(rws:::r_rws_diagnostics, x)
    won <- NULL
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_identical(rws_unserialize(bytes), x)
      at <- column_headers(bytes)
      expect_identical(bytes[at], as.raw(rep(0, length(at))))
      starts <- vapply(at, function(i) readBin(bytes[i + 4:7], "integer", 1L), 0L)
      expect_true(is.null(won) || identical(starts %/% rows, won))
      won <- starts %/% rows
    }
    expect_identical(stats[["linear"]], as.numeric(length(won)))
    list(lost = stats[["column_lost"]], waited = stats[["column_waited"]], won = won)
  }

  # Three losses, then 1, 2 and 4 blocks passed over between tries. The
  # win at the thirteenth block ends it; the four before it were not tried.
  # The sixteen blocks are all that a key reaches.
  expect_identical(
    tried(rep(c("lose", "win"), c(8, 8))),
    list(lost = 5, waited = 7, won = 12:15)
  )

  # A block with no fit neither counts nor starts the count over.
  expect_identical(
    tried(c("lose", "lose", "none", "lose", "lose", "lose")),
    list(lost = 4, waited = 1, won = integer())
  )

  # A win does start it over, so the last block here is the first passed over.
  expect_identical(
    tried(c("lose", "lose", "win", "lose", "lose", "lose", "win")),
    list(lost = 5, waited = 1, won = 2L)
  )
})

test_that("a linear trial that loses to one-bit packing leaves the version unchanged", {
  scope_compression_test()
  set.seed(130)
  key <- sample(0:1, 65536, TRUE)
  # A fifth of the bits differ. The sampled fit qualifies for a trial
  # but the byte-wide residuals cost more than a bit per row.
  target <- bitwXor(key, as.integer(runif(length(key)) < 0.2))
  x <- list(key, target)
  before <- rws_serialize(x, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  after <- rws_serialize(x, TRUE)
  blocks <- written_blocks(after)
  expect_identical(blocks$bits[blocks$filter == "pack"], c(1, 1))
  expect_true(identical(after, before))
  expect_identical(.Call(rws:::r_rws_diagnostics, x)[["column_blocks"]], 0)
})

test_that("column blocks have independent decoding examples and validate their headers", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "columns")
  block <- function(method, keys = c(0, 0), columns = list(), real = FALSE,
                    exponent = 0, start = 0L, slope = 0L, exceptions = 0L,
                    n = 16L, frame = zstd_frame(raw(4L * n))) {
    items <- raw()
    if (length(columns)) {
      items <- as.raw(c(0x91, length(columns) + 1L))
      for (x in columns) {
        tag <- if (is.integer(x)) 0x0c else 0x0d
        items <- c(items, as.raw(tag), varints(length(x)), writeBin(x, raw()))
      }
    }
    items <- c(items, as.raw(if (real) 0x8d else 0x8c), varints(n))
    prefix <- c(varints(length(items)), as.raw(0), items)
    params <- writeBin(as.integer(c(start, slope, exceptions)), raw())
    payload <- c(as.raw(c(method, keys, exponent)), params, frame)
    size <- if (real) 8L * n else 4L * n
    tag <- c(varints(size), as.raw(if (real) 0xf0 else 0xe0))
    with_digest(c(header, prefix, tag, varints(length(payload)), payload, as.raw(c(1, 0, 31))))
  }

  a <- rep(c(1L, -1L, 1L, -1L), 256)
  b <- rep(c(3L, 3L, 1L, 1L), 256)
  keys <- c(2, 1)

  # Truncate twice toward zero, first when scaling keys by 1024 and
  # then when halving them. Only the lower range boundary is included.
  x <- rep(c(3.75 / 1024, -3.75 / 1024, -2097152, 2097152), 256)
  bytes <- block(0, c(1, 0), list(x), slope = 32768L)
  expected <- rep(c(1L, -1L, -1073741824L, 0L), 4)
  expect_identical(rws_unserialize(bytes), list(x, expected))

  # A coefficient of 6400/65536 converts units of 1/1024 to hundredths.
  # The first residual is the marker for a verbatim negative zero.
  x <- rep(c(0.25, -1.5), 512)
  planes <- rep(c(as.raw(255), raw(15)), 4)
  frame <- zstd_frame(c(planes, writeBin(-0, raw())))
  bytes <- block(0, c(1, 0), list(x), TRUE, 2, slope = 6400L, exceptions = 1L, frame = frame)
  if (packs_decimals())
    expect_true(identical(rws_unserialize(bytes), list(x, replace(x[1:16], 1, -0)), num.eq = FALSE))
  else
    expect_error(rws_unserialize(bytes), "cannot be read exactly")

  # A missing key contributes zero minutes, independently of the
  # writer's handling of missing values.
  first <- rep(c(NA_integer_, 1359L, NA_integer_, 1400L), 256)
  second <- rep(c(1400L, NA_integer_, NA_integer_, 1359L), 256)
  bytes <- block(3, keys, list(first, second))
  expected <- rep(c(-840L, 839L, 0L, 1L), 4)
  expect_identical(rws_unserialize(bytes), list(first, second, expected))

  expect_identical(rws_unserialize(block(1)), integer(16))
  expect_error(rws_unserialize(block(4)), "invalid column transform")
  expect_error(rws_unserialize(block(0, slope = 1L)), "invalid column keys")
  expect_error(rws_unserialize(block(0, c(11, 0), list(a), slope = 1L)), "invalid column keys")
  expect_error(rws_unserialize(block(0, c(1, 1), list(a), slope = 1L)), "invalid column keys")
  expect_error(rws_unserialize(block(3, keys, list(a, integer(1025)))), "unavailable column key")
  expect_error(rws_unserialize(block(3, keys, list(a, b), start = 1009L)), "unavailable column key")
  expect_error(rws_unserialize(block(3, keys, list(a, b), start = 524273L)), "invalid column offset")
  expect_error(rws_unserialize(block(0, c(1, 0), list(a))), "invalid column transform")
  expect_error(rws_unserialize(block(1, start = 1L)), "invalid mixed-radix block")
  expect_error(rws_unserialize(block(2, real = TRUE)), "invalid mixed-radix block")
  expect_error(rws_unserialize(block(3, c(1, 0), list(b))), "invalid column keys")
  expect_error(rws_unserialize(block(3, keys, list(a, b))), "invalid mixed-radix key")
  expect_error(rws_unserialize(block(3, keys, list(as.double(a), b))), "unavailable column key")
  expect_error(rws_unserialize(block(1, frame = raw())), "short column header")
  expect_error(rws_unserialize(block(1, frame = raw(6))), "invalid column frame")
  # those that leave the block smaller than what it decodes to
  empty <- empty_frames()
  for (frame in empty[lengths(empty) < 20L])
    expect_error(rws_unserialize(block(1, frame = c(frame, zstd_frame(raw(64))))), "invalid column frame")
  frame <- zstd_frame(c(as.raw(1), raw(63)))
  expect_error(rws_unserialize(block(1, frame = frame)), "mixed-radix value out of range")
  too_many <- block(0, c(1, 0), list(a), TRUE, slope = 1L, exceptions = 3L)
  expect_error(rws_unserialize(too_many), "invalid column transform")
  frame <- zstd_frame(rep(as.raw(255), 64))
  expect_error(rws_unserialize(block(0, c(1, 0), list(a), TRUE, slope = 1L, frame = frame)), "missing column exception")
  frame <- zstd_frame(raw(72))
  bytes <- block(0, c(1, 0), list(a), TRUE, slope = 1L, exceptions = 1L, frame = frame)
  expect_error(rws_unserialize(bytes), "unused column exception")
})
