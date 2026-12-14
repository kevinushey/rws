test_that("a numeric tsp slot kept by asS3 remains metadata", {
  x <- asS4(c(1, 2))
  attr(x, "tsp") <- 42
  expect_true(methods::validObject(x))
  x <- asS3(x)
  expect_identical(x, unserialize(serialize(x, NULL)))

  check_stored_attribute(x, "tsp")
  class(x) <- "AsIs"
  check_stored_attribute(x, "tsp")
})
