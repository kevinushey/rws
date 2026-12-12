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

test_that("the marks that R's argument matching leaves on a call are kept", {
  # on.exit() matches its arguments where they are, in the call, and leaves
  # a mark on each: 1 on one matched by position, 2 on one matched by name.
  # R's serialization writes them.
  calls <- list(quote(on.exit(NULL)), quote(on.exit(expr = NULL, add = TRUE)))
  unmarked <- serialize(calls, NULL)

  evaluate <- function(call) eval(call)
  for (call in calls)
    evaluate(call)

  expect_false(identical(serialize(calls, NULL), unmarked))
  expect_kept(calls)

  # in the body of a function, which is where a session has them
  cleanup <- function(path) {
    on.exit(unlink(path))
    invisible(path)
  }
  environment(cleanup) <- globalenv()
  cleanup(tempfile())
  expect_kept(cleanup)
})

test_that("closures nested through many environments can be read back", {
  # R's protection stack has room for 50000 entries, and a reader that
  # used several of them for each level could not read what was written
  depth <- 10000
  f <- NULL
  for (i in seq_len(depth)) {
    e <- new.env(parent = emptyenv())
    e$inner <- f
    f <- as.function(alist(NULL), envir = e)
  }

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

test_that("primitives round-trip", {
  expect_roundtrip(sum)
  expect_roundtrip(`if`)
  expect_roundtrip(`[`)
  expect_roundtrip(list(sum, `+`, sum))
})

test_that("a namespace that cannot be loaded is replaced by the global environment", {
  # as R's unserialize() does, which only warns if it is told to or knows
  # which variable it is reading
  report <- Sys.getenv("_R_NO_REPORT_MISSING_NAMESPACES_", NA)
  on.exit(if (is.na(report)) Sys.unsetenv("_R_NO_REPORT_MISSING_NAMESPACES_") else Sys.setenv("_R_NO_REPORT_MISSING_NAMESPACES_" = report))

  rename <- function(bytes) {
    at <- grepRaw("tools", bytes, fixed = TRUE)
    bytes[at:(at + 4)] <- charToRaw("t00ls")
    bytes
  }

  # before R 4.0.4, R warns whatever the variable says
  Sys.setenv("_R_NO_REPORT_MISSING_NAMESPACES_" = "true")
  bytes <- rename(rws_serialize(list(asNamespace("tools"), 1)))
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
  rws_save(file, envir = workspace)
  writeBin(rename(readBin(file, "raw", file.size(file))), file)

  into <- new.env()
  expect_warning(rws_load(file, into), "t00ls.*not available.*tool")
  expect_identical(environment(into$tool), globalenv())
})

test_that("functions from packages keep their namespace", {
  expect_roundtrip(stats::sd)
  expect_true(same_object(environment(roundtrip(stats::sd)), asNamespace("stats")))
})
