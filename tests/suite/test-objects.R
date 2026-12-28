test_that("the object bit survives independently of the class attribute", {
  # Subassignment can turn a classed vector into a list or expression,
  # dropping its class but keeping the bit that enables method dispatch.
  x <- I(1:3)
  x[1] <- list(4L)
  y <- table(1:3)
  y[1] <- expression(4L)
  cells <- as.pairlist(x)
  extended <- I(seq_len(19L))
  extended[20L] <- list(20L)

  # Slot assignment can also leave a class without setting the bit.
  z <- asS4(list(1L))
  methods::slot(z, "class", check = FALSE) <- "rws_test"

  for (value in list(x, y, cells, as.call(cells), t(x), extended, z, unclass(x), I(1:3))) {
    for (mode in c("none", "fast", "balanced", "compact")) {
      pair <- rws_unserialize(rws_serialize(list(value, value), compress = mode))
      expect_identical(pair[[1L]], value)
      expect_serialized_alike(pair[[1L]], value)
      expect_true(same_object(pair[[1L]], pair[[2L]]))
    }
  }

  out <- roundtrip(x)
  length.list <- function(x) 42L
  expect_identical(length(out), length(x))
})

test_that("S4 objects round-trip", {
  point <- methods::setClass(
    "RwsTestPoint",
    representation(x = "numeric", label = "character"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestPoint", where = environment()))

  p <- point(x = c(1, 2), label = "a")
  out <- roundtrip(p)
  expect_true(isS4(out))
  expect_identical(out, p)
  expect_identical(out@x, c(1, 2))
})

test_that("S4 objects extending basic types round-trip", {
  number <- methods::setClass("RwsTestNumber", contains = "numeric", where = environment())
  on.exit(methods::removeClass("RwsTestNumber", where = environment()))

  n <- number(c(1, 2, 3))
  out <- roundtrip(list(n, c(1, 2, 3)))
  expect_true(isS4(out[[1]]))
  expect_false(isS4(out[[2]]))
  expect_identical(out[[1]], n)
})

test_that("an S4 vector keeps the type and length of its names slot", {
  numbers <- methods::setClass(
    "RwsTestNamedNumbers",
    contains = "numeric",
    slots = c(names = "integer"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestNamedNumbers", where = environment()))

  for (ids in list(c(4L, 7L), c(4L, 7L, 9L))) {
    x <- numbers(c(1, 2), names = ids)
    expect_true(methods::validObject(x))

    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(x, compress = mode))
      expect_identical(out@names, ids)
      expect_identical(out, x)
      expect_true(methods::validObject(out))
    }
  }
})

test_that("an S4 vector keeps its comment, row.names and tsp slots", {
  check <- function(name, value) {
    cls <- paste0("RwsTestVector_", name, "_", typeof(value))
    generator <- methods::setClass(
      cls,
      contains = "numeric",
      slots = setNames(class(value), name),
      where = environment()
    )
    on.exit(methods::removeClass(cls, where = environment()))

    # Set the elements after construction so R leaves the slot alone.
    x <- do.call(generator, setNames(list(value), name))
    x[1:2] <- c(1, 2)
    expect_true(methods::validObject(x))

    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(x, compress = mode))
      expect_identical(methods::slot(out, name), value)
      expect_identical(out, x)
      expect_true(methods::validObject(out))
    }
  }

  check("comment", character())
  check("comment", 7L)
  check("row.names", 1.5)
  check("tsp", "label")
})

test_that("an S4 matrix keeps integer labels in its dimnames slot", {
  row <- methods::setClass(
    "RwsTestRow",
    contains = "matrix",
    slots = c(dimnames = "list"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestRow", where = environment()))

  x <- row(matrix(c(4, 5), 1, 2, dimnames = list("row", c("a", "b"))))
  x@dimnames <- list("row", c(3L, 4L))
  expect_true(methods::validObject(x))

  for (mode in c("none", "fast", "balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(x, compress = mode))
    expect_identical(out@dimnames, x@dimnames)
    expect_identical(out, x)
    expect_true(methods::validObject(out))

    pair <- rws_unserialize(rws_serialize(list(x, x@dimnames), compress = mode))
    expect_identical(pair[[1L]]@dimnames, x@dimnames)
    expect_true(same_object(pair[[1L]]@dimnames, pair[[2L]]))
  }

  # Base R also preserves a short list on a matrix with only its S4 bit set.
  m <- asS4(matrix(1:2, 1, 2))
  methods::slot(m, "dimnames", check = FALSE) <- list("row")
  expect_identical(roundtrip(m), unserialize(serialize(m, NULL)))
  expect_identical(dimnames(roundtrip(m)), list("row"))
})

test_that("S4 slots named as the attributes that R has rules for round-trip", {
  # each slot holds what R would refuse or convert if it were set as that
  # attribute of a vector: names that are not strings, dimensions of
  # something that has no elements, and row names that count from one
  slots <- methods::setClass(
    "RwsTestSlots",
    representation(
      names = "integer",
      dim = "integer",
      dimnames = "character",
      tsp = "character",
      comment = "numeric",
      row.names = "integer"
    ),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestSlots", where = environment()))

  x <- slots(
    names = c(2L, 3L),
    dim = c(2L, 3L),
    dimnames = "a",
    tsp = "b",
    comment = 1,
    row.names = c(1L, 2L, 3L)
  )
  expect_true(methods::validObject(x))

  out <- roundtrip(x)
  expect_identical(out, x)
  expect_serialized_alike(out, x)
  expect_true(methods::validObject(out))

  # each slot alone, which is all it takes for an object not to be read,
  # and puts 'dimnames' in an object that has no 'dim'
  values <- list(names = 2:3, dim = 2:3, dimnames = "a", tsp = "b", comment = 1, row.names = c(1L, 2L, 3L))
  for (name in names(values)) {
    class <- paste0("RwsTestSlot_", name)
    generator <- methods::setClass(
      class,
      representation = structure(list(class(values[[name]])), names = name),
      where = environment()
    )
    x <- do.call(generator, values[name])
    methods::removeClass(class, where = environment())

    expect_serialized_alike(roundtrip(x), x)
  }
})

test_that("an S4 matrix keeps double dimensions and empty dimnames slots", {
  dims <- methods::setClass(
    "RwsTestDoubleDims",
    contains = "matrix",
    slots = c(dim = "numeric"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestDoubleDims", where = environment()))

  labels <- methods::setClass(
    "RwsTestEmptyLabels",
    contains = "matrix",
    slots = c(dimnames = "list"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestEmptyLabels", where = environment()), add = TRUE)

  m <- matrix(1:4, 2L, dimnames = list(c("a", "b"), NULL))
  x <- dims(m)
  x@dim <- c(2, 2)
  y <- labels(m)
  y@dimnames <- list()
  expect_true(methods::validObject(x))
  expect_true(methods::validObject(y))

  for (mode in c("none", "fast", "balanced", "compact")) {
    pair <- list(x, y, x@dim, y@dimnames)
    out <- rws_unserialize(rws_serialize(pair, compress = mode))
    expect_identical(out[[1L]], x)
    expect_identical(out[[2L]], y)
    expect_true(methods::validObject(out[[1L]]))
    expect_true(methods::validObject(out[[2L]]))
    expect_true(same_object(out[[1L]]@dim, out[[3L]]))
    expect_true(same_object(out[[2L]]@dimnames, out[[4L]]))
    expect_serialized_alike(out, pair)
  }

  # A changed dimension slot can disagree with either the data or the labels.
  for (shape in list(c(2, 2.5), c(2, 3), c(1, 4))) {
    x@dim <- shape
    expect_kept(x)
    expect_kept(asS3(x))
  }
})

test_that("S4 objects of every kind that are reachable twice round-trip", {
  env <- new.env(parent = emptyenv())
  objects <- list(
    asS4(c(1, 2, 3)),
    asS4(c("a", "b")),
    asS4(list(1, "a")),
    asS4(quote(f(x))),
    asS4(pairlist(a = 1)),
    asS4(sourceless_fn()),
    asS4(env)
  )

  for (x in objects) {
    out <- roundtrip(list(x, x))
    expect_true(isS4(out[[1]]))
    expect_true(same_object(out[[1]], out[[2]]))
    if (!is.environment(x))
      expect_identical(out[[1]], x)
  }
})

test_that("S4 generics round-trip", {
  out <- roundtrip(methods::show)
  expect_true(isS4(out))
  expect_s4_class(out, "standardGeneric")
  expect_identical(out@generic, methods::show@generic)
  expect_identical(formals(out), formals(methods::show))
  expect_identical(body(out), body(methods::show))
})

test_that("objects without the S4 bit round-trip", {
  x <- bare_object()
  attr(x, "class") <- "custom"
  attr(x, "field") <- 1:3

  out <- roundtrip(x)
  expect_identical(typeof(out), typeof(x))
  expect_false(isS4(out))
  expect_identical(attributes(out), attributes(x))
})

test_that("R6 objects round-trip and share their methods", {
  skip_if_not_installed("R6")

  Counter <- R6::R6Class(
    "Counter",
    public = list(
      n = 0,
      add = function(by = 1) {
        self$n <- self$n + by
        invisible(self)
      }
    ),
    parent_env = globalenv()
  )

  a <- Counter$new()
  b <- Counter$new()
  a$add(5)

  out <- roundtrip(list(a, b))
  expect_s3_class(out[[1]], "Counter")
  expect_identical(out[[1]]$n, 5)
  expect_identical(out[[2]]$n, 0)

  out[[1]]$add()
  expect_identical(out[[1]]$n, 6)
  expect_identical(out[[2]]$n, 0)
  expect_true(same_object(body(out[[1]]$add), body(out[[2]]$add)))
})

test_that("external pointers are read as null pointers", {
  ptr <- new_extptr(quote(tag), list(1, "a"))
  class(ptr) <- "handle"
  expect_false(extptr_is_null(ptr))

  out <- roundtrip(ptr)
  expect_identical(typeof(out), "externalptr")
  expect_identical(class(out), "handle")
  expect_true(extptr_is_null(out))
})

test_that("weak references round-trip", {
  ref <- new_weakref(new.env(parent = emptyenv()), 1)
  out <- roundtrip(list(ref, ref))
  expect_identical(typeof(out[[1]]), "weakref")
  expect_true(same_object(out[[1]], out[[2]]))
})

test_that("compact sequences stay compact", {
  x <- 1:1e6
  bytes <- rws_serialize(x, compress = FALSE)
  expect_lt(length(bytes), 1000)

  out <- rws_unserialize(bytes)
  expect_true(is_altrep(out))
  expect_identical(out, x)
})

test_that("other ALTREP vectors round-trip", {
  expect_roundtrip(as.character(1:1000))
  expect_roundtrip(sort(runif(1000)))
  expect_roundtrip(sort(c(3L, 1L, NA, 2L), na.last = TRUE))
  expect_roundtrip(list(seq_len(100), seq(1, 100, by = 1), 1:100 + 0L))

  x <- 1:1000
  expect_roundtrip(list(x, x, structure(x, note = "a")))
})

test_that("environments that exist only while an ALTREP vector is written are told apart", {
  x <- lapply(1:50, fresh_state)
  expect_identical(unlist(unserialize(serialize(x, NULL))), 1:50)

  expect_identical(unlist(rws_unserialize(serialize_collecting(x))), 1:50)
})

test_that("an ALTREP vector is written by R code that dispatches on its class", {
  # as the vectors of the s2 package are (#675)
  values <- c(10L, 16L, 255L)
  x <- formatted_state(values)
  attr(x, "note") <- c(1, 2)
  expect_true(is_altrep(x))
  expect_identical(unserialize(serialize(x, NULL)), x)

  # the class of an S4 object has an attribute of its own, which names a package
  s4 <- formatted_state(values, s4 = TRUE)
  attr(s4, "class") <- structure("hexmode", package = "base")
  expect_true(is_altrep(s4) && isS4(s4))

  # and the vector can be inside one of R's wrappers
  view <- .Internal(wrap_meta(formatted_state(values), NA_integer_, 0L))
  attr(view, "note") <- "a view"
  expect_true(is_altrep(view))

  saved <- list(keep = 42, s4 = s4, view = view, x = x)
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    for (object in saved) {
      out <- rws_unserialize(rws_serialize(object, compress = mode))
      expect_identical(out, object)
      expect_identical(isS4(out), isS4(object))
    }

    # its attributes are shared with what else is written, in either order
    out <- rws_unserialize(rws_serialize(list(attr(x, "class"), x, attr(x, "note")), compress = mode))
    expect_true(is_altrep(out[[2L]]))
    expect_true(same_object(attr(out[[2L]], "class"), out[[1L]]))
    expect_true(same_object(attr(out[[2L]], "note"), out[[3L]]))

    rws_save(file, list2env(saved), compress = mode)
    target <- new.env()
    rws_load(file, target)
    expect_identical(as.list(target, sorted = TRUE), saved)
  }
})

test_that("an ALTREP vector hidden in a wrapper keeps the attributes that its class needs", {
  # unclass() leaves the vector, with its class, inside one of R's wrappers.
  # A session wrapper for the class is not to be called for it.
  x <- formatted_state(c(10L, 16L, 255L), s4 = TRUE)
  expect_true(is_altrep(x) && isS4(x))
  view <- hiding_view(x)
  expect_true(is_altrep(view))
  expect_identical(attributes(altrep_data1(view)), attributes(x))

  set_wrapper("hexmode", function(x) stop("called"), identity)
  for (mode in c("none", "fast", "balanced", "compact")) {
    # What is read can be written again. The elements are looked at last, as
    # some versions of R then have the wrapper replace its data with a copy.
    out <- view
    for (pass in 1:2) {
      out <- rws_unserialize(rws_serialize(out, compress = mode))
      data <- altrep_data1(out)
      expect_true(is_altrep(data) && isS4(data))
      expect_identical(attributes(data), attributes(x))
      expect_null(attributes(out))
    }
    expect_identical(as.integer(out), c(10L, 16L, 255L))
  }
})

test_that("an attribute of an ALTREP vector hidden in a wrapper can lead back to the vector", {
  owner <- new.env(parent = emptyenv())
  x <- formatted_state(c(10L, 16L, 255L))
  attr(x, "owner") <- owner
  owner$view <- hiding_view(x)
  owner$x <- x
  skip_if_not(is_altrep(x) && same_object(altrep_data1(owner$view), x))

  # the vector itself still goes to the method, also from inside its twin
  calls <- 0L
  wrap <- function(x) {
    calls <<- calls + 1L
    as.integer(x)
  }
  set_wrapper("hexmode", wrap, function(x) structure(x, class = "restored"))
  for (mode in c("none", "fast", "balanced", "compact")) {
    calls <- 0L
    out <- rws_unserialize(rws_serialize(hiding_view(x), compress = mode))
    expect_identical(calls, 1L)

    data <- altrep_data1(out)
    expect_identical(class(data), "hexmode")
    restored <- attr(data, "owner")
    expect_true(same_object(altrep_data1(restored$view), data))
    expect_identical(restored$x, structure(c(10L, 16L, 255L), class = "restored"))
    expect_identical(as.integer(out), c(10L, 16L, 255L))
  }
})

test_that("R finds no ALTREP class in the package when a stream names one of the suite's as the package's", {
  # The file is from the last build whose library registered the suite's
  # two classes as its own, 722c7db3:
  #
  #   x <- list(fresh_state(1:3), changing_state(globalenv()))
  #   saveRDS(x, file, version = 3L, compress = FALSE)
  #
  # R loads the package that a stream names to look for a class, and makes
  # an empty vector of a class that it does not find. That build's method
  # for changing_state set element 100 of 'value' to -1 in the global
  # environment of whichever session read the file.
  in_fresh_session({
    value <- as.double(1:200)
    warnings <- character()
    x <- withCallingHandlers(readRDS(file), warning = function(cnd) {
      warnings <<- c(warnings, conditionMessage(cnd))
      invokeRestart("muffleWarning")
    })

    stopifnot(
      isNamespaceLoaded("rws"),
      identical(x, list(integer(), integer())),
      identical(value, as.double(1:200)),
      length(warnings) == 2L,
      grepl("fresh_state", warnings[1L], fixed = TRUE),
      grepl("changing_state", warnings[2L], fixed = TRUE)
    )
  }, "fixtures/package-altrep-classes.rds")
})

test_that("a writer lets go of what it held once it is done, or has failed", {
  set_wrapper("fails_to_wrap", function(x) stop("not wrapped"), identity)

  finalized <- character()
  for (case in c("written", "failed")) {
    # R's serialization hands the environment in the code back to the
    # writer, which holds it from then on: see write_native()
    env <- new.env(parent = emptyenv())
    env$case <- case
    reg.finalizer(env, function(e) finalized <<- c(finalized, e$case))
    code <- compiler::compile(as.call(list(as.name("identity"), env)))

    if (case == "written")
      rws_serialize(code)
    else
      expect_error(rws_serialize(list(code, structure(1, class = "fails_to_wrap"))), "not wrapped")
  }

  rm(env, code)
  gc()
  expect_setequal(finalized, c("written", "failed"))
})
