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

# Each test makes its vectors afresh: identical(), and as of R 4.6.2 any
# request for a wrapper's data, makes a wrapper copy the data it shares.

test_that("a wrapper that knows nothing leaves out the attributes it hides", {
  x <- stats::setNames(runif(1e5), paste0("name", seq_len(1e5)))
  y <- unname(x)
  skip_if_not(is_altrep(y) && same_object(altrep_data1(y), x))

  # as R does, which writes such a wrapper as the vector it stands for
  bytes <- rws_serialize(y)
  expect_true(same_object(altrep_data1(y), x))
  expect_lt(length(bytes), 1.01 * 8 * length(y))

  out <- rws_unserialize(bytes)
  expect_false(is_altrep(out))
  expect_identical(out, y)
  expect_serialized_alike(out, unserialize(serialize(y, NULL)))
})

test_that("a wrapper and the vector inside it share their data in either order", {
  x <- stats::setNames(runif(1000), paste0("name", 1:1000))
  y <- unname(x)
  z <- x
  attr(z, "note") <- "a"
  skip_if_not(is_altrep(y) && same_object(altrep_data1(y), x))
  skip_if_not(is_altrep(z) && same_object(altrep_data1(z), x))

  # the data is written once, and so are the names
  l <- list(y = y, z = z, x = x)
  bytes <- rws_serialize(l)
  expect_lt(length(bytes), 8 * length(x) + 2 * sum(nchar(names(x))))

  out <- rws_unserialize(bytes)
  expect_true(same_object(altrep_data1(out$z), out$y))
  expect_true(same_object(altrep_data1(out$x), out$y))
  expect_identical(out, l)
})

test_that("wrappers around a vector that is not written share their data", {
  x <- stats::setNames(runif(1000), paste0("name", 1:1000))
  y <- unname(x)
  w <- structure(y, note = "b")
  skip_if_not(is_altrep(w) && same_object(altrep_data1(w), x))

  # and the names of the vector are not written at all
  l <- list(y = y, w = w)
  bytes <- rws_serialize(l)
  expect_lt(length(bytes), 1.01 * 8 * length(x))

  out <- rws_unserialize(bytes)
  expect_true(same_object(altrep_data1(out$w), out$y))
  expect_identical(out, l)
})

test_that("a wrapper and the vector inside it make no loop", {
  x <- runif(1000)
  w <- x
  attr(w, "original") <- x
  skip_if_not(is_altrep(w) && same_object(altrep_data1(w), x))

  # sharing the data here would make the attribute a wrapper around the
  # vector that has it
  out <- roundtrip(w)
  expect_identical(out, w)
  expect_false(is_altrep(attr(out, "original")) && same_object(altrep_data1(attr(out, "original")), out))

  # .Internal(inspect()) would not return from a loop
  expect_lt(length(utils::capture.output(.Internal(inspect(out)))), 10)
})

test_that("a list and a wrapper around it share their elements", {
  # vectors that nothing but the list refers to
  l <- lapply(1:100, function(i) runif(10))
  w <- l
  attr(w, "note") <- "a"

  for (x in list(list(l, w), list(w, l))) {
    out <- roundtrip(x)
    expect_true(same_object(out[[1]][[1]], out[[2]][[1]]))
    expect_true(same_object(out[[1]][[100]], out[[2]][[100]]))
    expect_identical(out, x)

    # whichever came second is a wrapper around the other, where R has them
    if (is_altrep(w))
      expect_true(same_object(altrep_data1(out[[2]]), out[[1]]))
  }

  df <- as.data.frame(matrix(runif(200), 2))
  df2 <- df
  attr(df2, "note") <- "b"
  out <- roundtrip(list(df, df2))
  expect_identical(out, list(df, df2))
  expect_true(same_object(out[[1]][[100]], out[[2]][[100]]))
})

test_that("a wrapper reached from inside the list it wraps round-trips", {
  e <- new.env(parent = emptyenv())
  l <- c(list(e), lapply(1:99, function(i) runif(10)))
  w <- l
  attr(w, "note") <- "a"
  e$w <- w

  # The same with an element that is itself a wrapper, which nothing
  # but the list refers to, and which has its id while the list is
  # gone through a second time under it. R marks what is taken from a
  # list through its wrapper as shared, so it is found by that id.
  e2 <- new.env(parent = emptyenv())
  x <- runif(100)
  l2 <- lapply(1:100, function(i) if (i == 1L) structure(x, env = e2) else runif(10))
  w2 <- l2
  attr(w2, "note") <- "a"
  e2$w <- w2

  out2 <- roundtrip(l2)
  inner2 <- attr(out2[[1]], "env")$w
  expect_true(same_object(inner2[[1]], out2[[1]]))
  expect_identical(as.numeric(out2[[1]]), x)
  expect_identical(unclass(inner2)[2:100], l2[2:100])

  # the list is not all there when the wrapper is read, which gets a
  # list of its own
  out <- roundtrip(l)
  inner <- out[[1]]$w
  expect_true(same_object(inner[[1]], out[[1]]))
  expect_identical(attributes(inner), list(note = "a"))
  expect_identical(unclass(inner)[2:100], l[2:100])
  expect_identical(out[2:100], l[2:100])
})

test_that("a list and its wrapper, one inside the other, share their elements", {
  # elements that nothing but the list refers to, written before the
  # environment that leads to the wrapper
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 100L) e else runif(10))
  w <- l
  attr(w, "note") <- "a"
  e$w <- w

  bytes <- rws_serialize(l)
  out <- rws_unserialize(bytes)
  inner <- out[[100]]$w
  for (i in 1:99)
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_true(same_object(inner[[100]], out[[100]]))
  expect_identical(attributes(inner), list(note = "a"))
  expect_identical(out[1:99], l[1:99])

  # and each element is written once
  expect_lt(length(bytes), 2 * 99 * 80)

  # the wrapper outside, and the list reached before its other elements
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 1L) e else runif(10))
  w <- l
  attr(w, "note") <- "a"
  e$l <- l
  rm(l)

  out <- roundtrip(w)
  inner <- out[[1]]$l
  for (i in 2:100)
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_null(attributes(inner))
  expect_identical(inner[2:100], e$l[2:100])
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

  # giving a closure another environment takes its compiled code away,
  # and giving it an attribute does not
  compiled <- compiler::cmpfun(f)
  compiled2 <- structure(compiled, note = "a copy")

  out <- roundtrip(list(f, g, compiled, compiled2))
  expect_true(same_object(body(out[[1]]), body(out[[2]])))
  expect_true(same_object(formals(out[[1]]), formals(out[[2]])))
  expect_true(is_compiled(out[[3]]))
  expect_true(is_compiled(out[[4]]))
  expect_true(same_object(body(out[[3]]), body(out[[4]])))
  expect_identical(out[[4]](1), 2)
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
