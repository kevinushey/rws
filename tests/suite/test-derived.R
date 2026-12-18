derived_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  at[as.integer(bytes[at]) >= 6L]
}

check_derived <- function(x, methods) {
  Sys.setenv(RWS_DERIVED = 0)
  before <- rws_serialize(x, "compact")
  fast <- rws_serialize(x, "fast")
  balanced <- rws_serialize(x, TRUE)
  Sys.unsetenv("RWS_DERIVED")
  expect_identical(rws_serialize(x, "balanced"), balanced)
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), length(before))
  expect_identical(bitwAnd(as.integer(bytes[extension_bytes[1]]), 96L), 64L)
  expect_identical(has_feature(bytes, 35), any(methods >= 9))
  expect_identical(bytes, written_bytes(x, "compact"))
  expect_identical(bytes[derived_headers(bytes)], as.raw(methods))
  Sys.setenv(RWS_DERIVED = 1)
  expect_identical(rws_serialize(x, "fast"), fast)
  expect_identical(rws_serialize(x, TRUE), bytes)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(stats[["derived"]], as.numeric(length(methods)))
  expect_identical(stats[["column_blocks"]], stats[["derived"]])
  expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
  Sys.setenv(RWS_DERIVED = 0)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  bytes
}

test_that("changes of offset leave a slope visible in adjacent differences", {
  compression_test({
    set.seed(159)
    hour <- as.double(sample(0:23, 32768, TRUE))
    time <- 1500000000 + rep(0:127, each = 256) * 86400 + 3600 * hour
    expect_lt(cor(hour, time)^2, 0.01)
    Sys.setenv(RWS_LINEAR = 1)
    bytes <- rws_serialize(list(hour, time), "compact")
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "column"]
    expect_length(at, 1L)
    expect_identical(bytes[at], as.raw(2))
    expect_identical(readBin(bytes[at + 8:11], integer(), 1L), 3600L * 64L)
    expect_identical(bitwAnd(as.integer(bytes[extension_bytes[1]]), 96L), 32L)
    expect_identical(rws_unserialize(bytes), list(hour, time))
  })
})

test_that("affine predictions preserve double bits across blocks and changes of slope", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(160)
    x <- rnorm(65536L)
    y <- x * 1.8 + 32
    y[8193:32768] <- x[8193:32768] * -3 - 7
    y[32769:65536] <- as.vector(scale(x[32769:65536]))
    x[2:6] <- c(NA_real_, Inf, -Inf, NaN, -0)
    y[11:16] <- c(NA_real_, NaN, -0, Inf, -Inf, pi)
    y[30002] <- .Machine$double.xmin / 2
    y[65536] <- -0
    bytes <- check_derived(list(x, y), c(6, 6))
    at <- derived_headers(bytes)
    expect_identical(bytes[at + 2L], as.raw(c(2, 1)))
    expect_identical(readBin(bytes[at[1] + 8:11], integer(), 1L), 8192L)
    expect_identical(readBin(bytes[at[2] + 4:7], integer(), 1L), 32768L)
    expect_lt(length(bytes), length(rws_serialize(x, "compact")) + 60000L)
  })
})

test_that("quotients and remainders use floor division and keep every exception", {
  compression_test({
    set.seed(161)
    x <- sample(-50000:50000, 32768, TRUE)
    q <- as.double(x %/% 100L)
    r <- x %% 100L
    x[2:3] <- c(NA_integer_, -2147483647L)
    q[4:7] <- c(NA_real_, -0, NaN, Inf)
    r[8:9] <- c(NA_integer_, 2147483647L)
    bytes <- check_derived(list(x, q, r), 7:8)
    at <- derived_headers(bytes)
    expect_identical(bytes[at + 1L], as.raw(1:2))
    expect_identical(bytes[at + 2L], as.raw(c(100, 100)))
    z <- as.double(x)
    z[100:102] <- c(-Inf, 0.25, 2^40)
    check_derived(list(z, r), 8L)
  })
})

test_that("derived keys cover later rows and evict by payload count", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(162)
    x <- sample.int(1000000L, 524288L + 65536L, TRUE)
    bytes <- check_derived(list(x, 3L * x + 7L), rep(6, 9))
    last <- tail(derived_headers(bytes), 1L)
    expect_identical(readBin(bytes[last + 4:7], integer(), 1L), 524288L)

    key <- x[1:4096]
    gap <- lapply(1:16, function(i) integer(4096 + i))
    kept <- c(list(key), gap[1:15], list(key %% 10L))
    bytes <- check_derived(kept, 8L)
    expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(16))
    evicted <- c(list(key), gap, list(key %% 10L))
    before <- rws_serialize(evicted, "compact")
    Sys.setenv(RWS_DERIVED = 1)
    expect_identical(rws_serialize(evicted, "compact"), before)
  })
})

test_that("feature bits track winning filters in a workspace with payload references", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(163)
    x <- rnorm(32768L)
    key <- sample.int(100000L, 32768L, TRUE)
    value <- list(x, x[], key, -2L * key, 1.8 * x + 32, x)
    Sys.setenv(RWS_DEDUP_PAYLOADS = 1, RWS_LINEAR = 1, RWS_DERIVED = 1)
    file <- tempfile()
    on.exit(unlink(file))
    rws_save(file, list2env(list(value = value)), compress = "compact")
    bytes <- readBin(file, raw(), file.size(file))
    expect_identical(bitwAnd(as.integer(bytes[extension_bytes[1]]), 96L), 96L)
    expect_true(has_feature(bytes, 5))
    expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(3))
    set_compression_switches("0")
    out <- new.env()
    rws_load(file, out)
    expect_true(identical(out$value, value, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out$value[[1]], out$value[[6]]))
    expect_false(same_object(out$value[[1]], out$value[[2]]))
  })
})

test_that("sums and differences of earlier columns restore a linear fit", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(165)
    x <- rnorm(40000L)
    y <- 3 + 2 * x + rnorm(length(x))
    fit <- lm.fit(cbind(1, x), y)
    r <- fit$residuals
    fitted <- fit$fitted.values
    expect_identical(fitted, y - r)
    expect_gt(sum(fitted + r != y), 1000L)

    # Exact differences cost next to nothing. The newest key is 1.
    bytes <- check_derived(list(y, r, fitted), c(10, 10))
    at <- derived_headers(bytes)
    expect_identical(bytes[at + 1L], as.raw(c(2, 2)))
    expect_identical(bytes[at + 2L], as.raw(c(1, 1)))
    expect_lt(length(bytes) - length(rws_serialize(list(y, r), "compact")), 200L)

    # A response written last misses the sum in the last bits of some
    # rows, so the corrections cost more but still beat its 8 bytes.
    bytes <- check_derived(list(r, fitted, y), c(9, 9))
    expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(c(1, 1)))
    expect_lt(length(bytes) - length(rws_serialize(list(r, fitted), "compact")), length(y))

    # Residuals follow from a response and fitted values in any order of
    # keys. Missing and special values in either term predict zero and
    # are corrected like any other miss.
    fitted[c(3, 40000)] <- c(NA, Inf)
    y[5:9] <- c(NaN, -Inf, -0, 1e308, NA)
    r <- y - fitted
    r[5] <- -0
    check_derived(list(fitted, y, r), c(10, 10))
  })
})

test_that("sums and differences name their keys by place in the history", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(167)
    a <- rnorm(40000L)
    b <- rnorm(length(a))
    # A key of another length and an unrelated one sit between the terms.
    gap <- rnorm(5000L)
    noise <- runif(length(a))
    x <- list(a, gap, b, noise, a - b)
    bytes <- check_derived(x, c(10, 10))
    at <- derived_headers(bytes)
    expect_identical(bytes[at + 1L], as.raw(c(4, 4)))
    expect_identical(bytes[at + 2L], as.raw(c(2, 2)))
  })
})

test_that("integer totals and differences can mix keys of both widths", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(166)
    a <- sample(-1000000:1000000, 40000L, TRUE)
    # Sums of both signs round up and down to the integer total.
    b <- sample.int(1000000L, length(a), TRUE) + sample(c(-0.4, -0.2, 0.2, 0.4), length(a), TRUE)
    total <- as.integer(round(a + b))
    a[2] <- NA
    total[3:4] <- c(NA, .Machine$integer.max)
    # One block holds 65,536 integers.
    bytes <- check_derived(list(a, b, total), 9L)
    expect_identical(bytes[derived_headers(bytes) + 2L], as.raw(2))
    expect_lt(length(bytes) - length(rws_serialize(list(a, b), "compact")), 200L)
    difference <- b - a
    difference[1] <- 2^31
    check_derived(list(a, b, difference), c(10, 10))
  })
})

test_that("sums are tried when seven in eight usable sampled rows agree", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(168)
    Sys.setenv(RWS_DERIVED = 1)
    a <- rnorm(32768L)
    b <- rnorm(length(a))
    # The writer samples every 512th row of a block.
    sampled <- seq.int(1L, length(a), by = 512L)
    tried <- function(changed, missing = integer()) {
      y <- a + b
      y[sampled[changed]] <- y[sampled[changed]] + 1
      y[sampled[missing]] <- NA
      x <- list(a, b, y)
      bytes <- rws_serialize(x, "compact")
      expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
      has_feature(bytes, 35)
    }
    expect_true(tried(1:8))
    expect_false(tried(1:9))
    # Missing targets leave the sample, which needs 32 usable rows.
    expect_true(tried(1:4, 33:64))
    expect_false(tried(1:5, 33:64))
    expect_false(tried(integer(), 32:64))

    # A sum that agrees on 56 sampled rows comes first, but the exact
    # difference agrees on more. The newest key is b, then c, then a.
    # b is itself an affine function of c.
    c <- rnorm(length(a))
    b <- -c
    b[sampled[1:8]] <- b[sampled[1:8]] + 1
    x <- list(a, c, b, a - c)
    bytes <- check_derived(x, c(6, 10))
    at <- derived_headers(bytes)[2]
    expect_identical(bytes[at + 1L], as.raw(3))
    expect_identical(bytes[at + 2L], as.raw(2))
  })
})

test_that("columns written through a row map are keys for later derived blocks", {
  compression_test({
    skip_if_not(packs_decimals())
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
    set.seed(392)
    d <- data.frame(x = rnorm(40000L), y = round(50 * rnorm(40000L)))
    train <- d[d$x > -1, ]
    row.names(train) <- NULL
    fit <- lm.fit(cbind(1, train$x), train$y)
    r <- fit$residuals
    fitted <- fit$fitted.values
    expect_identical(fitted, train$y - r)

    x <- list(d, train, r, fitted)
    bytes <- rws_serialize(x, "compact")
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, 35))
    expect_true(has_feature(bytes, 37))
    expect_identical(bytes, written_bytes(x, "compact"))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    # The response is the newest mapped column, numbered after the 16
    # keys that older readers keep. The residuals are the newest key.
    at <- derived_headers(bytes)
    expect_length(at, 2L)
    expect_identical(bytes[at], as.raw(c(10, 10)))
    expect_identical(bytes[at + 1L], as.raw(c(17, 17)))
    expect_identical(bytes[at + 2L], as.raw(c(1, 1)))
    expect_lt(length(bytes) - length(rws_serialize(x[1:3], "compact")), 200L)

    # Readers keep the mapped columns only when the header asks.
    unmarked <- bytes
    unmarked[flags_byte + 4L] <- unmarked[flags_byte + 4L] & as.raw(0xdf)
    expect_error(rws_unserialize(redigest(unmarked)), "invalid derived column key")
    # train has two mapped columns.
    past <- bytes
    past[at[1] + 1L] <- as.raw(19)
    expect_error(rws_unserialize(redigest(past)), "invalid derived column key")
    past[at[1] + 1L] <- as.raw(18)
    expect_false(identical(rws_unserialize(redigest(past))[[4]], fitted))

    # A mapped second key alone also needs bit 37.
    x <- list(d, train, r, r - train$y)
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(bytes, 37))
    at <- derived_headers(bytes)
    expect_identical(bytes[at], as.raw(c(10, 10)))
    expect_identical(bytes[at + 1L], as.raw(c(1, 1)))
    expect_identical(bytes[at + 2L], as.raw(c(17, 17)))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

    # Without derived blocks the writer keeps no mapped columns.
    Sys.setenv(RWS_DERIVED = 0)
    bytes <- rws_serialize(x, "compact")
    expect_true(has_row_map(bytes))
    expect_false(has_feature(bytes, 37))
    expect_identical(rws_unserialize(bytes), x)
  })
})

test_that("a remainder of a mapped integer column needs no exact arithmetic", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
    set.seed(396)
    d <- data.frame(id = sample.int(1000000L, 8192L), b = rnorm(8192L))
    sub <- d[seq(2L, 8192L, 2L), ]
    row.names(sub) <- NULL
    x <- list(d, sub, sub$id %% 100L)
    bytes <- rws_serialize(x, "compact")
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, 37))
    expect_false(has_feature(bytes, 35))
    # b is the newest mapped column, then id. The divisor is 100.
    at <- derived_headers(bytes)
    expect_identical(bytes[at], as.raw(8))
    expect_identical(bytes[at + 1L], as.raw(18))
    expect_identical(bytes[at + 2L], as.raw(100))
    expect_identical(rws_unserialize(bytes), x)
  })
})

test_that("the history of mapped columns evicts its oldest and numbers the rest", {
  compression_test({
    skip_if_not(packs_decimals())
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
    set.seed(393)
    d <- data.frame(a = rnorm(4096), b = rnorm(4096))
    # Selections of distinct lengths, two mapped columns each. The history
    # keeps the newest 32 columns, from the fifth selection on.
    subs <- lapply(1:20, function(i) {
      sub <- d[-seq_len(i), ]
      row.names(sub) <- NULL
      sub
    })
    # A difference, so that neither target is a shifted copy of the other.
    kept <- subs[[5]]$a + subs[[5]]$b
    evicted <- subs[[4]]$a - subs[[4]]$b
    x <- c(list(d), subs, list(kept, evicted))
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(bytes, 37))
    # Mapped keys count from 17, newest first. The fifteen later
    # selections take 30 of them, then come b and a of the fifth.
    at <- derived_headers(bytes)
    expect_identical(bytes[at], as.raw(9))
    expect_identical(bytes[at + 1L], as.raw(47))
    expect_identical(bytes[at + 2L], as.raw(48))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  })
})

test_that("the history of mapped columns keeps them within 24 MiB", {
  compression_test({
    skip_if_not(packs_decimals())
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
    set.seed(394)
    n <- 524288L
    d <- data.frame(a = rnorm(n), b = rnorm(n))
    # Each mapped column takes almost 4 MiB, so the budget holds the
    # columns of the last three selections, well short of 32 keys.
    subs <- lapply(1:4, function(i) {
      sub <- d[-seq_len(i), ]
      row.names(sub) <- NULL
      sub
    })
    kept <- subs[[2]]$a + subs[[2]]$b
    evicted <- subs[[1]]$a - subs[[1]]$b
    x <- c(list(d), subs, list(kept, evicted))
    bytes <- rws_serialize(x, "compact")
    at <- derived_headers(bytes)
    expect_gt(length(at), 0L)
    expect_true(all(bytes[at] == as.raw(9)))
    expect_true(all(bytes[at + 1L] == as.raw(21)))
    expect_true(all(bytes[at + 2L] == as.raw(22)))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  })
})

test_that("derived blocks look at the newest 16 keys across both histories", {
  compression_test({
    skip_if_not(packs_decimals())
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
    set.seed(395)
    d <- data.frame(a = rnorm(4096), b = rnorm(4096))
    sub <- d[-1L, ]
    row.names(sub) <- NULL
    others <- lapply(1:15, function(i) rnorm(4095))
    total <- sub$a + sub$b

    # Fifteen later literals of the same length leave room for b alone.
    x <- c(list(d, sub), others, list(total))
    bytes <- rws_serialize(x, "compact")
    expect_length(derived_headers(bytes), 0L)
    expect_identical(rws_unserialize(bytes), x)

    # Written before the selection, they leave room for both.
    x <- c(list(d), others, list(sub, total))
    bytes <- rws_serialize(x, "compact")
    at <- derived_headers(bytes)
    expect_identical(bytes[at], as.raw(9))
    expect_identical(bytes[at + 1L], as.raw(17))
    expect_identical(bytes[at + 2L], as.raw(18))
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  })
})

test_that("unrelated data and losing predictions leave the format alone", {
  compression_test({
    set.seed(164)
    key <- runif(32768)
    y <- runif(length(key))
    # Even an exact fit on every sampled position can be a bad plan.
    at <- seq.int(1L, length(y), by = 512L)
    y[at] <- 2 * key[at]
    # A sum that holds only on the sample is tried and loses.
    other <- runif(length(y))
    z <- runif(length(y))
    z[at] <- key[at] + other[at]
    for (x in list(list(key, rnorm(length(y))), list(key, y), list(key, other, z))) {
      Sys.setenv(RWS_DERIVED = 0)
      before <- rws_serialize(x, "compact")
      Sys.setenv(RWS_DERIVED = 1)
      expect_identical(rws_serialize(x, "compact"), before)
    }
  })
})

test_that("derived blocks have independent decoding examples and check their headers", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[extension_bytes[1]] <- as.raw(64)
  key <- rep(c(1 + 2^-27, -101, 0, 101), 256)
  items <- c(as.raw(c(0x91, 2, 0x0d)), varints(length(key)), writeBin(key, raw()), as.raw(c(0x8d, 16)))
  prefix <- c(varints(length(items)), as.raw(0), items)
  segment <- function(end, slope = 1, offset = 0) {
    c(writeBin(as.integer(end), raw()), writeBin(c(slope, offset), raw()))
  }
  block <- function(method, param, model = raw(), id = 1, start = 0L, frame = zstd_frame(raw(128))) {
    payload <- c(
      as.raw(c(method, id)), writeBin(as.integer(param), raw(), size = 2L),
      writeBin(start, raw()), model, frame
    )
    with_digest(c(header, prefix, varints(128), as.raw(0xf0), varints(length(payload)), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(block(7, 100)), list(key, rep(c(0, -2, 0, 1), 4)))
  expect_identical(rws_unserialize(block(8, 100)), list(key, rep(c(0, 99, 0, 1), 4)))
  expect_error(rws_unserialize(block(9, 1)), "invalid column transform")
  expect_error(rws_unserialize(block(7, 1)), "invalid derived column transform")
  expect_error(rws_unserialize(block(7, 10, id = 2)), "invalid derived column key")
  expect_error(rws_unserialize(block(7, 10, start = 1009L)), "invalid derived column offset")
  expect_error(rws_unserialize(block(8, 10, frame = raw(8))), "invalid derived column frame")
  expect_error(rws_unserialize(block(6, 0)), "invalid derived column transform")
  expect_error(rws_unserialize(block(6, 17)), "invalid derived column transform")
  expect_error(rws_unserialize(block(6, 2)), "short derived column header")
  unmarked <- block(7, 10)
  unmarked[extension_bytes[1]] <- as.raw(32)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid column transform")
  expect_error(rws_unserialize(block(2, 10)), "invalid column transform")

  # A fused multiply-add would give -2^-54 for the first row.
  bytes <- block(6, 2, c(segment(1, 1 - 2^-27, -1), segment(16, 2, 3)))
  if (packs_decimals()) {
    expected <- list(key, c(0, key[2:16] * 2 + 3))
    expect_true(identical(rws_unserialize(bytes), expected, num.eq = FALSE))
    expect_error(rws_unserialize(block(6, 1, segment(15))), "incomplete derived column segments")
    expect_error(rws_unserialize(block(6, 1, segment(17))), "invalid derived column segment")
    expect_error(rws_unserialize(block(6, 1, segment(16, Inf))), "invalid derived column segment")
    expect_error(rws_unserialize(block(6, 2, c(segment(8), segment(8)))), "invalid derived column segment")
  } else {
    expect_error(rws_unserialize(bytes), "cannot be read exactly")
  }
})

test_that("sums and differences have decoding examples and check both keys", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[extension_bytes[1]] <- as.raw(64)
  header[flags_byte + 4L] <- as.raw(8)
  first <- rep(c(1 + 2^-27, -101, 0, 101), 512)
  second <- rep(c(2^-27, 0.5, -0, 202), 256)
  # An overflowing sum or difference predicts positive zero.
  big <- .Machine$double.xmax
  first[5:6] <- c(big, -big)
  second[5:6] <- c(big, big)
  finite <- function(x) replace(x, !is.finite(x), 0)
  vector <- function(x) c(as.raw(0x0d), varints(length(x)), writeBin(x, raw()))
  items <- c(as.raw(c(0x91, 3)), vector(first), vector(second), as.raw(c(0x8d, 16)))
  prefix <- c(varints(length(items)), as.raw(0), items)
  block <- function(method, param, id = 1, start = 0L, bits = header) {
    payload <- c(
      as.raw(c(method, id)), writeBin(as.integer(param), raw(), size = 2L),
      writeBin(start, raw()), zstd_frame(raw(128))
    )
    with_digest(c(bits, prefix, varints(128), as.raw(0xf0), varints(length(payload)), payload, as.raw(c(1, 0, 31))))
  }

  # The newest key is the shorter one, so offsets past it are invalid.
  if (packs_decimals()) {
    expect_identical(first[5] + second[5], Inf)
    expect_identical(second[6] - first[6], Inf)
    expected <- list(first, second, finite(first[1:16] + second[1:16]))
    expect_true(identical(rws_unserialize(block(9, 1, id = 2)), expected, num.eq = FALSE))
    expected[[3]] <- finite(second[1:16] - first[1:16])
    expect_true(identical(rws_unserialize(block(10, 2)), expected, num.eq = FALSE))
    expected[[3]] <- second[1:16] - second[1:16]
    expect_true(identical(rws_unserialize(block(10, 1)), expected, num.eq = FALSE))
    expect_error(rws_unserialize(block(9, 2, start = 1009L)), "invalid derived column offset")
    expect_error(rws_unserialize(block(9, 1, id = 2, start = 1009L)), "invalid derived column offset")
    expect_identical(rws_unserialize(block(9, 2, start = 1008L))[[3]], second[1009:1024] + first[1009:1024])
  } else {
    expect_error(rws_unserialize(block(9, 2)), "cannot be read exactly")
  }
  expect_error(rws_unserialize(block(9, 0)), "invalid derived column transform")
  expect_error(rws_unserialize(block(11, 1)), "invalid derived column transform")
  expect_error(rws_unserialize(block(9, 3)), "invalid derived column key")
  expect_error(rws_unserialize(block(10, 1, id = 3)), "invalid derived column key")
  unmarked <- header
  unmarked[flags_byte + 4L] <- as.raw(0)
  expect_error(rws_unserialize(block(9, 2, bits = unmarked)), "invalid column transform")
  unmarked <- header
  unmarked[extension_bytes[1]] <- as.raw(0)
  expect_error(rws_unserialize(block(9, 2, bits = unmarked)), "column sums require derived columns")
})
