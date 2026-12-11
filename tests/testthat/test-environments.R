test_that("special environments keep their identity", {
  expect_true(same_object(roundtrip(globalenv()), globalenv()))
  expect_true(same_object(roundtrip(baseenv()), baseenv()))
  expect_true(same_object(roundtrip(emptyenv()), emptyenv()))
  expect_true(same_object(roundtrip(.BaseNamespaceEnv), .BaseNamespaceEnv))
  expect_true(same_object(roundtrip(asNamespace("stats")), asNamespace("stats")))
  expect_true(same_object(roundtrip(as.environment("package:stats")), as.environment("package:stats")))
})

test_that("environments round-trip", {
  e <- new.env(parent = globalenv())
  e$x <- 1:3
  e$.hidden <- "a"
  e$nested <- new.env(parent = e)
  e$nested$y <- 2

  out <- roundtrip(e)
  expect_setequal(ls(out, all.names = TRUE), c("x", ".hidden", "nested"))
  expect_identical(out$x, 1:3)
  expect_identical(out$.hidden, "a")
  expect_identical(out$nested$y, 2)
  expect_true(same_object(parent.env(out), globalenv()))
  expect_true(same_object(parent.env(out$nested), out))
})

test_that("large environments round-trip", {
  e <- new.env(parent = emptyenv())
  for (i in 1:2000)
    assign(paste0("v", i), i, envir = e)

  out <- roundtrip(e)
  expect_identical(length(ls(out)), 2000L)
  expect_identical(mget(sort(ls(out)), out), mget(sort(ls(e)), e))
})

test_that("environment attributes and locks are preserved", {
  e <- structure(new.env(parent = emptyenv()), class = "custom", note = "a")
  e$x <- 1
  e$y <- 2
  lockBinding("x", e)
  lockEnvironment(e)

  out <- roundtrip(e)
  expect_identical(attributes(out), attributes(e))
  expect_true(environmentIsLocked(out))
  expect_true(bindingIsLocked("x", out))
  expect_false(bindingIsLocked("y", out))
})

test_that("an environment that refers to itself round-trips", {
  e <- new.env(parent = emptyenv())
  e$self <- e
  e$list <- list(e, e)

  out <- roundtrip(e)
  expect_true(same_object(out$self, out))
  expect_true(same_object(out$list[[1]], out))
  expect_true(same_object(out$list[[2]], out))
})

test_that("a child environment reachable from its parent round-trips", {
  parent <- new.env(parent = emptyenv())
  child <- new.env(parent = parent)
  parent$child <- child
  child$x <- 1

  out <- roundtrip(child)
  expect_identical(out$x, 1)
  expect_true(same_object(parent.env(out)$child, out))

  out <- roundtrip(parent)
  expect_true(same_object(parent.env(out$child), out))
})

test_that("a closure stored in its own environment round-trips", {
  e <- new.env(parent = globalenv())
  e$value <- 42
  f <- function() value
  environment(f) <- e
  e$f <- f

  out <- roundtrip(f)
  expect_identical(out(), 42)
  expect_true(same_object(environment(out)$f, out))
})

test_that("delayed promises are saved without being forced", {
  e <- new.env(parent = globalenv())
  delayedAssign(
    "p",
    {
      assign("forced", TRUE, envir = environment())
      42
    },
    eval.env = e,
    assign.env = e
  )

  out <- roundtrip(e)
  expect_false(exists("forced", envir = e, inherits = FALSE))
  expect_false(exists("forced", envir = out, inherits = FALSE))

  expect_identical(out$p, 42)
  expect_true(out$forced)
  expect_false(exists("forced", envir = e, inherits = FALSE))
})

test_that("forced promises keep their value and expression", {
  f <- capture(1 + 2)
  g <- roundtrip(f)

  expect_identical(g(), 3)
  expect_identical(eval(quote(substitute(value)), environment(g)), quote(1 + 2))
})

test_that("missing arguments stay missing", {
  f <- global_fn(function(x, y) environment())

  out <- roundtrip(f(y = 1))
  expect_true(eval(quote(missing(x)), out))
  expect_false(eval(quote(missing(y)), out))
  expect_identical(out$y, 1)
})

test_that("arguments left to their defaults are still missing, and keep their value and expression", {
  f <- global_fn(function(x = 1 + 2, y = stop("forced"), z) {
    force(x)
    environment()
  })

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(f(), compress = compress))
    expect_true(eval(quote(missing(x)), out))
    expect_true(eval(quote(missing(y)), out))
    expect_true(eval(quote(missing(z)), out))

    expect_identical(out$x, 3)
    expect_identical(eval(quote(substitute(x)), out), quote(1 + 2))
    expect_identical(eval(quote(substitute(y)), out), quote(stop("forced")))
    expect_error(out$y, "forced")
  }

  out <- roundtrip(f(x = 5, y = 6))
  expect_false(eval(quote(missing(x)), out))
  expect_false(eval(quote(missing(y)), out))
  expect_true(eval(quote(missing(z)), out))

  # an assignment makes an argument no longer missing
  g <- global_fn(function(x = 1) {
    x <- 2
    environment()
  })
  expect_false(eval(quote(missing(x)), roundtrip(g())))
})

test_that("environments keep their layout", {
  grown <- new.env(parent = emptyenv())
  for (i in 1:1000)
    assign(paste0("v", i), i, grown)

  emptied <- new.env(parent = emptyenv())
  for (i in 1:1000)
    assign(paste0("v", i), i, emptied)
  rm(list = paste0("v", 1:990), envir = emptied)

  small <- new.env(parent = emptyenv(), size = 5L)
  for (i in 1:4)
    assign(paste0("v", i), i, small)

  empty <- new.env(parent = emptyenv())
  large <- new.env(parent = emptyenv(), size = 1000L)
  plain <- list2env(stats::setNames(as.list(1:50), paste0("v", 1:50)), hash = FALSE, parent = emptyenv())
  frame <- global_call(
    global_fn(function(a, b = 2, ...) {
      z <- 1
      environment()
    }),
    1,
    k = 3
  )

  for (e in list(grown, emptied, small, empty, large, plain, frame)) {
    out <- roundtrip(e)
    expected <- unserialize(serialize(e, NULL))

    # the order of the bindings, and what R goes by to decide whether to
    # make a hash table larger
    expect_identical(names(out), names(e))
    expect_identical(as.list(out, all.names = TRUE), as.list(e, all.names = TRUE))
    expect_identical(env.profile(out), env.profile(expected))
    expect_serialized_alike(out, e)
  }
})

test_that("an environment that was read can be added to", {
  e <- new.env(parent = emptyenv(), size = 5L)
  for (i in 1:4)
    assign(paste0("v", i), i, e)

  out <- roundtrip(e)
  for (i in 5:500)
    assign(paste0("v", i), i, out)

  expect_identical(sort(names(out)), sort(paste0("v", 1:500)))
  expect_identical(out$v3, 3L)
  expect_identical(out$v500, 500L)
  expect_gt(env.profile(out)$size, 400)
})

test_that("dots round-trip", {
  f <- global_fn(function(...) environment())

  out <- roundtrip(f(1, b = 2 + 3))
  expect_identical(eval(quote(list(...)), out), list(1, b = 5))

  out <- roundtrip(f())
  expect_identical(eval(quote(list(...)), out), list())
})

test_that("active bindings are saved without being evaluated", {
  e <- new.env(parent = emptyenv())
  counter <- new.env(parent = emptyenv())
  counter$n <- 0

  fn <- function() {
    counter$n <- counter$n + 1
    counter$n
  }
  environment(fn) <- list2env(list(counter = counter), parent = baseenv())
  makeActiveBinding("active", fn, e)

  out <- roundtrip(e)
  expect_identical(counter$n, 0)
  expect_true(bindingIsActive("active", out))
  expect_identical(out$active, 1)
  expect_identical(out$active, 2)
  expect_identical(counter$n, 0)
})
