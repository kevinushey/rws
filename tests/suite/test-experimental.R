# Experimental mode is compact mode and two coders more: one for the columns of
# a table together (src/rws-tablecodec.h), one for blocks of text and
# metadata (src/rws-bytecoder.h). These are the tests of what is around
# the coders, which holds whatever the coders write.
experimental_switches <- c("RWS_TABLES", "RWS_BYTE_MODEL")

scope_experimental_test <- function(..., frame = parent.frame()) {
  scope_envvars(c(compression_switches, experimental_switches), ..., frame = frame)
}

same_values <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
}

# How many tables of 'x' experimental mode codes, and how many columns it
# writes as their places in one.
table_trials <- function(x) .Call(rws:::r_rws_table_trials, x)

# A table of 'n' rows with a column of every kind that is coded with the
# others, and of the kinds that are left to the encodings of compact mode.
experimental_table <- function(n) {
  latin <- "caf\xe9"
  Encoding(latin) <- "latin1"
  bytes <- "\xff\x01"
  Encoding(bytes) <- "bytes"
  labels <- c(state.name, "", latin, enc2utf8(latin), bytes, NA)
  rows <- function(values) values[sample.int(length(values), n, TRUE)]

  d <- data.frame(
    int = rows(c(-5:100, NA)),
    extreme = rows(c(.Machine$integer.max, -.Machine$integer.max, 0L, NA)),
    lgl = rows(c(TRUE, FALSE, NA)),
    fct = factor(rows(c(letters, NA)), levels = c(letters, "unused")),
    whole = as.numeric(rows(c(-1000:1000, NA))),
    limit = rows(c(2^53, -2^53, 0, NA)),
    date = as.Date("2013-01-01") + rows(0:364),
    time = as.POSIXct("2013-01-01", tz = "UTC") + 3600 * rows(0:8000),
    chr = rows(labels),
    stringsAsFactors = FALSE
  )

  # what a coded column cannot say: the bits of a NaN, the sign of a zero,
  # a fraction, a whole number past those that doubles count by one
  d$nan <- rows(c(1, 2, NaN, NA))
  d$zero <- rows(c(0, -0, 1))
  d$real <- rnorm(n)
  d$huge <- rows(c(2^53 + 2, 1e300, -Inf))
  # nearly every row its own string
  d$word <- sprintf("w%d", sample.int(n))
  # a factor in name only, whose codes are not among its levels
  d$odd <- structure(rows(c(0L, 3L, NA)), levels = c("a", "b"), class = "factor")
  d$seq <- seq_len(n)
  # a list of no elements would take the column away
  if (n > 0L)
    d$list <- as.list(rows(1:3))
  d
}

test_that("experimental mode keeps tables with columns of every kind", {
  scope_experimental_test()
  set.seed(62)
  for (n in c(4096L, 7000L)) {
    d <- experimental_table(n)

    Sys.setenv(RWS_TABLES = "1")
    bytes <- rws_serialize(d, "experimental")
    expect_true(has_feature(bytes, "tables"))
    expect_true(same_values(rws_unserialize(bytes), d))
    expect_identical(written_bytes(d, "experimental"), bytes)

    # by default the columns are coded together only where that is smaller
    Sys.unsetenv("RWS_TABLES")
    expect_true(same_values(rws_unserialize(rws_serialize(d, "experimental")), d))

    Sys.setenv(RWS_TABLES = "0")
    bytes <- rws_serialize(d, "experimental")
    expect_false(has_feature(bytes, "tables"))
    expect_true(same_values(rws_unserialize(bytes), d))
  }
})

test_that("experimental mode without its coders writes what compact mode writes", {
  scope_experimental_test(RWS_TABLES = "0", RWS_BYTE_MODEL = "0")
  set.seed(62)
  x <- list(experimental_table(5000L), quote(f(x, y = 2)), letters, rnorm(3000L))
  expect_identical(rws_serialize(x, "experimental"), rws_serialize(x, "compact"))
})

test_that("tables of few rows are left as they are", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(62)
  for (n in c(0L, 1L, 4095L)) {
    d <- experimental_table(n)
    bytes <- rws_serialize(d, "experimental")
    expect_false(has_feature(bytes, "tables"))
    expect_true(same_values(rws_unserialize(bytes), d))
  }

  # the modes that are there already code no columns together
  d <- experimental_table(4096L)
  for (mode in c("fast", "balanced", "compact"))
    expect_false(has_feature(rws_serialize(d, mode), "tables"))
})

test_that("coded columns are found again by what shares them or selects from them", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(62)
  d <- experimental_table(8192L)
  twice <- d
  twice$again <- d$int
  keep <- which(d$int > 50L)
  sub <- d[keep, ]
  input <- list(d, twice, sub, d$chr, d$whole, d$fct, d$whole + 1)

  bytes <- rws_serialize(input, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(has_feature(bytes, "row_maps"))

  out <- rws_unserialize(bytes)
  for (column in c("int", "lgl", "fct", "whole", "date", "chr", "real", "list"))
    expect_true(same_object(out[[1L]][[column]], out[[2L]][[column]]))
  expect_true(same_object(out[[2L]]$again, out[[1L]]$int))
  expect_true(same_object(out[[4L]], out[[1L]]$chr))
  expect_true(same_object(out[[5L]], out[[1L]]$whole))
  expect_true(same_object(out[[6L]], out[[1L]]$fct))
  expect_true(same_values(out, input))

  # what follows the table costs what it costs after one whose columns
  # were written one by one
  Sys.setenv(RWS_TABLES = "0")
  apart <- rws_serialize(input, "experimental")
  alone <- rws_serialize(d, "experimental")
  Sys.setenv(RWS_TABLES = "1")
  together <- length(rws_serialize(d, "experimental"))
  expect_lt(length(bytes) - together, 1.02 * (length(apart) - length(alone)) + 64)
})

test_that("experimental mode plans no table and models no bytes where a writer could not see an interrupt meanwhile", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(93)
  n <- 5000L
  x <- list(
    table = data.frame(
      group = sample(letters[1:6], n, TRUE),
      count = sample.int(300L, n, TRUE),
      stringsAsFactors = FALSE
    ),
    words = sprintf("w%d", sample.int(n))
  )
  bytes <- rws_serialize(x, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(has_feature(bytes, "byte_model"))

  # Without R's flags a writer looks for an interrupt between vectors, as
  # R does. A plan takes minutes, and the model seconds for a megabyte.
  flags <- c("R_interrupts_pending", "R_interrupts_suspended", "UserBreak")
  .Call(rws:::r_rws_hide_internals, flags)
  on.exit(.Call(rws:::r_rws_restore_internals, flags), add = TRUE)
  bytes <- rws_serialize(x, "experimental")
  expect_false(has_feature(bytes, "tables"))
  expect_false(has_feature(bytes, "byte_model"))
  expect_true(same_values(rws_unserialize(bytes), x))
})

# A table of two columns of whole numbers that are named after 'name'.
nested_table <- function(rows, name) {
  d <- data.frame(sample.int(rows), sample.int(100L, rows, TRUE))
  names(d) <- paste0(name, c("_id", "_key"))
  d
}

test_that("tables inside tables are coded each by itself", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(62)
  n <- 5000L
  outer <- data.frame(id = sample.int(n), key = sample.int(100L, n, TRUE))
  outer$inner <- experimental_table(n)
  outer$cell <- vector("list", n)
  outer$cell[[1L]] <- experimental_table(4096L)
  outer$cell[[2L]] <- outer$cell[[1L]]
  outer$after <- sample.int(7L, n, TRUE)

  bytes <- rws_serialize(outer, "experimental")
  expect_true(has_feature(bytes, "tables"))
  out <- rws_unserialize(bytes)
  expect_true(same_object(out$cell[[1L]], out$cell[[2L]]))
  expect_true(same_values(out, outer))

  # Three tables of columns that are all coded: the one that is a column,
  # the one in a cell, which is written once, and the outer one, whose
  # last column comes after both and is still its own. Each has names of
  # its own: columns of one name can be rows of an earlier table, and a
  # table that is written as those is not planned.
  outer <- nested_table(n, "outer")
  expect_identical(table_trials(outer), c(tables = 1, table_columns = 2))
  outer$inner <- nested_table(n, "inner")
  expect_identical(table_trials(outer), c(tables = 2, table_columns = 4))
  outer$cell <- vector("list", n)
  outer$cell[[1L]] <- nested_table(4096L, "cell")
  outer$cell[[2L]] <- outer$cell[[1L]]
  expect_identical(table_trials(outer), c(tables = 3, table_columns = 6))
  outer$after <- sample.int(7L, n, TRUE)
  expect_identical(table_trials(outer), c(tables = 3, table_columns = 7))
  expect_true(same_values(rws_unserialize(rws_serialize(outer, "experimental")), outer))
})

test_that("a table that takes more coded than its columns do apart is written as they are", {
  scope_experimental_test(RWS_BYTE_MODEL = "0")
  set.seed(64)
  # whole numbers far apart, in no order: coded, they are their ranks and
  # a dictionary of what the ranks stand for
  d <- data.frame(x = sample(cumsum(sample.int(2^30, 5000L, TRUE) + 0)))

  Sys.setenv(RWS_TABLES = "0")
  apart <- rws_serialize(d, "experimental")
  Sys.setenv(RWS_TABLES = "1")
  forced <- rws_serialize(d, "experimental")
  expect_true(has_feature(forced, "tables"))
  expect_gt(length(forced), length(apart))
  expect_identical(table_trials(d), c(tables = 1, table_columns = 1))

  # The column takes enough apart for a plan to be worth making, so it is
  # the plan, once made, that loses.
  expect_gt(length(apart), 4 * 4096)
  Sys.unsetenv("RWS_TABLES")
  expect_identical(rws_serialize(d, "experimental"), apart)
  expect_identical(table_trials(d), c(tables = 0, table_columns = 0))
  expect_true(same_values(rws_unserialize(apart), d))
})

test_that("what columns take apart counts the columns of strings between a column and one that follows from it", {
  scope_experimental_test(RWS_BYTE_MODEL = "0")
  set.seed(66)
  n <- 4096L
  # Numbers far apart, and the same numbers moved: apart, the second
  # column is the first and a constant, however many columns of strings
  # lie between the two. Coded, the first takes more than it does apart.
  d <- list(first = sample.int(2^30, n, TRUE))
  for (j in 1:17)
    d[[sprintf("s%02d", j)]] <- sample(c("x", "y", "z"), n, TRUE)
  d$moved <- d$first + 7L
  d <- as.data.frame(d, stringsAsFactors = FALSE)

  Sys.setenv(RWS_TABLES = "0")
  apart <- rws_serialize(d, "experimental")
  Sys.setenv(RWS_TABLES = "1")
  expect_gt(length(rws_serialize(d, "experimental")), length(apart) + 4096L)

  Sys.unsetenv("RWS_TABLES")
  expect_identical(rws_serialize(d, "experimental"), apart)
  expect_identical(table_trials(d), c(tables = 0, table_columns = 0))
  expect_true(same_values(rws_unserialize(apart), d))
})

test_that("what columns take apart leaves out the columns between them that are written as references", {
  scope_experimental_test(RWS_BYTE_MODEL = "0")
  n <- 4096L
  # Between a column and the same numbers moved, one column eighteen times
  # over: the same vector, which is written once and named after that, and
  # then copies of it, which refer to the bytes of the first. Neither
  # stands between the two columns as a column of its own would.
  for (copies in c(FALSE, TRUE)) {
    set.seed(67)
    d <- list(first = sample.int(2^30, n, TRUE))
    again <- sample.int(9L, n, TRUE)
    for (j in 1:18)
      d[[sprintf("r%02d", j)]] <- if (copies) again + 0L else again
    d$moved <- d$first + 7L
    # columns that are worth a plan, and take less coded than apart
    d$dozens <- sample.int(40L, n, TRUE)
    d$units <- sample.int(12L, n, TRUE)
    d$both <- d$dozens * 12L + d$units
    d <- as.data.frame(d)

    Sys.setenv(RWS_TABLES = "0")
    apart <- rws_serialize(d, "experimental")
    Sys.setenv(RWS_TABLES = "1")
    expect_gt(length(rws_serialize(d, "experimental")), length(apart) + 4096L)

    Sys.unsetenv("RWS_TABLES")
    expect_identical(rws_serialize(d, "experimental"), apart)
    expect_identical(table_trials(d), c(tables = 0, table_columns = 0))
    expect_true(same_values(rws_unserialize(apart), d))
  }
})

test_that("planning a table asks no ALTREP vector of a package how long it is", {
  scope_experimental_test(RWS_BYTE_MODEL = "0")
  set.seed(64)
  n <- 6000L

  # as the first column, which the rows of a table were once counted in,
  # and as the levels of a factor
  words <- counting_strings(sample(c("north", "south", "east"), n, TRUE))
  levels <- counting_strings(c("low", "mid", "high"))
  d <- list(
    word = words,
    a = sample.int(50L, n, TRUE),
    level = structure(sample.int(3L, n, TRUE), levels = levels, class = "factor"),
    b = as.numeric(sample.int(9L, n, TRUE))
  )
  d <- structure(d, class = "data.frame", row.names = c(NA, -n))
  expect_true(is_altrep(d$word))
  expect_true(is_altrep(attr(d$level, "levels")))

  # what writing the vectors themselves asks, without the plan and with it
  asked <- list()
  for (tables in c("0", "1")) {
    Sys.setenv(RWS_TABLES = tables)
    before <- c(length_calls(words), length_calls(levels))
    bytes <- rws_serialize(d, "experimental")
    expect_identical(has_feature(bytes, "tables"), tables == "1")
    expect_true(same_values(rws_unserialize(bytes), d))
    asked[[tables]] <- c(length_calls(words), length_calls(levels)) - before
  }
  expect_true(all(asked[["0"]] > 0L))
  expect_identical(asked[["1"]], asked[["0"]])
})

test_that("a column that changes after its table was planned is written as it is by then", {
  scope_experimental_test(RWS_TABLES = "1", RWS_BYTE_MODEL = "0")
  set.seed(65)
  n <- 6000L
  count <- as.numeric(sample.int(50L, n, TRUE))
  word <- sample(c("north", "south", "east"), n, TRUE)

  # each column is changed by the element before it, when that is written:
  # the plan has the numbers and the strings from before
  d <- list(
    changes_count = changing_when_written(count, 77),
    count = count,
    changes_word = changing_when_written(word, "west"),
    word = word,
    kept = sample.int(9L, n, TRUE)
  )
  d <- structure(d, class = "data.frame", row.names = c(NA, -n))

  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_identical(count[[100L]], 77)
  expect_identical(word[[100L]], "west")

  out <- rws_unserialize(bytes)
  expect_identical(out$count, count)
  expect_identical(out$word, word)
  expect_identical(out$kept, d$kept)
})

test_that("a vector of another type where a planned column was is written as what it is", {
  scope_experimental_test(RWS_TABLES = "1", RWS_BYTE_MODEL = "0")
  set.seed(68)
  n <- 6000L
  # The first element takes the second out of the table when it is
  # written, and has a raw vector of as many bytes made once the integers
  # are collected: R often puts that where they were, with the bytes they
  # had. Wherever it is, it is no column of the table.
  state <- new.env()
  d <- list(
    replacing = replacing_when_written(state, 2L, function() {
      gc()
      raw(4L * 6000L)
    }),
    zeros = integer(n),
    kept = sample.int(9L, n, TRUE)
  )
  d <- structure(d, class = "data.frame", row.names = c(NA, -n))
  state$value <- d

  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  out <- rws_unserialize(bytes)
  expect_identical(out$zeros, raw(4L * n))
  expect_identical(out$kept, d$kept)
})

test_that("a column whose class gets a wrapper after its table was planned is left to the wrapper", {
  scope_experimental_test(RWS_TABLES = "1", RWS_BYTE_MODEL = "0")
  old <- options(rws = NULL)
  on.exit(options(old), add = TRUE)
  set.seed(95)
  n <- 6000L
  d <- list(
    first = structure(sample.int(50L, n, TRUE), class = "experimental_test_first"),
    second = structure(sample.int(900L, n, TRUE), class = "experimental_test_second"),
    third = sample.int(7L, n, TRUE)
  )
  d <- structure(d, class = "data.frame", row.names = c(NA, -n))

  # The wrapper of the first column registers one for the class of the
  # second, which the plan has coded by then.
  ran <- character()
  set_wrapper(
    "experimental_test_first",
    function(x) {
      ran <<- c(ran, "first")
      set_wrapper(
        "experimental_test_second",
        function(x) {
          ran <<- c(ran, "second")
          list(values = rev(unclass(x)))
        },
        function(x) structure(rev(x$values), class = "experimental_test_second")
      )
      list(values = unclass(x))
    },
    function(x) structure(x$values, class = "experimental_test_first")
  )
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_identical(ran, c("first", "second"))
  expect_identical(rws_unserialize(bytes), d)

  # the codes of the second column stay in the table, and only the third
  # is written as its place there
  set_wrapper("experimental_test_second")
  expect_identical(table_trials(d), c(tables = 1, table_columns = 1))
})

test_that("columns of strings that nothing changed are the coded ones, whatever ran before them", {
  scope_experimental_test(RWS_BYTE_MODEL = "0")
  set.seed(66)
  n <- 6000L
  # R writes the sequence itself, as it does every vector that is not kept
  # as its elements: code that could have changed the columns after it
  d <- data.frame(
    id = seq_len(n),
    word = sample(c("north", "south", "east"), n, TRUE),
    count = as.numeric(sample.int(50L, n, TRUE)),
    other = sample(letters, n, TRUE),
    stringsAsFactors = FALSE
  )
  expect_true(is_altrep(d$id))

  # the strings were once written a second time, after their codes
  expect_identical(table_trials(d), c(tables = 1, table_columns = 3))
  bytes <- rws_serialize(d, "experimental")
  Sys.setenv(RWS_TABLES = "0")
  expect_lt(length(bytes), length(rws_serialize(d, "experimental")))
  expect_true(same_values(rws_unserialize(bytes), d))
})

test_that("classes with a wrapper and columns inside wrappers keep out of the coded columns", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(62)
  n <- 6000L
  d <- data.frame(a = sample.int(50L, n, TRUE), b = sample.int(9L, n, TRUE), c = sample.int(3L, n, TRUE))
  class(d$b) <- "experimental_test_label"
  # R wraps a vector of 64 elements or more that is given attributes this way
  d$c <- structure(d$c, note = "wrapped")
  old <- options(rws = NULL)
  on.exit(options(old), add = TRUE)
  set_wrapper(
    "experimental_test_label",
    function(x) list(values = unclass(x)),
    function(x) structure(x$values, class = "experimental_test_label")
  )

  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), d))
})

test_that("a table of nothing but columns that a wrapper takes is not coded", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(63)
  n <- 6000L
  plain <- data.frame(a = sample.int(50L, n, TRUE), b = sample.int(9L, n, TRUE))
  d <- plain
  class(d$a) <- "experimental_test_label"
  class(d$b) <- "experimental_test_label"
  expect_false(is_altrep(d$a) || is_altrep(d$b))
  expect_true(has_feature(rws_serialize(plain, "experimental"), "tables"))

  old <- options(rws = NULL)
  on.exit(options(old), add = TRUE)
  wrapped <- 0L
  set_wrapper(
    "experimental_test_label",
    function(x) {
      wrapped <<- wrapped + 1L
      list(values = unclass(x))
    },
    function(x) structure(x$values, class = "experimental_test_label")
  )

  # with no column of its own left, the table has no coded column that
  # the values of a wrapped one could have gone to
  bytes <- rws_serialize(d, "experimental")
  expect_identical(wrapped, 2L)
  expect_false(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), d))
})

test_that("a list of more elements than sixteen times the columns of a table is not planned", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(64)
  n <- 4096L
  a <- sample.int(50L, n, TRUE)
  b <- sample.int(9L, n, TRUE)
  # every column is one of two vectors, and each is looked for among the
  # columns before it
  for (columns in c(4096L, 4097L)) {
    # not with structure(), which has R wrap a list this long
    d <- rep(list(a, b), length.out = columns)
    names(d) <- sprintf("v%d", seq_len(columns))
    attr(d, "row.names") <- c(NA, -n)
    class(d) <- "data.frame"
    expect_false(is_altrep(d))
    bytes <- rws_serialize(d, "experimental")
    expect_identical(has_feature(bytes, "tables"), columns == 4096L)
    expect_true(same_values(rws_unserialize(bytes), d))
  }
})

test_that("a workspace of tables loads as it was saved", {
  scope_experimental_test()
  set.seed(62)
  e <- new.env()
  e$d <- experimental_table(6000L)
  e$sub <- e$d[sort(sample.int(6000L, 4500L)), ]
  e$counts <- table(e$d$fct)
  e$f <- function(x) x + 1

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  for (tables in c(NA, "1")) {
    if (!is.na(tables))
      Sys.setenv(RWS_TABLES = tables)
    rws_save(file, e, compress = "experimental")
    into <- new.env()
    rws_load(file, into)
    expect_setequal(ls(into), ls(e))
    for (name in c("d", "sub", "counts"))
      expect_true(same_values(into[[name]], e[[name]]))
    expect_identical(deparse(into$f), deparse(e$f))
  }
})

test_that("a table that earlier vectors give for less is not coded", {
  scope_experimental_test()
  set.seed(64)
  n <- 12000L
  d <- data.frame(
    x = sample.int(1000L, n, TRUE),
    y = sample.int(50L, n, TRUE),
    z = factor(sample(letters, n, TRUE)),
    w = as.numeric(sample.int(300L, n, TRUE))
  )
  sub <- d[sort(sample.int(n, 9000L)), ]
  # The same columns in vectors of their own, under other names: no rows
  # of an earlier table are looked for, and each column is still found to
  # be one that a reader has.
  copy <- as.data.frame(lapply(sub, function(column) column[seq_along(column)]))
  names(copy) <- paste0(names(copy), "2")

  before <- rws_serialize(list(d, sub), "experimental")
  bytes <- rws_serialize(list(d, sub, copy), "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), list(d, sub, copy)))
  # coded, the copy takes some 32,000 bytes
  expect_lt(length(bytes) - length(before), 1000)

  Sys.setenv(RWS_TABLES = "0")
  expect_lt(length(bytes), length(rws_serialize(list(d, sub, copy), "experimental")))
})

test_that("columns follow from a coded column of strings as they do from a dictionary", {
  scope_experimental_test()
  set.seed(65)
  n <- 20000L
  stations <- sprintf("Station %03d at %s", 1:150, sample(state.name, 150L, TRUE))
  at <- sample.int(150L, n, TRUE)
  d <- data.frame(
    kind = sample(c("classic", "electric", NA), n, TRUE),
    station = stations[at],
    count = sample.int(9L, n, TRUE),
    # not whole numbers, so these two are no columns of the coded table
    lat = round(runif(150L, 40, 41), 6)[at],
    lng = round(runif(150L, -75, -74), 6)[at],
    stringsAsFactors = FALSE
  )

  Sys.setenv(RWS_TABLES = "0")
  apart <- rws_serialize(d, "experimental")
  Sys.setenv(RWS_TABLES = "1")
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), d))
  # without the strings to look them up in, the two take 18,000 bytes more
  expect_lt(length(bytes), length(apart) + 500)

  # and so do the columns of a table that comes after
  later <- data.frame(station = d$station[n:1], lat = d$lat[n:1], stringsAsFactors = FALSE)
  both <- rws_serialize(list(d, later), "experimental")
  expect_true(same_values(rws_unserialize(both), list(d, later)))
  Sys.setenv(RWS_TABLES = "0")
  expect_lt(length(both), length(rws_serialize(list(d, later), "experimental")) + 1000)
})

test_that("the labels of a coded column that were written before are named in the order they were written in", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(66)
  n <- 30000L
  ids <- sprintf("%08x-%04x", sample.int(.Machine$integer.max, 6000L), sample.int(65535L, 6000L, TRUE))
  # every string of 'key' is written with 'ids', which is no coded column
  d <- data.frame(key = sample(ids, n, TRUE), value = sample.int(20L, n, TRUE), stringsAsFactors = FALSE)
  x <- list(ids, d)

  bytes <- rws_serialize(x, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), x))
  # in the order of their bytes the 6,000 references take 12,000 bytes more
  alone <- length(rws_serialize(ids, "experimental"))
  coded <- length(rws_serialize(data.frame(key = match(d$key, ids), value = d$value), "experimental"))
  expect_lt(length(bytes), alone + coded + 6000)
})

test_that("the byte model takes the blocks of text and metadata", {
  scope_experimental_test()
  set.seed(63)
  words <- replicate(5000L, paste(sample(letters, 12L, TRUE), collapse = ""))
  calls <- lapply(1:1500, function(i) bquote(f(.(i), x = .(as.character(i)))))
  # small vectors of bytes that no coder makes smaller
  noise <- replicate(300L, as.raw(sample.int(256L, 2000L, TRUE) - 1L), simplify = FALSE)
  x <- list(calls, noise, words, calls, state.name)

  bytes <- rws_serialize(x, "experimental")
  expect_true(has_feature(bytes, "byte_model"))
  codecs <- written_blocks(bytes)$method %% 16L
  expect_gt(sum(codecs == 7L), 1L)
  expect_gt(sum(codecs == 8L), 1L)
  expect_identical(rws_unserialize(bytes), x)
  expect_identical(written_bytes(x, "experimental"), bytes)

  Sys.setenv(RWS_BYTE_MODEL = "0")
  without <- rws_serialize(x, "experimental")
  expect_false(has_feature(without, "byte_model"))
  expect_false(any(written_blocks(without)$method %% 16L %in% 7:9))
  expect_identical(without, rws_serialize(x, "compact"))
  expect_identical(rws_unserialize(without), x)

  for (mode in c("fast", "balanced", "compact"))
    expect_false(has_feature(rws_serialize(x, mode), "byte_model"))
})

test_that("a reader takes coded tables and modelled blocks only where the header announces them", {
  scope_experimental_test(RWS_TABLES = "1")
  set.seed(62)
  d <- experimental_table(4096L)
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables") && has_feature(bytes, "byte_model"))

  unmarked <- redigest(set_features(bytes, "byte_model", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid modelled block")

  Sys.setenv(RWS_BYTE_MODEL = "0")
  bytes <- rws_serialize(d, "experimental")
  unmarked <- redigest(set_features(bytes, "tables", value = FALSE))
  expect_error(rws_unserialize(unmarked), "unexpected coded table")
  expect_identical(class(tryCatch(rws_unserialize(unmarked), error = identity))[1:2], c("rws_corrupt_error", "rws_error"))
})

test_that("a block that the model codes leaves no feature of what it took without the model", {
  scope_experimental_test()
  set.seed(66)
  paths <- sprintf(
    "/usr/local/lib/R/site-library/package%04d/R/file%03d.R",
    sample.int(3000L, 20000L, TRUE),
    sample.int(500L, 20000L, TRUE)
  )
  expect_true(has_feature(rws_serialize(paths, "compact"), "string_planes"))

  # each block is tried as compact mode has it, and none goes out that way
  bytes <- rws_serialize(paths, "experimental")
  expect_true(all(written_blocks(bytes)$method %% 16L == 7L))
  expect_true(has_feature(bytes, "byte_model"))
  expect_false(has_feature(bytes, "string_planes"))
  expect_identical(rws_unserialize(bytes), paths)
})

test_that("a derived block that its key gives whole is a header alone", {
  scope_experimental_test(RWS_TABLES = "0")
  set.seed(63)
  n <- 40000L
  d <- data.frame(a = sample.int(1000000L, n), b = sample.int(1000000L, n))
  d$difference <- d$a - d$b
  d$scaled <- as.numeric(d$a) * 2.5 + 1

  bytes <- rws_serialize(d, "experimental")
  expect_identical(rws_unserialize(bytes), d)
  expect_true(has_feature(bytes, "byte_model"))

  # a size, a method, the size of the header and the header: 8 bytes for
  # the difference, and 20 more for the segment of the line
  blocks <- written_blocks(bytes)
  derived <- blocks[blocks$filter == "column", ]
  expect_identical(derived$written, c(13, 33, 33))
  expect_lt(length(bytes), length(rws_serialize(d, "compact")))

  unmarked <- redigest(set_features(bytes, "byte_model", value = FALSE))
  expect_identical(class(tryCatch(rws_unserialize(unmarked), error = identity))[1:2], c("rws_corrupt_error", "rws_error"))

  # without the model the blocks keep their frames, as in compact mode
  Sys.setenv(RWS_BYTE_MODEL = "0")
  plain <- rws_serialize(d, "experimental")
  expect_false(has_feature(plain, "byte_model"))
  expect_identical(plain, rws_serialize(d, "compact"))
})

test_that("the flights tables and what is made of them load as they were saved", {
  scope_experimental_test()
  e <- new.env()
  # Planning all of nycflights13::flights takes minutes, and the package
  # is not everywhere. The fixture of the table coder has its first 8,000
  # rows: enough of them for a table to be coded, here by a writer that
  # chooses for itself.
  fixture <- file.path("fixtures", "experimental", "flights.rws")
  e$flights <- rws_unserialize(readBin(fixture, "raw", file.size(fixture)))[1:4200, ]
  e$completed <- e$flights[!is.na(e$flights$dep_delay) & !is.na(e$flights$arr_delay), ]
  e$completed$gain <- e$completed$dep_delay - e$completed$arr_delay
  last <- e$completed$day == max(e$completed$day)
  fit <- lm(arr_delay ~ dep_delay, data = e$completed[!last, ])
  e$predictions <- e$completed[last, ]
  e$predictions$simple <- predict(fit, newdata = e$predictions)

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, e, compress = "experimental")
  expect_true(has_feature(readBin(file, "raw", 64L), "tables"))

  into <- new.env()
  rws_load(file, into)
  expect_setequal(ls(into), ls(e))
  for (name in ls(e))
    expect_true(same_values(into[[name]], e[[name]]))
})
