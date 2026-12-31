# A literal whose blocks were all measured for a layout that then lost is
# written as those blocks: see rws_measured. The bytes must be those of a
# writer that makes every block again.

# How many bytes of the vectors of 'x' are written as measured blocks, once
# the bytes are checked against those of a writer that measures and forgets.
# At most 'limit' bytes of blocks are kept for a vector, or as many as ever
# if it is 0.
replayed_size <- function(x, compress, limit = 0) {
  replayed <- .Call(rws:::r_rws_replayed, x, compress, limit)
  again <- .Call(rws:::r_rws_replayed, x, compress, 1)
  expect_identical(again[[2L]], 0)
  # not expect_identical(), which would print megabytes of bytes that differ
  expect_true(identical(replayed[[1L]], again[[1L]]))
  # and as many bytes count as written
  expect_identical(replayed[[3L]], again[[3L]])
  expect_true(identical(replayed[[1L]], rws_serialize(x, compress = compress)))
  expect_identical(rws_unserialize(replayed[[1L]]), x)
  replayed[[2L]]
}

# The same for wide matrices, row dictionaries and the present values of
# masked columns, which are written in parts: see rws_measured_parts. Also
# the bytes written, how many of the vectors of 'x' were written as measured
# blocks, and the most bytes of the blocks of parts that were kept at a time.
replayed_rows <- function(x, compress, limit = 0) {
  replayed <- .Call(rws:::r_rws_replayed, x, compress, limit)
  again <- .Call(rws:::r_rws_replayed, x, compress, 1)
  expect_identical(again[[6L]], 0)
  expect_true(identical(replayed[[1L]], again[[1L]]))
  expect_identical(replayed[[3L]], again[[3L]])
  expect_true(identical(replayed[[1L]], rws_serialize(x, compress = compress)))
  expect_identical(rws_unserialize(replayed[[1L]]), x)
  list(bytes = replayed[[1L]], size = replayed[[6L]], literal = replayed[[2L]], most = replayed[[7L]])
}

replayed_rows_size <- function(x, compress, limit = 0) {
  replayed_rows(x, compress, limit)$size
}

# The same for the distinct values of coded vectors: see rws_keep_blocks().
replayed_values_size <- function(x, limit = 0) {
  replayed <- .Call(rws:::r_rws_replayed, x, "compact", limit)
  again <- .Call(rws:::r_rws_replayed, x, "compact", 1)
  expect_identical(again[[8L]], 0)
  expect_true(identical(replayed[[1L]], again[[1L]]))
  expect_identical(replayed[[3L]], again[[3L]])
  expect_true(identical(replayed[[1L]], rws_serialize(x, compress = "compact")))
  expect_identical(rws_unserialize(replayed[[1L]]), x)
  replayed[[8L]]
}

# A matrix whose rows are each mostly one value, which the columns
# interleave: the rows win, and are measured to the last to find that out.
constant_rows <- function(rows, columns) {
  x <- matrix(round(rnorm(rows, 100, 30), 2), rows, columns)
  other <- sample.int(length(x), length(x) / 10L)
  x[other] <- x[other] + round(rexp(length(other)), 3)
  x
}

# The same in integers, with four rows in the middle that nothing makes
# smaller: they are stored as they are, without a filter.
stored_rows <- function(rows, columns) {
  x <- matrix(as.integer(100 * constant_rows(rows, columns)), rows, columns)
  half <- rows %/% 2L
  rbind(x[seq_len(half), ], matrix(random_integers(4L * columns), 4L, columns), x[-seq_len(half), ])
}

test_that("columns that lose a context trial are written as their measured blocks", {
  # a dictionary of the 3,000 doubles would take less than their blocks
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(1)
  n <- 100000L
  x <- data.frame(
    group = sample.int(50L, n, TRUE),
    integer = sample.int(2000L, n, TRUE),
    double = as.numeric(sample.int(3000L, n, TRUE))
  )
  expect_identical(replayed_size(x, "compact"), 16 * n)
  expect_identical(replayed_size(x, "fast"), 0)
  expect_identical(replayed_size(x, "balanced"), 0)

  # Doubles of 12 bits and integers of 11 take more than the limit partway
  # through, and the integers of 6 bits after them do not.
  x <- x[c("double", "integer", "group")]
  expect_identical(replayed_size(x, "compact"), 16 * n)
  expect_identical(replayed_size(x, "compact", limit = 1e5), 4 * n)
})

test_that("a column that takes more than its sample says is measured to its end", {
  # The blocks are measured no further than the sample says they have to be,
  # and the column then turns out not to follow the one before it.
  scope_envvars(compression_switches)
  set.seed(1)
  n <- 4L * 65536L
  group <- sample.int(50L, n, TRUE)
  rows <- sampled_rows(n)
  value <- sample.int(2000L, n, TRUE)
  value[rows] <- 7L * group[rows]
  for (x in list(data.frame(group, value), data.frame(group, value = as.numeric(value)))) {
    width <- if (is.integer(x$value)) 4 else 8
    expect_identical(replayed_size(x, "compact"), (4 + width) * n)
    expect_false(has_feature(rws_serialize(x, "compact"), "contexts"))
  }

  # Half of the other rows follow it: that takes more than the blocks measured
  # at first, and less than all of them.
  follows <- sample(c(TRUE, FALSE), n, TRUE)
  follows[rows] <- TRUE
  x <- data.frame(group, value = ifelse(follows, 7L * group, value))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "contexts"))
  expect_identical(rws_unserialize(bytes), x)

  # the indices of a dictionary are measured the same way
  label <- paste0("label", value)
  x <- data.frame(group, label, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "contexts"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_DIGITS = 0) # which would write the labels as numbers
  x$label <- paste0("label", ifelse(follows, 7L * group, value))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "contexts"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.unsetenv("RWS_DIGITS")

  # one that does follow it is coded, however little of it was measured
  x <- data.frame(group, value = 7L * group, label = paste0("label", group), stringsAsFactors = FALSE)
  x$value[sample.int(n, n / 20L)] <- 1L
  x$label[sample.int(n, n / 20L)] <- "other"
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "contexts"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_CONTEXTS = 0)
  expect_lt(length(bytes), 0.8 * length(rws_serialize(x, "compact")))
})

test_that("no block of a column is measured twice, and few of one that codes well", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(1)
  n <- 8L * 65536L
  group <- sample.int(50L, n, TRUE)
  value <- sample.int(2000L, n, TRUE)
  misleading <- value
  misleading[sampled_rows(n)] <- 7L * group[sampled_rows(n)]

  # Each column has eight blocks, or as many of a dictionary's indices. The
  # others measured are one of a column's distinct numbers and, if it is
  # coded, the first of its coded bytes. That is only the misleading column,
  # whose sample chooses a context. With none, a count of the numbers tells
  # that coding them cannot win.
  measured <- function(x) {
    compact_trials(data.frame(group, x, stringsAsFactors = FALSE))[["measured_blocks"]]
  }
  labels <- function(x) paste0("label", x)
  expect_identical(measured(value), 9 + 9)
  expect_identical(measured(labels(value)), 9 + 8)
  expect_identical(measured(misleading), 9 + 10)
  expect_identical(measured(labels(misleading)), 9 + 9)
  expect_lt(measured(7L * group), 9 + 5)
  expect_lt(measured(labels(group)), 9 + 5)
})

test_that("balanced mode measures the blocks of a column in steps, and each of them once", {
  scope_envvars(compression_switches)
  set.seed(1)
  n <- 150000L
  # An index into this many values takes what the blocks do, and the values
  # come on top. The blocks were measured to the end by then.
  loses <- sample.int(1e5L, n, TRUE) + 0
  for (x in list(loses, list(loses, rev(loses)), data.frame(loses, other = rnorm(n)))) {
    expect_gt(numbered_rows(x), 0)
    expect_false(has_feature(rws_serialize(x), "matrix_rows"))
  }
  expect_identical(replayed_size(loses, "balanced"), 8 * n)
  expect_identical(replayed_size(list(loses, rev(loses)), "balanced"), 2 * 8 * n)
  # with no more kept than this, every block is made again
  expect_identical(replayed_size(loses, "balanced", limit = 1e4), 0)

  # Five blocks of values, the first of them before the sort, three of the
  # index and three of the dictionary.
  measured <- function(x) .Call(rws:::r_rws_diagnostics, x)[["blocks_measured"]]
  expect_identical(ceiling(c(8 * n, 4 * n, 8 * length(unique(loses))) / 2^18), c(5, 3, 3))
  expect_identical(measured(loses), 5 + 3 + 3)
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  before <- rws_serialize(loses)
  Sys.unsetenv("RWS_MATRIX_ROWS")
  expect_true(identical(rws_serialize(loses), before))

  # The second block of these packs as the first did, though it would not on
  # its own. It is measured after the first was, and after the sort.
  Sys.setenv(RWS_PREDICT = 0)
  block <- 65536L
  follows <- c(sample.int(16L, block, TRUE), sample.int(13L, block, TRUE), sample.int(1e5L, 4L * block, TRUE))
  expect_identical(payload_blocks(follows[seq_len(block) + block])$filter, "shuffle")
  expect_identical(numbered_rows(follows), as.numeric(length(follows)))
  bytes <- rws_serialize(follows)
  expect_identical(payload_blocks(follows)$filter[1:2], c("pack", "pack"))
  expect_identical(replayed_size(follows, "balanced"), 4 * length(follows))
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  expect_true(identical(rws_serialize(follows), bytes))
})

test_that("many measured blocks are written as they were measured", {
  scope_envvars(compression_switches)
  set.seed(1)
  # a matrix of few bits whose rows repeat, so that balanced mode measures it
  pool <- matrix(sample(0:1, 32L * 4096L, TRUE), ncol = 32L)
  x <- pool[sample.int(4096L, 6 * 2^15, TRUE), ]
  expect_identical(replayed_size(x, "balanced"), 24 * 2^20)
})

test_that("measured blocks do to the text around them what blocks made again do", {
  scope_envvars(compression_switches)
  set.seed(9)
  hex <- function(n) paste(sprintf("%02x", as.integer(random_raw(n))), collapse = "")
  a <- hex(30000)
  b <- hex(30000)
  between <- function(x) list(a, substr(b, 1, 12000), x, substr(b, 1, 14000), paste0(b, b))

  # Text after blocks with filters can refer to the text before them, but
  # not past a block without one, here among the halves of a split block:
  # see pass_prefix_run().
  packed <- matrix(as.numeric(sample.int(3000L, 65536L, TRUE)), ncol = 2L)
  split <- c(as.numeric(sample.int(20000L, 16384L, TRUE)), random_doubles(16384L))
  expect_identical(replayed_size(between(packed), "compact"), 2^19)
  expect_true(passes_filter(rws_serialize(between(packed), "compact")))
  expect_identical(replayed_size(between(split), "compact"), 2^18)
  expect_false(passes_filter(rws_serialize(between(split), "compact")))

  # The rows of a wide matrix are one such run of blocks: a row without a
  # filter ends the text before it, whichever rows follow.
  filtered <- matrix(as.integer(100 * constant_rows(48L, 8192L)), 48L)
  stored <- stored_rows(48L, 8192L)
  expect_identical(replayed_rows_size(between(filtered), "compact"), 4 * length(filtered))
  expect_true(passes_filter(rws_serialize(between(filtered), "compact")))
  expect_identical(replayed_rows_size(between(stored), "compact"), 4 * length(stored))
  expect_false(passes_filter(rws_serialize(between(stored), "compact")))
})

test_that("measured blocks keep their predictors, constants and features", {
  scope_envvars(compression_switches)
  set.seed(2)
  n <- 100000L
  a <- round(rnorm(n), 2)
  b <- round(rnorm(n), 2)
  # the sum is derived from the others, which are not measured in full, and
  # its last block is short
  expect_identical(replayed_size(data.frame(a = a, b = b), "compact"), 0)
  expect_identical(replayed_size(data.frame(a = a, b = b, sum = a + b), "compact"), 8 * n)

  constant <- data.frame(
    group = sample.int(50L, n, TRUE),
    x = c(rep(7L, 65536L), sample.int(3000L, n - 65536L, TRUE))
  )
  expect_identical(replayed_size(constant, "compact"), 8 * n)

  m <- matrix(rnorm(40000), 4000)
  terms <- cbind(1, a, b)[1:5000, ]
  for (mode in c("balanced", "compact")) {
    # The matrix that qr() leaves is written from the terms instead. Balanced
    # mode measures no terms whose rows do not repeat.
    measured <- if (mode == "compact") 8 * length(terms) else 0
    expect_identical(replayed_size(list(m, scale(m)), mode), 0)
    expect_identical(replayed_size(list(terms, qr(terms)), mode), measured)
  }
})

test_that("measured blocks borrow what they leave as it is", {
  scope_envvars(compression_switches)
  set.seed(91)
  # repeats for a dictionary to be tried. Half of the one block packs, and a split leaves the other half alone
  x <- c(as.numeric(sample.int(20000L, 16384L, TRUE)), random_doubles(16384L))
  for (mode in c("balanced", "compact")) {
    expect_identical(replayed_size(x, mode), 2^18)
    expect_identical(borrowed_size(x, mode), 2^17)
  }

  # a file takes the same bytes, without borrowing
  expect_serialized_as_written(x, compress = TRUE)

  # The second of these two blocks is left alone as a whole. The limit has
  # room for the first as it is written, and not for a copy of the second.
  x <- cbind(as.numeric(sample.int(3000L, 32768L, TRUE)), random_doubles(32768L))
  for (mode in c("balanced", "compact")) {
    expect_identical(replayed_size(x, mode, limit = 2^17), 2^19)
    expect_identical(borrowed_size(x, mode), 2^18)
  }
})

test_that("copies of a column written as its measured blocks can share a block", {
  # With these on, a copy of such a column needs no block to share.
  scope_envvars(compression_switches)
  scope_envvars(RWS_DERIVED = "0", RWS_LINEAR = "0")
  set.seed(1)
  x <- sample.int(200L, 2000L, TRUE)
  # The group takes next to nothing, which must not pass for the size of 'x'.
  table <- data.frame(group = rep(1:5, each = 400L), x = x)
  repeated <- c(list(table), lapply(1:100, function(i) x[seq_along(x)]))
  expect_identical(replayed_size(repeated, "compact"), 2 * 4 * length(x))

  size <- length(rws_serialize(repeated, "compact"))
  scope_envvars(RWS_DEDUP_PAYLOADS = "0")
  expect_lt(size, length(rws_serialize(repeated, "compact")) / 2)
})

test_that("a masked column is written as the blocks that measuring it made", {
  # Contexts take the logicals in about as many bytes as a mask leaves.
  scope_envvars(compression_switches, RWS_CONTEXTS = 0)
  set.seed(826)
  n <- 100000L
  missing <- runif(n) < 0.2
  present <- sum(!missing)
  # more than a block of doubles, less than one of logicals, and
  # integers that are stored as they are, whose bytes stay in no buffer
  x <- list(
    replace(rnorm(n), missing, NA),
    replace(rnorm(n), missing, NA),
    replace(sample(c(TRUE, FALSE), n, TRUE), missing, NA),
    replace(random_integers(n), missing, NA)
  )
  written <- replayed_rows(x, "compact")
  expect_true(has_feature(written$bytes, "missing_masks"))
  expect_identical(written$size, 16 * present)
  expect_identical(written_bytes(x, "compact"), written$bytes)

  # A trial that loses leaves the literal's own blocks to be written.
  n <- 65536L
  missing <- missing[seq_len(n)]
  # all present in the sample of the prediction that wins
  missing[seq.int(1L, n, by = 1024L)] <- FALSE
  source <- replace(sample.int(50000L, n, TRUE), missing, NA)
  remainder <- source %% 100L
  at <- sample.int(n, n / 20)
  remainder[at] <- ifelse(missing[at], NA, sample.int(50000L, length(at)))
  x <- list(source, remainder)
  written <- replayed_rows(x, "compact")
  expect_false(has_feature(written$bytes, "missing_masks"))
  expect_identical(written$size, 0)
  expect_identical(written$literal, 8 * n)
  expect_gt(written$most, 0)

  # Those of over 1 MiB of present values are made again, and take no memory.
  for (present in 131072 + 0:1) {
    gaps <- sample.int(3 * n, 3 * n - present)
    x <- replicate(2, replace(rnorm(3 * n), gaps, NA), simplify = FALSE)
    written <- replayed_rows(x, "compact")
    expect_true(has_feature(written$bytes, "missing_masks"))
    expect_identical(written$size, if (present == 131072) 2^20 else 0)
    expect_identical(written$most > 0, present == 131072)
  }
})

test_that("a wide matrix is written as the blocks that measuring its rows made", {
  scope_envvars(compression_switches)
  set.seed(1)
  rows <- 48L
  columns <- 8192L

  whole <- function(x) matrix(as.integer(100 * x), rows, columns)
  x <- constant_rows(rows, columns)
  y <- constant_rows(rows, columns)
  cases <- list(list(x = x, y = y, width = 8), list(x = whole(x), y = whole(y), width = 4))
  for (case in cases) {
    expect_true(has_feature(rws_serialize(case$x, "compact"), "wide"))
    expect_identical(replayed_rows_size(case$x, "compact"), case$width * length(case$x))
    # only compact mode tries the layout
    expect_identical(replayed_rows_size(case$x, "balanced"), 0)
    expect_identical(replayed_rows_size(case$x, "fast"), 0)
    # blocks that take more than is kept are made again
    expect_identical(replayed_rows_size(case$x, "compact", limit = 1e4), 0)
    # among other vectors, and one matrix after another
    expect_identical(
      replayed_rows_size(list(1:10, case$x, runif(1e4), case$y), "compact"),
      2 * case$width * length(case$x)
    )
  }

  # Rows that nothing makes smaller are stored as they are, and have their
  # bytes in the buffer the row was gathered into, which the next row takes.
  z <- stored_rows(rows, columns)
  expect_true(has_feature(rws_serialize(z, "compact"), "wide"))
  expect_gt(length(rws_serialize(z, "compact")), 16 * columns)
  expect_identical(replayed_rows_size(z, "compact"), 4 * length(z))
  # what is kept is every block of a row whole, the stored ones too
  blocks <- written_blocks(rws_serialize(z, "compact"))
  kept <- sum(blocks$written[blocks$size == 4 * columns])
  expect_gt(sum(blocks$written[blocks$size == 4 * columns & blocks$method == 0L]), 16 * columns)
  expect_identical(replayed_rows_size(z, "compact", limit = kept), 4 * length(z))
  expect_identical(replayed_rows_size(z, "compact", limit = kept - 1), 0)

  # A row that is split has smaller blocks of both kinds, one among the
  # other: those that are stored are in the buffer too.
  z <- constant_rows(rows, 32768L)
  z[23:26, 1:16384] <- sample.int(20000L, 4L * 16384L, TRUE)
  z[23:26, 16385:32768] <- random_doubles(4L * 16384L)
  bytes <- rws_serialize(z, "compact")
  expect_true(has_feature(bytes, "wide"))
  blocks <- written_blocks(bytes)
  halves <- blocks[blocks$size > 1024 & blocks$size < 2^18, ]
  expect_gt(sum(halves$method == 0L), 4)
  expect_gt(sum(halves$method != 0L), 4)
  expect_true(any(diff(halves$method == 0L) != 0))
  expect_identical(replayed_rows_size(z, "compact"), 8 * length(z))

  # A layout that loses keeps nothing: the literal is written as its own
  # measured blocks, or made again.
  z <- matrix(runif(rows * columns), rows, columns)
  expect_false(has_feature(rws_serialize(z, "compact"), "wide"))
  expect_identical(replayed_rows_size(z, "compact"), 0)
  expect_identical(replayed_size(z, "compact"), 8 * length(z))
})

test_that("a row dictionary is written as the blocks that measuring its index and columns made", {
  # Contexts take the columns that share a dictionary in fewer bytes.
  scope_envvars(compression_switches, RWS_CONTEXTS = 0)
  set.seed(1)
  n <- 70000L
  ids <- sample.int(5000L, n, TRUE)
  values <- matrix(rnorm(5000L * 3L), ncol = 3L)
  for (mode in c("balanced", "compact")) {
    for (x in list(values[ids, ], values[ids, 1L], sample.int(2^30, 5000L)[ids])) {
      expect_true(has_feature(rws_serialize(x, mode), "matrix_rows"))
      expect_identical(replayed_rows_size(x, mode), as.numeric(length(writeBin(as.vector(x), raw()))))
      expect_identical(replayed_rows_size(x, mode, limit = 1e4), 0)
    }

    # Columns that share a dictionary: one with the same values, one that
    # adds some, and one that has too many of its own to share it.
    shared <- values[, 1L]
    x <- list(shared[ids], shared[sample(ids)], c(shared, rnorm(300L))[sample.int(5300L, n, TRUE)], rnorm(5000L)[ids])
    written <- replayed_rows(x, mode)
    expect_true(has_feature(written$bytes, "shared_dictionaries"))
    expect_identical(written$size, 8 * 4 * n)
  }

  # One that loses to its blocks writes none of its own, and one with over
  # three quarters of the rows does not even keep them.
  for (n in c(20000L, 150000L)) {
    x <- sample.int(1e5L, n, TRUE) + 0
    expect_false(has_feature(rws_serialize(x), "matrix_rows"))
    expect_gt(numbered_rows(x), 0)
    expect_identical(replayed_rows_size(x, "balanced"), 0)
    expect_identical(replayed_rows(x, "balanced")$most > 0, length(unique(x)) <= 0.75 * n)
  }
})

test_that("the blocks kept for a matrix are not those of the vectors that are measured before it is written", {
  scope_envvars(compression_switches)
  set.seed(820)
  n <- 10000L
  group <- factor(sample(12L, n, TRUE))
  formula <- y ~ group
  # not this one, which changes as the test goes on
  environment(formula) <- globalenv()
  fit <- glm(formula, data = data.frame(y = sample(0:1, n, TRUE), group), family = binomial)
  # The matrix has few rows, which a dictionary takes. What the predictors
  # take is asked before it is settled that no replay is written: they
  # share the dictionary of the first vector, and are of too many values
  # for their blocks to be kept.
  values <- rnorm(2L * n)
  fit$linear.predictors[] <- sample(values, n, TRUE)
  expect_gt(length(unique(fit$linear.predictors)), 0.75 * n)
  x <- list(sample(rep(values, 2L)), fit)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_true(has_feature(bytes, "shared_dictionaries"))
    expect_model_alike(rws_unserialize(bytes), x)
  }
})

test_that("rows that are behind the literal they have to beat keep few of their blocks", {
  scope_envvars(compression_switches)
  set.seed(1)
  columns <- 16384L
  # what a writer keeps between vectors, and the block that a row is here
  few <- 4 * 2^20
  row <- 8 * columns

  # Rows with nothing to tell them apart take what the literal does, or a
  # little more. Their blocks would be kept to the last row, beside those
  # of the literal, which alone is written.
  noise <- matrix(rnorm(48L * columns), 48L)
  written <- replayed_rows(noise, "compact")
  expect_false(has_feature(written$bytes, "wide"))
  expect_gt(length(written$bytes), few + row)
  expect_identical(written$size, 0)
  expect_identical(written$literal, 8 * length(noise))
  expect_gt(written$most, few)
  expect_lte(written$most, few + row)

  # Rows that win after such a start are written as the same bytes. The
  # blocks kept start over after the rows that were behind, which are made
  # again, and those of the rows after them are written as they are.
  late <- rbind(noise[1:40, ], constant_rows(100L, columns))
  written <- replayed_rows(late, "compact")
  expect_true(has_feature(written$bytes, "wide"))
  expect_lte(100 * row, written$size)
  expect_lt(written$size, 8 * length(late) - few)
  expect_lte(written$most, few + row)

  # They start over with the next block, wherever in a row that is: each
  # of these rows is four blocks.
  long <- rbind(matrix(noise, 6L), constant_rows(12L, 8L * columns))
  written <- replayed_rows(long, "compact")
  expect_true(has_feature(written$bytes, "wide"))
  expect_lte(12 * 8 * row, written$size)
  expect_lt(written$size, 8 * length(long) - few)
  expect_identical(written$size %% 2^18, 0)
  expect_false(written$size %% (8 * row) == 0)
  expect_lte(written$most, few + 2^18)

  # The other way around they are ahead all along, and so are rows that
  # are alike and win: every block is kept and written, however many.
  early <- rbind(constant_rows(100L, columns), noise[1:40, ])
  alike <- matrix(rnorm(1024L), 1024L, 1024L)
  other <- sample.int(length(alike), 0.6 * length(alike))
  alike[other] <- alike[other] + rexp(length(other))
  for (x in list(early, alike)) {
    written <- replayed_rows(x, "compact")
    expect_true(has_feature(written$bytes, "wide"))
    expect_identical(written$size, 8 * length(x))
    expect_gt(written$most, few + row)
  }
})

test_that("the distinct values of coded vectors are written as their measured blocks", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(851)
  n <- 100000L

  # Half of each vector is one value and the other half new ones, which no
  # block makes smaller: they are gathered again to be written, and take
  # several blocks. The second vector has the same rows as its contexts.
  half <- sample(rep(c(TRUE, FALSE), n / 2L))
  few <- function(new) {
    x <- numeric(n)
    x[half] <- new
    x
  }
  random <- few(runif(n / 2L))
  decimals <- few(round(rnorm(n / 2L), 4L))
  x <- list(random, decimals)
  distinct <- function(x) 8 * length(unique(x))
  expect_identical(replayed_values_size(x), distinct(random) + distinct(decimals))

  # the first takes more than the limit
  expect_identical(replayed_values_size(x, limit = 1e5), distinct(decimals))

  # The steps of the times are coded and not their values, and the steps of
  # the codes are tried after their values and lose.
  codes <- c(3L, 700L, 12L, 90000L, 41L)[sample.int(5L, n, TRUE, c(.6, .2, .1, .06, .04))]
  times <- cumsum(c(60L, 61L, 3600L)[sample.int(3L, n, TRUE, c(.9, .08, .02))])
  x <- list(times, codes)
  expect_true(has_feature(rws_serialize(x, "compact"), "context_steps"))
  size <- replayed_values_size(x)
  expect_identical(size, 4 * (length(unique(c(times[[1L]], diff(times)))) + 5))
})
