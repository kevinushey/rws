test_that("an empty vector can retain a time span after losing its ts class", {
  x <- ts(list(1))
  x[[1L]] <- NULL
  x <- unclass(x)
  expect_identical(x, unserialize(serialize(x, NULL)))

  for (mode in c("none", "fast", "balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(x, compress = mode))
    expect_identical(out, x)
    expect_serialized_alike(out, x)
  }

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
