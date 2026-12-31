# Inputs to tools/write-format-fixtures.R and expected values for the reader.

# The class name is part of the frozen wrapper fixture.
fixture_wrapper_class <- "v1_square"

# Use small, deterministic integer calculations so that checking every
# element needs neither a reference file nor a particular R random seed.
fixture_keys <- function(n = 1024L) {
  as.integer((seq_len(n)^2 * 7919) %% 104729)
}

# Use the NaN bits in the snapshot, including the sign, on every platform.
fixture_nan <- readBin(as.raw(c(0, 0, 0, 0, 0, 0, 248, 127)), "double", 1L, endian = "little")

# The byte compiler can pool the literals 0 and -0 into one constant.
fixture_negative_zero <- readBin(as.raw(c(0, 0, 0, 0, 0, 0, 0, 128)), "double", 1L, endian = "little")

# The square root that IEEE 754 asks for, which is the double nearest
# the root. sqrt() does not give it everywhere: under R before 4.6 on
# Windows it is a place off for about one argument in 4,000, 53898.25
# among them (#627). So a step of Newton's method follows it, from an
# exact remainder: the two halves of the root give the bits that its
# square rounds away.
fixture_sqrt <- function(x) {
  stopifnot(is.finite(x), x > 0)

  root <- sqrt(x)
  high <- root * (2^27 + 1)
  high <- high - (high - root)
  low <- root - high
  square <- root * root
  rounded_away <- ((high * high - square) + 2 * high * low) + low * low

  root + ((x - square) - rounded_away) / (2 * root)
}

fixture_decimal_prediction <- function() {
  steps <- fixture_keys(8192L) %% 9L - 4L
  prices <- (15000L + cumsum(steps)) / 100
  prices[c(2L, 7000L)] <- NA_real_
  prices
}

fixture_filters <- function() {
  a <- fixture_keys()
  k <- a %% 23L + 1L
  steps <- a %% 8L
  delta <- cumsum(steps - 3L)
  list(
    replace(a %% 511L, c(1, 777, 1024), c(NA_integer_, -2000000000L, 2000000000L)),
    replace(as.double(a), 1 + 180 * (0:5), c(NA_real_, fixture_nan, fixture_negative_zero, Inf, -Inf, pi)),
    c(NA_integer_, a[1:22] * 1000L)[k],
    c(0, fixture_negative_zero, fixture_nan, Inf, -Inf, NA_real_, pi, (1:16) * pi)[k],
    delta,
    as.double(delta),
    1 + cumsum(steps + 1L) * 2^-40
  )
}

fixture_columns <- function() {
  a <- fixture_keys()
  b <- as.integer((seq_along(a)^2 * 107) %% 65521)
  k <- a %% 23L
  time <- 3600L * k + 1000000L
  list(a, b, as.double(a - b), a %/% 100L, k, time, as.double(time))
}

fixture_lookup <- function() {
  # Nineteen intervening columns leave the first key in the last slot.
  k <- fixture_keys() %% 23L + 1L
  gap <- lapply(1:19, function(i) integer(1024L + i))
  oldest <- c(list(k), gap, list((1:23 * 2^-32)[k]))

  # Publishing the first block of dictionary indices shifts the key
  # from slot one to slot two for the second block.
  key <- rep_len(fixture_keys(8191L) %% 53L, 131072L)
  labels <- paste0("id", key)
  times <- (fixture_keys() %% 10000L) * 3600
  list(oldest, key, labels, labels, times)
}

fixture_radix <- function() {
  clock <- function(m) m %/% 60L * 100L + m %% 60L
  start <- (fixture_keys() %% 128L) * 128L
  end <- seq_along(start)
  list(clock(start), clock(end), start - end)
}

fixture_derived <- function() {
  a <- fixture_keys() - 50000L
  y <- 1.5 * a + 0.25
  y[2:4] <- c(fixture_negative_zero, fixture_nan, NA_real_)
  list(a, a %% 100L, a %/% 100L, y)
}

# Fitted values as the response less the residuals, a total of the
# same two with special values, and an integer difference. A missing
# term predicts zero.
fixture_sums <- function() {
  a <- fixture_keys()
  b <- as.integer((seq_along(a)^2 * 107) %% 65521)
  # A square root has one right rounding, unlike a logarithm.
  y <- fixture_sqrt(a + 0.5)
  r <- b / 8192 - 3
  y[5] <- NA_real_
  total <- y + r
  total[2:4] <- c(fixture_negative_zero, fixture_nan, Inf)
  b[7] <- NA_integer_
  list(y, r, y - r, total, a, b, a - b)
}

# Quotients of two keys, the older over the newer and the newer over the
# older. Integer keys with a missing term, a zero divisor and zero over
# zero, then doubles with special values in either term.
fixture_quotients <- function() {
  a <- fixture_keys()
  b <- as.integer((seq_along(a)^2 * 107) %% 65521)
  a[2] <- NA_integer_
  b[3:4] <- 0L
  a[4] <- 0L
  # A square root has one right rounding, unlike a logarithm.
  x <- fixture_sqrt(seq_along(a) + 0.5)
  e <- fixture_sqrt(b + 0.25)
  x[5:6] <- c(fixture_negative_zero, Inf)
  e[7:8] <- c(fixture_negative_zero, fixture_nan)
  # Zero over zero gives a NaN whose sign is the platform's: the snapshot
  # has the positive one of aarch64, which x86-64 negates.
  q <- a / b
  q[4] <- fixture_nan
  list(a, b, q, x, e, e / x)
}

# The columns of a selection of rows predict later columns: a remainder
# of one, a difference with an ordinary key, and a sum of two of them.
# A missing term predicts zero.
fixture_mapped_keys <- function() {
  id <- fixture_keys(2048L)
  d <- data.frame(id = id, y = fixture_sqrt(id + 0.5))
  sub <- d[seq(2L, 2048L, 2L), ]
  row.names(sub) <- NULL
  r <- (sub$id %% 97L) / 64 - 0.75
  r[3] <- NA_real_
  list(d, sub, sub$id %% 100L, r, sub$y - r, sub$y + sub$id)
}

# What sweep() makes of an array: a table over its first two dimensions
# subtracted, and one over its last divided by. Then scale()'s result for
# an integer matrix, whose two tables are its attributes. The special
# values are no table's doing.
fixture_recycled <- function() {
  a <- array(fixture_keys(4096L) %% 1000L / 8, c(16L, 16L, 16L))
  # A square root has one right rounding.
  swept <- a - fixture_sqrt(seq_len(256L) + 0.5)
  swept[2:4] <- c(fixture_negative_zero, fixture_nan, Inf)
  divided <- a / rep(fixture_sqrt(seq_len(16L) + 0.25), each = 256L)
  divided[5] <- NA_real_

  k <- matrix(fixture_keys(4096L) %% 512L, 512L, 8L)
  k[9] <- NA_integer_
  center <- 16 * fixture_sqrt(1:8 + 0.5)
  scale <- fixture_sqrt(1:8 + 0.75)
  z <- (k - rep(center, each = 512L)) / rep(scale, each = 512L)
  attr(z, "scaled:center") <- center
  attr(z, "scaled:scale") <- scale
  list(a, swept, divided, k, z)
}

fixture_row_maps <- function() {
  id <- fixture_keys(1025L)
  d <- data.frame(id = id, value = (id %% 193L) * 2^-10)
  filtered <- d[2:1025, ]
  reversed <- d[1024:1, ]
  row.names(filtered) <- row.names(reversed) <- NULL
  list(d, filtered, reversed, filtered$id, reversed$value)
}

# A table and three selections of its rows: with the map in a number
# column, with it in a leading character column, whose own source is a
# dictionary, and with rows in another order.
fixture_string_rows <- function() {
  id <- fixture_keys(1536L)
  marked <- "caf\xe9"
  Encoding(marked) <- "latin1"
  few <- c("north", "south", NA, "", marked, enc2utf8(marked))
  region <- few[id %% 6L + 1L]
  code <- sprintf("%d of %s", (id * 7919L) %% 1000003L, c("a", "b", "c")[id %% 3L + 1L])
  # after the codes, a reference to a region takes two bytes and pays for
  # a dictionary
  d <- data.frame(code = code, region = region, id = id, value = (id %% 193L) * 2^-10, stringsAsFactors = FALSE)
  filtered <- d[-(300:310), c("id", "value", "region", "code")]
  leading <- d[id %% 11L != 0L, c("region", "id", "value", "code")]
  reversed <- d[1536:1, ]
  attr(reversed$code, "note") <- reversed$code[1:2]
  row.names(filtered) <- row.names(leading) <- row.names(reversed) <- NULL
  list(d, filtered, leading, reversed, filtered$code, reversed$region)
}

# Thirty vectors and the table's two columns fill the 32 keys of the
# row-map history. The selection's first column is new, and storing it
# would evict the table's first column before the selection uses it.
fixture_row_pins <- function() {
  id <- fixture_keys(1025L)
  d <- data.frame(id = id, value = (id %% 193L) * 2^-10)
  others <- lapply(1:30, function(i) rep(i, 1024L))
  selection <- data.frame(score = fixture_keys(1024L) %% 7L, d[2:1025, ])
  row.names(selection) <- NULL
  c(list(d), others, list(selection))
}

# Ten columns take the first out of the column history. A copy of it is
# written as a reference to its payload, and is the key of the column
# after it.
fixture_reference_columns <- function() {
  key <- fixture_keys(4096L)
  gap <- lapply(1:10, function(i) integer(4096L + i))
  c(list(key), gap, list(key + 0L, -key))
}

# The same for the context history (#517): 24 vectors too short for a
# payload take the first out of it. A copy of the first is written as a
# reference to its payload, and is the newest key of the column after
# it, which is coded from its contexts.
fixture_reference_contexts <- function() {
  k <- fixture_keys(4096L)
  key <- k %% 40L
  step <- k %/% 40L %% 10L
  others <- lapply(1:24, function(i) rep.int(i, 1024L))
  table <- data.frame(key = key + 0L, value = 10L * key + (step > 6L) + (step > 8L))
  c(list(key), others, list(table))
}

fixture_decimals <- function() {
  a <- fixture_keys()
  exponent <- a %% 31L - 15L
  scale <- 10^abs(exponent)
  list((a %% 23L) / 7, ifelse(exponent < 0L, 1 / scale, scale))
}

fixture_ordered <- function() {
  a <- fixture_keys()
  list(
    1 + cumsum(a %% 8L + 1L) * 2^-40,
    1 + cumsum(2^24 + cumsum(a %% 23L)) * 2^-48
  )
}

# The floats nearest hundredths, as a float32 grid holds them: a series
# in small steps, whose differences win, and values within a narrow
# range, whose keys win. Each has floats at the edges of their range,
# and the second has missing values.
fixture_float32 <- function() {
  a <- fixture_keys()
  values <- c((28000L + cumsum(a %% 21L - 10L)) / 100, (28000L + a %% 1000L) / 100)
  floats <- readBin(writeBin(values, raw(), size = 4L), "double", length(values), size = 4L)
  smooth <- floats[seq_along(a)]
  narrow <- floats[-seq_along(a)]
  smooth[c(1, 100, 500)] <- c(fixture_negative_zero, 2^-149, -Inf)
  narrow[c(2, 300, 900)] <- c(NA_real_, NA_real_, fixture_nan)
  list(smooth, narrow)
}

# A float32 grid with time first: hundredths that jump along the first
# dimension and change little along the others, whose differences a
# stride of 16 back win. The element a stride after a missing value
# differs from the key before that value.
fixture_float32_strides <- function() {
  a <- fixture_keys(4608L)
  hundredths <- outer(outer(28000L + fixture_keys(16L) %% 1001L - 500L, 3L * 1:24, "+"), 40L * 1:12, "+")
  values <- (as.vector(hundredths) + a %% 5L - 2L) / 100
  x <- array(readBin(writeBin(values, raw(), size = 4L), "double", length(values), size = 4L), c(16L, 24L, 12L))
  x[c(3, 2000)] <- NA_real_
  x
}

# A float32 grid of tenths that the corners of a cell predict: each is
# the sum of a table over each pair of its three dimensions. The slices of
# the later half are 2^-12 short of their tenths, as steps of #776 were,
# one element is a hundredth, and two are missing.
fixture_float32_lattice <- function() {
  a <- fixture_keys(2048L)
  rows <- matrix(a[1:384] %% 61L, 16L)[rep(1:16, 288L) + 16L * rep(0:23, each = 16L, times = 12L)]
  columns <- rep(matrix(a[385:672] %% 61L, 24L), each = 16L)
  steps <- matrix(a[673:864] %% 61L, 16L)[rep(1:16, 288L) + 16L * rep(0:11, each = 384L)]
  tenths <- 2800L + rows + columns + steps
  values <- (tenths - rep(c(0, 2^-12), each = 2304L)) / 10
  values[100] <- 281.07
  x <- array(readBin(writeBin(values, raw(), size = 4L), "double", length(values), size = 4L), c(16L, 24L, 12L))
  x[c(3, 2000)] <- NA_real_
  x
}

fixture_records <- function() {
  a <- fixture_keys()
  k <- a %% 23L
  lapply(seq_len(512L), function(i) {
    list(id = i, y = a[i + 0:6], x = k[i + 0:4])
  })
}

fixture_payload_window <- function() {
  # A reference to slot 16 and a literal over 1 MiB in the history.
  prefix <- lapply(1:16, function(i) rep(as.raw(i), 16384L))
  x <- rep(as.raw(0:255), length.out = 1048577L)
  list(prefix, x, x[], x)
}

fixture_payloads <- function() {
  # The history holds all 17 literals. The shorter vector takes no slot.
  prefix <- lapply(1:17, function(i) rep.int(i, 4096L))
  a <- fixture_keys()
  rows <- matrix(a[1:160] * pi, ncol = 5L)
  m <- rows[a %% 23L + 1L, ]
  list(prefix, rep.int(-1L, 4095L), m, m, m + 0, prefix[[17L]] + 0L)
}

fixture_hex <- function() {
  # Four deterministic groups of eight hexadecimal digits per key.
  i <- as.double(1:1024)
  parts <- sprintf("%08x", as.integer((i * (i + 1e6) * 40181) %% 2147483647))
  ids <- do.call(paste0, split(parts, rep(1:4, each = 256L)))
  uuid <- sub("^(.{8})(.{4})(.{4})(.{4})(.{12})$", "\\1-\\2-\\3-\\4-\\5", ids)
  x <- ifelse(i[1:256] %% 2L == 0L, ids, uuid)
  x[1:4] <- c(NA_character_, ".", x[10], toupper(x[5]))
  x
}

fixture_text <- function() {
  labels <- c(letters, NA_character_)[1L + fixture_keys(4096L) %% 27L]
  block <- paste(letters[1L + fixture_keys() %% 23L], collapse = "")
  list(
    labels,
    c(sprintf("id%04d", 1:4096), rep(labels, 16L)),
    strrep(block, 512L)
  )
}

# Text on both sides of packed integers. The second text is part of the
# first, which its prefix has only by reaching back past the integers.
fixture_prefix_runs <- function() {
  text <- paste(letters[1L + fixture_keys(16384L) %% 23L], collapse = "")
  list(text, rep(1:4, 16384L), substr(text, 1L, 12000L))
}

# A table of coded records (#476): columns that earlier columns, or the
# row before, make likely without fixing them. One row in eleven breaks
# each rule. Doubles have NA, NaN and signed zero, and strings two
# encodings.
fixture_contexts <- function(n = 3000L) {
  k <- fixture_keys(n)
  odd <- k %% 11L == 0L
  test <- k %% 23L
  visit <- (seq_len(n) - 1L) %/% 40L %% 9L
  unit <- ifelse(odd, k %/% 11L %% 5L, test %% 5L)
  flag <- ifelse(k %% 13L == 0L, visit < 3L, visit >= 5L)
  flag[k %% 97L == 0L] <- NA
  value <- c(0.5, 1.25, 2, fixture_negative_zero, 10)[unit + 1L]
  value[k %% 89L == 0L] <- NA_real_
  value[k %% 83L == 0L] <- fixture_nan
  result <- factor(c("low", "normal", "high")[ifelse(odd, k %% 3L, unit %% 3L) + 1L], c("low", "normal", "high"))
  words <- c("caf\u00e9", iconv("caf\u00e9", "UTF-8", "latin1"), "na\u00efve", NA)
  label <- words[ifelse(odd, k %% 4L, test %% 4L) + 1L]
  state <- integer(n)
  for (i in seq_len(n)[-1L])
    state[i] <- if (k[i] %% 17L == 0L) k[i] %% 6L else state[i - 1L]
  data.frame(test, visit, unit, flag, value, result, label, state, stringsAsFactors = FALSE)
}

# A column of more labels than a local dictionary holds, about 4,130 in
# 17,000 rows, which the column before it decides (#485). One label is
# NA, and two are a word in two encodings.
fixture_large_contexts <- function(n = 17000L) {
  group <- fixture_keys(n) %% 4200L
  id <- sprintf("id-%04d", group)
  id[group == 7L] <- NA
  id[group == 11L] <- "caf\u00e9"
  id[group == 13L] <- iconv("caf\u00e9", "UTF-8", "latin1")
  data.frame(group, id, stringsAsFactors = FALSE)
}

# A planned reading follows from its id. The actual reading comes
# first in the data frame, last among the three measurements on disk.
fixture_column_order <- function() {
  k <- fixture_keys(16384L)
  id <- k %% 100L
  planned <- (id * 127L) %% 1440L
  delay <- k %/% 100L %% 21L - 10L
  data.frame(id, actual = planned + delay, planned, delay)
}

# An event log (#486): start times that rise by a few common gaps, ends a
# common duration after them, minutes a few after the integers planned,
# integer totals a little over integer visits, both with NA, and an
# integer count of admissions so far. Times are whole seconds, as doubles.
fixture_context_steps <- function(n = 3000L) {
  k <- fixture_keys(n)
  start <- 1.6e9 + cumsum(c(0, 60, 60, 120, 300, 3600)[k %% 6L + 1L])
  end <- start + c(300, 600, 900, 1800)[k %/% 7L %% 4L + 1L] + k %% 13L
  planned <- k %% 500L * 3L
  minutes <- planned + c(0, 0, 5, 10, 15)[k %/% 11L %% 5L + 1L]
  visits <- replace(k %% 40L, k %% 101L == 0L, NA)
  total <- replace(visits + c(0L, 0L, 1L, 2L)[k %/% 3L %% 4L + 1L], k %% 103L == 0L, NA)
  admitted <- cumsum(c(0L, 0L, 0L, 0L, 1L, 1L, 2L, 7L)[k %/% 5L %% 8L + 1L])
  data.frame(
    start = .POSIXct(start, tz = "UTC"),
    end = .POSIXct(end, tz = "UTC"),
    planned,
    minutes,
    visits,
    total,
    admitted
  )
}

# Tables whose last end is coded from its differences from a column
# written through a row map: the second table is the first's rows
# backwards, and the third has its start a few minutes before the end.
fixture_mapped_steps <- function() {
  x <- fixture_context_steps()
  first <- x[c("planned", "start")]
  second <- first[rev(seq_len(nrow(first))), ]
  rownames(second) <- NULL
  third <- data.frame(planned = second$planned, end = second$start + unclass(x$end) - unclass(x$start))
  list(first, second, third)
}

fixture_strings <- function() {
  ids <- sprintf("item-%04d", 1:1024)
  list(ids, rev(ids))
}

fixture_wide <- function() {
  n <- 16384L
  rbind(seq_len(n), rep_len(0:1, n), rep(0L, n), rep(NA_integer_, n))
}

# More than 16 rows for the same layout (#461): a running total in each.
fixture_wide_rows <- function() {
  steps <- matrix(fixture_keys(65536L) %% 5L, 2048L, 32L)
  m <- t(apply(steps, 2L, cumsum))
  m[3L, 5L] <- NA_integer_
  m
}

fixture_masks <- function() {
  missing <- fixture_keys(4096L) %% 3L == 0L
  first <- replace(integer(4096L), missing, NA_integer_)
  values <- rep(NA_real_, 4096L)
  values[!missing] <- rep_len(c(0, fixture_negative_zero, fixture_nan, 1), sum(!missing))
  list(first, values, values, values[])
}

fixture_transpose <- function() {
  a <- matrix(rep_len(1:17, 4096L), 128L)
  b <- t(a)
  attr(b, "note") <- "transposed"
  list(a, b, b)
}

# Rows and columns of an earlier matrix: in its order, which takes a
# bitmap, and in another, which takes the number of each. The doubles
# carry values that only a copy of their bits restores.
fixture_matrix_selections <- function() {
  x <- matrix(fixture_keys(4096L), 64L)
  d <- matrix(
    c(0, fixture_negative_zero, NA_real_, fixture_nan, -Inf, Inf, fixture_keys(2042L) * pi),
    64L
  )
  rows <- order(fixture_keys(64L))[1:40]
  columns <- order(fixture_keys(32L))[1:20]
  list(x, x[3:50, ], x[rows, ], x[, 5:40], x[, c(64:33, 1:8)], d, d[1:40, ], d[rows, ], d[, columns])
}

# A key over the 24 MiB that it counts against its history, of zeros but
# for its last 2,048 elements: the last block of the doubles that follow
# from it is past those 24 MiB. Then two columns selected from a matrix
# over 24 MiB.
fixture_long_keys <- function() {
  tail <- as.double(fixture_keys(2048L))
  key <- c(numeric(3145728L), tail)
  m <- matrix(0, 1024L, 3080L)
  m[, 3079:3080] <- tail
  list(key, 1.5 * key, m, m[, 3079:3080])
}

# Integers that follow from the 17th and the 32nd newest key, which have the
# numbers after those of mapped columns.
fixture_derived_history <- function() {
  key <- fixture_keys(2048L)
  gap <- lapply(1:30, function(i) rep(i, 2048L + i))
  c(list(key), gap[1:16], list(key %% 10L), gap[17:30], list(key %/% 10L))
}

fixture_vector_dictionary <- function() {
  # Thousands of distinct values repeat far apart, as fitted values do.
  # The writer tries a dictionary only where at most two in five sampled
  # values are repeats.
  keys <- c(1:6, 1L + fixture_keys(4090L) %% 3000L)
  values <- c(0, fixture_negative_zero, NA_real_, fixture_nan, -Inf, Inf, fixture_keys(2994L) * pi)
  doubles <- values[keys]
  integers <- c(NA_integer_, fixture_keys(2999L) * 1000L)[keys]
  list(doubles, doubles, integers)
}

fixture_shared_dictionaries <- function() {
  keys <- fixture_keys(680L)
  order <- order(fixture_keys())
  values <- c(0, fixture_negative_zero, NA_real_, fixture_nan, Inf, -Inf, keys[-(1:6)] * pi)
  x <- values[c(seq_along(keys), 1:344)[order]]
  list(x, rev(x), replace(x[order], 1L, -pi))
}

# What LINPACK's dqrdc2 makes of a matrix of full rank, in arithmetic that
# is the same on every platform: R's own, an element at a time, with the
# sums added in order. qr() goes through a BLAS, which rounds the steps on
# a row in one of two ways, and its sums in more. With 'off', a row and a
# column, that element is left a place or two off what its steps give, as
# a BLAS that computes one row differently leaves it, and the columns
# after it are computed from that. 'dot' sums the dot products.
fixture_dot <- function(a, b) {
  Reduce(`+`, a * b)
}

# A dot product as the kernels of other BLAS libraries sum one: in four
# lanes, each in order, and the lanes in pairs at the end.
fixture_dot_lanes <- function(a, b) {
  products <- a * b
  lane <- seq_along(products) %% 4L
  sums <- numeric(4L)
  for (j in 0:3)
    sums[j + 1L] <- Reduce(`+`, products[lane == j], 0)
  (sums[1L] + sums[2L]) + (sums[3L] + sums[4L])
}

# With 'aux', also what dqrdc2 keeps of each reflection beside the matrix.
fixture_householder <- function(x, off = NULL, dot = fixture_dot, aux = FALSE) {
  n <- nrow(x)
  p <- ncol(x)
  qraux <- numeric(p)
  for (l in seq_len(p)) {
    rows <- l:n
    norm <- fixture_sqrt(dot(x[rows, l], x[rows, l]))
    if (x[l, l] < 0)
      norm <- -norm
    x[rows, l] <- x[rows, l] * (1 / norm)
    if (identical(off[2L], l))
      x[off[1L], l] <- x[off[1L], l] * (1 + 2^-52)

    x[l, l] <- 1 + x[l, l]
    qraux[l] <- x[l, l]
    for (j in seq_len(p - l) + l) {
      t <- -dot(x[rows, l], x[rows, j]) / x[l, l]
      x[rows, j] <- x[rows, j] + t * x[rows, l]
    }
    x[l, l] <- -norm
  }
  if (aux) list(qr = x, qraux = qraux) else x
}

# The model matrix of a fit: an intercept, indicators, whole numbers and
# decimals, and a last column that is none of those.
fixture_model_matrix <- function(n = 1100L) {
  a <- fixture_keys(n)
  cbind(1, a %% 2L, (a %% 5L == 1L) + 0, a %% 97L, (a %% 1000L) / 100, fixture_sqrt(a %% 89L + 1))
}

# QR matrices as lm() and glm() keep them:
#
#   plain     of a fit whose every column is a decimal
#   off       with an element off in the third column, and a last column
#             that is no decimal
#   weighted  of a weighted fit: each row of the model matrix is multiplied
#             by the square root of its weight, which is one of seven
#   ramp      of a weighted fit in which no two rows have the same weight
#   repeated  of a weighted fit of 4,100 rows with 1,788 weights that are
#             no decimals, which repeat far apart: enough rows, and few
#             enough repeats, for the scales to take a dictionary
fixture_qr <- function() {
  x <- fixture_model_matrix()
  n <- nrow(x)
  long <- fixture_model_matrix(4100L)
  list(
    plain = fixture_householder(x[, 1:5]),
    off = fixture_householder(x, off = c(700L, 3L)),
    weighted = fixture_householder(x[, 1:5] * fixture_sqrt((fixture_keys(n) %% 7L + 1) / 4)),
    ramp = fixture_householder(x[, 1:5] * (1 + seq_len(n) / 4096)),
    repeated = fixture_householder(
      long[, 1:3] * fixture_sqrt(1 + fixture_sqrt(fixture_keys(4100L) %% 2050L + 2) / 64)
    )
  )
}

# A QR matrix as qr() computes it, of a model matrix that is none of the
# above, so that nothing written before it predicts it. R's own BLAS
# fuses the multiply and the add of a step on arm64, where the fixture
# was written, and rounds each on x86-64, so the result is the fixture's
# only there: here it is for the fixture to be written from, and for what
# a reader makes of the fixture to be near.
fixture_qr_native <- function() {
  b <- as.integer((seq_len(1100L)^2 * 107) %% 65521)
  qr(cbind(1, b %% 3L, b %% 61L, (b %% 1000L) / 100))$qr
}

# The steps of dqrsl that lm.fit() has it take: the reflections of 'qr' go
# over 'x' in order, which leaves the effects, and over the effects without
# those of the coefficients in reverse, which leaves the residuals. Each
# step rounds twice, as R's own BLAS rounds one on x86-64.
fixture_reflect <- function(x, qr, steps, dot = fixture_dot) {
  n <- length(x)
  for (j in steps) {
    rows <- j:n
    v <- qr$qr[rows, j]
    v[1L] <- qr$qraux[j]
    t <- -dot(v, x[rows]) / qr$qraux[j]
    x[rows] <- x[rows] + t * v
  }
  x
}

# Fits as lm() keeps them, with their elements in the order it has them in,
# and without those that say nothing of the numbers:
#
#   plain     of a response in doubles that the fit keeps by itself
#   weighted  of a response in integers that is the first column of the
#             model frame, with weights and an offset
#
# The fixture has the weights below; a test gives others.
fixture_fit <- function(weights = NULL) {
  x <- fixture_model_matrix()[, 1:5]
  n <- nrow(x)
  p <- ncol(x)
  keys <- fixture_keys(n)
  if (is.null(weights))
    weights <- (keys %% 7L + 1) / 4
  fit <- function(y, weights = NULL, offset = NULL) {
    roots <- if (is.null(weights)) 1 else fixture_sqrt(weights)
    qr <- fixture_householder(x * roots, aux = TRUE)
    start <- (if (is.null(offset)) y else y - offset) * roots
    effects <- fixture_reflect(start, qr, seq_len(p))
    residuals <- fixture_reflect(replace(effects, seq_len(p), 0), qr, rev(seq_len(p))) / roots
    qr <- structure(c(qr, list(pivot = seq_len(p), tol = 1e-07, rank = p)), class = "qr")
    list(residuals = residuals, effects = effects, weights = weights, rank = p, qr = qr, df.residual = n - p, offset = offset)
  }

  y <- (keys %% 4093L) / 16
  plain <- fit(y)
  plain$y <- y
  counts <- keys %% 4093L
  weighted <- fit(counts, weights, (keys %% 13L) / 8)
  weighted$model <- data.frame(counts = counts, visits = x[, 4L])
  list(plain = plain[lengths(plain) > 0L], weighted = weighted)
}

# The fits of fixture_fit() with elements that no step gives: the first of
# the effects below those of the coefficients, one further down and the last
# two, and others of the residuals.
fixture_fit_corrected <- function() {
  lapply(fixture_fit(), function(fit) {
    n <- length(fit$effects)
    rows <- c(fit$rank + 1L, 700L, n - 1L, n)
    fit$effects[rows] <- fit$effects[rows] * (1 + 2^-52)
    fit$residuals[c(30L, 400L)] <- c(NA, -0.5)
    fit
  })
}

# Fits whose model matrix is mostly looked up in the model frame, with the
# elements of fixture_fit() that rws looks at and in the order that lm() has
# them in:
#
#   plain     to strings, a factor and logicals, with treatment contrasts
#   weighted  to a factor with a level that is in the first rows only and
#             other contrasts, whose frame is a list ahead of the matrix
fixture_qr_lookups <- function() {
  n <- 1536L
  keys <- fixture_keys(n)
  marked <- "caf\xe9"
  Encoding(marked) <- "latin1"
  shop <- c("north", "south", "", marked, enc2utf8(marked))[keys %% 5L + 1L]
  size <- factor(c("small", "medium", "large")[(keys %/% 5L) %% 3L + 1L], c("small", "medium", "large"))
  open <- (keys %/% 15L) %% 4L == 0L
  price <- (keys %% 997L) / 4
  y <- (keys %% 4093L) / 16

  x <- cbind(1, vapply(1:4, function(k) (keys %% 5L == k) + 0, numeric(n)), size == "medium", size == "large", open, price)
  plain <- fixture_householder(unname(x), aux = TRUE)
  effects <- fixture_reflect(y, plain, seq_len(ncol(x)))
  frame <- data.frame(y = y, shop = shop, size = size, open = open, price = price, stringsAsFactors = FALSE)

  rare <- factor(c(rep("once", 2L), c("a", "b", "c")[(keys %/% 7L) %% 3L + 1L][-(1:2)]))
  contrasts <- cbind(c(0.5, -0.25, -0.25, 1), c(0, 0.75, -0.75, 1))[as.integer(rare), ]
  weighted <- fixture_householder(cbind(1, price, contrasts) * fixture_sqrt((keys %% 7L + 1) / 4), aux = TRUE)

  finish <- function(qr) structure(c(qr, list(pivot = seq_len(ncol(qr$qr)), rank = ncol(qr$qr))), class = "qr")
  list(
    plain = list(effects = effects, rank = ncol(x), qr = finish(plain), df.residual = n - ncol(x), model = frame),
    weighted = list(model = list(y, rare), qr = finish(weighted))
  )
}

# A fit as lm.fit() computes it, with its response, as for
# fixture_qr_native(): the fixture's only where the steps are fused.
fixture_fit_native <- function() {
  b <- as.integer((seq_len(1100L)^2 * 113) %% 65521)
  y <- (b %% 4093L) / 16
  c(lm.fit(cbind(1, b %% 5L, b %% 67L, (b %% 1000L) / 100), y), list(y = y))
}

# A list of the names that glm() gives a fit, in its order, with stand-ins
# for the elements that rws does not look at.
fixture_glm_fit <- function(qr, coefficients, eta, mu, mu_eta, weights, y) {
  p <- ncol(qr)
  list(
    coefficients = coefficients,
    residuals = (y - mu) / mu_eta,
    fitted.values = mu,
    effects = numeric(p),
    R = qr[seq_len(p), ],
    rank = p,
    qr = structure(
      # as Fortran leaves the pivot, and not the compact sequence of seq_len()
      list(qr = qr, rank = p, qraux = rep(1.5, p), pivot = seq_len(p) + 0L, tol = 1e-11),
      class = "qr"
    ),
    family = "stand-in",
    linear.predictors = eta,
    deviance = 1,
    aic = 2,
    null.deviance = 3,
    iter = 4L,
    weights = weights,
    prior.weights = rep(1, length(y)),
    df.residual = length(y) - p,
    df.null = length(y) - 1L,
    y = y,
    converged = TRUE,
    boundary = FALSE
  )
}

# Fits whose every element R's arithmetic gives, so that each platform has
# the same ones. Four vectors of each are what glm.fit() computes from the
# others: the linear predictors add the columns of the model matrix times
# their coefficients in order, each product rounded before it is added, as
# the reference BLAS does on x86-64.
#
#   inverse   a weighted fit with the inverse link, whose QR matrix is
#             the weighted one of fixture_qr()
#   identity  an unweighted fit with the identity link, in which the
#             fitted values are the linear predictors in a vector of
#             their own, as glm.fit() leaves them
fixture_glm <- function() {
  x <- fixture_model_matrix()[, 1:5]
  n <- nrow(x)
  key <- fixture_keys(n)
  coefficients <- c(1.5, 0.3, -0.1, 0.007, 0.03)
  eta <- numeric(n)
  for (k in seq_along(coefficients))
    eta <- eta + coefficients[k] * x[, k]
  y <- (key %% 13L + 1) / 8

  w <- fixture_sqrt((key %% 7L + 1) / 4)
  # each fit with linear predictors and a response of its own, as two
  # calls of glm() leave them
  list(
    inverse = fixture_glm_fit(fixture_householder(x * w), coefficients, eta, 1 / eta, -1 / (eta * eta), w * w, y),
    identity = fixture_glm_fit(fixture_householder(x), coefficients, eta + 0, eta + 0, 1, rep(1, n), y + 0)
  )
}

# Fits as glm.fit() computes them, of a response of zeros and ones with
# the logit link and of whole-number counts with the log link. R's BLAS
# and the C library's exp() round as they please, so the result is the
# fixture's only where the fixture was written: here it is for the fixture
# to be written from, and for what a reader makes of the fixture to be near.
fixture_glm_native <- function() {
  b <- as.integer((seq_len(1100L)^2 * 107) %% 65521)
  x <- cbind(1, b %% 3L, b %% 61L, (b %% 1000L) / 100)
  logit <- glm.fit(x, as.double(b %% 7L < 3L), family = stats::binomial())
  counts <- glm.fit(x, b %% 5L, family = stats::poisson())

  # a family is closures, which are no part of what is tested here
  logit$family <- "binomial"
  counts$family <- "poisson"
  list(logit = logit, counts = counts)
}

# 'x' times 'factor' as the reference BLAS computes it where no step is
# fused: each column from zero, a column of 'x' at a time, each product
# rounded before it is added. Every platform rounds this arithmetic alike,
# which is not so for that of %*%.
fixture_product <- function(x, factor) {
  out <- matrix(0, nrow(x), ncol(factor))
  for (l in seq_len(ncol(x))) {
    for (j in seq_len(ncol(factor)))
      out[, j] <- out[, j] + factor[l, j] * x[, l]
  }
  out
}

# Counts times loadings that are too few for a key: as they are, centred,
# and centred and scaled, as prcomp() leaves its scores. Then measures
# times a rotation that is long enough for one. The measures are most of
# the file and have few columns: the fuzzer starts from whole fixtures,
# of no more than the max_len of tests/fuzz/unserialize.options.
fixture_products <- function() {
  n <- 1100L
  counts <- matrix(fixture_keys(6L * n) %% 97L, n)
  center <- (fixture_keys(6L) %% 50L) / 8
  scale <- 1 + (fixture_keys(6L) %% 7L) / 3
  loadings <- matrix((fixture_keys(18L) %% 201L - 100) / 77, 6L)
  centred <- counts - rep(center, each = n)
  measures <- matrix(fixture_keys(8L * n) / 128, n)
  rotation <- matrix((fixture_keys(1200L) %% 2001L - 1000) / 977, 8L)

  list(
    counts = counts,
    loadings = loadings,
    center = center,
    scale = scale,
    plain = fixture_product(counts, loadings),
    centred = fixture_product(centred, loadings),
    scaled = fixture_product(centred / rep(scale, each = n), loadings),
    measures = measures,
    rotation = rotation,
    rotated = fixture_product(measures, rotation)
  )
}

fixture_product_native <- function() {
  x <- fixture_products()
  x$measures %*% x$rotation
}

fixture_dominant <- function() {
  keys <- fixture_keys(4096L)
  at <- keys %% 20L == 0L
  integers <- replace(rep(-9999L, length(keys)), at, keys[at] %% 4096L)
  doubles <- replace(rep(NA_real_, length(keys) + 1L), which(at), keys[at] / 16)
  doubles[1:4] <- c(0, fixture_negative_zero, Inf, fixture_nan)
  list(integers, doubles)
}

fixture_runs <- function() {
  keys <- fixture_keys(128L)
  values <- c(0, fixture_negative_zero, fixture_nan, NA_real_, keys * pi)
  list(rep(keys, each = 10L), rep(values, c(5L, 9L, 12L, 16L, keys %% 16L + 5L)))
}

# A sum, a quotient and an affine column with a missing term in some rows,
# which predicts NA, the NA that arithmetic leaves, or zero. Every tenth
# target is missing on its own, and the last row's correction is the one
# that stands for that.
fixture_missing_terms <- function() {
  quiet <- readBin(as.raw(c(0xa2, 7, 0, 0, 0, 0, 0xf8, 0x7f)), "double", 1L, endian = "little")
  absent <- seq(3L, 1024L, 7L)
  alone <- seq(10L, 1020L, 10L)
  finish <- function(y, fill, marked) {
    y[absent] <- fill
    y[alone] <- NA
    y[1024L] <- marked
    y
  }

  a <- fixture_keys()
  b <- as.integer((seq_along(a)^2 * 107) %% 65521)
  x <- fixture_sqrt(a + 0.5)
  total <- a + b
  ratio <- x / b
  a[absent] <- NA_integer_
  x[absent] <- NA_real_

  # The marker is 1 in the highest byte.
  marked <- writeBin(ratio[1024L], raw(), endian = "little")
  marked[8L] <- xor(marked[8L], as.raw(1))
  marked <- readBin(marked, "double", 1L, endian = "little")
  list(
    a, b, x,
    finish(total, NA_integer_, bitwXor(total[1024L], 16777216L)),
    finish(ratio, quiet, marked),
    finish(x * 1.5 + 2, 0, fixture_nan)
  )
}

# Prices with rows that have no logarithm, counts, and prices in columns.
fixture_logarithm_keys <- function() {
  keys <- fixture_keys(1100L)
  price <- keys / 100
  price[c(5L, 60L, 61L, 700L)] <- c(0, NA, Inf, 1)
  list(price = price, count = keys %% 5000L, table = matrix(fixture_keys(4L * 300L) / 8, 300L))
}

# Their logarithms, and the differences of those: with every row, and with
# the first one or the first seven of each column left out. A few rows of
# two of them are something else. The C library's log() rounds as it
# pleases, so these are the fixture's only where the fixture was written.
# Here they are for the fixture to be written from, and for what a reader
# makes of the fixture to be near.
fixture_logarithms_native <- function(keys = fixture_logarithm_keys()) {
  change <- c(NA, diff(log(keys$price)))
  change[!is.finite(change)] <- NA
  counts <- replace(log1p(keys$count), c(3L, 500L, 1100L), c(fixture_negative_zero, 0.125, NA))
  returns <- replace(diff(log(keys$table)), c(1L, 299L, 300L), c(0, -0.5, fixture_nan))
  list(
    log = log(keys$price), log1p = counts, log2 = log2(keys$price), log10 = log10(keys$price),
    change = change, returns = returns, weekly = diff(log(keys$table), lag = 7L)
  )
}

fixture_changes <- function() {
  x <- fixture_keys()
  y <- as.double(fixture_keys(1025L))
  at <- c(1L, 256L, 700L, 1024L)
  values <- c(fixture_negative_zero, fixture_nan, NA_real_, Inf)
  list(x, replace(x, at, NA_integer_), y, replace(y, at, values))
}

fixture_timestamps <- function() {
  s <- as.integer((seq_len(8192L)^2 * 7919) %% 2678400)
  sprintf("2023-01-%02d %02d:%02d:%02d", 1L + s %/% 86400L, s %/% 3600L %% 24L, s %/% 60L %% 60L, s %% 60L)
}

# 5,450 of the days from 1871 to 2023, in no order, with repeats,
# missing dates and empty strings.
fixture_dates <- function() {
  k <- as.integer((seq_len(8192L)^2 * 7919) %% 55883)
  x <- format(as.Date("1871-01-01") + k)
  x[c(5L, 4097L)] <- NA
  x[c(6L, 4098L)] <- ""
  x[101:110] <- x[1:10]
  x
}

# Ints without repeats, and doubles with them and with text on both sides.
fixture_digits <- function() {
  keys <- fixture_keys(4096L)
  labels <- sprintf("id-%.0f/x", 123456789012 + 7 * (keys %% 3000L))
  labels[c(5L, 4000L)] <- NA_character_
  list(padded = sprintf("%09d", 100000L + cumsum(keys %% 512L + 1L)), labels = labels)
}

# The rows of each group: of groups in no order, with names as split()
# gives them; of groups one after another, one of them empty; and of two
# groups whose rows something else holds too.
fixture_partitions <- function() {
  group <- fixture_keys(2048L) %% 13L + 1L
  sizes <- c(300L, 0L, 700L, 1L, 499L)
  sorted <- unname(split(seq_len(1500L), factor(rep(seq_along(sizes), sizes), levels = seq_along(sizes))))
  attr(sorted, "note") <- "rows"
  held <- unname(split(seq_len(1200L), fixture_keys(1200L) %% 2L))
  list(scattered = split(seq_along(group), group), sorted = sorted, held = held, second = held[[2L]])
}

fixture_adjacent <- function() {
  initial <- fixture_keys(83L)
  x <- lapply(1:96, function(i) initial + (initial %% 11L - 2L) * i)
  x[[40L]][1:4] <- c(2147483647L, -2147483647L, 0L, NA_integer_)
  x[[41L]][1:4] <- c(-2147483647L, 2147483647L, NA_integer_, 0L)
  x
}

# A prediction on a selection of the data. The named coefficients come
# after the table. One level of the fit never occurs in the new rows.
fixture_predictions <- function() {
  k <- fixture_keys(7500L)
  data <- data.frame(
    x = k[1:2500] / 73,
    count = k[2501:5000] %% 47L,
    unit = c("a", "b", "c")[1L + k[5001:7500] %% 3L],
    size = factor(c("L", "M", "S")[1L + k[1:2500] %% 3L]),
    stringsAsFactors = FALSE
  )
  held <- data[seq_len(nrow(data)) %% 3L != 0L, ]
  beta <- c("(Intercept)" = 1.3, x = 0.17, count = -0.27, unitb = 2.8, unitc = 0.1, unitd = 5, sizeM = 1.1, sizeS = -8)
  held$value <- with(held,
    1.3 + x * 0.17 + count * -0.27 + (unit == "b") * 2.8 + (unit == "c") * 0.1 +
      (size == "M") * 1.1 + (size == "S") * -8
  )
  list(data = data, held = held, fit = list(coefficients = beta))
}
