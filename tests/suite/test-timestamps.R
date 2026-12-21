source("fixtures/values.R", local = TRUE)

test_that("wall-clock seconds reproduce the dates, attributes, aliases and later strings", {
  scope_envvars(compression_switches, TZ = "America/New_York")
  x <- fixture_timestamps()
  x[1:11] <- c(
    "1901-12-13 20:45:53", "1969-12-31 23:59:59", "1970-01-01 00:00:00",
    "2000-02-29 23:59:59", "2000-03-01 00:00:00", "2020-02-29 11:12:13",
    "2000-12-31 23:59:59", "2001-01-01 00:00:00",
    "2023-03-12 02:30:00", "2038-01-19 03:14:07", NA_character_
  )
  attr(x, "label") <- x[1:2]
  tail <- c("before", "after", x[1:10], "after", "before")
  value <- list(c("before", x[1L]), x, x, tail, tail[2:9])
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_TIMESTAMPS = 0, TZ = "America/New_York")
    plain <- rws_serialize(value, mode)
    Sys.unsetenv("RWS_TIMESTAMPS")
    bytes <- rws_serialize(value, mode)
    expect_true(has_feature(bytes, "timestamps"))
    expect_lt(length(bytes), length(plain))
    expect_identical(written_bytes(value, mode), bytes)
    Sys.setenv(TZ = "Asia/Tokyo")
    out <- rws_unserialize(bytes)
    expect_identical(out, value)
    expect_true(same_object(out[[2]], out[[3]]))
    expect_identical(Encoding(out[[2]]), Encoding(x))
  }
  for (mode in c("none", "fast"))
    expect_false(has_feature(rws_serialize(value, mode), "timestamps"))
})

test_that("even one unrepresentable value keeps the ordinary string encoding", {
  scope_envvars(compression_switches)
  bad <- c(
    "1901-12-13 20:45:52", "2038-01-19 03:14:08", "1900-02-29 12:00:00",
    "2023-02-29 01:00:00", "2023-04-31 12:30:00", "2023-00-01 00:00:00",
    "2023-01-00 12:00:00", "2023-01-01 24:00:00", "2023-01-01 12:60:00",
    "2023-01-01 12:00:60", "2023-01-01 12:00:00.0", "2023-01-01T12:00:00",
    "2023-01-01 12:00:0x", "2023-01-01 12:00:01Z", "", "other"
  )
  x <- fixture_timestamps()
  for (s in bad) {
    x[8177L] <- s
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "timestamps"))
    expect_identical(rws_unserialize(bytes), x)
  }
  for (v in list(rep_len(x[1:4], 16384L), rep(NA_character_, 8192L), x[1:10]))
    expect_false(has_feature(rws_serialize(v, "compact"), "timestamps"))
})

test_that("string planes compete with payload references and predicted seconds", {
  scope_envvars(compression_switches)
  s <- fixture_keys(8192L)
  x <- sprintf("2023-01-%02d %02d:%02d:%02d", 1L + s %/% 86400L, s %/% 3600L %% 24L, s %/% 60L %% 60L, s %% 60L)
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_feature(bytes, "string_planes"))
  expect_false(has_feature(bytes, "timestamps"))

  # The same column can reference the seconds if they are already cached.
  previous <- list(1672531200L + s, x)
  bytes <- rws_serialize(previous, "balanced")
  expect_true(has_feature(bytes, "timestamps"))
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(rws_unserialize(bytes), previous)

  # A predictor can also bring the integer blocks under string planes.
  check_prediction <- function(key, feature) {
    value <- list(key, x)
    Sys.setenv(RWS_TIMESTAMPS = 0)
    plain <- rws_serialize(value, "balanced")
    Sys.unsetenv("RWS_TIMESTAMPS")
    bytes <- rws_serialize(value, "balanced")
    expect_true(has_feature(bytes, "timestamps"))
    expect_true(has_feature(bytes, feature))
    expect_lt(length(bytes), 0.7 * length(plain))
    expect_identical(rws_unserialize(bytes), value)
  }
  if (packs_decimals()) {
    Sys.setenv(RWS_DERIVED = 1)
    check_prediction(s, "derived")
  }
  Sys.setenv(RWS_LINEAR = 1, RWS_DERIVED = 0)
  check_prediction(1672531201L + s, "columns")
  Sys.unsetenv(c("RWS_LINEAR", "RWS_DERIVED"))
})

test_that("later references to timestamps stay cheap", {
  scope_envvars(compression_switches)
  x <- fixture_timestamps()
  x[11:20] <- x[1:10]
  x[21] <- NA_character_
  y <- list(x, x[-1L], c("new", x[22], "new"))
  bytes <- rws_serialize(y, "compact")
  expect_true(has_feature(bytes, "timestamps"))
  expect_lt(length(bytes), 1.2 * length(rws_serialize(x, "compact")))
  expect_identical(rws_unserialize(bytes), y)
})

test_that("seconds and timestamp strings share the numeric payload history", {
  scope_envvars(compression_switches, RWS_DEDUP_PAYLOADS = 1, RWS_TIMESTAMPS = 1)
  x <- fixture_timestamps()
  # The fixture starts on 2023-01-01, exactly 1,672,531,200 seconds from the epoch.
  seconds <- 1672531200L + as.integer((seq_along(x)^2 * 7919) %% 2678400)
  for (mode in c("balanced", "compact")) {
    for (value in list(list(x, seconds), list(seconds, x))) {
      bytes <- rws_serialize(value, mode)
      expect_true(has_feature(bytes, "timestamps"))
      expect_true(has_feature(bytes, "payloads"))
      expect_identical(rws_unserialize(bytes), value)
    }
  }
})

test_that("new timestamps at the sample positions still compete with string deltas", {
  scope_envvars(compression_switches)
  x <- sort(fixture_timestamps(), method = "radix")
  # The extra label keeps the first vector in the ordinary string format.
  value <- list(c(x, "other"), x)
  at <- seq.int(1L, length(x), by = 256L)
  value[[2]][at] <- sub("2023", "2024", x[at])
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_TIMESTAMPS = 0)
    plain <- rws_serialize(value, mode)
    Sys.unsetenv("RWS_TIMESTAMPS")
    bytes <- rws_serialize(value, mode)
    expect_true(has_feature(bytes, "string_deltas"))
    expect_identical(bytes, plain)
    expect_identical(rws_unserialize(bytes), value)
  }
})

test_that("seconds in a leading column preserve pending row maps", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_TIMESTAMPS = 1)
  set.seed(377)
  frame <- function(k, prefix) {
    as.data.frame(replicate(k, rnorm(4096L), simplify = FALSE), col.names = paste0(prefix, seq_len(k)))
  }
  # The four sources and 28 intervening columns fill the row history.
  # A new literal would evict the first source and each miss the next.
  source <- frame(4L, "a")
  odd <- seq.int(1L, 4096L, 2L)
  sub <- data.frame(
    time = fixture_timestamps()[seq_along(odd)],
    source[odd, ],
    stringsAsFactors = FALSE,
    check.names = FALSE
  )
  row.names(sub) <- NULL
  input <- list(source, frame(28L, "x"), sub)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "timestamps"))
  expect_true(has_feature(bytes, "row_pins"))
  expect_true(has_feature(bytes, "row_maps"))
  expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 0L)
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a timestamp trial needs more than half the entries to be distinct", {
  scope_envvars(compression_switches, RWS_DEDUP_PAYLOADS = 1)
  # Each case could be written as a reference to its cached seconds.
  check <- function(s, use) {
    x <- sprintf("2023-01-01 %02d:%02d:%02d", s %/% 3600L, s %/% 60L %% 60L, s %% 60L)
    input <- list(1672531200L + s, x)
    bytes <- rws_serialize(input, "balanced")
    expect_identical(has_feature(bytes, "timestamps"), use)
    expect_identical(rws_unserialize(bytes), input)
  }
  s <- rep(0:4999, 2L)
  check(s, FALSE)
  s[10000L] <- 5000L
  check(s, TRUE)
})

test_that("at least 24 sampled timestamps must be new and nonmissing", {
  scope_envvars(compression_switches, RWS_DEDUP_PAYLOADS = 1)
  s <- 0:8191
  x <- sprintf("2023-01-01 %02d:%02d:%02d", s %/% 3600L, s %/% 60L %% 60L, s %% 60L)
  seconds <- 1672531200L + s
  for (k in 8:9) {
    at <- seq.int(1L, by = 256L, length.out = k)
    known <- list(x[at], seconds, x)
    missing <- list(replace(seconds, at, NA_integer_), replace(x, at, NA_character_))
    for (input in list(known, missing)) {
      bytes <- rws_serialize(input, "balanced")
      expect_identical(has_feature(bytes, "timestamps"), k == 8L)
      expect_identical(rws_unserialize(bytes), input)
    }
  }
})

test_that("timestamp seconds cannot hide a row-map source with the same name", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_TIMESTAMPS = 1)
  set.seed(550)
  x <- fixture_timestamps()
  n <- length(x)
  d <- data.frame(b = sample.int(1000000000L, n), a = rnorm(n))
  sub <- data.frame(
    time = x,
    d[sample.int(n), ],
    stringsAsFactors = FALSE,
    check.names = FALSE
  )
  names(sub)[1L] <- "b"
  row.names(sub) <- NULL
  value <- list(d, sub)
  bytes <- rws_serialize(value, "compact")
  expect_true(has_feature(bytes, "timestamps"))
  expect_true(has_feature(bytes, "row_maps"))
  # The only full-size integer blocks are b, the seconds and the permutation.
  sizes <- written_blocks(bytes)$size
  expect_identical(sum(sizes == n * 4L), 3L)
  expect_identical(sum(sizes == n * 8L), 1L)
  expect_identical(rws_unserialize(bytes), value)
})
