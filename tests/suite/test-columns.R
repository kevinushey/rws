column_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  blocks$payload[blocks$filter == "column"]
}

check_column <- function(x, option, stat, methods = NULL) {
  if (is.null(methods))
    methods <- switch(stat, grouped = 0:1, linear = 2L, radix = 3:5)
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
    unmarked <- set_features(bytes, "columns", "reference_columns", value = FALSE)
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
  expect_identical(sum(stats[c("grouped", "linear", "radix")]), stats[["column_blocks"]])
  expect_identical(sum(blocks$written[blocks$filter == "column"]), stats[["column_bytes"]])
  expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
  bytes
}

test_that("two earlier columns group numeric data and dictionary indices", {
  scope_compression_test()
  set.seed(117)
  n <- 131075L
  a <- sample.int(15L, n, TRUE)
  b <- sample.int(20L, n, TRUE)
  key <- a + 15L * (b - 1L)
  z <- runif(300L)[key]
  z[c(10, 15, 123, 32768, 65537, n)] <- c(pi, NA_real_, -0, NaN, Inf, -Inf)
  text <- sprintf("item%d", key)
  bytes <- check_column(list(a, b, text), "RWS_GROUP", "grouped")
  at <- column_headers(bytes)
  expect_true(any(as.integer(bytes[at + 2L]) != 0L))
  # A dictionary enters the history one block at a time. Further
  # columns must see its original indices, even if they were grouped.
  bytes <- check_column(list(letters[a], letters[b], z), "RWS_GROUP", "grouped", 0L)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$method == 0xf0]
  expect_true(any(bytes[at] == as.raw(0)))
  check_column(list(a, b, as.integer((key * 109L) %% 301L)), "RWS_GROUP", "grouped")

  Sys.setenv(RWS_GROUP = 1, RWS_PREDICT = 1, RWS_ALIGN = 1, RWS_DEDUP_PAYLOADS = 1)
  attr(z, "key") <- a
  x <- list(a, b, text, a[], z, z, z[])
  path <- tempfile()
  on.exit(unlink(path), add = TRUE)
  rws_save(path, envir = list2env(list(x = x, z = z)), compress = TRUE)
  Sys.unsetenv(c("RWS_GROUP", "RWS_PREDICT", "RWS_ALIGN", "RWS_DEDUP_PAYLOADS"))
  out <- new.env()
  rws_load(path, envir = out)
  expect_true(identical(out$x, x, num.eq = FALSE, single.NA = FALSE))
  expect_true(same_object(out$x[[1]], attr(out$z, "key")))
  expect_true(same_object(out$x[[5]], out$z))
  expect_true(same_object(out$x[[5]], out$x[[6]]))
  expect_false(same_object(out$x[[5]], out$x[[7]]))
  expect_false(same_object(out$x[[1]], out$x[[4]]))
})

test_that("dictionary indices can use linear and radix prediction without grouping", {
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
  bytes <- check_column(x, "RWS_RADIX", "radix", 5L)
  at <- column_headers(bytes)
  at <- at[bytes[at] == as.raw(5)]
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

test_that("grouped decimal differences consume exceptions in sorted order", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(121)
  key <- sample.int(32768L)
  key[2:6] <- c(233L, 111L, 115L, 45L, 1001L)
  y <- key / 100
  y[2:6] <- c(NA_real_, -0, NaN, pi, Inf)
  bytes <- check_column(list(key, y), "RWS_GROUP", "grouped", 1L)
  at <- column_headers(bytes)
  expect_length(at, 1L)
  expect_identical(bytes[at + 0:3], as.raw(c(1, 1, 0, 2)))
  expect_identical(readBin(bytes[at + 12:15], integer(), 1L), 5L)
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
  expect_identical(bytes[at + 0:2], as.raw(c(2, 2, 0)))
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
  expect_identical(bytes[at + 0:2], as.raw(c(2, 2, 0)))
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
  expect_identical(both[column_headers(both)], as.raw(2))
  expect_identical(stats[["predict_blocks"]], 0)
  expect_identical(stats[["linear"]], 1)
  expect_identical(sum(stats[1:6]), as.numeric(length(both)))
  expect_true(identical(rws_unserialize(both), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("later column trials preserve the smaller frame and its diagnostics", {
  scope_compression_test()
  set.seed(125)
  switches <- c("RWS_GROUP", "RWS_LINEAR", "RWS_RADIX")
  compare <- function(x, winner, method) {
    separate <- lapply(switches, function(option) {
      Sys.unsetenv(switches)
      do.call(Sys.setenv, as.list(setNames("1", option)))
      rws_serialize(x, TRUE)
    })
    do.call(Sys.setenv, as.list(setNames(rep("1", 3), switches)))
    bytes <- rws_serialize(x, TRUE)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_serialized_as_written(x, TRUE)
    Sys.unsetenv(switches)
    expect_lt(length(bytes), min(lengths(separate[-winner])))
    expect_true(identical(bytes, separate[[winner]]))
    expect_identical(bytes[column_headers(bytes)], as.raw(method))
    expect_identical(unname(stats[c("grouped", "linear", "radix")]), as.numeric(1:3 == winner))
    expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    separate
  }
  key <- sample.int(4096L, 32768L, TRUE)
  trials <- compare(list(key, as.double(2L * key)), 2L, 2L)
  # The later grouped trial is itself a winner in isolation.
  expect_length(column_headers(trials[[1]]), 1L)
  i <- sample.int(1440L, 32768L, TRUE) - 1L
  j <- sample.int(1440L, 32768L, TRUE) - 1L
  clock <- function(m) m %/% 60L * 100L + m %% 60L
  compare(list(clock(i), clock(j), as.double(i - j)), 3L, 5L)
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
  check_column(x, "RWS_RADIX", "radix", 4L)
  shuffled <- sample(0:127, 65536L, TRUE) * 128L
  direct <- shuffled %/% 60L * 100L + shuffled %% 60L
  check_column(direct, "RWS_RADIX", "radix", 3L)
  i <- sample.int(1440L, 65536L, TRUE)
  j <- sample.int(1440L, 65536L, TRUE)
  check_column(list(codes[i], codes[j], as.double(i - j)), "RWS_RADIX", "radix", 5L)

  # An intervening integer column is ineligible if even its final
  # code cannot be recoded. Missing clock keys still contribute zero.
  a <- codes[i]
  b <- codes[j]
  a[1] <- b[2] <- NA_integer_
  delay <- as.double(i - j)
  delay[1:2] <- c(1L - j[1], i[2] - 1L)
  bad_key <- replace(b, c(32768L, 65536L), -1L)
  bytes <- check_column(list(a, bad_key, b, delay), "RWS_RADIX", "radix", 5L)
  at <- column_headers(bytes)
  at <- at[bytes[at] == as.raw(5)]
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

  # A payload reference is the newest key, as a literal is (bit 29): after
  # eight columns and one, the oldest key is in slot ten.
  repeated <- c(list(key), gap[1:8], list(gap[[5]][], -key))
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  bytes <- check_column(repeated, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "payloads"))
  expect_true(has_feature(bytes, "reference_columns"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(10))

  # Without the bit, the stream would be one of a writer that left the
  # reference out, with the key in slot nine (#556).
  unmarked <- set_features(bytes, "reference_columns", value = FALSE)
  expect_false(has_feature(unmarked, "reference_columns"))
  expect_error(rws_unserialize(redigest(unmarked)), "unannounced referenced column")

  # After nine columns and one, the key has left the history.
  evicted <- c(list(key), gap[1:9], list(gap[[5]][], -key))
  without <- rws_serialize(evicted, "compact")
  Sys.setenv(RWS_LINEAR = 1)
  bytes <- rws_serialize(evicted, "compact")
  expect_true(identical(bytes, without))
  expect_false(has_feature(bytes, "reference_columns"))
  expect_identical(rws_unserialize(bytes), evicted)

  # A reference to the key itself brings it back, in slot one (#432).
  returned <- c(list(key), gap, list(key[], -key))
  Sys.setenv(RWS_LINEAR = 0)
  bytes <- check_column(returned, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "reference_columns"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))

  # A reference to a vector that is no key takes no slot.
  flags <- key %% 3L == 0L
  logical <- c(list(key, flags), gap, list(key[], flags[], -key))
  bytes <- check_column(logical, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "reference_columns"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))

  # A double key is kept as fixed-point, as a literal's is. The column
  # after it is whole numbers, for builds that pack no decimals.
  half <- key / 2
  doubles <- c(list(half), gap, list(half + 0, -key))
  bytes <- check_column(doubles, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "reference_columns"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))

  # So does a transposed reference, with its elements in its own order.
  m <- matrix(key, 64L)
  turned <- c(list(m), gap, list(t(m), -as.vector(t(m))))
  Sys.setenv(RWS_TRANSPOSE = 1)
  bytes <- check_column(turned, "RWS_LINEAR", "linear")
  expect_true(has_feature(bytes, "transpose"))
  expect_true(has_feature(bytes, "reference_columns"))
  expect_identical(bytes[column_headers(bytes) + 1L], as.raw(1))
  Sys.unsetenv(c("RWS_DEDUP_PAYLOADS", "RWS_TRANSPOSE"))

  base <- rws_serialize(lost, TRUE)
  old <- rws_serialize(x, compress = FALSE)
  noise <- runif(32768)
  plain <- rws_serialize(noise, TRUE)
  Sys.setenv(RWS_LINEAR = 1)
  expect_true(identical(rws_serialize(lost, TRUE), base))
  Sys.setenv(RWS_GROUP = 1, RWS_RADIX = 1)
  expect_true(identical(rws_serialize(x, compress = FALSE), old))
  expect_true(identical(rws_serialize(noise, TRUE), plain))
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

  # Stable signed order by (a, b) visits the fourth, second, third
  # and first positions in each quartet, in four runs.
  a <- rep(c(1L, -1L, 1L, -1L), 256)
  b <- rep(c(3L, 3L, 1L, 1L), 256)
  keys <- c(2, 1)
  frame <- zstd_frame(c(as.raw(1:16), raw(48)))
  bytes <- block(0, keys, list(a, b), frame = frame)
  expected <- c(13L, 5L, 9L, 1L) + rep(0:3, each = 4)
  expect_identical(rws_unserialize(bytes), list(a, b, expected))

  # Skip two constant low bytes before the first radix pass. Ties
  # in the primary key must still keep the secondary key's order.
  wide <- b * 65536L
  bytes <- block(0, keys, list(a, wide), frame = frame)
  expect_identical(rws_unserialize(bytes), list(a, wide, expected))

  # Sixteen rows fit sixteen buckets, including the one for NA when
  # present. Compare with R's stable order on both sides of the cutoff.
  limit <- .Machine$integer.max
  for (values in list(
    c(7L, -8L),
    c(8L, -8L),
    c(NA_integer_, 7L, -7L),
    c(NA_integer_, 7L, -8L),
    c(limit, NA_integer_),
    c(NA_integer_, -limit, -limit + 1L),
    c(-limit, NA_integer_, limit),
    NA_integer_
  )) {
    key <- rep(values, length.out = 1024L)
    bytes <- block(0, c(1, 0), list(key), frame = frame)
    expected <- integer(16)
    expected[order(key[1:16], na.last = FALSE)] <- 1:16
    expect_identical(rws_unserialize(bytes), list(key, expected))
  }

  # Only the final, partial batch widens the range beyond the 257
  # available buckets. The radix fallback must preserve all the ties.
  n <- 257L
  key <- rep(c(3L, 0L, 2L, 1L), 256L)
  key[n] <- 257L
  planes <- t(matrix(writeBin(seq_len(n), raw()), 4L))
  frame <- zstd_frame(as.raw(planes))
  bytes <- block(0, c(1, 0), list(key), n = n, frame = frame)
  expected <- integer(n)
  expected[order(key[seq_len(n)])] <- seq_len(n)
  expect_identical(rws_unserialize(bytes), list(key, expected))

  # Truncate twice toward zero, first when scaling keys by 1024 and
  # then when halving them. Only the lower range boundary is included.
  x <- rep(c(3.75 / 1024, -3.75 / 1024, -2097152, 2097152), 256)
  bytes <- block(2, c(1, 0), list(x), slope = 32768L)
  expected <- rep(c(1L, -1L, -1073741824L, 0L), 4)
  expect_identical(rws_unserialize(bytes), list(x, expected))

  # A coefficient of 6400/65536 converts units of 1/1024 to hundredths.
  # The first residual is the marker for a verbatim negative zero.
  x <- rep(c(0.25, -1.5), 512)
  planes <- rep(c(as.raw(255), raw(15)), 4)
  frame <- zstd_frame(c(planes, writeBin(-0, raw())))
  bytes <- block(2, c(1, 0), list(x), TRUE, 2, slope = 6400L, exceptions = 1L, frame = frame)
  if (packs_decimals())
    expect_true(identical(rws_unserialize(bytes), list(x, replace(x[1:16], 1, -0)), num.eq = FALSE))
  else
    expect_error(rws_unserialize(bytes), "cannot be read exactly")

  # A missing key contributes zero minutes, independently of the
  # writer's handling of missing values.
  first <- rep(c(NA_integer_, 1359L, NA_integer_, 1400L), 256)
  second <- rep(c(1400L, NA_integer_, NA_integer_, 1359L), 256)
  bytes <- block(5, keys, list(first, second))
  expected <- rep(c(-840L, 839L, 0L, 1L), 4)
  expect_identical(rws_unserialize(bytes), list(first, second, expected))

  expect_identical(rws_unserialize(block(3)), integer(16))
  expect_error(rws_unserialize(block(6)), "invalid column transform")
  expect_error(rws_unserialize(block(0)), "invalid column keys")
  expect_error(rws_unserialize(block(1, c(11, 0), list(a))), "invalid column keys")
  expect_error(rws_unserialize(block(1, c(1, 1), list(a))), "invalid column keys")
  expect_error(rws_unserialize(block(1, keys, list(a, integer(1025)))), "unavailable column key")
  expect_error(rws_unserialize(block(1, keys, list(a, b), start = 1009L)), "unavailable column key")
  expect_error(rws_unserialize(block(1, keys, list(a, b), start = 524273L)), "invalid column offset")
  expect_error(rws_unserialize(block(2, c(1, 0), list(a))), "invalid column transform")
  expect_error(rws_unserialize(block(3, start = 1L)), "invalid mixed-radix block")
  expect_error(rws_unserialize(block(4, real = TRUE)), "invalid mixed-radix block")
  expect_error(rws_unserialize(block(5, c(1, 0), list(b))), "invalid column keys")
  expect_error(rws_unserialize(block(5, keys, list(a, b))), "invalid mixed-radix key")
  expect_error(rws_unserialize(block(5, keys, list(as.double(a), b))), "unavailable column key")
  expect_error(rws_unserialize(block(3, frame = raw())), "short column header")
  expect_error(rws_unserialize(block(3, frame = raw(6))), "invalid column frame")
  frame <- zstd_frame(c(as.raw(1), raw(63)))
  expect_error(rws_unserialize(block(3, frame = frame)), "mixed-radix value out of range")
  too_many <- block(1, keys, list(a, b), TRUE, exceptions = 3L)
  expect_error(rws_unserialize(too_many), "invalid column transform")
  frame <- zstd_frame(rep(as.raw(255), 64))
  expect_error(rws_unserialize(block(1, keys, list(a, b), TRUE, frame = frame)), "missing column exception")
  frame <- zstd_frame(raw(72))
  bytes <- block(1, keys, list(a, b), TRUE, exceptions = 1L, frame = frame)
  expect_error(rws_unserialize(bytes), "unused column exception")
})
