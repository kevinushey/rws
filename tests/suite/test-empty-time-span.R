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
    expression("0x0"),
    expression("1e-9999"),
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

test_that("character zero extents retain the old-reader marker across numeric locales", {
  obj <- asS4(numeric())
  methods::slot(obj, "tsp", check = FALSE) <- c(1, 2, 1)
  methods::slot(obj, "dim", check = FALSE) <- expression("0.0")
  x <- asS3(obj)

  initial <- Sys.getlocale("LC_NUMERIC")
  on.exit(suppressWarnings(Sys.setlocale("LC_NUMERIC", initial)))
  for (locale in c("C", "fr_FR.UTF-8", "de_DE.UTF-8", "French_France.1252")) {
    chosen <- suppressWarnings(Sys.setlocale("LC_NUMERIC", locale))
    if (chosen == "" || (locale != "C" && Sys.localeconv()[["decimal_point"]] != ","))
      next

    bytes <- rws_serialize(x, compress = "none")
    at <- grepRaw("tsp", bytes, fixed = TRUE) - 2L
    expect_identical(bytes[[at]], as.raw(0xc9))
    expect_serialized_alike(rws_unserialize(bytes), x)
    if (locale != "C")
      break
  }
})

test_that("reading an integer extent does not detach its ALTREP backing", {
  backing <- c(0L, rep.int(1L, 10000L))
  wrapped <- backing
  attr(wrapped, "note") <- "shared"
  skip_if_not(is_altrep(wrapped) && same_object(altrep_data1(wrapped), backing))

  obj <- asS4(numeric())
  methods::slot(obj, "dim", check = FALSE) <- wrapped
  methods::slot(obj, "tsp", check = FALSE) <- c(1, 2, 1)
  x <- asS3(obj)
  dim <- attr(x, "dim")
  expect_true(same_object(dim, wrapped))
  expect_true(same_object(altrep_data1(dim), backing))

  bytes <- rws_serialize(x)
  expect_true(same_object(altrep_data1(dim), backing))
  out <- rws_unserialize(bytes)
  expect_identical(out, x)
  if (getRversion() >= "4.1.1")
    expect_serialized_alike(out, x)
})
