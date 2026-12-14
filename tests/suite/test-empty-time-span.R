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
  expect_serialized_alike(roundtrip(asS3(bad)), asS3(bad))
})

test_that("the row count determines how a retained span is stored", {
  make <- methods::setClass(
    "RwsStoredTimeAxis",
    contains = "numeric",
    slots = c(tsp = "numeric", dim = "expression"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredTimeAxis", where = environment()))

  # The span is read before the dimensions. Each shape has empty data.
  for (shape in list(
    expression(0L),
    expression("0.0"),
    expression("0e3"),
    expression("0+0i"),
    expression(2L, 0L)
  )) {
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
      expect_identical(rws_unserialize(bytes), x)
    } else {
      expect_identical(bytes[[at]], as.raw(0x89))
      bytes[[at]] <- as.raw(0xc9)
      expect_identical(rws_unserialize(bytes), x)
    }
  }

  # A zero first extent leaves the later value exactly as stored.
  obj <- make(tsp = c(1, 2, 1), dim = expression(0L, 2.5))
  expect_serialized_alike(roundtrip(asS3(obj)), asS3(obj))
})
