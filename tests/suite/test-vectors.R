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

test_that("vectors larger than the I/O buffer round-trip", {
  x <- runif(1e5)
  expect_roundtrip(x)
  expect_roundtrip(strrep("a", 5e5))

  file <- tempfile()
  on.exit(unlink(file))
  rws_write(list(x, strrep("b", 5e5), x), file)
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
  frame <- data.frame(x = x, y = y, z = as.character(y), stringsAsFactors = FALSE)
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
  expect_roundtrip(heads)

  # R does not count the two ways to the vector as two references to it,
  # so it is written twice, and borrowed from twice
  skip_if(.Call(rws:::r_rws_maybe_shared, tail[[1]]))
  expect_identical(borrowed_size(heads), 2 * 4096)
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
  expect_lt(length(rws_serialize(list(y, x))), 1.5 * 8 * length(x))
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

  # 'dimnames' ahead of 'dim', which R's rules for setting the two do not
  # allow and storing them as slots does
  z <- 1:6
  methods::slot(z, "dimnames", check = FALSE) <- list(c("a", "b"), NULL)
  methods::slot(z, "dim", check = FALSE) <- 2:3
  expect_identical(names(attributes(z)), c("dimnames", "dim"))
  expect_identical(z, matrix(1:6, 2, dimnames = list(c("a", "b"), NULL)))
  expect_serialized_alike(roundtrip(z), z)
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

test_that("repeated strings are written once", {
  x <- rep(c("alpha", "beta", "gamma"), 1e4)
  expect_roundtrip(x)
  expect_lt(length(rws_serialize(x)), 2 * length(x))
})

test_that("a string is found again after the tables of strings have grown", {
  # More strings than either table starts with room for. Each one is
  # followed by itself and by the first, so that there is a string read
  # before and a string read after every time a table grows.
  distinct <- paste0("string-", seq_len(5000))
  x <- as.vector(rbind(distinct, distinct, distinct[[1]]))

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

test_that("data frames round-trip", {
  expect_roundtrip(mtcars)
  expect_roundtrip(iris)
  expect_roundtrip(data.frame())

  compact <- data.frame(x = 1:3)
  expect_roundtrip(compact)
  expect_identical(.row_names_info(roundtrip(compact)), .row_names_info(compact))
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
