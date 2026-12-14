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

test_that("a names slot can be a pairlist longer than the data", {
  for (n in 1:2) {
    obj <- asS4(numeric(n))
    methods::slot(obj, "names", check = FALSE) <- pairlist("a", "b")
    check_stored_attribute(asS3(obj), "names")
  }
})
