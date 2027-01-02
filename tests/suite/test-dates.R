source("fixtures/values.R", local = TRUE)

test_that("years and days reproduce the dates, attributes, aliases and later strings", {
  scope_envvars(compression_switches)
  x <- fixture_dates()
  # Leap days, the ends of years and the first and last years with a code.
  x[1:16] <- c(
    "0000-01-01", "0000-02-29", "0000-12-31", "0001-01-01", "1600-02-29",
    "1900-02-28", "1900-03-01", "1900-12-31", "2000-02-29", "2000-03-01",
    "2000-12-31", "2023-02-28", "2024-02-29", "2024-12-31", "9999-12-31",
    NA_character_
  )
  attr(x, "label") <- x[1:2]
  tail <- c("before", "after", x[1:10], "after", "before")
  value <- list(c("before", x[1L]), x, x, tail, tail[2:9])
  Sys.setenv(RWS_DATES = 0)
  plain <- rws_serialize(value, "compact")
  Sys.unsetenv("RWS_DATES")
  bytes <- rws_serialize(value, "compact")
  expect_true(has_feature(bytes, "dates"))
  expect_lt(length(bytes), length(plain))
  expect_identical(written_bytes(value, "compact"), bytes)
  out <- rws_unserialize(bytes)
  expect_identical(out, value)
  expect_true(same_object(out[[2]], out[[3]]))
  expect_identical(Encoding(out[[2]]), Encoding(x))
})

test_that("month lookup covers every day of a common year and a leap year", {
  scope_envvars(compression_switches)
  days <- format(as.Date("1999-01-01") + 0:730)
  dates <- fixture_dates()
  timestamps <- fixture_timestamps()
  dates[seq_along(days)] <- days
  timestamps[seq_along(days)] <- paste(days, "12:34:56")
  values <- list(dates, timestamps)
  bytes <- rws_serialize(values, "compact")
  expect_true(has_feature(bytes, "dates"))
  expect_true(has_feature(bytes, "timestamps"))
  expect_identical(rws_unserialize(bytes), values)
})

test_that("the reader releases the year table before reading attributes of dates", {
  scope_envvars(compression_switches)
  skip_if(is.na(Cstack_info()[["current"]]), "C stack usage is unknown")

  # Measure the stack in the same callback outside and inside the dates.
  # Keeping the table until after the attributes costs 20,000 bytes per level.
  set_wrapper("rws_stack", unclass, function(x) Cstack_info())
  x <- fixture_dates()
  attr(x, "child") <- structure(2L, class = "rws_stack")
  bytes <- rws_serialize(list(structure(1L, class = "rws_stack"), x), "compact")
  expect_true(has_feature(bytes, "dates"))
  out <- rws_unserialize(bytes)
  outside <- out[[1L]][["current"]]
  inside <- attr(out[[2L]], "child")[["current"]]
  expect_lt(inside - outside, 10000L)
})

test_that("only compact mode tries dates by default, and balanced mode takes the switch", {
  scope_envvars(compression_switches)
  x <- fixture_dates()
  for (mode in c("none", "fast", "balanced"))
    expect_false(has_feature(rws_serialize(x, mode), "dates"))
  Sys.setenv(RWS_DATES = 1)
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_feature(bytes, "dates"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("even one string that is not a date keeps the ordinary string encoding", {
  scope_envvars(compression_switches)
  bad <- c(
    "2014", "2014-01", "2014-1-1", "14-01-01", "2023-02-29", "1900-02-29",
    "2100-02-29", "2023-04-31", "2023-00-01", "2023-13-01", "2023-01-00",
    "2023-01-32", "2023/01/01", "01/02/2023", "20230101", "2023-01-01T",
    "2023-01-01 12:00:00", "-023-01-01", "2023-01-0x", " 023-01-01",
    "10000-01-01", " ", "NA", "other"
  )
  x <- fixture_dates()
  for (s in bad) {
    x[8177L] <- s
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "dates"))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("dates that a dictionary could hold are left to it", {
  scope_envvars(compression_switches)
  check <- function(x, use) {
    bytes <- rws_serialize(x, "compact")
    expect_identical(has_feature(bytes, "dates"), use)
    expect_identical(rws_unserialize(bytes), x)
  }
  # Successive days in no order, each of them about as often as the others.
  days <- function(n, labels) {
    set.seed(649)
    format(as.Date("2001-01-01") + sample(rep_len(seq_len(labels), n)))
  }
  check(days(20000L, 4096L), FALSE)
  check(days(20000L, 4097L), TRUE)
  check(days(1024L, 512L), FALSE)
  check(days(1024L, 1000L), TRUE)
  check(days(1023L, 1000L), FALSE)
  check(rep_len(fixture_dates()[1:4], 16384L), FALSE)
  check(rep(NA_character_, 8192L), FALSE)
})

test_that("empty strings are missing dates, as read.csv() reads them", {
  scope_envvars(compression_switches)
  x <- fixture_dates()
  x[seq.int(3L, length(x), 7L)] <- ""
  for (missing in c(NA, "")) {
    x[seq.int(5L, length(x), 11L)] <- missing
    # The empty string has an id before the column, and after it.
    y <- list(c("", "a"), x, c("b", "", x[1:100], NA, ""))
    for (value in list(x, y, y[-1L])) {
      bytes <- rws_serialize(value, "compact")
      expect_true(has_feature(bytes, "dates"))
      expect_identical(rws_unserialize(bytes), value)
    }
  }
})

test_that("at least eight of the sampled strings must be dates", {
  scope_envvars(compression_switches)
  x <- fixture_dates()
  for (missing in c(NA, "")) {
    for (k in 24:25) {
      at <- seq.int(1L, by = 256L, length.out = k)
      input <- replace(x, at, missing)
      bytes <- rws_serialize(input, "compact")
      expect_identical(has_feature(bytes, "dates"), k == 24L)
      expect_identical(rws_unserialize(bytes), input)
    }
  }
})

test_that("dates that cost more than string deltas stay as they are", {
  scope_envvars(compression_switches)
  x <- unique(fixture_dates())
  x <- x[!is.na(x)]
  # The extra string keeps the first vector in the ordinary format, and
  # the second then refers to its strings in order.
  value <- list(c(x, "other"), x)
  bytes <- rws_serialize(value, "compact")
  expect_true(has_feature(bytes, "string_deltas"))
  Sys.setenv(RWS_DATES = 0)
  expect_identical(bytes, rws_serialize(value, "compact"))
  expect_identical(rws_unserialize(bytes), value)
})

test_that("dates in the order of an earlier column match its text", {
  scope_envvars(compression_switches)
  set.seed(649)
  days <- unique(fixture_dates())
  days <- days[!is.na(days) & nzchar(days)]
  years <- days[order(substr(days, 1, 4), sample(length(days)))]
  # The extra strings keep the first two in the ordinary format. The third
  # then takes few bytes as references in the order of the second, but not
  # as years and days.
  value <- list(c(days, "other"), c(years, "other"), years)
  bytes <- rws_serialize(value, "compact")
  expect_identical(rws_unserialize(bytes), value)
  Sys.setenv(RWS_DATES = 0)
  expect_identical(bytes, rws_serialize(value, "compact"))
})

test_that("later references to dates stay cheap", {
  scope_envvars(compression_switches)
  x <- fixture_dates()
  y <- list(x, sort(x), c("new", x[22], "new"))
  bytes <- rws_serialize(y, "compact")
  expect_true(has_feature(bytes, "dates"))
  Sys.setenv(RWS_DATES = 0)
  expect_lt(length(bytes), length(rws_serialize(y, "compact")))
  expect_identical(rws_unserialize(bytes), y)
})

test_that("strings from before a vector of dates come back with it and after it", {
  scope_envvars(compression_switches)
  x <- fixture_dates()
  # Half of the dates have an id by the time the column gives them another.
  y <- list(x[1:3000], "a", x, "b", x[2500:3500], c("a", "b", x[8000:8192]))
  bytes <- rws_serialize(y, "compact")
  expect_true(has_feature(bytes, "dates"))
  expect_identical(rws_unserialize(bytes), y)
})

test_that("years and days written before make dates cheaper than references", {
  # without the predictors, which would find the same integers again
  scope_compression_test(RWS_DATES = 1, RWS_DEDUP_PAYLOADS = 1)
  set.seed(649)
  days <- unique(fixture_dates())
  days <- days[!is.na(days) & nzchar(days)]
  mixed <- sample(days)
  year <- as.integer(substr(mixed, 1, 4))
  day <- as.POSIXlt(mixed, tz = "UTC")$yday
  # The extra string keeps the first vector in the ordinary format.
  before <- c(days, "other")
  value <- list(before, year, day, mixed)
  bytes <- rws_serialize(value, "compact")
  expect_true(has_feature(bytes, "dates"))
  expect_identical(rws_unserialize(bytes), value)

  Sys.setenv(RWS_DEDUP_PAYLOADS = 0)
  bytes <- rws_serialize(value, "compact")
  expect_false(has_feature(bytes, "dates"))
  expect_identical(rws_unserialize(bytes), value)
})

test_that("years and days share the numeric payload history", {
  scope_envvars(compression_switches, RWS_DEDUP_PAYLOADS = 1)
  x <- fixture_dates()
  date <- as.POSIXlt(as.Date(x))
  year <- as.integer(date$year) + 1900L
  day <- replace(as.integer(date$yday), which(x == ""), 0L)
  # Each integer vector alone too, so that the other is a literal.
  for (value in list(list(x, year), list(x, day), list(year, x), list(day, x), list(year, day, x))) {
    bytes <- rws_serialize(value, "compact")
    expect_true(has_feature(bytes, "dates"))
    expect_true(has_feature(bytes, "payloads"))
    expect_identical(rws_unserialize(bytes), value)
  }
})

test_that("dates in a leading column preserve pending row maps", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_DATES = 1)
  set.seed(377)
  frame <- function(k, prefix) {
    as.data.frame(replicate(k, rnorm(4096L), simplify = FALSE), col.names = paste0(prefix, seq_len(k)))
  }
  # As for timestamps: the columns between fill the row history, where a
  # new literal would evict the first source and each miss the next.
  source <- frame(4L, "a")
  odd <- seq.int(1L, 4096L, 2L)
  sub <- data.frame(
    day = fixture_dates()[seq_along(odd)],
    source[odd, ],
    stringsAsFactors = FALSE,
    check.names = FALSE
  )
  row.names(sub) <- NULL
  # With 28 columns between, the years need the pins. With 27 they fill the
  # last slot, and the days need them.
  for (between in 27:28) {
    input <- list(source, frame(between, "x"), sub)
    bytes <- rws_serialize(input, "compact")
    expect_true(has_feature(bytes, "dates"))
    expect_true(has_feature(bytes, "row_pins"))
    expect_true(has_feature(bytes, "row_maps"))
    expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 0L)
    expect_identical(rws_unserialize(bytes), input)
  }
})
