test_that("balanced and compact store sorted rows and one index for the whole matrix", {
  scope_compression_test()
  set.seed(125)
  ids <- sample.int(113L, 65539L, TRUE)
  values <- matrix(rnorm(113L * 6L), ncol = 6)
  values[1:8, 1] <- c(0, -0, NA_real_, NaN, -NaN, Inf, -Inf, pi)
  values[1:8, -1] <- 0
  values[9:20, 2] <- random_doubles(12)
  colnames(values) <- letters[1:6]
  x <- values[ids, ]
  attr(x, "note") <- "keep the original order"

  ints <- matrix(sample.int(1000000L, 113L * 4L, TRUE), ncol = 4)
  ints[1, 1] <- NA_integer_
  for (mode in c("balanced", "compact")) {
    for (m in list(x, ints[ids, ])) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(m, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      after <- rws_serialize(m, mode)
      expect_true(has_feature(after, "matrix_rows"))
      expect_false(has_feature(after, "matrix_column"))
      expect_lt(length(after), length(before))
      expect_identical(written_bytes(m, mode), after)
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      restored <- rws_unserialize(after)
      expect_true(identical(restored, m, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
      expect_identical(writeBin(as.vector(restored), raw()), writeBin(as.vector(m), raw()))
      after <- set_features(after, "matrix_rows", value = FALSE)
      expect_error(rws_unserialize(redigest(after)), "invalid matrix row dictionary")
    }
  }
})

test_that("a vector whose values repeat far apart takes a dictionary of one column", {
  scope_envvars(compression_switches)
  set.seed(374)
  ids <- sample.int(5000L, 65536L, TRUE)
  values <- rnorm(5000L)
  values[1:8] <- c(0, -0, NA_real_, NaN, -NaN, Inf, -Inf, pi)
  fitted <- values[ids]
  attr(fitted, "note") <- "keep the original order"
  # Keys that share their low or high digits skip some passes of the sort.
  cases <- list(
    fitted,
    as.numeric(sample.int(1000000L, 5000L))[ids],
    replace(sample.int(2^30, 5000L)[ids], 7L, NA_integer_),
    # Few values in a narrow range still need fewer bits as an index.
    sample.int(60000L, 5000L)[ids],
    matrix(values[ids], ncol = 1),
    # The fewest elements, all of them sampled, a third of them repeats.
    local({
      v <- rnorm(680L)
      sample(c(v, v[sample.int(680L, 344L)]))
    }),
    # The most, with the largest table of distinct values.
    rnorm(200000L)[sample.int(200000L, 524288L, TRUE)]
  )
  for (mode in c("balanced", "compact")) {
    for (x in cases) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(x, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      after <- rws_serialize(x, mode)
      expect_true(has_feature(after, "matrix_rows"))
      expect_true(has_feature(after, "matrix_column"))
      expect_lt(length(after), length(before))
      expect_identical(written_bytes(x, mode), after)
      restored <- rws_unserialize(after)
      expect_true(identical(restored, x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
      expect_identical(writeBin(as.vector(restored), raw()), writeBin(as.vector(x), raw()))
    }
  }
})

test_that("a matrix no layout writes takes a dictionary of one column as its values would", {
  scope_envvars(compression_switches)
  set.seed(404)
  values <- rnorm(5000L)
  resampled <- function(rows, columns, pool = values) {
    matrix(pool[sample.int(length(pool), rows * columns, TRUE)], rows)
  }
  cases <- list(
    # Too few rows for the row dictionary, too few columns for the wide
    # layout.
    resampled(256L, 257L),
    # Too many columns for the row dictionary.
    resampled(1024L, 257L, sample.int(2^30, 5000L)),
    # Rows the wide layout takes, but tries only in compact mode, and
    # only with 1,024 columns.
    local({
      v <- rnorm(680L)
      matrix(sample(c(v, v[sample.int(680L, 344L)])), 2L)
    }),
    # The row dictionary's sample finds no repeats in a first column of ids.
    cbind(seq_len(8192L) + 0.5, resampled(8192L, 3L)),
    # The row dictionary measures these rows and loses, as nearly all
    # are distinct.
    resampled(4096L, 16L),
    # The wide layout measures these rows in compact mode and loses.
    resampled(16L, 4096L)
  )
  for (mode in c("balanced", "compact")) {
    for (x in cases) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(x, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      after <- rws_serialize(x, mode)
      expect_true(has_feature(after, "matrix_column"))
      expect_lt(length(after), length(before))
      expect_lt(length(after), length(rws_serialize(as.vector(x), mode)) + 100)
      expect_identical(written_bytes(x, mode), after)
      expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
    }
  }
})

test_that("after a losing layout, values that blocks pack as tightly as an index skip one column", {
  scope_envvars(compression_switches)
  # About 10,000 distinct values, which blocks pack as decimals into 14
  # bits each. As a vector they take a dictionary, which saves 1% to 4%.
  set.seed(414)
  places <- round(runif(250000L), 4)
  tall <- matrix(places, 5000L)
  wide <- matrix(places, 16L)
  for (mode in c("balanced", "compact")) {
    expect_true(has_feature(rws_serialize(places, mode), "matrix_column"))

    # The wide layout measures nothing in balanced mode, so the trial
    # runs as it does for the vector.
    wide_bytes <- rws_serialize(wide, mode)
    expect_identical(rws_unserialize(wide_bytes), wide)
    if (mode == "balanced")
      expect_true(has_feature(wide_bytes, "matrix_column"))

    # The row dictionary measures the tall matrix in compact mode, and the
    # wide layout the wide one. Each loses, and leaves the size of the
    # blocks for the one-column trial to compare. In balanced mode the rows
    # of the tall matrix do not repeat, and its first block says as much.
    # Blocks that cannot pack decimals take more bits, and the trial may run.
    if (packs_decimals()) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(tall, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      expect_identical(rws_serialize(tall, mode), before)
      if (mode == "balanced")
        expect_identical(numbered_rows(tall), 0)
      if (mode == "compact")
        expect_false(has_feature(wide_bytes, "matrix_column"))
    }
  }
})

test_that("a column that contexts lose on tries a dictionary as a vector does", {
  scope_envvars(compression_switches)
  # Measured with two decimals: about 7,000 distinct values, which blocks
  # pack into 13 bits each, as few as an index is estimated to take.
  set.seed(1)
  x <- data.frame(a = round(rnorm(250000L, 50, 10), 2), b = round(rnorm(250000L, 50, 10), 2))
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_CONTEXTS = 0)
    before <- rws_serialize(x, mode)
    expect_true(has_feature(before, "matrix_column"))

    Sys.setenv(RWS_CONTEXTS = 1)
    after <- rws_serialize(x, mode)
    expect_false(has_feature(after, "contexts"))
    expect_identical(after, before)
    expect_identical(rws_unserialize(after), x)
  }

  # About 10,000 distinct values in 40,000 rows: a dictionary saves 4%
  # here, for more time than that is worth.
  if (packs_decimals()) {
    set.seed(1)
    x <- data.frame(a = round(runif(40000L), 4), b = round(runif(40000L), 4))
    Sys.setenv(RWS_CONTEXTS = 0)
    expect_true(has_feature(rws_serialize(x, "compact"), "matrix_column"))
    Sys.setenv(RWS_CONTEXTS = 1)
    after <- rws_serialize(x["a"], "compact")
    expect_true(has_feature(after, "matrix_column")) # one column has no contexts
    after <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(after), x)
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    expect_identical(after, rws_serialize(x, "compact"))
    Sys.unsetenv("RWS_MATRIX_ROWS")
  }
})

test_that("compact mode searches a dictionary's index as balanced mode does with patches and deltas", {
  scope_envvars(compression_switches)
  # The blocks that hold the index of a matrix of 65,536 rows.
  index <- function(bytes) {
    blocks <- written_blocks(bytes)
    start <- which(blocks$size >= 1024L)[1L]
    end <- start - 1L + match(65536L * 4L, cumsum(blocks$size[start:nrow(blocks)]))
    blocks[start:end, c("size", "filter", "written")]
  }
  # Nearly all rows are one of a few.
  skewed <- function(common, rate) {
    x <- rbind(matrix(sort(rnorm(2L * common)), common), matrix(rnorm(6000L) + 10, 3000L))
    x[ifelse(runif(65536L) < rate, sample.int(common, 65536L, TRUE), common + sample.int(3000L, 65536L, TRUE)), ]
  }

  # Compact mode's further searches would split this index by planes.
  set.seed(2)
  x <- list(skewed(16L, 0.995), sort(runif(50000L)))
  compact <- rws_serialize(x, "compact")
  Sys.setenv(RWS_PATCHES = 1, RWS_DELTA = 1)
  balanced <- rws_serialize(x, "balanced")
  Sys.unsetenv(c("RWS_PATCHES", "RWS_DELTA"))
  expect_true(has_feature(compact, "matrix_rows"))
  expect_identical(index(compact), index(balanced))
  # The vector after it takes compact mode's search again.
  blocks <- written_blocks(compact)
  expect_identical(tail(blocks$filter[blocks$size >= 1024L], 2L), c("predict", "predict"))
  expect_true(identical(rws_unserialize(compact), x, num.eq = FALSE))

  # Of the further searches, an index keeps patches, deltas, and plain
  # frames for blocks with runs of equal rows.
  set.seed(1)
  expect_identical(unique(index(rws_serialize(skewed(4L, 0.999), "compact"))$filter), "patches")
  set.seed(1)
  drifting <- matrix(sort(rnorm(20000L)), 10000L)
  drifting <- drifting[pmin(10000L, pmax(1L, round(seq(1, 10000, length.out = 65536L) + rnorm(65536L, sd = 20)))), ]
  expect_identical(unique(index(rws_serialize(drifting, "compact"))$filter), "delta")
  set.seed(4)
  runs <- matrix(rnorm(8000L), 4000L)[rep(sample.int(4000L, 16384L, TRUE), each = 4L), ]
  expect_identical(unique(index(rws_serialize(runs, "compact"))$filter), "none")
  # Runs in one block of four are too few for the whole index.
  set.seed(4)
  rows <- matrix(rnorm(8000L), 4000L)
  x <- rows[c(rep(sample.int(4000L, 16384L, TRUE), each = 4L), sample.int(4000L, 3L * 65536L, TRUE)), ]
  blocks <- written_blocks(rws_serialize(x, "compact"))
  filters <- head(blocks$filter[blocks$size >= 1024L], 4L)
  expect_identical(filters[1L], "none")
  expect_false(any(filters[-1L] == "none"))

  # A packed block hands the next a trial, and a plain frame still wins
  # that block: rows from a few next to each other, then runs.
  set.seed(1)
  rows <- matrix(sort(rnorm(8000L)), 4000L)
  x <- rows[c(1000L + sample.int(16L, 65536L, TRUE), rep(sample.int(4000L, 16384L, TRUE), each = 4L)), ]
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(head(blocks$filter[blocks$size >= 1024L], 2L), c("pack", "none"))
})

test_that("a one-column dictionary stores its values in order and each row's place among them", {
  scope_envvars(compression_switches)
  set.seed(41)
  wide <- sample(c(-1L, 1L), 65536L, TRUE) * sample.int(2^30, 65536L)
  # Whole doubles share the radix sort's low digits; the others do not.
  for (values in list(wide, as.double(wide), wide / 7)) {
    x <- values[c(seq_len(65536L), sample.int(65536L, 65536L, TRUE))][sample.int(131072L)]
    index <- match(x, sort(unique(x))) - 1L
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, "matrix_column"))
      blocks <- written_blocks(bytes)
      # Sixteen bits of uniform codes pack smaller than they shuffle.
      blocks <- blocks[blocks$size >= 1024L, ][1:2, ]
      expect_identical(blocks$filter, c("pack", "pack"))
      expect_identical(blocks$compressed, c(FALSE, FALSE))
      for (k in 1:2) {
        codes <- index[65536L * (k - 1L) + 1:65536] - blocks$base[k]
        codes <- packed_codes(codes, blocks$bits[k])
        expect_identical(bytes[blocks$payload[k] - 1L + seq_along(codes)], codes)
      }
      expect_identical(rws_unserialize(bytes), x)
    }
  }
})

# 'count' doubles whose keys the one-column dictionary's hash multiplies
# to consecutive numbers, so that all of them start in the same slot.
# A key k is mixed to h = k ^ (k >> 32) and multiplied by C.
colliding_doubles <- function(count) {
  h <- hash_multiples(count)

  # Undo the mixing: the high word is unchanged, and it was XORed into
  # the low word. Then undo key(), which flips the sign bit of a positive
  # double and every bit of a negative one.
  k <- cbind(bitwXor(h[, 1], h[, 3]), bitwXor(h[, 2], h[, 4]), h[, 3], h[, 4])
  positive <- k[, 4] >= 32768
  k[positive, 4] <- k[positive, 4] - 32768
  k[!positive, ] <- 65535 - k[!positive, ]

  limbs_as_doubles(k)
}

# 'count' doubles that, as the second column of a matrix whose first is
# all +0, give rows that all start in the same slot of the matrix
# dictionary's table. A row's hash multiplies the hash so far by C and
# adds the next column's bits b mixed to b ^ (b >> 32), starting from 0,
# so these rows hash to the mixed bits of their second column. The slot
# mixes the hash again the same way, which gives back b, and multiplies
# it by C.
colliding_rows <- function(count) {
  limbs_as_doubles(hash_multiples(count))
}

test_that("a one-column dictionary of keys that collide in its hash takes no longer than a sort", {
  scope_envvars(compression_switches)
  set.seed(388)
  ids <- sample.int(150000L, 524288L, TRUE)
  crafted <- colliding_doubles(150000L)[ids]
  control <- random_doubles(150000L)[ids]

  # Probing past every earlier value took over a thousand times as long
  # as the control. A sort takes a few times as long.
  times <- replicate(3, c(
    system.time(rws_serialize(crafted))[["elapsed"]],
    system.time(rws_serialize(control))[["elapsed"]]
  ))
  expect_lt(min(times[1, ]), max(20 * min(times[2, ]), 1))

  bytes <- rws_serialize(crafted)
  expect_true(has_feature(bytes, "matrix_column"))
  expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(crafted, raw()))
})

test_that("a matrix dictionary stores its rows in order and each row's place among them", {
  scope_envvars(compression_switches)
  set.seed(406)
  # Distinct rows, sorted by a repeated first column and then the second.
  distinct <- cbind(sample(rnorm(256L), 65536L, TRUE), rnorm(65536L))
  place <- integer(65536L)
  place[order(distinct[, 1], distinct[, 2])] <- seq_len(65536L) - 1L
  ids <- c(seq_len(65536L), sample.int(65536L, 65536L, TRUE))[sample.int(131072L)]
  x <- distinct[ids, ]
  index <- place[ids]
  # Only the distinct rows are sorted.
  expect_identical(.Call(rws:::r_rws_diagnostics, x)[["sorted_rows"]], 65536)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_true(has_feature(bytes, "matrix_rows"))
    blocks <- written_blocks(bytes)
    # Sixteen bits of uniform codes pack smaller than they shuffle.
    blocks <- blocks[blocks$size >= 1024L, ][1:2, ]
    expect_identical(blocks$filter, c("pack", "pack"))
    expect_identical(blocks$compressed, c(FALSE, FALSE))
    for (k in 1:2) {
      codes <- index[65536L * (k - 1L) + 1:65536] - blocks$base[k]
      codes <- packed_codes(codes, blocks$bits[k])
      expect_identical(bytes[blocks$payload[k] - 1L + seq_along(codes)], codes)
    }
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a matrix dictionary keeps apart rows that share a hash", {
  scope_envvars(compression_switches)
  # A row of two columns a and b hashes to m(a) * C + m(b), where
  # m(k) = k ^ (k >> 32) and m(m(k)) = k. So (+0, m(C)) and (the
  # smallest denormal, +0) both hash to C.
  multiplier <- c(0x7c15, 0x7f4a, 0x79b9, 0x9e37)
  mixed <- c(bitwXor(multiplier[1:2], multiplier[3:4]), multiplier[3:4])
  pair <- rbind(c(0, limbs_as_doubles(rbind(mixed))), c(2^-1074, 0))
  set.seed(406)
  rows <- rbind(pair, matrix(rnorm(2000L), 1000L))
  for (first in 1:2) {
    x <- rows[c(first, 3L - first, sample.int(1002L, 65534L, TRUE)), ]
    # Every row is sorted instead.
    expect_identical(.Call(rws:::r_rws_diagnostics, x)[["sorted_rows"]], 65536)
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, "matrix_rows"))
      expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    }
  }
})

test_that("a matrix dictionary of rows that collide in its hash takes no longer than a sort", {
  scope_envvars(compression_switches)
  set.seed(406)
  ids <- sample.int(150000L, 524288L, TRUE)
  crafted <- cbind(0, colliding_rows(150000L)[ids])
  control <- cbind(0, random_doubles(150000L)[ids])

  times <- replicate(3, c(
    system.time(rws_serialize(crafted))[["elapsed"]],
    system.time(rws_serialize(control))[["elapsed"]]
  ))
  expect_lt(min(times[1, ]), max(20 * min(times[2, ]), 1))
  # The control sorts only its distinct rows; the crafted rows sort every row.
  expect_identical(.Call(rws:::r_rws_diagnostics, control)[["sorted_rows"]], as.double(length(unique(ids))))
  expect_identical(.Call(rws:::r_rws_diagnostics, crafted)[["sorted_rows"]], 524288)

  bytes <- rws_serialize(crafted)
  expect_true(has_feature(bytes, "matrix_rows"))
  expect_true(identical(rws_unserialize(bytes), crafted, num.eq = FALSE, single.NA = FALSE))
})

test_that("a one-column dictionary leaves missing masks to later columns", {
  scope_envvars(compression_switches)
  set.seed(379)
  fitted <- rnorm(5000L)[sample.int(5000L, 65536L, TRUE)]
  fitted[sample.int(65536L, 3000L)] <- NA
  # The reader records masks only for ordinary literals, so the writer
  # must not record the dictionary's gaps either.
  gaps <- runif(65536L) < 0.3
  x <- list(fitted, replace(runif(65536L), gaps, NA), replace(runif(65536L), gaps, NA))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "matrix_column"))
  expect_true(has_feature(bytes, "missing_masks"))
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("a vector needs four repeats in an unsorted, mostly present sample to try a dictionary", {
  scope_envvars(compression_switches)
  set.seed(376)
  # Values repeat far apart, except at the 2,048 sampled elements.
  values <- rnorm(30000L)
  ids <- sample.int(30000L, 65536L, TRUE)
  sampled <- seq(1L, 65536L, by = 32L)
  ids[sampled] <- 1:2048
  x <- values[ids]
  wide <- sample.int(2^30, 30000L)[ids]
  quiet_na <- readBin(as.raw(c(0xa2, 0x07, 0, 0, 0, 0, 0xf8, 0x7f)), "double", 1L, endian = "little")
  cases <- list(
    three = 3L, four = 4L, ascending = 4L, descending = 4L,
    half = 4L, most = 4L, quieted = 4L, half_integer = 4L, most_integer = 4L
  )
  for (case in names(cases)) {
    pairs <- seq_len(cases[[case]]) * 2L
    y <- if (endsWith(case, "integer")) wide else x
    y[sampled[pairs]] <- y[sampled[pairs - 1L]]
    # Sorting keeps each planted pair together.
    if (case %in% c("ascending", "descending"))
      y[sampled] <- sort(y[sampled], decreasing = case == "descending")
    # NA leaves the sample, quieted or not. Half of the sample can be NA.
    missing <- c(
      half = 1024L, most = 1025L, quieted = 1024L,
      half_integer = 1024L, most_integer = 1025L
    )[case]
    if (!is.na(missing))
      y[sampled[2049L - seq_len(missing)]] <- NA
    if (case == "quieted")
      y[sampled[1024L]] <- quiet_na
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(y, mode)
      Sys.setenv(RWS_MATRIX_ROWS = 1)
      after <- rws_serialize(y, mode)
      tried <- case %in% c("four", "half", "half_integer")
      expect_identical(has_feature(after, "matrix_column"), tried)
      expect_identical(identical(after, before), !tried)
      expect_true(identical(rws_unserialize(after), y, num.eq = FALSE, single.NA = FALSE))
    }
  }
})

test_that("a vector of sorted, few, new or packed values keeps its blocks", {
  scope_envvars(compression_switches)
  set.seed(375)
  repeated <- rnorm(5000L)[sample.int(5000L, 65536L, TRUE)]
  key <- sample.int(31L, 4096L, TRUE)
  # Distinct except for eight sampled pairs, so the trial runs and loses.
  losing <- rnorm(65536L)
  sampled <- seq(1L, 65536L, by = 32L)
  pairs <- seq_len(8L) * 2L
  losing[sampled[pairs]] <- losing[sampled[pairs - 1L]]
  cases <- list(
    sort(repeated),
    sample(c(1.5, 2.25, 3.125), 65536L, TRUE),
    runif(65536L),
    repeated[1:1023],
    # Like flight numbers, these fill much of their range. An index would
    # save a little, for many times the time.
    sample.int(8500L, 3800L)[sample.int(3800L, 65536L, TRUE)],
    # A losing trial must not move a later reference or predictor key.
    list(key, losing, key[], runif(31L)[key])
  )
  for (mode in c("balanced", "compact")) {
    for (x in cases) {
      Sys.setenv(RWS_MATRIX_ROWS = 0, RWS_PREDICT = 1, RWS_DEDUP_PAYLOADS = 1)
      before <- rws_serialize(x, mode)
      Sys.setenv(RWS_MATRIX_ROWS = 1)
      expect_identical(rws_serialize(x, mode), before)
      Sys.unsetenv(c("RWS_MATRIX_ROWS", "RWS_PREDICT", "RWS_DEDUP_PAYLOADS"))
    }
  }

  for (mode in c("none", "fast")) {
    Sys.setenv(RWS_MATRIX_ROWS = 1)
    expect_false(has_feature(rws_serialize(repeated, mode), "matrix_rows"))
  }
})

test_that("sorting can pay even when a final predictor makes every QR row distinct", {
  # both modes would replay the matrix instead
  scope_envvars(compression_switches, RWS_QR = 0)
  set.seed(18)
  ids <- sample.int(127L, 16384L, TRUE)
  flights <- data.frame(
    y = rnorm(length(ids)),
    delay = ids,
    airline = factor(ids %% 6L),
    extra = runif(length(ids))
  )
  fit <- lm(y ~ delay + airline + extra, flights)
  m <- fit$qr$qr
  expect_identical(length(unique(m[, ncol(m)])), nrow(m))
  for (mode in c("balanced", "compact")) {
    Sys.unsetenv("RWS_MATRIX_ROWS")
    bytes <- rws_serialize(m, mode)
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    expect_lt(length(bytes), length(rws_serialize(m, mode)))
    expect_true(identical(m, rws_unserialize(bytes), num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("balanced mode numbers the rows of a matrix only if they repeat or sorting them gathers many columns", {
  scope_envvars(compression_switches)
  set.seed(820)
  rows <- 40000L
  # 'distinct' rows, each of them in the matrix as often as any other
  tall <- function(distinct) {
    values <- matrix(rnorm(distinct * 4L), ncol = 4L)
    values[sample(rep_len(seq_len(distinct), rows)), ]
  }
  half <- tall(rows / 2L)
  expect_identical(numbered_rows(half), as.numeric(rows))
  expect_true(has_feature(rws_serialize(half), "matrix_rows"))

  # The first columns go by one of 50 levels, and a row hardly ever repeats.
  # Sorting then gathers the values of those columns: that of one saves too
  # little, and the values are tried as a single column instead.
  levels <- matrix(rnorm(50L * 4L), ncol = 4L)[sample.int(50L, rows, TRUE), ]
  few <- cbind(levels[, 1L], tall(0.95 * rows))
  expect_identical(numbered_rows(few), as.numeric(length(few)))
  expect_identical(rws_unserialize(rws_serialize(few)), few)
  many <- cbind(levels, tall(0.95 * rows))
  expect_identical(numbered_rows(many), as.numeric(rows))
  expect_true(has_feature(rws_serialize(many), "matrix_rows"))
  expect_identical(rws_unserialize(rws_serialize(many)), many)
})

test_that("balanced mode finds the rows that repeat however they are arranged", {
  scope_envvars(compression_switches)
  set.seed(820)
  for (distinct in 32L * c(293L, 2048L)) {
    table <- cbind(sample.int(50L, distinct, TRUE), matrix(sample.int(2e9L, 3L * distinct, TRUE), distinct))
    places <- list(
      stacked = rep(seq_len(distinct), 7L),
      in_place = rep(seq_len(distinct), each = 7L),
      in_batches = as.vector(vapply(seq_len(distinct / 32L), function(i) (i - 1L) * 32L + sample(rep(1:32, 7L)), integer(7L * 32L)))
    )
    for (at in places) {
      x <- table[at, ]
      expect_identical(numbered_rows(x), 7 * distinct)
    }
    x <- cbind(table[places$stacked, 1:3], sample.int(7L * distinct))
    expect_identical(numbered_rows(x), 0)
  }
})

test_that("balanced mode numbers no column whose index would take more than the blocks do", {
  scope_envvars(compression_switches)
  set.seed(821)
  n <- 100000L
  values <- rnorm(5000L)
  x <- values[sample.int(5000L, n, TRUE)]
  expect_identical(numbered_rows(x), as.numeric(n))
  expect_true(has_feature(rws_serialize(x), "matrix_column"))

  # the same column again but for one value, next to the first
  y <- replace(x, 77L, 1)
  both <- list(x, y)
  bytes <- rws_serialize(both)
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  expect_gt(length(rws_serialize(both)), length(bytes))
  Sys.unsetenv("RWS_MATRIX_ROWS")
  expect_identical(rws_unserialize(bytes), both)
  expect_identical(numbered_rows(both), as.numeric(n))

  # A column can start with a block like that and go on with others: all
  # of it is then measured before the sort, and it is numbered after all.
  # That is 8 blocks, 4 of the index and one of its values.
  z <- c(rep(values[1], 32768L), x, x)
  bytes <- rws_serialize(z)
  expect_identical(.Call(rws:::r_rws_diagnostics, z)[["blocks_measured"]], 8 + 4 + 1)
  expect_identical(numbered_rows(z), as.numeric(length(z)))
  expect_true(has_feature(bytes, "matrix_column"))
  expect_identical(rws_unserialize(bytes), z)
})

test_that("balanced mode numbers neither the rows nor the values of a matrix that a replay has in next to nothing", {
  skip_if_not(replays_qr())
  source("fixtures/values.R", local = TRUE)
  scope_envvars(compression_switches)
  n <- 6000L
  keys <- fixture_keys(n)
  # Two numbers and then groups, which the replay looks up in the model
  # frame: the indicator columns are left with values that differ by row,
  # and that few rows share. The groups are strings, as R before 4.0 puts a
  # wrapper around such a factor, which then is not looked up in.
  frame <- data.frame(
    a = keys %% 97L,
    b = (keys %/% 11L) %% 61L,
    group = sprintf("%02d", keys %/% 7L %% 21L),
    stringsAsFactors = FALSE
  )
  indicators <- vapply(sort(unique(frame$group))[-1L], function(g) (frame$group == g) + 0, numeric(n))
  x <- unname(cbind(1, frame$a, frame$b, indicators))
  p <- ncol(x)
  qr <- structure(c(fixture_householder(x, aux = TRUE), list(pivot = seq_len(p), rank = p)), class = "qr")
  fit <- list(rank = p, qr = qr, df.residual = n - p, model = frame)

  bytes <- rws_serialize(fit)
  expect_true(has_feature(bytes, "qr"))
  expect_lt(length(bytes) - length(rws_serialize(frame)), length(x) / 8)
  expect_identical(numbered_rows(fit), 0)
  expect_identical(rws_unserialize(bytes), fit)

  # without the replay, the blocks have a dictionary to beat
  Sys.setenv(RWS_QR = 0)
  expect_gt(numbered_rows(fit), 0)
})

test_that("balanced diagnostics count only the chosen matrix layout", {
  scope_envvars(compression_switches)
  set.seed(376)
  check <- function(m, dictionary) {
    bytes <- rws_serialize(m)
    expect_identical(bytes, rws_serialize(m, TRUE))
    expect_identical(bytes, rws_serialize(m, "balanced"))
    expect_identical(has_feature(bytes, "matrix_rows"), dictionary)
    stats <- .Call(rws:::r_rws_diagnostics, m)
    expect_gt(stats[["numeric"]], 0)
    expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
    blocks <- sum(stats[grepl("_bytes$", names(stats))])
    expect_identical(blocks, as.numeric(length(without_digest(bytes)) - length(file_header(bytes))))
  }

  check(matrix(rnorm(64 * 8), ncol = 8)[sample.int(64, 12001, TRUE), ], TRUE)
  check(matrix(sample(0:31, 16384L * 16L, TRUE), ncol = 16), FALSE)
})

test_that("balanced skips the sort below two bits per element unless requested", {
  scope_envvars(compression_switches)
  set.seed(910)
  x <- matrix(rep(sample(0:1, 16384L, TRUE), 16), ncol = 16)
  Sys.setenv(RWS_MATRIX_ROWS = 0)
  ordinary <- rws_serialize(x)
  expect_lt(length(ordinary) * 4, length(x))

  Sys.unsetenv("RWS_MATRIX_ROWS")
  expect_identical(rws_serialize(x), ordinary)
  compact <- rws_serialize(x, "compact")
  Sys.setenv(RWS_MATRIX_ROWS = 1)
  expect_identical(rws_serialize(x, "compact"), compact)
  for (bytes in list(compact, rws_serialize(x, "balanced"))) {
    expect_true(has_feature(bytes, "matrix_rows"))
    expect_lt(length(bytes), length(ordinary))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("balanced leaves a matrix under two bits per element alone after measuring its dictionary", {
  scope_envvars(compression_switches)

  # The samples that decide which side is measured first are the first
  # 2,048 rows of columns 1, 5, 9 and 13. They take a byte per element
  # here, so the dictionary is measured first, and it is the smaller.
  # The rest is binary and brings the ordinary blocks under the cutoff.
  set.seed(2)
  pool <- matrix(sample(0:1, 256L * 16L, TRUE), ncol = 16)
  x <- pool[sample.int(256L, 16384L, TRUE), ]
  x[1:2048, c(1, 5, 9, 13)] <- sample(0:255, 2048L * 4L, TRUE)

  Sys.setenv(RWS_MATRIX_ROWS = 0)
  ordinary <- rws_serialize(x, "balanced")
  expect_lt(length(ordinary) * 4, length(x))

  Sys.unsetenv("RWS_MATRIX_ROWS")
  expect_identical(rws_serialize(x, "balanced"), ordinary)

  Sys.setenv(RWS_MATRIX_ROWS = 1)
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_feature(bytes, "matrix_rows"))
  expect_lt(length(bytes), length(ordinary))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("matrix rows preserve sharing and advance ordinary histories just once", {
  scope_envvars(compression_switches)
  set.seed(7)
  m <- matrix(rnorm(64 * 8), ncol = 8)[sample.int(64, 12001, TRUE), ]
  copy <- m + 0
  attr(copy, "note") <- "independent"
  key <- sample.int(1000000L, 8192L, TRUE)
  x <- list(key, original = m, key %% 100L, alias = m, copy = copy, m[, 1], as.numeric(m) + 10)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "matrix_rows"))
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(bytes, written_bytes(x, "compact"))

  # Only the complete matrix should move the earlier key to slot two.
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  remainder <- at[bytes[at] == as.raw(6)]
  expect_identical(bytes[remainder + 1L], as.raw(2))

  y <- rws_unserialize(bytes)
  expect_identical(y, x)
  expect_true(same_object(y$original, y$alias))
  expect_false(same_object(y$original, y$copy))
})

test_that("a losing matrix trial leaves the ordinary blocks unchanged", {
  scope_envvars(compression_switches)
  set.seed(17)
  binary <- matrix(sample(0:1, 16384L * 20L, TRUE), ncol = 20)
  noise <- matrix(rnorm(8192L * 4L), ncol = 4)

  check_fallback <- function(m) {
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_MATRIX_ROWS = 0)
      before <- rws_serialize(m, mode)
      Sys.unsetenv("RWS_MATRIX_ROWS")
      after <- rws_serialize(m, mode)
      expect_identical(after, before)
      expect_false(has_feature(after, "matrix_rows"))
      expect_identical(rws_unserialize(after), m)
    }
  }

  # Two constant blocks of row indexes and eight two-value columns
  # beat literal blocks but would exceed the reader's expansion limit.
  check_fallback(matrix(rep(c(0, 1), each = 65536L, times = 8L), ncol = 8))
  check_fallback(binary)
  check_fallback(noise)
  check_fallback(array(binary, c(4096, 4, 20)))

  # The same rows compress well as soon as the matrix reaches 1,024 rows.
  m <- noise[sample.int(64L, 1024L, TRUE), ]
  check_fallback(m[-1L, ])
  bytes <- rws_serialize(m, "compact")
  expect_true(has_feature(bytes, "matrix_rows"))
  expect_identical(rws_unserialize(bytes), m)

  # The substring is still buffered when the matrix trial runs. It needs
  # the prefix from the full text block even after the trial loses.
  text <- paste(sample(letters, 2^18, TRUE), collapse = "")
  buffered <- list(text, substr(text, 1L, 12000L), binary)
  check_fallback(buffered)
  expect_true(any(written_blocks(rws_serialize(buffered, "compact"))$method == 3L))

  # A discarded sort must not move a later reference or predictor key.
  key <- sample.int(31L, 4096L, TRUE)
  later <- list(key, binary, key[], runif(31L)[key])
  Sys.setenv(RWS_MATRIX_ROWS = 0, RWS_PREDICT = 1, RWS_DEDUP_PAYLOADS = 1)
  ordinary <- rws_serialize(later)
  totals <- .Call(rws:::r_rws_diagnostics, later)
  Sys.setenv(RWS_MATRIX_ROWS = 1)
  expect_identical(rws_serialize(later), ordinary)
  expect_identical(written_bytes(later, TRUE), ordinary)
  tried <- .Call(rws:::r_rws_diagnostics, later)
  expect_gt(tried[["numbered_rows"]], 0)
  written <- !names(totals) %in% c("numbered_rows", "blocks_measured")
  expect_identical(tried[written], totals[written])
  expect_gt(totals[["lookup"]], 0)
  expect_identical(rws_unserialize(ordinary), later)

  for (mode in c("none", "fast")) {
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    before <- rws_serialize(m, mode)
    Sys.setenv(RWS_MATRIX_ROWS = 1)
    expect_identical(rws_serialize(m, mode), before)
  }
})

test_that("matrix dimensions, row counts and indexes are checked before use", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "matrix_rows")
  # Feature bit 38 permits a single column.
  column <- set_features(header, "matrix_column")
  marker <- as.raw(c(254, rep(255, 8), 1))
  stream <- function(n = 1024, columns = 2, count = 1, index = 0L, tag = 12, values = c(2L, 3L),
                     prefix = header) {
    data <- c(
      as.raw(tag), marker, varints(c(n, columns, count)),
      writeBin(rep(index, 1024), raw()), writeBin(values, raw()), as.raw(31)
    )
    with_digest(c(prefix, varints(length(data)), as.raw(0), data))
  }
  expect_identical(rws_unserialize(stream()), rep(2:3, each = 1024))
  expect_identical(rws_unserialize(stream(columns = 1, values = 2L, prefix = column)), rep(2L, 1024))
  expect_identical(rws_unserialize(stream(prefix = column)), rep(2:3, each = 1024))
  expect_error(rws_unserialize(stream(columns = 1, values = 2L)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(index = 1L)), "invalid matrix row index")
  expect_error(rws_unserialize(stream(index = -1L)), "invalid matrix row index")
  expect_error(rws_unserialize(stream(count = 0)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(count = 1025)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(n = 1023)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(n = 524289)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(n = 524288, columns = 64)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(columns = 0)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(columns = 257)), "invalid matrix row counts")
  expect_error(rws_unserialize(stream(tag = 15)), "invalid matrix row dictionary")
})

test_that("the trials of a layout take no working space from R", {
  skip_if_not(capabilities("profmem"), "R was built without memory profiling")

  scope_envvars(compression_switches)
  set.seed(440)
  rows <- 65539L
  d <- data.frame(id = sample.int(20003L), x = rnorm(20003L), y = rnorm(20003L))
  # Each with the feature bit of the layout whose trial it is for. Listed
  # so that one write of them all needs 256 KiB of space, then 2 MiB,
  # then 0.6 MiB, then 2 MiB again: the writer's buffer grows once and
  # then serves a smaller trial and one of its own size.
  cases <- list(
    list(x = rbind(seq_len(70001L), rpois(70001L, 10), sample.int(5L, 70001L, TRUE)), features = "wide"),
    list(x = matrix(rnorm(113L * 6L), ncol = 6)[sample.int(113L, rows, TRUE), ], features = "matrix_rows"),
    list(x = list(d, d[order(d$id), ]), features = "row_maps"),
    list(x = rnorm(5000L)[sample.int(5000L, rows, TRUE)], features = "matrix_column")
  )
  combined <- list(x = lapply(cases, `[[`, "x"), features = vapply(cases, `[[`, "", "features"))
  cases <- c(cases, list(combined))

  for (case in cases) {
    # R allocates the bytes it returns. A trial that took its space from
    # R as well added 256 KiB to 2 MiB, which stayed allocated until the
    # next collection (#440).
    sizes <- large_allocations(bytes <- rws_serialize(case$x, "compact"))
    for (feature in case$features)
      expect_true(has_feature(bytes, feature))
    expect_lt(sum(sizes), length(bytes) + 65536)
    expect_identical(rws_unserialize(bytes), case$x)
  }
})
