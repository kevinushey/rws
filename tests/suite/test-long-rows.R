# A table of more rows than the history of ordinary row maps takes sources
# of (#762): two number columns, whose rows a selection is found by, and a
# character column.
long_table <- function(n = 524289L) {
  id <- sample.int(n)
  data.frame(
    id = id,
    x = rnorm(n),
    state = state.name[id %% 50L + 1L],
    stringsAsFactors = FALSE
  )
}

without_long_rows <- function(x, mode) {
  Sys.setenv(RWS_LONG_ROW_MAPS = 0)
  on.exit(Sys.unsetenv("RWS_LONG_ROW_MAPS"))
  rws_serialize(x, mode)
}

test_that("columns follow the rows of a table of more than 524,288 rows", {
  scope_envvars(compression_switches)
  set.seed(762)
  d <- long_table()
  n <- nrow(d)
  selections <- list(
    kept = which(d$id %% 7L != 0L),
    ordered = order(d$state, method = "radix"),
    few = sample.int(n, 2000L, TRUE),
    most = c(1:100, 102:n)
  )
  for (rows in selections) {
    sub <- d[rows, ]
    row.names(sub) <- NULL
    input <- list(d, sub, sub$state, d$x)
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(input, mode)
      expect_true(has_feature(bytes, "long_rows"))
      expect_true(has_feature(bytes, "row_maps"))
      expect_true(has_feature(bytes, "string_rows"))
      expect_lt(length(bytes), length(without_long_rows(input, mode)))
      expect_true(identical(written_bytes(input, mode), bytes))

      out <- rws_unserialize(bytes)
      expect_true(identical(out, input, attrib.as.set = FALSE))
      expect_true(same_object(out[[2L]]$state, out[[3L]]))
      expect_true(same_object(out[[1L]]$x, out[[4L]]))
      expect_identical(read_copies(bytes), 0)

      # without the bit a reader keeps no such sources
      unmarked <- set_features(bytes, "long_rows", value = FALSE)
      expect_error(rws_unserialize(redigest(unmarked)), "invalid row map source")
    }
  }
  expect_false(has_feature(rws_serialize(list(d, d[selections$kept, ]), "fast"), "long_rows"))
})

test_that("only a file that takes rows from a longer table says so", {
  scope_envvars(compression_switches)
  set.seed(762)
  d <- long_table()
  short <- d[-1L, ]
  row.names(short) <- NULL
  inputs <- list(
    # 524,288 rows are in the history that every file with row maps has
    at_the_limit = list(short, short[-7L, ]),
    alone = list(d),
    unrelated = list(d, long_table()),
    vectors = list(d$id, d$x, d$state, d$id[-7L], d$state[-7L])
  )
  for (input in inputs) {
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(input, mode)
      expect_false(has_feature(bytes, "long_rows"))
      expect_true(identical(bytes, without_long_rows(input, mode)))
    }
  }
  expect_true(has_feature(rws_serialize(inputs$at_the_limit, "balanced"), "row_maps"))
  expect_true(has_feature(rws_serialize(list(d, d[-7L, ]), "balanced"), "long_rows"))

  # the switch needs the one for row maps
  scope_envvars(RWS_ROW_MAPS = "0")
  expect_false(has_feature(rws_serialize(list(d, d[-7L, ]), "balanced"), "long_rows"))
})

test_that("number and character columns each take their rows without the other", {
  scope_envvars(compression_switches)
  set.seed(762)
  d <- long_table()[c("id", "x")]
  sub <- d[-7L, ]
  bytes <- rws_serialize(list(d, sub), "balanced")
  expect_true(has_feature(bytes, "long_rows"))
  expect_false(has_feature(bytes, "string_rows"))
  expect_identical(rws_unserialize(bytes), list(d, sub))

  # and with a character column that is most of the file
  d <- data.frame(
    a = sample.int(524289L),
    b = rnorm(524289L),
    word = sprintf("w%d", sample.int(524289L)),
    stringsAsFactors = FALSE
  )
  sub <- d[-7L, ]
  bytes <- rws_serialize(list(d, sub), "balanced")
  expect_true(has_feature(bytes, "long_rows"))
  expect_true(has_feature(bytes, "string_rows"))
  expect_lt(length(bytes), length(without_long_rows(list(d, sub), "balanced")))
  expect_identical(rws_unserialize(bytes), list(d, sub))

  # The numbers of the selection are already written, so each is a
  # reference, and the character column has the map to itself.
  input <- list(d, sub$a, sub$b, sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_feature(bytes, "long_rows"))
  expect_true(has_feature(bytes, "string_rows"))
  expect_false(has_feature(bytes, "row_maps"))
  expect_lt(length(bytes), length(without_long_rows(input, "balanced")))
  expect_identical(rws_unserialize(bytes), input)

  # without the bit a reader keeps no such strings either
  unmarked <- set_features(bytes, "long_rows", value = FALSE)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid row map source")
})

test_that("a longer table with the same names leaves a shorter one its map", {
  scope_envvars(compression_switches)
  set.seed(762)
  short <- data.frame(a = sample.int(4096L), b = rnorm(4096L))
  long <- data.frame(a = -sample.int(524289L), b = rnorm(524289L), c = rnorm(524289L))
  # more of its names are those of the longer table, and none of its rows
  picked <- cbind(short[-7L, ], c = rnorm(4095L))
  row.names(picked) <- NULL
  for (mode in c("balanced", "compact")) {
    input <- list(short, long, picked)
    bytes <- rws_serialize(input, mode)
    expect_true(has_feature(bytes, "row_maps"))
    expect_false(has_feature(bytes, "long_rows"))
    expect_identical(bytes, without_long_rows(input, mode))

    # and the rows of the longer one where the shorter has none of them
    picked_long <- long[seq(3L, 524289L, by = 400L), c("a", "b")]
    row.names(picked_long) <- NULL
    input <- list(long, short, picked_long)
    bytes <- rws_serialize(input, mode)
    expect_true(has_feature(bytes, "long_rows"))
    expect_lt(length(bytes), length(without_long_rows(input, mode)))
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("a source has at most 4,194,304 rows", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(762)
  mapped <- function(n) {
    id <- sample.int(n)
    d <- data.frame(id = id, group = id %% 7L)
    input <- list(d, d[-7L, ])
    bytes <- rws_serialize(input, "balanced")
    if (has_feature(bytes, "long_rows"))
      expect_identical(rws_unserialize(bytes), input)
    has_feature(bytes, "row_maps")
  }
  expect_true(mapped(4194304L))
  expect_false(mapped(4194305L))
})

test_that("the newest 64 long vectors can be sources", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(762)
  n <- 524289L
  id <- sample.int(n)
  d <- data.frame(id = id, group = id %% 7L)
  sub <- d[-7L, ]
  many <- function(k) lapply(seq_len(k), function(i) rep(c(i, 0L), length.out = n))
  mapped <- function(before, between, ...) {
    input <- list(many(before), d, many(between), ..., sub)
    bytes <- rws_serialize(input, "balanced")
    expect_identical(rws_unserialize(bytes), input)
    has_feature(bytes, "long_rows")
  }
  # the two columns of the table and 62 more
  expect_true(mapped(0L, 62L))
  expect_false(mapped(0L, 63L))

  # Vectors of fewer rows, and of more than a source can have, take no
  # place among them.
  expect_true(mapped(0L, 62L, rep(1:2, length.out = n - 1L), rep(1:2, length.out = 4194305L)))

  # A writer that looks for nothing else starts its history with the first
  # table, and a reader has the vectors before it too.
  scope_envvars(RWS_DERIVED = "0")
  expect_true(mapped(10L, 62L))
  expect_false(mapped(10L, 63L))
})

test_that("long sources take no more than 256 MiB", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(762)
  n <- 524289L
  id <- sample.int(n)
  d <- data.frame(id = id + 0, group = id %% 7)
  sub <- d[-7L, ]
  # with the two columns of the table, 256 MiB and 'over' elements
  after <- function(over) {
    left <- 256 * 131072 - 2 * n + over
    lapply(c(rep(31 * 131072, 7L), left - 7 * 31 * 131072), function(k) rep(c(k, 0), length.out = k))
  }
  input <- list(d, after(0L), sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_feature(bytes, "long_rows"))
  expect_identical(rws_unserialize(bytes), input)

  # the first column leaves for the last eight bytes
  expect_false(has_feature(rws_serialize(list(d, after(1L), sub), "balanced"), "long_rows"))
})

test_that("long character sources take no more than sixteen million elements", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(762)
  n <- 524289L
  d <- long_table(n)
  sub <- d[-7L, ]
  many <- function(k) lapply(seq_len(k), function(i) rep(c(paste0("v", i), "other"), length.out = n))
  mapped <- function(k) {
    input <- list(d, many(k), sub)
    bytes <- rws_serialize(input, "balanced")
    expect_true(has_feature(bytes, "long_rows"))
    expect_identical(rws_unserialize(bytes), input)
    has_feature(bytes, "string_rows")
  }
  # 31 vectors of that length are under 16,777,216 elements, and 32 over
  expect_true(mapped(30L))
  expect_false(mapped(31L))
})

test_that("a long source is what went out, whatever a callback makes of it", {
  scope_envvars(compression_switches)
  set.seed(762)
  original <- long_table()
  rows <- c(1:4000, 4002:nrow(original))
  for (mode in c("balanced", "compact")) {
    d <- original
    d$x <- original$x + 0
    d$state <- paste0(original$state, "")
    before <- d[rows, ]
    row.names(before) <- NULL
    after <- before
    after$x[100L] <- -1
    after$state[100L] <- "changed"
    input <- list(d, changing_when_written(d$x, -1), changing_when_written(d$state, "changed"), before, after)
    bytes <- rws_serialize(input, mode)
    expect_identical(d$x[100L], -1)
    expect_identical(d$state[100L], "changed")
    expect_true(has_feature(bytes, "long_rows"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]], original)
    expect_identical(out[4:5], list(before, after))
  }
})

test_that("a long source and the key of the same vector share the copy a callback has made", {
  scope_envvars(compression_switches)
  set.seed(762)
  # 25 MiB, of which the history of derived columns counts and copies 24
  n <- 25L * 131072L
  id <- sample.int(n)
  d <- data.frame(id = id + 0, x = id %% 7)
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  input <- list(d, changing_when_written(runif(100L), -1), sub)
  # The selection has every row of its source but one, the last megabyte
  # of it too, on a writer and a reader that have each made the copy.
  set_wrapper("long_rows_whole", function(x) unclass(x)$value, function(state) {
    structure(list(value = state), class = "long_rows_whole")
  })
  on.exit(set_wrapper("long_rows_whole"), add = TRUE)
  wrapped <- structure(list(value = 1), class = "long_rows_whole")
  for (between in list(input[[2L]], wrapped)) {
    bytes <- rws_serialize(list(d, between, sub), "balanced")
    expect_true(has_feature(bytes, "long_rows"))
    expect_false(has_feature(bytes, "long_keys"))
    expect_identical(rws_unserialize(bytes)[[3L]], sub)
  }

  # without the selection, whose columns a writer that has to look for
  # an interrupt itself copies as it goes
  expect_lte(history_copies(input[1:2], "balanced"), 2 * n * 8 + 800)

  # and where it copies what it borrows at each of those looks
  flags <- c("R_interrupts_pending", "R_interrupts_suspended", "UserBreak")
  .Call(rws:::r_rws_hide_internals, flags)
  on.exit(.Call(rws:::r_rws_restore_internals, flags), add = TRUE)
  expect_lte(history_copies(input[1:2], "balanced"), 2 * n * 8 + 800)
})

test_that("a long character vector without a name is not copied for a callback", {
  scope_envvars(compression_switches)
  set.seed(762)
  # With the coefficients of a fit, a writer keeps the character vectors
  # of a named list for its predictions, which take none this long.
  words <- sprintf("w%d", sample.int(524289L))
  input <- list(
    fit = list(coefficients = c(x = 2)),
    words = words,
    after = changing_when_written(runif(100L), -1)
  )
  with <- history_copies(input, "compact")
  Sys.setenv(RWS_LONG_ROW_MAPS = 0)
  without <- history_copies(input, "compact")
  Sys.unsetenv("RWS_LONG_ROW_MAPS")
  expect_identical(with, without)
})

test_that("a reader copies the long sources of its maps before it runs other code", {
  scope_envvars(compression_switches)
  set.seed(762)
  d <- long_table()
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  expect_gt(read_holds(rws_serialize(list(d, sub), "balanced")), 0)

  # The unwrap method gets the table that the selection takes its rows
  # from, and changes two columns of it by reference.
  set_wrapper("long_rows_source", function(x) unclass(x)$table, function(state) {
    serialize(changing_when_written(state$x, -1), NULL)
    serialize(changing_when_written(state$state, "changed"), NULL)
    structure(list(table = NULL), class = "long_rows_source")
  })
  on.exit(set_wrapper("long_rows_source"), add = TRUE)
  wrapped <- structure(list(table = d), class = "long_rows_source")
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(list(d, wrapped, sub), mode)
    expect_true(has_feature(bytes, "long_rows"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]]$x[100L], -1)
    expect_identical(out[[1L]]$state[100L], "changed")
    expect_identical(out[[3L]], sub)
  }
})

test_that("a reader keeps long numbers only for a file with maps of numbers", {
  scope_envvars(compression_switches)
  set.seed(762)
  n <- 524289L
  d <- data.frame(a = sample.int(n), b = rnorm(n), word = sprintf("w%d", sample.int(n)), stringsAsFactors = FALSE)
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  # A derived column, so that the reader keeps numbers at all, and 32
  # vectors that push the table's out of the history of those.
  key <- sample.int(1000L, 5000L, TRUE)
  remainder <- key %% 10L
  others <- lapply(1:32, function(i) rnorm(1024L))
  set_wrapper("long_rows_reader", function(x) unclass(x)$value, function(state) {
    structure(list(value = state), class = "long_rows_reader")
  })
  on.exit(set_wrapper("long_rows_reader"), add = TRUE)
  wrapped <- structure(list(value = 1), class = "long_rows_reader")
  input <- c(list(key, remainder, d), others, list(wrapped, sub$a, sub$b, sub))
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_feature(bytes, "derived"))
  expect_true(has_feature(bytes, "long_rows"))
  expect_true(has_feature(bytes, "string_rows"))
  expect_false(has_feature(bytes, "row_maps"))
  expect_identical(rws_unserialize(bytes), input)
  # the pointers of the strings, and the numbers of the selection that it
  # reads after the unwrap method: not the 12 bytes a row of the table's
  expect_lt(read_copies(bytes), n * (8 + 12 + 12))
})

test_that("a leading character column takes a long map that a number column pays for", {
  scope_envvars(compression_switches)
  set.seed(762)
  d <- long_table()[c("state", "id", "x")]
  # in an order whose row numbers take more than strings of fifty kinds
  sub <- d[order(d$id), ]
  row.names(sub) <- NULL
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(list(d, sub), mode)
    expect_true(has_feature(bytes, "long_rows"))
    expect_true(has_feature(bytes, "string_rows"))
    expect_identical(rws_unserialize(bytes), list(d, sub))
    numbers <- rws_serialize(list(d, sub[c("id", "x")]), mode)
    expect_lt(length(bytes) - length(numbers), 100)
  }
})

test_that("a long row map checks its source, prior map, counts and selected positions", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "row_maps", "long_rows")
  marker <- as.raw(c(250, rep(255, 8), 1))
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  # Eight constant-packed blocks of 65,536 zeros and one more integer make
  # a literal of one row more than the other history's sources have.
  prefix <- stored(c(as.raw(c(17, 2, 12)), varints(524289)))
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  mask <- c(rep(as.raw(255), 128L), raw(65537L - 128L))
  stream <- function(slot = 0L, mode = 9L, n = 1024L, body = mask, tag = 12L, features = header) {
    item <- c(as.raw(tag), marker, as.raw(c(slot, mode)), if (mode %% 8L) varints(n), body, as.raw(31))
    with_digest(c(features, prefix, rep(zeros, 8L), stored(c(raw(4), item))))
  }
  expect_identical(rws_unserialize(stream()), list(integer(524289L), integer(1024L)))
  numbers <- writeBin(c(524288L, 0:1022), raw(), endian = "little")
  expect_identical(rws_unserialize(stream(mode = 10L, body = numbers)), list(integer(524289L), integer(1024L)))

  # without the flag the slot is one of the other history, where the same
  # vector is too long
  expect_error(rws_unserialize(stream(mode = 1L)), "invalid row map source")
  expect_error(rws_unserialize(stream(features = set_features(header, "long_rows", value = FALSE))), "invalid row map source")
  expect_error(rws_unserialize(stream(slot = 1L)), "invalid row map source")
  expect_error(rws_unserialize(stream(tag = 13L)), "invalid row map source")
  expect_error(rws_unserialize(stream(mode = 8L, body = raw())), "invalid row map reuse")
  expect_error(rws_unserialize(stream(mode = 11L)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(mode = 25L)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1023L)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 524290L)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1025L)), "invalid row map bitmap")
  numbers[1:4] <- writeBin(524289L, raw(), endian = "little")
  expect_error(rws_unserialize(stream(mode = 10L, body = numbers)), "invalid row map index")

  # a vector of 1,025 rows is no long source
  data <- c(
    as.raw(c(17, 2, 12)), varints(1025), writeBin(1:1025, raw()),
    as.raw(12), marker, as.raw(c(0, 9)), varints(1024), as.raw(c(rep(255, 128), 0)), as.raw(31)
  )
  expect_error(rws_unserialize(with_digest(c(header, stored(data)))), "invalid row map source")
})
