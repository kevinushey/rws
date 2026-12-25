# A data.table shares what a data frame does (#692), although its columns
# can change by reference. Its class is all that the writer could tell it
# by, so none of this needs the package: test-packages.R has some of it
# with data.table's own objects.

as_table <- function(x) structure(x, class = c("data.table", "data.frame"))
as_frame <- function(x) structure(x, class = "data.frame")

# 'x' with columns of its own, so that a change in place is to it alone
fresh <- function(x) {
  columns <- lapply(x, function(column) column[])
  attributes(columns) <- attributes(x)
  columns
}

# Change two columns in place, as data.table::set() does.
change <- function(x) {
  serialize(changing_when_written(x$value), NULL)
  serialize(changing_when_written(x$word, "changed"), NULL)
  NULL
}

changed <- function(x) {
  x$value[100L] <- -1
  x$word[100L] <- "changed"
  x
}

shared_table <- function(n = 8192L) {
  x <- data.frame(
    id = sample.int(n),
    value = rnorm(n),
    word = sprintf("%s-%05d", sample(letters, n, TRUE), sample.int(99999L, n)),
    stringsAsFactors = FALSE
  )
  as_table(x)
}

test_that("a data.table takes what the data frame with its columns does", {
  scope_envvars(compression_switches)
  set.seed(692)
  x <- shared_table()
  selections <- list(
    filtered = seq(1L, 8192L, 2L),
    sorted = order(x$value),
    resampled = sample.int(8192L, replace = TRUE)
  )
  for (rows in selections) {
    sub <- as_table(lapply(x, `[`, rows))
    attr(sub, "row.names") <- .set_row_names(length(rows))
    v <- list(x, sub, x$word, x$value[], x$value[])
    plain <- lapply(v, function(e) if (is.data.frame(e)) as_frame(e) else e)
    for (mode in c("fast", "balanced", "compact")) {
      bytes <- rws_serialize(v, mode)
      expect_identical(rws_unserialize(bytes), v)
      expect_serialized_as_written(v, mode)

      # the name of the class, twice, is all that differs
      expect_lt(abs(length(bytes) - length(rws_serialize(plain, mode))), 64)
      expect_identical(has_row_map(bytes), mode != "fast")
      expect_identical(has_feature(bytes, "string_rows"), mode != "fast")
      expect_true(has_feature(bytes, "payloads"))
    }
  }
})

test_that("columns of a data.table follow from each other as those of a data frame do", {
  scope_envvars(compression_switches)
  set.seed(692)
  n <- 65536L
  key <- sample.int(20L, n, TRUE)
  number <- sample.int(9999999L, n)
  text <- sprintf("%07d", number)
  # A key that predicts a column, and strings that spell a column's
  # numbers, before it and after it.
  tables <- list(
    lookup = data.frame(noise = sample.int(5000L, n, TRUE), key = key, value = runif(20L)[key]),
    spelled = data.frame(text = text, number = number, stringsAsFactors = FALSE),
    spelling = data.frame(number = number, text = text, stringsAsFactors = FALSE)
  )
  for (name in names(tables)) {
    x <- as_table(tables[[name]])
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_identical(rws_unserialize(bytes), x)
      expect_lt(abs(length(bytes) - length(rws_serialize(tables[[name]], mode))), 64)
      if (name != "lookup") {
        expect_true(has_feature(bytes, "digits"))
        expect_true(has_feature(bytes, "payloads"))
      }
    }
  }

  # of the two that could predict it, only the key was converted
  counts <- .Call(rws:::r_rws_diagnostics, as_table(tables$lookup))
  expect_gt(counts[["lookup"]], 0)
  expect_identical(counts[["predict_key_rows"]], as.double(n))
})

test_that("a table takes rows from a data frame, and a data frame from a table", {
  scope_envvars(compression_switches)
  set.seed(692)
  x <- shared_table()
  plain <- as_frame(x)
  for (mode in c("balanced", "compact")) {
    alone <- length(rws_serialize(plain, mode))
    for (v in list(list(plain, as_table(plain[-1L, ])), list(x, plain[-1L, ]))) {
      bytes <- rws_serialize(v, mode)
      expect_true(has_row_map(bytes))
      expect_lt(length(bytes), alone + 1024)
      expect_identical(rws_unserialize(bytes), v)
    }
  }
})

test_that("columns that data.tables share in a file are separate once they are read", {
  scope_envvars(compression_switches)
  set.seed(692)
  x <- shared_table()
  sub <- as_table(as_frame(x)[-1L, ])
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(list(x, sub, fresh(x)), mode)
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(out, list(x, sub, x))

    # in place, so any table with the same vector would change too
    change(out[[1L]])
    expect_identical(out[[1L]], changed(x))
    expect_identical(out[2:3], list(sub, x))
  }
})

test_that("a table that a callback changes is a source as it was written", {
  scope_envvars(compression_switches)
  set.seed(692)
  before <- shared_table()
  after <- changed(before)
  trigger <- structure(1L, class = "rws_edit_table")
  set_wrapper("rws_edit_table", function(x) change(table), identity)
  on.exit(set_wrapper("rws_edit_table"), add = TRUE)

  # What follows the callback is the table as it was, which the writer has
  # already, or as it now is. A selection of either comes last.
  for (mode in c("fast", "balanced", "compact")) {
    for (write in list(rws_serialize, written_bytes)) {
      for (follows in list(before, after)) {
        table <- fresh(before)
        sub <- as_table(as_frame(follows)[-1L, ])
        bytes <- write(list(table, trigger, follows, sub), mode)
        expect_identical(table, after)
        expect_true(has_feature(bytes, "payloads"))
        expect_identical(has_row_map(bytes), mode != "fast")
        expect_identical(rws_unserialize(bytes), list(before, NULL, follows, sub))
      }
    }
  }
})

test_that("a table that a callback changes on the way is written as it then is", {
  scope_envvars(compression_switches)
  set.seed(692)
  x <- shared_table()
  sub <- as_table(as_frame(x)[-1L, ])
  set_wrapper("rws_edit_table", function(x) change(table), identity)
  on.exit(set_wrapper("rws_edit_table"), add = TRUE)

  # The rows are planned before the first column goes out, whose attribute
  # runs the callback, and the table is rows of 'x' no longer.
  for (mode in c("fast", "balanced", "compact")) {
    for (write in list(rws_serialize, written_bytes)) {
      table <- fresh(sub)
      attr(table$id, "trigger") <- structure(1L, class = "rws_edit_table")
      bytes <- write(list(x, table), mode)
      expect_identical(table$word, changed(sub)$word)
      expect_identical(has_row_map(bytes), mode != "fast")
      out <- rws_unserialize(bytes)
      attr(out[[2L]]$id, "trigger") <- NULL
      expect_identical(out, list(x, changed(sub)))
    }
  }
})

test_that("a matrix in a table that a callback changes is a source as it was written", {
  scope_envvars(compression_switches)
  set.seed(692)
  n <- 1100L
  x <- matrix(rnorm(n * 40L), n)
  changed <- replace(x, 100L, -1)
  trigger <- structure(1L, class = "rws_edit_matrix")
  set_wrapper("rws_edit_matrix", function(value) {
    serialize(changing_when_written(held$a), NULL)
    NULL
  }, identity)
  on.exit(set_wrapper("rws_edit_matrix"), add = TRUE)

  for (mode in c("fast", "balanced", "compact")) {
    held <- as_table(list(a = x + 0))
    v <- list(held, trigger, x[1:900, ], changed[1:900, ], x[], t(x))
    bytes <- rws_serialize(v, mode)
    expect_identical(held$a[100L], -1)
    expect_true(has_feature(bytes, "matrix_selections"))
    expect_true(has_feature(bytes, "payloads"))
    expect_true(has_feature(bytes, "transpose"))
    expect_identical(rws_unserialize(bytes), c(list(as_table(list(a = x)), NULL), v[-(1:2)]))
  }
})
