# The trials of a vector take working space from the writer, which is done
# with once the vector is written: see rws_writer_trim_work().

# A matrix of 'n' rows, ten of them different. The trial of a dictionary of
# its rows takes 32 bytes of working space for each row.
few_rows <- function(n, seed = 1) {
  set.seed(seed)
  rows <- matrix(as.numeric(sample.int(1000L, 30L)), 10L)
  rows[sample.int(10L, n, TRUE), ]
}

# What work_space() gives, from the bytes of each kind.
work <- function(released = c(0, 0, 0), held = c(0, 0, 0)) {
  matrix(c(released, held), 2L, byrow = TRUE, dimnames = list(c("released", "held"), c("scratch", "aside", "plan")))
}

test_that("the space of a large trial is given back once its vector is written", {
  # a matrix would otherwise be looked for in the one before it, in space
  # that goes by the larger of the two
  scope_envvars(compression_switches, RWS_MATRIX_SELECTIONS = "0")
  large <- few_rows(200000L)
  small <- few_rows(20000L, seed = 2)
  for (compress in c("balanced", "compact")) {
    expect_identical(work_space(large, compress), work(released = c(32 * 200000, 0, 0)))

    # between the two, and not only at the end: what the second takes is
    # still held, and is no part of what the first took
    x <- list(large, small)
    expect_identical(work_space(x, compress), work(released = c(32 * 200000, 0, 0), held = c(32 * 20000, 0, 0)))
    expect_identical(rws_unserialize(rws_serialize(x, compress = compress)), x)
  }
})

test_that("the space of a small trial is kept for the next one", {
  scope_envvars(compression_switches, RWS_MATRIX_SELECTIONS = "0")
  x <- list(few_rows(20000L), few_rows(10000L, seed = 2))
  for (compress in c("balanced", "compact"))
    expect_identical(work_space(x, compress), work(held = c(32 * 20000, 0, 0)))
})

test_that("a large plan is given back once its strings are written", {
  # two numbers for each string, of where it is repeated from
  scope_envvars(compression_switches)
  set.seed(1)
  n <- 200000L
  x <- list(sprintf("%d", sample.int(50000L, n, TRUE) + 1000000L), 1:10)
  for (compress in c("balanced", "compact")) {
    space <- work_space(x, compress)
    expect_identical(space["released", "plan"], 8 * n)
    expect_identical(space["held", ], c(scratch = 0, aside = 0, plan = 0))
    expect_identical(rws_unserialize(rws_serialize(x, compress = compress)), x)
  }
})

test_that("the space that a trial put aside for another is given back as well", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # A fit to factors has few different rows: the plan of a dictionary of
  # them is put aside while the replay is tried.
  set.seed(1)
  n <- 120000L
  f <- factor(sample.int(8L, n, TRUE))
  g <- factor(sample.int(3L, n, TRUE))
  x <- list(lm(rnorm(n) ~ f + g)$qr$qr, 1:10)
  for (compress in c("balanced", "compact")) {
    space <- work_space(x, compress)
    expect_identical(space[["released", "scratch"]], 32 * n)
    expect_gt(space[["released", "aside"]], 2^20)
    expect_identical(space[["held", "scratch"]], 0)
    expect_identical(space[["held", "aside"]], 0)
    expect_identical(rws_unserialize(rws_serialize(x, compress = compress)), x)
  }
})

test_that("a write without trials takes no working space", {
  scope_envvars(compression_switches)
  x <- list(few_rows(200000L), 1:10)
  for (compress in c("none", "fast"))
    expect_identical(work_space(x, compress), work())
})

test_that("a trial with many different numbers uses four bytes a slot", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(742)
  n <- 2^20
  x <- data.frame(value = runif(n), flag = TRUE)
  # The column has too many values to code. The table is given back
  # even though the trial failed. The flag takes four bytes for each of
  # the 16,384 rows looked at first.
  expect_identical(work_space(x, "compact"), work(released = c(4 * n, 0, 0), held = c(4 * 2^14, 0, 0)))

  # For fewer values keep the model's table. Only the distinct values
  # themselves take working space.
  x$value <- sample(rep_len(seq_len(33000L), n))
  expect_identical(work_space(x, "compact"), work(held = c(4 * 33000, 0, 0)))
})

# The QR matrix of a weighted fit of 'n' rows. Where its trial finds the
# scales of the rows, it has two to choose from for some of them, and
# replays each column with both.
weighted_qr <- function(n) {
  set.seed(752)
  d <- data.frame(
    price = round(runif(n, 0, 50), 2),
    count = sample.int(40L, n, TRUE),
    weight = sample(c(0.5, 1, 2, 3.25), n, TRUE),
    y = rnorm(n)
  )
  lm(y ~ price + count, d, weights = weight)$qr$qr
}

test_that("the trial of a QR matrix takes 26 bytes for each row besides its sample", {
  skip_if_not(replays_qr())
  # the trials of other encodings take space of their own
  scope_compression_test("RWS_QR")

  # Both matrices have more rows than the trial samples, so what the
  # longer one takes over the shorter is what a row takes: its element of
  # a column of the model matrix and of that column's replay, its greatest
  # scale and two bytes of votes. The least scale is in the plan, where
  # the chosen one ends up, and the replays with either scale take turns
  # in one vector (#752).
  rows <- c(100000L, 200000L)
  for (compress in c("balanced", "compact")) {
    space <- numeric()
    for (n in rows) {
      m <- weighted_qr(n)
      expect_identical(rws_unserialize(rws_serialize(m, compress = compress)), m)
      space <- c(space, work_space(list(m, 1:10), compress)[["released", "scratch"]])
    }
    expect_identical(diff(space), 26 * diff(rows))
  }
})

test_that("a wide QR trial takes a smaller sample unless the first column has few values", {
  skip_if_not(replays_qr())
  scope_compression_test("RWS_QR")
  set.seed(834)

  # The first 16 rows are kept apart. Once the sample is full, an
  # extra row takes only its 26 bytes, none in the sample or its
  # factorization. Keep the larger sample for a fit with few weights.
  for (weights in c(4L, 20L)) {
    limit <- if (weights == 4L) 30000L else 262144L / 16L
    space <- vapply(16L + limit + (-1:1), function(n) {
      x <- cbind(1, matrix(sample.int(20L, 15L * n, TRUE), n))
      m <- qr(x * sqrt(sample.int(weights, n, TRUE)))$qr
      work_space(m, "balanced")[["released", "scratch"]]
    }, numeric(1))
    expect_gt(space[2] - space[1], 26)
    expect_identical(space[3] - space[2], 26)
  }
})

# The trials of the context model number the rows of a column in arrays of
# their own, which are apart from the writer's working space: see
# rws_trim_contexts().

# A table whose one double column has too many values to code. Its trial
# numbers them all the same, which takes a number and a first row, of four
# bytes each, for every row.
numbered <- function(n, seed = 750) {
  set.seed(seed)
  data.frame(value = runif(n), flag = TRUE)
}

# The rows looked at before a long column is numbered, of four bytes each.
# They are too few to be given back.
looked_at <- 4 * 2^14

test_that("the arrays of a long table's context trials are given back once the table is written", {
  scope_compression_test("RWS_CONTEXTS")
  n <- 2^20
  long <- numbered(n)
  expect_identical(context_space(long), c(released = 8 * n, held = looked_at))

  # between the two tables, and not only at the end: what the second takes
  # is still held
  short <- numbered(2^17, seed = 751)
  x <- list(long, short)
  expect_identical(context_space(x), c(released = 8 * n, held = 8 * 2^17 + looked_at))
  expect_identical(rws_unserialize(rws_serialize(x, compress = "compact")), x)

  # whatever holds the table, here a list that comes before a vector
  x <- list(list(fit = list(model = long)), runif(1000))
  expect_identical(context_space(x), c(released = 8 * n, held = looked_at))
})

test_that("the first uses of a column's values take no room for its other rows", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(781)
  n <- 2^20
  key <- sample.int(20L, n, TRUE)
  x <- data.frame(key = key, value = runif(20L)[replace(key, sample.int(n, n / 16), 1L)])
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "contexts"))
  expect_identical(rws_unserialize(bytes), x)

  # four bytes for each row's number, and none that are given back for the
  # rows where twenty values come first
  expect_identical(context_space(x)[["released"]], 4 * n)
})

test_that("the counts of a sample are given back once a table longer than one is written", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(781)
  keyed <- function(n) {
    key <- sample.int(20L, n, TRUE)
    data.frame(key = key, value = runif(20L)[key])
  }
  long <- keyed(16385L)
  short <- keyed(16384L)
  expect_true(has_feature(rws_serialize(long, "compact"), "contexts"))
  expect_false(holds_counts(long))
  expect_false(holds_counts(list(short, long, 1:10)))

  # short tables take turns with them, also after a long one
  expect_true(holds_counts(short))
  expect_true(holds_counts(list(long, short)))
  x <- list(long, short, long + 1)
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})

test_that("the arrays of a short table's context trials are kept for the next table", {
  scope_compression_test("RWS_CONTEXTS")
  n <- 2^17
  x <- list(numbered(n), numbered(n, seed = 751))
  expect_identical(context_space(x), c(released = 0, held = 8 * n + looked_at))
})

test_that("the columns of a table share the arrays of their context trials", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(750)
  n <- 2^20
  x <- data.frame(first = runif(n), second = runif(n), third = runif(n), flag = TRUE)
  # given back once, after the table, and not after each column
  expect_identical(context_space(x), c(released = 8 * n, held = looked_at))
})

test_that("the arrays of a trial of steps are given back after a column that tries none", {
  scope_compression_test(c("RWS_CONTEXTS", "RWS_CONTEXT_STEPS"))
  set.seed(750)
  n <- 2^19
  key <- sample.int(64L, n, TRUE)
  day <- cumsum(sample.int(3L, n, TRUE))
  later <- cumsum(sample.int(3L, n, TRUE))
  flag <- key > 32L

  # The steps of a column take four bytes a row, beside the eight of its
  # numbers and first rows. Two such columns in a row share them.
  together <- data.frame(key = key, day = day, later = later, flag = flag)

  # A logical column has no steps: by the next column that has, the steps
  # of the one before are given back, and it takes its own.
  apart <- data.frame(key = key, day = day, flag = flag, later = later)

  # nor has a column of strings, which numbers the places in its dictionary
  label <- sample(c("north", "south", "east", "west", "centre"), n, TRUE)
  strings <- data.frame(key = key, day = day, label = label, later = later, stringsAsFactors = FALSE)

  # nor one of doubles that are not whole, which turns back before any
  noise <- runif(n)
  fractions <- data.frame(key = key, day = day, noise = noise, later = later)

  tables <- list(together, apart, strings, fractions)
  released <- c(12 * n, 16 * n, 16 * n, 16 * n)
  for (i in seq_along(tables)) {
    space <- context_space(tables[[i]])
    expect_identical(space[["released"]], released[[i]])
    expect_lt(space[["held"]], 4 * n)
    expect_identical(rws_unserialize(rws_serialize(tables[[i]], compress = "compact")), tables[[i]])
  }
})

test_that("what a trial keeps of the values while it tries the steps is given back", {
  scope_compression_test(c("RWS_CONTEXTS", "RWS_CONTEXT_STEPS"))
  set.seed(750)
  n <- 2^21
  key <- sample.int(64L, n, TRUE)
  x <- data.frame(key = key, walk = 100000L + cumsum(sample(c(-6:-1, 1:6), n, TRUE)), flag = key > 32L)

  # The values of the walk have a plan, unlike those of the columns above.
  # Its first rows, which are few, and its coded bytes are kept while the
  # steps are tried: room for 2 MiB, beside 8 MiB each for the numbers and
  # the steps.
  expect_identical(context_space(x)[["released"]], 18 * 2^20)
  expect_identical(rws_unserialize(rws_serialize(x, compress = "compact")), x)
})

test_that("the coded bytes, counts and samples of a column of many values are given back", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(750)
  distinct <- 2^18
  n <- 5 * distinct
  keys <- lapply(1:6, function(i) sample.int(4L + i, n, TRUE))
  names(keys) <- paste0("key", 1:6)
  # runif() alone repeats a few of that many values
  x <- data.frame(keys, value = sample(rep(seq_len(distinct) + runif(distinct) / 2, 5L)))
  bytes <- rws_serialize(x, compress = "compact")
  expect_true(has_feature(bytes, "contexts"))

  # Beside the 8 MiB that number 1,310,720 rows: the coded column, with
  # room for 4 MiB, and with room for 2 MiB each, two arrays of a count for
  # every value and two samples that renumber the values. The smaller
  # sample is taken where a column has six keys to choose from. The first
  # rows of the values take 1 MiB, which is kept.
  expect_identical(context_space(x), c(released = 20 * 2^20, held = 2^20))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("the sample of a table of many columns is given back once the table is written", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(750)
  n <- 16384L
  x <- as.data.frame(lapply(seq_len(15L), function(i) sample.int(8L + i, n, TRUE)))
  names(x) <- paste0("column", seq_along(x))

  # A sample holds its rows, their numbers and their ids under each column
  # before, of four bytes a row: sixteen arrays for the fifteenth column,
  # which with the renumbering is past a mebibyte, and room for twice that.
  expect_identical(context_space(x)[["released"]], 2^21)
  expect_identical(context_space(x[1:14])[["released"]], 0)
  expect_identical(rws_unserialize(rws_serialize(x, compress = "compact")), x)
})

test_that("a write that tries no contexts takes none of their arrays", {
  scope_envvars(compression_switches)
  x <- numbered(2^20)
  for (compress in c("none", "fast", "balanced"))
    expect_identical(context_space(x, compress), c(released = 0, held = 0))
})
