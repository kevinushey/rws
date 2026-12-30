test_that("a vector reachable twice is written and read once", {
  x <- runif(1000)
  l <- list(x, x)

  bytes <- rws_serialize(l, compress = FALSE)
  expect_lt(length(bytes), 1.5 * 8 * length(x))

  out <- rws_unserialize(bytes)
  expect_identical(out, l)
  expect_true(same_object(out[[1]], out[[2]]))
})

test_that("mixed vectors keep their types and references across wrappers", {
  x <- runif(1000)
  y <- x
  attr(y, "note") <- "a"
  vectors <- list(x, y, sort(x), 1:1000, c(TRUE, NA), c("a", "b"), as.raw(1:3))
  items <- c(vectors, list(NULL, emptyenv(), quote(a)), rev(vectors))

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(items, compress = compress))
    for (i in seq_along(vectors))
      expect_true(same_object(out[[i]], out[[length(out) + 1L - i]]))
    expect_identical(out, items)
  }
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

test_that("an attribute that is reachable another way is still shared", {
  # 'dimnames' first: R copies a list that is set as that and has another
  # reference, and what is read has one from the reader
  m <- matrix(1:4, 2, dimnames = list(c("a", "b"), c("c", "d")))
  pair <- list(m, attr(m, "dimnames"))
  expect_true(same_object(attr(pair[[1]], "dimnames"), pair[[2]]))

  out <- roundtrip(pair)
  expect_identical(out, pair)
  expect_true(same_object(attr(out[[1]], "dimnames"), out[[2]]))

  # in the other order, where the list is read before the matrix
  out <- roundtrip(rev(pair))
  expect_identical(out, rev(pair))
  expect_true(same_object(attr(out[[2]], "dimnames"), out[[1]]))

  # and the other attributes that R sets by rules of their own
  objects <- list(
    names = c(a = 1, b = 2),
    dim = matrix(1:4, 2),
    tsp = ts(1:10, start = 2000, frequency = 4),
    comment = structure(1:3, comment = "a comment"),
    row.names = data.frame(x = 1:3, row.names = c("a", "b", "c")),
    class = structure(1:3, class = c("first", "second"))
  )
  for (name in names(objects)) {
    x <- objects[[name]]
    pair <- list(x, attr(x, name, exact = TRUE))
    expect_true(same_object(attr(pair[[1]], name, exact = TRUE), pair[[2]]))

    out <- roundtrip(pair)
    expect_identical(out, pair)
    expect_true(same_object(attr(out[[1]], name, exact = TRUE), out[[2]]))
  }
})

test_that("a vector and a copy with different attributes share their data", {
  x <- runif(1000)
  y <- x
  attr(y, "note") <- "a"
  skip_if_not(is_altrep(y) && same_object(altrep_data1(y), x))

  l <- list(x = x, y = y)
  bytes <- rws_serialize(l, compress = FALSE)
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

  # as R does from R 4.1.1, which writes such a wrapper as the vector it
  # stands for. Before that R writes the wrapper, and with it the names.
  bytes <- rws_serialize(y, compress = FALSE)
  expect_true(same_object(altrep_data1(y), x))
  expect_lt(length(bytes), 1.01 * 8 * length(y))

  out <- rws_unserialize(bytes)
  expect_false(is_altrep(out))
  expect_identical(out, y)
  if (getRversion() >= "4.1.1")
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
  bytes <- rws_serialize(l, compress = FALSE)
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

  # and the names of the vector are not written at all; the header is as
  # long as the name of the native encoding makes it
  l <- list(y = y, w = w)
  bytes <- rws_serialize(l, compress = FALSE)
  expect_lt(length(bytes) - length(file_header(bytes)), 1.01 * 8 * length(x))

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

test_that("a vector after a wrapper whose attributes lead to what holds it makes no loop", {
  # The wrapper is read first, inside an environment. Its attribute is the
  # list that holds the vector, so a vector that shared the wrapper's data
  # by wrapping it would be inside itself, whether it is read in that list,
  # beside the wrapper, or in another environment. The vector has the
  # data, and the wrapper is one around it, as in R.
  for (x in list(runif(1000), lapply(1:100, function(i) runif(10)))) {
    for (shape in c("in the list", "beside", "apart")) {
      e1 <- new.env(parent = emptyenv())
      e2 <- new.env(parent = emptyenv())
      outer <- if (shape == "apart") list(e1, e2, x) else list(e1, x)
      w <- x
      attr(w, "back") <- outer
      if (!is_altrep(w))
        next
      if (shape == "beside")
        e1$pair <- list(w, x)
      else
        e1$w <- w
      if (shape == "apart")
        e2$x <- x

      out <- roundtrip(outer)
      w_out <- if (shape == "beside") out[[1]]$pair[[1]] else out[[1]]$w
      x_out <- out[[length(out)]]
      expect_true(same_object(altrep_data1(w_out), x_out))
      expect_true(same_object(attr(w_out, "back"), out))
      expect_false(is_altrep(x_out) && same_object(altrep_data1(x_out), w_out))
      expect_identical(x_out[], x)
      expect_identical(c(w_out), x)
      if (shape == "beside")
        expect_true(same_object(out[[1]]$pair[[2]], x_out))
      if (shape == "apart")
        expect_true(same_object(out[[2]]$x, x_out))
      if (is.list(x))
        expect_true(same_object(x_out[[100]], w_out[[100]]))
    }
  }
})

test_that("a wrapper after a vector whose attributes lead to what holds it wraps that vector", {
  # The vector is read first, inside an environment, and its attribute is
  # the list that holds the environment. The wrapper is made afterwards, as
  # attr<- makes one, and is held through a second environment in that
  # list, so in R it holds the vector and that attribute as well.
  e1 <- new.env(parent = emptyenv())
  e2 <- new.env(parent = emptyenv())
  outer <- list(e1, e2)
  x <- runif(1000)
  attr(x, "back") <- outer
  e1$x <- x
  w <- x
  attr(w, "note") <- "b"
  skip_if_not(is_altrep(w) && same_object(altrep_data1(w), x))
  e2$w <- w

  out <- roundtrip(outer)
  x_out <- out[[1]]$x
  w_out <- out[[2]]$w
  expect_true(same_object(altrep_data1(w_out), x_out))
  expect_true(same_object(attr(x_out, "back"), out))
  expect_true(same_object(attr(w_out, "back"), out))
  expect_identical(attr(w_out, "note"), "b")
  expect_identical(c(w_out), c(x))
})

test_that("vectors after a wrapper whose attributes lead back share its data without them", {
  # The wrapper is written first, then the vector inside it and another
  # wrapper around that. The data is written once, all three share it, and
  # none holds the attributes of another. The vector inside can have
  # attributes of its own, which the first wrapper hides. The attribute
  # leads back directly, through one of its own, or through what an ALTREP
  # vector of a class other than R's own keeps.
  for (case in 1:4) {
    names <- if (case == 2L) paste0("name", 1:1e4)
    x <- stats::setNames(runif(1e4), names)
    e <- new.env(parent = emptyenv())
    w2 <- x
    attr(w2, "note") <- "b"
    outer <- list(e, x, w2)
    scope <- new.env(parent = emptyenv())
    scope$outer <- outer
    w <- x
    attr(w, "back") <- switch(case,
      outer,
      outer,
      structure(0, outer = outer),
      fresh_state(structure(0L, scope = scope))
    )
    e$w <- w
    skip_if_not(is_altrep(w) && same_object(altrep_data1(w), x))
    skip_if_not(is_altrep(w2) && same_object(altrep_data1(w2), x))

    bytes <- rws_serialize(outer, compress = FALSE)
    expect_lt(length(bytes), 8 * length(x) + 2 * sum(nchar(names)) + 1000)

    out <- rws_unserialize(bytes)
    w_out <- out[[1]]$w
    x_out <- out[[2]]
    w2_out <- out[[3]]
    data <- if (is.null(names)) x_out else altrep_data1(x_out)
    expect_false(is.null(data))
    expect_true(same_object(altrep_data1(w_out), data))
    expect_true(same_object(altrep_data1(w2_out), data))
    expect_null(attributes(data))

    back <- attr(w_out, "back")
    back <- switch(case,
      back,
      back,
      attr(back, "outer"),
      attr(altrep_data1(back), "scope")$outer
    )
    expect_true(same_object(back, out))
    expect_identical(attributes(x_out), attributes(x))
    expect_identical(attributes(w2_out), attributes(w2))
    expect_identical(x_out[], x)
    expect_identical(c(w_out), c(x))
  }
})

test_that("a wrapper whose attributes lead back, reached again inside its list, is written once", {
  # Each of many environments in the list refers to the wrapper. The first
  # reaches it before it has an id, which a wrapper takes after what it
  # wraps, so it is written as a list there, which takes its id first, and
  # the others refer to that.
  envs <- lapply(1:200, function(i) new.env(parent = emptyenv()))
  l <- c(envs, lapply(1:64, function(i) runif(3)))
  w <- l
  attr(w, "scope") <- new.env(parent = emptyenv())
  skip_if_not(is_altrep(w) && same_object(altrep_data1(w), l))
  for (e in envs)
    e$w <- w

  bytes <- rws_serialize(w, compress = FALSE)
  expect_lt(length(bytes), 20000)

  out <- rws_unserialize(bytes)
  for (i in 1:200)
    expect_true(same_object(out[[i]]$w, out))
  expect_true(is.environment(attr(out, "scope")))
  expect_identical(unclass(out)[201:264], l[201:264])
})

test_that("a wrapper with metadata, reached again inside its list, is written once", {
  # The same with a wrapper that knows the list has no missing values. The
  # first environment writes it around a twin of the list, from which the
  # second reaches it before it has an id, so it is written as a list
  # there, and the others refer to that.
  envs <- lapply(1:200, function(i) new.env(parent = emptyenv()))
  l <- c(envs, lapply(1:64, function(i) runif(3)))
  w <- .Internal(wrap_meta(l, NA_integer_, 1L))
  skip_if_not(is_altrep(w))
  for (e in envs)
    e$w <- w

  bytes <- rws_serialize(l, compress = FALSE)
  expect_lt(length(bytes), 20000)

  out <- rws_unserialize(bytes)
  inner <- out[[1]]$w
  for (i in 2:200)
    expect_true(same_object(out[[i]]$w, inner))
  expect_length(inner, 264L)
  for (i in c(1, 200, 201, 264))
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_identical(out[201:264], l[201:264])
})

test_that("a wrapper with metadata, reached again from its list, stays a wrapper", {
  # The wrapper writes its list, which reaches it again from an element or
  # from an attribute. Its list is not being written around a twin then, so
  # it stays a wrapper that knows what it knew.
  scope <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) runif(3))
  attr(l, "scope") <- scope
  from_attribute <- .Internal(wrap_meta(l, NA_integer_, 1L))
  skip_if_not(is_altrep(from_attribute))
  scope$w <- from_attribute

  e <- new.env(parent = emptyenv())
  l2 <- c(list(e), lapply(1:99, function(i) runif(3)))
  from_element <- .Internal(wrap_meta(l2, NA_integer_, 1L))
  e$w <- from_element

  value <- list(from_attribute, l, from_element, l2)
  bytes <- rws_serialize(value, compress = FALSE)
  expect_lt(length(bytes), length(rws_serialize(list(l, l2), compress = FALSE)) + 300)

  out <- rws_unserialize(bytes)
  for (i in c(1, 3)) {
    w <- out[[i]]
    # a wrapper written as a list would be read as one
    expect_true(is_altrep(w))
    expect_true(same_object(w[[2]], out[[i + 1]][[2]]))
  }
  expect_true(same_object(altrep_data1(out[[1]]), out[[2]]))
  expect_true(same_object(attr(out[[2]], "scope")$w, out[[1]]))
  expect_true(same_object(out[[4]][[1]]$w, out[[3]]))
})

test_that("wrappers whose attributes lead back, reached from the attributes of their list, share it", {
  # The elements of the list are all written when its attribute leads to
  # the wrappers, so each is written around it, and its data is written
  # once.
  l <- lapply(1:100, function(i) runif(100))
  scope <- new.env(parent = emptyenv())
  attr(l, "scope") <- scope
  for (i in 1:5) {
    view <- l
    attr(view, "back") <- new.env(parent = emptyenv())
    skip_if_not(is_altrep(view) && same_object(altrep_data1(view), l))
    assign(paste0("view", i), view, envir = scope)
  }

  bytes <- rws_serialize(l, compress = FALSE)
  expect_lt(length(bytes), 8 * 100 * 100 * 1.1)

  out <- rws_unserialize(bytes)
  for (i in 1:5) {
    view <- get(paste0("view", i), envir = attr(out, "scope"))
    expect_true(same_object(altrep_data1(view), out))
    expect_true(is.environment(attr(view, "back")))
  }
  expect_identical(unclass(out)[1:100], unclass(l)[1:100])
})

test_that("wrappers whose attributes lead back, reached from the elements of their list, share a copy", {
  # The first is written around a twin of the list without its attributes,
  # as the list is not all written yet, and those after it share the twin.
  # With a second environment, which the twin reaches first, the first
  # wrapper there is written around a twin of its own while the first twin
  # is, and is the one those after it share. The elements are held by the
  # list alone, so nothing else shares them.
  for (holders in 1:2) {
    l <- vector("list", 100)
    for (i in 1:2)
      l[[i]] <- new.env(parent = emptyenv())
    for (i in 3:100)
      l[[i]] <- runif(100)
    for (i in 1:5) {
      view <- l
      attr(view, "back") <- new.env(parent = emptyenv())
      skip_if_not(is_altrep(view) && same_object(altrep_data1(view), l))
      assign(paste0("view", i), view, envir = l[[if (i > 1) holders else 1]])
    }

    bytes <- rws_serialize(l, compress = FALSE)
    expect_lt(length(bytes), (1 + holders) * 8 * 100 * 98 * 1.1)

    out <- rws_unserialize(bytes)
    views <- lapply(1:5, function(i) get(paste0("view", i), envir = out[[if (i > 1) holders else 1]]))
    data <- altrep_data1(views[[5]])
    expect_null(attributes(data))
    expect_null(attributes(altrep_data1(views[[1]])))
    for (view in views[-1])
      expect_true(same_object(altrep_data1(view), data))
    for (view in views)
      expect_true(is.environment(attr(view, "back")))
    expect_false(same_object(attr(views[[1]], "back"), attr(views[[2]], "back")))
    expect_identical(unclass(out)[3:100], l[3:100])
    expect_identical(unclass(views[[1]])[3:100], l[3:100])
    expect_identical(unclass(views[[5]])[3:100], l[3:100])
  }
})

test_that("a chain of views, each reached inside the one before, writes the list's elements once", {
  # Each view is held by an environment in the list that is reached first
  # while the data of the view before is written. Its own data is written
  # there, around a twin of the list when its attribute leads back, or as a
  # list of its own when it is a plain value. The elements are held by the
  # list alone, so only the ids they get there let the views share them.
  k <- 20
  for (back in c("environment", "value")) {
    l <- vector("list", k + 98)
    for (i in 1:k)
      l[[i]] <- new.env(parent = emptyenv())
    for (i in k + 1:98)
      l[[i]] <- runif(100)
    skip_if(.Call(rws:::r_rws_maybe_shared, l[[k + 1]]))
    for (i in 1:k) {
      view <- l
      attr(view, "back") <- if (back == "environment") new.env(parent = emptyenv()) else i
      skip_if_not(is_altrep(view) && same_object(altrep_data1(view), l))
      assign("view", view, envir = l[[i]])
    }

    bytes <- rws_serialize(l, compress = FALSE)
    expect_lt(length(bytes), 8 * 100 * 98 * 1.25)

    out <- rws_unserialize(bytes)
    expect_identical(out[k + 1:98], l[k + 1:98])
    for (i in 1:k) {
      view <- out[[i]]$view
      expect_identical(names(attributes(view)), "back")
      expect_true(same_object(view[[i]], out[[i]]))
      expect_true(same_object(view[[k + 1]], out[[k + 1]]))
      expect_true(same_object(view[[k + 98]], out[[k + 98]]))
    }
  }
})

test_that("a wrapper whose attributes hold plain values keeps the data", {
  # as R writes it: the vector after it is a wrapper around it. A list in
  # the attributes is looked into, but only so far, and so are R's compact
  # sequences and numbers made strings.
  for (value in list("a", list(list("b", 1:3, as.character(1:10))), as.list(1:100))) {
    x <- runif(1000)
    w <- x
    attr(w, "note") <- value
    skip_if_not(is_altrep(w) && same_object(altrep_data1(w), x))

    out <- roundtrip(list(w, x))
    if (length(value) > 50L) {
      expect_true(same_object(altrep_data1(out[[1]]), out[[2]]))
    } else {
      expect_false(is_altrep(out[[1]]))
      expect_true(same_object(altrep_data1(out[[2]]), out[[1]]))
    }
    expect_identical(out, list(w, x))
  }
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
  # gone through a second time under it. A wrapper that shares its data
  # is looked up whatever its references, so it is found by that id.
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

# Where a list or its wrapper is reached from inside the other, both are
# gone through, and an element that nothing else refers to is written
# twice if the pass outside wrote it before the pass inside began, or if the
# pass inside is the list's own: see write_held(). The two that are read
# have equal elements, which they share only where an element has an
# identity or other references.

# Whether that is so for the element 'i' of 'l', where 'w' may be a wrapper
# around 'l'. Before R 4.4 it is a list of its own, and the elements have a
# reference from each.
written_twice <- function(l, w, i) {
  is_altrep(w) && same_object(altrep_data1(w), l) && !.Call(rws:::r_rws_maybe_shared, l[[i]])
}

test_that("a list and its wrapper, one inside the other, round-trip", {
  shared <- runif(10)
  element <- function(i, at) {
    if (i == at)
      e
    else if (i == 50L)
      shared
    else
      runif(10)
  }

  # elements that nothing but the list refers to, written before the
  # environment that leads to the wrapper
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, element, at = 100L)
  w <- l
  attr(w, "note") <- "a"
  e$w <- w
  twice <- written_twice(l, w, 1L)

  out <- roundtrip(l)
  inner <- out[[100]]$w
  expect_true(same_object(inner[[100]], out[[100]]))
  expect_true(same_object(inner[[50]], out[[50]]))
  if (twice)
    expect_false(same_object(inner[[1]], out[[1]]))
  expect_identical(attributes(inner), list(note = "a"))
  expect_identical(out[1:99], l[1:99])
  expect_identical(unclass(inner)[1:99], l[1:99])

  # the wrapper outside, and the list reached before its other elements
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, element, at = 1L)
  w <- l
  attr(w, "note") <- "a"
  e$l <- l
  rm(l)
  twice <- written_twice(e$l, w, 2L)

  out <- roundtrip(w)
  inner <- out[[1]]$l
  expect_true(same_object(inner[[1]], out[[1]]))
  expect_true(same_object(inner[[50]], out[[50]]))
  if (twice)
    expect_false(same_object(inner[[2]], out[[2]]))
  expect_identical(attributes(out), list(note = "a"))
  expect_null(attributes(inner))
  expect_identical(inner[2:100], e$l[2:100])
  expect_identical(unclass(out)[2:100], e$l[2:100])
})

test_that("a wrapper with one reference and the list inside it round-trip", {
  # the wrapper outside, and the list reached from one of its elements
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 50L) e else runif(10))
  w <- l
  attr(w, "note") <- "a"
  e$l <- l
  rm(l)
  twice <- written_twice(e$l, w, 1L)
  top <- list(w)
  rm(w)

  out <- roundtrip(top)[[1]]
  inner <- out[[50]]$l
  expect_true(same_object(inner[[50]], out[[50]]))
  if (twice)
    expect_false(same_object(inner[[1]], out[[1]]))
  expect_identical(attributes(out), list(note = "a"))
  expect_null(attributes(inner))
  expect_identical(inner[-50], e$l[-50])
  expect_identical(unclass(out)[-50], e$l[-50])

  # the list outside, and the wrapper reached from one of its elements
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 50L) e else runif(10))
  w <- l
  attr(w, "note") <- "a"
  e$w <- w
  rm(w)
  twice <- written_twice(l, e$w, 1L)

  out <- roundtrip(l)
  inner <- out[[50]]$w
  expect_true(same_object(inner[[50]], out[[50]]))
  if (twice)
    expect_false(same_object(inner[[1]], out[[1]]))
  expect_identical(attributes(inner), list(note = "a"))
  expect_identical(out[-50], l[-50])
  expect_identical(unclass(inner)[-50], l[-50])
})

test_that("the elements of a list with two references are given no ids", {
  # Without counts of references, everything may be shared.
  skip_if(getRversion() < "4.0.0")

  # as a function gets it: with the reference of the variable and its own
  l <- list(c(1L, 2L), c(3, 4))
  bytes <- rws_serialize(l, compress = FALSE)

  expect_identical(without_digest(bytes)[-seq_along(file_header(bytes))], c(
    as.raw(c(0x91, 0x02)),                                   # shared list of 2
    as.raw(c(0x0c, 0x02)), writeBin(1:2, raw(), endian = "little"),
    as.raw(c(0x0d, 0x02)), writeBin(c(3, 4), raw(), endian = "little"),
    as.raw(0x1f)
  ))
})

test_that("a cycle leads back to an object that looks unshared", {
  # Without counts of references, everything may be shared.
  skip_if(getRversion() < "4.0.0")

  # What is written is a list that only a list in an environment inside it
  # refers to. It is handed over without a variable, as a caller from C
  # hands over an object that it protects: with the one reference.
  for (bindings in 1:2) {
    e <- new.env(parent = emptyenv())
    e$s <- list(list(e))

    # with a second reference to the list that leads back, or without
    if (bindings == 2L)
      e$t <- e$s
    skip_if(.Call(rws:::r_rws_maybe_shared, e$s[[1]]))

    out <- rws_unserialize(.Call(rws:::r_rws_serialize, e$s[[1]], FALSE, TRUE))
    expect_true(same_object(out[[1]]$s[[1]], out))
    expect_identical(ls(out[[1]]), ls(e))
  }
})

test_that("a forced promise shares its value", {
  x <- runif(100)
  l <- list(x = x, f = capture(x))

  out <- roundtrip(l)
  expect_identical(out$f(), x)
  expect_true(same_object(out$f(), out$x))
})

test_that("a promise that two environments hold is still one promise", {
  # whichever of the two is asked first
  for (first in 1:2) {
    scope <- new.env(parent = baseenv())
    scope$n <- 0
    delayedAssign(
      "x",
      {
        n <- n + 1
        n
      },
      eval.env = scope,
      assign.env = scope
    )
    pair <- list(scope, attached_copy(scope))
    lockBinding("x", pair[[2]])

    expect_true(same_promise("x", pair[[1]], pair[[2]]))

    out <- roundtrip(pair)
    expect_true(same_promise("x", out[[1]], out[[2]]))
    expect_identical(out[[1]]$n, 0)
    expect_identical(out[[first]]$x, 1)
    expect_identical(out[[3 - first]]$x, 1)
    expect_identical(out[[1]]$n, 1)

    expect_false(bindingIsLocked("x", out[[1]]))
    expect_true(bindingIsLocked("x", out[[2]]))

    # what was written is as it was
    expect_identical(scope$n, 0)
  }

  # one that has its value
  scope <- new.env(parent = baseenv())
  scope$n <- 0
  delayedAssign(
    "x",
    {
      n <- n + 1
      c(1, 2, 3)
    },
    eval.env = scope,
    assign.env = scope
  )
  pair <- list(scope, attached_copy(scope))
  force(scope$x)

  out <- roundtrip(pair)
  expect_true(same_promise("x", out[[1]], out[[2]]))
  expect_identical(out[[2]]$x, c(1, 2, 3))
  expect_true(same_object(out[[1]]$x, out[[2]]$x))
  expect_identical(out[[1]]$n, 1)
})

test_that("a promise of the environment that is saved is one promise where it is loaded", {
  workspace <- new.env(parent = globalenv())
  workspace$n <- 0
  delayedAssign(
    "x",
    {
      n <- n + 1
      n
    },
    eval.env = workspace,
    assign.env = workspace
  )
  workspace$copy <- attached_copy(workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace, force = FALSE)

  target <- new.env(parent = globalenv())
  expect_identical(rws_load(file, target), c("copy", "n", "x"))
  expect_true(same_promise("x", target, target$copy))
  expect_identical(target$copy$x, 1)
  expect_identical(target$x, 1)
  expect_identical(target$n, 1)
  expect_identical(workspace$n, 0)
})

test_that("a shared default argument stays missing and is evaluated once", {
  make_frame <- global_fn(function(x = n <- n + 1) {
    n <- 0
    environment()
  })
  frame <- make_frame()
  pair <- list(frame, attached_copy(frame))
  expect_true(same_promise("x", frame, pair[[2]]))

  # Either binding can be written first, and either can be asked first.
  for (order in list(1:2, 2:1)) {
    bytes <- rws_serialize(pair[order])
    for (first in 1:2) {
      out <- rws_unserialize(bytes)[order]
      expect_true(same_promise("x", out[[1]], out[[2]]))
      expect_true(eval(quote(missing(x)), out[[1]]))
      expect_false(eval(quote(missing(x)), out[[2]]))
      expect_identical(substitute(x, out[[1]]), quote(n <- n + 1))
      expect_identical(out[[1]]$n, 0)
      expect_identical(out[[first]]$x, 1)
      expect_identical(out[[3 - first]]$x, 1)
      expect_identical(out[[1]]$n, 1)
      expect_true(eval(quote(missing(x)), out[[1]]))
    }
  }
  expect_identical(frame$n, 0)

  # Clear the missing bits so the reader wraps the shared promise in a
  # delayed binding as older readers do. The flags of x come after the
  # list (two bytes) and the header of the frame (five bytes).
  bytes <- rws_serialize(pair, compress = FALSE)
  at <- length(file_header(bytes)) + 8L
  expect_identical(bytes[[at]], as.raw(0x22))
  bytes[[at]] <- as.raw(0x02)
  for (first in 1:2) {
    out <- rws_unserialize(redigest(bytes))
    expect_false(same_promise("x", out[[1]], out[[2]]))
    expect_identical(out[[1]]$n, 0)
    expect_identical(out[[first]]$x, 1)
    expect_identical(out[[3 - first]]$x, 1)
    expect_identical(out[[1]]$n, 1)
  }

  # A default already evaluated when it is written keeps its value.
  expect_identical(frame$x, 1)
  out <- roundtrip(pair)
  expect_true(same_promise("x", out[[1]], out[[2]]))
  expect_true(eval(quote(missing(x)), out[[1]]))
  expect_identical(out[[2]]$x, 1)
  expect_identical(out[[1]]$n, 1)
})

test_that("a shared default is evaluated in the frame loaded into", {
  frame <- global_fn(function(x = new.env()) environment())()
  frame$copy <- attached_copy(frame)
  lockBinding("x", frame)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, frame, compress = TRUE, force = FALSE)

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  expect_true(same_promise("x", target, target$copy))
  expect_true(bindingIsLocked("x", target))
  expect_false(bindingIsLocked("x", target$copy))
  expect_true(eval(quote(missing(x)), target))
  expect_identical(parent.env(target$copy$x), target)
  expect_identical(target$x, target$copy$x)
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

# A class laid out as S7 before 1.0 laid one out: a constructor with the
# rest of the definition in its attributes. Every object of the class holds
# the class as an attribute, and R's own serialization writes it again for
# each one, which made saved ggplot2 plots large:
# https://github.com/tidyverse/ggplot2/issues/6784
#
# The class names are not S7's, so that no S7 method applies to these.
carried_class <- function(name, parent = NULL, properties = character()) {
  own <- lapply(properties, carried_property)
  names(own) <- properties

  constructor <- sourceless_fn()
  structure(
    constructor,
    name = name,
    parent = parent,
    properties = c(attr(parent, "properties"), own),
    constructor = constructor,
    class = "rws_test_class"
  )
}

# With a default of its own, so that no two properties are written alike.
carried_property <- function(name) {
  structure(
    list(name = name, validator = sourceless_fn(), default = runif(16)),
    class = "rws_test_property"
  )
}

carrying_object <- function(class, ...) {
  object <- bare_object()
  attributes(object) <- c(list(class = attr(class, "name"), S7_class = class), list(...))
  object
}

test_that("objects that carry the definition of their class share one copy of it", {
  element <- carried_class("element", properties = "inherit.blank")
  element_text <- carried_class(
    "element_text",
    parent = element,
    properties = c("family", "face", "colour", "size", "hjust", "vjust", "angle", "lineheight", "margin", "debug")
  )

  n <- 50L
  texts <- lapply(seq_len(n), function(i) carrying_object(element_text, size = i, inherit.blank = TRUE))
  objects <- c(list(carrying_object(element, inherit.blank = FALSE)), texts)
  expect_true(same_object(attr(texts[[1]], "S7_class"), attr(texts[[n]], "S7_class")))

  # The objects take the room they would take without their class, plus
  # the room of one class. A class written for each would take 'n' of those.
  without <- lapply(objects, `attr<-`, "S7_class", NULL)
  one_class <- length(rws_serialize(element_text, compress = FALSE))
  expect_lt(
    length(rws_serialize(objects, compress = FALSE)),
    length(rws_serialize(without, compress = FALSE)) + 2 * one_class
  )

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(objects, compress = compress))
    expect_serialized_alike(out, objects)

    read <- lapply(out, attr, "S7_class")
    for (i in seq_len(n))
      expect_true(same_object(read[[i + 1L]], read[[2L]]))

    # the class that the other inherits from is the one its own object has
    expect_true(same_object(attr(read[[2L]], "parent"), read[[1L]]))
    expect_true(same_object(
      attr(read[[2L]], "properties")$inherit.blank,
      attr(read[[1L]], "properties")$inherit.blank
    ))
  }
})

test_that("objects with identity are read once", {
  e <- new.env(parent = emptyenv())
  ptr <- new_extptr("tag", NULL)

  out <- roundtrip(list(e, ptr, list(e, ptr)))
  expect_true(same_object(out[[1]], out[[3]][[1]]))
  expect_true(same_object(out[[2]], out[[3]][[2]]))
})

test_that("the attributes of an ALTREP vector are shared with the rest of what is written", {
  # strings that R has yet to make, which is an ALTREP vector that keeps
  # the attributes it is given
  big <- runif(100)
  x <- as.character(1:10)
  attr(x, "big") <- big
  expect_true(is_altrep(x))

  # whichever of the two is written first
  out <- roundtrip(list(x, big))
  expect_true(is_altrep(out[[1]]))
  expect_true(same_object(attr(out[[1]], "big"), out[[2]]))
  expect_identical(out, list(x, big))

  out <- roundtrip(list(big, x))
  expect_true(is_altrep(out[[2]]))
  expect_true(same_object(attr(out[[2]], "big"), out[[1]]))

  # an attribute that leads back to the vector
  scope <- new.env(parent = emptyenv())
  y <- as.character(1:5)
  attr(y, "scope") <- scope
  scope$y <- y

  out <- roundtrip(y)
  expect_true(is_altrep(out))
  expect_true(same_object(attr(out, "scope")$y, out))
  expect_identical(as.vector(out), as.character(1:5))

  # and one ahead of it, which is met again on the way back and is still
  # written once
  payload <- runif(1e4)
  scope <- new.env(parent = emptyenv())
  z <- as.character(1:5)
  attr(z, "payload") <- payload
  attr(z, "scope") <- scope
  scope$z <- z
  rm(payload)

  bytes <- rws_serialize(z, compress = FALSE)
  expect_lt(length(bytes), 1.5 * 8e4)

  out <- rws_unserialize(bytes)
  expect_true(same_object(attr(out, "scope")$z, out))
  expect_identical(attr(out, "payload"), attr(z, "payload"))
})

test_that("an ALTREP vector keeps repeated attributes in order", {
  # Two names can translate to the same symbol when R reads them in another locale.
  x <- as.character(1:10)
  attr(x, "NOTE") <- "first"
  attr(x, "note") <- "second"
  x <- unserialize(rename_tag(serialize(x, NULL), "NOTE", "note"))
  expect_true(is_altrep(x))

  out <- roundtrip(list(x, attr(x, "note")))
  expect_identical(names(attributes(out[[1]])), c("note", "note"))
  expect_identical(attr(out[[1]], "note"), "first")
  expect_true(same_object(attr(out[[1]], "note"), out[[2]]))
  expect_serialized_alike(out[[1]], x)
})

test_that("an ALTREP vector with attributes is read as R's serialization writes it", {
  # a class, which R notes on the object as well, between other attributes
  x <- as.character(1:10)
  attr(x, "first") <- 1
  class(x) <- c("rws_test_a", "rws_test_b")
  attr(x, "last") <- list(2)
  expect_true(is_altrep(x))

  out <- roundtrip(x)
  expect_true(is_altrep(out))
  expect_true(is.object(out))
  expect_true(inherits(out, "rws_test_b"))
  expect_identical(names(attributes(out)), c("first", "class", "last"))
  expect_serialized_alike(out, x)

  # its attributes are shared with what else is written, as those of a
  # vector without a class are
  pair <- roundtrip(list(x, attr(x, "last")))
  expect_true(is_altrep(pair[[1]]))
  expect_true(same_object(attr(pair[[1]], "last"), pair[[2]]))

  # an attribute that R has rules for
  named <- as.character(1:3)
  names(named) <- c("a", "b", "c")
  expect_true(is_altrep(named))

  out <- roundtrip(named)
  expect_true(is_altrep(out))
  expect_serialized_alike(out, named)

  # and one under the name that the slots of an S4 object have a rule for
  data <- as.character(1:3)
  attr(data, ".Data") <- 1
  expect_true(is_altrep(data))

  out <- roundtrip(data)
  expect_true(is_altrep(out))
  expect_serialized_alike(out, data)

  # an ALTREP class of the suite's, which makes up what is written of it
  fresh <- fresh_state(1:5)
  attr(fresh, "note") <- "a note"
  expect_true(is_altrep(fresh))

  out <- roundtrip(fresh)
  expect_true(is_altrep(out))
  expect_identical(attr(out, "note"), "a note")
  expect_identical(as.vector(out), 1:5)
})

test_that("object references survive new pages and a larger directory", {
  # The list has id zero. Each element also has an owner in 'objects',
  # so element i gets id i. Page five needs a larger directory.
  n <- 16400L
  objects <- lapply(seq_len(n), function(i) c(i, -i))
  ids <- c(4095:4097, 16383:16385)
  x <- c(objects, objects[ids])

  for (compress in c(FALSE, TRUE)) {
    bytes <- rws_serialize(x, compress = compress)
    out <- rws_unserialize(bytes)
    for (i in seq_along(ids))
      expect_true(same_object(out[[ids[i]]], out[[n + i]]))
    expect_identical(out, x)

    # Only the repeated elements should still have two owners. Check a
    # slot on the first, an intermediate and the partially filled page.
    out <- rws_unserialize(bytes)
    if (getRversion() >= "4.0.0") {
      for (i in c(1L, 8192L, n))
        expect_false(.Call(rws:::r_rws_maybe_shared, out[[i]]))
    }

    out[[4096L]][1] <- 0L
    expect_identical(out[[n + 2L]], c(4096L, -4096L))
  }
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

test_that("serializing does not leave large vectors looking shared", {
  # Before R 4.0 there are no counts of references that could be left too
  # high: a list that was passed to a function has its elements look shared.
  skip_if(getRversion() < "4.0.0")

  # a writer to memory goes back to these when it is done: see rws_put_payload()
  l <- list(a = runif(1e4), b = sample.int(1e4))
  skip_if(.Call(rws:::r_rws_maybe_shared, l$a))

  bytes <- rws_serialize(l)
  expect_false(.Call(rws:::r_rws_maybe_shared, l$a))
  expect_false(.Call(rws:::r_rws_maybe_shared, l$b))

  # and so writes them the same way again
  expect_identical(rws_serialize(l), bytes)
})

test_that("objects held across a callback are not left looking shared", {
  skip_if(getRversion() < "4.0.0")
  set_wrapper("rws_marker", unclass, identity)

  # The environment always has an id, and the list has one as the object
  # asked for. The writer holds both across the callback for the marker.
  l <- list(e = new.env(parent = emptyenv()), x = list(1, structure(2, class = "rws_marker")))
  skip_if(.Call(rws:::r_rws_maybe_shared, l$e) || .Call(rws:::r_rws_maybe_shared, l$x))

  bytes <- rws_serialize(l)
  expect_false(.Call(rws:::r_rws_maybe_shared, l$e))
  rws_serialize(l$x)
  expect_false(.Call(rws:::r_rws_maybe_shared, l$x))

  # and so 'x' is not given an id the next time
  expect_identical(rws_serialize(l), bytes)
})

test_that("the writer lowers every count it raised, whether or not the write fails", {
  skip_if(getRversion() < "4.0.0")
  calls <- 0
  set_wrapper("rws_marker", function(x) {
    calls <<- calls + 1
    unclass(x)
  }, identity)
  set_wrapper("rws_failing", function(x) stop("the callback failed"), identity)

  # Thousands of environments with ids between two callbacks take more than
  # one of the vectors that the writer holds them in.
  envs <- lapply(1:5000, function(i) new.env(parent = emptyenv()))
  skip_if(.Call(rws:::r_rws_maybe_shared, envs[[1]]) || .Call(rws:::r_rws_maybe_shared, envs[[5000]]))

  # A second reference to one marker would make no callback.
  rws_serialize(list(structure(1, class = "rws_marker"), envs, structure(2, class = "rws_marker")))
  expect_identical(calls, 2)
  for (i in c(1, 5000))
    expect_false(.Call(rws:::r_rws_maybe_shared, envs[[i]]))

  expect_error(
    rws_serialize(list(structure(1, class = "rws_marker"), envs, structure(1, class = "rws_failing"))),
    "the callback failed"
  )
  for (i in c(1, 5000))
    expect_false(.Call(rws:::r_rws_maybe_shared, envs[[i]]))
})

# Objects with data inside a wrapper, which nothing else holds and which the
# writer keeps until it is done: see rws_writer_keep(). Each call makes them
# anew.
wrapped_parts <- function() {
  x <- list()
  x$a <- structure(sample.int(10L, 300L, TRUE), names = paste0("k", 1:300))

  frame <- data.frame(x = runif(100))
  frame$y <- structure(runif(100), label = "y")

  list(list = x, frame = frame)
}

test_that("writing an object again writes the same bytes", {
  skip_if(getRversion() < "4.0.0")

  # Data left looking shared after the first write would be given an id in
  # every later one.
  for (mode in c("none", "fast", "balanced", "compact")) {
    same <- vapply(names(wrapped_parts()), function(name) {
      x <- wrapped_parts()[[name]]
      first <- rws_serialize(x, mode)
      identical(rws_serialize(x, mode), first)
    }, logical(1))
    expect_identical(same, c(list = TRUE, frame = TRUE))
  }

  file <- tempfile()
  on.exit(unlink(file))
  env <- list2env(wrapped_parts())
  rws_save(file, env)
  first <- readBin(file, "raw", file.size(file))
  rws_save(file, env)
  expect_identical(readBin(file, "raw", file.size(file)), first)
})

test_that("the writer lowers the counts of what it keeps, whether or not the write fails", {
  skip_if(getRversion() < "4.0.0")
  set_wrapper("rws_failing", function(x) stop("the callback failed"), identity)

  # A value in frame cells is kept before it is written, so it looks shared
  # in every write, and the same each time.
  e <- evalq(environment(), pairlist(1, x = runif(10)), baseenv())
  skip_if(.Call(rws:::r_rws_maybe_shared, e[["x"]]))
  rws_serialize(e)
  expect_false(.Call(rws:::r_rws_maybe_shared, e[["x"]]))

  x <- wrapped_parts()$list
  skip_if_not(is_altrep(x$a))
  skip_if(.Call(rws:::r_rws_maybe_shared, altrep_data1(x$a)))
  expect_error(rws_serialize(list(x, structure(1, class = "rws_failing"))), "the callback failed")
  expect_false(.Call(rws:::r_rws_maybe_shared, altrep_data1(x$a)))
})

test_that("sharing is read back from what other versions of R write", {
  # list(c(9, 9), v, v), where v is c(1, 2, 3), as two writers put it. From
  # R 4.0 on the first vector has one owner and is not a shared item, so 'v'
  # is object 1. R 3.6 cannot tell, makes it one, and 'v' is object 2.
  header <- c(
    as.raw(c(0x89, 0x52, 0x57, 0x53, 0x0d, 0x0a, 0x1a, 0x0a)), # magic
    as.raw(c(0x6f, 0x01, 0x01)),                               # object, format 1, one bitmap byte
    as.raw(c(0x02, 0x06, 0, 2, 0, 4, 6, 1)),                   # an encoding, rws 0.2.0, R 4.6.1
    as.raw(0x05), charToRaw("UTF-8"),                          # strings are in UTF-8
    as.raw(c(0x91, 0x03))                                      # shared list of 3
  )
  first <- writeBin(c(9, 9), raw(), endian = "little")
  v <- c(
    as.raw(c(0x8d, 0x03)),                                     # shared reals, 3
    writeBin(c(1, 2, 3), raw(), endian = "little")
  )
  end <- as.raw(0x1f)

  # each: the first vector's tag and length, then a reference to 'v'
  streams <- list(
    with_digest(c(header, as.raw(c(0x0d, 0x02)), first, v, as.raw(c(0x01, 0x01)), end)),
    with_digest(c(header, as.raw(c(0x8d, 0x02)), first, v, as.raw(c(0x01, 0x02)), end))
  )

  for (bytes in streams) {
    out <- rws_unserialize(bytes)
    expect_true(same_object(out[[2]], out[[3]]))

    # changed before anything looks at the elements, because looking is
    # enough for R 3.6 to treat a value as shared from then on
    out <- rws_unserialize(bytes)
    out[[2]][1] <- 0
    expect_identical(out, list(c(9, 9), c(0, 2, 3), c(1, 2, 3)))
  }
})

test_that("identical payloads preserve independent objects and genuine aliases", {
  set.seed(100)
  x <- random_doubles(32768)
  x[1:5] <- c(-0, NA_real_, NaN, -NaN, Inf)
  y <- x[seq_along(x)]
  attr(y, "note") <- "copy"
  z <- replace(x, 1, 0)
  expect_false(same_object(x, y))
  v <- list(x, y, x, z, y)
  # Derived columns can also encode a copy at very little cost.
  scope_compression_test()
  before <- rws_serialize(v, TRUE)
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  after <- rws_serialize(v, TRUE)
  expect_lt(length(after), 0.75 * length(before))
  expect_serialized_as_written(v, TRUE)
  expect_true(has_feature(after, "payloads"))
  expect_identical(rws_serialize(list(x, x, z), TRUE)[flags_byte], before[flags_byte])
  Sys.setenv(RWS_DEDUP_PAYLOADS = "1")
  expect_true(identical(rws_serialize(v, TRUE), after))
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  out <- rws_unserialize(after)
  expect_true(identical(v, out, num.eq = FALSE, single.NA = FALSE))
  expect_true(same_object(out[[1]], out[[3]]))
  expect_true(same_object(out[[2]], out[[5]]))
  expect_false(same_object(out[[1]], out[[2]]))
  expect_false(same_object(out[[1]], out[[4]]))
  after[flags_byte] <- before[flags_byte]
  expect_error(rws_unserialize(redigest(after)), "length exceeds input size")

  Sys.setenv(RWS_DEDUP_PAYLOADS = "1")
  raw <- random_raw(16385)
  more <- lapply(1:18, function(i) random_raw(16385))
  expect_compressed_roundtrip(c(list(raw), more, list(raw[], raw[], more[[17]][])))
})

test_that("a matching sample still needs the same type, size and every byte", {
  scope_compression_test()
  set.seed(241)
  x <- random_raw(16385)
  y <- replace(x, 16000L, as.raw(255L - as.integer(x[16000L])))
  reused <- function(bytes) has_feature(bytes, "payloads")

  # The change lies between sampled words. The newest candidate can
  # hide an older match, but it must never supply the wrong bytes.
  v <- list(x, y, x[])
  plain <- rws_serialize(v)
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  expect_true(identical(rws_serialize(v), plain))
  expect_false(reused(plain))

  # The last sampled word ends at the final byte, even for an odd
  # length. A difference there leaves the older match visible.
  last <- length(x)
  z <- replace(x, last, as.raw(255L - as.integer(x[last])))
  triplet <- list(x, z, x[])
  bytes <- rws_serialize(triplet)
  expect_true(reused(bytes))
  expect_identical(rws_unserialize(bytes), triplet)

  kinds <- list(integer(4096), logical(4096), raw(16384), raw(16385))
  outside <- list(raw(16383), raw(16383), raw(2^24 + 1), raw(2^24 + 1))
  expect_false(reused(rws_serialize(kinds)))
  expect_false(reused(rws_serialize(outside)))

  # A literal above the balanced budget must leave earlier slots intact.
  eligible <- raw(2^20 + 1)
  around <- list(eligible, outside[[3L]], eligible[])
  bytes <- rws_serialize(around, "balanced")
  expect_true(reused(bytes))
  expect_identical(rws_unserialize(bytes), around)

  # Compact mode has the same budget, and writes both literals over it.
  expect_false(reused(rws_serialize(outside, "compact")))

  for (n in c(16384, 16385, 2^20, 2^20 + 1)) {
    a <- random_raw(n)
    pair <- list(a, a[])
    for (mode in c("fast", "balanced", "compact")) {
      bytes <- rws_serialize(pair, mode)
      expect_true(reused(bytes))
      expect_identical(rws_unserialize(bytes), pair)
    }
  }

  Sys.setenv(RWS_DEDUP_PAYLOADS = "1")
  full <- rws_serialize(v)
  expect_identical(rws_serialize(v, "fast"), plain)
  expect_true(reused(full))
  expect_identical(rws_unserialize(full), v)
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  expect_identical(rws_serialize(v, "compact"), full)
})

test_that("larger payloads keep their own attributes and aliases across callbacks", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  set.seed(270)
  x <- runif(336776)
  x[1:6] <- c(0, -0, NA_real_, NaN, -NaN, Inf)
  y <- structure(x[], note = "independent")
  v <- list(x, calls_back(), y, x, y)
  for (mode in c("fast", "balanced", "compact")) {
    bytes <- rws_serialize(v, mode)
    expect_lt(length(bytes), length(rws_serialize(x, mode)) + 1024)
    expect_serialized_as_written(v, mode)
    out <- rws_unserialize(bytes)
    expect_true(identical(v, out, num.eq = FALSE, single.NA = FALSE))
    expect_false(same_object(out[[1]], out[[3]]))
    expect_true(same_object(out[[1]], out[[4]]))
    expect_true(same_object(out[[3]], out[[5]]))
  }
  Sys.setenv(RWS_DEDUP_PAYLOADS = "0")
  expect_false(has_feature(rws_serialize(v, "fast"), "payloads"))
  expect_false(has_feature(rws_serialize(v), "payloads"))
})

test_that("payload slots number eligible literals up to 16 MiB in stream order", {
  # Construct stored blocks independently of the writer. The seventeenth
  # literal takes slot 16.
  values <- lapply(1:17, function(i) rep(as.raw(i), 16384))
  block <- function(data) c(varints(length(data)), as.raw(0), data)
  literal <- function(x) block(c(as.raw(15), varints(length(x)), x))
  body <- c(block(as.raw(c(17, 18))), do.call(c, lapply(values, literal)))
  ref <- function(slot) block(as.raw(c(15, rep(255, 9), 1, slot, 31)))
  header <- file_header(rws_serialize(1L))
  header[flags_byte] <- header[flags_byte] | as.raw(32)
  bytes <- with_digest(c(header, body, ref(16)))
  file <- tempfile()
  on.exit(unlink(file))
  writeBin(bytes, file)
  for (out in list(rws_unserialize(bytes), rws_read(file))) {
    expect_identical(out, c(values, values[17]))
    expect_false(same_object(out[[17]], out[[18]]))
  }
  expect_identical(rws_unserialize(with_digest(c(header, body, ref(0)))), c(values, values[1]))
  expect_error(rws_unserialize(with_digest(c(header, body, ref(17)))), "invalid payload reference")
  expect_error(rws_unserialize(with_digest(c(header, ref(0)))), "invalid payload reference")

  # A literal over 1 MiB takes a slot of its own.
  big <- c(rep(block(raw(2^18)), 4L), block(as.raw(1)))
  start <- block(c(as.raw(c(17, 3, 15)), varints(2^20 + 1)))
  large <- c(raw(2^20), as.raw(1))
  for (slot in 0:1) {
    out <- rws_unserialize(with_digest(c(header, start, big, literal(values[[1]]), ref(slot))))
    expect_identical(out, list(large, values[[1]], list(large, values[[1]])[[slot + 1L]]))
  }

  # The history holds 16 MiB. A literal that leaves no room for the one
  # before it takes that one's slot away.
  filler <- function(n) {
    sizes <- c(rep(2^18, n %/% 2^18), n %% 2^18)
    length <- as.raw(c(n %/% 128^(0:2) %% 128 + 128, n %/% 128^3))
    c(block(c(as.raw(15), length)), unlist(lapply(sizes, function(size) block(raw(size)))))
  }
  around <- function(n) with_digest(c(header, block(as.raw(c(17, 3))), literal(values[[1]]), filler(n), ref(0)))
  expect_identical(rws_unserialize(around(2^24 - 16384))[[3]], values[[1]])
  expect_error(rws_unserialize(around(2^24 - 16383)), "invalid payload reference")
})

test_that("frame cells and payload references after a large literal can occur together", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  frame <- evalq(environment(), pairlist(x = 1, x = 2), baseenv())
  a <- rep(as.raw(1), 16384)
  b <- rep(as.raw(2), 16384)
  v <- list(frame, raw(2^20 + 1), a, b, a[])
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(v, mode)
    expect_true(has_feature(bytes, "frame_cells"))
    expect_true(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(out[-1], v[-1])
    expect_identical(out[[1]]$x, 1)
    rm(x, envir = out[[1]])
    expect_identical(out[[1]]$x, 2)
  }
})

test_that("a large literal shifts the slots of later small payloads", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  a <- rep(as.raw(1), 16384)
  b <- rep(as.raw(2), 16384)
  for (n in c(2^20, 2^20 + 1)) {
    large <- raw(n)
    for (mode in c("fast", "balanced", "compact")) {
      # The large vector is never referenced, but takes slot 0.
      v <- list(large, a, b, a[])
      bytes <- rws_serialize(v, mode)
      expect_true(has_feature(bytes, "payloads"))
      expect_identical(rws_unserialize(bytes), v)
      expect_serialized_as_written(v, mode)
    }
  }
})

test_that("references before and after the seventeenth literal find their slots", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  values <- lapply(1:17, function(i) rep(as.raw(i), 16384))
  before <- c(values[1:16], list(values[[1]][]))
  after <- c(before, values[17])
  both <- c(after, list(values[[1]][]))
  for (mode in c("fast", "balanced", "compact")) {
    for (v in list(before, after, both)) {
      bytes <- rws_serialize(v, mode)
      expect_true(has_feature(bytes, "payloads"))
      expect_identical(rws_unserialize(bytes), v)
      expect_serialized_as_written(v, mode)
    }
    expect_identical(sum(written_blocks(bytes)$size) %/% 16384, 17)
  }
})

test_that("the payload byte budget evicts oldest first", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  # Exactly 16 MiB, then one more eligible literal.
  a <- raw(2^20)
  b <- raw(2^21)
  long <- raw(13 * 2^20)
  v <- list(a, b, long, a[], raw(16384), b[], a[])
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(v, mode)
    literals <- sum(written_blocks(bytes)$size) %/% 16384
    expect_identical(literals, 1025 + 64)
    expect_identical(rws_unserialize(bytes), v)
    expect_serialized_as_written(v, mode)

    # Adding 3 MiB to a full window has to evict both a and b before
    # testing the next copy of b.
    multiple <- list(a, b, long, raw(3 * 2^20), calls_back(), b[])
    bytes <- rws_serialize(multiple, mode)
    mib <- sum(written_blocks(bytes)$size) %/% 2^20
    expect_identical(mib, 21)
    expect_identical(rws_unserialize(bytes), multiple)
  }
})

test_that("only eligible literals advance the sampled payload history", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  set.seed(242)
  x <- random_raw(16384)
  gap <- lapply(1:256, function(i) random_raw(16384))
  # An alias, an ineligible vector and a payload reference all leave
  # the first literal in slot zero, until the 256th new literal.
  v <- c(list(x), gap[1:255], list(x, raw(1), gap[[255]][], x[]))
  bytes <- rws_serialize(v)
  expect_serialized_as_written(v, TRUE)
  out <- rws_unserialize(bytes)
  expect_identical(out, v)
  expect_true(same_object(out[[1]], out[[257]]))
  expect_false(same_object(out[[1]], out[[260]]))
  # Count decoded bytes because Zstandard can also compress two raw
  # vectors together. The headers and references take less than 16 KiB.
  expect_identical(sum(written_blocks(bytes)$size) %/% 16384, 256)
  evicted <- c(list(x), gap, list(x[]))
  expect_false(has_feature(rws_serialize(evicted), "payloads"))
})

test_that("payloads are saved for reuse across native serialization", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  set.seed(246)
  x <- random_raw(2^18)
  # R's serializer writes compiled code, and could run R code for this
  # one: see calls_back(). Both modes must finish copying x first and keep
  # its original bytes to compare.
  v <- list(x, calls_back(), x[])
  for (mode in c("balanced", "compact")) {
    expect_identical(borrowed_size(x, mode), 2^18)
    expect_identical(borrowed_size(list(x, calls_back()), mode), 0)
    bytes <- rws_serialize(v, mode)
    reused <- has_feature(bytes, "payloads")
    expect_true(reused)
    expect_serialized_as_written(v, mode)
    expect_identical(rws_unserialize(bytes), v)
  }

  # Two callbacks followed by wraparound. The first snapshot is
  # replaced with a new literal and the last reference uses that slot.
  f <- compiler::cmpfun(as.function(c(alist(a = ), list(quote(a + 1))), envir = globalenv()))
  gap <- lapply(seq_len(255L), function(i) random_raw(16384L))
  y <- random_raw(32768L)
  items <- c(list(x, f, calls_back(), x[]), gap, list(y, calls_back(), y[]))
  bytes <- rws_serialize(items)
  # Only x, the 255 intervening vectors and y are literals.
  expect_identical(sum(written_blocks(bytes)$size) %/% 16384, 16 + 255 + 2)
  expect_serialized_as_written(items, TRUE)
  out <- rws_unserialize(bytes)
  expect_identical(out[[4]], x)
  expect_false(same_object(out[[1]], out[[4]]))
  expect_identical(out[[length(out)]], y)

  Sys.setenv(RWS_DEDUP_PAYLOADS = "0")
  for (mode in c("balanced", "compact"))
    expect_identical(borrowed_size(list(x, calls_back()), mode), 0)
})

test_that("the writer copies the vectors it compares later ones with only before a callback", {
  scope_compression_test()
  set.seed(431)
  x <- random_doubles(65536L)
  y <- random_doubles(65536L)
  size <- 8 * 65536

  # R's serializer writes compiled code, and the R code it could run for
  # this one could change a vector written before it. One written after
  # it stays where it is.
  copies <- function(mode) {
    expect_identical(history_copies(list(x, y), mode), 0)
    expect_identical(history_copies(list(x, y, calls_back()), mode), 2 * size)
    expect_identical(history_copies(list(x, calls_back(), y), mode), size)
  }

  # An equal vector could refer to either, whichever search looks for it.
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  copies("fast")
  copies("balanced")
  copies("compact")
  Sys.setenv(RWS_DEDUP_PAYLOADS = "0")

  # Each could be the key of a derived column.
  Sys.unsetenv("RWS_DERIVED")
  copies("compact")

  # So could the columns of a table, and those of its subset, which are
  # written as rows of the table's.
  Sys.unsetenv("RWS_ROW_MAPS")
  d <- data.frame(x = rnorm(40000L), y = rnorm(40000L))
  train <- d[d$x > -1, ]
  row.names(train) <- NULL
  expect_true(has_row_map(rws_serialize(list(d, train), "compact")))
  expect_identical(history_copies(list(d, train), "compact"), 0)
  expect_identical(history_copies(list(d, calls_back(), train), "compact"), 2 * 8 * nrow(d))
  expect_identical(history_copies(list(d, train, calls_back()), "compact"), 2 * 8 * (nrow(d) + nrow(train)))

  # With every search on, several histories hold a vector: the payloads,
  # and in balanced and compact modes the keys. They share one copy of
  # it. Compact mode also has a column key and a context key, which for
  # a double are not its bytes: each is four bytes for each double.
  Sys.unsetenv(compression_switches)
  expect_identical(history_copies(list(x, calls_back()), "fast"), size)
  expect_identical(history_copies(list(x, calls_back()), "balanced"), size)
  expect_identical(history_copies(list(x, calls_back()), "compact"), 2 * size)

  # An integer's context key is its elements, and shares the copy too.
  # So does its column key, which is all of them.
  i <- sample.int(1000000000L, 65536L, replace = TRUE)
  for (mode in c("fast", "balanced", "compact")) {
    copied <- 4 * 65536
    expect_identical(history_copies(list(i, calls_back()), mode), copied)
    # once, however many callbacks follow
    expect_identical(history_copies(list(i, calls_back(), calls_back()), mode), copied)
    expect_identical(history_copies(list(i, calls_back(), y, calls_back()), mode), copied + history_copies(list(y, calls_back()), mode))
  }

  # The copy lasts as long as its last key does: the column history has
  # ten keys, and here the tenth vector after the callback pushes the
  # integers out of it. The payloads still have them, and an equal vector
  # written after that is read from theirs.
  later <- lapply(1:12, function(j) sample.int(1000000000L, 4096L + j, replace = TRUE))
  expect_identical(
    history_copies(c(list(i, calls_back()), later, list(calls_back())), "compact"),
    4 * 65536 + 4 * sum(lengths(later))
  )
  pushed <- c(list(i, calls_back()), later)
  bytes <- rws_serialize(c(pushed, list(i[])), "compact")
  expect_true(has_feature(bytes, "payloads"))
  expect_lt(length(bytes), length(rws_serialize(pushed, "compact")) + 64)
  out <- rws_unserialize(bytes)
  expect_identical(out[[length(out)]], i)
  expect_false(same_object(out[[1L]], out[[length(out)]]))

  # A column key is the first 524,288 elements of a longer vector, and
  # would keep all of the copy for them once the other histories have let
  # go of it: such a key is a copy of its own.
  long <- sample.int(1000000000L, 524288L + 65536L, replace = TRUE)
  expect_identical(history_copies(list(long, calls_back()), "fast"), 4 * length(long))
  expect_identical(history_copies(list(long, calls_back()), "compact"), 4 * length(long) + 4 * 524288)
  whole <- long[1:524288]
  expect_identical(history_copies(list(whole, calls_back()), "compact"), 4 * 524288)
})

test_that("what R's serialization writes is a callback only where it can run R code", {
  scope_compression_test()
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  set.seed(726)
  x <- random_doubles(65536L)
  size <- 8 * 65536
  constant <- function(value) compiler::cmpfun(holds_constant(value))
  modes <- c("fast", "balanced", "compact")

  # as it is in a session that builds no package
  compiling <- compiler::compilePKGS(FALSE)
  on.exit(compiler::compilePKGS(compiling), add = TRUE)

  # It runs none for a builtin, nor for compiled code whose constants are
  # values, functions, or environments that it asks the writer about: most
  # of what a workspace has it write (#726).
  env <- new.env(parent = emptyenv())
  plain <- as.function(alist(NULL), envir = baseenv())
  quiet <- list(
    base::sum,
    compiler::cmpfun(as.function(c(alist(a = ), quote(a + 1)), envir = baseenv())),
    constant(c(1, 2, 3)),
    constant(compiler::cmpfun(as.function(c(alist(a = ), quote(a)), envir = baseenv()))),
    constant(plain),
    constant(env),
    constant(globalenv()),
    constant(asNamespace("stats")),
    1:10
  )
  for (mode in modes) {
    for (object in quiet)
      expect_identical(history_copies(list(x, object), mode), 0)
    v <- c(list(x), quiet, list(x[]))
    expect_serialized_as_written(v, mode)
    out <- rws_unserialize(rws_serialize(v, mode))
    # but for the function with 'env', which comes back as another
    expect_identical(out[-7L], v[-7L])
  }

  # It warns of a package's environment, and a calling handler runs then.
  named <- constant(as.environment("package:stats"))
  for (mode in modes) {
    copies <- NULL
    expect_warning(copies <- history_copies(list(x, named), mode), "'package:stats' may not be available")
    expect_identical(copies, size)
  }

  # It calls a function to tell whether an environment is a namespace.
  active <- new.env(parent = emptyenv())
  makeActiveBinding(".__NAMESPACE__.", as.function(alist(NULL), envir = baseenv()), active)
  expect_identical(history_copies(list(x, constant(active)), "fast"), size)

  # It asks that of the environment of a function, and of the one that a
  # promise is to be evaluated in.
  caller <- new.env(parent = baseenv())
  makeActiveBinding(".__NAMESPACE__.", as.function(alist(NULL), envir = baseenv()), caller)
  enclosed <- compiler::cmpfun(as.function(alist(NULL), envir = caller))
  expect_identical(history_copies(list(x, constant(enclosed)), "fast"), size)
  promised <- eval(quote((function(...) get("..."))(sqrt(2))), caller)
  expect_identical(typeof(promised), "...")
  expect_identical(history_copies(list(x, constant(list(promised))), "fast"), size)

  # and of the 'spec' of what '.__NAMESPACE__.' is
  info <- new.env(parent = emptyenv())
  makeActiveBinding("spec", as.function(alist(NULL), envir = baseenv()), info)
  described <- new.env(parent = emptyenv())
  assign(".__NAMESPACE__.", info, described)
  expect_identical(history_copies(list(x, constant(described)), "fast"), size)

  # An R that does not let a promise be looked into has R's serialization
  # write one all the same, as a callback.
  accessors <- c("PRCODE", "PRENV", "PRVALUE")
  unevaluated <- constant(without_environment("promise", quote(sqrt(2))))
  .Call(rws:::r_rws_hide_internals, accessors)
  on.exit(.Call(rws:::r_rws_restore_internals, accessors), add = TRUE)
  for (mode in c("none", modes))
    expect_true(is.raw(rws_serialize(unevaluated, mode)))
  expect_identical(history_copies(list(x, unevaluated), "fast"), size)
  expect_identical(suppressWarnings(history_copies(list(x, named), "fast")), size)
  .Call(rws:::r_rws_restore_internals, accessors)
  expect_identical(history_copies(list(x, unevaluated), "fast"), 0)

  # Whether it compiles a function that is not is asked as a write begins,
  # and R code can change the answer: after a callback any such function
  # is one.
  expect_identical(history_copies(list(constant(active), x, constant(plain)), "fast"), size)

  # It looks for an interrupt, which runs R's event handlers unless the
  # writer holds interrupts.
  flags <- c("R_interrupts_pending", "R_interrupts_suspended", "UserBreak")
  .Call(rws:::r_rws_hide_internals, flags)
  on.exit(.Call(rws:::r_rws_restore_internals, flags), add = TRUE)
  expect_identical(history_copies(list(x, base::sum), "fast"), size)
  .Call(rws:::r_rws_restore_internals, flags)

  # It compiles a function that is not, while a package that asks for
  # that is being built. A write leaves that as it finds it.
  compiler::compilePKGS(TRUE)
  for (mode in modes)
    expect_identical(history_copies(list(x, constant(plain)), mode), size)
  expect_true(compiler::compilePKGS(FALSE))
  expect_identical(history_copies(list(x, constant(plain)), "fast"), 0)
  expect_false(compiler::compilePKGS(FALSE))

  # It calls the methods of a package's ALTREP class. Last, as there may
  # be nothing to build that class with.
  expect_identical(history_copies(list(x, fresh_state(1:10)), "fast"), size)
  expect_identical(history_copies(list(x, constant(fresh_state(1:10))), "fast"), size)
})

test_that("the reader holds the last 256 payloads until the end of the read", {
  scope_compression_test("RWS_DEDUP_PAYLOADS")
  set.seed(742)
  x <- replicate(260L, runif(2048L), simplify = FALSE)
  x[[261L]] <- x[[260L]][]
  bytes <- rws_serialize(x, "fast")
  expect_true(has_feature(bytes, "payloads"))
  expect_identical(read_holds(bytes), 256)
  expect_identical(read_copies(bytes), 0)
  out <- rws_unserialize(bytes)
  expect_identical(out, x)
  expect_false(same_object(out[[260L]], out[[261L]]))
  if (getRversion() >= "4.0.0")
    expect_false(.Call(rws:::r_rws_maybe_shared, out[[260L]]))
})

test_that("the reader copies the keys of later vectors only once it gives what it read to other code", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  set.seed(441)
  x <- rnorm(65536L)
  y <- x * 1.8 + 32
  size <- 8 * 65536

  trigger <- structure(1L, class = "rws_read_handover")
  set_wrapper("rws_read_handover", unclass, function(value) structure(value, class = "rws_read_handover"))

  copies <- function(value) {
    bytes <- rws_serialize(value, "compact")
    expect_true(identical(rws_unserialize(bytes), value, num.eq = FALSE, single.NA = FALSE))
    read_copies(bytes)
  }

  # Each vector could be the key of a derived column, as 'x' is of 'y'.
  Sys.unsetenv("RWS_DERIVED")
  expect_true("column" %in% written_blocks(rws_serialize(list(x, y), "compact"))$filter)
  expect_identical(copies(list(x, y)), 0)

  # The R code that finds a namespace is given nothing that was read, and
  # neither is R's unserialization of a builtin.
  expect_identical(copies(list(x, asNamespace("stats"), base::sum, y)), 0)

  # An unwrap method is given what was read for it, and can leave that
  # where any R code that runs later finds it. From then on each key is a
  # copy, of a vector read before the method or after it.
  expect_identical(copies(list(x, y, trigger)), 2 * size)
  expect_identical(copies(list(x, trigger, y)), 2 * size)
  expect_identical(copies(list(trigger, x, y)), 2 * size)

  # A vector that an equal one could refer to as well is in two histories.
  # They share its copy if it was read before the method. One read after
  # it is copied for each.
  Sys.unsetenv("RWS_DEDUP_PAYLOADS")
  bytes <- rws_serialize(list(x, y, trigger, x[]), "compact")
  expect_true(has_feature(bytes, "payloads"))
  expect_true(has_feature(bytes, "derived"))
  expect_identical(copies(list(x, y, trigger, x[])), 2 * size)
  expect_identical(copies(list(x, trigger, y, x[])), 3 * size)
  Sys.setenv(RWS_DEDUP_PAYLOADS = "0")

  # The columns of a table are keys, and so are those of its subset,
  # which are read as rows of the table's, once one of them is the key
  # of a later vector: the fitted values are the response less the
  # residuals.
  Sys.unsetenv("RWS_ROW_MAPS")
  d <- data.frame(x = rnorm(40000L), y = round(50 * rnorm(40000L)))
  train <- d[d$x > -1, ]
  row.names(train) <- NULL
  fit <- lm.fit(cbind(1, train$x), train$y)
  model <- list(d, train, fit$residuals, fit$fitted.values)
  bytes <- rws_serialize(model, "compact")
  expect_true(has_row_map(bytes))
  expect_true(has_feature(bytes, "mapped_keys"))
  keys <- 8 * (2 * nrow(d) + 4 * nrow(train))
  expect_identical(copies(model), 0)
  expect_identical(copies(c(model, list(trigger))), keys)
  expect_identical(copies(c(list(trigger), model)), keys)

  # R's unserialization puts what it is handed in what it makes, and runs
  # no code on it: an environment among the constants of compiled code,
  # beside a sequence that the compiler made, and the numbers of strings
  # that R has yet to format, or their attributes.
  between <- function(value) read_copies(rws_serialize(list(x, value, y), "compact"))
  constant <- function(value) compiler::cmpfun(holds_constant(value))
  held <- new.env(parent = asNamespace("stats"))
  expect_identical(between(constant(held)), 0)
  body <- bquote(list(.(held), 1:3))
  expect_identical(between(compiler::cmpfun(as.function(list(body), envir = baseenv()))), 0)
  strings <- as.character(seq_len(1000L) + 0.5)
  expect_identical(between(strings), 0)
  attr(strings, "note") <- letters
  expect_identical(between(strings), 0)
  expect_true(is_altrep(strings))

  # R's unserialization gives the environment that this vector's state is
  # in to the method of the vector's ALTREP class.
  expect_identical(between(fresh_state(1:3)), 2 * size)

  # The same where compiled code holds the vector, alone or after one of a
  # class of R's own.
  expect_identical(between(constant(fresh_state(1:3))), 2 * size)
  expect_identical(between(constant(list(1:3, fresh_state(1:3)))), 2 * size)
})

test_that("all of a long integer vector and the first of it are one copy", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(c("RWS_CONTEXTS", "RWS_DERIVED"))
  # A context key is all of the 32 MiB, and the key of a derived column
  # their first 24 MiB.
  long <- rev(seq_len(8388608L))
  expect_identical(history_copies(list(long, calls_back()), "compact"), 4 * length(long))

  # A reader keeps the keys that its file can use: here a coded column
  # and a derived vector come first, which are less than 1 MiB.
  set.seed(769)
  a <- sample.int(64L, 16384L, replace = TRUE)
  d <- data.frame(a = a, b = sample.int(64L, 16384L, replace = TRUE), y = a %% 8L)
  x <- sample.int(1000000L, 4096L)
  trigger <- structure(1L, class = "rws_read_handover")
  set_wrapper("rws_read_handover", unclass, function(value) structure(value, class = "rws_read_handover"))
  value <- list(d, x, x %% 100L, long, trigger)
  bytes <- rws_serialize(value, "compact")
  expect_true(has_feature(bytes, "contexts"))
  expect_true(has_feature(bytes, "derived"))
  expect_identical(rws_unserialize(bytes), value)
  expect_gt(read_copies(bytes), 4 * length(long))
  expect_lt(read_copies(bytes), 4 * length(long) + 2^20)
})

test_that("the reader's column key of a whole integer vector shares the copy of its payload", {
  scope_compression_test(c("RWS_LINEAR", "RWS_DEDUP_PAYLOADS"))
  set.seed(760)
  trigger <- structure(1L, class = "rws_read_handover")
  set_wrapper("rws_read_handover", unclass, function(value) structure(value, class = "rws_read_handover"))

  copies <- function(value) {
    bytes <- rws_serialize(value, "compact")
    expect_true(has_feature(bytes, "payloads"))
    expect_true("column" %in% written_blocks(bytes)$filter)
    expect_identical(rws_unserialize(bytes), value)
    read_copies(bytes)
  }

  # Two vectors are each a payload and a column key: the second is coded
  # with the first. The third is read from the first's payload into a
  # vector of its own, which is a column key and no payload.
  key <- sample.int(50000L, 65536L, replace = TRUE)
  expect_identical(copies(list(key, -key, key[])), 0)
  expect_identical(copies(list(key, -key, key[], trigger)), 3 * 4 * 65536)

  # A key that is the first 524,288 elements of a longer vector is a copy
  # of its own, which is all that it keeps once the payload is gone.
  long <- sample.int(50000L, 524288L + 65536L, replace = TRUE)
  expect_identical(copies(list(long, -long, long[], trigger)), 2 * 4 * length(long) + 3 * 4 * 524288)
})

test_that("a method of a package's ALTREP class can change what the reader has made", {
  scope_compression_test("RWS_DEDUP_PAYLOADS")
  set.seed(741)
  state <- new.env(parent = emptyenv())
  state$value <- runif(2048L)
  before <- state$value[]

  # The first vector is changed, and is what the last one is read from.
  # The class can have the name of one of R's own, or the package of those.
  # It comes with the name of its package, or in compiled code that has the
  # name as a symbol of its own, with a reference to that.
  changing <- changing_state(state, name = "deferred_string")
  named <- compiler::cmpfun(holds_constant(list(as.name("rws tests"), changing)))
  for (value in list(changing_state(state), changing, named, changing_state(state, package = "base"))) {
    bytes <- rws_serialize(list(state, value, before), "fast")
    expect_true(has_feature(bytes, "payloads"))
    expect_lt(length(bytes), 1.5 * 8 * 2048)
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]]$value[100L], -1)
    expect_identical(out[[3L]], before)
  }
})

test_that("the reader finds a package's ALTREP class in each format of R's serialization", {
  value <- seq_len(2048L) * 0.5
  state <- new.env(parent = emptyenv())
  state$value <- value

  # Only its package tells this class from one of R's own.
  changing <- changing_state(state, name = "deferred_string")

  # What R writes of a vector, with the first object that it asks the
  # writer about by the name the writer gives it.
  embedded <- function(x, ...) serialize(x, NULL, version = 3L, refhook = function(object) "0", ...)

  # The stream with 'to' as what R wrote, in blocks that are stored, which
  # a history of payloads needs.
  stream <- rws_serialize(list(state, changing), "none")
  holding <- function(to) {
    from <- embedded(changing, xdr = FALSE)
    at <- grepRaw(from, stream, fixed = TRUE)
    header <- file_header(stream)
    body <- c(
      stream[seq_len(at - length(varints(length(from))) - 1L)],
      varints(length(to)),
      to,
      without_digest(stream)[-seq_len(at + length(from) - 1L)]
    )[-seq_along(header)]
    with_digest(c(set_features(header, "blocks", "payloads"), varints(length(body)), as.raw(0L), body))
  }

  size <- 8 * 2048
  for (to in list(embedded(changing, xdr = FALSE), embedded(changing), embedded(changing, ascii = TRUE))) {
    bytes <- holding(to)
    expect_identical(rws_unserialize(bytes)[[1L]]$value[100L], -1)
    expect_identical(read_copies(bytes), size)
  }

  # What R writes for a class of its own names it and the package 'base'.
  # A name that is not one of R's, or none, is taken for that of a package's
  # class.
  numbers <- as.character(1:3 + 0L)
  expect_true(is_altrep(numbers))
  written <- embedded(numbers, xdr = FALSE)
  expect_identical(read_copies(holding(written)), 0)
  expect_identical(rws_unserialize(holding(written))[[2L]], as.character(1:3))
  at <- grepRaw("base", written, fixed = TRUE)
  renamed <- written
  renamed[at + 3L] <- charToRaw("f")
  expect_identical(suppressWarnings(read_copies(holding(renamed))), size)

  # Nor is one that R does not mark as ASCII, which it reads in the encoding
  # that the stream names: 'base' is 'bas' in CP1258 to some iconv().
  unmarked <- written
  unmarked[at - 6L] <- as.raw(0x00)
  expect_identical(read_copies(holding(unmarked)), size)
  unmarked <- written
  unmarked[grepRaw("deferred_string", written, fixed = TRUE) - 6L] <- as.raw(0x00)
  expect_identical(read_copies(holding(unmarked)), size)

  # The names that the writer takes for those of R's own classes. R makes an
  # empty vector of a class that it does not find.
  item <- function(x) serialize(x, NULL, version = 2L, xdr = FALSE)[-seq_len(14L)]
  named <- function(class) {
    from <- item(as.name("deferred_string"))
    at <- grepRaw(from, written, fixed = TRUE)
    to <- c(written[seq_len(at - 1L)], item(as.name(class)), written[-seq_len(at + length(from) - 1L)])
    suppressWarnings(read_copies(holding(to)))
  }
  for (class in c("deferred_string", "compact_new", "compact_", "wrap_new", "wrap_"))
    expect_identical(named(class), 0)
  for (class in c("mmap_new", "deferred_strings", "deferred_strin", "deferred_strinf", "compact", "wrap", "w", "a_wrap_"))
    expect_identical(named(class), size)

  # A file can have R read the name 'base' where it is not the package of
  # the class: as the tag of the cell that has the package, which R reads
  # before the package, or in an attribute of the string that names the
  # class, which R reads and drops. R itself writes neither.
  written <- embedded(changing, xdr = FALSE)
  at <- grepRaw("deferred_string", written, fixed = TRUE)
  end <- at + nchar("deferred_string")
  tagged <- append(written, item(as.name("base")), end + 3L)
  tagged[end + 1L] <- as.raw(0x04)
  annotated <- append(written, item(pairlist(as.name("base"))), end - 1L)
  annotated[at - 7L] <- as.raw(0x02)
  for (to in list(tagged, annotated)) {
    bytes <- holding(to)
    expect_identical(rws_unserialize(bytes)[[1L]]$value[100L], -1)
    expect_identical(read_copies(bytes), size)
  }
})

test_that("the reader holds a vector for as long as a key points into it", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv("RWS_DERIVED")
  set.seed(441)
  x <- rnorm(65536L)
  y <- x * 1.8 + 32
  trigger <- structure(1L, class = "rws_read_handover")
  set_wrapper("rws_read_handover", unclass, function(value) structure(value, class = "rws_read_handover"))

  holds <- function(value) read_holds(rws_serialize(value, "compact"))
  expect_identical(holds(list(x, y)), 2)

  # A key that leaves the history lets go of its vector: without row
  # maps the history has 16 keys.
  others <- replicate(20L, rnorm(65536L), simplify = FALSE)
  expect_identical(holds(c(list(x, y), others)), 16)

  # So does one that is copied.
  expect_identical(holds(list(x, y, trigger)), 0)
  expect_identical(holds(list(x, trigger, y)), 0)

  # The numeric sources and mapped columns each have 32 places.
  # The derived history holds up to 16 literals independently.
  Sys.unsetenv("RWS_ROW_MAPS")
  d <- data.frame(x = rnorm(40000L), y = round(50 * rnorm(40000L)))
  train <- d[d$x > -1, ]
  row.names(train) <- NULL
  fit <- lm.fit(cbind(1, train$x), train$y)
  model <- list(d, train, fit$residuals, fit$fitted.values)
  expect_identical(holds(model), 4 + 2 + 4)
  more <- replicate(20L, rnorm(65536L), simplify = FALSE)
  expect_identical(holds(c(model, others, more)), 32 + 2 + 16)

  # Every place is taken once both histories are full. The columns of a
  # second subset then take the places of the first one's.
  wide <- as.data.frame(matrix(rnorm(32L * 8192L), ncol = 32L))
  wide$V32 <- round(50 * rnorm(8192L))
  first <- wide[wide$V1 > -1, ]
  row.names(first) <- NULL
  second <- wide[wide$V2 > -1, ]
  row.names(second) <- NULL
  fit <- lm.fit(cbind(1, second$V1), second$V32)
  bytes <- rws_serialize(list(wide, first, second, fit$residuals, fit$fitted.values), "compact")
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_identical(read_holds(bytes), 64 + 16)

  # The prediction history has places of its own, for 20 keys. The values
  # are predicted from the integers before them, whose key is converted
  # and needs no vector.
  key <- sample.int(10L, 8192L, TRUE)
  values <- runif(10L)[key]
  columns <- list(wide, first, second, fit$residuals, fit$fitted.values, key, values)
  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(columns, "compact")
  Sys.setenv(RWS_PREDICT = 0)
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(has_feature(bytes, "predict"))
  expect_identical(read_holds(bytes), 83 + 16)
  expect_true(identical(rws_unserialize(bytes), columns, num.eq = FALSE, single.NA = FALSE))

  # and so do the 128 character vectors that a map can select from
  words <- replicate(128L, sample(c(letters, state.name), 2048L, TRUE), simplify = FALSE)
  named <- data.frame(a = rnorm(2048L), b = rnorm(2048L), stringsAsFactors = FALSE)
  named[paste0("w", 1:128)] <- words
  picked <- named[-7L, ]
  row.names(picked) <- NULL
  columns <- c(list(named, picked), columns)
  Sys.unsetenv("RWS_STRING_ROW_MAPS")
  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(columns, "compact")
  Sys.setenv(RWS_PREDICT = 0, RWS_STRING_ROW_MAPS = 0)
  expect_true(has_feature(bytes, "string_rows"))
  expect_identical(read_holds(bytes), 83 + 16 + 128)
  expect_true(identical(rws_unserialize(bytes), columns, num.eq = FALSE, single.NA = FALSE))

  # At the end it lets go of them all, so that a vector is given back
  # with the one reference that the result has to it.
  bytes <- rws_serialize(list(x + 0, x * 1.8 + 32), "compact")
  expect_identical(read_holds(bytes), 2)
  if (getRversion() >= "4.0.0") {
    out <- rws_unserialize(bytes)
    expect_false(.Call(rws:::r_rws_maybe_shared, out[[1L]]))
    expect_false(.Call(rws:::r_rws_maybe_shared, out[[2L]]))
  }
})

test_that("payload cache wrap preserves borrowed literals", {
  set.seed(244)
  # Only the first vector fills a block that can be borrowed. Its slot
  # wraps before the output is assembled.
  vectors <- lapply(c(2^18, rep(2^14, 256)), random_raw)
  scope_envvars(RWS_DEDUP_PAYLOADS = "1")

  for (mode in c("compact", "balanced")) {
    expect_identical(borrowed_size(vectors, mode), 2^18)
    out <- rws_unserialize(rws_serialize(vectors, mode))
    expect_identical(out, vectors)
  }
})

test_that("looking at a class leaves an unshared class vector alone", {
  scope_compression_test()
  # A round trip gives the class vector a single owner. Row maps look for
  # the class of a data frame, and nothing else does without wrappers.
  x <- roundtrip(structure(list(1L, 2L), class = c("ordinary", "other")))
  plain <- rws_serialize(x, wrap = FALSE)
  Sys.unsetenv("RWS_ROW_MAPS")
  expect_identical(rws_serialize(x, wrap = FALSE), plain)
  Sys.setenv(RWS_ROW_MAPS = "0")
  expect_identical(rws_serialize(x, wrap = FALSE), plain)
})

test_that("the contents of a data.table supply and consume payload references", {
  scope_compression_test(on = "RWS_DEDUP_PAYLOADS")
  set.seed(243)
  x <- random_raw(16384)
  y <- random_raw(16384)
  z <- random_raw(16384)
  # Include a subclass, a list column, an attribute and a real alias.
  table <- structure(
    list(a = x[], b = x[], c = list(y, y[])),
    class = c("subclass", "data.table"),
    note = y[]
  )
  v <- list(x, table, table$a, y[])
  for (mode in c("fast", "balanced", "compact")) {
    bytes <- rws_serialize(v, mode)
    expect_true(has_feature(bytes, "payloads"))
    # 'x' and 'y' once each
    expect_lt(length(bytes), 2 * 16384 + 1024)
    out <- rws_unserialize(bytes)
    expect_identical(out, v)
    expect_serialized_as_written(v, mode)
    expect_true(same_object(out[[2]]$a, out[[3]]))
    expect_false(same_object(out[[2]]$a, out[[2]]$b))
    expect_false(same_object(out[[2]]$c[[1]], out[[2]]$c[[2]]))

    # Fill the history, then replace slot zero with a table column: the
    # earlier candidate is gone, and the column is one.
    history <- lapply(1:256, function(i) random_raw(16384))
    column <- structure(list(a = z[]), class = "data.table")
    wrapped <- c(history, list(column, history[[1]][]))
    bytes <- rws_serialize(wrapped, mode)
    expect_false(has_feature(bytes, "payloads"))
    expect_identical(rws_unserialize(bytes), wrapped)
    wrapped <- c(history, list(column, z[]))
    bytes <- rws_serialize(wrapped, mode)
    expect_true(has_feature(bytes, "payloads"))
    expect_identical(rws_unserialize(bytes), wrapped)
  }

  # A wrapper's representation is still part of the table.
  set_wrapper("subclass", function(x) list(x$a, x$b), identity)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(table, mode)
    expect_true(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(out, list(x, x))
    expect_false(same_object(out[[1]], out[[2]]))
  }
})

test_that("deferred strings share their numbers and keep R's formatting state", {
  old <- options(scipen = 99, OutDec = ",")
  on.exit(options(old))
  set.seed(208)
  for (v in list(sample.int(10000L, 5e4, TRUE), round(runif(5e4) * 1000, 2))) {
    options(scipen = 99, OutDec = ",")
    v[1:2] <- NA
    if (is.double(v))
      v[2:4] <- c(1e-9, Inf, NaN)

    x <- as.character(v)
    skip_if_not(is_altrep(x))
    expect_lt(length(rws_serialize(x, "compact")), length(rws_serialize(v, "compact")) + 1024)
    attr(x, "note") <- "deferred"
    options(scipen = 0, OutDec = ".")
    ref <- unserialize(serialize(x, NULL))
    expect_identical(x[[2]], ref[[2]])

    for (mode in c("balanced", "compact")) {
      size <- length(rws_serialize(v, mode))
      expect_lt(length(rws_serialize(x, mode)), size + 1024)
      for (items in list(list(x = x, v = v), list(v = v, x = x))) {
        bytes <- rws_serialize(items, mode)
        expect_lt(length(bytes), size + 1024)
        out <- rws_unserialize(bytes)
        expect_true(is_altrep(out$x))
        # Older R may wrap the deferred string to hold the attribute.
        state <- altrep_data1(out$x)
        if (is.character(state))
          state <- altrep_data1(state)
        numbers <- car(state)
        expect_true(same_object(numbers, out$v))
        expect_serialized_alike(out$x, ref)
        expect_identical(out$v, v)
        expect_identical(out$x, ref)
      }
    }

    # Replacing an element discards the deferred state.
    x[[1]] <- "changed"
    expect_kept(x)
  }
})

test_that("expanding deferred strings in a callback leaves their borrowed numbers alive", {
  set.seed(208)
  x <- as.character(random_integers(2048L))
  skip_if_not(is_altrep(x))
  ref <- serialize(x, NULL)
  expect_identical(borrowed_size(x, TRUE), 8192)

  set_wrapper("rws_expand", function(value) {
    force_strings(x)
    gc()
    integer(2048L)
  }, identity)

  bytes <- rws_serialize(list(x, structure(1, class = "rws_expand")))
  expect_null(altrep_data1(x))
  expect_serialized_alike(rws_unserialize(bytes)[[1]], unserialize(ref))
})
