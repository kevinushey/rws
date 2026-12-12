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

test_that("deeply nested lists round-trip", {
  x <- list()
  for (i in 1:500)
    x <- list(x)

  expect_roundtrip(x)
})
