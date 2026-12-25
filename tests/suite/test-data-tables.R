# A data.table shares what a data frame does (#692), although its columns
# can change by reference: see test-packages.R for vectors that do so
# outside of one. Only the tests that change a column need the package.

as_table <- function(x) structure(x, class = c("data.table", "data.frame"))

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
    plain <- lapply(v, function(e) if (is.data.frame(e)) structure(e, class = "data.frame") else e)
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

test_that("a table takes rows from a data frame, and a data frame from a table", {
  scope_envvars(compression_switches)
  set.seed(692)
  x <- shared_table()
  plain <- structure(x, class = "data.frame")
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
  skip_if_not_installed("data.table")
  scope_envvars(compression_switches)
  set.seed(692)
  x <- data.table::as.data.table(shared_table())
  sub <- x[-1L]
  copy <- data.table::copy(x)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(list(x, sub, copy), mode)
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(lapply(out, as.list), lapply(list(x, sub, copy), as.list))

    # by reference, so any table with the same vector would change too
    for (column in names(x)) {
      to <- if (column == "word") "changed" else if (column == "id") -1L else -1
      data.table::set(out[[1L]], i = 100L, j = column, value = to)
      expect_identical(out[[1L]][[column]][100L], to)
      expect_identical(out[[1L]][[column]][-100L], x[[column]][-100L])
    }
    expect_identical(as.list(out[[2L]]), as.list(sub))
    expect_identical(as.list(out[[3L]]), as.list(copy))
  }
})

test_that("a table that a callback changes is a source as it was written", {
  skip_if_not_installed("data.table")
  scope_envvars(compression_switches)
  set.seed(692)
  original <- shared_table()
  trigger <- structure(1L, class = "rws_edit_table")
  set_wrapper("rws_edit_table", function(x) {
    data.table::set(dt, i = 100L, j = "id", value = -1L)
    data.table::set(dt, i = 100L, j = "value", value = -1)
    data.table::set(dt, i = 100L, j = "word", value = "changed")
    NULL
  }, identity)
  on.exit(set_wrapper("rws_edit_table"), add = TRUE)

  before <- data.table::as.data.table(original)
  after <- data.table::copy(before)
  data.table::set(after, i = 100L, j = "id", value = -1L)
  data.table::set(after, i = 100L, j = "value", value = -1)
  data.table::set(after, i = 100L, j = "word", value = "changed")
  columns <- function(x) lapply(x, function(e) if (is.list(e)) as.list(e) else e)

  # What follows the callback is the table as it was, which the writer has
  # already, or as it now is. A selection of either comes last.
  for (mode in c("fast", "balanced", "compact")) {
    for (write in list(rws_serialize, written_bytes)) {
      for (follows in list(before, after)) {
        dt <- data.table::copy(before)
        bytes <- write(list(dt, trigger, follows, follows[-1L]), mode)
        expect_identical(as.list(dt), as.list(after))
        expect_identical(has_feature(bytes, "payloads"), identical(follows$id, before$id))
        expect_identical(has_row_map(bytes), mode != "fast")
        out <- rws_unserialize(bytes)
        expect_identical(columns(out), columns(list(before, NULL, follows, follows[-1L])))
      }
    }
  }
})

test_that("a table that a callback changes on the way is written as it then is", {
  skip_if_not_installed("data.table")
  scope_envvars(compression_switches)
  set.seed(692)
  x <- shared_table()
  set_wrapper("rws_edit_table", function(x) {
    data.table::set(dt, i = 100L, j = "value", value = -1)
    data.table::set(dt, i = 100L, j = "word", value = "changed")
    1L
  }, identity)
  on.exit(set_wrapper("rws_edit_table"), add = TRUE)

  # The rows are planned before the first column goes out, whose attribute
  # runs the callback, and the table is rows of 'x' no longer.
  for (mode in c("fast", "balanced", "compact")) {
    for (write in list(rws_serialize, written_bytes)) {
      dt <- data.table::as.data.table(structure(x, class = "data.frame")[-1L, ])
      data.table::setattr(dt$id, "trigger", structure(1L, class = "rws_edit_table"))
      bytes <- write(list(x, dt), mode)
      expect_identical(dt$word[100L], "changed")
      expect_identical(has_row_map(bytes), mode != "fast")
      out <- rws_unserialize(bytes)
      expect_identical(out[[1L]], x)
      expect_identical(out[[2L]]$value, dt$value)
      expect_identical(out[[2L]]$word, dt$word)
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
    expect_identical(rws_unserialize(bytes), c(list(as_table(list(a = x)), NULL), v[-(1:2)]))
  }
})
