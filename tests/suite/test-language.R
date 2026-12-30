test_that("symbols and calls round-trip", {
  expect_roundtrip(quote(x))
  expect_roundtrip(quote(f(x, y = 2, ...)))
  expect_roundtrip(quote(x[1, ]))

  # has a source reference, whose environment is a new one after reading
  fn <- quote(function(a, b = a + 1) NULL)
  expect_serialized_alike(roundtrip(fn), fn)

  expect_roundtrip(pairlist(a = 1, 2, b = "c"))
  expect_roundtrip(formals(function(x, y = 2, ...) NULL))
})

test_that("calls with attributes round-trip", {
  expect_roundtrip(structure(quote(f(x)), class = "custom", note = "a"))

  formula <- y ~ x + z
  environment(formula) <- globalenv()
  expect_roundtrip(formula)
})

test_that("pairlists and calls retain a time span without dimensions", {
  x <- as.pairlist(ts(list(quote(sum), 1, 2)))
  for (obj in list(x, as.call(x))) {
    items <- list(obj, attr(obj, "tsp"))
    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(items, compress = mode))
      expect_true(identical(out, items, attrib.as.set = FALSE))
      expect_true(same_object(attr(out[[1]], "tsp"), out[[2]]))
    }
  }
})

test_that("a call keeps the dimensions and labels of its pairlist", {
  x <- pairlist(quote(sum), 1, 2)
  dim(x) <- 3L
  expect_roundtrip(as.call(x))

  dimnames(x) <- list(c("fn", "a", "b"))
  y <- pairlist(quote(sum), 1, 2)
  dim(y) <- c(3L, 1L)
  dimnames(y) <- list(c("fn", "a", "b"), "one")
  attr(y, "tsp") <- c(1, 3, 1)

  # A saved call can have labels before the dimensions. Restoring them
  # must leave its argument tags alone even if the labels differ.
  z <- asS4(quote(sum(1, y = 2)))
  methods::slot(z, "dimnames", check = FALSE) <- list(c("fn", "a", "b"))
  methods::slot(z, "dim", check = FALSE) <- 3L

  for (obj in list(as.call(x), as.call(y), asS3(z))) {
    items <- list(obj, dim(obj), dimnames(obj))
    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(items, compress = mode))
      expect_true(identical(out, items, attrib.as.set = FALSE))
      expect_true(same_object(dim(out[[1]]), out[[2]]))
      expect_true(same_object(dimnames(out[[1]]), out[[3]]))
      expect_identical(cdr(out[[1]]), cdr(obj))
      expect_identical(eval(out[[1]]), 3)
    }
  }
})

test_that("S4 calls keep their dimension and label slots", {
  methods::setClass(
    "RwsTestCall",
    contains = "call",
    slots = c(dim = "numeric", dimnames = "list"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsTestCall", where = environment()))

  # validObject() evaluates the data part, which must itself be a call.
  x <- asS4(structure(quote(quote(sum(1, 2))), class = "RwsTestCall"))
  x@dim <- c(2, 1)
  for (labels in list(list(1:2, 3L), list(1:2), list())) {
    x@dimnames <- labels
    expect_true(methods::validObject(x))
    for (obj in list(x, asS3(x))) {
      items <- list(obj, attr(obj, "dim"), attr(obj, "dimnames"))
      out <- roundtrip(items)
      expect_true(identical(out, items, attrib.as.set = FALSE))
      expect_true(same_object(attr(out[[1]], "dim"), out[[2]]))
      expect_true(same_object(attr(out[[1]], "dimnames"), out[[3]]))
    }
  }

  # A slot can remain after asS3() and precede the dimensions.
  z <- asS4(quote(sum(1, 2)))
  methods::slot(z, "dimnames", check = FALSE) <- list()
  methods::slot(z, "dim", check = FALSE) <- 3L
  z <- asS3(z)
  out <- roundtrip(list(z, dimnames(z)))
  expect_true(identical(out[[1]], z, attrib.as.set = FALSE))
  expect_true(same_object(dimnames(out[[1]]), out[[2]]))

  x@dimnames <- list(1:3, 4L)
  expect_kept(x)
  x@dim <- c(2.5, 1)
  x@dimnames <- list()
  expect_kept(x)
})

test_that("pairlists with calls past the first cell round-trip", {
  expect_roundtrip(cons(1, cons(2, cons(quote(f), NULL, call = TRUE), call = TRUE)))
})

test_that("dotted pairs round-trip", {
  # identical() cannot compare lists that do not end in NULL
  x <- cons(1, 2)
  expect_identical(serialize(roundtrip(x), NULL), serialize(x, NULL))

  x <- cons(quote(f), cons(1, "tail"), call = TRUE)
  expect_identical(serialize(roundtrip(x), NULL), serialize(x, NULL))
})

test_that("a call shares its argument list and its contents in either order", {
  for (compress in c(FALSE, TRUE)) {
    for (tail_first in c(FALSE, TRUE)) {
      # Looking at the argument before writing can raise its reference count.
      expr <- call("identity", runif(1000))
      x <- list(expr, cdr(expr))
      if (tail_first)
        x <- rev(x)
      out <- rws_unserialize(rws_serialize(x, compress))
      expect_identical(out, x)
      if (tail_first)
        out <- rev(out)
      expect_true(same_object(cdr(out[[1]]), out[[2]]))
      expect_true(same_object(out[[1]][[2]], out[[2]][[1]]))
    }
  }
})

test_that("a pairlist retains attributes across shared tails", {
  x <- pairlist(1, 2)
  attr(x, "before") <- "first"
  dim(x) <- c(2L, 1L)
  attr(x, "after") <- "second"
  dimnames(x) <- list(c("a", "b"), "column")
  attr(x, "tsp") <- c(1, 2, 1)
  items <- list(cons(0, x), x, cdr(x))
  for (tail_first in c(FALSE, TRUE)) {
    out <- roundtrip(if (tail_first) rev(items) else items)
    if (tail_first)
      out <- rev(out)
    expect_identical(out, items)
    expect_identical(attributes(out[[2]]), attributes(x))
    expect_true(same_object(cdr(out[[1]]), out[[2]]))
    expect_true(same_object(cdr(out[[2]]), out[[3]]))
  }
})

test_that("a resized pairlist retains its original dimensions and a shared tail", {
  x <- pairlist(quote(sum), 1)
  dim(x) <- 2L
  x[[3L]] <- 2
  for (obj in list(x, as.call(x))) {
    items <- list(obj, cdr(obj))
    expect_identical(unserialize(serialize(items, NULL)), items)
    for (tail_first in c(FALSE, TRUE)) {
      out <- roundtrip(if (tail_first) rev(items) else items)
      if (tail_first)
        out <- rev(out)
      expect_identical(out, items)
      expect_true(same_object(cdr(out[[1L]]), out[[2L]]))
    }
  }
})

test_that("a dimensioned pairlist can reach itself through a shared tail", {
  e <- new.env(parent = emptyenv())
  x <- pairlist(1, e, 3)
  dim(x) <- c(3L, 1L)
  e$x <- x

  out <- roundtrip(list(cdr(x), cdr(cdr(x))))
  restored <- out[[1]][[1]]$x
  expect_identical(dim(restored), dim(x))
  expect_true(same_object(cdr(out[[1]]), out[[2]]))
  expect_identical(restored[[2]], out[[1]][[1]])
})

test_that("long pairlists with shared tails do not recurse", {
  x <- NULL
  tails <- lapply(seq_len(50000L), function(i) x <<- cons(i, x))
  out <- roundtrip(list(x, tails[[49999L]]))
  expect_identical(out[[1]], x)
  expect_true(same_object(cdr(out[[1]]), out[[2]]))
})

test_that("long pairlists do not recurse", {
  x <- as.pairlist(as.list(seq_len(1e5)))
  expect_roundtrip(x)
})

test_that("pairlist tags that are not symbols round-trip", {
  # the hash chains of utils::hashtab() have the keys as their tags
  skip_if_not(exists("hashtab", envir = asNamespace("utils")))
  h <- utils::hashtab()
  utils::sethash(h, "key", 1)
  utils::sethash(h, c(1, 2), "value")

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(h, compress = compress))
    expect_identical(serialize(out, NULL), serialize(h, NULL))
    expect_identical(utils::numhash(out), 2L)
    expect_identical(utils::gethash(out, "key"), 1)
    expect_identical(utils::gethash(out, c(1, 2)), "value")
  }
})

nested_closures <- function(depth) {
  f <- NULL
  for (i in seq_len(depth)) {
    e <- new.env(parent = emptyenv())
    e$inner <- f
    f <- as.function(alist(NULL), envir = e)
  }
  f
}

test_that("closures nested through many environments can be read back", {
  # R's protection stack has room for 50000 entries, and a reader that
  # used several of them for each level could not read what was written
  depth <- 10000
  f <- nested_closures(depth)

  # writing recurses as well, and a build with large stack frames, such as
  # one with sanitizers, runs out of C stack before it gets this deep
  bytes <- tryCatch(rws_serialize(f), error = function(e) e)
  if (inherits(bytes, "error")) {
    expect_match(conditionMessage(bytes), "C stack")
    skip("the C stack is too small to write the input of this test")
  }

  out <- rws_unserialize(bytes)
  levels <- 0
  while (is.function(out)) {
    out <- environment(out)$inner
    levels <- levels + 1
  }
  expect_identical(levels, depth)
})

test_that("lists nested thousands of levels deep round-trip", {
  # R's serialize() writes five times as many levels in a C stack of 8 MB,
  # which is what Linux and macOS have by default (#789).
  depth <- 5000

  # A build with large stack frames, such as one with sanitizers, runs out
  # of C stack before it gets this deep. A closure in the environment of
  # another takes more of it than a list in a list, so where the stack has
  # room for that many of those, it has to have room for the lists.
  bytes <- tryCatch(rws_serialize(nested_closures(depth)), error = function(e) e)
  if (inherits(bytes, "error")) {
    expect_match(conditionMessage(bytes), "C stack")
    skip("the C stack is too small for this test")
  }

  bare <- classed <- NULL
  for (i in seq_len(depth)) {
    bare <- list(bare)
    classed <- structure(list(inner = classed, level = i), class = "nested")
  }
  for (x in list(bare, classed)) {
    for (mode in c("none", "balanced"))
      expect_true(identical(rws_unserialize(rws_serialize(x, compress = mode)), x))
  }
})

test_that("closures round-trip", {
  f <- global_fn(function(x, y = 2, ...) {
    z <- x + y
    z * 2
  })

  g <- roundtrip(f)
  expect_identical(g, f)
  expect_identical(g(1), 6)
})

test_that("closures keep their attributes and source references", {
  f <- eval(parse(text = "function(x) {\n  x + 1  # comment\n}", keep.source = TRUE))
  environment(f) <- globalenv()
  attr(f, "note") <- "a"

  g <- roundtrip(f)
  expect_identical(attr(g, "note"), "a")
  expect_identical(as.character(attr(g, "srcref")), as.character(attr(f, "srcref")))
  expect_identical(g(1), 2)
})

test_that("compiled closures round-trip", {
  f <- compiler::cmpfun(global_fn(function(x) {
    total <- 0
    for (i in seq_len(x))
      total <- total + i
    total
  }))

  g <- roundtrip(f)
  expect_identical(g, f)
  expect_identical(g(10), 55)
})

test_that("compiled code is kept", {
  f <- compiler::cmpfun(global_fn(function(x) x + 1))
  expect_true(is_compiled(f))

  g <- roundtrip(f)
  expect_true(is_compiled(g))
  expect_identical(g(1), 2)
  expect_serialized_alike(g, f)

  # the code of the promise for 'v * 2' is compiled along with 'outer'
  inner <- global_fn(function(arg) environment())
  outer <- compiler::cmpfun(as.function(c(alist(v = ), list(as.call(list(inner, quote(v * 2))))), envir = globalenv()))
  frame <- global_call(outer, 3)
  out <- roundtrip(frame)
  expect_serialized_alike(out, frame)
  expect_identical(out$arg, 6)
})

test_that("what R's JIT compiler has decided about a closure is kept", {
  level <- compiler::enableJIT(3)
  on.exit(compiler::enableJIT(level))

  # the JIT compiler leaves a function that calls browser() alone, and
  # notes that on the function so as not to look at it again
  f <- sourceless_fn()
  body(f) <- quote({
    if (x < 0)
      browser()
    x + 1
  })
  before <- serialize(f, NULL)
  for (i in 1:5)
    f(1)

  # the note is all that the calls have left on the function
  expect_false(is_compiled(f))
  expect_false(identical(serialize(f, NULL), before))

  g <- roundtrip(f)
  expect_false(is_compiled(g))
  expect_serialized_alike(g, f)
})

test_that("what R notes on the arguments of a call it has evaluated is kept", {
  # compiled code does not go by the call
  level <- compiler::enableJIT(0)
  on.exit(compiler::enableJIT(level))

  # on.exit(), substitute() and UseMethod() match their arguments to their
  # names where those are in the call, and the matching leaves a note on
  # each argument of how it was matched
  scope <- new.env(parent = globalenv())
  scope$exits <- function() {
    on.exit(NULL)
    1
  }
  scope$named <- function() {
    on.exit(expr = NULL, add = TRUE)
    1
  }
  scope$substitutes <- function(x) substitute(x)
  scope$describe <- function(x) UseMethod("describe")
  scope$describe.default <- function(x) "default"
  for (name in ls(scope))
    environment(scope[[name]]) <- scope

  before <- serialize(scope, NULL)
  expect_serialized_alike(roundtrip(scope), scope)

  expect_identical(eval(quote(exits()), scope), 1)
  expect_identical(eval(quote(named()), scope), 1)
  expect_identical(eval(quote(substitutes(a + b)), scope), quote(a + b))
  expect_identical(eval(quote(describe(1)), scope), "default")

  # Each call has left its notes, and they are all that it has left. The
  # bodies are compared, and not the functions: those have the environment
  # in them, and with it each other.
  unmarked <- unserialize(before)
  for (name in c("exits", "named", "substitutes", "describe")) {
    f <- scope[[name]]
    expect_false(identical(serialize(body(f), NULL), serialize(body(unmarked[[name]]), NULL)))
    expect_serialized_alike(roundtrip(body(f)), body(f))
    expect_serialized_alike(roundtrip(f), f)
  }
  expect_serialized_alike(roundtrip(scope), scope)

  # and a call that is a value
  call <- quote(on.exit(NULL))
  eval(call, new.env())
  expect_false(identical(serialize(call, NULL), serialize(quote(on.exit(NULL)), NULL)))
  expect_serialized_alike(roundtrip(call), call)
})

test_that("primitives round-trip", {
  expect_roundtrip(sum)
  expect_roundtrip(`if`)
  expect_roundtrip(`[`)
  expect_roundtrip(list(sum, `+`, sum))
})

test_that("a namespace that cannot be loaded is replaced by the global environment", {
  # as R's unserialize() does, which only warns if it is told to or knows
  # which variable it is reading
  scope_envvars("_R_NO_REPORT_MISSING_NAMESPACES_")

  rename <- function(bytes) {
    at <- grepRaw("tools", bytes, fixed = TRUE)
    bytes[at:(at + 4)] <- charToRaw("t00ls")
    redigest(bytes)
  }

  # before R 4.0.4, R warns whatever the variable says
  Sys.setenv("_R_NO_REPORT_MISSING_NAMESPACES_" = "true")
  bytes <- rename(rws_serialize(list(asNamespace("tools"), 1), compress = FALSE))
  if (getRversion() >= "4.0.4")
    expect_silent(out <- rws_unserialize(bytes))
  else
    expect_warning(out <- rws_unserialize(bytes), "t00ls.*not available")
  expect_identical(out, list(globalenv(), 1))

  Sys.unsetenv("_R_NO_REPORT_MISSING_NAMESPACES_")
  workspace <- new.env()
  workspace$tool <- tools::file_ext
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, envir = workspace, compress = FALSE)
  writeBin(rename(readBin(file, "raw", file.size(file))), file)

  into <- new.env()
  expect_warning(rws_load(file, into), "t00ls.*not available.*tool")
  expect_identical(environment(into$tool), globalenv())
})

test_that("functions from packages keep their namespace", {
  expect_roundtrip(stats::sd)
  expect_true(same_object(environment(roundtrip(stats::sd)), asNamespace("stats")))
})
