test_that("dimension slots keep their original representation and extents", {
  check <- function(value, n, ...) {
    cls <- paste0("RwsStoredDim_", typeof(value))
    make <- methods::setClass(
      cls,
      contains = "numeric",
      slots = c(dim = typeof(value)),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))

    x <- make()
    x[seq_len(n)] <- seq_len(n)
    x@dim <- value
    check_stored_attribute(x, "dim")
    check_stored_attribute(asS3(x), "dim")
    for (other in list(...)) {
      x@dim <- other
      for (obj in list(x, asS3(x)))
        expect_serialized_alike(suppressWarnings(roundtrip(obj)), obj)
    }
  }

  check("2", 2L, "2.5")
  check(TRUE, 1L)
  check(as.raw(2), 2L)
  check(2 + 0i, 2L, 2 + 1i)
  check(list(2L), 2L, list(2 + 1i), list(c(2L, 3L)))
  # An expression can contain literal extents. Never execute a call
  # to obtain one, even when the result would be the right length.
  check(expression(2L), 2L, expression(1L + 1L))
})

test_that("an empty data slot can have an empty dimension slot", {
  make <- methods::setClass(
    "RwsStoredEmptyDim",
    contains = "numeric",
    slots = c(dim = "integer"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredEmptyDim", where = environment()))

  x <- make()
  expect_identical(x@dim, integer())
  check_stored_attribute(x, "dim")
  check_stored_attribute(asS3(x), "dim")
})

test_that("a single axis can store its labels directly", {
  make <- methods::setClass(
    "RwsStoredAxis",
    contains = "numeric",
    slots = c(dimnames = "character"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredAxis", where = environment()))

  x <- make()
  x[1:2] <- c(4, 5)
  dim(x) <- 2L
  x@dimnames <- c("a", "b")
  check_stored_attribute(x, "dimnames")
  check_stored_attribute(asS3(x), "dimnames")

  x@dimnames <- "a"
  expect_serialized_alike(roundtrip(x), x)
  expect_serialized_alike(roundtrip(asS3(x)), asS3(x))
})

test_that("a stored attribute can keep or acquire an S3 class", {
  check <- function(base) {
    cls <- paste0("RwsStoredNote_", base)
    make <- methods::setClass(
      cls,
      contains = base,
      slots = c(comment = "integer"),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))

    x <- make()
    x@comment <- 7L
    if (base == "numeric")
      x[1:2] <- c(4, 5)
    expect_true(methods::validObject(x))
    y <- asS3(x)
    if (base == "numeric") {
      check_stored_attribute(ts(y), "comment")
      # R 3.6's I() reassigns all the attributes and rejects the comment.
      class(y) <- "AsIs"
      check_stored_attribute(y, "comment")
      expect_kept(data.frame(a = y))
    } else {
      expect_true(inherits(y, base))
      check_stored_attribute(y, "comment")
    }
  }
  for (base in c("data.frame", "factor", "ts", "numeric"))
    check(base)
})

test_that("stored attributes follow a list into pairlists and calls", {
  check <- function(name, value) {
    cls <- paste0("RwsStoredCells_", name)
    make <- methods::setClass(
      cls,
      contains = "list",
      slots = setNames(class(value), name),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))
    x <- make()
    x[1:3] <- list(quote(sum), 1, 2)
    methods::slot(x, name) <- value
    expect_true(methods::validObject(x))

    cells <- as.pairlist(asS3(x))
    check_stored_attribute(cells, name)
    check_stored_attribute(as.call(cells), name)
    expect_identical(eval(roundtrip(as.call(cells))), 3)

    # Older readers use this marker for the nonstandard attribute value.
    bytes <- rws_serialize(as.call(cells), compress = "none")
    at <- grepRaw(name, bytes, fixed = TRUE) - 2L
    expect_identical(bytes[[at]], as.raw(0xc9))
    bytes[[at]] <- as.raw(0x89)
    expect_serialized_alike(rws_unserialize(bytes), as.call(cells))
  }

  check("comment", 7L)
  check("row.names", 1.5)
  check("tsp", "sample")
})

test_that("unusual extents are retained even when the product differs", {
  check <- function(x, dim) {
    x <- asS4(x)
    methods::slot(x, "dim", check = FALSE) <- dim
    expect_serialized_alike(roundtrip(x), x)
  }

  check(1, integer())
  for (bad in list(-1L, NA_integer_, Inf, NaN, 2^31))
    check(numeric(), c(0L, bad))
})

test_that("a zero extent can follow dimensions whose product exceeds the length limit", {
  x <- numeric()
  dim(x) <- c(1000000000L, 1000000000L, 0L)
  expect_identical(roundtrip(x), x)
})

test_that("labels and axis names can repeat within one dimnames attribute", {
  x <- matrix(1:4, 2L)
  dimnames(x) <- list(axis = c("a", "a"), axis = c("b", "b"))
  check_stored_attribute(x, "dimnames")
})

test_that("a pairlist retains its integer dimension labels and their sharing", {
  x <- asS4(pairlist(1, 2))
  dim(x) <- c(2L, 1L)
  methods::slot(x, "dimnames", check = FALSE) <- list(1:2, "column")
  pair <- list(x, dimnames(x))
  out <- roundtrip(pair)
  expect_identical(out, pair)
  expect_true(same_object(dimnames(out[[1L]]), out[[2L]]))
})

test_that("a stored names attribute leaves the tags of a pairlist alone", {
  x <- asS4(pairlist(a = 1, b = 2))
  methods::slot(x, "names", check = FALSE) <- c("left", "right")
  x <- asS3(x)

  # names() reads the tags. Only the serialized form shows both.
  expect_identical(names(x), c("a", "b"))
  expect_length(grepRaw("left", serialize(x, NULL), fixed = TRUE), 1L)
  out <- roundtrip(x)
  expect_identical(names(out), names(x))
  expect_serialized_alike(out, x)

  # A shared tail can start a separate run or be read by reference.
  items <- list(x, cdr(x))
  for (pair in list(items, rev(items))) {
    out <- roundtrip(pair)
    expect_serialized_alike(out, pair)
    if (length(out[[1L]]) == 1L)
      out <- rev(out)
    expect_true(same_object(cdr(out[[1L]]), out[[2L]]))
    expect_identical(names(out[[1L]]), c("a", "b"))
  }

  x <- asS4(x)
  methods::slot(x, "names", check = FALSE) <- c("left", "right", "excess")
  x <- asS3(x)
  items <- list(x, cdr(x))
  for (pair in list(items, rev(items)))
    expect_serialized_alike(roundtrip(pair), pair)
})

test_that("dimnames retain their rank and stored list type", {
  x <- asS4(matrix(1:4, 2L))
  unusual <- list(
    "text",
    c("a", "b"),
    list(NULL, NULL, NULL),
    list(quote(a), NULL),
    pairlist("a", NULL)
  )
  for (value in unusual) {
    methods::slot(x, "dimnames", check = FALSE) <- value
    expect_serialized_alike(roundtrip(x), x)
  }

  # R's getter refuses old-style pairlist labels, but serialize() retains
  # them. Compare the entire object without calling the getter.
  labels <- pairlist(1:2, c("a", "b"))
  methods::slot(x, "dimnames", check = FALSE) <- labels
  pair <- list(x, labels)
  out <- roundtrip(pair)
  expect_identical(out, pair)
  expect_serialized_alike(out, pair)
})

test_that("a declared dimnames slot can be metadata on a vector without dimensions", {
  labels <- methods::setClass(
    "RwsStoredLabels",
    contains = "numeric",
    slots = c(dimnames = "list"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredLabels", where = environment()))
  check_stored_attribute(labels(), "dimnames")
  x <- labels(dimnames = list("id"))
  check_stored_attribute(x, "dimnames")
  check_stored_attribute(asS3(x), "dimnames")
  bytes <- rws_serialize(asS3(x), compress = "none")
  at <- grepRaw("dimnames", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0xc9))
  bytes[[at]] <- as.raw(0x89)
  expect_error(rws_unserialize(bytes), NA)

  # Marked metadata counts as an entry too.
  plain <- asS3(x)
  attr(plain, "DIMNAMES") <- list("other")
  bytes <- rws_serialize(plain, compress = "none")
  at <- grepRaw("DIMNAMES", bytes, fixed = TRUE)
  bytes[at + 0:7] <- charToRaw("dimnames")
  expect_error(rws_unserialize(bytes), NA)

  text <- methods::setClass(
    "RwsStoredText",
    contains = "numeric",
    slots = c(dimnames = "character"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredText", where = environment()), add = TRUE)
  check_stored_attribute(text(dimnames = "id"), "dimnames")
})

test_that("a matrix does not pad its declared dimnames slot", {
  axes <- methods::setClass(
    "RwsStoredAxes",
    contains = "matrix",
    slots = c(dimnames = "list"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredAxes", where = environment()))
  x <- axes(matrix(1:4, 2, dimnames = list(c("a", "b"), NULL)))
  for (value in list(list(c("a", "b")), list(1:2, 3:4), list())) {
    x@dimnames <- value
    check_stored_attribute(x, "dimnames")
    check_stored_attribute(asS3(x), "dimnames")
  }
  x@dimnames <- list("a")
  expect_serialized_alike(roundtrip(x), x)
})

test_that("slot values survive asS3 and a round trip", {
  check <- function(name, value) {
    cls <- paste0("RwsStored_", name, "_", typeof(value))
    make <- methods::setClass(
      cls,
      contains = "numeric",
      slots = setNames(class(value), name),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))

    if (name == "names") {
      x <- make(c(4, 5), names = value)
    } else {
      x <- do.call(make, setNames(list(value), name))
      x[1:2] <- c(4, 5)
    }
    expect_true(methods::validObject(x))
    check_stored_attribute(asS3(x), name)
  }

  check("names", 1:2)
  check("names", "a")
  check("comment", character())
  check("comment", 7L)
  check("row.names", 1.5)
  check("tsp", "sample")
})

test_that("a slot marker does not change an attribute value", {
  # Mark the symbol naming an ordinary attribute.
  mark <- function(x, name) {
    bytes <- rws_serialize(x, compress = "none")
    at <- grepRaw(name, bytes, fixed = TRUE) - 2L
    expect_identical(bytes[[at]], as.raw(0x89))
    bytes[[at]] <- as.raw(0xc9)
    bytes
  }
  expect_identical(rws_unserialize(mark(matrix(1, 1, 1), "dim")), matrix(1, 1, 1))
  m <- matrix(1, 1, 1, dimnames = list("a", "b"))
  expect_identical(rws_unserialize(mark(m, "dimnames")), m)
  span <- unclass(ts(c(1, 2)))
  expect_identical(rws_unserialize(mark(span, "tsp")), span)
  note <- structure(1, comment = "x")
  expect_identical(rws_unserialize(mark(note, "comment")), note)

  # A later class does not change an earlier attribute value.
  marked_comment <- function(x) {
    bytes <- mark(x, "COMMENT")
    at <- grepRaw("COMMENT", bytes, fixed = TRUE)
    bytes[at + 0:6] <- charToRaw("comment")
    bytes
  }
  x <- structure(c(4, 5), COMMENT = 7L)
  expect_identical(attr(rws_unserialize(marked_comment(x)), "comment"), 7L)
  class(x) <- "example"
  expect_identical(names(attributes(x)), c("COMMENT", "class"))
  bytes <- marked_comment(x)
  expect_identical(attr(rws_unserialize(bytes), "comment"), 7L)
  bytes[[grepRaw("comment", bytes, fixed = TRUE) - 2L]] <- as.raw(0x89)
  expect_error(rws_unserialize(bytes), NA)

  # Duplicate class attributes remain separate entries, with their
  # original values and order. Start without the object bit so the
  # patched wire stream and base R serialization have the same bit.
  x <- structure(c(4, 5), COMMENT = 7L, KLASS = "example", CLASS = character())
  bytes <- marked_comment(x)
  bytes <- replace_raw_once(bytes, charToRaw("KLASS"), charToRaw("class"))
  bytes <- replace_raw_once(bytes, charToRaw("CLASS"), charToRaw("class"))
  out <- rws_unserialize(bytes)
  expected <- replace_raw_once(serialize(x, NULL), charToRaw("COMMENT"), charToRaw("comment"))
  expected <- replace_raw_once(expected, charToRaw("KLASS"), charToRaw("class"))
  expected <- replace_raw_once(expected, charToRaw("CLASS"), charToRaw("class"))
  expect_identical(names(attributes(out)), c("comment", "class", "class"))
  expect_serialized_alike(out, unserialize(expected))
  expect_serialized_alike(roundtrip(out), out)
})

test_that("duplicate tsp attributes remain separate entries", {
  for (first in list(c(1, 2, 0), "metadata")) {
    x <- structure(c(4, 5), TSP = first, tsp = c(1, 2, 1))
    bytes <- rws_serialize(x, compress = "none")
    at <- grepRaw("TSP", bytes, fixed = TRUE)
    bytes[at + 0:2] <- charToRaw("tsp")
    if (is.character(first))
      bytes[[at - 2L]] <- as.raw(0xc9)
    out <- rws_unserialize(bytes)
    expect_identical(names(attributes(out)), c("tsp", "tsp"))
    expect_serialized_alike(out, native_patched(x, charToRaw("TSP"), charToRaw("tsp")))
    expect_serialized_alike(roundtrip(out), out)
  }
})

test_that("a time span can outlive the last observation", {
  x <- ts(list(1))
  x[[1L]] <- NULL
  check_stored_attribute(x, "tsp")

  # A matrix with zero rows retains a stale span after losing its ts class.
  dim(x) <- c(0L, 1L)
  check_stored_attribute(x, "tsp")
  bytes <- rws_serialize(x, compress = "none")
  at <- grepRaw("tsp", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0x89))
  expect_identical(rws_unserialize(bytes), x)
  bytes[[at]] <- as.raw(0xc9)
  expect_error(rws_unserialize(bytes), NA)
  check_stored_attribute(unclass(x), "tsp")

  # A matrix with zero columns can still have observations on the time axis.
  y <- ts(matrix(1:4, 2L))[, FALSE, drop = FALSE]
  expect_identical(dim(y), c(2L, 0L))
  check_stored_attribute(y, "tsp")
  check_stored_attribute(unclass(y), "tsp")
  plain <- unclass(y)
  bytes <- rws_serialize(plain, compress = "none")
  at <- grepRaw("tsp", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0x89))
  expect_identical(rws_unserialize(bytes), plain)

  # asS3() can keep the double dimension slot of an S4 matrix.
  formal <- asS4(y)
  methods::slot(formal, "dim", check = FALSE) <- c(2, 0)
  plain <- asS3(formal)
  expect_identical(typeof(dim(plain)), "double")
  bytes <- rws_serialize(plain, compress = "none")
  at <- grepRaw("tsp", bytes, fixed = TRUE) - 2L
  expect_identical(bytes[[at]], as.raw(0x89))
  expect_identical(rws_unserialize(bytes), plain)

  y <- ts(matrix(1:3, nrow = 1L))
  check_stored_attribute(drop(y[, FALSE, drop = FALSE]), "tsp")
})
