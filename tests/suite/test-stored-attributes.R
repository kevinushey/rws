test_that("dimension slots keep their original representation without coercion", {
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
      expect_kept(x)
      expect_kept(asS3(x))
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
  expect_kept(x)
  expect_kept(asS3(x))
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
  }

  check("comment", 7L)
  check("row.names", 1.5)
  check("tsp", "sample")
})

test_that("dimension values are preserved even after a zero extent", {
  check <- function(x, dim) {
    x <- asS4(x)
    methods::slot(x, "dim", check = FALSE) <- dim
    expect_kept(x)
  }

  check(1, integer())
  for (extent in list(-1L, NA_integer_, Inf, NaN, 2^31))
    check(numeric(), c(0L, extent))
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
    expect_kept(pair)
})

test_that("a dimnames slot can outlive the shape it described", {
  x <- asS4(matrix(1:4, 2L))
  values <- list(
    "text",
    c("a", "b"),
    list(NULL, NULL, NULL),
    list(quote(a), NULL),
    pairlist("a", NULL)
  )
  for (value in values) {
    methods::slot(x, "dimnames", check = FALSE) <- value
    expect_kept(x)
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

  text <- methods::setClass(
    "RwsStoredText",
    contains = "numeric",
    slots = c(dimnames = "character"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsStoredText", where = environment()), add = TRUE)
  check_stored_attribute(text(dimnames = "id"), "dimnames")
})

test_that("restoring a matrix does not pad its declared dimnames slot", {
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
  expect_kept(x)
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

test_that("older streams with reordered dimensions and marked slots still load", {
  # Encode the old order with a slot between dim and dimnames. Older
  # writers could put the flags on new symbols or on references to them.
  x <- asS4(c(1L, 2L))
  methods::slot(x, "dim", check = FALSE) <- 2L
  methods::slot(x, "comment", check = FALSE) <- 7L
  methods::slot(x, "dimnames", check = FALSE) <- list(c("a", "b"))
  x <- asS3(x)
  expected <- c("dimnames", "comment", "dim")

  bytes <- rws_serialize(x, compress = "none")
  mark <- function(name, tag) {
    at <- grepRaw(name, bytes, fixed = TRUE) - 2L
    expect_identical(bytes[[at]], as.raw(0x89))
    bytes[[at]] <<- as.raw(tag)
  }
  mark("dim", 0xa9)
  mark("comment", 0xc9)
  out <- rws_unserialize(bytes)
  expect_identical(names(attributes(out)), expected)
  expect_identical(out, x)

  # Body of list(quote(dim), quote(comment), x, dimnames(x)) as written
  # by 8c93042. The names refer to IDs 1 and 2, the labels to ID 7.
  body <- c(
    0x91, 4, 0x89, 0x1a, utf8ToInt("dim"), 0x89, 0x3a, utf8ToInt("comment"),
    0xac, 2, 1, 0, 0, 0, 2, 0, 0, 0,
    0x21, 1, 0x8c, 1, 2, 0, 0, 0,
    0x41, 2, 0x8c, 1, 7, 0, 0, 0,
    0x89, 0x42, utf8ToInt("dimnames"), 0x91, 1, 0x10, 2, 0x0a, 97, 0x0a, 98,
    0, 1, 7, 0x1f
  )
  items <- rws_unserialize(c(file_header(bytes), as.raw(body)))
  expect_identical(names(attributes(items[[3L]])), expected)
  expect_identical(items[[3L]], x)
  expect_true(same_object(dimnames(items[[3L]]), items[[4L]]))
})

test_that("a time span can outlive the last observation", {
  x <- ts(list(1))
  x[[1L]] <- NULL
  check_stored_attribute(x, "tsp")

  # A matrix with zero rows retains a stale span after losing its ts class.
  dim(x) <- c(0L, 1L)
  check_stored_attribute(x, "tsp")
  check_stored_attribute(unclass(x), "tsp")

  # A matrix with zero columns can still have observations on the time axis.
  y <- ts(matrix(1:4, 2L))[, FALSE, drop = FALSE]
  expect_identical(dim(y), c(2L, 0L))
  check_stored_attribute(y, "tsp")
  check_stored_attribute(unclass(y), "tsp")
  check_stored_attribute(unclass(y), "tsp")

  # asS3() can keep the double dimension slot of an S4 matrix.
  formal <- asS4(y)
  methods::slot(formal, "dim", check = FALSE) <- c(2, 0)
  plain <- asS3(formal)
  expect_identical(typeof(dim(plain)), "double")
  check_stored_attribute(plain, "tsp")

  y <- ts(matrix(1:3, nrow = 1L))
  check_stored_attribute(drop(y[, FALSE, drop = FALSE]), "tsp")
})

test_that("a three-element factor slot is still metadata after asS3", {
  make <- methods::setClass(
    "RwsFactorSpan",
    contains = "numeric",
    slots = c(tsp = "factor"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsFactorSpan", where = environment()))

  x <- make(tsp = factor(1:3))
  x[1:2] <- c(10, 20)
  check_stored_attribute(x, "tsp")
  check_stored_attribute(asS3(x), "tsp")
})

test_that("axis labels retain their stored containers", {
  check <- function(labels) {
    cls <- paste0("RwsAxes_", typeof(labels))
    make <- methods::setClass(
      cls,
      contains = "numeric",
      slots = c(dimnames = typeof(labels)),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))

    x <- make()
    x[1:6] <- 1:6
    dim(x) <- c(2L, 3L)
    x@dimnames <- labels
    expect_identical(lengths(x@dimnames), dim(x))
    check_stored_attribute(x, "dimnames")
    check_stored_attribute(asS3(x), "dimnames")
  }

  check(as.expression(list(c("a", "b"), c("u", "v", "w"))))
  check(list(pairlist("a", "b"), c("u", "v", "w")))
})
