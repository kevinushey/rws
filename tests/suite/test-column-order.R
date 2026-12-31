# Compact mode should recover the savings from a good physical order
# while keeping the original positions, attributes and shared columns.
check_column_order <- function(x, fraction) {
  scope_envvars(compression_switches)
  Sys.setenv(RWS_COLUMN_ORDER = 0)
  old <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_COLUMN_ORDER")
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), fraction * length(old))
  expect_true(has_feature(bytes, "column_order"))
  expect_identical(written_bytes(x, "compact"), bytes)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))

  for (mode in c("none", "fast", "balanced"))
    expect_false(has_feature(rws_serialize(x, mode), "column_order"))
  Sys.setenv(RWS_CONTEXTS = 1, RWS_COLUMN_ORDER = 1)
  expect_false(has_feature(rws_serialize(x, "balanced"), "column_order"))
  Sys.setenv(RWS_CONTEXTS = 0)
  expect_false(has_feature(rws_serialize(x, "compact"), "column_order"))
  bytes
}

distant_key_table <- function() {
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  x <- data.frame(key)
  for (j in 1:25)
    x[[paste0("group", j)]] <- rep(sample.int(32L, n / 128L, TRUE), each = 128L)
  x$code <- sprintf("label-%d", ifelse(runif(n) < 0.95, key %% 50L, key %% 17L))
  x$section <- key %% 7L
  x$uid <- sample.int(n)
  x
}

test_that("a distant key can explain a column across many slow-changing columns", {
  x <- distant_key_table()
  bytes <- check_column_order(x, 0.95)

  # The first block holds the list tag and marker, then n and the
  # zero-based bounds. The last seven groups go first, which leaves the
  # key within reach of six columns from code on.
  blocks <- written_blocks(bytes)
  expect_false(blocks$compressed[1L])
  expect_identical(bytes[blocks$payload[1L] + 11:14], as.raw(c(29, 0, 19, 25)))
})

test_that("a distant key can have other columns between it and the run", {
  x <- distant_key_table()
  # mostly distinct, so none of them can be a key
  for (j in 1:5)
    x[[paste0("noise", j)]] <- sample.int(nrow(x))
  x <- x[c("key", sprintf("noise%d", 1:5), sprintf("group%d", 1:25), "code", "section")]
  bytes <- check_column_order(x, 0.95)

  # the key and code are then 18 apart, as without the others
  blocks <- written_blocks(bytes)
  expect_identical(bytes[blocks$payload[1L] + 11:14], as.raw(c(33, 0, 19, 30)))
})

test_that("a key written before the table predicts a column moved next to it", {
  # As a reference it does not enter the history of contexts again.
  scope_envvars(compression_switches)
  x <- distant_key_table()
  input <- list(x$key, x)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_identical(out, input)
  expect_true(same_object(out[[1L]], out[[2L]]$key))

  Sys.setenv(RWS_COLUMN_ORDER = 0)
  expect_lt(length(bytes), 0.8 * length(rws_serialize(input, "compact")))
})

test_that("mostly distinct columns do not move to a key written before the table", {
  # Contexts cannot code them, and a later table can take its rows from them.
  scope_envvars(compression_switches)
  x <- distant_key_table()
  for (j in 26:34)
    x[[paste0("group", j)]] <- rep(sample.int(32L, nrow(x) / 128L, TRUE), each = 128L)
  x$other <- sample.int(nrow(x))
  x <- x[c("key", sprintf("group%d", 1:34), "code", "section", "uid", "other")]
  some <- x[sort(sample.int(nrow(x), 8192L)), c("uid", "other")]
  row.names(some) <- NULL
  input <- list(x$key, x, some)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "column_order"))
  expect_true(has_feature(bytes, "row_maps"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a run's columns that depend on the distant key keep it", {
  scope_envvars(compression_switches)
  set.seed(44)
  n <- 65536L
  activity <- sample.int(60L, n, TRUE, prob = 1 / 1:60)
  x <- data.frame(activity)
  # mostly missing, so they change on few rows
  for (j in 1:16)
    x[[paste0("field", j)]] <- ifelse(activity == 12L + j, j, NA_integer_)
  for (j in 1:14)
    x[[paste0("group", j)]] <- rep(sample.int(32L, n / 128L, TRUE), each = 128L)
  x$code <- sprintf("label-%d", ifelse(runif(n) < 0.95, activity %% 50L, activity %% 17L))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), x)

  # with all of the run ahead of the key, the fields do without it
  Sys.setenv(RWS_COLUMN_ORDER = 0)
  run_first <- rws_serialize(x[c(2:31, 1L, 32L)], "compact")
  expect_lt(length(bytes), length(run_first) - 500L)
})

test_that("a later table can take its rows from the columns around the run (#823)", {
  scope_envvars(compression_switches)
  x <- distant_key_table()
  # with these, more number columns than a row map has sources
  for (j in 26:34)
    x[[paste0("group", j)]] <- rep(sample.int(32L, nrow(x) / 128L, TRUE), each = 128L)
  x$section <- x$section + 10L * sample.int(100L, nrow(x), TRUE)
  # the first columns too, as the run goes ahead of them
  x$noise <- runif(nrow(x))
  x <- x[c("noise", "key", sprintf("group%d", 1:34), "code", "section")]
  some <- x[sort(sample.int(nrow(x), 32768L)), ]
  row.names(some) <- NULL
  tables <- list(x, some)

  bytes <- rws_serialize(tables, "compact")
  expect_true(has_feature(bytes, "column_order"))
  expect_true(has_feature(bytes, "row_maps"))
  expect_identical(rws_unserialize(bytes), tables)
  added <- length(bytes) - length(rws_serialize(x, "compact"))
  Sys.setenv(RWS_COLUMN_ORDER = 0)
  without <- length(rws_serialize(tables, "compact")) - length(rws_serialize(x, "compact"))
  expect_lt(added, without / 4)
})

test_that("the list inside a wrapper keeps its order, having no attributes to mark it by", {
  # The reader takes the marker of an order only with a list that has
  # attributes, and those of a wrapper are written after its list (#653).
  scope_envvars(compression_switches)
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  x <- data.frame(key)
  for (j in 1:64)
    x[[paste0("group", j)]] <- rep(sample.int(32L, n / 128L, TRUE), each = 128L)
  x$code <- sprintf("label-%d", ifelse(runif(n) < 0.95, key %% 50L, key %% 17L))
  expect_true(has_feature(rws_serialize(x, "compact"), "column_order"))

  bare <- lapply(seq_along(x), function(i) x[[i]])
  view <- bare
  names(view) <- names(x)
  attributes(view) <- c(attributes(x), scope = globalenv())
  skip_if_not(is_altrep(view))
  expect_true(same_object(altrep_data1(view), bare))
  bytes <- rws_serialize(view, "compact")
  expect_true(has_feature(bytes, "contexts"))
  expect_false(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), view)
})

test_that("a difference can be written ahead of the value it predicts", {
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  slot <- sample.int(1200L, 300L)[key] + 100L
  delay <- sample(-18L:18L, n, TRUE)
  clock <- function(x) x %/% 60L * 100L + x %% 60L
  x <- data.frame(key, actual = clock(slot + delay), planned = clock(slot), delay = as.double(delay))
  check_column_order(x, 0.98)
})

test_that("a useful existing predictor can outweigh the advantage of a later difference", {
  scope_envvars(compression_switches)
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  actual <- sample.int(1200L, 300L)[key] + 100L
  delay <- sample(-18L:18L, n, TRUE)
  x <- data.frame(key, actual, planned = actual - delay, delay)
  for (tbl in list(x, x[-1L], x[c("key", "delay", "planned", "actual")]))
    expect_false(has_feature(rws_serialize(tbl, "compact"), "column_order"))
})

source("fixtures/values.R", local = TRUE)

test_that("logical column positions, attributes and shared references survive the move", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  x$delay <- as.double(x$delay)
  x$delay[1:3] <- c(NA_real_, fixture_nan, fixture_negative_zero)
  attr(x$planned, "note") <- "planned"
  names(x)[2:3] <- "time"
  input <- list(x, x[[2L]], x[[3L]], x[[4L]], x)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_true(identical(out, input, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  expect_true(same_object(out[[1]], out[[5]]))
  for (i in 2:4)
    expect_true(same_object(out[[1]][[i]], out[[i]]))
})

test_that("the difference trial needs an eligible table and both coding methods", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  uses_order <- function(x) has_feature(rws_serialize(x, "compact"), "column_order")
  expect_true(uses_order(x))
  expect_false(uses_order(unclass(x)))
  expect_true(uses_order(structure(x, class = c("data.table", "data.frame"))))
  expect_false(uses_order(x[-1L, ]))
  expect_false(uses_order(transform(x, index = seq_len(nrow(x)))))
  nested <- x
  nested$extra <- vector("list", nrow(x))
  expect_false(uses_order(nested))
  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  expect_false(uses_order(x))
  Sys.unsetenv("RWS_CONTEXT_STEPS")
  Sys.setenv(RWS_DERIVED = 0)
  expect_false(uses_order(x))
})

test_that("a row map takes precedence over reordering its columns", {
  scope_envvars(compression_switches)
  set.seed(44)
  x <- fixture_column_order()
  x$uid <- sample.int(nrow(x))
  x$amount <- rnorm(nrow(x))
  sub <- x[sample.int(nrow(x)), ]
  expect_true(has_feature(rws_serialize(sub, "compact"), "column_order"))
  x$extra <- vector("list", nrow(x))
  input <- list(x, sub)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "row_maps"))
  expect_false(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a frame of references has no columns left to code", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  input <- list(x$id, x$actual, x$planned, x$delay, x)
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_identical(out, input)
  for (i in 1:4)
    expect_true(same_object(out[[i]], out[[5L]][[i]]))
})

test_that("columns with nested attributes or class wrappers keep their order", {
  scope_envvars(compression_switches)
  check <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "column_order"))
    expect_identical(rws_unserialize(bytes), x)
  }
  x <- fixture_column_order()
  attr(x$planned, "metadata") <- list(label = "planned")
  check(x)

  calls <- 0L
  wrap <- function(x) {
    calls <<- calls + 1L
    unclass(x)
  }
  restore <- function(x) structure(x, class = "rws_schedule")
  set_wrapper("rws_schedule", wrap, restore)
  x <- fixture_column_order()
  class(x$planned) <- "rws_schedule"
  check(x)
  expect_identical(calls, 1L)
})

test_that("a column whose data went out with a wrapper also takes no coding", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  view <- .Internal(wrap_meta(x$actual, NA_integer_, 0L))
  skip_if_not(is_altrep(view))
  expect_true(same_object(altrep_data1(view), x$actual))
  input <- list(x$id, view, x$planned, x$delay, x)
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("the last column of a move must fit in a byte", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  # Put the three measurements last, keeping the filler columns cheap.
  x <- x[c(rep(1L, 253L), 2:4)]
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), x)
  x$extra <- x$id
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a reference needs no better predictor but can still predict a column", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  input <- list(lapply(x, function(v) v + 0L), x)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "payloads"))
  expect_false(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_identical(out, input)
  for (i in 1:4)
    expect_false(same_object(out[[1L]][[i]], out[[2L]][[i]]))

  expect_false(has_feature(rws_serialize(list(x$actual, x), "compact"), "column_order"))
  expect_true(has_feature(rws_serialize(list(x$id, x), "compact"), "column_order"))
})

test_that("a repeated target in the frame does not need a predictor", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  # The same measurements first in a useful order and later after six
  # keys, beyond the columns compared by the difference trial.
  repeated <- x[c(3L, 4L, 2L, rep(1L, 6L), 2:4)]
  wide <- x[c(1L, rep(4L, 25L), 1L)]
  set.seed(44)
  for (i in 2:26)
    wide[[i]] <- rep(sample.int(32L, nrow(x) / 128L, TRUE), each = 128L)
  for (tbl in list(repeated, wide)) {
    bytes <- rws_serialize(tbl, "compact")
    expect_false(has_feature(bytes, "column_order"))
    expect_identical(rws_unserialize(bytes), tbl)
  }
})

# R wraps a vector when it changes the attributes of a shared one, as
# as.data.frame() does to the date-times of a tibble (#695).
wrap_plain <- function(x) {
  view <- .Internal(wrap_meta(x, NA_integer_, 0L))
  stopifnot(is_altrep(view))
  view
}

test_that("a wrapped column can move, and predict or be predicted", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  plain <- rws_serialize(x, "compact")
  for (i in list(1L, 2L, 3L, 4L, 1:4)) {
    # vectors that nothing else refers to, as in the frame itself
    data <- lapply(x, function(v) v + 0L)
    wrapped <- x
    wrapped[i] <- lapply(data[i], wrap_plain)
    expect_true(all(vapply(wrapped[i], is_altrep, NA)))
    bytes <- rws_serialize(wrapped, "compact")
    expect_true(has_feature(bytes, "column_order"))
    expect_lt(length(bytes), length(plain) + 32L)

    # The planner must not ask a wrapper for its data, which can copy them.
    for (j in i)
      expect_true(same_object(altrep_data1(wrapped[[j]]), data[[j]]))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a wrapped column can be the distant key, its target or lie between", {
  scope_envvars(compression_switches)
  x <- distant_key_table()
  x$uid <- as.double(x$uid)
  for (name in c("key", "group9", "code", "section", "uid")) {
    wrapped <- x
    wrapped[[name]] <- wrap_plain(x[[name]])
    expect_true(is_altrep(wrapped[[name]]))
    bytes <- rws_serialize(wrapped, "compact")
    expect_true(has_feature(bytes, "column_order"))
    expect_true(same_object(altrep_data1(wrapped[[name]]), x[[name]]))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a wrapped date-time does not keep the other columns from moving", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  x$when <- .POSIXct(1.6e9 + 3600 * x$id, tz = "UTC")
  plain <- rws_serialize(x, "compact")
  expect_true(has_feature(plain, "column_order"))

  view <- wrap_plain(unclass(x$when))
  attributes(view) <- attributes(x$when)
  x$when <- view
  expect_true(is_altrep(x$when))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_order"))
  expect_lt(length(bytes), length(plain) + 32L)
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a wrapped column that is written as a reference does not need a predictor", {
  scope_envvars(compression_switches)
  check <- function(x, name) {
    data <- x[[name]]
    for (kind in c("wrapper", "data", "other wrapper", "equal values")) {
      # afresh, as identical() can have copied the data for the wrapper
      x[[name]] <- wrap_plain(data)
      expect_true(has_feature(rws_serialize(x, "compact"), "column_order"))
      before <- switch(
        kind,
        wrapper = x[[name]],
        data = data,
        "other wrapper" = wrap_plain(data),
        "equal values" = data[seq_along(data)]
      )
      input <- list(before, x)
      bytes <- rws_serialize(input, "compact")

      # equal values are looked for among numbers only
      moved <- is.character(data) && kind == "equal values"
      expect_identical(has_feature(bytes, "column_order"), moved)
      expect_true(same_object(altrep_data1(x[[name]]), data))
      expect_identical(rws_unserialize(bytes), input)
    }
  }
  check(fixture_column_order(), "actual")
  check(distant_key_table(), "code")

  # Nothing else has the data here, so only the wrapper tells.
  x <- fixture_column_order()
  x$actual <- wrap_plain(x$planned + x$delay)
  input <- list(x$actual, x)
  Sys.setenv(RWS_DEDUP_PAYLOADS = 0)
  expect_true(has_feature(rws_serialize(x, "compact"), "column_order"))
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_identical(out, input)
  expect_true(same_object(out[[1L]], out[[2L]]$actual))
})

test_that("a wrapped column with the data of an earlier one does not need a predictor", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  # The measurements in a useful order, six keys, and then again.
  repeated <- x[c(3L, 4L, 2L, rep(1L, 6L), 2:4)]
  check <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "column_order"))
    expect_identical(rws_unserialize(bytes), x)
  }
  first <- last <- both <- repeated
  first[[3L]] <- wrap_plain(x$actual)
  check(first)
  last[[10L]] <- wrap_plain(x$actual)
  check(last)
  both[[3L]] <- wrap_plain(x$actual)
  both[[10L]] <- wrap_plain(x$actual)
  check(both)
})

test_that("a wrapped column that is not written as its data keeps the order", {
  scope_envvars(compression_switches)
  check <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "column_order"))
    expect_identical(rws_unserialize(bytes), x)
  }

  # one that knows of its vector that nothing is missing
  x <- fixture_column_order()
  x$planned <- .Internal(wrap_meta(x$planned, NA_integer_, 1L))
  skip_if_not(is_altrep(x$planned))
  check(x)

  x <- fixture_column_order()
  x$planned <- wrap_plain(x$planned)
  attr(x$planned, "metadata") <- list(label = "planned")
  check(x)

  set_wrapper("rws_schedule", function(x) unclass(x), function(x) structure(x, class = "rws_schedule"))
  x <- fixture_column_order()
  view <- wrap_plain(x$planned)
  class(view) <- "rws_schedule"
  x$planned <- view
  check(x)
})
