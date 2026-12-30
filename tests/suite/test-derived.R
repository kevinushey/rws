derived_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  at[as.integer(bytes[at]) >= 4L]
}

check_derived <- function(x, methods) {
  Sys.setenv(RWS_DERIVED = 0)
  before <- rws_serialize(x, "compact")
  fast <- rws_serialize(x, "fast")
  expect_false(has_feature(rws_serialize(x, TRUE), "derived"))
  Sys.unsetenv("RWS_DERIVED")
  bytes <- rws_serialize(x, "compact")
  expect_identical(rws_serialize(x, "balanced"), bytes)
  expect_lt(length(bytes), length(before))
  expect_false(has_feature(bytes, "columns"))
  expect_true(has_feature(bytes, "derived"))
  expect_identical(has_feature(bytes, "sums"), any(methods %in% 7:8))
  expect_identical(has_feature(bytes, "ratios"), any(methods == 10))
  expect_identical(has_feature(bytes, "recycled"), any(methods == 9))
  expect_identical(bytes, written_bytes(x, "compact"))
  expect_false(has_feature(bytes, "missing_terms"))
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
  scope_compression_test()
  set.seed(159)
  hour <- as.double(sample(0:23, 32768, TRUE))
  time <- 1500000000 + rep(0:127, each = 256) * 86400 + 3600 * hour
  expect_lt(cor(hour, time)^2, 0.01)
  Sys.setenv(RWS_LINEAR = 1)
  bytes <- rws_serialize(list(hour, time), "compact")
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  expect_length(at, 1L)
  expect_identical(bytes[at], as.raw(0))
  expect_identical(readBin(bytes[at + 8:11], integer(), 1L), 3600L * 64L)
  expect_true(has_feature(bytes, "columns"))
  expect_false(has_feature(bytes, "derived"))
  expect_identical(rws_unserialize(bytes), list(hour, time))
})

test_that("affine predictions preserve double bits across blocks and changes of slope", {
  scope_compression_test()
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
  bytes <- check_derived(list(x, y), c(4, 4))
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 2L], as.raw(c(2, 1)))
  expect_identical(readBin(bytes[at[1] + 8:11], integer(), 1L), 8192L)
  expect_identical(readBin(bytes[at[2] + 4:7], integer(), 1L), 32768L)
  expect_lt(length(bytes), length(rws_serialize(x, "compact")) + 60000L)
})

test_that("quotients and remainders use floor division and keep every exception", {
  scope_compression_test()
  set.seed(161)
  x <- sample(-50000:50000, 32768, TRUE)
  q <- as.double(x %/% 100L)
  r <- x %% 100L
  x[2:3] <- c(NA_integer_, -2147483647L)
  q[4:7] <- c(NA_real_, -0, NaN, Inf)
  r[8:9] <- c(NA_integer_, 2147483647L)
  bytes <- check_derived(list(x, q, r), 5:6)
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1L], as.raw(1:2))
  expect_identical(bytes[at + 2L], as.raw(c(100, 100)))
  z <- as.double(x)
  z[100:102] <- c(-Inf, 0.25, 2^40)
  check_derived(list(z, r), 6L)
})

test_that("derived keys cover later rows and evict by payload count", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(162)
  x <- sample.int(1000000L, 524288L + 65536L, TRUE)
  bytes <- check_derived(list(x, 3L * x + 7L), rep(4, 9))
  last <- tail(derived_headers(bytes), 1L)
  expect_identical(readBin(bytes[last + 4:7], integer(), 1L), 524288L)

  key <- x[1:4096]
  gap <- lapply(1:16, function(i) integer(4096 + i))
  kept <- c(list(key), gap[1:15], list(key %% 10L))
  bytes <- check_derived(kept, 6L)
  expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(16))
  evicted <- c(list(key), gap, list(key %% 10L))
  before <- rws_serialize(evicted, "compact")
  Sys.setenv(RWS_DERIVED = 1)
  expect_identical(rws_serialize(evicted, "compact"), before)
})

test_that("feature bits track winning filters in a workspace with payload references", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(163)
  x <- rnorm(32768L)
  key <- sample.int(100000L, 32768L, TRUE)
  value <- list(x, x[], key, -2L * key, 1.8 * x + 32, x)
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1, RWS_LINEAR = 1, RWS_DERIVED = 1)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, list2env(list(value = value)), compress = "compact")
  bytes <- readBin(file, raw(), file.size(file))
  expect_true(has_feature(bytes, "columns"))
  expect_true(has_feature(bytes, "derived"))
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(3))
  set_compression_switches("0")
  out <- new.env()
  rws_load(file, out)
  expect_true(identical(out$value, value, num.eq = FALSE, single.NA = FALSE))
  expect_true(same_object(out$value[[1]], out$value[[6]]))
  expect_false(same_object(out$value[[1]], out$value[[2]]))
})

test_that("sums and differences of earlier columns restore a linear fit", {
  scope_compression_test()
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
  bytes <- check_derived(list(y, r, fitted), c(8, 8))
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1L], as.raw(c(2, 2)))
  expect_identical(bytes[at + 2L], as.raw(c(1, 1)))
  expect_lt(length(bytes) - length(rws_serialize(list(y, r), "compact")), 200L)

  # A response written last misses the sum in the last bits of some
  # rows, so the corrections cost more but still beat its 8 bytes.
  bytes <- check_derived(list(r, fitted, y), c(7, 7))
  expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(c(1, 1)))
  expect_lt(length(bytes) - length(rws_serialize(list(r, fitted), "compact")), length(y))

  # Residuals follow from a response and fitted values in any order of
  # keys. Missing and special values in either term predict zero and
  # are corrected like any other miss.
  fitted[c(3, 40000)] <- c(NA, Inf)
  y[5:9] <- c(NaN, -Inf, -0, 1e308, NA)
  r <- y - fitted
  r[5] <- -0
  check_derived(list(fitted, y, r), c(8, 8))
})

test_that("sums and differences name their keys by place in the history", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(167)
  a <- rnorm(40000L)
  b <- rnorm(length(a))
  # A key of another length and an unrelated one sit between the terms.
  gap <- rnorm(5000L)
  noise <- runif(length(a))
  x <- list(a, gap, b, noise, a - b)
  bytes <- check_derived(x, c(8, 8))
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1L], as.raw(c(4, 4)))
  expect_identical(bytes[at + 2L], as.raw(c(2, 2)))
})

test_that("integer totals and differences can mix keys of both widths", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(166)
  a <- sample(-1000000:1000000, 40000L, TRUE)
  # Sums of both signs round up and down to the integer total.
  b <- sample.int(1000000L, length(a), TRUE) + sample(c(-0.4, -0.2, 0.2, 0.4), length(a), TRUE)
  total <- as.integer(round(a + b))
  a[2] <- NA
  total[3:4] <- c(NA, .Machine$integer.max)
  # One block holds 65,536 integers.
  bytes <- check_derived(list(a, b, total), 7L)
  expect_identical(bytes[derived_headers(bytes) + 2L], as.raw(2))
  expect_lt(length(bytes) - length(rws_serialize(list(a, b), "compact")), 200L)
  difference <- b - a
  difference[1] <- 2^31
  check_derived(list(a, b, difference), c(8, 8))
})

test_that("sums are tried when seven in eight usable sampled rows agree", {
  scope_compression_test()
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
    has_feature(bytes, "sums")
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
  bytes <- check_derived(x, c(4, 8))
  at <- derived_headers(bytes)[2]
  expect_identical(bytes[at + 1L], as.raw(3))
  expect_identical(bytes[at + 2L], as.raw(2))
})

test_that("a quotient of two earlier columns is tried either way round", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(169)
  # Wide enough that compact mode writes them as balanced mode does.
  points <- sample.int(1000000L, 50000L, TRUE)
  games <- sample.int(1000000L, length(points), TRUE)
  # A zero divisor gives NaN or an infinity, and a missing term NA.
  # Each predicts zero, and costs bits in its row only.
  points[1:3] <- c(0L, 7L, NA)
  games[c(1:2, 4)] <- c(0L, 0L, NA)
  average <- points / games

  # Integer keys are divided as doubles, as R divides them. The newest
  # key is 1, and the divisor is the second key.
  bytes <- check_derived(list(points, games, average), c(10, 10))
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1L], as.raw(c(2, 2)))
  expect_identical(bytes[at + 2L], as.raw(c(1, 1)))
  expect_lt(length(bytes) - length(rws_serialize(list(points, games), "compact")), 200L)

  bytes <- check_derived(list(games, points, average), c(10, 10))
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1L], as.raw(c(1, 1)))
  expect_identical(bytes[at + 2L], as.raw(c(2, 2)))

  # Doubles, with signed zero and special values in either term.
  estimate <- rnorm(40000L)
  error <- rexp(length(estimate))
  estimate[5:7] <- c(-0, Inf, NaN)
  error[8:10] <- c(-0, Inf, 1e-320)
  check_derived(list(estimate, error, estimate / error), c(10, 10))
})

test_that("an integer column is never a quotient", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(170)
  Sys.setenv(RWS_DERIVED = 1)
  # Wide enough that both keys are literals.
  divisor <- sample.int(100000L, 40000L, TRUE)
  whole <- sample.int(20000L, length(divisor), TRUE)
  x <- list(whole * divisor, divisor, whole)
  expect_identical(x[[1]] / x[[2]], as.double(whole))
  bytes <- rws_serialize(x, "compact")
  expect_false(as.raw(10) %in% bytes[derived_headers(bytes)])
  expect_true(identical(rws_unserialize(bytes), x))
})

test_that("sums and differences that agree as often go to sums and the newest keys", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_DERIVED = 1)
  set.seed(169)
  a <- rnorm(40000L)
  b <- rnorm(length(a))

  # b + a and c - b agree on every sampled row.
  c <- a + 2 * b
  x <- list(a, b, c, a + b)
  bytes <- rws_serialize(x, "compact")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(c(7, 7)))
  expect_identical(bytes[at + 1L], as.raw(c(2, 2)))
  expect_identical(bytes[at + 2L], as.raw(c(3, 3)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # So do b + a and the older (b - 1) + (a + 1). a and b are affine
  # blocks of those.
  x <- list(a + 1, b - 1, a, b, a + b)
  bytes <- rws_serialize(x, "compact")
  at <- tail(derived_headers(bytes), 2L)
  expect_identical(bytes[at], as.raw(c(7, 7)))
  expect_identical(bytes[at + 1L], as.raw(c(1, 1)))
  expect_identical(bytes[at + 2L], as.raw(c(2, 2)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("columns written through a row map are keys for later derived blocks", {
  scope_compression_test()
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
  expect_true(has_feature(bytes, "sums"))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_identical(bytes, written_bytes(x, "compact"))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  # The response is the newest mapped column, numbered after the 16
  # keys that older readers keep. The residuals are the newest key.
  at <- derived_headers(bytes)
  expect_length(at, 2L)
  expect_identical(bytes[at], as.raw(c(8, 8)))
  expect_identical(bytes[at + 1L], as.raw(c(17, 17)))
  expect_identical(bytes[at + 2L], as.raw(c(1, 1)))
  expect_lt(length(bytes) - length(rws_serialize(x[1:3], "compact")), 200L)

  # Readers keep the mapped columns only when the header asks.
  unmarked <- set_features(bytes, "mapped_keys", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid derived column key")
  # train has two mapped columns.
  past <- bytes
  past[at[1] + 1L] <- as.raw(19)
  expect_error(rws_unserialize(redigest(past)), "invalid derived column key")
  past[at[1] + 1L] <- as.raw(18)
  expect_false(identical(rws_unserialize(redigest(past))[[4]], fitted))

  # A mapped second key alone also needs bit 30.
  x <- list(d, train, r, r - train$y)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "mapped_keys"))
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(c(8, 8)))
  expect_identical(bytes[at + 1L], as.raw(c(1, 1)))
  expect_identical(bytes[at + 2L], as.raw(c(17, 17)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # So does a mapped divisor alone.
  x <- list(d, train, r, r / train$y)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(has_feature(bytes, "ratios"))
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(c(10, 10)))
  expect_identical(bytes[at + 1L], as.raw(c(1, 1)))
  expect_identical(bytes[at + 2L], as.raw(c(17, 17)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # Without derived blocks the writer keeps no mapped columns.
  Sys.setenv(RWS_DERIVED = 0)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_row_map(bytes))
  expect_false(has_feature(bytes, "mapped_keys"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a remainder of a mapped integer column needs no exact arithmetic", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(396)
  d <- data.frame(id = sample.int(1000000L, 8192L), b = rnorm(8192L))
  sub <- d[seq(2L, 8192L, 2L), ]
  row.names(sub) <- NULL
  x <- list(d, sub, sub$id %% 100L)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_row_map(bytes))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_false(has_feature(bytes, "sums"))
  # b is the newest mapped column, then id. The divisor is 100.
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(6))
  expect_identical(bytes[at + 1L], as.raw(18))
  expect_identical(bytes[at + 2L], as.raw(100))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("the history of mapped columns evicts its oldest and numbers the rest", {
  scope_compression_test()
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
  expect_true(has_feature(bytes, "mapped_keys"))
  # Mapped keys count from 17, newest first. The fifteen later
  # selections take 30 of them, then come b and a of the fifth.
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(7))
  expect_identical(bytes[at + 1L], as.raw(47))
  expect_identical(bytes[at + 2L], as.raw(48))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("the history of mapped columns keeps them within 24 MiB", {
  scope_compression_test()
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
  expect_true(all(bytes[at] == as.raw(7)))
  expect_true(all(bytes[at + 1L] == as.raw(21)))
  expect_true(all(bytes[at + 2L] == as.raw(22)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("derived blocks look at every key of both histories", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(395)
  d <- data.frame(a = rnorm(4096), b = rnorm(4096))
  sub <- d[-1L, ]
  row.names(sub) <- NULL
  others <- lapply(1:16, function(i) rnorm(4095))

  # A model's vectors come after the table it was fit to, and fill the
  # 16 keys that older readers keep: lme4 leaves its working residuals
  # as the response less the newest of them (#456).
  residuals <- sub$b - others[[16]]
  x <- c(list(d, sub), others, list(residuals))
  bytes <- rws_serialize(x, "compact")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(8))
  expect_identical(bytes[at + 1L], as.raw(17))
  expect_identical(bytes[at + 2L], as.raw(1))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # So does a fit of one key, and an array less a table.
  x <- c(list(d, sub), others, list(1.8 * sub$b + 32))
  bytes <- rws_serialize(x, "compact")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(4))
  expect_identical(bytes[at + 1L], as.raw(17))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  m <- matrix(sub$b, 315L)
  x <- c(list(d, sub), others, list(sweep(m, 2L, colMeans(m))))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "recycled"))
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(9))
  expect_identical(bytes[at + 1L], as.raw(17))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # With both histories full, the oldest mapped columns are 47 and 48.
  d <- data.frame(a = rnorm(8192), b = rnorm(8192))
  subs <- lapply(1:16, function(i) {
    sub <- d[sort(sample.int(8192L, 4095L)), ]
    row.names(sub) <- NULL
    sub
  })
  total <- subs[[1]]$a + subs[[1]]$b
  x <- c(list(d), subs, others, list(total))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_row_map(bytes))
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(7))
  expect_identical(bytes[at + 1L], as.raw(47))
  expect_identical(bytes[at + 2L], as.raw(48))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

# A table of 'columns' unrelated doubles, x1 first.
unrelated_columns <- function(columns, rows) {
  x <- lapply(seq_len(columns), function(i) rnorm(rows))
  names(x) <- paste0("x", seq_len(columns))
  as.data.frame(x)
}

# A vector that counts for all 24 MiB of the keys that every reader keeps,
# so that a block can name nothing before it as one of those.
key_filler <- function() {
  rep(c(0.5, 1.5), 25L * 65536L)
}

test_that("a vector follows from columns of a table that 24 MiB of later vectors have displaced", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(771)
  d <- unrelated_columns(2L, 4096L)
  filler <- key_filler()

  # The whole columns count from 49, newest first: the filler, x2 and x1.
  x <- list(d, filler, d$x1 + d$x2)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(7))
  expect_identical(bytes[at + 1:2], as.raw(c(50, 51)))
  # A reader keeps whole columns only in a file that says so.
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_false(has_feature(bytes, "long_keys"))
  expect_identical(bytes, written_bytes(x, "balanced"))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # A key of each history: the vector before the target is the newest of
  # the first, and one more whole column.
  other <- rnorm(4096L)
  x <- list(d, filler, other, d$x1 - other)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(8))
  expect_identical(bytes[at + 1:2], as.raw(c(52, 1)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # A whole column as the second key alone needs the same of a reader.
  x <- list(d, filler, other, other - d$x1)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(8))
  expect_identical(bytes[at + 1:2], as.raw(c(1, 52)))
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  x <- list(d, filler, other, other / d$x1)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(10))
  expect_identical(bytes[at + 1:2], as.raw(c(1, 52)))
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  x <- list(d, filler, 1.8 * d$x2 + 32)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(4))
  expect_identical(bytes[at + 1L], as.raw(50))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))

  # The writer has the bytes only of the named columns of a table.
  x <- list(unname(unclass(d)), filler, d$x1 + d$x2)
  expect_false(has_feature(rws_serialize(x, "balanced"), "derived"))

  x <- list(d, filler, d$x1 + d$x2)
  Sys.setenv(RWS_ROW_MAPS = 0)
  expect_false(has_feature(rws_serialize(x, "balanced"), "derived"))
})

test_that("a column follows from one of its table that is past 24 MiB of the others", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(772)
  # Seven columns of 4 MiB: x2 to x7 are the 24 MiB of keys, and x1 is
  # the seventh whole column.
  d <- unrelated_columns(7L, 524288L)
  d$scaled <- 2.5 * d$x1 + 1
  bytes <- rws_serialize(d, "balanced")
  at <- derived_headers(bytes)
  expect_length(at, 16L)
  expect_true(all(bytes[at] == as.raw(4)))
  expect_true(all(bytes[at + 1L] == as.raw(55)))
  expect_true(has_feature(bytes, "row_maps"))
  expect_false(has_feature(bytes, "long_keys"))
  expect_true(identical(rws_unserialize(bytes), d, num.eq = FALSE, single.NA = FALSE))
})

test_that("the writer looks at 16 vectors, and a reader takes any whole column it keeps", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(773)
  # A table of more numeric columns than that is written as it was.
  d <- unrelated_columns(18L, 4096L)
  d$total <- d$x1 + d$x2
  bytes <- rws_serialize(d, "balanced")
  expect_false(has_feature(bytes, "derived"))
  expect_false(has_feature(bytes, "row_maps"))

  # The filler is the one key of the first history, so the 15 columns
  # before it are looked at, x18 to x4: they are whole columns 2 to 16.
  d <- unrelated_columns(18L, 4096L)
  filler <- key_filler()
  x <- list(d, filler, d$x4 + d$x5)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at], as.raw(7))
  expect_identical(bytes[at + 1:2], as.raw(c(63, 64)))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  expect_false(has_feature(rws_serialize(list(d, filler, d$x3 + d$x4), "balanced"), "derived"))

  # x3 in place of x4: the sum was exact, so nothing corrects the other
  other <- bytes
  other[at + 2L] <- as.raw(65)
  out <- rws_unserialize(redigest(other))
  expect_true(identical(out[[3L]], d$x5 + d$x3, num.eq = FALSE, single.NA = FALSE))
  expect_identical(out[1:2], x[1:2])
})

test_that("whole columns are keys once a callback or a method has made the histories copy them", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(774)
  d <- unrelated_columns(2L, 4096L)
  filler <- key_filler()
  total <- d$x1 + d$x2

  # The writer copies what it has borrowed before the function is written.
  for (x in list(list(d, calls_back(), filler, total), list(d, filler, calls_back(), total))) {
    bytes <- rws_serialize(x, "balanced")
    at <- derived_headers(bytes)
    expect_identical(bytes[at], as.raw(7))
    expect_identical(bytes[at + 1:2], as.raw(c(50, 51)))
    out <- rws_unserialize(bytes)
    expect_true(identical(out[c(1L, 4L)], x[c(1L, 4L)], num.eq = FALSE, single.NA = FALSE))
  }

  # The reader copies each vector as it reads it, once for the histories
  # that hold it: all 25 MiB of the filler, where a file that has it keep
  # no whole columns takes the 24 MiB that the key counts.
  set_wrapper("rws_derived_handover", function(value) list(1L), function(value) "unwrapped")
  x <- list(structure(1L, class = "rws_derived_handover"), d, filler, total)
  bytes <- rws_serialize(x, "balanced")
  expect_identical(bytes[derived_headers(bytes) + 1:2], as.raw(c(50, 51)))
  out <- rws_unserialize(bytes)
  expect_identical(out[[1L]], "unwrapped")
  expect_true(identical(out[-1L], x[-1L], num.eq = FALSE, single.NA = FALSE))
  expect_identical(read_holds(bytes), 0)
  expect_identical(read_copies(bytes), 3 * 4096 * 8 + 25 * 2^20)
})

test_that("a reader rejects a whole column that it does not keep", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(775)
  d <- unrelated_columns(2L, 4096L)
  x <- list(d, key_filler(), d$x1 + d$x2)
  bytes <- rws_serialize(x, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1:2], as.raw(c(50, 51)))

  # the fourth of three whole columns, as either key, and one past the
  # last that a reader can keep
  for (key in 1:2) {
    for (id in c(52, 81)) {
      beyond <- bytes
      beyond[at + key] <- as.raw(id)
      expect_error(rws_unserialize(redigest(beyond)), "invalid derived column key")
    }
  }
  # A file that does not have its reader keep them, which is every file
  # to a reader from before a block could name one.
  unmarked <- set_features(bytes, "row_maps", "mapped_keys", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid derived column key")
  unmarked <- set_features(bytes, "row_maps", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "mapped derived keys require derived columns and row maps")
  # A reader that keeps them for row maps still wants both bits of a block.
  unmarked <- set_features(bytes, "mapped_keys", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid derived column key")
  other <- rnorm(4096L)
  x <- list(d, key_filler(), other, other - d$x1)
  bytes <- rws_serialize(x, "balanced")
  expect_identical(bytes[derived_headers(bytes) + 1:2], as.raw(c(1, 52)))
  unmarked <- set_features(bytes, "mapped_keys", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid derived column key")
})

test_that("unrelated data and losing predictions leave the format alone", {
  scope_compression_test()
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

test_that("derived blocks have independent decoding examples and check their headers", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "derived")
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
  expect_identical(rws_unserialize(block(5, 100)), list(key, rep(c(0, -2, 0, 1), 4)))
  expect_identical(rws_unserialize(block(6, 100)), list(key, rep(c(0, 99, 0, 1), 4)))
  expect_error(rws_unserialize(block(7, 1)), "invalid column transform")
  expect_error(rws_unserialize(block(5, 1)), "invalid derived column transform")
  expect_error(rws_unserialize(block(5, 10, id = 2)), "invalid derived column key")
  expect_error(rws_unserialize(block(5, 10, start = 1009L)), "invalid derived column offset")
  expect_error(rws_unserialize(block(6, 10, frame = raw(8))), "invalid derived column frame")
  expect_error(rws_unserialize(block(4, 0)), "invalid derived column transform")
  expect_error(rws_unserialize(block(4, 17)), "invalid derived column transform")
  expect_error(rws_unserialize(block(4, 2)), "short derived column header")
  unmarked <- set_features(block(5, 10), "derived", value = FALSE)
  unmarked <- set_features(unmarked, "columns")
  expect_error(rws_unserialize(redigest(unmarked)), "invalid column transform")
  expect_error(rws_unserialize(block(0, 10)), "invalid column transform")

  # A fused multiply-add would give -2^-54 for the first row.
  bytes <- block(4, 2, c(segment(1, 1 - 2^-27, -1), segment(16, 2, 3)))
  if (packs_decimals()) {
    expected <- list(key, c(0, key[2:16] * 2 + 3))
    expect_true(identical(rws_unserialize(bytes), expected, num.eq = FALSE))
    expect_error(rws_unserialize(block(4, 1, segment(15))), "incomplete derived column segments")
    expect_error(rws_unserialize(block(4, 1, segment(17))), "invalid derived column segment")
    expect_error(rws_unserialize(block(4, 1, segment(16, Inf))), "invalid derived column segment")
    expect_error(rws_unserialize(block(4, 2, c(segment(8), segment(8)))), "invalid derived column segment")
  } else {
    expect_error(rws_unserialize(bytes), "cannot be read exactly")
  }
})

test_that("sums, differences and quotients have decoding examples and check both keys", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "derived", "sums", "ratios")
  first <- rep(c(1 + 2^-27, -101, 0, 101), 512)
  second <- rep(c(2^-27, 0.5, -0, 202), 256)
  # An overflowing sum, difference or quotient predicts positive zero.
  big <- .Machine$double.xmax
  first[5:7] <- c(big, -big, big)
  second[5:7] <- c(big, big, 0.5)
  finite <- function(x) replace(x, !is.finite(x), 0)
  vector <- function(x) c(as.raw(0x0d), varints(length(x)), writeBin(x, raw()))
  # 16 doubles, or 16 integers with integer = TRUE
  block <- function(method, param, id = 1, start = 0L, bits = header, integer = FALSE) {
    items <- c(as.raw(c(0x91, 3)), vector(first), vector(second), as.raw(c(if (integer) 0x8c else 0x8d, 16)))
    prefix <- c(varints(length(items)), as.raw(0), items)
    size <- if (integer) 64 else 128
    payload <- c(
      as.raw(c(method, id)), writeBin(as.integer(param), raw(), size = 2L),
      writeBin(start, raw()), zstd_frame(raw(size))
    )
    tag <- c(varints(size), as.raw(if (integer) 0xe0 else 0xf0))
    with_digest(c(bits, prefix, tag, varints(length(payload)), payload, as.raw(c(1, 0, 31))))
  }

  # The newest key is the shorter one, so offsets past it are invalid.
  if (packs_decimals()) {
    expect_identical(first[5] + second[5], Inf)
    expect_identical(second[6] - first[6], Inf)
    expected <- list(first, second, finite(first[1:16] + second[1:16]))
    expect_true(identical(rws_unserialize(block(7, 1, id = 2)), expected, num.eq = FALSE))
    expected[[3]] <- finite(second[1:16] - first[1:16])
    expect_true(identical(rws_unserialize(block(8, 2)), expected, num.eq = FALSE))
    expected[[3]] <- second[1:16] - second[1:16]
    expect_true(identical(rws_unserialize(block(8, 1)), expected, num.eq = FALSE))
    expect_error(rws_unserialize(block(7, 2, start = 1009L)), "invalid derived column offset")
    expect_error(rws_unserialize(block(7, 1, id = 2, start = 1009L)), "invalid derived column offset")
    expect_identical(rws_unserialize(block(7, 2, start = 1008L))[[3]], second[1009:1024] + first[1009:1024])

    # A quotient divides the first key by the second. Zero over zero,
    # and the overflow of the seventh row, predict positive zero.
    expect_identical(first[7] / second[7], Inf)
    expected[[3]] <- finite(first[1:16] / second[1:16])
    expect_true(identical(rws_unserialize(block(10, 1, id = 2)), expected, num.eq = FALSE))
    expected[[3]] <- finite(second[1:16] / first[1:16])
    expect_true(identical(rws_unserialize(block(10, 2)), expected, num.eq = FALSE))
    expect_error(rws_unserialize(block(10, 1, id = 2, start = 1009L)), "invalid derived column offset")
  } else {
    expect_error(rws_unserialize(block(7, 2)), "cannot be read exactly")
    expect_error(rws_unserialize(block(10, 2)), "cannot be read exactly")
  }
  expect_error(rws_unserialize(block(7, 0)), "invalid derived column transform")
  expect_error(rws_unserialize(block(10, 0)), "invalid derived column transform")
  expect_error(rws_unserialize(block(14, 2, bits = set_features(header, "logarithms"))), "invalid derived column transform")
  # R gives a double for every quotient, so an integer is never one.
  expect_error(rws_unserialize(block(10, 2, integer = TRUE)), "invalid derived column transform")
  # a recycled block, in a file that does not say it has any
  expect_error(rws_unserialize(block(9, 1)), "invalid column transform")
  expect_error(rws_unserialize(block(7, 3)), "invalid derived column key")
  expect_error(rws_unserialize(block(8, 1, id = 3)), "invalid derived column key")
  expect_error(rws_unserialize(block(10, 3)), "invalid derived column key")
  # Sums and differences need bit 26, and quotients bit 27, each without
  # the other.
  no_sums <- set_features(header, "sums", value = FALSE)
  expect_error(rws_unserialize(block(7, 2, bits = no_sums)), "invalid column transform")
  no_quotients <- set_features(header, "ratios", value = FALSE)
  expect_error(rws_unserialize(block(10, 2, bits = no_quotients)), "invalid column transform")
  if (packs_decimals()) {
    expect_identical(rws_unserialize(block(10, 2, bits = no_sums))[[3]], finite(second[1:16] / first[1:16]))
    expect_identical(rws_unserialize(block(8, 2, bits = no_quotients))[[3]], finite(second[1:16] - first[1:16]))
  }
  unmarked <- set_features(header, "derived", value = FALSE)
  expect_error(rws_unserialize(block(7, 2, bits = unmarked)), "column sums require derived columns")
})

# What the blocks of the last vector of 'x' come to with derived blocks,
# tables and all: the vectors before it are written the same with it or
# without.
last_size <- function(x) {
  Sys.setenv(RWS_DERIVED = 1)
  length(rws_serialize(x, "compact")) - length(rws_serialize(x[-length(x)], "compact"))
}

# The byte that says which tables the first recycled tables of 'bytes'
# are, and the varints of their step and entries: 'size' bytes in all.
# For tables of 512 entries or more, which are blocks of their own: what
# is ahead of fewer is in a block with them, which may be compressed.
recycled_shape <- function(bytes, size) {
  marker <- as.raw(c(0xf7, rep(0xff, 8), 0x01))
  starts <- which(bytes == marker[1])
  at <- starts[vapply(starts, function(i) identical(bytes[i + 0:9], marker), NA)][1]
  bytes[at + 9L + seq_len(size)]
}

test_that("an array less a table over its leading dimensions is its key and the table", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(458)
  grid <- array(rnorm(40 * 50 * 60, 280, 15), c(40, 50, 60))
  means <- apply(grid, c(1, 2), mean)
  anomaly <- sweep(grid, c(1, 2), means)
  expect_identical(as.vector(anomaly), as.vector(grid) - as.vector(means))

  # Four blocks, each a header and a frame of zeros, and 2,000 doubles of
  # table. The table comes before the array or after it, or not at all.
  for (x in list(list(grid, anomaly), list(grid, means, anomaly), list(grid, anomaly, means))) {
    bytes <- check_derived(x, rep(9, 4))
    blocks <- written_blocks(bytes)
    expect_true(all(blocks$written[blocks$filter == "column"] < 64))
  }
  expect_lt(last_size(list(grid, anomaly)), 8 * 2000 + 512)

  # A key that is not finite predicts zero, and a correction holds
  # whatever the array has in place of what the table gives.
  grid[c(7, 70001)] <- c(Inf, NA)
  anomaly[c(9, 40000, 40001, 119999)] <- c(NA, NaN, -0, pi)
  check_derived(list(grid, anomaly), rep(9, 4))
})

test_that("a table is recycled over any run of dimensions, to subtract or to divide", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(459)
  grid <- array(rnorm(40 * 50 * 60, 280, 15), c(40, 50, 60))
  table <- function(margin) array(runif(prod(dim(grid)[margin]), 1, 3), dim(grid)[margin])
  margins <- list(1, 2, 3, 1:2, 2:3)
  for (margin in margins) {
    for (op in c("-", "/")) {
      swept <- sweep(grid, margin, table(margin), op)
      bytes <- check_derived(list(grid, swept), rep(9, 4))
      entries <- prod(dim(grid)[margin])
      expect_lt(last_size(list(grid, swept)), 8 * entries + 512)
    }
  }

  # The smallest table that fits is the one written: a table over the
  # first dimension is also one over the first two.
  swept <- sweep(grid, 1, table(1))
  expect_lt(last_size(list(grid, swept)), 8 * 40 + 512)

  # Extents that are powers of two, and a table over the third of four
  # dimensions. Positions from the low bits of a product sit in one run
  # of it, and pass a table over the first dimension as its own.
  wide <- array(rnorm(4 * 64 * 16 * 32), c(4, 64, 16, 32))
  bytes <- check_derived(list(wide, sweep(wide, 3, rnorm(16))), rep(9, 4))
  expect_identical(recycled_shape(bytes, 4), c(as.raw(1), varints(c(256, 16))))

  # Of two dimensions that are not next to each other there is no table.
  swept <- sweep(grid, c(1, 3), table(c(1, 3)))
  Sys.setenv(RWS_DERIVED = 1)
  bytes <- rws_serialize(list(grid, swept), "compact")
  expect_false(has_feature(bytes, "recycled"))
  expect_identical(rws_unserialize(bytes), list(grid, swept))
})

test_that("the tables of scale() are its attributes", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(460)
  m <- matrix(rnorm(6000 * 6, 50, 20), 6000, 6)
  z <- scale(m)
  bytes <- check_derived(list(m, z), rep(9, 2))
  blocks <- written_blocks(bytes)
  expect_true(all(blocks$written[blocks$filter == "column"] < 64))

  # Without them nothing says what was subtracted and what divided by,
  # and the lines that an affine block fits miss in the last bits.
  plain <- z
  attr(plain, "scaled:center") <- attr(plain, "scaled:scale") <- NULL
  Sys.setenv(RWS_DERIVED = 1)
  bytes <- rws_serialize(list(m, plain), "compact")
  expect_identical(bytes[derived_headers(bytes)], as.raw(c(4, 4)))
  expect_false(has_feature(bytes, "recycled"))
  expect_gt(last_size(list(m, plain)), 8 * last_size(list(m, z)))

  # One table is found as that of sweep() is.
  check_derived(list(m, scale(m, scale = FALSE)), rep(9, 2))
  check_derived(list(m, scale(m, center = FALSE)), rep(9, 2))

  # Attributes of another length or type are no tables.
  odd <- z
  attr(odd, "scaled:center") <- attr(z, "scaled:center")[-1]
  Sys.setenv(RWS_DERIVED = 1)
  bytes <- rws_serialize(list(m, odd), "compact")
  expect_false(has_feature(bytes, "recycled"))
  expect_identical(rws_unserialize(bytes), list(m, odd))
  attr(odd, "scaled:center") <- as.character(attr(z, "scaled:center"))
  bytes <- rws_serialize(list(m, odd), "compact")
  expect_false(has_feature(bytes, "recycled"))
  expect_identical(rws_unserialize(bytes), list(m, odd))

  # A column that is constant has no deviation to divide by.
  m[, 2] <- 7
  z <- scale(m)
  expect_true(all(is.nan(z[, 2])))
  check_derived(list(m, z), rep(9, 2))

  # A row that is missing says nothing of the tables. With 64 columns
  # it is every element that 64 evenly spaced ones would look at.
  m <- matrix(rnorm(512 * 64, 50, 20), 512, 64)
  m[1, ] <- NA
  check_derived(list(m, scale(m)), 9)
})

test_that("counts over a factor for each column have an integer key", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(461)
  counts <- matrix(rpois(3000 * 8, 40), 3000, 8)
  counts[c(5, 9000)] <- NA
  factors <- runif(8, 0.5, 2)
  normalized <- sweep(counts, 2, factors, "/")
  expect_identical(typeof(counts), "integer")
  check_derived(list(counts, normalized), 9)

  # and a table with an entry for each row
  centered <- sweep(counts, 1, rowMeans(counts, na.rm = TRUE))
  check_derived(list(counts, centered), 9)

  # The first and last rows say nothing of a table for the columns
  # where they are missing, or zero over a factor.
  m <- matrix(rnorm(512 * 64, 50, 20), 512, 64)
  m[c(1, 512), ] <- NA
  check_derived(list(m, sweep(m, 2, rnorm(64))), 9)
  counts <- matrix(rpois(512 * 64, 40), 512, 64)
  counts[c(1, 512), ] <- 0L
  check_derived(list(counts, sweep(counts, 2, runif(64, 0.5, 2), "/")), 9)

  # Zeros every 64 rows are every member that eight evenly spaced ones
  # would make a factor from. The factors leave the block nothing to
  # correct.
  counts <- matrix(rpois(512 * 64, 40), 512, 64)
  counts[seq(1, 449, 64), ] <- 0L
  bytes <- check_derived(list(counts, sweep(counts, 2, runif(64, 0.5, 2), "/")), 9)
  blocks <- written_blocks(bytes)
  expect_lt(blocks$written[blocks$filter == "column"], 128)
})

test_that("tables that cost more than they save are not written", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_DERIVED = 1)
  set.seed(462)
  unchanged <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "recycled"))
    expect_identical(rws_unserialize(bytes), x)
    bytes
  }

  # An array of zeros and ones takes a bit an element, and its table
  # would take eight bytes for every four.
  table <- rnorm(8192)
  flags <- matrix(as.double(sample(0:1, 4 * 8192, TRUE)), 8192, 4)
  key <- flags + table
  expect_gt(mean(key - table == flags), 0.9)
  unchanged(list(key, flags))

  # Four blocks of sixteen that the table leaves next to nothing, which
  # do not make up for it: the others are zeros with it or without.
  offsets <- as.double(sample(2^31, 32768))
  sparse <- array(0, c(32768, 4, 4))
  sparse[, 1, ] <- sample(0:15, 4 * 32768, TRUE)
  bytes <- unchanged(list(sparse + offsets, sparse))
  Sys.setenv(RWS_DERIVED = 0)
  expect_identical(rws_serialize(list(sparse + offsets, sparse), "compact"), bytes)
  Sys.setenv(RWS_DERIVED = 1)

  # One entry for the whole array is the offset of an affine block.
  grid <- array(rnorm(40 * 50 * 60), c(40, 50, 60))
  bytes <- unchanged(list(grid, sweep(grid, 1:2, array(3, c(40, 50)))))
  expect_identical(bytes[derived_headers(bytes)], as.raw(rep(4, 4)))

  # Arrays that have nothing to do with each other.
  unchanged(list(grid, array(rnorm(40 * 50 * 60), c(40, 50, 60))))

  # No key of the array's length, and no dimensions.
  swept <- sweep(grid, 1:2, apply(grid, 1:2, mean))
  unchanged(list(grid[, , 1:59], swept))
  unchanged(list(as.vector(grid), as.vector(swept)))

  # Values looked up by the identifiers of an earlier vector: the first
  # block chooses the lookup and the later ones are predicted by it.
  # Measured each by itself, they would seem to need the offsets.
  Sys.unsetenv("RWS_PREDICT")
  ids <- c(sample(16L, 32768, TRUE), sample(2048L, 3 * 32768, TRUE))
  looked <- matrix(as.double(sample(2^40, 2048)[ids]), 32768, 4)
  offsets <- as.double(sample(2^20, 32768, TRUE))
  x <- list(ids, looked + offsets, looked)
  bytes <- unchanged(x)
  Sys.setenv(RWS_DERIVED = 0)
  expect_identical(rws_serialize(x, "compact"), bytes)
})

test_that("a key over 24 MiB is kept whole for what follows from it", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.setenv(RWS_DERIVED = 1)
  set.seed(463)
  # 26.2 MB: 100 blocks, of which the last four are past the first
  # 24 MiB of the key, and need bit 31.
  grid <- array(as.double(sample(0:255, 64 * 64 * 800, TRUE)), c(64, 64, 800))
  means <- array(rnorm(64 * 64), c(64, 64))
  anomaly <- sweep(grid, 1:2, means)
  x <- list(grid, anomaly)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "recycled"))
  expect_true(has_feature(bytes, "long_keys"))
  expect_identical(bytes[derived_headers(bytes)], as.raw(rep(9, 100)))
  expect_identical(rws_unserialize(bytes), x)

  # Without the bit, a reader keeps only those 24 MiB.
  unmarked <- set_features(bytes, "long_keys", value = FALSE)
  expect_false(has_feature(unmarked, "long_keys"))
  expect_error(rws_unserialize(redigest(unmarked)), "invalid derived column offset")

  # A table over the last dimension has an entry for each of its 800.
  steps <- rnorm(800)
  anomaly <- sweep(grid, 3, steps, "/")
  x <- list(grid, anomaly)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "long_keys"))
  expect_identical(bytes[derived_headers(bytes)], as.raw(rep(9, 100)))
  expect_identical(recycled_shape(bytes, 5), c(as.raw(2), varints(c(4096, 800))))
  expect_identical(rws_unserialize(bytes), x)

  # After a callback the writer has only the first 24 MiB, 96 blocks,
  # and the table only the 768 entries that those take. The block of
  # random bytes sends the callback's own bytes on their way, which would
  # otherwise share a compressed block with the table's shape.
  x <- list(grid, calls_back(), random_raw(2^18), anomaly)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "long_keys"))
  expect_identical(bytes[derived_headers(bytes)], as.raw(rep(9, 96)))
  expect_identical(recycled_shape(bytes, 5), c(as.raw(2), varints(c(4096, 768))))
  expect_identical(rws_unserialize(bytes), x)

  # scale() has one for each of 512 columns, in 128 blocks.
  m <- matrix(as.double(sample(0:255, 512 * 8192, TRUE)), 8192, 512)
  x <- list(m, scale(m))
  bytes <- rws_serialize(x, "compact")
  expect_identical(bytes[derived_headers(bytes)], as.raw(rep(9, 128)))
  expect_identical(recycled_shape(bytes, 5), c(as.raw(3), varints(c(8192, 512))))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a key over 24 MiB needs bit 31 only for a block past them, and counts 24 MiB", {
  scope_compression_test(RWS_DERIVED = 1)
  set.seed(457)

  # Integers past their first 24 MiB, which are as many elements as a
  # derived block could once start at. A remainder needs no exact
  # arithmetic.
  ints <- sample(0:255, 24 * 2^20 / 4 + 65536, TRUE)
  x <- list(ints, ints %% 100L)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "long_keys"))
  expect_length(derived_headers(bytes), 97L)
  expect_identical(rws_unserialize(bytes), x)

  # Whether a block reaches past them is a matter of its key's width,
  # not its own: 3,276,800 doubles are over 24 MiB, as many integers not.
  n <- 3276800L
  x <- list(as.double(ints[1:n]), ints[1:n] %% 100L)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "long_keys"))
  expect_length(derived_headers(bytes), 50L)
  expect_identical(rws_unserialize(bytes), x)
  x <- list(ints[1:n], as.double(ints[1:n] %% 100L))
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "long_keys"))
  expect_length(derived_headers(bytes), 100L)
  expect_identical(rws_unserialize(bytes), x)

  skip_if_not(packs_decimals())
  # 100 blocks, the last four past the first 24 MiB.
  key <- as.double(sample(0:255, 64 * 64 * 800, TRUE))
  past <- seq(24 * 2^20 / 8 + 1, length(key))
  derived <- 2 * key + 1

  # Where nothing past the first 24 MiB follows from the key, a reader
  # of a file without the bit can read what does.
  noisy <- derived
  noisy[past] <- rnorm(length(past))
  x <- list(key, noisy)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "long_keys"))
  expect_length(derived_headers(bytes), 96L)
  expect_identical(rws_unserialize(bytes), x)

  # The key counts as much against its history as one that kept only
  # its first 24 MiB, so the next key of 1,024 elements or more leaves
  # it no room, as it would have: a reader keeps the same keys either
  # way.
  for (gap in c(1023L, 1024L)) {
    x <- list(key, rnorm(gap), derived)
    bytes <- rws_serialize(x, "compact")
    expect_length(derived_headers(bytes), if (gap < 1024L) 100L else 0L)
    expect_identical(has_feature(bytes, "long_keys"), gap < 1024L)
    expect_identical(rws_unserialize(bytes), x)
  }

  # Before a callback the writer copies the 24 MiB that the key counts,
  # and refers to no more of it from then on.
  x <- list(key, calls_back(), derived)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "long_keys"))
  expect_length(derived_headers(bytes), 96L)
  expect_identical(history_copies(x, "compact"), 24 * 2^20)
  expect_identical(rws_unserialize(bytes), x)

  # A reader that copies each key as it reads it, as it does once it has
  # given an unwrap method what it read, copies all of a long key in a file
  # that sets the bit: the key and the doubles that follow from it.
  set_wrapper("rws_read_handover", unclass, function(value) structure(value, class = "rws_read_handover"))
  x <- list(structure(1L, class = "rws_read_handover"), key, derived)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "long_keys"))
  expect_identical(read_copies(bytes), 2 * 8 * length(key))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a key keeps no more than its first 64 MiB", {
  scope_compression_test()
  skip_if(under_valgrind(), "too slow")
  Sys.setenv(RWS_DERIVED = 1)
  set.seed(457)
  # 257 blocks, of which the key covers the first 256.
  key <- as.double(sample(0:255, 64 * 2^20 / 8 + 32768, TRUE))
  x <- list(key, key %% 100)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "long_keys"))
  expect_length(derived_headers(bytes), 256L)
  expect_identical(rws_unserialize(bytes), x)

  # As a column of a table it is kept whole for row maps, and the last
  # block names it there.
  Sys.setenv(RWS_ROW_MAPS = 1)
  d <- data.frame(key = key, rest = x[[2L]])
  bytes <- rws_serialize(d, "balanced")
  at <- derived_headers(bytes)
  expect_identical(bytes[at + 1L], as.raw(rep(c(1, 49), c(256, 1))))
  expect_true(has_feature(bytes, "row_maps"))
  expect_identical(rws_unserialize(bytes), d)
})

test_that("tables are written only ahead of blocks that use them", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv("RWS_MATRIX_ROWS")
  set.seed(464)

  # A few rows repeated, and a key that adds an offset to each row. The
  # table of offsets would leave the blocks next to nothing, and takes
  # more than a dictionary of the rows does: the array is written as it
  # is without derived blocks.
  for (shape in list(c(64, 1e9), c(10, 1000))) {
    rows <- matrix(as.double(sample(2^40, shape[1] * 4)), shape[1], 4)
    base <- rows[sample(shape[1], 20000, TRUE), ]
    offsets <- as.double(sample(shape[2], 20000, TRUE))
    key <- base + offsets
    expect_identical(key - offsets, base)
    x <- list(key, base)
    Sys.setenv(RWS_DERIVED = 0)
    before <- rws_serialize(x, "compact")
    expect_true(has_feature(before, "matrix_rows"))
    Sys.setenv(RWS_DERIVED = 1)
    expect_identical(rws_serialize(x, "compact"), before)
  }

  # Rows that repeat take a dictionary, and over a factor for each
  # column they still do. Four doubles of table and a few blocks of
  # zeros are less than a second dictionary.
  rows <- matrix(rnorm(800), 200, 4)
  key <- rows[sample(200, 25000, TRUE), ]
  x <- list(key, sweep(key, 2, runif(4, 0.5, 2), "/"))
  Sys.setenv(RWS_DERIVED = 0, RWS_MATRIX_ROWS = 0)
  plain <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_MATRIX_ROWS")
  before <- rws_serialize(x, "compact")
  expect_lt(length(before), length(plain) / 2)
  Sys.setenv(RWS_DERIVED = 1)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "recycled"))
  expect_identical(bytes[derived_headers(bytes)], as.raw(rep(9, 4)))
  expect_lt(length(bytes), length(before) / 2 + 512)
  expect_identical(rws_unserialize(bytes), x)
})

test_that("recycled tables leave a run of text unbroken", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv("RWS_TEXT_PREFIX")
  set.seed(466)

  # A string, an array with tables and a part of the string, which takes
  # its prefix from the first across the array. A short block of the
  # array's length after the tables would end the run.
  m <- matrix(rnorm(128 * 8), 128, 8)
  text <- paste(sample(c(letters, LETTERS, 0:9), 60000, TRUE), collapse = "")
  x <- list(m, text, sweep(m, 2, rnorm(8)), substr(text, 5000, 45000))
  Sys.setenv(RWS_DERIVED = 0)
  before <- rws_serialize(x, "compact")
  expect_true(passes_filter(before))
  Sys.setenv(RWS_DERIVED = 1)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "recycled"))
  expect_true(passes_filter(bytes))
  expect_lt(length(bytes), length(before))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("recycled tables have decoding examples and check what precedes them", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "derived", "recycled")
  big <- .Machine$double.xmax
  key <- rep(c(1 + 2^-27, -101, 0, 101, big, NA, Inf, -0), 256)
  less <- c(2^-27, -big, 0.5)
  over <- c(3, 0, -0.25)
  marker <- as.raw(c(0xf7, rep(0xff, 8), 0x01))
  vector <- function(x) c(as.raw(0x0d), varints(length(x)), writeBin(x, raw()))
  # The length of the vector comes ahead of the entries.
  tables <- function(which, step, entries, values, length = as.raw(16)) {
    c(marker, as.raw(which), varints(c(step, entries)), length, writeBin(values, raw()))
  }
  stream <- function(items, payload, bits = header, filter = 0xf0, size = 128) {
    prefix <- c(varints(length(items)), as.raw(0), items)
    with_digest(c(
      bits, prefix, varints(size), as.raw(filter), varints(length(payload)), payload, as.raw(c(1, 0, 31))
    ))
  }
  block <- function(method = 9, param = 1L, start = 0L, id = 1) {
    c(as.raw(c(method, id)), writeBin(as.integer(param), raw(), size = 2L), writeBin(start, raw()), zstd_frame(raw(128)))
  }
  # A list of the key and a vector of 16 doubles, which has the given
  # tables and length.
  recycled <- function(ahead, payload = block(), ...) {
    stream(c(as.raw(c(0x91, 2)), vector(key), as.raw(0x8d), ahead), payload, ...)
  }
  # Element i takes entry (i / step) %% entries. A key that is not finite,
  # and a result that is not, predict zero.
  expected <- function(step, start, less, over) {
    i <- start + 0:15
    entry <- i %/% step %% 3 + 1
    y <- (key[i + 1] - less[entry]) / over[entry]
    replace(y, !is.finite(key[i + 1]) | !is.finite(y), 0)
  }
  read <- function(...) rws_unserialize(recycled(...))[[2]]
  same <- function(x, y) identical(x, y, num.eq = FALSE, single.NA = FALSE)

  both <- tables(3, 2, 3, c(less, over))
  if (packs_decimals()) {
    expect_true(same(read(both), expected(2, 0, less, over)))
    expect_true(same(read(both, block(start = 2029L)), expected(2, 2029, less, over)))
    expect_true(same(read(tables(1, 5, 3, less)), expected(5, 0, less, c(1, 1, 1))))
    expect_true(same(read(tables(2, 1, 3, over)), expected(1, 0, c(0, 0, 0), over)))
    expect_error(read(both, block(start = 2033L)), "invalid derived column offset")
  } else {
    expect_error(read(both), "cannot be read exactly")
  }

  expect_error(read(both, block(param = 2L)), "invalid derived column transform")
  expect_error(read(both, block(id = 2)), "invalid derived column key")
  expect_error(read(tables(0, 2, 3, less)), "invalid recycled table")
  expect_error(read(tables(4, 2, 3, less)), "invalid recycled table")
  # a table that is known, and a bit that is not
  expect_error(read(tables(5, 2, 3, less)), "invalid recycled table")
  expect_error(read(tables(1, 0, 3, less)), "invalid recycled table")
  expect_error(read(tables(1, 2, 1, less[1])), "invalid recycled table")
  # more entries than the stream could hold: 2^50, and more than a
  # vector can have
  many <- as.raw(c(rep(0x80, 7), 0x02))
  expect_error(read(c(marker, as.raw(1), varints(2), many, as.raw(16), writeBin(less, raw()))), "invalid recycled table")
  expect_error(read(c(marker, as.raw(1), varints(2), marker, as.raw(16), writeBin(less, raw()))), "invalid recycled table")
  # a method past the last, in a file without quotients
  expect_error(read(both, block(method = 11)), "invalid column transform")
  # a block of four-byte elements
  expect_error(read(both, filter = 0xe0), "invalid derived column transform")

  # Tables are those of the vector they precede. One cannot follow
  # another, and the next vector has none.
  expect_error(read(tables(3, 2, 3, c(less, over), length = marker)), "invalid recycled table")
  # Nor can any other representation, which would leave them unused: a
  # reference to the key's payload would read as the key (#556).
  payload <- as.raw(c(rep(0xff, 9), 0x01))
  ahead <- c(tables(3, 2, 3, c(less, over), length = payload), as.raw(0))
  items <- c(as.raw(c(0x91, 2)), vector(key), as.raw(0x8d), ahead, as.raw(0x1f))
  referenced <- with_digest(c(set_features(header, "payloads"), varints(length(items)), as.raw(0), items))
  expect_error(rws_unserialize(referenced), "invalid recycled table")
  expect_error(read(as.raw(16)), "invalid derived column transform")
  short <- tables(3, 2, 3, c(less, over), length = varints(2))
  after <- c(as.raw(c(0x91, 3)), vector(key), as.raw(0x0d), short, writeBin(c(1, 2), raw()), as.raw(c(0x8d, 16)))
  expect_error(rws_unserialize(stream(after, block())), "invalid derived column transform")

  # An integer vector has no tables.
  whole <- c(as.raw(c(0x91, 2)), vector(key), as.raw(0x8c), tables(3, 2, 3, c(less, over), length = as.raw(32)))
  expect_error(rws_unserialize(stream(whole, block(), filter = 0xe0)), "invalid recycled table")

  unmarked <- set_features(header, "recycled", value = FALSE)
  expect_error(read(both, bits = unmarked), "invalid recycled table")
  expect_error(read(as.raw(16), bits = unmarked), "invalid column transform")
  unmarked <- set_features(header, "derived", value = FALSE)
  expect_error(read(both, bits = unmarked), "recycled tables require derived columns")
})
