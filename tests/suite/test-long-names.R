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

      # The marker can appear on a new symbol or a reference to one.
      for (items in list(list(x, value), list(quote(names), value, x))) {
        for (mode in c("none", "fast", "balanced", "compact")) {
          out <- rws_unserialize(rws_serialize(items, compress = mode))
          expect_identical(out, items)
          expect_serialized_alike(out, items)
          y <- if (length(out) == 2L) out[[1L]] else out[[3L]]
          expect_true(same_object(attr(y, "names", exact = TRUE), out[[2L]]))
        }
      }
    }
  }

  check(1:3)
  check(c("a", "b", "c"))
})

test_that("only excess names on plain vectors qualify for the slot marker", {
  x <- asS4(c(1, 2))
  methods::slot(x, "names", check = FALSE) <- 1:3
  bytes <- rws_serialize(asS3(x))
  at <- grepRaw("names", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0xc9))
  bytes[[at]] <- as.raw(0x89)
  expect_error(rws_unserialize(bytes), "too many names")

  bytes <- rws_serialize(c(a = 1, b = 2))
  at <- grepRaw("names", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0x89))
  bytes[[at]] <- as.raw(0xc9)
  expect_error(rws_unserialize(bytes), "invalid slot marker")
})
