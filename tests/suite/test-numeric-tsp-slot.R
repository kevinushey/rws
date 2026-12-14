test_that("a numeric tsp slot kept by asS3 remains metadata", {
  x <- asS4(c(1, 2))
  attr(x, "tsp") <- 42
  expect_true(methods::validObject(x))
  x <- asS3(x)
  expect_identical(x, unserialize(serialize(x, NULL)))

  for (mode in c("none", "fast", "balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(x, compress = mode))
    expect_identical(out, x)
    expect_serialized_alike(out, x)
  }

  bytes <- rws_serialize(x, compress = "none")
  at <- grepRaw("tsp", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0xc9))
  bytes[[at]] <- as.raw(0x89)
  expect_error(rws_unserialize(bytes), "invalid time series parameters")
})
