logarithm_methods <- c(log = 12L, difference = 13L)

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
}

# Where the derived blocks of a stream start.
derived_at <- function(bytes) {
  blocks <- written_blocks(bytes)
  blocks$payload[blocks$filter == "column"]
}

# What the last vector of 'x' takes, having checked that it is written as
# logarithms, with the header's method, and reads back.
logarithm_bytes <- function(x, method) {
  bytes <- rws_serialize(x, "compact")
  expect_true(same_bits(rws_unserialize(bytes), x))
  expect_true(has_feature(bytes, "logarithms"))
  expect_true(has_feature(bytes, "derived"))
  at <- derived_at(bytes)
  expect_true(all(bitwAnd(as.integer(bytes[at]), 15L) == logarithm_methods[[method]]))
  length(bytes) - length(rws_serialize(x[-length(x)], "compact"))
}

# Prices of 'rows' days, one column for each of 'columns' stocks.
prices <- function(rows, columns = 1L) {
  steps <- matrix(rnorm(rows * columns, 0, 0.01), rows)
  round(exp(apply(steps, 2, cumsum) + 4), 2)
}

# Every function of src/rws-log.c, for the arguments below.
logarithm_functions <- c(log = 1L, log1p = 2L, log2 = 3L, log10 = 4L)
logarithms <- function(x, name) {
  .Call(rws:::r_rws_logarithms, x, logarithm_functions[[name]])
}

# log() without a correction, whatever this C library makes of it, so that a
# test can say how little is left.
exact_log <- function(x) {
  x[] <- logarithms(as.double(x), "log")
  x
}

test_that("each logarithm of an earlier column is predicted", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  skip_if_not(computes_logarithms())
  set.seed(689)
  x <- rlnorm(40000L, 3)
  counts <- rpois(40000L, 400) + 1L
  # log() and log1p() of these are within the tolerance of the search of
  # each other, and only one of them gives a target to the bit
  close <- 5e13 + sample.int(1e6L, 40000L) * 1e7
  for (key in list(x, counts, close)) {
    for (name in names(logarithm_functions)) {
      y <- list(key, logarithms(as.double(key), name))
      expect_lt(logarithm_bytes(y, "log"), 100L)
      bytes <- rws_serialize(y, "compact")
      expect_identical(as.integer(bytes[derived_at(bytes) + 2L]), rep(logarithm_functions[[name]], 2L))
    }
  }
})

test_that("the logarithms of any C library are predicted, with corrections", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  skip_if_not(computes_logarithms())
  set.seed(698)
  x <- rlnorm(40000L, 3)
  m <- matrix(x, 2000L)
  for (y in list(log(x), log1p(x), log2(x), log10(x)))
    expect_lt(logarithm_bytes(list(x, y), "log"), 80000L)
  for (y in list(diff(log(x)), diff(log(m)), diff(log(m), lag = 5L)))
    expect_lt(logarithm_bytes(list(if (is.matrix(y)) m else x, y), "difference"), 80000L)
})

test_that("a column that nothing varies with is not taken for one of small differences", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  skip_if_not(computes_logarithms())
  set.seed(699)
  x <- 1 + sample(0:1, 20000L, TRUE) * 2^-44
  y <- c(NA, diff(exact_log(x)))
  bytes <- rws_serialize(list(x, rep(2, 20000L), y), "compact")
  expect_identical(as.integer(bytes[derived_at(bytes) + 1L]), 2L)
  expect_true(same_bits(rws_unserialize(bytes)[[3]], y))
})

test_that("differences of logarithms are predicted whichever rows were left out", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG", "RWS_MISSING_TERMS"))
  skip_if_not(computes_logarithms())
  set.seed(690)
  x <- as.vector(prices(40000L))
  expect_lt(logarithm_bytes(list(x, diff(exact_log(x))), "difference"), 4000L)
  expect_lt(logarithm_bytes(list(x, diff(exact_log(x), lag = 21L)), "difference"), 4000L)
  expect_lt(logarithm_bytes(list(x, c(NA, diff(exact_log(x)))), "difference"), 4000L)

  # a column at a time, whether or not the first row is there
  m <- prices(2000L, 20L)
  returns <- diff(exact_log(m))
  expect_identical(dim(returns), c(1999L, 20L))
  expect_lt(logarithm_bytes(list(m, returns), "difference"), 4000L)
  expect_lt(logarithm_bytes(list(m, diff(exact_log(m), lag = 5L)), "difference"), 4000L)

  # one group after another, each with a first row that has no return
  group <- rep(1:20, each = 2000L)
  y <- c(NA, diff(exact_log(as.vector(m))))
  y[!duplicated(group)] <- NA
  expect_lt(logarithm_bytes(list(as.vector(m), y), "difference"), 4000L)
})

test_that("a difference is predicted across the runs and blocks of a vector", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  skip_if_not(computes_logarithms())
  set.seed(691)
  # lags under, at and over the run of rows that are predicted at a time,
  # and columns that a block starts and ends partway through
  for (lag in c(1L, 255L, 256L, 257L, 1000L, 40000L)) {
    x <- as.vector(prices(150000L))
    expect_lt(logarithm_bytes(list(x, diff(exact_log(x), lag = lag)), "difference"), 8000L)
  }
  m <- prices(70001L, 3L)
  expect_lt(logarithm_bytes(list(m, diff(exact_log(m), lag = 300L)), "difference"), 12000L)
  # columns shorter than a lag
  m <- matrix(rlnorm(30L * 5000L), 30L)
  expect_lt(logarithm_bytes(list(m, diff(exact_log(m), lag = 20L)), "difference"), 4000L)
  # one row of each column is left
  m <- matrix(rlnorm(2L * 20000L), 2L)
  returns <- diff(exact_log(m))
  expect_identical(dim(returns), c(1L, 20000L))
  expect_lt(logarithm_bytes(list(m, returns), "difference"), 4000L)
})

test_that("arguments without a logarithm keep every bit of the result", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG", "RWS_MISSING_TERMS"))
  skip_if_not(computes_logarithms())
  set.seed(692)
  x <- rlnorm(20000L, 3)
  at <- sample.int(20000L, 1200L)
  x[at] <- c(0, -0, -1, Inf, -Inf, NA, NaN, 2^-1074, 2^-1022, .Machine$double.xmax, -0.5, 1)
  for (f in list(log, log1p, log2, log10)) {
    y <- suppressWarnings(f(x))
    expect_lt(logarithm_bytes(list(x, y), "log"), 20000L)
    # a caller who cleans the result up
    y[!is.finite(y)] <- NA
    expect_lt(logarithm_bytes(list(x, y), "log"), 20000L)
  }
  expect_lt(logarithm_bytes(list(x, diff(suppressWarnings(log(x)))), "difference"), 20000L)

  # A row can differ from what the block says in any of its bits.
  at <- sample.int(19999L, 200L)
  random <- readBin(random_raw(1600L), "double", 200L, endian = "little")
  expect_lt(logarithm_bytes(list(x, replace(suppressWarnings(log(x)), at, random)), "log"), 20000L)
  expect_lt(logarithm_bytes(list(x, replace(diff(suppressWarnings(log(x))), at, random)), "difference"), 20000L)
})

test_that("only logarithms are taken for logarithms", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  set.seed(693)
  x <- rlnorm(20000L, 3)
  others <- list(
    sqrt(x), log(x) + 1e-9, log(rev(x)), rnorm(20000L), round(log(x), 3), rep(0, 20000L),
    rep(NA_real_, 20000L), log(x)[-1L], log(x)[1:19000], numeric(), 1
  )
  for (y in others)
    expect_false(has_feature(rws_serialize(list(x, y), "compact"), "logarithms"))
  # the logarithms before their argument
  expect_false(has_feature(rws_serialize(list(log(x), x), "compact"), "logarithms"))
})

test_that("RWS_LOG turns logarithms off in the modes that try them", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  skip_if_not(computes_logarithms())
  set.seed(694)
  x <- rlnorm(20000L, 3)
  x <- list(x, log(x))
  expect_true(has_feature(rws_serialize(x, "balanced"), "logarithms"))
  expect_false(has_feature(rws_serialize(x, "fast"), "logarithms"))
  Sys.setenv(RWS_LOG = "0")
  expect_false(has_feature(rws_serialize(x, "compact"), "logarithms"))
  Sys.unsetenv("RWS_LOG")
  Sys.setenv(RWS_DERIVED = "0")
  expect_false(has_feature(rws_serialize(x, "compact"), "logarithms"))
})

test_that("a whole column that 24 MiB of later vectors have displaced has logarithms", {
  skip_if_not(computes_logarithms())
  set.seed(771)
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG", "RWS_ROW_MAPS"))
  frame <- data.frame(id = sample.int(1e6L, 4096L), price = rlnorm(4096L, 3))
  filler <- rep(c(0.5, 1.5), 25L * 65536L)
  # The whole columns count from 49, newest first: the filler, then the price.
  for (y in list(log(frame$price), diff(log(frame$price)))) {
    x <- list(frame, filler, y)
    bytes <- rws_serialize(x, "balanced")
    expect_true(has_feature(bytes, "logarithms"))
    expect_true(has_feature(bytes, "row_maps"))
    expect_true(all(bytes[derived_at(bytes) + 1L] == as.raw(50)))
    expect_true(same_bits(rws_unserialize(bytes), x))
  }
})

test_that("a column of a row map and a key of over 24 MiB have logarithms", {
  skip_if_not(computes_logarithms())
  set.seed(695)
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG", "RWS_ROW_MAPS"))
  frame <- data.frame(id = sample.int(1e6L, 30000L), price = rlnorm(30000L, 3))
  subset <- frame[sort(sample.int(30000L, 20000L)), ]
  subset$log <- log(subset$price)
  x <- list(frame, subset)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(has_feature(bytes, "logarithms"))
  expect_true(same_bits(rws_unserialize(bytes), x))

  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  x <- rlnorm(24L * 2^17 + 40000L, 3)
  for (y in list(log(x), diff(log(x)))) {
    bytes <- rws_serialize(list(x, y), "balanced")
    expect_true(has_feature(bytes, "long_keys"))
    expect_true(has_feature(bytes, "logarithms"))
    expect_true(same_bits(rws_unserialize(bytes), list(x, y)))
  }
  unmarked <- redigest(set_features(bytes, "long_keys", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid derived column offset")

  # The differences end where the first 24 MiB of the key do, and only the
  # lag takes them past that.
  y <- diff(log(x), lag = 40000L)
  expect_length(y, 24L * 2^17)
  bytes <- rws_serialize(list(x, y), "balanced")
  expect_true(has_feature(bytes, "long_keys"))
  expect_true(same_bits(rws_unserialize(bytes), list(x, y)))
  unmarked <- redigest(set_features(bytes, "long_keys", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid derived column offset")

  # After a callback the writer has only those 24 MiB, and the blocks that
  # they cover are still predicted: 95 of them, and not the one that the
  # last row of the 24 MiB would be the earlier term of.
  y <- diff(log(x))
  x <- list(x, calls_back(), y)
  bytes <- rws_serialize(x, "balanced")
  expect_false(has_feature(bytes, "long_keys"))
  expect_length(derived_at(bytes), 95L)
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("the newest column that a vector is the logarithms of is taken", {
  skip_if_not(computes_logarithms())
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG", "RWS_ROW_MAPS"))
  set.seed(697)
  frame <- data.frame(id = sample.int(1e6L, 30000L), price = rlnorm(30000L, 3))
  subset <- frame[sort(sample.int(30000L, 20000L)), ]
  # an older vector that is off by one in the last place, and nearly gives them
  near <- subset$price * (1 + 2^-52)
  subset$log <- log(subset$price)
  bytes <- rws_serialize(list(near, frame, subset), "compact")
  at <- derived_at(bytes)
  expect_identical(as.integer(bytes[at]), 12L)
  # a column of a row map, which follow the 16 others
  expect_gt(as.integer(bytes[at + 1L]), 16L)
})

test_that("logarithms have decoding examples and check their headers", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "derived", "logarithms")
  # powers of two, whose logarithms to base 2 are whole
  key <- rep(c(1, 2, 8, 0.25, 0, -1, Inf, NA), 128)
  block <- function(method, param, rows = NULL, start = 0L, integer = FALSE, bits = header, n = 16L, frame = zstd_frame(raw(size))) {
    size <- n * if (integer) 4L else 8L
    items <- c(
      as.raw(c(0x91, 2, 0x0d)), varints(length(key)), writeBin(key, raw(), endian = "little"),
      as.raw(if (integer) 0x8c else 0x8d), varints(n)
    )
    payload <- c(
      as.raw(c(method, 1)), writeBin(as.integer(param), raw(), size = 2L, endian = "little"),
      writeBin(start, raw(), endian = "little"),
      if (!is.null(rows)) writeBin(rows, raw(), endian = "little"), frame
    )
    tag <- c(varints(size), as.raw(if (integer) 0xe0 else 0xf0))
    with_digest(c(
      bits, varints(length(items)), as.raw(0), items, tag, varints(length(payload)), payload,
      as.raw(c(1, 0, 31))
    ))
  }

  invalid <- "invalid derived column transform"
  expect_error(rws_unserialize(block(12, 0)), invalid)
  expect_error(rws_unserialize(block(12, 5)), invalid)
  expect_error(rws_unserialize(block(13, 0, 0L)), invalid)
  expect_error(rws_unserialize(block(14, 1)), invalid)
  expect_error(rws_unserialize(block(15, 1)), invalid)
  expect_error(rws_unserialize(block(12, 1, integer = TRUE)), invalid)
  expect_error(rws_unserialize(block(13, 1, 0L, integer = TRUE)), invalid)
  expect_error(rws_unserialize(block(13, 1, frame = raw(4))), "short derived column header")
  unmarked <- set_features(header, "logarithms", value = FALSE)
  expect_error(rws_unserialize(block(12, 1, bits = unmarked)), "invalid column transform")
  expect_error(rws_unserialize(block(13, 1, 0L, bits = unmarked)), "invalid column transform")

  # Rows past the key: at once, after the rows that diff() left out of each
  # column, and where the row would not fit in 32 bits.
  offset <- "invalid derived column offset"
  expect_error(rws_unserialize(block(12, 1, start = 1009L)), offset)
  expect_error(rws_unserialize(block(13, 1, 0L, start = 1009L)), offset)
  expect_error(rws_unserialize(block(13, 1, 1023L, start = 1008L)), offset)
  expect_error(rws_unserialize(block(13, 1, 2L, start = 672L)), offset)
  expect_error(rws_unserialize(block(13, 65535, 1L)), offset)
  expect_error(rws_unserialize(block(13, 65535, 1L, start = -16L)), offset)
  # the last of these is in row 2^32 + 1
  expect_error(rws_unserialize(block(13, 1, 1L, start = 2147483633L)), offset)

  if (!computes_logarithms()) {
    expect_error(rws_unserialize(block(12, 3)), "cannot be read exactly")
    skip("no exact logarithms")
  }
  last <- function(...) rws_unserialize(block(...))[[2]]
  expect_true(same_bits(last(12, 3), rep(c(0, 1, 3, -2, 0, 0, 0, 0), 2)))
  # a fill for the rows without a logarithm
  filled <- set_features(header, "missing_terms")
  expect_true(same_bits(last(0x2c, 3, bits = filled), rep(c(0, 1, 3, -2, NA, NA, NA, NA), 2)))

  # A vector as long as the key has nothing before its first 'lag' rows.
  l <- logarithms(key, "log")
  finite <- function(x) replace(x, !is.finite(x), 0)
  expect_true(same_bits(last(13, 1, 0L), finite(c(NA, diff(l)))[1:16]))
  expect_true(same_bits(last(13, 3, 0L), finite(c(NA, NA, NA, diff(l, 3)))[1:16]))
  expect_true(same_bits(last(13, 65535, 0L, start = 1008L), numeric(16)))
  expect_true(same_bits(last(13, 1, 0L, start = 1008L), finite(diff(l))[1008:1023]))

  # One that diff() made has those rows of each column left out.
  for (shape in list(c(1024L, 1L), c(4L, 1L), c(4L, 2L), c(8L, 7L), c(512L, 300L))) {
    lag <- shape[2]
    expected <- finite(as.vector(diff(matrix(l, shape[1]), lag)))
    for (start in c(0L, 1L, 100L, length(expected) - 16L))
      expect_true(same_bits(last(13, lag, shape[1] - lag, start = start), expected[start + 1:16]))
    expect_error(rws_unserialize(block(13, lag, shape[1] - lag, start = length(expected) - 15L)), offset)
  }
})

test_that("a changed rounding mode is found before a logarithm is computed", {
  skip_if_not(computes_logarithms())
  scope_compression_test(on = c("RWS_DERIVED", "RWS_LOG"))
  set.seed(696)
  x <- rlnorm(20000L, 3)
  x <- list(x, log(x), diff(log(x)))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "logarithms"))
  down <- NULL
  local({
    scope_rounding_down()
    expect_false(.Call(rws:::r_rws_logarithms_exact))
    # A reader rounds to nearest, and a writer goes without.
    expect_true(same_bits(rws_unserialize(bytes), x))
    down <<- rws_serialize(x, "compact")
    expect_false(has_feature(down, "logarithms"))
  })
  expect_true(.Call(rws:::r_rws_logarithms_exact))
  expect_true(same_bits(rws_unserialize(down), x))
})

test_that("flushed subnormals change no logarithm", {
  skip_if_not(computes_logarithms())
  x <- c(2^-1074, -2^-1074, 2^-1023, 2^-1022, 2^-1021, 0, 1, 1 + 2^-52, 1 - 2^-53, 2^-60)
  kept <- lapply(names(logarithm_functions), function(name) logarithms(x, name))
  scope_flushed_subnormals()
  flushed <- lapply(names(logarithm_functions), function(name) logarithms(x, name))
  expect_true(same_bits(flushed, kept))
})

# The arguments cover both ends of each piece of the table at every
# exponent, what is around 1, whole cents, and what log1p() adds to 1. Each
# is exact, or one quotient. tests/qr/log-test.c has the same ones.
logarithm_arguments <- function() {
  low <- 1 + (0:255) / 256
  mantissas <- c(low, low + (1 / 256 - 2^-52))
  every <- as.vector(outer(mantissas, 2^(-1022:1023)))
  near <- 1 + (-2^17:2^17) / 2^36
  small <- as.vector(outer(mantissas, 2^(-80:-1)))
  c(every, near, seq_len(2^19) / 100, small, -small)
}

logarithm_digest <- function() {
  x <- logarithm_arguments()
  file <- tempfile()
  on.exit(unlink(file))
  y <- unlist(lapply(names(logarithm_functions), function(name) logarithms(x, name)))
  # Which NaN says that there is no logarithm is not part of a file. That
  # there is none is, so they count as a number that no logarithm is.
  y[is.nan(y)] <- 1e6
  writeBin(y, file, endian = "little")
  unname(tools::md5sum(file))
}

test_that("the logarithms are the same doubles from every compiler and processor", {
  skip_if_not(computes_logarithms())
  expect_identical(logarithm_digest(), "0e66707b1871887bc354f90f4e7ad7e6")
})

test_that("the logarithms are nearly always the ones nearest", {
  skip_if_not(computes_logarithms())
  # powers, whose logarithms are whole
  expect_identical(logarithms(2^(-1022:1023), "log2"), as.double(-1022:1023))
  expect_identical(logarithms(10^(0:22), "log10"), as.double(0:22))
  expect_identical(logarithms(1, "log"), 0)
  expect_identical(logarithms(0, "log1p"), 0)
  expect_identical(logarithms(2^-60, "log1p"), 2^-60)

  # The nearest doubles to logarithms of 300 bits. The C library of macOS 27
  # is a place off for the first five of each function.
  references <- list(
    log = c(
      "0x1.fa50073f63082p-2", "-0x1.689c4e5140809p-1",
      "0x1.3253d70a3d70ap+12", "0x1.0fe96b3a79e07p+3",
      "0x1.1ce3d70a3d70ap+9", "0x1.961894cdd9a9bp+2",
      "0x1.af7e147ae147bp+11", "0x1.04b1b2bb191bbp+3",
      "0x1.5d428f5c28f5cp+7", "0x1.4a692d1fe6785p+2",
      "0x1.26b3333333333p+7", "0x1.3f8a35edc4013p+2",
      "0x1.930be0ded288dp-7", "-0x1.197b635f81342p+2",
      "0x1.4ep+5", "0x1.dda853dee91c6p+1"
    ),
    log1p = c(
      "0x1.cd0f9fe8686e3p-53", "0x1.cd0f9fe8686e2p-53",
      "0x1.d9b019ebcf965p-53", "0x1.d9b019ebcf964p-53",
      "0x1.4eafee6c92e4cp-28", "0x1.4eafee5ee6687p-28",
      "0x1.f3c758a20cb12p-53", "0x1.f3c758a20cb11p-53",
      "0x1.ebaaee0c4ad2bp-28", "0x1.ebaaedeec889cp-28",
      "0x1.26b3333333333p+7", "0x1.3ff906ae49efbp+2",
      "0x1.930be0ded288dp-7", "0x1.90967a5c9c8ap-7",
      "0x1.fffffdf98p-1", "0x1.62e42eec639ebp-1"
    ),
    log2 = c(
      "0x1.9ad5c28f5c28fp+10", "0x1.55d658937b3e1p+3",
      "0x1.7eaf0a3d70a3dp+11", "0x1.728f6eadd2b2fp+3",
      "0x1.eef3d70a3d70ap+11", "0x1.7e6fca4c49bc5p+3",
      "0x1.933d70a3d70a4p+10", "0x1.54f9d0897b657p+3",
      "0x1.9ad5c28f5c28fp+11", "0x1.75d658937b3e1p+3",
      "0x1.26b3333333333p+7", "0x1.ccffa4c65e921p+2",
      "0x1.930be0ded288dp-7", "-0x1.9617b8d3186bbp+2",
      "0x1.4e73d70a3d70ap+11", "0x1.6c574e6ffdb56p+3"
    ),
    log10 = c(
      "0x1.6b03d70a3d70ap+10", "0x1.94bbe8fe3909dp+1",
      "0x1.366303c077819p-1", "-0x1.bd2ac778d0eb3p-3",
      "0x1.50ee68c37613bp-5", "-0x1.62c6f95f3c4a1p+0",
      "0x1.39230a691c1e4p-35", "-0x1.4e5a914455253p+3",
      "0x1.8ce851eb851ecp+11", "0x1.c03a4dc96def1p+1",
      "0x1.26b3333333333p+7", "0x1.158c7f5530152p+1",
      "0x1.930be0ded288dp-7", "-0x1.e8fbfa869fe29p+0",
      "0x1.20410f68146b6p+36", "0x1.5c6f89a284f63p+3"
    )
  )
  for (name in names(logarithm_functions)) {
    pairs <- matrix(as.numeric(references[[name]]), 2L)
    expect_identical(logarithms(pairs[1L, ], name), pairs[2L, ])
  }

  # whatever its library, R is close to the rest
  x <- logarithm_arguments()
  x <- x[x > 0]
  for (name in names(logarithm_functions)) {
    theirs <- get(name)(x)
    ours <- logarithms(x, name)
    expect_lt(max(abs(ours - theirs) / pmax(abs(theirs), 2^-1022)), 2^-51)
  }

  # none for these, whatever the C library makes of them
  none <- c(0, -0, -2, Inf, -Inf, NA, NaN, 2^-1074)
  for (name in c("log", "log2", "log10"))
    expect_false(any(is.finite(logarithms(none, name))))
  expect_false(any(is.finite(logarithms(c(-1, -2, Inf, -Inf, NA, 2^-1074), "log1p"))))
})
