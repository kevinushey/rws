source("fixtures/values.R", local = TRUE)

has_replay <- function(bytes) has_feature(bytes, "qr")

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

# The flags of each replayed matrix of 'rows' rows and 'columns' columns in
# 'bytes', from a block that is stored as it is, as for replayed_as().
replay_flags <- function(bytes, rows, columns) {
  layout <- c(as.raw(c(245, rep(255, 8), 1)), varints(c(rows, columns)))
  at <- grepRaw(layout, bytes, fixed = TRUE, all = TRUE)
  as.integer(bytes[at + length(layout)])
}

# What the matrix of a fit that this session's BLAS computed comes to:
# replayed, in less than 'share' of the bytes it took, where the BLAS is
# R's own, and no more bytes than it took where it is another.
expect_replay <- function(bytes, share) {
  if (!own_blas()) {
    expect_lte(length(bytes$with), length(bytes$without))
    return(invisible())
  }

  expect_true(has_replay(bytes$with))
  expect_lt(length(bytes$with), share * length(bytes$without))
}

# What a mode makes of 'x' with and without the replay.
with_and_without_replay <- function(x, mode = "compact") {
  Sys.setenv(RWS_QR = 0)
  without <- rws_serialize(x, mode)
  Sys.unsetenv("RWS_QR")

  list(with = rws_serialize(x, mode), without = without)
}

# 'm' with its first element above the diagonal moved further than a BLAS
# that sums a dot product in another order moves it. Where the reflection
# below it is not zero, the scalar that the element pins gets the rows
# below the diagonal wrong, and the search has to find the scalars.
off_above <- function(m) {
  m[1L, 2L] <- m[1L, 2L] + 2^-30
  m
}

test_that("balanced and compact replay a QR matrix from its model matrix", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  matrices <- fixture_qr()
  for (name in names(matrices)) {
    m <- matrices[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_replay(m, mode)
      expect_true(has_replay(bytes$with))
      expect_false(has_replay(bytes$without))
      # the scales of one are written as a dictionary of one column
      expect_identical(has_feature(bytes$with, "matrix_rows"), name == "repeated")
      expect_identical(has_feature(bytes$with, "matrix_column"), name == "repeated")
      expect_lt(length(bytes$with), 0.6 * length(bytes$without))
      expect_identical(written_bytes(m, mode), bytes$with)
      expect_true(same_bits(rws_unserialize(bytes$with), m))
    }

    for (mode in c("none", "fast")) {
      ordinary <- rws_serialize(m, mode)
      expect_false(has_replay(ordinary))
      Sys.setenv(RWS_QR = 1)
      enabled <- rws_serialize(m, mode)
      Sys.unsetenv("RWS_QR")
      expect_false(has_replay(enabled))
      expect_true(same_bits(rws_unserialize(enabled), m))
    }
  }
})

test_that("a dictionary of QR scales takes a slot before the next vector", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(5506)
  y <- sample(rep(rnorm(4096), 4))
  x <- list(fixture_qr()$repeated, y, sample(y))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_replay(bytes))
  expect_true(has_feature(bytes, "shared_dictionaries"))
  marker <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(length(y), 1, 0)))
  at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE) + length(marker)
  expect_identical(bytes[at], as.raw(1))
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("the QR matrices of lm() and glm() fits come back to the bit", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(459)
  n <- 6000L
  d <- data.frame(
    group = factor(sample(letters[1:5], n, TRUE)),
    count = sample.int(40L, n, TRUE),
    price = round(runif(n, 1, 90), 2),
    weight = sample(c(0.5, 1, 2, 3.25), n, TRUE)
  )
  d$y <- 2 + d$count / 7 + d$price * 0.3 + rnorm(n)
  d$late <- as.integer(d$y + rnorm(n) > 20)
  d$events <- rpois(n, exp(d$count / 20))

  fits <- list(
    lm(y ~ group + count + price, d),
    lm(y ~ group * count + price, d, weights = weight),
    lm(y ~ 0 + count + price + group, d),
    glm(late ~ group + count + price, binomial, d),
    glm(events ~ group + count + price, poisson, d),
    qr(model.matrix(~ group + count + price, d))
  )
  for (fit in fits) {
    qr <- if (inherits(fit, "qr")) fit else fit$qr
    bytes <- with_and_without_replay(qr)
    expect_replay(bytes, 0.5)
    out <- rws_unserialize(bytes$with)
    expect_true(same_bits(out, qr))
    expect_identical(qr.R(out), qr.R(qr))
  }
})

test_that("scalars found on a sample of the rows serve every row", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(461)

  # More rows than are sampled. Two of every three are, and the second
  # row below the first five is not: an element off there has to be
  # found when the whole column is replayed.
  n <- 45005L
  k <- sample.int(1000L, n, TRUE)
  long <- qr(cbind(1, k %% 2L, k %% 7L, k %% 97L, round(runif(n, 0, 50), 2)))$qr
  long[7L, 3L] <- long[7L, 3L] * (1 + 2^-52)

  # Fewer rows than that, and more columns than the sample has room
  # for at that many rows. The indicators come last: with them first,
  # the rows fall into as few patterns as a column has scalars, and
  # which columns the search finds them for varies with the build.
  n <- 26000L
  d <- data.frame(
    group = factor(sample.int(28L, n, TRUE)),
    count = sample.int(40L, n, TRUE),
    price = round(runif(n, 1, 90), 2)
  )
  wide <- qr(model.matrix(~ count + price + group, d))$qr
  expect_identical(ncol(wide), 30L)

  # off above the diagonal, so that the scalars come from the sample
  for (m in list(off_above(long), off_above(wide))) {
    bytes <- with_and_without_replay(m)
    expect_replay(bytes, 0.5)
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }
})

test_that("the scalars of a fit that starts with the indicators of a factor are computed", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Below the first p rows, the rows of each indicator column fall into
  # as few patterns as the column has scalars. Least squares and moves
  # of one scalar at a time left a few columns of this one as they are,
  # and others with thousands of corrections: it took 1.45 times the
  # bytes of the same model with its factor last.
  set.seed(461)
  n <- 26000L
  d <- data.frame(
    group = factor(sample.int(28L, n, TRUE)),
    count = sample.int(40L, n, TRUE),
    price = round(runif(n, 1, 90), 2)
  )
  first <- qr(model.matrix(~ group + count + price, d))$qr
  last <- qr(model.matrix(~ count + price + group, d))$qr

  bytes <- with_and_without_replay(first)
  expect_replay(bytes, 0.5)
  if (own_blas())
    expect_lt(length(bytes$with), 1.05 * length(rws_serialize(last, "compact")))
  expect_true(same_bits(rws_unserialize(bytes$with), first))
})

test_that("the scalars of a fit are pinned whatever order its dot products were summed in", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # A fit that starts with the indicators of a factor of 20 levels,
  # computed as by a BLAS that sums a dot product in four lanes. Its
  # scalars are not the ones that summing in order gives, which leaves
  # them to the rows above the diagonal, and where those allow two
  # doubles, to the rows below. Least squares and moves of one scalar at
  # a time left it 1.59 times the bytes of the same fit summed in order.
  a <- fixture_keys(4100L)
  group <- a %% 20L
  x <- cbind(1, outer(group, 1:19, `==`) + 0, a %% 37L, (a %% 9001L) / 100)
  lanes <- fixture_householder(x, dot = fixture_dot_lanes)
  in_order <- fixture_householder(x)
  top <- seq_len(ncol(x))
  expect_false(identical(lanes[top, ], in_order[top, ]))

  bytes <- with_and_without_replay(lanes)
  expect_true(has_replay(bytes$with))
  expect_lt(length(bytes$with), 1.02 * length(rws_serialize(in_order, "compact")))
  expect_true(same_bits(rws_unserialize(bytes$with), lanes))
})

test_that("steps whose scalar is zero are pinned among steps that are not", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Rows come in equal pairs, but for two columns of 1 and -1 that cancel
  # to the bit when they are summed in order: in 'odd' within each pair,
  # and in 'even' between two pairs. Both are zero in the first rows.
  n <- 4096L
  pair <- rep(fixture_keys(n / 2L), each = 2L)
  below <- seq_len(n) > 8L
  odd <- rep_len(c(1, -1), n) * below
  even <- rep_len(c(1, 1, -1, -1), n) * below
  x <- cbind(1, odd, (pair %% 9001L) / 100, even + 2, pair %% 37L, fixture_keys(n) %% 11L)

  sums <- numeric()
  m <- fixture_householder(x, dot = function(a, b) {
    sum <- fixture_dot(a, b)
    sums[[length(sums) + 1L]] <<- sum
    sum
  })
  # each reflection takes the sum for its own length, then one for each
  # column after it, whose scalar is zero where the sum is
  reflection <- rep(1:6, 6:1)
  column <- sequence(6:1) + reflection - 1L
  expect_identical(sums[column == 2L & reflection < 2L] == 0, TRUE)
  expect_identical(sums[column == 4L & reflection < 4L] == 0, c(FALSE, TRUE, FALSE))

  bytes <- with_and_without_replay(m)
  expect_true(all_replayed(bytes$with, n, ncol(x)))
  expect_lt(length(bytes$with), 0.5 * length(bytes$without))
  expect_true(same_bits(rws_unserialize(bytes$with), m))
})

test_that("pinned scalars answer for the rows below the diagonal too", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Both ways of rounding compute the second column right above the
  # diagonal, and only one replays the rows below it. A writer that
  # starts out fusing steps has to go by those rows.
  j <- 1:899
  rounded <- fixture_householder(cbind(1, c(0, 150, rep(3, 504), as.vector(rbind(3 + 3 * j, 3 - 3 * j)))))

  # The first row of the first column is a decimal of more places than
  # the rows below it, which snap() goes by. Its kept element and the
  # scalar of the second column come out wrong, and the zero at the top
  # of that column leaves them right above the diagonal.
  i <- 1:519
  finer <- fixture_householder(cbind(c(0.25, rep(1, 1040)), c(0, 0, as.vector(rbind(i, -i)), 130)))

  # The same with the ones of the first column on rows that the sample
  # leaves out: it takes every other row of the 60,000 below the first
  # two. The wrong scalar gets every sampled row right.
  n <- 60002L
  ones <- 2L * seq_len(16384L) + 2L
  first <- numeric(n)
  first[ones] <- 1
  second <- c(0.25, 0, fixture_keys(n - 2L) %% 101L - 50L)
  second[ones[1L]] <- second[ones[1L]] - (sum(second[ones]) + 32)
  unsampled <- fixture_householder(cbind(first, second))

  # Four of those ones on sampled rows instead, where the second column
  # is a fraction that snap() rounds away. The wrong scalar gets two of
  # the four right, and the right one none.
  sampled <- c(5L, 7L, 9L, 11L)
  ones <- 2L * seq_len(16380L) + 2L
  first <- numeric(n)
  first[c(sampled, ones)] <- 1
  second <- c(0.25, 0, fixture_keys(n - 2L) %% 101L - 50L)
  second[sampled] <- c(1, -1, 1, -1) / 512
  second[ones[1L]] <- second[ones[1L]] - (sum(second[ones]) + 32)
  moved <- fixture_householder(cbind(first, second))

  # 4,096 ones, all on sampled rows. The wrong scalar gets them wrong:
  # fewer than one row in eight of every row, and more of the sample.
  ones <- 2L * seq_len(4096L) + 1L
  first <- numeric(n)
  first[ones] <- 1
  second <- c(0.25, 0, fixture_keys(n - 2L) %% 101L - 50L)
  second[ones[1L]] <- second[ones[1L]] - (sum(second[ones]) + 16)
  concentrated <- fixture_householder(cbind(first, second))

  # 4,096 ones on rows that the sample leaves out. The wrong scalar
  # leaves few enough rows wrong for corrections, and least squares none.
  ones <- 2L * seq_len(4096L) + 2L
  first <- numeric(n)
  first[ones] <- 1
  second <- c(0.25, 0, fixture_keys(n - 2L) %% 101L - 50L)
  second[ones[1L]] <- second[ones[1L]] - (sum(second[ones]) + 16)
  few_unsampled <- fixture_householder(cbind(first, second))

  # The same with ones on 1,024 of the 8,192 rows of a matrix that the
  # sample takes whole: one row in eight, of the sample and of every row.
  ones <- 8L * seq_len(1024L) - 5L
  first <- numeric(8194L)
  first[ones] <- 1
  second <- c(0.25, 0, fixture_keys(8192L) %% 101L - 50L)
  second[ones[1L]] <- second[ones[1L]] - (sum(second[ones]) + 16)
  one_in_eight <- fixture_householder(cbind(first, second))

  fits <- list(rounded, finer, unsampled, moved, concentrated, few_unsampled, one_in_eight)
  for (m in fits) {
    bytes <- with_and_without_replay(m)
    expect_true(all_replayed(bytes$with, nrow(m), 2L))
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }

  # dqrdc2 skips the step of a scalar of zero, which a replay takes. The
  # scalar here is a negative zero, whose step makes the negative zeros
  # of the second column positive. That column comes from the vector
  # written before it, which keeps them.
  odd <- 2 * seq_len(128L) - 1
  predictor <- c(0, 1, as.vector(rbind(odd, -odd)) / 128, rep(fixture_negative_zero, 768))
  expect_identical(sum(1 / predictor == -Inf), 768L)
  m <- qr(cbind(c(0, 0, rep(-1, 1024)), predictor))$qr
  x <- list(predictor, m)
  bytes <- with_and_without_replay(x)
  expect_true(same_bits(rws_unserialize(bytes$with), x))
  if (own_blas()) {
    expect_true(all_replayed(bytes$with, nrow(m), 2L))
  } else {
    expect_lte(length(bytes$with), length(bytes$without))
  }
})

test_that("a row dictionary that comes under the replay is written instead", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(462)
  n <- 6000L
  d <- data.frame(group = factor(sample(letters[1:5], n, TRUE)), count = sample.int(3L, n, TRUE), y = rnorm(n))

  # 15 distinct rows, which an index of four bits a row selects
  few <- lm(y ~ group + count, d)$qr$qr
  bytes <- with_and_without_replay(few)
  if (own_blas()) {
    expect_identical(bytes$with, bytes$without)
    expect_true(has_feature(bytes$with, "matrix_rows"))
  }
  expect_true(same_bits(rws_unserialize(bytes$with), few))

  # as many again for each weight, and still fewer than the replay takes
  d$weight <- sample(c(1, 2.5), n, TRUE)
  weighted <- lm(y ~ group + count, d, weights = weight)$qr$qr
  bytes <- with_and_without_replay(weighted)
  if (own_blas()) {
    expect_identical(bytes$with, bytes$without)
    expect_true(has_feature(bytes$with, "matrix_rows"))
  }
  expect_true(same_bits(rws_unserialize(bytes$with), weighted))

  Sys.setenv(RWS_MATRIX_ROWS = 0)
  for (m in list(few, weighted)) {
    bytes <- with_and_without_replay(m)
    expect_replay(bytes, 0.5)
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }

  # Every column of this one replays, from a model matrix of zeros, and
  # the ordinary blocks of its zeros still take less.
  sparse <- matrix(0, 1100L, 32L)
  diag(sparse) <- -1
  bytes <- with_and_without_replay(sparse)
  expect_identical(bytes$with, bytes$without)
  expect_true(same_bits(rws_unserialize(bytes$with), sparse))
})

test_that("a fit of less than full rank replays the columns before the ones it moved", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(460)
  n <- 4000L
  d <- data.frame(a = sample.int(30L, n, TRUE), b = sample.int(9L, n, TRUE), c = round(runif(n), 3))
  d$twice <- 2 * d$a
  d$y <- rnorm(n)
  fit <- lm(y ~ a + twice + b + c, d)
  expect_identical(fit$rank, 4L)
  expect_identical(fit$qr$pivot, c(1L, 2L, 4L, 5L, 3L))

  bytes <- with_and_without_replay(fit$qr$qr)
  expect_replay(bytes, 0.7)
  expect_true(same_bits(rws_unserialize(bytes$with), fit$qr$qr))
})

test_that("a matrix that is not the QR matrix of a model matrix is written as before", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(461)
  n <- 3000L
  design <- cbind(1, sample.int(30L, n, TRUE), round(runif(n), 2), sample(0:1, n, TRUE), runif(n))
  fit <- qr(design)$qr
  missing <- fit
  missing[2000L, 2L] <- NA
  endless <- fit
  endless[2000L, 2L] <- Inf
  others <- list(
    # LAPACK keeps other reflections, of other columns
    qr(design, LAPACK = TRUE)$qr,
    # no column of the model matrix is a decimal
    qr(matrix(rnorm(n * 4L), n))$qr,
    # columns as short as a reflection's, and nothing else of one
    matrix(runif(n * 6L) / 100, n),
    matrix(round(runif(n * 6L) / 100, 4), n),
    matrix(0, n, 6L),
    design,
    t(fit),
    missing,
    endless,
    # too few rows below the first p to pay
    fit[1:1000, ],
    fit[, 1L, drop = FALSE]
  )
  for (m in others) {
    bytes <- with_and_without_replay(m)
    expect_identical(bytes$with, bytes$without)
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }

  # as integers, the same numbers are no QR matrix either
  whole <- with_and_without_replay(structure(as.integer(fit * 1e6), dim = dim(fit)))
  expect_identical(whole$with, whole$without)
})

test_that("a fit of which only the intercept can be replayed is written as before", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # The fit of the diamonds workspace: a logarithm, and the polynomial
  # contrasts of a factor. The intercept's column of the QR matrix is
  # constant, so a replay of it saves nothing.
  n <- 20000L
  key <- fixture_keys(n)
  cut <- contr.poly(5L)[key %% 5L + 1L, ]
  m <- fixture_householder(cbind(1, log(key %% 997L + 2), cut))
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_replay(m, mode)
    expect_identical(bytes$with, bytes$without)
  }

  # with one decimal column as well, a replay pays
  m <- fixture_householder(cbind(1, log(key %% 997L + 2), (key %% 9001L) / 100))
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_replay(m, mode)
    expect_true(replayed_as(bytes$with, n, c(1, 0, 1)))
    expect_lt(length(bytes$with), length(bytes$without))
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }
})

test_that("a replay that pays is written whatever its columns take by themselves", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  # A column of two values packs into a bit an element by itself, as the
  # column of the model matrix behind it does, but not in a block that it
  # shares with a column that does not pack.
  n <- 3000L
  key <- fixture_keys(n)
  m <- fixture_householder(cbind((key %% 7L < 3L) + 0, sqrt(key %% 2053L + 1)))
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_replay(m, mode)
    expect_true(replayed_as(bytes$with, n, c(1, 0)))
    expect_lt(length(bytes$with), length(bytes$without))
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }

  # The first rows of the 113 columns that are not replayed take more
  # than the 15 that are do as they are.
  skip_if_not(own_blas())
  set.seed(587)
  n <- 1280L
  key <- fixture_keys(n)
  counts <- vapply(1:14, function(i) as.double(key %% (i + 2L)), numeric(n))
  m <- qr(cbind(1, counts, matrix(rnorm(n * 113L), n)))$qr
  bytes <- with_and_without_replay(m)
  expect_true(has_replay(bytes$with))
  expect_lt(length(bytes$with), length(bytes$without))
  expect_true(same_bits(rws_unserialize(bytes$with), m))
})

test_that("a column that is no decimal is taken from a vector written before the matrix", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  x <- fixture_model_matrix()
  m <- fixture_householder(x)
  n <- nrow(x)
  root <- x[, 6L]

  # alone, the last column is written as it is: 8 bytes a row
  alone <- rws_serialize(m, "compact")
  after <- rws_serialize(list(root, m), "compact")
  expect_true(has_replay(after))
  expect_lt(length(after) - length(rws_serialize(root, "compact")), length(alone) - 6 * n)
  expect_true(same_bits(rws_unserialize(after), list(root, m)))

  # the columns of a data frame, as a fit's predictors are
  d <- data.frame(count = x[, 4L], price = x[, 5L], root = root)
  framed <- rws_serialize(list(d, m), "compact")
  expect_lt(length(framed) - length(rws_serialize(d, "compact")), length(alone) - 6 * n)
  expect_true(same_bits(rws_unserialize(framed), list(d, m)))

  # a newer vector with infinite elements is near nothing, and is passed over
  masked <- replace(root, seq(1L, n, by = 5L), Inf)
  expect_true(all_replayed(after, n, 6L))
  between <- rws_serialize(list(root, masked, m), "compact")
  expect_true(all_replayed(between, n, 6L))
  expect_true(same_bits(rws_unserialize(between), list(root, masked, m)))

  # a newer vector of zeros is not near a column of small values
  small <- sqrt(seq_len(4096L)) * 1e-8
  tiny <- fixture_householder(cbind(1, small))
  zeros <- numeric(length(small))
  hidden <- rws_serialize(list(small, zeros, tiny), "compact")
  expect_true(all_replayed(hidden, 4096L, 2L))
  expect_true(same_bits(rws_unserialize(hidden), list(small, zeros, tiny)))

  # a vector of another length, or one that is only near, gives nothing
  for (other in list(root[-1L], root * (1 + 1e-3))) {
    apart <- rws_serialize(list(other, m), "compact")
    expect_gt(length(apart) - length(rws_serialize(other, "compact")), length(alone) - 2 * n)
    expect_true(same_bits(rws_unserialize(apart), list(other, m)))
  }

  Sys.setenv(RWS_DERIVED = 0)
  plain <- rws_serialize(list(root, m), "compact")
  expect_true(has_replay(plain))
  expect_gt(length(plain), length(after) + 6 * n)
  expect_true(same_bits(rws_unserialize(plain), list(root, m)))
})

test_that("a column is taken from a vector behind more keys of its length than one history holds", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(466)
  x <- fixture_model_matrix()
  m <- fixture_householder(x)
  n <- nrow(x)

  # The predictors are a selection of the rows of a larger table, so
  # their columns are keys of the mapped history, and 16 newer vectors
  # of their length fill the other: 19 keys of the matrix's length.
  rows <- sort(sample.int(2L * n, n))
  table <- data.frame(count = rnorm(2L * n), price = rnorm(2L * n), root = rnorm(2L * n))
  table[rows, ] <- list(x[, 4L], x[, 5L], x[, 6L])
  selection <- table[rows, ]
  newer <- lapply(seq_len(16L), function(i) rnorm(n))
  y <- c(list(table, selection), newer, list(m))

  bytes <- rws_serialize(y, "compact")
  expect_true(has_row_map(bytes))
  expect_true(all_replayed(bytes, n, 6L))
  expect_true(same_bits(rws_unserialize(bytes), y))
})

test_that("the columns after one written as it is are replayed", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # The third column is no decimal. The two after it take a step with
  # it, and their scalars follow those of the second in the stream.
  m <- fixture_householder(fixture_model_matrix()[, c(1L, 2L, 6L, 4L, 5L)])
  bytes <- rws_serialize(m, "compact")
  marker <- as.raw(c(245, rep(255, 8), 1))
  found <- 0L
  for (flags in 0:1) {
    layout <- c(marker, varints(c(1100L, 5L)), as.raw(c(flags, 1, 1, 0, 1, 1)))
    found <- found + length(grepRaw(layout, bytes, fixed = TRUE, all = TRUE))
  }
  expect_identical(found, 1L)
  expect_true(same_bits(rws_unserialize(bytes), m))
})

test_that("a column written as it is still pins the scalars of the next", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # On rows that the sample leaves out, the first column holds the double
  # after 0.1, which snap() takes for 0.1: too many rows for corrections.
  # What its reflection keeps on the diagonal is right all the same, and
  # pins the scalar of the second column, which least squares cannot
  # find: the first column is zero on every sampled row.
  n <- 60002L
  first <- numeric(n)
  first[2L * seq_len(16384L) + 2L] <- 0.1 + 2^-56
  second <- c(0, 0, fixture_keys(n - 2L) %% 101L - 50L)
  m <- fixture_householder(cbind(first, second))

  bytes <- with_and_without_replay(m)
  expect_true(replayed_as(bytes$with, n, c(0, 1)))
  expect_true(same_bits(rws_unserialize(bytes$with), m))
})

test_that("a column of small values is not taken for zeros", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(464)
  n <- 5000L
  k <- sample.int(1000L, n, TRUE)
  price <- round(runif(n, 0, 50), 2)

  # thousandths under 0.01: each is within 0.01 of a whole number
  m <- qr(cbind(1, k %% 2L, (k %% 9L + 1L) / 1000, price))$qr
  bytes <- with_and_without_replay(m)
  expect_true(!own_blas() || all_replayed(bytes$with, n, 4L))
  expect_replay(bytes, 0.5)
  expect_true(same_bits(rws_unserialize(bytes$with), m))

  # and values that small that are no decimals, from a vector
  root <- sqrt(k %% 89L + 1) / 1000
  m <- qr(cbind(1, k %% 2L, root, price))$qr
  expect_false(all_replayed(rws_serialize(m, "compact"), n, 4L))
  after <- rws_serialize(list(root, m), "compact")
  expect_true(!own_blas() || all_replayed(after, n, 4L))
  expect_true(same_bits(rws_unserialize(after), list(root, m)))
})

test_that("a column is taken from a vector whatever the first rows of the fit weigh", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(466)
  n <- 6000L
  d <- data.frame(
    group = factor(sample(letters[1:4], n, TRUE)),
    root = sqrt(sample.int(500L, n, TRUE)),
    count = sample.int(40L, n, TRUE)
  )

  # Q R gives back little of a row that weighs a millionth of the
  # others, and no reader goes by the first five rows of a column
  d$weight <- sample(c(1, 2.5, 4), n, TRUE)
  d$weight[1:8] <- 1e-6
  m <- lm(count ~ group + root, d, weights = weight)$qr$qr
  bytes <- rws_serialize(list(d, m), "compact")
  expect_true(!own_blas() || all_replayed(bytes, n, 5L))
  expect_true(same_bits(rws_unserialize(bytes), list(d, m)))
})

test_that("a weighted fit is replayed after the square roots of its weights", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # The first column of the matrix is that vector, to within rounding,
  # and is not to be taken for a predictor of a fit without weights.
  roots <- sqrt((fixture_keys(1100L) %% 7L + 1) / 4)
  m <- fixture_qr()$weighted
  bytes <- rws_serialize(list(roots, m), "compact")
  expect_true(all_replayed(bytes, 1100L, 5L))
  expect_true(same_bits(rws_unserialize(bytes), list(roots, m)))
})

# How many steps the search for the scalars of the matrices in 'x' takes.
qr_steps <- function(x, mode = "balanced") {
  counts <- if (mode == "compact") compact_trials(x) else .Call(rws:::r_rws_diagnostics, x)
  counts[["qr_steps"]]
}

test_that("the search for the scalars of a matrix is bounded by its size", {
  skip_if_not(replays_qr())
  # a dictionary of the few different rows below would end it (#676)
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  # The first column replays, and every other one comes to negative
  # zeros where the matrix has positive ones, which no scalar mends.
  # Unbounded, the search takes hundreds of times the steps that
  # factoring the matrix did.
  rows <- 1280L
  columns <- 96L
  m <- matrix(0, rows, columns)
  diag(m) <- c(-1, rep(1, columns - 1L))
  m <- off_above(m)
  steps <- qr_steps(m)
  expect_gt(steps, 0)
  expect_lte(steps, 64 * rows * columns^2)

  bytes <- with_and_without_replay(m)
  expect_true(same_bits(rws_unserialize(bytes$with), m))

  # The matrix is mostly zeros, which its blocks take next to nothing for,
  # and the first rows and the scalars of a replay take more than those.
  scope_envvars("RWS_MATRIX_ROWS")
  expect_identical(qr_steps(m), 0)
  expect_identical(qr_steps(m, "compact"), 0)
})

test_that("scalars are searched for only as far as a replay can beat a dictionary of the rows", {
  skip_if_not(replays_qr())
  # the order of the elements that lookups need is not the replay's
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  # A fit to a factor of many levels has few different rows, and a replay
  # has the first rows and the scalars to write, a number for each pair of
  # columns and more. The search took seconds for nothing (#676).
  set.seed(676)
  n <- 8000L
  d <- data.frame(group = factor(sample.int(100L, n, TRUE)), y = rnorm(n))
  d$late <- as.integer(d$y > 0)
  # the formula keeps its environment, which must not have the other fit
  scaled <- glm(as.formula("late ~ group", globalenv()), binomial, d)
  fits <- list(
    known = lm(y ~ group, d)$qr$qr,
    # with a scale for each row few columns replay, and the others take
    # more than the dictionary after a few of them
    found = scaled$qr$qr,
    # a few more, for the vectors that only a replay would give
    fit = scaled
  )
  most <- c(known = 0, found = 0.05, fit = 0.05)
  for (name in names(fits)) {
    m <- fits[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_replay(m, mode)
      expect_true(has_feature(bytes$with, "matrix_rows"))
      expect_identical(bytes$with, bytes$without)

      # the dictionary is what ends the search
      steps <- qr_steps(m, mode)
      scope_envvars(RWS_MATRIX_ROWS = 0)
      whole <- qr_steps(m, mode)
      expect_gt(whole, 0)
      expect_lte(steps, most[[name]] * whole)
      scope_envvars("RWS_MATRIX_ROWS")
    }
  }
})

test_that("a way of rounding that is given up counts nothing against a replay", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # On arm64 a step is first taken to round once, and these round twice. Up
  # to the column of whole numbers only rare rows tell the two apart, and
  # their corrections would bring the replay over the dictionary.
  set.seed(145)
  group <- sample.int(8L, 3000L, TRUE, c(0.9, rep(0.0125, 7L)))
  x <- cbind(1, outer(group, 2:8, `==`) + 0)
  x[, 4L] <- sample.int(3L, 3000L, TRUE)
  x[1:8, ] <- diag(8L)
  m <- fixture_householder(x)
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_replay(m, mode)
    expect_true(has_replay(bytes$with))
    expect_true(has_feature(bytes$without, "matrix_rows"))
    expect_lt(length(bytes$with), length(bytes$without))
    expect_true(same_bits(rws_unserialize(bytes$with), m))
  }
})

test_that("a dictionary that lost to the blocks is still tried against a replay", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Balanced mode leaves blocks alone that take under two bits an element.
  # The start of these columns takes more, which is what it samples, and so
  # it measures the blocks only once it has the dictionary. That one takes
  # less than the replay, which takes less than the blocks.
  set.seed(1)
  group <- sample.int(8L, 8000L, TRUE)
  group[2049:8000] <- sort(group[2049:8000])
  x <- cbind(1, outer(group, 2:8, `==`) + 0)
  x[1:8, ] <- cbind(1, diag(8L)[, -1L])
  m <- fixture_householder(x)
  bytes <- with_and_without_replay(m, "balanced")
  expect_false(has_feature(bytes$without, "matrix_rows"))
  expect_true(has_feature(bytes$with, "matrix_rows"))
  expect_false(has_replay(bytes$with))
  expect_true(same_bits(rws_unserialize(bytes$with), m))
})

test_that("a QR matrix is replayed without R's interrupt flags", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  m <- fixture_qr()$weighted
  replayed <- rws_serialize(m, "compact")
  expect_true(has_replay(replayed))
  flags <- c("R_interrupts_pending", "R_interrupts_suspended", "UserBreak")
  .Call(rws:::r_rws_hide_internals, flags)
  on.exit(.Call(rws:::r_rws_restore_internals, flags), add = TRUE)
  expect_true(identical(rws_serialize(m, "compact"), replayed))
})

test_that("a replayed matrix is shared, referenced and remembered as any other", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  m <- fixture_qr()$weighted
  x <- list(m, m, m[], t(m), as.vector(m))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_replay(bytes))
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(written_bytes(x, "compact"), bytes)
  # the copy, the transpose and the vector are each a few bytes
  expect_lt(length(bytes), length(rws_serialize(m, "compact")) + 200L)

  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, x))
  expect_true(same_object(out[[1L]], out[[2L]]))
  expect_false(same_object(out[[1L]], out[[3L]]))

  # Only the whole matrix enters the histories, and not the columns of
  # its model matrix: it moves an earlier key to slot two.
  key <- fixture_keys(8192L)
  after <- list(key, m, key %% 100L)
  bytes <- rws_serialize(after, "compact")
  expect_true(has_replay(bytes))
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  remainder <- at[bytes[at] == as.raw(6)]
  expect_identical(bytes[remainder + 1L], as.raw(2))
  expect_true(same_bits(rws_unserialize(bytes), after))

  # attributes, and a class with them
  fit <- structure(list(qr = structure(m, dimnames = list(NULL, letters[1:5])), rank = 5L), class = "qr")
  expect_true(has_replay(rws_serialize(fit, "compact")))
  expect_true(same_bits(rws_unserialize(rws_serialize(fit, "compact")), fit))
})

# A stream of one double vector, written as a replayed matrix of five rows
# and two columns in one block that is stored as it is. Both columns have
# -1 on the diagonal, so that the last step of each multiplies by 1. The
# hash at its end is that of 'result'.
qr_stream <- function(flags = 0, kinds = c(1, 1), rows = 5, columns = 2, scalar = 1 + 2^-52,
                      scales = NULL, first = c(9, 9, 1 + 2^-52, 2, 4), second = c(9, 9, 2^-53, 0.5, -1),
                      first_corrections = as.raw(0), second_corrections = as.raw(0), tag = 13, feature = TRUE,
                      dictionaries = FALSE, shape = varints(c(rows, columns)), result = numeric()) {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "qr", value = feature)
  if (dictionaries)
    header <- set_features(header, "matrix_rows", "matrix_column")
  doubles <- function(x) writeBin(as.double(x), raw())
  marker <- as.raw(c(245, rep(255, 8), 1))
  data <- c(
    as.raw(tag), marker, shape, as.raw(c(flags, kinds)),
    doubles(c(-1, 0.5, 7, -1)), if (kinds[2L] == 1) doubles(scalar), scales,
    if (kinds[1L] == 1) c(doubles(first), first_corrections) else doubles(first[3:5]),
    if (kinds[2L] == 1) c(doubles(second), second_corrections) else doubles(second[3:5]),
    .Call(rws:::r_rws_qr_hash, result), as.raw(31)
  )

  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

# Reads the stream of these arguments, which has the hash of 'result'.
expect_replayed <- function(result, ...) {
  expect_true(same_bits(rws_unserialize(qr_stream(..., result = result)), result))
}

test_that("a reader runs the steps of a column as the stream says they were rounded", {
  skip_if_not(replays_qr())
  e <- 2^-52
  lower <- c(1 + e, 2, 4)
  apart <- e / 2 + (1 + e) * lower[1L]
  expect_identical(apart, 1 + 2 * e)
  rest <- c(0.5, -1) + (1 + e) * lower[2:3]

  # the product of the first row is rounded before it is added, or is not
  expect_replayed(c(-1, 0.5, lower, 7, -1, apart, rest), 0)
  expect_replayed(c(-1, 0.5, lower, 7, -1, 1 + 3 * e, rest), 1)

  # a column that is written as it is
  expect_replayed(c(-1, 0.5, lower, 7, -1, apart, rest), kinds = c(0, 1))
  expect_replayed(c(-1, 0.5, lower, 7, -1, e / 2, 0.5, -1), kinds = c(1, 0))
  expect_replayed(c(-1, 0.5, lower, 7, -1, e / 2, 0.5, -1), kinds = c(0, 0))

  # a correction is in place before the next column is computed from it
  doubles <- function(x) writeBin(as.double(x), raw())
  expect_replayed(
    c(-1, 0.5, 1 + e, 2.25, 4, 7, -1, apart, 0.5 + (1 + e) * 2.25, rest[2L]),
    first_corrections = c(as.raw(c(1, 1)), doubles(2.25))
  )
  expect_replayed(
    c(-1, 0.5, lower, 7, -1, -0.0, rest[1L], NA_real_),
    second_corrections = c(as.raw(c(2, 0)), doubles(-0.0), as.raw(2), doubles(NA_real_))
  )

  # each row is multiplied by its scale before the steps
  scale <- c(2, 0.5, 3)
  scaled <- c(-1, 0.5, lower * scale, 7, -1, c(e / 2, 0.5, -1) * scale + (1 + e) * (lower * scale))
  expect_replayed(scaled, 2, scales = c(as.raw(3), doubles(scale)))
  # raw columns have no scale
  expect_replayed(
    c(-1, 0.5, lower, 7, -1, e / 2, 0.5, -1),
    2,
    kinds = c(0, 0),
    scales = c(as.raw(3), doubles(scale))
  )
})

test_that("a matrix that the steps do not restore is refused", {
  skip_if_not(replays_qr())
  e <- 2^-52
  result <- c(-1, 0.5, 1 + e, 2, 4, 7, -1, 1 + 2 * e, 2.5 + 2 * e, 3 + 4 * e)
  expect_replayed(result, 0)

  # A reader whose steps round otherwise differs in one bit of one element.
  # The digest of the stream is right all the same, so the error does not
  # say that the input is corrupt, and its class does not either.
  expect_error(rws_unserialize(qr_stream(1, result = result)), "not restored as it was saved")
  refused <- tryCatch(rws_unserialize(qr_stream(1, result = result)), error = identity)
  expect_identical(class(refused), c("rws_error", "error", "condition"))
  expect_error(rws_unserialize(qr_stream(0, result = replace(result, 1L, 1))), "not restored as it was saved")
  signed <- qr_stream(0, second = c(9, 9, 2^-53, -(1 + e) * 2, -1), result = replace(result, 9L, -0.0))
  expect_error(rws_unserialize(signed), "not restored as it was saved")

  # the same of a file, whose digest comes only after it
  file <- tempfile()
  on.exit(unlink(file))
  writeBin(qr_stream(1, result = result), file)
  expect_error(rws_read(file), "not restored as it was saved")

  # a matrix that R computed, by the byte that ends its hash
  set.seed(42)
  x <- qr(cbind(1, sample.int(5L, 2000L, TRUE), sample.int(9L, 2000L, TRUE)))$qr
  attributes(x) <- NULL
  bytes <- rws_serialize(matrix(x, 2000L), "balanced")
  if (has_feature(bytes, "qr")) {
    at <- grepRaw(.Call(rws:::r_rws_qr_hash, x), bytes, fixed = TRUE)
    expect_length(at, 1L)
    bytes[at] <- xor(bytes[at], as.raw(1))
    expect_error(rws_unserialize(redigest(bytes)), "not restored as it was saved")
  }
})

# A stream of a matrix whose last column is replayed from the ones before,
# which are written as they are: 'lower' is those below the first rows, and
# 'start' what the last column is there before its steps and 'end' after.
qr_stream_last <- function(flags, lower, scalars, start, end) {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "qr", value = TRUE)
  doubles <- function(x) writeBin(as.double(x), raw())
  p <- ncol(lower) + 1L
  data <- c(
    as.raw(13), as.raw(c(245, rep(255, 8), 1)), varints(c(p + nrow(lower), p)),
    as.raw(c(flags, rep(0, p - 1L), 1)),
    doubles(diag(-1, p)), doubles(scalars), doubles(lower),
    doubles(c(rep(9, p), start)), as.raw(0),
    .Call(rws:::r_rws_qr_hash, as.vector(rbind(diag(-1, p), cbind(lower, end)))), as.raw(31)
  )
  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

test_that("a reader that takes four steps at a time rounds each as the stream says", {
  skip_if_not(replays_qr())
  e <- 2^-52
  # Row i has a step of its own, of 1 + e times 1 + e, that comes out
  # otherwise with two roundings; the others add zero. Enough rows for
  # vector instructions and a tail, and six steps for two after the four.
  alone <- diag(1 + e, 6L)[rep_len(1:6, 39L), ]
  # And steps that give 1 in this order only.
  order <- matrix(rep(c(2^53, 1, -2^53, 1, 2^-60, 0), each = 39L), 39L)

  check <- function() {
    for (fused in 0:1) {
      end <- rep(1 + (2 + fused) * e, 39L)
      out <- rws_unserialize(qr_stream_last(fused, alone, rep(1 + e, 6L), rep(e / 2, 39L), end))
      expect_identical(matrix(out, 46L)[-(1:7), 7L], end)
      end <- rep(1, 39L)
      out <- rws_unserialize(qr_stream_last(fused, order, rep(1, 6L), rep(0, 39L), end))
      expect_identical(matrix(out, 46L)[-(1:7), 7L], end)
    }
  }
  check()

  # one whose loops of four steps do not is left to take one at a time
  scope_fused_steps("four_otherwise")
  expect_true(replays_qr())
  check()
})

test_that("the shape, flags, columns and corrections of a replayed matrix are checked", {
  skip_if_not(replays_qr())
  doubles <- function(x) writeBin(as.double(x), raw())
  expect_error(rws_unserialize(qr_stream(feature = FALSE)), "invalid QR matrix")
  expect_error(rws_unserialize(qr_stream(tag = 12)), "invalid QR matrix")
  expect_error(rws_unserialize(qr_stream(rows = 2)), "invalid QR matrix dimensions")
  expect_error(rws_unserialize(qr_stream(rows = 1)), "invalid QR matrix dimensions")
  expect_error(rws_unserialize(qr_stream(columns = 0)), "invalid QR matrix dimensions")
  expect_error(rws_unserialize(qr_stream(rows = 300, columns = 257)), "invalid QR matrix dimensions")

  # 2^52 rows of two columns: more elements than a vector holds
  long <- as.raw(c(rep(0x80, 7), 0x08, 2))
  expect_error(rws_unserialize(qr_stream(shape = long)), "invalid QR matrix dimensions")
  expect_error(rws_unserialize(qr_stream(4)), "invalid QR matrix flags")
  expect_error(rws_unserialize(qr_stream(128)), "invalid QR matrix flags")
  expect_error(rws_unserialize(qr_stream(kinds = c(2, 1))), "invalid QR matrix column")
  expect_error(rws_unserialize(qr_stream(kinds = c(1, 255))), "invalid QR matrix column")

  # more corrections than rows, a row past the end, and a row twice
  expect_error(rws_unserialize(qr_stream(first_corrections = as.raw(4))), "invalid QR matrix corrections")
  past <- c(as.raw(c(1, 3)), doubles(1))
  expect_error(rws_unserialize(qr_stream(first_corrections = past)), "invalid QR matrix correction")
  beyond <- c(as.raw(c(2, 1)), doubles(1), as.raw(2), doubles(1))
  expect_error(rws_unserialize(qr_stream(second_corrections = beyond)), "invalid QR matrix correction")
  twice <- c(as.raw(c(2, 1)), doubles(1), as.raw(0), doubles(1))
  expect_error(rws_unserialize(qr_stream(second_corrections = twice)), "invalid QR matrix correction")

  # scales for another number of rows, with and without a dictionary
  expect_error(rws_unserialize(qr_stream(2, scales = c(as.raw(2), doubles(1:2)))), "invalid QR matrix scales")
  expect_error(rws_unserialize(qr_stream(2, scales = c(as.raw(4), doubles(1:4)))), "invalid QR matrix scales")
  dictionary <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(3, 1, 1)))
  expect_error(rws_unserialize(qr_stream(2, scales = dictionary)), "invalid QR matrix scales")

  # A dictionary that is a valid one, in a stream that says it has them,
  # but not of one column of the 2,048 rows below the first two: of two
  # such columns, and of as many elements in two columns. The stream ends
  # there.
  marker <- as.raw(c(254, rep(255, 8), 1))
  for (shape in list(c(2048, 2, 1), c(1024, 2, 1))) {
    scales <- c(marker, varints(shape))
    expect_error(
      rws_unserialize(qr_stream(2, rows = 2050, scales = scales, dictionaries = TRUE)),
      "invalid QR matrix scales"
    )
    expect_error(rws_unserialize(qr_stream(2, rows = 2050, scales = scales)), "invalid QR matrix scales")
  }

  # A stream that ends before the hash of the matrix, after part of the hash,
  # and inside the last column, with that column's count of corrections and
  # its last element gone.
  whole <- without_digest(qr_stream())
  at <- length(file_header(whole)) + 1L
  for (missing in c(9L, 5L, 18L)) {
    short <- whole[seq_len(length(whole) - missing)]
    short[at] <- as.raw(as.integer(short[at]) - missing)
    expect_error(rws_unserialize(with_digest(short)), "unexpected end")
  }
})

# 'n' doubles of random signs and mantissas, times powers of two from
# 'exponents'.
doubles_at <- function(n, exponents) {
  mantissa <- 1 + (runif(n) + runif(n) * 2^-32) %% 1
  sample(c(-1, 1), n, TRUE) * mantissa * 2^sample(exponents, n, TRUE)
}

# fma() of each element, as the fused steps compute it.
fused_fma <- function(x, y, z) .Call(rws:::r_rws_qr_fma, x, y, z)

test_that("a processor without FMA instructions computes fused steps exactly", {
  skip_if_not(packs_decimals())
  set.seed(554)
  n <- 20000L
  bits <- function(n) readBin(as.raw(sample.int(256L, 8L * n, TRUE) - 1L), "double", n)
  near <- function(n) doubles_at(n, -40:40)
  x <- c(bits(n), near(n), near(n), doubles_at(n, -600:-500), doubles_at(n, -540:-500), near(n))
  y <- c(bits(n), near(n), near(n), doubles_at(n, -600:-500), doubles_at(n, -540:-530), near(n))
  z <- c(
    bits(n), near(n),
    # products less what rounding left out of them, a few ulps either way
    -(x * y)[2L * n + seq_len(n)] * (1 + sample(-4:4, n, TRUE) * 2^-52),
    # products that round to zero, of either sign, and zeros of either sign
    sample(c(-0, 0), n, TRUE),
    # results below the least normal double
    doubles_at(n, -1074:-1030),
    # half an ulp of the product, which only an exact product rounds right
    sign(x * y)[5L * n + seq_len(n)] * 2^(floor(log2(abs(x * y)))[5L * n + seq_len(n)] - 53)
  )
  # what model matrices and the scalars of their steps are like
  x <- c(x, round(runif(n, -100, 100), 2))
  y <- c(y, sample(-1000:1000, n, TRUE) / 7)
  z <- c(z, runif(n, -1e4, 1e4))
  # this machine's own, where they are exact, to compare with. Valgrind
  # computes FMA instructions in software, and where x * y is less than
  # half the least subnormal, as x * y + z, rounded twice: +0 for -0.
  native <- if (qr_roundings()[["once"]] && !under_valgrind()) fused_fma(x, y, z)

  scope_fused_steps("without_fma")
  expect_identical(qr_roundings(), c(twice = TRUE, once = TRUE))

  # Each comes out otherwise with two roundings: a tie, one that cancels,
  # one past the largest double, one below the least, and a product that
  # rounds to -0.
  expect_identical(fused_fma(1 + 2^-52, 1 + 2^-52, 2^-53), 1 + 3 * 2^-52)
  expect_identical(fused_fma(1 + 2^-27, 1 - 2^-27, -1), -2^-54)
  expect_identical(fused_fma(.Machine$double.xmax, 2, -.Machine$double.xmax), .Machine$double.xmax)
  expect_true(same_bits(fused_fma(2^-537, 3 * 2^-538, -2^-1074), 0))
  expect_true(same_bits(fused_fma(-2^-600, 2^-600, 0), -0))

  # under valgrind too, for memcheck to go through each branch
  without <- fused_fma(x, y, z)
  if (!is.null(native)) {
    nan <- is.nan(native)
    expect_identical(is.nan(without), nan)
    expect_true(same_bits(without[!nan], native[!nan]))
  }

  # an fma() that rounds twice is passed over for the same steps
  scope_fused_steps("rounds_twice")
  expect_identical(qr_roundings(), c(twice = TRUE, once = TRUE))
  expect_true(same_bits(fused_fma(x, y, z), without))
})

test_that("every replay is written and read without an fma() that rounds once", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  plain <- fixture_qr()$plain
  set.seed(554)
  n <- 5000L
  k <- sample.int(1000L, n, TRUE)
  native <- qr(cbind(1, k %% 2L, k %% 7L, round(runif(n, 0, 50), 2)))$qr
  x <- list(plain, native)
  # what this machine writes, where it replays every matrix
  expected <- if (replays_qr()) rws_serialize(x, "compact")

  e <- 2^-52
  lower <- c(1 + e, 2, 4)
  rest <- c(0.5, -1) + (1 + e) * lower[2:3]
  for (machine in c("without_fma", "rounds_twice")) {
    scope_fused_steps(machine)
    expect_replayed(c(-1, 0.5, lower, 7, -1, 1 + 2 * e, rest), 0)
    expect_replayed(c(-1, 0.5, lower, 7, -1, 1 + 3 * e, rest), 1)

    bytes <- rws_serialize(x, "compact")
    expect_true(has_replay(bytes))
    expect_true(same_bits(rws_unserialize(bytes), x))
    if (!is.null(expected))
      expect_identical(bytes, expected)
  }
})

test_that("a machine that has no steps that round once replays only steps that round twice", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  e <- 2^-52
  lower <- c(1 + e, 2, 4)
  rest <- c(0.5, -1) + (1 + e) * lower[2:3]

  # steps that round twice, in R's arithmetic, and those of qr(), which
  # R's own BLAS fuses on arm64
  plain <- fixture_qr()$plain
  set.seed(554)
  n <- 5000L
  k <- sample.int(1000L, n, TRUE)
  native <- qr(cbind(1, k %% 2L, k %% 7L, round(runif(n, 0, 50), 2)))$qr

  scope_fused_steps("never_once")
  expect_identical(qr_roundings(), c(twice = TRUE, once = FALSE))
  expect_false(replays_qr())

  # A stream says which way its steps round, and only that loop is needed.
  expect_replayed(c(-1, 0.5, lower, 7, -1, 1 + 2 * e, rest), 0)
  expect_error(rws_unserialize(qr_stream(1)), "numbers in a form that cannot be read exactly")

  # The writer never replays fused steps here: a reader that has steps that
  # round once would compute other bits from them than this writer did.
  bytes <- rws_serialize(plain, "compact")
  expect_identical(replay_flags(bytes, nrow(plain), ncol(plain)), 0L)
  expect_true(same_bits(rws_unserialize(bytes), plain))
  bytes <- rws_serialize(native, "compact")
  expect_true(all(replay_flags(bytes, n, 4L) == 0L))
  expect_true(same_bits(rws_unserialize(bytes), native))
  .Call(rws:::r_rws_qr_test_machine, 0L)
  expect_true(same_bits(rws_unserialize(bytes), native))
})

test_that("a replayed matrix requires exact arithmetic", {
  skip_if(any(qr_roundings()))
  expect_error(rws_unserialize(qr_stream()), "numbers in a form that cannot be read exactly")
  m <- fixture_qr()$plain
  expect_false(has_replay(rws_serialize(m, "compact")))
  expect_true(same_bits(rws_unserialize(rws_serialize(m, "compact")), m))
})

# ---- experimental mode: the first rows and the scalars left to a reader ----

# The reflection that the first of two columns of five rows leaves, 'x'
# being the model matrix.
tops_reflection <- function(x, diagonal) {
  c(1 + x[1L, 1L] * (1 / -diagonal[1L]), x[-1L, 1L] * (1 / -diagonal[1L]))
}

# The scalar of its step on the second column, from the dot product: of
# products that are rounded before they are added, unless 'fused'.
tops_scalar <- function(x, diagonal, fused = FALSE) {
  reflection <- tops_reflection(x, diagonal)
  sum <- 0
  for (i in 1:5)
    sum <- if (fused) fused_fma(reflection[i], x[i, 2L], sum) else sum + reflection[i] * x[i, 2L]
  -sum / reflection[1L]
}

# What a reader makes of the two columns where they bring their own first
# rows, with steps rounded twice unless 'fused'. The scalar is from the
# dot product unless it is given.
tops_result <- function(x, diagonal, scalar = tops_scalar(x, diagonal, fused), fused = FALSE) {
  reflection <- tops_reflection(x, diagonal)
  second <- if (fused) fused_fma(rep(scalar, 5L), reflection, x[, 2L]) else x[, 2L] + scalar * reflection
  c(diagonal[1L], reflection[-1L], second[1L], diagonal[2L], second[3:5] * (1 / -diagonal[2L]))
}

# The stream of such a matrix: for each column what follows its marker.
# With 'raw', the five rows of the first column as they are in the QR
# matrix, that column is not replayed: its rows below the first two are
# there, and then those two.
qr_tops_stream <- function(x, markers, after, result, flags = 0x10, byte_model = TRUE, raw = NULL) {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "qr")
  header <- set_features(header, "byte_model", value = byte_model)
  doubles <- function(x) writeBin(as.double(x), raw())
  first <- if (is.null(raw))
    c(doubles(x[, 1L]), as.raw(markers[1L]), doubles(after[[1L]]), as.raw(0))
  else
    c(doubles(raw[3:5]), doubles(raw[1:2]))
  data <- c(
    as.raw(13), as.raw(c(245, rep(255, 8), 1)), varints(c(5, 2)), as.raw(c(flags, is.null(raw), 1)),
    first,
    doubles(x[, 2L]), as.raw(markers[2L]), doubles(after[[2L]]), as.raw(0),
    .Call(rws:::r_rws_qr_hash, result), as.raw(31)
  )

  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

test_that("a reader works out the first rows of a column, and its scalars, where the stream says so", {
  skip_if_not(replays_qr())
  x <- cbind(c(3, 4, 12, 0.5, -7), c(0.1, 2, -3.5, 11, 0.7))
  diagonal <- c(-14.75, 9.125)
  scalar <- -0.3 - 2^-40

  # only the diagonal, with the scalar given and then computed
  result <- tops_result(x, diagonal, scalar)
  stream <- qr_tops_stream(x, c(1, 1), list(diagonal[1L], c(diagonal[2L], scalar)), result)
  expect_true(same_bits(rws_unserialize(stream), result))
  result <- tops_result(x, diagonal)
  stream <- qr_tops_stream(x, c(1, 2), list(diagonal[1L], diagonal[2L]), result)
  expect_true(same_bits(rws_unserialize(stream), result))
  expect_false(same_bits(result, tops_result(x, diagonal, scalar)))

  # first rows that are given, which those of a later column then are too
  tops <- list(c(-14.75, 0.25), c(6, 9.125))
  below <- x[3:5, 1L] * (1 / 14.75)
  result <- c(tops[[1L]], below, tops[[2L]], (x[3:5, 2L] + scalar * below) * (1 / -9.125))
  stream <- qr_tops_stream(x, c(0, 0), list(tops[[1L]], c(tops[[2L]], scalar)), result)
  expect_true(same_bits(rws_unserialize(stream), result))
  for (marker in 1:2) {
    after <- list(tops[[1L]], c(diagonal[2L], if (marker == 1) scalar))
    expect_error(rws_unserialize(qr_tops_stream(x, c(0, marker), after, result)), "invalid QR matrix column")
  }

  # a first column that is not replayed has its first rows with it, and
  # the one after it has to bring its own
  whole <- c(-14.75, 0.25, 0.8, -0.2, 0.3)
  result <- c(whole, tops[[2L]], (x[3:5, 2L] + scalar * whole[3:5]) * (1 / -9.125))
  stream <- qr_tops_stream(x, c(NA, 0), list(NULL, c(tops[[2L]], scalar)), result, raw = whole)
  expect_true(same_bits(rws_unserialize(stream), result))
  for (marker in 1:2) {
    after <- list(NULL, c(diagonal[2L], if (marker == 1) scalar))
    stream <- qr_tops_stream(x, c(NA, marker), after, result, raw = whole)
    expect_error(rws_unserialize(stream), "invalid QR matrix column")
  }

  # a marker that there is none of, a file that does not say it has
  # them, and scales, which leave the first rows unknown
  result <- tops_result(x, diagonal)
  after <- list(diagonal[1L], diagonal[2L])
  expect_error(rws_unserialize(qr_tops_stream(x, c(1, 3), after, result)), "invalid QR matrix column")
  expect_error(
    rws_unserialize(qr_tops_stream(x, c(1, 2), after, result, byte_model = FALSE)),
    "invalid QR matrix flags"
  )
  expect_error(rws_unserialize(qr_tops_stream(x, c(1, 2), after, result, flags = 0x12)), "invalid QR matrix flags")

  # what the steps do not restore is refused
  wrong <- replace(result, 6L, result[6L] + 2^-40)
  expect_error(rws_unserialize(qr_tops_stream(x, c(1, 2), after, wrong)), "not restored as it was saved")
})

test_that("a reader takes the scalars of fused steps from a fused dot product", {
  skip_if_not(replays_qr())
  # a second column whose products with the reflection are not exact
  x <- cbind(c(3, 4, 12, 0.5, -7), c(0.1, 0.2, -3.3, 11.7, 0.7))
  diagonal <- c(-14.75, 9.125)
  after <- list(diagonal[1L], diagonal[2L])

  # with the instruction of this processor, if it has one, and without
  for (soft in c(FALSE, TRUE)) {
    if (soft)
      scope_fused_steps("without_fma")
    result <- tops_result(x, diagonal, fused = TRUE)
    stream <- qr_tops_stream(x, c(1, 2), after, result, flags = 0x11)
    expect_true(same_bits(rws_unserialize(stream), result))

    # a sum of rounded products is another scalar, and makes other rows
    separate <- tops_result(x, diagonal, tops_scalar(x, diagonal), fused = TRUE)
    expect_false(same_bits(result, separate))
    stream <- qr_tops_stream(x, c(1, 2), after, separate, flags = 0x11)
    expect_error(rws_unserialize(stream), "not restored as it was saved")
  }
})

test_that("experimental mode leaves the first rows and the scalars of a replayed matrix to the reader", {
  skip_if_not(replays_qr())
  scope_envvars(c(compression_switches, "RWS_TABLES", "RWS_BYTE_MODEL", "RWS_UNCOMPILED"), RWS_TABLES = "0")
  set.seed(709)
  n <- 6000L
  d <- data.frame(
    group = factor(sample(letters[1:5], n, TRUE)),
    count = sample.int(40L, n, TRUE),
    price = round(runif(n, 1, 90), 2),
    weight = sample(c(0.5, 1, 2, 3.25), n, TRUE)
  )
  d$twice <- 2 * d$count
  d$y <- 2 + d$count / 7 + d$price * 0.3 + rnorm(n)
  d$late <- as.integer(d$y + rnorm(n) > 20)

  # a matrix of p columns says p diagonals in place of p * p elements, and
  # where the BLAS is R's own, none of its p * (p - 1) / 2 scalars
  for (formula in list(y ~ group + count + price, y ~ 0 + count + price + group, y ~ group * count + price)) {
    qr <- lm(formula, d)$qr
    p <- ncol(qr$qr)
    bytes <- rws_serialize(qr, "experimental")
    expect_true(same_bits(rws_unserialize(bytes), qr))
    saved <- length(rws_serialize(qr, "compact")) - length(bytes)
    if (own_blas())
      expect_gt(saved, 8 * (p * (p - 1) + p * (p - 1) / 2) * 0.9)
  }

  # matrices that say their first rows: with scales, of less than full
  # rank, and of a column that is no model matrix's
  odd <- qr(cbind(1, d$count, d$price, rnorm(n)))
  fits <- list(
    lm(y ~ group + count + price, d, weights = weight)$qr,
    glm(late ~ group + count + price, binomial, d)$qr,
    lm(y ~ count + twice + price + group, d)$qr,
    odd
  )
  for (qr in fits)
    expect_true(same_bits(rws_unserialize(rws_serialize(qr, "experimental")), qr))

  # under another BLAS the first rows still follow from the scalars
  moved <- lm(y ~ group + count + price, d)$qr
  moved$qr <- off_above(moved$qr)
  expect_true(same_bits(rws_unserialize(rws_serialize(moved, "experimental")), moved))
})
