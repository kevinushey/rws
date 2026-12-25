# A table with two number columns, whose rows a selection is found by, and
# strings of several kinds.
string_table <- function(n = 8192L) {
  latin <- "caf\xe9"
  Encoding(latin) <- "latin1"
  bytes <- "\xff\x01"
  Encoding(bytes) <- "bytes"
  few <- c(state.name, NA, "", latin, enc2utf8(latin), bytes)
  data.frame(
    id = sample.int(n),
    state = few[sample.int(length(few), n, TRUE)],
    x = rnorm(n),
    word = replicate(n, paste(sample(letters, 5L, TRUE), collapse = "")),
    stringsAsFactors = FALSE
  )
}

without_string_rows <- function(x, mode) {
  Sys.setenv(RWS_STRING_ROW_MAPS = 0)
  on.exit(Sys.unsetenv("RWS_STRING_ROW_MAPS"))
  rws_serialize(x, mode)
}

test_that("character columns follow the rows of their table", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  n <- nrow(d)
  for (rows in list(c(1:100, 102:n), order(d$state, method = "radix"), sample.int(n, n, TRUE), 5000:7000)) {
    sub <- d[rows, ]
    attr(sub$word, "note") <- c("independent", sub$word[1:3])
    class(sub$state) <- "label"
    input <- list(d, sub, sub$word, d$state)
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(input, mode)
      expect_true(has_feature(bytes, "string_rows"))
      expect_lt(length(bytes), length(without_string_rows(input, mode)))
      expect_identical(written_bytes(input, mode), bytes)

      out <- rws_unserialize(bytes)
      expect_true(identical(out, input, attrib.as.set = FALSE))
      expect_identical(Encoding(out[[2L]]$state), Encoding(sub$state))
      expect_true(same_object(out[[2L]]$word, out[[3L]]))
      expect_true(same_object(out[[1L]]$state, out[[4L]]))

      unmarked <- set_features(bytes, "string_rows", value = FALSE)
      expect_error(rws_unserialize(redigest(unmarked)), "invalid row map[)]")
    }
    expect_false(has_feature(rws_serialize(input, "fast"), "string_rows"))
  }
})

test_that("each mapped character column takes a few bytes", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  sub <- d[sort(sample.int(nrow(d), 5000L)), ]
  row.names(sub) <- NULL
  for (mode in c("balanced", "compact")) {
    with <- length(rws_serialize(list(d, sub), mode))
    numbers <- length(rws_serialize(list(d, sub[c("id", "x")]), mode))
    expect_lt(with - numbers, 100)
  }
})

test_that("a leading character column pays for the map of its table", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()[c("word", "state", "id", "x")]
  # The numbers of the selection go out before it, so that only its strings
  # can use the map, and one of them has to be worth more than it.
  sub <- d[sort(sample.int(nrow(d), 5000L)), ]
  row.names(sub) <- NULL
  input <- list(d, sub$id, sub$x, sub)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(input, mode)
    expect_true(has_feature(bytes, "string_rows"))
    expect_false(has_row_map(bytes))
    expect_lt(length(bytes), length(without_string_rows(input, mode)))
    expect_identical(rws_unserialize(bytes), input)
  }

  # The row numbers of a sorted copy take more than strings of few kinds.
  sorted <- d[order(d$id), c("state", "id", "x")]
  row.names(sorted) <- NULL
  input <- list(d, sorted$id, sorted$x, sorted)
  bytes <- rws_serialize(input, "balanced")
  expect_false(has_feature(bytes, "string_rows"))
  expect_identical(bytes, without_string_rows(input, "balanced"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a leading character column takes a map that a number column pays for", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()[c("word", "state", "id", "x")]
  for (rows in list(sort(sample.int(nrow(d), 5000L)), order(d$id))) {
    sub <- d[rows, ]
    row.names(sub) <- NULL
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(list(d, sub), mode)
      expect_true(has_feature(bytes, "string_rows"))
      expect_identical(rws_unserialize(bytes), list(d, sub))
      numbers <- rws_serialize(list(d, sub[c("id", "x")]), mode)
      expect_lt(length(bytes) - length(numbers), 100)
    }
  }
})

test_that("a cheap character column does not write a map that nothing pays for", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  d <- data.frame(half = rep(c("a", "b"), each = nrow(d) / 2L), d, stringsAsFactors = FALSE)
  sub <- d[sort(sample.int(nrow(d), 5000L)), ]
  row.names(sub) <- NULL
  strings <- function(...) {
    input <- list(d, ..., sub[c("half", "id", "x")])
    bytes <- rws_serialize(input, "balanced")
    expect_identical(rws_unserialize(bytes), input)
    has_feature(bytes, "string_rows")
  }
  expect_true(strings())
  expect_true(strings(sub$id))
  expect_false(strings(sub$id, sub$x))
})

test_that("a map is paid for at what the number columns would take", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  d$half <- rep(c("a", "b"), each = nrow(d) / 2L)
  unmapped <- function(sub, ...) {
    row.names(sub) <- NULL
    input <- list(d, ..., sub[c("half", "id", "x")])
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(input, mode)
      expect_false(has_feature(bytes, "string_rows"))
      expect_identical(bytes, without_string_rows(input, mode))
      expect_identical(rws_unserialize(bytes), input)
    }
  }

  # next to vectors that differ in one element, or are the same but for a
  # factor, the numbers cost less than the map
  sub <- d[sort(sample.int(nrow(d), 5000L)), ]
  unmapped(sub, replace(sub$id, 9L, 0L), replace(sub$x, 9L, 0))
  if (packs_decimals()) {
    sub <- d[order(d$word), ]
    unmapped(sub, 2 * sub$id, 2 * sub$x)
  }
})

test_that("strings that repeat nothing pay for a map at what references take", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  d$word <- make.unique(d$word)
  sub <- d[sort(sample.int(nrow(d), 5000L)), c("word", "id", "x")]
  row.names(sub) <- NULL
  input <- list(sample(d$word), d, sub$id, sub$x, sub)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(input, mode)
    expect_true(has_feature(bytes, "string_rows"))
    expect_lt(length(bytes), length(without_string_rows(input, mode)) - 5000L)
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("a selection finds strings however their source was written", {
  scope_envvars(compression_switches)
  set.seed(688)
  n <- 16384L
  few <- sample(state.name, n, TRUE)
  sources <- list(
    timestamps = format(as.POSIXct("2024-01-01", tz = "UTC") + sample.int(3e7L, n)),
    dates = format(as.Date("1850-01-01") + sample.int(55000L, n)),
    digits = sprintf("id-%08d", sample.int(1e8L, n)),
    dictionaries = few,
    contexts = ifelse(runif(n) < 0.9, substr(few, 1L, 1L), sample(LETTERS, n, TRUE)),
    chunks = sample(rep(replicate(5500L, paste(sample(letters, 8L, TRUE), collapse = "")), 11L)),
    string_planes = replicate(n, paste(sample(letters, 8L, TRUE), collapse = "")),
    string_deltas = sprintf("key %d of many", rev(seq_len(n)))
  )
  # The keys are known in another order by the time a step can refer to one.
  known <- list(string_deltas = rev(sources$string_deltas))

  for (mode in c("balanced", "compact")) {
    for (name in names(sources)) {
      strings <- sources[[name]]
      n <- length(strings)
      d <- data.frame(id = sample.int(n), x = rnorm(n), few = few[seq_len(n)], name = strings, stringsAsFactors = FALSE)
      sub <- d[sort(sample.int(n, 9000L)), ]
      row.names(sub) <- NULL
      input <- list(known[[name]], d, sub, strings[1:10])
      bytes <- rws_serialize(input, mode)
      if (mode == "compact")
        expect_true(has_feature(rws_serialize(input[1:2], mode), name))
      expect_true(has_feature(bytes, "string_rows"))
      expect_identical(rws_unserialize(bytes), input)
      input[[3L]] <- sub[c("id", "x")]
      expect_lt(length(bytes) - length(rws_serialize(input, mode)), 400)
    }
  }
})

test_that("an edited character column is written in full and the others are not", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  sub <- d[-7L, ]
  sub$word[4000L] <- "edited"
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(list(d, sub), mode)
    expect_true(has_feature(bytes, "string_rows"))
    expect_identical(rws_unserialize(bytes), list(d, sub))
    expect_false(has_feature(rws_serialize(list(d, sub[c("id", "x", "word")]), mode), "string_rows"))
  }

  # The edited column is a source of its own, for a table that finds the
  # rows of this one by columns that are new in it.
  sub$y <- rnorm(nrow(sub))
  sub$z <- rnorm(nrow(sub))
  again <- sub[-9L, c("y", "z", "word")]
  input <- list(d, sub, again)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(input, mode)
    expect_identical(rws_unserialize(bytes), input)
    expect_lt(length(bytes) - length(rws_serialize(list(d, sub, again[1:2]), mode)), 100)
  }

  # nothing but strings to go by, or strings that only share a name
  other <- string_table()
  for (input in list(
    list(d[c("state", "word")], sub[c("state", "word")]),
    list(d[c("id", "word")], sub[c("id", "word")]),
    list(d, data.frame(d[c("id", "x")], state = other$state, stringsAsFactors = FALSE)),
    list(d, other)
  )) {
    bytes <- rws_serialize(input, "compact")
    expect_false(has_feature(bytes, "string_rows"))
    expect_identical(bytes, without_string_rows(input, "compact"))
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("the newest 128 character vectors can be sources", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table(2048L)[c("id", "x", "word")]
  sub <- d[-7L, ]
  many <- function(k) lapply(seq_len(k), function(i) rep(c(paste0("v", i), "other"), 512L))
  mapped <- function(before, between, ...) {
    # Those before the first table are not in the writer's history, which
    # starts with it, but they are in the reader's.
    input <- list(many(before), d, many(between), ..., sub)
    bytes <- rws_serialize(input, "balanced")
    expect_identical(rws_unserialize(bytes), input)
    has_feature(bytes, "string_rows")
  }
  expect_true(mapped(0L, 127L))
  expect_false(mapped(0L, 128L))
  expect_true(mapped(140L, 127L))
  expect_false(mapped(140L, 128L))

  # Longer and shorter vectors than a map can select from take no slot.
  long <- rep("long", 524289L)
  expect_true(mapped(0L, 127L, long, rep("short", 1023L)))
  expect_false(mapped(0L, 127L, long[-1L]))
  expect_false(mapped(0L, 127L, rep("short", 1024L)))

  # Attributes are written after the strings that have them, so those of
  # the source are newer than it is.
  attr(d$word, "labels") <- many(127L)
  input <- list(d, sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_feature(bytes, "string_rows"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a table can have a hundred character columns", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table(2048L)[c("id", "x")]
  d[paste0("w", 1:100)] <- replicate(100L, sample(state.name, 2048L, TRUE), simplify = FALSE)
  sub <- d[-7L, ]
  bytes <- rws_serialize(list(d, sub), "balanced")
  expect_identical(rws_unserialize(bytes), list(d, sub))
  expect_lt(length(bytes) - length(rws_serialize(list(d, sub[c("id", "x")]), "balanced")), 100 * 20)
})

test_that("sources take no more than six million elements", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table(2048L)[c("id", "x", "word")]
  sub <- d[-7L, ]
  long <- rep(c("a", "b"), 262144L)
  mapped <- function(k) {
    input <- list(d, lapply(seq_len(k), function(i) replace(long, i, "c")), sub)
    bytes <- rws_serialize(input, "balanced")
    expect_identical(rws_unserialize(bytes), input)
    has_feature(bytes, "string_rows")
  }
  # twelve of them fill it
  expect_true(mapped(11L))
  expect_false(mapped(12L))
})

test_that("a source is what went out, whatever a callback makes of it", {
  scope_envvars(compression_switches)
  set.seed(688)
  original <- string_table()
  rows <- c(1:4000, 4002:8192)
  for (mode in c("balanced", "compact")) {
    d <- original
    d$word <- paste0(original$word, "")
    before <- d[rows, ]
    after <- before
    after$word[100L] <- "changed"
    changing <- changing_when_written(d$word, "changed")
    bytes <- rws_serialize(list(d, changing, before, after), mode)
    expect_identical(d$word[100L], "changed")
    expect_true(has_feature(bytes, "string_rows"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]], original)
    expect_identical(out[3:4], list(before, after))
  }
})

test_that("strings that change while they are written are no source", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(688)
  # More text than a writer sends out without a look for an interrupt.
  n <- 400000L
  text <- paste0(strrep("text ", 8L), sample.int(1e9L, n), sample(letters, n, TRUE))
  d <- data.frame(id = sample.int(n), x = rnorm(n), text = text, stringsAsFactors = FALSE)
  row.names(d) <- NULL
  changed <- d[1:(n - 1L), ]
  changed$text[100L] <- "changed"
  same <- d[1:(n - 1L), ]
  strings <- d$text
  change <- function(condition) {
    taken <<- taken + 1
    serialize(changing_when_written(strings, "changed"), NULL)
    invokeRestart("resume")
  }

  path <- tempfile()
  on.exit(unlink(path), add = TRUE)
  for (mode in c("balanced", "compact")) {
    for (sub in list(changed, same)) {
      strings <- paste0(text, "")
      # the numbers first, which would take the interrupt themselves
      input <- list(d[c("id", "x")], strings, sub)
      input[[1L]]$text <- strings
      input[[2L]] <- NULL
      taken <- 0
      withCallingHandlers(
        .Call(rws:::r_rws_write_interrupted, input, path, mode, FALSE),
        interrupt = change
      )
      # after element 100 went out and before the selection did
      expect_identical(taken, 1)
      expect_identical(strings[100L], "changed")
      out <- rws_read(path)
      expect_identical(out[[1L]]$text[100L], text[100L])
      expect_true(identical(out[[2L]], sub))
      expect_false(has_feature(readBin(path, "raw", 300L), "string_rows"))
    }
    expect_true(has_feature(rws_serialize(list(d, same), mode), "string_rows"))
  }
})

test_that("a reader copies the strings that maps select from before it runs other code", {
  scope_envvars(compression_switches)
  set.seed(688)
  d <- string_table()
  sub <- d[-7L, ]
  bytes <- rws_serialize(list(d, sub), "balanced")
  expect_true(has_feature(bytes, "string_rows"))
  expect_identical(read_copies(bytes), 0)

  # The unwrap method gets the table that the selection takes its rows
  # from, and changes a column of it by reference.
  set_wrapper("string_rows_source", function(x) unclass(x)$table, function(state) {
    serialize(changing_when_written(state$word, "changed"), NULL)
    structure(list(table = NULL), class = "string_rows_source")
  })
  on.exit(set_wrapper("string_rows_source"), add = TRUE)
  wrapped <- structure(list(table = d), class = "string_rows_source")
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(list(d, wrapped, sub), mode)
    expect_true(has_feature(bytes, "string_rows"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]]$word[100L], "changed")
    expect_identical(out[[3L]], sub)
  }
})

test_that("a character row map checks its source, prior map, counts and positions", {
  # The wire layout, without the writer: 1,032 strings, the first with an
  # empty name, and then rows of them.
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "string_rows")
  marker <- as.raw(c(250, rep(255, 8), 1))
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  tag <- rws_serialize("a", "none")
  n <- 1032L
  strings <- sprintf("s%04d", seq_len(n))
  source <- without_digest(rws_serialize(strings, "none"))[-seq_along(file_header(rws_serialize(strings, "none")))]
  source <- source[-length(source)]
  kind <- source[1L]
  stream <- function(slot = 0L, mode = 1L, rows = 1024L, body = c(rep(as.raw(255), 128L), as.raw(0)), ..., first = source) {
    data <- c(
      as.raw(c(17, 3)), first, kind, marker, as.raw(c(slot, mode)),
      if (mode) varints(rows), body, kind, marker, as.raw(c(0L, 0L)), as.raw(31)
    )
    with_digest(c(header, stored(data)))
  }
  second <- function(...) rws_unserialize(stream(...))
  numbers <- function(rows) writeBin(as.integer(rows - 1L), raw(), endian = "little")

  expect_identical(second(), list(strings, strings[1:1024], strings[1:1024]))
  back <- c(1032:10, 3L)
  expect_identical(second(mode = 2L, body = numbers(back)), list(strings, strings[back], strings[back]))

  expect_error(second(slot = 1L), "invalid row map source")
  expect_error(second(slot = 255L), "invalid row map source")
  # NULL, so that there is no history at all
  expect_error(second(first = as.raw(0L)), "invalid row map source")
  expect_error(second(mode = 3L), "invalid row map dimensions")
  expect_error(second(rows = 1023L), "invalid row map")
  expect_error(second(rows = 1033L), "invalid row map dimensions")
  expect_error(second(rows = 1025L), "invalid row map bitmap")
  expect_error(second(body = c(rep(as.raw(255), 128L), as.raw(1))), "invalid row map bitmap")
  expect_error(second(mode = 2L, body = numbers(c(1033L, 2:1024))), "invalid row map index")
  expect_error(second(mode = 0L, body = raw()), "invalid row map reuse")
})
