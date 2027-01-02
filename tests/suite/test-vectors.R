test_that("atomic vectors round-trip", {
  expect_roundtrip(NULL)
  expect_roundtrip(c(TRUE, FALSE, NA))
  expect_roundtrip(c(1L, NA, -5L))
  expect_roundtrip(c(1.5, NA, NaN, Inf, -Inf, 0))
  expect_roundtrip(complex(real = 1:3, imaginary = c(NA, 0, -1)))
  expect_roundtrip(as.raw(0:255))
  expect_roundtrip(c("a", NA, "", "a"))
})

test_that("empty vectors round-trip", {
  expect_roundtrip(logical())
  expect_roundtrip(integer())
  expect_roundtrip(double())
  expect_roundtrip(complex())
  expect_roundtrip(raw())
  expect_roundtrip(character())
  expect_roundtrip(list())
  expect_roundtrip(expression())
})

test_that("writing nested attributes leaves the vector data off the stack", {
  # Calibrate against lists nested through their elements. A build with
  # large stack frames may not have room for this many of either (#815).
  depth <- 8000L
  x <- NULL
  for (i in seq_len(depth))
    x <- list(x)
  bytes <- tryCatch(rws_serialize(x), error = identity)
  if (inherits(bytes, "error")) {
    expect_match(conditionMessage(bytes), "C stack")
    skip("the C stack is too small for this test")
  }

  for (value in list(1L, "x", list())) {
    x <- 42L
    for (i in seq_len(depth))
      x <- structure(value, child = x)
    expect_true(is.raw(rws_serialize(x)))
  }
})

test_that("extending a vector keeps the flags that R serializes", {
  # With R's default growth factor the first spare element is at length
  # 20. R versions before 4.6 write the growable bit even on a vector
  # that has already made a round trip and has no spare elements left.
  types <- c("integer", "logical", "double", "complex", "character", "raw", "list", "expression")
  for (type in types) {
    for (n in 19:21) {
      x <- vector(type, n - 1L)
      x[n] <- x[1L]

      # On R 4.6 and later the reader would discard an unwanted marker,
      # so check the writer's bytes against a vector that never grew.
      if (getRversion() >= "4.6.0")
        expect_identical(rws_serialize(x), rws_serialize(vector(type, n)))

      reference <- unserialize(serialize(x, NULL))
      for (mode in c("none", "fast", "balanced", "compact")) {
        out <- rws_unserialize(rws_serialize(x, compress = mode))
        expect_identical(out, x)
        expect_serialized_alike(out, reference)
      }
    }
  }

  # An extended list can have attributes and share them with an element.
  x <- vector("list", 19L)
  attr(x, "note") <- list(NULL, letters)
  x[20L] <- list(attr(x, "note"))
  out <- roundtrip(x)
  expect_identical(out, x)
  expect_serialized_alike(out, x)
  expect_true(same_object(out[[20L]], attr(out, "note")))
})

test_that("the growable bit on an attribute terminator is specific to vectors", {
  # Read an older R's marker even on versions that no longer write it.
  marked <- function(x, marker) {
    bytes <- without_digest(rws_serialize(x, compress = FALSE))
    expect_identical(tail(bytes, 2L), as.raw(c(0x00, 0x1f)))
    bytes[length(bytes) - 1L] <- as.raw(marker)
    with_digest(bytes)
  }

  x <- structure(integer(20L), note = 1L)
  env <- structure(new.env(parent = emptyenv()), note = 1L)
  for (marker in c(0x20, 0x60)) {
    # Discarding the growable bit must leave the object bit alone.
    out <- rws_unserialize(marked(x, marker))
    expect_identical(is.object(out), marker == 0x60)
    expect_identical(unclass(out), x)
    end <- if (getRversion() < "4.6.0") marker else marker - 0x20
    expect_identical(tail(without_digest(rws_serialize(out, compress = FALSE)), 2L), as.raw(c(end, 0x1f)))
    expect_error(rws_unserialize(marked(env, marker)), "growable flag on a non-vector")
  }
})

test_that("vectors larger than the I/O buffer round-trip", {
  x <- runif(1e5)
  expect_roundtrip(x)
  expect_roundtrip(strrep("a", 5e5))

  file <- tempfile()
  on.exit(unlink(file))
  rws_write(list(x, strrep("b", 5e5), x), file, compress = FALSE)
  expect_identical(rws_read(file), list(x, strrep("b", 5e5), x))
})

test_that("serializing to memory leaves the data of large vectors where it is", {
  expect_identical(borrowed_size(random_raw(4095L)), 0)
  expect_identical(borrowed_size(random_raw(4096L)), 4096)
  expect_identical(borrowed_size(runif(511)), 0)
  expect_identical(borrowed_size(runif(512)), 4096)

  # each vector once, however often it is reached
  x <- runif(1e4)
  y <- sample.int(1e4)
  expect_identical(borrowed_size(list(x, 1, y, x, list(y))), 8e4 + 4e4)
  # Deferred strings would call R and finish copying x and y.
  frame <- data.frame(x = x, y = y, z = paste(y), stringsAsFactors = FALSE)
  expect_identical(borrowed_size(frame), 8e4 + 4e4)

  # strings are written one by one, however long
  expect_identical(borrowed_size(strrep("a", 1e5)), 0)

  # What R's serialization writes is copied. What it hands back to the
  # writer is left where it is like anything else: see write_native().
  env <- new.env(parent = emptyenv())
  env$x <- x + 1
  code <- compiler::compile(as.call(list(as.name("identity"), env, x + 2)))
  expect_identical(borrowed_size(code), 8e4)
  expect_identical(borrowed_size(list(code, y)), 8e4 + 4e4)

  # and that includes what is made for R's serialization to write
  expect_identical(borrowed_size(fresh_state(y)), 4e4)
})

test_that("large vectors that exist only while an ALTREP vector is written are serialized as they are written", {
  x <- lapply(1:4, function(i) fresh_state(sample.int(1e4)))

  # Each would be collected as soon as it is written if the writer did not
  # hold it, and its data is not copied before the writer is done.
  bytes <- serialize_collecting(x)
  expect_true(identical(bytes, written_bytes(x)))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("serializing to memory gives the bytes that writing to a file does", {
  # either side of the size from which a writer to memory leaves the data
  # of a vector where it is until the end: see rws_put_payload()
  for (n in c(4095L, 4096L, 4097L)) {
    x <- random_raw(n)
    expect_serialized_as_written(x)
    expect_roundtrip(x)
  }

  large <- runif(1e5)
  small <- runif(10)
  cases <- list(
    large,
    seq_along(large) * 2L,
    large > 0.5,
    complex(real = large, imaginary = -large),
    list(large + 1, large + 2),
    list(small, large + 1, "a", large + 2, small),
    list(large, large, list(large)),
    structure(large + 1, names = as.character(seq_along(large)), note = large + 2),
    data.frame(a = large, b = seq_along(large), c = large > 0.5, d = as.character(large)),
    matrix(large, 100, dimnames = list(NULL, as.character(1:1000))),

    # more of them than a writer has room to keep track of at first
    lapply(1:100, function(i) runif(600)),

    # what the buffer holds between two of them grows it
    list(large + 1, lapply(1:5e4, function(i) c(i, i + 1)), large + 2)
  )

  for (x in cases) {
    expect_serialized_as_written(x)
    expect_roundtrip(x)
  }
})

test_that("a large vector in a tail that two lists share is serialized as it is written", {
  v <- random_raw(4096L)
  tail <- cons(v, NULL)
  rm(v)
  heads <- list(cons(1, tail), cons(2, tail))

  expect_serialized_as_written(heads)
  expect_identical(borrowed_size(heads), 4096)
  out <- roundtrip(heads)
  expect_identical(out, heads)
  expect_true(same_object(cdr(out[[1]]), cdr(out[[2]])))
})

test_that("large vectors in an environment are serialized as they are written", {
  env <- new.env(parent = emptyenv())
  env$x <- runif(1e4)
  env$y <- env$x
  env$z <- sample.int(1e4)
  expect_serialized_as_written(env)

  out <- roundtrip(env)
  expect_identical(as.list(out, sorted = TRUE), as.list(env, sorted = TRUE))
  expect_true(same_object(out$x, out$y))
})

test_that("a large vector and a wrapper around it are serialized as they are written", {
  x <- runif(1e4)
  y <- x
  attr(y, "note") <- "a"
  skip_if_not(is_altrep(y) && same_object(altrep_data1(y), x))

  # the data is written with whichever of the two comes first
  expect_serialized_as_written(list(x, y))
  expect_serialized_as_written(list(y, x))
  expect_lt(length(rws_serialize(list(y, x), compress = FALSE)), 1.5 * 8 * length(x))
})

test_that("large vectors that compiled code leads to are serialized as they are written", {
  # R's serialization writes the code, and hands the environment in it back
  # to the writer: see write_native()
  env <- new.env(parent = emptyenv())
  env$x <- runif(1e4)
  code <- compiler::compile(as.call(list(as.name("identity"), env)))
  expect_serialized_as_written(code)

  out <- eval(roundtrip(code))
  expect_identical(out$x, env$x)

  # an ALTREP object that is not a wrapper is all R's serialization
  compact <- 1:1e5
  skip_if_not(is_altrep(compact))
  expect_serialized_as_written(list(compact, runif(1e4)))
  expect_roundtrip(list(compact, runif(1e4)))
})

test_that("string encodings are preserved", {
  utf8 <- "\u00e9\u4e2d"
  latin1 <- iconv("\u00e9", "UTF-8", "latin1")
  bytes <- "\xff\xfe"
  Encoding(bytes) <- "bytes"

  x <- c("ascii", utf8, latin1, bytes, NA)
  y <- roundtrip(x)
  expect_identical(y, x)
  expect_identical(Encoding(y), Encoding(x))
  expect_identical(charToRaw(y[[3]]), charToRaw(latin1))
})

test_that("strings without a mark keep their bytes and stay without one", {
  # neither is valid UTF-8, which is what a session's encoding mostly is
  x <- c("caf\xe9", "\xff\xfe", "ascii")

  # the parser marks such a literal where a session's encoding is Latin-1
  Encoding(x) <- "unknown"
  expect_identical(Encoding(x), rep("unknown", 3))

  y <- roundtrip(x)
  expect_identical(Encoding(y), Encoding(x))
  expect_identical(lapply(y, charToRaw), lapply(x, charToRaw))
  expect_serialized_alike(y, x)
})

test_that("strings in a session's encoding are converted for a session with another one", {
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  locale <- Sys.getlocale("LC_CTYPE")
  on.exit(Sys.setlocale("LC_CTYPE", locale))

  # as readLines() would give them: UTF-8 text with no mark; the second
  # string has a character that Latin-1 lacks
  utf8 <- c("caf\xc3\xa9", "\xe4\xb8\xad", "ascii")
  from_utf8 <- rws_serialize(utf8)
  from_utf8_r <- serialize(utf8, NULL)

  # and bytes that are not UTF-8 at all
  invalid <- "a\xff\xfeb"
  from_invalid <- rws_serialize(invalid)

  skip_if_not(set_latin1_locale())
  latin1 <- c("caf\xe9", "ascii")
  from_latin1 <- rws_serialize(latin1)
  from_latin1_r <- serialize(latin1, NULL)

  out <- suppressWarnings(rws_unserialize(from_utf8))
  expected <- suppressWarnings(unserialize(from_utf8_r))
  expect_identical(lapply(out, charToRaw), lapply(expected, charToRaw))
  expect_identical(Encoding(out), Encoding(expected))
  expect_identical(charToRaw(out[[1]]), as.raw(c(0x63, 0x61, 0x66, 0xe9)))

  # what converts neither to this encoding nor to UTF-8 is left as it is
  expect_warning(out <- rws_unserialize(from_invalid), "cannot be translated")
  expect_identical(charToRaw(out), as.raw(c(0x61, 0xff, 0xfe, 0x62)))
  expect_identical(Encoding(out), "unknown")

  Sys.setlocale("LC_CTYPE", locale)
  out <- rws_unserialize(from_latin1)
  expected <- unserialize(from_latin1_r)
  expect_identical(lapply(out, charToRaw), lapply(expected, charToRaw))
  expect_identical(Encoding(out), Encoding(expected))
  expect_identical(out[[1]], "caf\u00e9")
})

test_that("attributes keep their order", {
  x <- structure(table(c(1, 1, 2), c("a", "b", "a")), note = "n")
  expect_identical(names(attributes(x)), c("dim", "dimnames", "class", "note"))
  expect_identical(names(attributes(roundtrip(x))), names(attributes(x)))

  y <- structure(1:6, note = "n", dim = 2:3, dimnames = list(c("a", "b"), NULL), class = "thing")
  expect_identical(names(attributes(roundtrip(y))), names(attributes(y)))

  fit <- lm(mpg ~ wt, mtcars)
  expect_serialized_alike(roundtrip(fit), fit)
})

test_that("a saved time span does not depend on the reading session or the current row count", {
  old <- options(ts.eps = 1e-5)
  on.exit(options(old))

  # Each of these operations leaves the original span on the result.
  extended <- ts(1:3)
  extended[[4]] <- 4
  reshaped <- ts(1:4, start = 2000)
  dim(reshaped) <- c(2L, 2L)
  # An S4 vector can keep an integer span when the S4 bit is removed.
  integers <- asS4(c(1, 2, 3))
  attr(integers, "tsp") <- c(1L, 3L, 1L)
  cases <- list(extended, reshaped, drop(ts(matrix(1:3, nrow = 1))), asS3(integers))

  # Earlier R versions use a fixed tolerance even inside ts().
  if (getRversion() >= "4.5.2")
    cases <- c(list(ts(1:3, start = 1, end = 3.0001, ts.eps = 0.001)), cases)

  for (x in cases) {
    pair <- list(x, tsp(x))
    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(pair, compress = mode))
      expect_true(identical(out, pair, attrib.as.set = FALSE))
      expect_true(same_object(tsp(out[[1]]), out[[2]]))
    }
  }
})

test_that("a time series keeps its attributes when tsp precedes dim", {
  series <- ts(matrix(1:4, 2L))
  for (x in list(series, series + 1, diff(EuStockMarkets))) {
    pair <- list(x, attr(x, "tsp"))
    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(pair, compress = mode))
      expect_identical(out, pair)
      expect_identical(names(attributes(out[[1]])), names(attributes(x)))
      expect_true(same_object(attr(out[[1]], "tsp"), out[[2]]))
    }
  }
})

test_that("an S4 vector keeps the order of dimnames, intervening slots and dim", {
  ordered <- methods::setClass(
    "RwsTestOrdered",
    contains = "numeric",
    slots = c(dimnames = "list", note = "character", dim = "integer"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestOrdered", where = environment()))

  x <- ordered(dimnames = list(NULL, "a"), note = "between", dim = c(0L, 1L))
  expect_true(methods::validObject(x))
  expect_identical(names(attributes(x)), c("dimnames", "note", "dim", "class"))

  pair <- list(x, x@dimnames)
  for (mode in c("none", "fast", "balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(pair, compress = mode))
    expect_true(identical(out, pair, attrib.as.set = FALSE))
    expect_true(same_object(out[[1L]]@dimnames, out[[2L]]))
    expect_true(methods::validObject(out[[1L]]))
  }

  # The name of 'dim' can itself be a reference to an earlier symbol.
  ref <- list(quote(dim), x)
  expect_true(identical(roundtrip(ref), ref, attrib.as.set = FALSE))

  # The writer sends the attributes in their stored order.
  bytes <- rws_serialize(x, compress = "none")
  at <- grepRaw("dimnames", bytes, fixed = TRUE)
  expect_identical(bytes[[at - 2L]], as.raw(0x89))
  expect_true(at < grepRaw("note", bytes, fixed = TRUE))

  for (shape in list(c(0L, 2L), c(1L, 1L))) {
    x@dim <- shape
    expect_kept(x)
  }
})

test_that("what is known about a sorted vector is kept", {
  doubles <- sort(c(runif(100), NA))
  integers <- structure(sort(sample.int(1000L)), note = "n")
  strings <- sort(c("b", "a", "c"))

  # R's serialization writes what a wrapper knows, when it knows something
  expect_gt(length(serialize(doubles, NULL)), length(serialize(doubles + 0, NULL)))

  for (x in list(doubles, integers, strings, sort(integers, decreasing = TRUE))) {
    out <- roundtrip(list(x, x))
    expect_identical(out[[1]], x)
    expect_true(same_object(out[[1]], out[[2]]))

    # Before R 4.2, R's serialization also writes a wrapper that knows
    # nothing as a wrapper, which 'integers' is there. It is read back as
    # the vector it stands for, as later versions of R have it.
    if (getRversion() >= "4.2.0")
      expect_serialized_alike(out[[1]], x)
  }
})

test_that("nested wrappers keep their own metadata and share the inner wrapper", {
  inner <- .Internal(wrap_meta(c(1, 2, 3), 1L, 1L))
  x <- list(
    sorted = .Internal(wrap_meta(inner, 1L, 0L)),
    no_na = .Internal(wrap_meta(inner, NA_integer_, 1L)),
    inner = inner
  )

  out <- roundtrip(x)
  expect_true(same_object(altrep_data1(out$sorted), out$inner))
  expect_true(same_object(altrep_data1(out$no_na), out$inner))
  expect_serialized_alike(out, x)

  # wrap_meta() itself makes a shallow copy when neither flag is set,
  # so clear the flags of the outer wrapper in the stream.
  bytes <- rws_serialize(x$sorted, compress = FALSE)
  at <- length(file_header(bytes)) + 2L
  expect_identical(bytes[[at]], as.raw(0x04))
  bytes[[at]] <- as.raw(0)
  unknown <- rws_unserialize(redigest(bytes))
  expect_serialized_alike(altrep_data1(unknown), inner)
  expect_identical(rws_serialize(unknown, compress = FALSE)[[at]], as.raw(0))
})

test_that("repeated strings are written once", {
  x <- rep(c("alpha", "beta", "gamma"), 1e4)
  expect_roundtrip(x)
  expect_lt(length(rws_serialize(x, compress = FALSE)), 2 * length(x))
})

test_that("a string is found again after the tables of strings have grown", {
  scope_envvars(RWS_DIGITS = "0")
  # More strings than either table starts with room for. Each one is
  # followed by itself and by the first, so that there is a string read
  # before and a string read after every time a table grows.
  distinct <- paste0("string-", seq_len(5000))
  x <- as.vector(rbind(distinct, distinct, distinct[[1]]))

  expect_roundtrip(x)
  expect_compressed_roundtrip(x)
})

test_that("string references on both sides of page boundaries still resolve", {
  scope_envvars(RWS_DIGITS = "0")
  # Ids start at zero. At 16384 the directory of four pages grows.
  distinct <- paste0("label-", seq_len(16386L))
  labels <- distinct[1L + c(4095:4097, 16383:16385)]

  # A run of repeated strings uses the fast path. The same strings as
  # the names of symbols go through read_string() one at a time.
  x <- list(distinct, rep(c(labels, NA), 5000L), lapply(labels, as.name))
  expect_roundtrip(x)
  expect_compressed_roundtrip(x)
})

test_that("strings that are new and strings that repeat round-trip in any mix", {
  # the writer looks ahead of the string that it is writing, where the
  # vector is long enough for that
  distinct <- paste0("string-", seq_len(200))
  x <- c(distinct, rev(distinct), NA, rep(c("a", NA, distinct[[7]]), 20), paste0("late-", seq_len(40)), NA)

  expect_roundtrip(x)
  for (n in 0:20)
    expect_roundtrip(x[seq_len(n) + 195])
})

test_that("strings that repeat are written as references of any size, and NA as nothing", {
  scope_envvars(RWS_DIGITS = "0")
  # The 64th string is the last with a reference of one byte, and the
  # 8192nd the last with one of two. A full page of 4096 strings still
  # needs no directory. One more string switches lookups to the directory.
  for (count in c(1L, 2L, 63L, 64L, 65L, 4096L, 4097L, 8192L, 8193L)) {
    distinct <- sprintf("label-%d", seq_len(count))
    repeats <- c(rev(distinct), NA, rep(c(distinct[[1]], distinct[[count]], NA), 5), distinct)
    x <- c(distinct, repeats)

    # the repeats come last, and the byte that ends the input after them
    bytes <- without_digest(rws_serialize(x, compress = FALSE))
    expected <- c(reference_bytes(repeats, distinct), as.raw(0x1f))
    expect_true(identical(bytes[length(bytes) - rev(seq_along(expected)) + 1L], expected))

    expect_serialized_as_written(x)
    expect_roundtrip(x)
    expect_compressed_roundtrip(x)
  }
})

test_that("short references of mixed widths can run into a new string or a buffer end", {
  distinct <- sprintf("ref-%d", seq_len(8193L))
  # The last one-byte id, first and last two-byte ids and first three-byte
  # id. In particular, a byte after a short reference can have its high bit set.
  labels <- c(distinct[c(64, 65, 8192, 8193)], NA)
  repeats <- rep(labels, 40000L)
  x <- c(distinct, labels, "new", repeats)
  expected <- c(reference_bytes(repeats, distinct), as.raw(0x1f))

  bytes <- rws_serialize(x, compress = FALSE)
  expect_identical(utils::tail(without_digest(bytes), length(expected)), expected)
  expect_identical(rws_unserialize(bytes), x)

  file <- tempfile()
  on.exit(unlink(file))
  for (compress in c(FALSE, TRUE)) {
    rws_write(x, file, compress = compress)
    expect_identical(rws_read(file), x)
    expect_serialized_as_written(x, compress)
  }
})

test_that("a vector that starts with NA round-trips, as the first strings that there are", {
  expect_roundtrip(NA_character_)
  expect_roundtrip(rep(NA_character_, 100))
  expect_roundtrip(c(NA, "a"))

  # two of NA, a new string of one character, and a reference to it
  x <- c(NA, NA, "a", "a", NA)
  bytes <- without_digest(rws_serialize(x, compress = FALSE))
  expect_identical(bytes[length(bytes) - 6:0], as.raw(c(0x00, 0x00, 0x0a, 0x61, 0x01, 0x00, 0x1f)))
  expect_roundtrip(x)
})

test_that("a batch of string references can end at a new string or the end of a vector", {
  scope_envvars(RWS_DIGITS = "0")
  distinct <- sprintf("batch-%d", seq_len(65537L))
  labels <- c(distinct[c(1, 4096, 4097, 65536, 65537)], NA)
  runs <- lapply(c(31L, 32L, 33L), function(n) rep_len(labels, n))
  x <- list(distinct, c(runs[[1]], "new", runs[[2]], "another", runs[[3]]), runs)
  expect_roundtrip(x)
  expect_compressed_roundtrip(x)

  # An unknown id after a full batch and a partial one still goes through
  # the usual check. The last reference precedes the end marker.
  bytes <- without_digest(rws_serialize(list(distinct, rep(distinct[c(1, 65537L)], 18L)), compress = FALSE))
  bytes[length(bytes) - 3:1] <- as.raw(c(0xff, 0xff, 0x0f))
  expect_error(rws_unserialize(with_digest(bytes)), "unknown string")
})

test_that("strings that repeat round-trip where a buffer ends inside one of them", {
  # References of one, two and three bytes, and more of them than fit in
  # three buffers. Ten bytes go by before the same ones come again, so one
  # more string ahead of them each time puts every byte at the end of a
  # buffer once.
  distinct <- sprintf("label-%d", seq_len(65537L))
  repeats <- rep_len(c(distinct[c(1, 100, 65537)], NA, distinct[[9000]]), 4e5)
  expect_identical(length(reference_bytes(repeats[1:5], distinct)), 10L)

  # the repeats come last, and the byte that ends the input after them
  expected <- c(reference_bytes(repeats, distinct), as.raw(0x1f))

  file <- tempfile()
  on.exit(unlink(file))

  for (ahead in 0:9) {
    x <- c(distinct, rep(distinct[[1]], ahead), repeats)

    bytes <- rws_serialize(x, compress = FALSE)
    expect_true(identical(bytes[length(bytes) - digest_size - rev(seq_along(expected)) + 1L], expected))
    expect_true(identical(rws_unserialize(bytes), x))
    expect_compressed_roundtrip(x)

    # a reader of a file has a buffer where one of memory has it all
    rws_write(x, file, compress = FALSE)
    expect_true(identical(readBin(file, "raw", file.size(file)), bytes))
    expect_true(identical(rws_read(file), x))

    rws_write(x, file, compress = TRUE)
    expect_true(identical(rws_read(file), x))
  }
})

test_that("a column of labels round-trips after more strings than it has labels", {
  scope_envvars(RWS_DIGITS = "0")
  # which leaves the labels with references of three bytes
  ids <- sprintf("id-%d", seq_len(1e5))
  labels <- c("yes", "no", NA)
  column <- labels[rep_len(c(1L, 2L, 2L, 3L, 1L), 3e5)]
  x <- list(ids, column, rev(column), ids[c(1, 1e5)])

  bytes <- without_digest(rws_serialize(x, compress = FALSE))
  expected <- c(reference_bytes(ids[c(1, 1e5)], c(ids, "yes", "no")), as.raw(0x1f))
  expect_true(identical(bytes[length(bytes) - rev(seq_along(expected)) + 1L], expected))

  expect_serialized_as_written(x)
  expect_roundtrip(x)
  expect_compressed_roundtrip(x)
})

test_that("attributes round-trip", {
  expect_roundtrip(c(a = 1, b = 2))
  expect_roundtrip(matrix(1:6, 2, dimnames = list(c("a", "b"), NULL)))
  expect_roundtrip(array(1:24, 2:4, dimnames = list(NULL, letters[1:3], NULL)))
  expect_roundtrip(structure(1:4, dim = c(2L, 2L), names = letters[1:4]))
  expect_roundtrip(factor(c("a", "b", "a"), levels = c("b", "a")))
  expect_roundtrip(as.Date("2026-12-10"))
  expect_roundtrip(as.POSIXct("2026-12-10 12:00:00", tz = "UTC"))
  expect_roundtrip(as.POSIXlt("2026-12-10 12:00:00", tz = "UTC"))
  expect_roundtrip(ts(1:10, start = 2000, frequency = 4))
  expect_roundtrip(structure(list(), class = "custom", extra = list(1, "a")))
  expect_roundtrip(table(c("a", "b", "a")))
})

test_that("a one-dimensional array keeps names stored after dim", {
  for (n in c(0L, 4L)) {
    x <- matrix(seq_len(n), ncol = 1L)
    names(x) <- letters[seq_len(n)]
    attr(x, "dim") <- n
    expect_identical(names(attributes(x)), c("dim", "names"))

    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(list(x, names(x)), compress = mode))
      expect_identical(out[[1]], x)
      expect_identical(attributes(out[[1]]), attributes(x))
      expect_true(same_object(names(out[[1]]), out[[2]]))
    }

    # A separate dimnames attribute can hide the original names.
    dimnames(x) <- list(LETTERS[seq_len(n)])
    expect_serialized_alike(roundtrip(x), x)
  }
})

test_that("data frames round-trip", {
  expect_roundtrip(mtcars)
  expect_roundtrip(iris)
  expect_roundtrip(data.frame())

  compact <- data.frame(x = 1:3)
  expect_roundtrip(compact)
  expect_identical(.row_names_info(roundtrip(compact)), .row_names_info(compact))
})

test_that("integer row names keep their attributes and sharing", {
  # R can wrap a shared vector when setNames() adds the names, starting
  # at 64 elements. Some versions compact it when building the data frame.
  for (n in 63:65) {
    ids <- seq_len(n) + 0L
    x <- data.frame(x = seq_len(n), row.names = setNames(ids, paste0("r", ids)))
    rows <- .row_names_info(x, 0L)

    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(list(x, rows), compress = mode))
      expect_identical(out[[1]], x)
      expect_identical(.row_names_info(out[[1]], 0L), rows)
      expect_true(same_object(.row_names_info(out[[1]], 0L), out[[2]]))
    }
  }
})

test_that("lists round-trip", {
  expect_roundtrip(list(1, "a", NULL, list(TRUE, list())))
  expect_roundtrip(list(a = 1, b = list(c = 2, d = NULL)))
  expect_roundtrip(expression(a + b, c, 1))
})

test_that("lists of every length around how far the writer looks ahead round-trip", {
  shared <- c(1.5, 2.5)

  for (n in 0:20) {
    # elements of every kind, the same vector among them more than once
    elements <- rep(list(shared, "a", NULL, list(1L, shared), quote(f(x))), length.out = n)
    expect_roundtrip(elements)

    # passed as it is made: it then has one reference, and its elements get no ids
    out <- rws_unserialize(rws_serialize(rep(list(shared, NULL, 1L), length.out = n)))
    expect_identical(out, rep(list(shared, NULL, 1L), length.out = n))

    expect_roundtrip(as.expression(seq_len(n)))
  }
})

test_that("objects and strings keep their own ids as the writer's table grows", {
  scope_envvars(RWS_DIGITS = "0")
  # Both kinds of key go in the same table. Grow it with one kind, then
  # the other, and look up the keys of both kinds in reverse order.
  objects <- lapply(seq_len(2000), function(i) c(i, -i))
  strings <- paste0("label-", seq_len(5000))
  x <- list(objects, strings, rev(objects), rev(strings))

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(x, compress = compress))
    expect_identical(out, x)
    for (i in c(1L, 640L, 641L, 1280L, 1281L, 2000L))
      expect_true(same_object(out[[1]][[i]], out[[3]][[2001L - i]]))
  }
})

test_that("a long list whose elements have ids keeps what they share", {
  # enough elements for the table of ids to grow several times as they are written
  x <- lapply(seq_len(20000), function(i) c(i, -i))
  l <- list(x, x)

  out <- roundtrip(l)
  expect_identical(out, l)
  expect_true(same_object(out[[1]], out[[2]]))

  mixed <- c(x[1:5000], x[1:5000], rev(x))
  out <- roundtrip(mixed)
  expect_identical(out, mixed)
  expect_true(same_object(out[[1]], out[[5001]]))
  expect_true(same_object(out[[1]], out[[30000]]))
})

test_that("deeply nested lists round-trip", {
  x <- list()
  for (i in 1:500)
    x <- list(x)

  expect_roundtrip(x)
})

test_that("character attributes nested as deep as the writer can go can be read back", {
  # With an 8 MB C stack the reader used to run out here even when the
  # writer had room, from keeping the string batch at every level (#814).
  depth <- 10500L
  x <- 42L
  for (i in seq_len(depth))
    x <- structure("x", child = x)

  bytes <- tryCatch(rws_serialize(x), error = identity)
  if (inherits(bytes, "error")) {
    expect_match(conditionMessage(bytes), "C stack")
    skip("the C stack is too small to write the input of this test")
  }

  out <- rws_unserialize(bytes)
  for (i in seq_len(depth))
    out <- attr(out, "child")
  expect_identical(out, 42L)
})

test_that("a deferred conversion that has made all of its strings is written as strings", {
  scope_envvars(compression_switches)
  n <- 27020L
  x <- as.character(seq_len(n))
  # sorting asks for the strings all at once, and R lets go of the numbers
  order(x)
  skip_if_not(is_altrep(x) && is.null(altrep_data1(x)))
  plain <- paste0("", seq_len(n))

  # before R 4.0 nothing says that the strings have a single owner, and
  # they are left to R
  counted <- getRversion() >= "4.0.0"

  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    if (counted)
      expect_identical(bytes, rws_serialize(plain, mode))
    out <- rws_unserialize(bytes)
    expect_false(is_altrep(out))
    expect_identical(out, unserialize(serialize(x, NULL)))
  }

  # as the names of two vectors, which is how predict() leaves them, and
  # inside the wrapper that R puts around a vector that is given attributes
  noted <- structure(x, note = "kept")
  named <- list(setNames(rnorm(n), x), setNames(rnorm(n), x), x, noted)
  shared <- same_object(names(named[[1L]]), names(named[[2L]]))
  standalone <- same_object(names(named[[1L]]), x)
  wrapped <- same_object(altrep_data1(noted), x)
  bytes <- rws_serialize(named, "compact")
  expect_lt(length(bytes), length(rws_serialize(list(named[[1L]], named[[2L]]), "compact")) + 256L)
  out <- rws_unserialize(bytes)
  # Check sharing before identical() can make the wrapper copy its data.
  expect_identical(same_object(names(out[[1L]]), names(out[[2L]])), shared)
  expect_identical(same_object(names(out[[1L]]), out[[3L]]), standalone)
  if (wrapped)
    expect_true(same_object(altrep_data1(out[[4L]]), out[[3L]]))
  expect_identical(out, named)
})

test_that("a deferred conversion with shared backing strings is left to R", {
  x <- as.character(seq_len(1024L))
  force_strings(x)
  skip_if_not(is_altrep(x) && is.null(altrep_data1(x)))
  backing <- altrep_data2(x)

  # The reference to the strings themselves rules out the ordinary string writer.
  bytes <- rws_serialize(x, compress = FALSE)
  expect_identical(bytes[length(file_header(bytes)) + 1L], as.raw(0x9a)) # shared RWS_NATIVE
  expect_identical(rws_unserialize(bytes), backing)
})
