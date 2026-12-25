has_selection <- function(bytes) has_feature(bytes, "matrix_selections")

test_that("rows or columns of an earlier matrix are written as a selection of it", {
  scope_envvars(compression_switches)
  set.seed(460)
  sources <- list(
    matrix(rnorm(40000L), 400L),
    matrix(sample.int(1e6L, 40000L), 400L),
    matrix(rnorm(40000L), 100L)
  )
  for (x in sources) {
    rows <- sample(nrow(x), nrow(x) %/% 2L)
    columns <- sample(ncol(x), ncol(x) %/% 2L)
    selections <- list(
      x[seq_len(nrow(x) - 50L), ],
      x[sort(rows), ],
      x[rows, ],
      x[rev(seq_len(nrow(x))), ],
      x[, 11:60],
      x[, sort(columns)],
      x[, columns],
      x[, rev(seq_len(ncol(x)))]
    )
    for (selected in selections) {
      v <- list(x, selected)
      bytes <- rws_serialize(v, "compact")
      expect_true(has_selection(bytes))
      expect_identical(written_bytes(v, "compact"), bytes)
      expect_identical(rws_unserialize(bytes), v)

      Sys.setenv(RWS_MATRIX_SELECTIONS = 0)
      off <- rws_serialize(v, "compact")
      Sys.unsetenv("RWS_MATRIX_SELECTIONS")
      expect_false(has_selection(off))
      expect_lt(length(bytes) - length(rws_serialize(x, "compact")), 0.1 * (length(off) - length(bytes)))
    }
  }
})

test_that("a selection keeps its own attributes and aliases, and is a literal to what follows", {
  scope_envvars(compression_switches)
  set.seed(461)
  x <- matrix(rnorm(60000L), 300L, dimnames = list(NULL, paste0("v", 1:200)))
  attr(x, "units") <- "ms"
  train <- x[1:240, ]
  rownames(train) <- paste0("r", 1:240)
  test <- x[241:300, ]

  # A copy and a transpose of a selection are references to it, and a
  # selection can be taken from one.
  v <- list(x, train, train, test, train[], t(train), train[, 1:50], x)
  bytes <- rws_serialize(v, "compact")
  expect_true(has_selection(bytes))
  expect_true(has_feature(bytes, "payloads"))
  expect_true(has_feature(bytes, "transpose"))
  out <- rws_unserialize(bytes)
  expect_identical(out, v)
  expect_true(same_object(out[[2]], out[[3]]))
  expect_true(same_object(out[[1]], out[[8]]))
  expect_false(same_object(out[[2]], out[[5]]))
  expect_lt(length(bytes), 1.01 * length(rws_serialize(x, "compact")))

  # A callback makes the writer copy the source, and a selection of the
  # copy is the same.
  v <- list(x, base::sum, train, test)
  bytes <- rws_serialize(v, "compact")
  expect_true(has_selection(bytes))
  expect_identical(rws_unserialize(bytes), v)

  # A selection is a key for a table recycled along it, and an array
  # written with such a table is a source.
  z <- matrix(round(rnorm(40000L, 280, 15), 2), 400L)
  swept <- sweep(z, 2, colMeans(z))
  part <- z[101:300, ]
  recycled <- list(
    list(z, swept, swept[sample.int(400L, 200L), ]),
    list(z, part, sweep(part, 2, colMeans(part)))
  )
  for (v in recycled) {
    bytes <- rws_serialize(v, "compact")
    expect_true(has_selection(bytes))
    expect_identical(has_feature(bytes, "recycled"), packs_decimals())
    expect_identical(rws_unserialize(bytes), v)
  }

  v <- list(x, train)
  balanced <- rws_serialize(v, "balanced")
  expect_true(has_selection(balanced))
  expect_identical(rws_unserialize(balanced), v)
  Sys.setenv(RWS_MATRIX_SELECTIONS = 0)
  expect_false(has_selection(rws_serialize(v, TRUE)))
  Sys.setenv(RWS_MATRIX_SELECTIONS = 1)
  expect_identical(rws_serialize(v, TRUE), balanced)
  expect_false(has_selection(rws_serialize(v, "none")))

  # Fast mode looks for them too, with or without the history of payloads.
  Sys.unsetenv("RWS_MATRIX_SELECTIONS")
  for (payloads in 0:1) {
    Sys.setenv(RWS_DEDUP_PAYLOADS = payloads)
    for (v in list(list(x, train), list(x, base::sum, train))) {
      fast <- rws_serialize(v, "fast")
      expect_true(has_selection(fast))
      expect_identical(written_bytes(v, "fast"), fast)
      expect_identical(rws_unserialize(fast), v)
      Sys.setenv(RWS_MATRIX_SELECTIONS = 0)
      off <- rws_serialize(v, "fast")
      Sys.unsetenv("RWS_MATRIX_SELECTIONS")
      expect_false(has_selection(off))
      expect_lt(length(fast), 0.6 * length(off))
    }
  }
  v <- list(x, train)

  # It needs no other layout or history to be on.
  set_compression_switches("0")
  Sys.unsetenv("RWS_MATRIX_SELECTIONS")
  bytes <- rws_serialize(v, "compact")
  expect_true(has_selection(bytes))
  expect_identical(rws_unserialize(bytes), v)
  Sys.unsetenv(compression_switches)

  # A selection takes no slot among missing masks on either side, so
  # the vector after it finds the gaps of the one before it.
  y <- matrix(rnorm(65536L), 512L)
  y[sample.int(65536L, 3000L)] <- NA
  gaps <- runif(65536L) < 0.3
  v <- list(y, replace(runif(65536L), gaps, NA), y[sample.int(512L, 256L), ], replace(runif(65536L), gaps, NA))
  bytes <- rws_serialize(v, "compact")
  expect_true(has_selection(bytes))
  expect_true(has_feature(bytes, "missing_masks"))
  expect_true(identical(rws_unserialize(bytes), v, num.eq = FALSE, single.NA = FALSE))
})

test_that("a selection is checked in every bit of every element", {
  scope_envvars(compression_switches)
  set.seed(462)
  # Signed zero and two NaNs that differ in a low byte.
  special <- readBin(as.raw(c(
    0, 0, 0, 0, 0, 0, 0, 128,
    1, 0, 0, 0, 0, 0, 248, 127,
    2, 0, 0, 0, 0, 0, 248, 127
  )), "double", 3, endian = "little")
  bits <- function(m) writeBin(as.vector(m), raw())
  x <- matrix(runif(16384L), 128L)
  x[c(2, 140, 300, 5000, 9000)] <- c(special, NA_real_, Inf)
  # Rows that repeat, of which a selection can name any.
  x[100:103, ] <- x[c(1, 1, 2, 2), ]

  for (selected in list(x[2:120, ], x[c(100:103, 1:60), ], x[, 2:120], x[, 128:3])) {
    v <- list(x, selected)
    bytes <- rws_serialize(v, "compact")
    expect_true(has_selection(bytes))
    expect_identical(bits(rws_unserialize(bytes)[[2]]), bits(selected))

    # One element changed, in its last bit or in the sign of a zero, at
    # either end or in the middle, and not in the first column or row.
    for (at in c(length(selected), length(selected) %/% 2L + 7L, nrow(selected) + 5L)) {
      for (value in list(selected[[at]] * (1 + 2^-52), special[[1]])) {
        changed <- replace(selected, at, value)
        v <- list(x, changed)
        bytes <- rws_serialize(v, "compact")
        expect_false(has_selection(bytes))
        expect_identical(bits(rws_unserialize(bytes)[[2]]), bits(changed))
      }
    }
  }

  # A row with the hash of its source row, so only the comparison of the
  # bytes tells the rows apart. Its first element is the source's, for
  # the first look. This double's bits times the hash's multiplier are
  # 1 modulo 2^64, so in the second column it gives a hash of 1 where +0
  # gives 0, and the lowest bit of the third column flipped cancels that.
  inverse <- readBin(as.raw(c(0x3d, 0x73, 0x37, 0x99, 0xe1, 0x83, 0xde, 0xf1)), "double", endian = "little")
  y <- x
  y[8L, 1:2] <- 0
  changed <- y[2:120, ]
  third <- writeBin(changed[7L, 3L], raw(), endian = "little")
  third[1L] <- xor(third[1L], as.raw(1))
  changed[7L, 2:3] <- c(inverse, readBin(third, "double", endian = "little"))
  v <- list(y, changed)
  bytes <- rws_serialize(v, "compact")
  expect_false(has_selection(bytes))
  expect_identical(bits(rws_unserialize(bytes)[[2]]), bits(changed))

  # The same values in another shape or type are no selection, nor are
  # those of a vector, a matrix with a row of its own, or a larger one.
  y <- matrix(sample.int(1e6L, 16384L), 128L)
  others <- list(
    list(x, matrix(x[1:64, ], 128L)),
    list(as.vector(x), x[1:64, ]),
    list(x, as.vector(x[1:64, ])),
    list(y, y[1:64, ] + 0),
    list(x, rbind(x[1:64, ], 0)),
    list(x[1:64, ], x),
    list(x, matrix(runif(8192L), 64L))
  )
  for (v in others) {
    bytes <- rws_serialize(v, "compact")
    expect_false(has_selection(bytes))
    expect_identical(rws_unserialize(bytes), v)
  }
})

test_that("a selection can follow another, and loses to a smaller literal", {
  scope_envvars(compression_switches)
  set.seed(463)
  x <- matrix(rnorm(40000L), 400L)

  # What could be a selection of either of two matrices, and one whose
  # source is not the newest literal.
  for (v in list(list(x, x[1:300, ], x[1:200, ]), list(x, runif(2000L), x[, 100:1]))) {
    bytes <- rws_serialize(v, "compact")
    expect_true(has_selection(bytes))
    expect_identical(rws_unserialize(bytes), v)
    expect_lt(length(bytes), 1.1 * length(rws_serialize(v[1:2], "compact")))
  }

  # A block of zeros takes fewer bytes than the header of a selection.
  constant <- matrix(0, 2000L, 2L)
  v <- list(constant, constant[1:1500, ])
  bytes <- rws_serialize(v, "compact")
  expect_false(has_selection(bytes))
  expect_identical(rws_unserialize(bytes), v)
})

test_that("a source has to be whole, in the history, and within the most lines", {
  scope_envvars(compression_switches)
  set.seed(464)
  x <- matrix(sample.int(1e6L, 40000L), 400L)
  selected <- x[101:300, ]
  filler <- function(n) lapply(seq_len(n), function(i) rep(i, 1024L))

  # The history of row maps holds 32 literals of 1,024 elements or more.
  for (n in c(31L, 32L)) {
    v <- c(list(x), filler(n), list(selected))
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_selection(bytes), n == 31L)
    expect_identical(rws_unserialize(bytes), v)
  }

  # A data.table's columns are neither a source nor a selection, with
  # nothing but selections to look for the table either.
  table <- structure(list(a = x, b = selected), class = c("data.table", "data.frame"), row.names = 1:2)
  plain <- structure(list(a = x, b = selected), class = "data.frame", row.names = 1:2)
  for (others in c(TRUE, FALSE)) {
    if (!others)
      set_compression_switches("0", c("RWS_DEDUP_PAYLOADS", "RWS_ROW_MAPS"))
    expect_false(has_selection(rws_serialize(list(table, selected), "compact")))
    expect_false(has_selection(rws_serialize(list(x, table), "compact")))
    expect_true(has_selection(rws_serialize(list(plain, selected), "compact")))
    expect_true(has_selection(rws_serialize(list(x, plain), "compact")))
    Sys.unsetenv(compression_switches)
  }

  # A matrix of more rows than a selection takes its lines from, and
  # one that is just within them.
  for (rows in c(524288L, 524289L)) {
    long <- matrix(seq_len(2L * rows), rows)
    v <- list(long, long[5:2000, ])
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_selection(bytes), rows == 524288L)
    expect_identical(rws_unserialize(bytes), v)
  }

  # Fast mode looks for no less than a 32nd of a source.
  for (rows in c(2048L, 2049L)) {
    wide <- matrix(sample.int(1e6L, 16L * rows), rows)
    v <- list(wide, wide[101:164, ])
    for (mode in c("fast", "balanced")) {
      bytes <- rws_serialize(v, mode)
      expect_identical(has_selection(bytes), mode == "balanced" || rows == 2048L)
      expect_identical(rws_unserialize(bytes), v)
    }
  }

  # A key keeps all of a literal of up to 64 MiB, and a source over the
  # 24 MiB that it counts needs bit 31 too.
  for (rows in c(2047L, 2049L)) {
    large <- matrix(0, rows, 1536L)
    large[, 1] <- seq_len(rows)
    v <- list(large, large[1:1024, ])
    bytes <- rws_serialize(v, "compact")
    expect_true(has_selection(bytes))
    expect_identical(has_feature(bytes, "long_keys"), rows == 2049L)
    expect_identical(rws_unserialize(bytes), v)

    # After a callback the writer has only the first 24 MiB of a key.
    v <- list(large, base::sum, large[1:1024, ])
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_selection(bytes), rows == 2047L)
    expect_false(has_feature(bytes, "long_keys"))
    expect_identical(rws_unserialize(bytes), v)

    # Only the smaller makes the writer keep the longer history: two of
    # the larger would fill it with copies at a callback. A matrix product
    # takes its source from that history too.
    other <- large + 1
    copies <- history_copies(list(large, other, base::sum), "compact")
    Sys.setenv(RWS_MATRIX_SELECTIONS = 0, RWS_PRODUCTS = 0)
    without <- history_copies(list(large, other, base::sum), "compact")
    Sys.unsetenv(c("RWS_MATRIX_SELECTIONS", "RWS_PRODUCTS"))
    expect_identical(copies > without, rows == 2047L)
  }

  # Without derived columns, which fast mode never has, the larger is a
  # source only in a history that an earlier matrix of up to 24 MiB started.
  large <- matrix(0, 2049L, 1536L)
  large[, 1] <- seq_len(2049L)
  small <- matrix(sample.int(1e6L, 2048L), 1024L)
  Sys.setenv(RWS_MATRIX_SELECTIONS = 1, RWS_DERIVED = 0)
  for (mode in c("fast", "balanced", "compact")) {
    for (started in c(FALSE, TRUE)) {
      v <- c(if (started) list(small), list(large, large[1:1024, ]))
      bytes <- rws_serialize(v, mode)
      expect_identical(has_selection(bytes), started)
      expect_identical(has_feature(bytes, "long_keys"), started)
      expect_identical(rws_unserialize(bytes), v)
    }
  }
  Sys.unsetenv(c("RWS_MATRIX_SELECTIONS", "RWS_DERIVED"))

  # A key keeps no more than 64 MiB of a literal.
  skip_if(under_valgrind(), "too slow")
  for (rows in c(5461L, 5462L)) {
    large <- matrix(0, rows, 1536L)
    large[, 1] <- seq_len(rows)
    v <- list(large, large[1:1024, ])
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_selection(bytes), rows == 5461L)
    expect_identical(rws_unserialize(bytes), v)
  }

  # Two of the larger fill the history that a smaller matrix started,
  # and a selection of over 24 MiB can be of the older, until the next
  # literal of 1,024 elements or more leaves it no room.
  older <- matrix(0, 4096L, 1536L)
  older[, 1] <- seq_len(4096L)
  newer <- older
  newer[, 2] <- 1
  for (gap in c(FALSE, TRUE)) {
    v <- c(list(small, older, newer), if (gap) list(rnorm(1024L)), list(older[1:2100, ]))
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_selection(bytes), !gap)
    expect_identical(has_feature(bytes, "long_keys"), !gap)
    expect_identical(rws_unserialize(bytes), v)
  }
})

test_that("rows that agree with a source in most columns are not a selection of it", {
  scope_envvars(compression_switches)
  set.seed(465)
  # A look at a few of the columns finds the rows of each of these in the
  # source. The one that is a selection is found among the others.
  x <- matrix(rnorm(40000L), 400L)
  edited <- function(i) {
    out <- x[101:300, ]
    out[i, 100L] <- 0
    out
  }
  for (mode in c("fast", "balanced", "compact")) {
    v <- list(x, edited(1L))
    bytes <- rws_serialize(v, mode)
    expect_false(has_selection(bytes))
    expect_identical(rws_unserialize(bytes), v)

    # the other modes write what changed from the matrix before instead
    v <- list(x, edited(1L), edited(2L), x[101:300, ])
    bytes <- rws_serialize(v, mode)
    expect_identical(has_selection(bytes), mode == "fast")
    expect_identical(rws_unserialize(bytes), v)
  }

  # zeros and ones, of which every first element is in every other matrix
  binary <- function() matrix(as.double(runif(40000L) < 0.5), 400L)
  y <- binary()
  v <- list(y, binary(), binary(), y[101:300, ])
  for (mode in c("fast", "balanced", "compact")) {
    bytes <- rws_serialize(v, mode)
    expect_true(has_selection(bytes))
    expect_identical(rws_unserialize(bytes), v)
  }
})

test_that("a matrix that changes while it is written is a source as it was before or after", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(466)
  # A write to a file can look for an interrupt between the blocks of a
  # vector that is too long to be a payload to refer to. What handles the
  # interrupt here changes the matrix in place, and the second matrix is
  # rows of what it then is.
  x <- matrix(rnorm(2200000L), 1000L)
  changed <- x + 0
  changed[100L] <- -1
  v <- list(x, changed[1:900, ])
  change <- function(condition) {
    taken <<- taken + 1
    serialize(changing_when_written(x), NULL)
    invokeRestart("resume")
  }

  path <- tempfile()
  on.exit(unlink(path))
  for (mode in c("fast", "balanced", "compact")) {
    x[100L] <- 0
    v[[1L]] <- x
    taken <- 0
    withCallingHandlers(
      .Call(rws:::r_rws_write_interrupted, v, path, mode, FALSE),
      interrupt = change
    )
    expect_identical(taken, 1)
    expect_identical(x[100L], -1)

    out <- rws_read(path)
    expect_true(out[[1L]][100L] %in% c(0, -1))
    expect_true(identical(out[[2L]], v[[2L]]))
  }
})

test_that("a selection checks its feature bit, type, source, shape and line numbers", {
  # The wire layout, without the writer: a 32 by 32 integer matrix, which
  # needs no dimensions to be a source, and half of its rows or columns.
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "matrix_selections")
  marker <- as.raw(c(246, rep(255, 8), 1))
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  m <- matrix(1:1024, 32L)
  half <- as.raw(c(255, 255, 0, 0))
  stream <- function(slot = 0L, mode = 1L, lines = 16L, across = 32L, body = half, tag = 12L) {
    data <- c(
      as.raw(c(17, 2, 12)), varints(1024), writeBin(as.vector(m), raw()),
      as.raw(tag), marker, as.raw(c(slot, mode)), varints(lines), varints(across), body, as.raw(31)
    )
    with_digest(c(header, stored(data)))
  }
  second <- function(...) rws_unserialize(stream(...))[[2]]
  numbers <- function(lines) writeBin(as.integer(lines - 1L), raw())

  expect_identical(second(), as.vector(m[1:16, ]))
  expect_identical(second(mode = 5L), as.vector(m[, 1:16]))
  expect_identical(second(lines = 4L, body = as.raw(c(1, 128, 0, 129))), as.vector(m[c(1, 16, 25, 32), ]))
  expect_identical(second(mode = 2L, lines = 3L, body = numbers(c(32, 1, 6))), as.vector(m[c(32, 1, 6), ]))
  expect_identical(second(mode = 6L, lines = 3L, body = numbers(c(32, 1, 6))), as.vector(m[, c(32, 1, 6)]))
  # The shared extent need not be that of the matrix the source was.
  expect_identical(second(lines = 2L, across = 256L, body = as.raw(5)), as.vector(matrix(1:1024, 4L)[c(1, 3), ]))

  for (tag in c(11, 14, 15))
    expect_error(rws_unserialize(stream(tag = tag)), "invalid matrix selection[)]")
  expect_error(rws_unserialize(stream(tag = 13)), "invalid matrix selection source")
  # A selection with no literal before it has no history to look in.
  first <- c(as.raw(c(17, 1, 12)), marker, as.raw(c(0, 1)), varints(16L), varints(32L), half, as.raw(31))
  expect_error(rws_unserialize(with_digest(c(header, stored(first)))), "invalid matrix selection source")
  expect_error(rws_unserialize(stream(slot = 1)), "invalid matrix selection source")
  for (mode in c(0, 3, 4, 7, 8, 9))
    expect_error(rws_unserialize(stream(mode = mode)), "invalid matrix selection dimensions")
  for (across in c(0, 3, 2048))
    expect_error(rws_unserialize(stream(across = across)), "invalid matrix selection dimensions")
  for (lines in c(0, 33))
    expect_error(rws_unserialize(stream(lines = lines)), "invalid matrix selection dimensions")
  for (lines in c(15, 17))
    expect_error(rws_unserialize(stream(lines = lines)), "invalid matrix selection bitmap")
  expect_error(rws_unserialize(stream(lines = 2L, across = 256L, body = as.raw(0x30))),
               "invalid matrix selection bitmap")
  expect_error(rws_unserialize(stream(mode = 2L, lines = 3L, body = numbers(c(32, 1, 33)))),
               "invalid matrix selection index")
  expect_error(rws_unserialize(stream(mode = 6L, lines = 3L, body = numbers(c(0, 1, 6)))),
               "invalid matrix selection index")

  header <- set_features(header, "matrix_selections", value = FALSE)
  expect_error(rws_unserialize(stream()), "invalid matrix selection[)]")
  header <- set_features(header, "matrix_selections")

  # A literal of constant-packed blocks of 65,536 zeros each: one integer
  # past the most lines of a source, then one past the 24 MiB a key keeps.
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  # varints() stops at three bytes.
  varint <- function(value) {
    bytes <- raw()
    while (value >= 128) {
      bytes <- c(bytes, as.raw(value %% 128 + 128))
      value <- value %/% 128
    }
    c(bytes, as.raw(value))
  }
  after <- function(blocks, extra, lines, across) {
    prefix <- stored(c(as.raw(c(17, 2, 12)), varint(blocks * 65536 + extra)))
    item <- c(as.raw(12), marker, as.raw(c(0, 1)), varint(lines), varint(across), as.raw(c(1, 31)))
    with_digest(c(header, prefix, rep(zeros, blocks), stored(c(raw(4L * extra), item))))
  }
  expect_error(rws_unserialize(after(8L, 1L, 1L, 1L)), "invalid matrix selection dimensions")
  expect_identical(rws_unserialize(after(8L, 0L, 1L, 65536L))[[2]], integer(65536L))
  expect_error(rws_unserialize(after(96L, 1L, 1L, 6291457L)), "invalid matrix selection source")

  # With bit 31 the key keeps up to 64 MiB.
  header <- set_features(header, "matrix_selections", "long_keys")
  expect_identical(rws_unserialize(after(96L, 1L, 1L, 6291457L))[[2]], integer(6291457L))
  expect_error(rws_unserialize(after(256L, 1L, 1L, 16777217L)), "invalid matrix selection source")
})
