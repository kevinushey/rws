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
  # even though the trial failed.
  expect_identical(work_space(x, "compact"), work(released = c(4 * n, 0, 0)))

  # For fewer values keep the model's table. Only the distinct values
  # themselves take working space.
  x$value <- sample(rep_len(seq_len(33000L), n))
  expect_identical(work_space(x, "compact"), work(held = c(4 * 33000, 0, 0)))
})

# The QR matrix of a weighted fit of 'n' rows. Its trial has two scales to
# choose from for some rows, and replays each column with both.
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
      bytes <- rws_serialize(m, compress = compress)
      expect_true(!own_blas() || all_replayed(bytes, n, 3L))
      expect_identical(rws_unserialize(bytes), m)
      space <- c(space, work_space(list(m, 1:10), compress)[["released", "scratch"]])
    }
    expect_identical(diff(space), 26 * diff(rows))
  }
})
