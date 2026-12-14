test_that("names supplied as a factor retain their character codes and attributes", {
  # attr<- and structure() coerce the codes to strings but can keep the
  # factor class. names<- uses the level labels instead.
  for (f in list(
    factor(c("a", "b")),
    ordered(c("z", NA, "b", "z"), levels = letters),
    factor(c(NA, NA)),
    factor(character())
  )) {
    x <- structure(seq_along(f), names = f)
    y <- seq_along(f)
    attr(y, "names") <- f
    z <- seq_along(f)
    names(z) <- f

    # The names may also be saved separately and read first.
    ids <- names(x)
    expect_identical(typeof(ids), "character")
    expect_identical(x, y)
    for (items in list(list(x, ids, z), list(ids, x, z))) {
      for (mode in c("none", "fast", "balanced", "compact")) {
        out <- rws_unserialize(rws_serialize(items, compress = mode))
        expect_identical(out, items)
        expect_serialized_alike(out, items)
        if (is.character(out[[1L]]))
          out <- out[c(2L, 1L)]
        expect_true(same_object(names(out[[1L]]), out[[2L]]))
      }
    }
  }
})

test_that("extending a vector keeps the factor attributes on its names", {
  x <- structure(1:2, names = factor(c("a", "b")))
  for (index in list(3L, "extra")) {
    y <- x
    y[index] <- 3L
    # The new name is either empty or "extra". Neither is a factor code.
    expect_identical(y, unserialize(serialize(y, NULL)))
    check_stored_attribute(y, "names")
    expect_identical(roundtrip(y)[[index]], 3L)
  }
})
