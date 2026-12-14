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

test_that("character factor codes outside their levels are retained", {
  check <- function(codes, levels) {
    x <- structure(codes, CLASS = "factor", levels = levels)
    bytes <- rws_serialize(x)
    at <- grepRaw("CLASS", bytes, fixed = TRUE)
    bytes[at + 0:4] <- charToRaw("class")
    out <- rws_unserialize(bytes)
    expect_identical(attr(out, "class"), "factor")
    expect_identical(attr(out, "levels"), levels)
    expect_identical(as.character(unclass(out)), codes)
  }

  check("1", NULL)
  check("1", 1L)
  check("1", character())
  for (code in c("", "0", "3", "01", "-1", "+1", " 1", "1.0", "1a", "NA", "4294967297"))
    check(c("1", code), c("a", "b"))
})
