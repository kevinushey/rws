test_that("an empty vector can retain a time span after losing its ts class", {
  x <- ts(list(1))
  x[[1L]] <- NULL
  x <- unclass(x)
  expect_identical(x, unserialize(serialize(x, NULL)))

  check_stored_attribute(x, "tsp")
  class(x) <- "AsIs"
  check_stored_attribute(x, "tsp")
  x <- unclass(x)

  dim(x) <- c(0L, 1L)
  expect_identical(x, unserialize(serialize(x, NULL)))
  expect_identical(roundtrip(x), x)

  y <- ts(list(1), class = NULL)
  y[[1L]] <- NULL
  expect_identical(roundtrip(y), y)

  bad <- asS4(list())
  attr(bad, "tsp") <- c(1, 1, -1)
  expect_error(roundtrip(asS3(bad)), "time series frequency")
})

test_that("the row count determines how a retained span is stored", {
  make <- methods::setClass(
    "RwsStoredTimeAxis",
    contains = "numeric",
    slots = c(tsp = "numeric", dim = "expression"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredTimeAxis", where = environment()))

  # The span is read before the dimensions. Both shapes have empty data.
  for (shape in list(expression(0L), expression(2L, 0L))) {
    obj <- make(tsp = c(1, 2, 1), dim = shape)
    expect_true(methods::validObject(obj))
    x <- asS3(obj)
    expect_identical(names(attributes(x)), c("tsp", "dim"))
    check_stored_attribute(x, "tsp")
    class(x) <- "AsIs"
    check_stored_attribute(x, "tsp")

    bytes <- rws_serialize(x, compress = "none")
    at <- grepRaw("tsp", bytes, fixed = TRUE) - 2L
    if (length(shape) == 1L) {
      expect_identical(bytes[[at]], as.raw(0xc9))
      bytes[[at]] <- as.raw(0x89)
      expect_error(rws_unserialize(bytes), "time series")
    } else {
      expect_identical(bytes[[at]], as.raw(0x89))
      bytes[[at]] <- as.raw(0xc9)
      expect_error(rws_unserialize(bytes), "invalid slot marker")
    }
  }

  # A zero first extent must not hide an invalid later one on write.
  obj <- make(tsp = c(1, 2, 1), dim = expression(0L, 2.5))
  expect_error(rws_serialize(asS3(obj)), "cannot serialize.*non-integer dimension")
})
