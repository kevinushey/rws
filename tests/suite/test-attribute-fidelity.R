test_that("attributes that base R serializes are read as stored", {
  named <- structure(1:2, names = factor(c("a", "b")))
  named[3L] <- 3L

  codes <- names(structure(1:2, names = factor(c("a", "b"))))
  storage.mode(codes) <- "double"

  labels <- asS4(matrix(1, 1L, 1L))
  methods::slot(labels, "dimnames", check = FALSE) <- NULL
  expect_true(methods::validObject(labels))

  span <- asS4(c(1, 2))
  methods::slot(span, "tsp", check = FALSE) <- c(1, 2, 0)
  span <- asS3(span)

  cells <- pairlist(a = 1, b = 2)
  dim(cells) <- 2L
  cells[[3L]] <- 3

  for (x in list(named, codes, labels, span, cells)) {
    expect_identical(unserialize(serialize(x, NULL)), x)
    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(x, compress = mode))
      expect_identical(out, x)
      expect_serialized_alike(out, x)
    }
  }
})
