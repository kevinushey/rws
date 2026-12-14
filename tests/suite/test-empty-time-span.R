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

  x <- asS4(list())
  for (frequency in c(0, -1)) {
    attr(x, "tsp") <- c(1, 1, frequency)
    check_stored_attribute(asS3(x), "tsp")
  }
})

test_that("a retained span does not require interpreting a dimension slot", {
  make <- methods::setClass(
    "RwsStoredTimeAxis",
    contains = "numeric",
    slots = c(tsp = "numeric", dim = "expression"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredTimeAxis", where = environment()))

  # None of these slots need to be evaluated or coerced to find a row count.
  for (shape in list(expression(0L), expression(2L, 0L), expression(0L, 2.5), expression(stop()))) {
    obj <- make(tsp = c(1, 2, 1), dim = shape)
    expect_true(methods::validObject(obj))
    x <- asS3(obj)
    expect_identical(names(attributes(x)), c("tsp", "dim"))
    check_stored_attribute(x, "tsp")
    class(x) <- "AsIs"
    check_stored_attribute(x, "tsp")
  }
})
