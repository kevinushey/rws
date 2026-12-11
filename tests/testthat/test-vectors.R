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
