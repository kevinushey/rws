source("fixtures/values.R", local = TRUE)

# The rows of each group of 'group', as split() gives them, without names.
row_groups <- function(group) unname(split(seq_along(group), group))

# What the list takes with the encoding off.
ordinary_bytes <- function(x, mode) {
  old <- Sys.getenv("RWS_PARTITIONS", NA)
  Sys.setenv(RWS_PARTITIONS = "0")
  on.exit(if (is.na(old)) Sys.unsetenv("RWS_PARTITIONS") else Sys.setenv(RWS_PARTITIONS = old))
  rws_serialize(x, mode)
}

test_that("the rows of each group are written as the group of each row", {
  scope_envvars(compression_switches)
  set.seed(775)
  n <- 30000L
  cases <- list(
    sorted = row_groups(sort(sample.int(400L, n, TRUE))),
    scattered = row_groups(sample.int(40L, n, TRUE)),
    alternating = row_groups(rep_len(1:1000, n)),
    empty = row_groups(factor(sample(c(2L, 5L, 9L), n, TRUE), levels = 1:10)),
    named = split(seq_len(n), sample(letters, n, TRUE)),
    least = row_groups(sample.int(3L, 1024L, TRUE))
  )
  for (name in names(cases)) {
    x <- cases[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, "partitions"))
      expect_lt(length(bytes), length(ordinary_bytes(x, mode)))
      expect_identical(written_bytes(x, mode), bytes)
      expect_identical(rws_unserialize(bytes), x)
    }
    for (mode in c("none", "fast"))
      expect_false(has_feature(rws_serialize(x, mode), "partitions"))
  }

  # as few rows as there are, each on its own
  expect_lt(length(rws_serialize(cases$sorted, "balanced")), 2000L)
  expect_lt(length(rws_serialize(cases$scattered, "balanced")), n)
})

test_that("a grouped table keeps the rows of its groups beside it", {
  scope_envvars(compression_switches)
  set.seed(775)
  n <- 20000L
  d <- data.frame(site = sample(state.name, n, TRUE), year = sample(2001:2012, n, TRUE), x = rnorm(n))
  keys <- unique(d[order(d$site, d$year), c("site", "year")])
  row.names(keys) <- NULL
  keys$.rows <- row_groups(interaction(d$year, d$site, drop = TRUE, lex.order = FALSE))
  expect_identical(length(keys$.rows), nrow(keys))
  attr(keys, ".drop") <- TRUE
  x <- structure(d, groups = keys, class = c("grouped_df", "data.frame"))

  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_true(has_feature(bytes, "partitions"))
    expect_lt(length(bytes), length(ordinary_bytes(x, mode)))
    expect_true(identical(rws_unserialize(bytes), x, attrib.as.set = FALSE))
  }

  # The groups follow from two columns, which are the contexts of theirs.
  alone <- length(rws_serialize(d, "compact"))
  with_rows <- length(rws_serialize(x, "compact"))
  with_groups <- length(rws_serialize(c(d, list(group = unclass(interaction(d$year, d$site)))), "compact"))
  expect_lt(with_rows - alone, 2L * (with_groups - alone) + 4096L)
  expect_lt(with_rows - alone, n %/% 4L)
})

test_that("the list keeps its attributes, its wrapper and what else holds its elements", {
  scope_envvars(compression_switches)
  set.seed(775)
  rows <- row_groups(sample.int(70L, 5000L, TRUE))

  # structure() leaves a list of this length in a wrapper
  wrapped <- structure(rows, class = "row_list", note = list(1, "a"))
  again <- lapply(seq_along(rows), function(i) rows[[i]])
  cases <- list(
    attributes = structure(rows, names = sprintf("g%d", seq_along(rows)), note = "rows"),
    wrapped = wrapped,
    twice = list(rows, rows),
    wrapped_twice = list(wrapped, wrapped, again),
    elements_again = list(rows, again),
    one_after = list(rows, rows[[3L]]),
    one_before = list(rows[[3L]], rows)
  )
  for (name in names(cases)) {
    x <- cases[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_identical(has_feature(bytes, "partitions"), name != "one_before")
      out <- rws_unserialize(bytes)
      expect_identical(out, x)
      expect_serialized_alike(out, rws_unserialize(ordinary_bytes(x, mode)))
    }
  }

  # What is one object in the list that was written is one in what is read.
  for (mode in c("balanced", "compact")) {
    out <- lapply(cases, function(x) rws_unserialize(rws_serialize(x, mode)))
    expect_identical(is_altrep(out$wrapped), is_altrep(rws_unserialize(ordinary_bytes(cases$wrapped, mode))))
    expect_true(same_object(out$twice[[1L]], out$twice[[2L]]))
    expect_true(same_object(out$wrapped_twice[[1L]], out$wrapped_twice[[2L]]))
    expect_true(same_object(out$wrapped_twice[[1L]][[70L]], out$wrapped_twice[[3L]][[70L]]))
    for (i in c(1L, 35L, 70L))
      expect_true(same_object(out$elements_again[[1L]][[i]], out$elements_again[[2L]][[i]]))
    expect_false(same_object(out$elements_again[[1L]][[1L]], out$elements_again[[1L]][[2L]]))
    expect_true(same_object(out$one_after[[1L]][[3L]], out$one_after[[2L]]))
    expect_true(same_object(out$one_before[[2L]][[3L]], out$one_before[[1L]]))
  }

  # Wrappers around one list share its elements as they do without the
  # encoding, whichever of them is written first.
  shared <- function(out) {
    c(
      same_object(out[[1L]][[1L]], out[[2L]][[1L]]),
      same_object(out[[1L]][[70L]], out[[2L]][[70L]]),
      is_altrep(out[[1L]]),
      is_altrep(out[[2L]])
    )
  }
  wrappers <- list(
    two = list(structure(rows, a = 1), structure(rows, b = 2), rows),
    data_first = list(rows, structure(rows, a = 1)),
    wrapper_first = list(structure(rows, a = 1), rows),
    inside = list(structure(rows, inner = structure(rows, b = 2)), rows)
  )
  for (x in wrappers) {
    bytes <- rws_serialize(x, TRUE)
    expect_true(has_feature(bytes, "partitions"))
    out <- rws_unserialize(bytes)
    expect_identical(out, x)
    expect_identical(shared(out), shared(rws_unserialize(ordinary_bytes(x, TRUE))))
    expect_true(same_object(out[[1L]][[1L]], out[[2L]][[1L]]))
  }

  # An empty vector can be in the list twice: the second is a reference.
  none <- integer()
  repeated <- c(row_groups(sample.int(4L, 2000L, TRUE)), list(none, none))
  bytes <- rws_serialize(repeated, TRUE)
  expect_false(has_feature(bytes, "partitions"))
  out <- rws_unserialize(bytes)
  expect_identical(out, repeated)
  expect_true(same_object(out[[5L]], out[[6L]]))
  distinct <- list(c(repeated[1:4], list(integer(), integer())), repeated[[1L]])
  bytes <- rws_serialize(distinct, TRUE)
  expect_true(has_feature(bytes, "partitions"))
  out <- rws_unserialize(bytes)
  expect_identical(out, distinct)
  expect_false(same_object(out[[1L]][[5L]], out[[1L]][[6L]]))
  expect_true(same_object(out[[1L]][[1L]], out[[2L]]))
})

test_that("vectors that grew keep the flag that R serializes", {
  scope_envvars(compression_switches)
  grown <- function(rows) {
    x <- rows[-length(rows)]
    x[length(rows)] <- rows[length(rows)]
    x
  }
  rows <- row_groups(rep_len(1:40, 2000L))
  all <- lapply(rows, grown)
  some <- c(all[1:39], rows[40L])
  for (x in list(all, some)) {
    reference <- unserialize(serialize(x, NULL))
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      out <- rws_unserialize(bytes)
      expect_identical(out, x)
      expect_serialized_alike(out, reference)
    }
  }
  expect_true(has_feature(rws_serialize(all, TRUE), "partitions"))
  # R 4.6 serializes the flag of none of them
  expect_identical(has_feature(rws_serialize(some, TRUE), "partitions"), getRversion() >= "4.6.0")
})

test_that("a list that is not the rows of its groups stays as it is", {
  scope_envvars(compression_switches)
  set.seed(775)
  n <- 4000L
  rows <- row_groups(sample.int(8L, n, TRUE))
  changed <- function(i, value) {
    x <- rows
    x[[i]] <- value
    x
  }
  cases <- list(
    overlapping = changed(2L, replace(rows[[2L]], 1L, rows[[1L]][[1L]])),
    twice = changed(2L, replace(rows[[2L]], 2L, rows[[2L]][[1L]])),
    unsorted = changed(3L, rev(rows[[3L]])),
    missing = changed(4L, replace(rows[[4L]], 7L, NA_integer_)),
    zero = changed(1L, replace(rows[[1L]], 1L, 0L)),
    negative = changed(1L, replace(rows[[1L]], 1L, -1L)),
    past = changed(8L, replace(rows[[8L]], length(rows[[8L]]), n + 1L)),
    short = changed(8L, rows[[8L]][-1L]),
    doubles = changed(5L, as.double(rows[[5L]])),
    named = changed(5L, setNames(rows[[5L]], rows[[5L]])),
    classed = changed(5L, structure(rows[[5L]], class = "rows")),
    null = c(rows, list(NULL)),
    nested = list(rows[1:4], rows[5:8]),
    sequence = list(1:2000),
    few = row_groups(sample.int(8L, 1023L, TRUE)),
    none = list(),
    empty = list(integer(), integer()),
    more_than_rows = c(rep(list(1L), 0L), row_groups(seq_len(1100L)), rep(list(NULL), 2L)),
    table = data.frame(a = seq(1L, 2047L, 2L) + 0L, b = seq(2L, 2048L, 2L) + 0L),
    expression = as.expression(rows)
  )
  expect_true(has_feature(rws_serialize(rows, TRUE), "partitions"))
  for (name in names(cases)) {
    x <- cases[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_false(has_feature(bytes, "partitions"))
      expect_identical(rws_unserialize(bytes), x)
    }
  }

  # more groups than rows only with empty ones, which would take memory
  # that nothing in the file stands for
  many <- c(row_groups(seq_len(1100L)), lapply(1:1101, function(i) integer()))
  bytes <- rws_serialize(many, TRUE)
  expect_false(has_feature(bytes, "partitions"))
  expect_identical(rws_unserialize(bytes), many)
})

test_that("a list inside a fit that is replayed stays as it is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(775)
  rows <- row_groups(sample.int(5L, 2000L, TRUE))
  fit <- fixture_fit()$plain
  cases <- list(inside = c(fit, list(folds = rows)), beside = list(fit, rows))
  for (name in names(cases)) {
    x <- cases[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, "fit"))
      expect_identical(has_feature(bytes, "partitions"), name == "beside")
      expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    }
  }
})

test_that("a fit is replayed from a response that went out as a group", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(642)
  n <- 3000L
  d <- data.frame(
    group = factor(sample.int(6L, n, replace = TRUE)),
    visits = sample.int(60L, n, replace = TRUE),
    price = round(runif(n, 1, 90), 2)
  )
  # a response that is the rows of one group of two
  d$y <- cumsum(sample.int(2L, n, replace = TRUE))
  formula <- y ~ group + visits + price
  environment(formula) <- globalenv()
  fit <- lm(formula, d)
  response <- fit$model$y
  skip_if(is_altrep(response))
  # R before 4.0 keeps the vectors of an lm() without weights as wrappers
  # of what it computed, and a wrapper is written as it is
  replayed <- !is_altrep(fit[["effects"]]) && !is_altrep(fit[["residuals"]])
  rows <- list(response, setdiff(seq_len(max(response)), response))
  expect_true(same_object(rows[[1L]], fit$model$y))
  x <- list(rows, fit)
  # The effects and the residuals are replayed. The fitted values are not
  # the response less the residuals to a writer that has the response in
  # no history, so this file is larger than without the groups.
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_true(has_feature(bytes, "partitions"))
    if (replayed)
      expect_true(has_feature(bytes, "fit"))
    out <- rws_unserialize(bytes)
    expect_true(same_object(out[[1L]][[1L]], out[[2L]]$model$y))
    expect_identical(out, x)
  }
})

test_that("the groups are written only where they are smaller", {
  scope_envvars(compression_switches)
  set.seed(775)
  n <- 20000L
  cases <- list(
    shuffled = row_groups(sample.int(n)),
    one = row_groups(rep(1L, n)),
    singles = row_groups(seq_len(n)),
    triples = row_groups(rep(seq_len(n), each = 3L)),
    seven = row_groups(rep_len(1:7, 350000L)),
    random = row_groups(sample.int(n %/% 2L, n, TRUE)),
    pairs = row_groups(sample(rep(seq_len(n %/% 2L), 2L))),
    long = row_groups(sample.int(3L, n, TRUE)),
    tens = row_groups(rep(sample.int(n %/% 10L), each = 10L)),
    mixed = row_groups(c(rep(1:3, each = 3000L), 3L + sample.int(500L, n, TRUE))),
    # short groups on either side of one that is a literal of its own,
    # which ends the block of the buffer that the first ones are in
    around = row_groups(c(rep(1:264, each = 2L), rep(265L, 1024L), rep(266:529, each = 2L)))
  )
  for (name in names(cases)) {
    x <- cases[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      ordinary <- ordinary_bytes(x, mode)
      expect_true(length(bytes) <= length(ordinary))
      expect_identical(has_feature(bytes, "partitions"), length(bytes) < length(ordinary))
      expect_identical(rws_unserialize(bytes), x)
    }
  }
  # Seven groups that take turns are a pattern in each element, and that
  # is smaller than the pattern of their groups.
  expect_false(has_feature(rws_serialize(cases$seven, "compact"), "partitions"))

  # Groups of a few rows go into the buffer, which gathers them into
  # records, and the groups are smaller than those.
  for (name in c("shuffled", "singles", "triples", "pairs", "tens")) {
    for (mode in c("balanced", "compact"))
      expect_true(has_feature(rws_serialize(cases[[name]], mode), "partitions"))
  }
  x <- as.list(seq_len(2000L))
  ordinary <- ordinary_bytes(x, "compact")
  expect_true(4L %in% written_blocks(ordinary)$method)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "partitions"))
  expect_lt(length(bytes), length(ordinary))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a list of more rows than the histories take is written as groups", {
  scope_envvars(compression_switches)
  set.seed(775)
  n <- 2500000L
  x <- list(row_groups(sort(sample.int(3000L, n, TRUE))), row_groups(sample.int(12L, n, TRUE)))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_true(has_feature(bytes, "partitions"))
    expect_lt(length(bytes), 0.8 * length(ordinary_bytes(x, mode)))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("the writer holds no more groups than its budget", {
  scope_envvars(compression_switches)
  set.seed(775)
  # two lists of 32 MiB and 16 bytes of groups each: the budget is 64 MiB
  n <- 8388612L
  first <- row_groups(sample.int(8L, n, TRUE))
  second <- row_groups(sample.int(8L, n, TRUE))
  alone <- rws_serialize(first, TRUE)
  expect_true(has_feature(alone, "partitions"))
  as_groups <- length(rws_serialize(second, TRUE))
  as_rows <- length(ordinary_bytes(second, TRUE))
  expect_lt(as_groups, 0.9 * as_rows)

  both <- rws_serialize(list(first, second), TRUE)
  expect_true(has_feature(both, "partitions"))
  expect_gt(length(both) - length(alone), (as_groups + as_rows) / 2)
  expect_identical(rws_unserialize(both), list(first, second))
})

test_that("the groups of a list column leave a later column of its table its source", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_PARTITIONS = 1)
  set.seed(377)
  n <- 4096L
  odd <- seq(1L, n, 2L)
  source <- as.data.frame(replicate(4L, rnorm(n), simplify = FALSE), col.names = paste0("a", 1:4))
  others <- as.data.frame(replicate(28L, rnorm(n), simplify = FALSE), col.names = paste0("x", 1:28))
  # The source and 28 other columns fill the 32 keys of the row histories.
  # The elements of the list are too short to take one, and the group of
  # each row is not: it has to take the place of a column that the table
  # does not select, as a new column of the table does.
  rows <- unname(split(seq_len(64L * length(odd)), rep(seq_along(odd), each = 64L)))
  selected <- lapply(source, function(column) column[odd])
  lead <- structure(c(list(rows = rows), selected), class = "data.frame", row.names = c(NA, -length(odd)))
  input <- list(source, others, lead)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(input, mode)
    expect_true(has_feature(bytes, "partitions"))
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, "row_pins"))
    expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 0L)
    expect_lt(length(bytes), length(ordinary_bytes(input, mode)))
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("the groups have to save more than a column that they cost a table", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_PARTITIONS = 1)
  set.seed(377)
  n <- 4096L
  source <- as.data.frame(replicate(32L, rnorm(n), simplify = FALSE), col.names = paste0("a", 1:32))
  pick <- sort(sample.int(n, 2000L))
  selected <- lapply(source, function(column) column[pick])
  lead <- function(rows) {
    structure(c(list(rows = rows), selected), class = "data.frame", row.names = c(NA, -length(pick)))
  }
  # The table selects its columns from all 32 sources of rows, so the
  # group of each row can only take the place of one that it needs. The
  # groups of single rows save less than that column in full.
  single <- list(source, lead(as.list(seq_along(pick))))
  many <- list(source, lead(unname(split(seq_len(64L * length(pick)), rep(seq_along(pick), each = 64L)))))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(single, mode)
    expect_false(has_feature(bytes, "partitions"))
    expect_identical(sum(written_blocks(bytes)$size == length(pick) * 8L), 0L)
    expect_identical(bytes, ordinary_bytes(single, mode))
    expect_identical(rws_unserialize(bytes), single)

    bytes <- rws_serialize(many, mode)
    expect_true(has_feature(bytes, "partitions"))
    expect_identical(sum(written_blocks(bytes)$size == length(pick) * 8L), 1L)
    expect_lt(length(bytes), length(ordinary_bytes(many, mode)))
    expect_identical(rws_unserialize(bytes), many)
  }
})

test_that("the groups and an equal vector of integers are one payload", {
  scope_envvars(compression_switches)
  set.seed(775)
  group <- sample.int(40L, 8192L, replace = TRUE)
  rows <- row_groups(group)
  for (x in list(list(group, rows), list(rows, group))) {
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, "partitions"))
      expect_true(has_feature(bytes, "payloads"))
      expect_lt(length(bytes), length(ordinary_bytes(x, mode)))
      expect_identical(rws_unserialize(bytes), x)
    }
  }
})

test_that("a long group that an earlier vector repeats leaves the short ones in one block", {
  scope_envvars(compression_switches)
  # The reference to the copy is a few bytes of the buffer, which the
  # groups of two rows on either side of it then share: enough of them
  # together for records, and not on either side alone.
  rows <- row_groups(c(rep(1:264, each = 2L), rep(265L, 4096L), rep(266:529, each = 2L)))
  x <- list(rows[[265L]] + 0L, rows)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_lte(length(bytes), length(ordinary_bytes(x, mode)))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a list in no table gives up the arrays that the trial of its groups took", {
  scope_envvars(compression_switches)
  set.seed(775)
  n <- 2^21
  rows <- row_groups(sample.int(8L, n, TRUE))
  expect_true(has_feature(rws_serialize(rows, "compact"), "partitions"))
  # Symbols and first rows, four bytes a row each: a table releases them
  # when it ends, and this list is in none.
  space <- context_space(rows)
  expect_identical(space[["released"]], 8 * n)
  expect_lt(space[["held"]], 2^20)
})

test_that("a group whose data went out inside a wrapper keeps the list as it is", {
  scope_envvars(compression_switches)
  set.seed(775)
  rows <- row_groups(sample.int(70L, 5000L, TRUE))
  longest <- which.max(lengths(rows))
  for (mode in c("balanced", "compact")) {
    # A wrapper for each mode: identical() asks R before 4.6 for a pointer
    # that it may write through, and the wrapper then takes a copy of its
    # data, after which the list shares nothing with it.
    view <- structure(rows[[longest]], note = "kept")
    skip_if_not(is_altrep(view) && same_object(altrep_data1(view), rows[[longest]]))
    # The group is a reference to the data of the wrapper, which the group of
    # each row has no place for.
    x <- list(view, rows)
    bytes <- rws_serialize(x, mode)
    expect_false(has_feature(bytes, "partitions"))
    expect_identical(bytes, ordinary_bytes(x, mode))
    expect_true(same_object(altrep_data1(view), rows[[longest]]))
    expect_identical(rws_unserialize(bytes), x)
  }
  # without the wrapper ahead of it, the same list is written as groups
  view <- structure(rows[[longest]], note = "kept")
  expect_true(has_feature(rws_serialize(list(rows, view), "compact"), "partitions"))
})
