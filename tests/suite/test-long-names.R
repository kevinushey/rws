test_that("a names slot longer than the data survives asS3", {
  check <- function(ids) {
    cls <- paste0("RwsLongNames_", typeof(ids))
    make <- methods::setClass(
      cls,
      contains = "numeric",
      slots = c(names = typeof(ids)),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))

    for (data in list(c(1, 2), numeric())) {
      obj <- make(data, names = ids)
      expect_true(methods::validObject(obj))
      x <- asS3(obj)
      value <- attr(x, "names", exact = TRUE)
      expect_identical(value, ids)
      expect_identical(unserialize(serialize(x, NULL)), x)

      check_stored_attribute(x, "names")
      class(x) <- "AsIs"
      check_stored_attribute(x, "names")
    }
  }

  check(1:3)
  check(c("a", "b", "c"))
})

test_that("a names slot can reference a pairlist whose tail is still loading", {
  methods::setClass(
    "RwsPairlistNames",
    contains = "numeric",
    slots = c(names = "ANY"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsPairlistNames", where = environment()))

  env <- new.env(parent = emptyenv())
  cells <- pairlist(env, 2)
  x <- asS4(structure(1, class = "RwsPairlistNames"))
  x@names <- cells
  expect_true(methods::validObject(x))
  env$x <- asS3(x)

  # The shared tail starts a new run after the first cell's contents.
  items <- list(cells, cdr(cells))
  out <- roundtrip(items)
  expect_serialized_alike(out, items)
  expect_true(same_object(attr(out[[1L]][[1L]]$x, "names"), out[[1L]]))
  expect_true(same_object(cdr(out[[1L]]), out[[2L]]))
})

test_that("the names marker distinguishes excess names from an ordinary names vector", {
  x <- asS4(c(1, 2))
  methods::slot(x, "names", check = FALSE) <- 1:3
  bytes <- rws_serialize(asS3(x), compress = FALSE)
  at <- grepRaw("names", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0xc9))
  bytes[[at]] <- as.raw(0x89)
  expect_error(rws_unserialize(bytes), "too many names")

  bytes <- rws_serialize(c(a = 1, b = 2), compress = FALSE)
  at <- grepRaw("names", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0x89))
  bytes[[at]] <- as.raw(0xc9)
  expect_error(rws_unserialize(bytes), "invalid slot marker")
})

test_that("unmarked pairlist names from an older writer still use the length check", {
  for (n in 1:2) {
    obj <- asS4(numeric(n))
    methods::slot(obj, "names", check = FALSE) <- pairlist("a", "b")
    x <- asS3(obj)
    bytes <- rws_serialize(x, compress = "none")
    at <- grepRaw("names", bytes, fixed = TRUE) - 2L
    expect_identical(bytes[[at]], as.raw(0xc9))
    expect_identical(rws_unserialize(bytes), x)
    bytes[[at]] <- as.raw(0x89)
    if (n == 1L)
      expect_error(rws_unserialize(bytes), "too many names")
    else
      expect_identical(rws_unserialize(bytes), x)
  }
})
