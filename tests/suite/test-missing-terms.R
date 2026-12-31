quiet_na <- readBin(as.raw(c(0xa2, 7, 0, 0, 0, 0, 0xf8, 0x7f)), "double", 1L, endian = "little")

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
}

# Flip bits of each element, given the bytes to exclusive-or into it.
flip <- function(x, mask) {
  bytes <- writeBin(x, raw(), endian = "little")
  readBin(xor(bytes, rep(as.raw(mask), length(x))), typeof(x), length(x), endian = "little")
}
marker <- list(integer = c(0, 0, 0, 1), double = c(0, 0, 0, 0, 0, 0, 0, 1))

# The first byte of each derived block, for a list written with only
# derived columns and this trial.
fills <- function(x) {
  bytes <- rws_serialize(x, "compact")
  expect_true(same_bits(rws_unserialize(bytes), x))
  expect_identical(rws_serialize(x, "balanced"), bytes)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  first <- as.integer(bytes[at])
  expect_identical(has_feature(bytes, "missing_terms"), any(first >= 16L))
  first
}

# What the last vector of 'x' takes.
last_bytes <- function(x) {
  length(rws_serialize(x, "compact")) - length(rws_serialize(x[-length(x)], "compact"))
}

terms <- function(n = 20000L) {
  a <- rnorm(n)
  b <- rnorm(n)
  a[sample.int(n, n %/% 10L)] <- NA_real_
  list(a, b)
}

test_that("a missing term predicts the missing value that most of its rows have", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_MISSING_TERMS"))
  skip_if_not(packs_decimals())
  set.seed(652)
  x <- terms()
  missing <- is.na(x[[1]])
  difference <- x[[1]] - x[[2]]

  # R's NA, the one that arithmetic leaves on most platforms, and zero
  # with one row left as it is: a block without a missing value of its own
  # is as earlier versions wrote it.
  for (case in list(list(NA_real_, 0x28L), list(quiet_na, 0x38L), list(0, 0x18L), list(-1, 0x28L))) {
    y <- replace(difference, missing, case[[1]])
    y[which(missing)[1:3]] <- c(NA_real_, NaN, Inf)
    # the majority is what decides, and here nothing but the three rows is
    # one of the fills
    expect_identical(fills(c(x, list(y))), case[[2]])
    expect_lt(last_bytes(c(x, list(y))), if (identical(case[[1]], -1)) 12000L else 200L)
  }

  y <- replace(difference, missing, 0)
  expect_identical(fills(c(x, list(y))), 8L)
})

test_that("a target that is missing on its own takes the marker", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_MISSING_TERMS"))
  skip_if_not(packs_decimals())
  set.seed(653)
  x <- terms()
  y <- x[[1]] / x[[2]]
  alone <- sample.int(length(y), 4000L)
  y[is.na(x[[1]])] <- NA_real_
  y[alone] <- NA_real_
  expect_identical(fills(c(x, list(y))), 0x2aL)
  taken <- last_bytes(c(x, list(y)))
  expect_lt(taken, 4000L)
  Sys.setenv(RWS_MISSING_TERMS = 0)
  expect_gt(last_bytes(c(x, list(y))), 5L * taken)
  expect_identical(fills(c(x, list(y))), 0x0aL)
  Sys.setenv(RWS_MISSING_TERMS = 1)

  # Where no term is missing, the marker alone is worth the feature.
  whole <- list(rnorm(20000L), x[[2]])
  y <- replace(whole[[1]] + whole[[2]], alone, NA_real_)
  expect_identical(fills(c(whole, list(y))), 0x17L)

  # Without a missing target the switch changes nothing.
  y <- whole[[1]] + whole[[2]]
  expect_identical(fills(c(whole, list(y))), 7L)
  # Nor where only the quiet NA is, which the marker does not stand for.
  expect_identical(fills(c(whole, list(replace(y, alone, quiet_na)))), 7L)
})

test_that("a correction that is the marker, or stands for NA, keeps its bits", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_MISSING_TERMS"))
  skip_if_not(packs_decimals())
  set.seed(654)
  specials <- c(NA_real_, quiet_na, NaN, -NaN, Inf, -Inf, 0, -0, 1)
  for (integer in c(FALSE, TRUE)) {
    x <- terms()
    if (integer)
      x <- lapply(x, function(v) as.integer(v * 1e4))
    y <- x[[1]] + x[[2]]
    y[seq(1L, 20000L, 11L)] <- NA
    at <- seq(5L, 20000L, 101L)
    for (case in list(list(NA_real_, 0x27L), list(0, 0x17L), list(quiet_na, 0x37L))) {
      fill <- case[[1]]
      expected <- if (integer && is.na(fill)) 0x27L else case[[2]]
      y[is.na(x[[1]])] <- if (integer) as.integer(fill) else fill
      marked <- y
      marked[at] <- flip(y[at], marker[[typeof(y)]])
      if (!integer)
        marked[at + 1L] <- rep_len(specials, length(at))
      expect_identical(fills(c(x, list(marked))), expected)
    }
  }
})

test_that("fits and recycled tables take a fill too", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_MISSING_TERMS"))
  skip_if_not(packs_decimals())
  set.seed(655)
  x <- terms()[[1]]
  fahrenheit <- replace(x * 1.8 + 32, is.na(x), NA_real_)
  expect_identical(fills(list(x, fahrenheit)), 0x24L)

  m <- matrix(x, 2000L)
  swept <- sweep(m, 2L, runif(10L), "/")
  swept[is.na(m)] <- NA_real_
  expect_identical(fills(list(m, swept)), 0x29L)
  expect_lt(last_bytes(list(m, swept)), 300L)
})

test_that("whole-number quotients and remainders take a fill in any build", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_MISSING_TERMS"))
  set.seed(655)
  time <- sample.int(2359L, 20000L, TRUE)
  # their sample allows two misses, and a missing target is one
  time[seq(2L, 20000L, 200L)] <- NA
  expect_identical(fills(list(time, time %/% 100L)), 0x25L)
  expect_identical(fills(list(time, time %% 100L)), 0x26L)
})

test_that("a zero divisor takes the fill of a missing term", {
  scope_compression_test(on = c("RWS_DERIVED", "RWS_MISSING_TERMS"))
  skip_if_not(packs_decimals())
  set.seed(656)
  x <- rnorm(20000L)
  base <- sample(0:9, 20000L, TRUE)
  ratio <- ifelse(base == 0L, NA_real_, x / base)
  expect_identical(fills(list(x, base, ratio)), 0x2aL)
  expect_lt(last_bytes(list(x, base, ratio)), 200L)
})

test_that("fills have decoding examples and check their headers", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "derived", "sums", "ratios", "changes", "missing_terms")
  first <- rep(c(1, NA, 3, Inf), 256)
  second <- rep(c(2, 5, NaN, 1), 256)
  vector <- function(x) c(as.raw(0x0d), varints(length(x)), writeBin(x, raw(), endian = "little"))
  # 16 doubles, or 16 integers, from their corrections before the shuffle
  block <- function(method, corrections = raw(size), integer = FALSE, bits = header) {
    size <- if (integer) 64L else 128L
    items <- c(as.raw(c(0x91, 3)), vector(first), vector(second), as.raw(c(if (integer) 0x8c else 0x8d, 16)))
    shuffled <- as.vector(t(matrix(corrections, size %/% 16L)))
    payload <- c(
      as.raw(c(method, 1)), writeBin(2L, raw(), size = 2L, endian = "little"),
      raw(4), zstd_frame(shuffled)
    )
    tag <- c(varints(size), as.raw(if (integer) 0xe0 else 0xf0))
    with_digest(c(
      bits, varints(length(items)), as.raw(0), items, tag, varints(length(payload)), payload,
      as.raw(c(1, 0, 31))
    ))
  }

  invalid <- "invalid derived column transform"
  expect_error(rws_unserialize(block(0x47)), invalid)
  expect_error(rws_unserialize(block(0xf7)), invalid)
  expect_error(rws_unserialize(block(0x37, integer = TRUE)), invalid)
  expect_error(rws_unserialize(block(0x2b)), invalid)
  expect_error(rws_unserialize(block(0x2e, bits = set_features(header, "logarithms"))), invalid)
  expect_error(rws_unserialize(block(0x23)), "invalid column transform")
  unmarked <- set_features(header, "missing_terms", value = FALSE)
  expect_error(rws_unserialize(block(0x27, bits = unmarked)), "invalid column transform")
  no_sums <- set_features(header, "sums", value = FALSE)
  expect_error(rws_unserialize(block(0x27, bits = no_sums)), "invalid column transform")
  no_quotients <- set_features(header, "ratios", value = FALSE)
  expect_error(rws_unserialize(block(0x2a, bits = no_quotients)), "invalid column transform")
  if (!packs_decimals()) {
    expect_error(rws_unserialize(block(0x27)), "cannot be read exactly")
    skip("no exact arithmetic")
  }

  last <- function(...) rws_unserialize(block(...))[[3]]
  expect_true(same_bits(last(0x07), rep(c(3, 0, 0, 0), 4)))
  expect_true(same_bits(last(0x17), rep(c(3, 0, 0, 0), 4)))
  expect_true(same_bits(last(0x27), rep(c(3, NA, NA, NA), 4)))
  expect_true(same_bits(last(0x37), rep(c(3, quiet_na, quiet_na, quiet_na), 4)))
  expect_identical(last(0x27, integer = TRUE), rep(c(3L, NA, NA, NA), 4))

  # The marker is NA wherever that is not what the block predicts.
  marks <- rep(as.raw(marker$double), 16)
  # A block without a fill has no marker, whatever the file says.
  expect_true(same_bits(last(0x07, marks), flip(rep(c(3, 0, 0, 0), 4), marker$double)))
  expect_true(same_bits(last(0x17, marks), rep(NA_real_, 16)))
  expect_true(same_bits(last(0x37, marks), rep(NA_real_, 16)))
  flipped <- flip(NA_real_, marker$double)
  expect_true(same_bits(last(0x27, marks), rep(c(NA, flipped, flipped, flipped), 4)))
  marks <- rep(as.raw(marker$integer), 16)
  expect_identical(last(0x17, marks, integer = TRUE), rep(NA_integer_, 16))

  # The ratio (second / first) keeps negative zero and subnormals. An
  # infinite divisor takes the fill even though the quotient would be zero.
  tiny <- .Machine$double.xmin * .Machine$double.eps
  big <- .Machine$double.xmax
  first <- rep(c(1, 1, 1, 0.5, 0, -Inf, 1, 1), 128)
  second <- rep(c(-0, tiny, big, big, 1, 1, Inf, NA), 128)
  expect_true(same_bits(last(0x2a), rep(c(-0, tiny, big, NA, NA, NA, NA, NA), 2)))
})
