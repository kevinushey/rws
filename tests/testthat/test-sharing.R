test_that("a vector reachable twice is written and read once", {
  x <- runif(1000)
  l <- list(x, x)

  bytes <- rws_serialize(l)
  expect_lt(length(bytes), 1.5 * 8 * length(x))

  out <- rws_unserialize(bytes)
  expect_identical(out, l)
  expect_true(same_object(out[[1]], out[[2]]))
})

test_that("sharing is preserved at any depth", {
  x <- runif(100)
  names <- c("a", "b")
  l <- list(
    first = list(x = x, deep = list(list(x))),
    second = structure(list(1, 2), names = names, payload = x),
    third = structure(list(3, 4), names = names)
  )

  out <- roundtrip(l)
  expect_identical(out, l)
  expect_true(same_object(out$first$x, out$first$deep[[1]][[1]]))
  expect_true(same_object(out$first$x, attr(out$second, "payload")))
  expect_true(same_object(names(out$second), names(out$third)))
})

test_that("data frames keep sharing their columns", {
  df <- data.frame(a = runif(100), b = runif(100))
  df2 <- df
  df2$c <- 1
  skip_if_not(same_object(df$a, df2$a))

  out <- roundtrip(list(df, df2))
  expect_identical(out, list(df, df2))
  expect_true(same_object(out[[1]]$a, out[[2]]$a))
  expect_true(same_object(out[[1]]$b, out[[2]]$b))
})

test_that("a vector and a copy with different attributes share their data", {
  x <- runif(1000)
  y <- x
  attr(y, "note") <- "a"
  skip_if_not(is_altrep(y) && same_object(altrep_data1(y), x))

  l <- list(x = x, y = y)
  bytes <- rws_serialize(l)
  expect_lt(length(bytes), 1.5 * 8 * length(x))

  # Before R 4.6, identical() asks for writable data, which makes a wrapper
  # take a private copy of data it shares; so the sharing is checked first.
  out <- rws_unserialize(bytes)
  expect_true(same_object(altrep_data1(out$y), out$x))
  expect_identical(out, l)
})

test_that("a forced promise shares its value", {
  x <- runif(100)
  l <- list(x = x, f = capture(x))

  out <- roundtrip(l)
  expect_identical(out$f(), x)
  expect_true(same_object(out$f(), out$x))
})

test_that("copies of a closure share their formals and body", {
  f <- global_fn(function(x, y = 1) {
    x + y
  })
  g <- f
  environment(g) <- new.env(parent = globalenv())

  compiled <- compiler::cmpfun(f)
  compiled2 <- compiled
  environment(compiled2) <- new.env(parent = globalenv())

  out <- roundtrip(list(f, g, compiled, compiled2))
  expect_true(same_object(body(out[[1]]), body(out[[2]])))
  expect_true(same_object(formals(out[[1]]), formals(out[[2]])))
  expect_true(same_object(body(out[[3]]), body(out[[4]])))
  expect_identical(out[[4]](1), 2)
})

test_that("closures made from one template share its body", {
  template <- global_fn(function(x) {
    x + 1
  })

  # No variable is bound to the body these share, and bindings are all that
  # R 3.6 goes by when asked whether an object is shared.
  fns <- lapply(1:2, function(i) {
    fn <- template
    environment(fn) <- new.env(parent = globalenv())
    fn
  })

  out <- roundtrip(fns)
  expect_true(same_object(body(out[[1]]), body(out[[2]])))
  expect_identical(out[[2]](1), 2)
})

test_that("objects with identity are read once", {
  e <- new.env(parent = emptyenv())
  ptr <- .Call(rws:::r_rws_new_extptr, "tag", NULL)

  out <- roundtrip(list(e, ptr, list(e, ptr)))
  expect_true(same_object(out[[1]], out[[3]][[1]]))
  expect_true(same_object(out[[2]], out[[3]][[2]]))
})

test_that("objects are not left looking shared", {
  out <- rws_unserialize(rws_serialize(runif(10)))
  expect_false(.Call(rws:::r_rws_maybe_shared, out))

  out <- rws_unserialize(rws_serialize(list(a = runif(10))))
  expect_false(.Call(rws:::r_rws_maybe_shared, out$a))

  # enough objects with ids to make the reader's table grow
  fns <- lapply(1:500, function(i) capture(c(i, i)))
  skip_if(.Call(rws:::r_rws_maybe_shared, fns[[1]]()))

  out <- rws_unserialize(rws_serialize(fns))
  expect_false(.Call(rws:::r_rws_maybe_shared, out[[1]]()))
  expect_false(.Call(rws:::r_rws_maybe_shared, out[[500]]()))
  expect_identical(out[[500]](), c(500L, 500L))
})
