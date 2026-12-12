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

  # as R does from R 4.1.1, which writes such a wrapper as the vector it
  # stands for. Before that R writes the wrapper, and with it the names.
  bytes <- rws_serialize(y)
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
  # but the list refers to, and whose attributes lead to the wrapper
  # around the list.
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

  # The list is not all there when the wrapper is read, which is around
  # it all the same where R has wrappers for lists. That is checked first:
  # looking at the elements of a wrapper can make it copy them.
  out <- roundtrip(l)
  inner <- out[[1]]$w
  if (is_altrep(w))
    expect_true(same_object(altrep_data1(inner), out))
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

test_that("a wrapper with one reference shares its elements with the list inside it", {
  # Nothing says that the two share their elements but the list inside
  # the wrapper, which has a second reference: the elements have one each,
  # and so has the wrapper.

  # the wrapper outside, and the list reached from one of its elements
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 50L) e else runif(10))
  w <- l
  attr(w, "note") <- "a"
  e$l <- l
  rm(l)
  top <- list(w)
  rm(w)

  bytes <- rws_serialize(top)
  out <- rws_unserialize(bytes)[[1]]
  inner <- out[[50]]$l
  for (i in c(1:49, 51:100))
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_identical(attributes(out), list(note = "a"))
  expect_identical(inner[-50], e$l[-50])
  expect_lt(length(bytes), 2 * 99 * 80)

  # the list outside, and the wrapper reached from one of its elements
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 50L) e else runif(10))
  w <- l
  attr(w, "note") <- "a"
  e$w <- w
  rm(w)

  bytes <- rws_serialize(l)
  out <- rws_unserialize(bytes)
  inner <- out[[50]]$w
  for (i in c(1:49, 51:100))
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_identical(attributes(inner), list(note = "a"))
  expect_identical(out[-50], l[-50])
  expect_lt(length(bytes), 2 * 99 * 80)
})

test_that("a list that an attribute of its wrapper leads to shares its elements", {
  l <- lapply(1:100, function(i) runif(10))
  w <- l
  attr(w, "original") <- l
  skip_if_not(is_altrep(w) && same_object(altrep_data1(w), l))

  bytes <- rws_serialize(w)
  out <- rws_unserialize(bytes)
  inner <- attr(out, "original")

  # sharing the data would make the attribute a wrapper around the list
  # that has it, and .Internal(inspect()) would not return from the loop
  looped <- is_altrep(inner) && same_object(altrep_data1(inner), out)
  expect_false(looped)
  if (!looped)
    expect_lt(length(utils::capture.output(.Internal(inspect(out)))), 50)

  for (i in 1:100)
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_null(attributes(inner))
  expect_identical(inner, l)
  expect_identical(unclass(out)[1:100], l)

  # and each element is written once
  expect_lt(length(bytes), 2 * 100 * 80)

  # the same for a second wrapper around the list
  w2 <- l
  attr(w2, "note") <- "b"
  w1 <- l
  attr(w1, "other") <- w2
  skip_if_not(same_object(altrep_data1(w1), l) && same_object(altrep_data1(w2), l))

  bytes <- rws_serialize(w1)
  out <- rws_unserialize(bytes)
  inner <- attr(out, "other")
  expect_false(is_altrep(inner) && same_object(altrep_data1(inner), out))
  for (i in 1:100)
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_identical(attributes(inner), list(note = "b"))
  expect_lt(length(bytes), 2 * 100 * 80)
})

test_that("a list reached from an element and an attribute of its wrapper makes no loop", {
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 50L) e else runif(10))
  e$l <- l
  w <- l
  attr(w, "original") <- l
  rm(l)
  skip_if_not(is_altrep(w) && same_object(altrep_data1(w), e$l))

  bytes <- rws_serialize(w)
  out <- rws_unserialize(bytes)
  inner <- attr(out, "original")

  # The element leads to the list first, and the attribute to the same
  # list. As a wrapper around what was read, it would be a wrapper around
  # the list that it is an attribute of.
  looped <- is_altrep(inner) && same_object(altrep_data1(inner), out)
  expect_false(looped)
  if (!looped)
    expect_lt(length(utils::capture.output(.Internal(inspect(out)))), 50)

  expect_true(same_object(out[[50]]$l, inner))
  for (i in 1:100)
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_null(attributes(inner))
  expect_identical(inner[-50], e$l[-50])
  expect_identical(unclass(out)[c(1:49, 51:100)], e$l[-50])
  expect_lt(length(bytes), 2 * 99 * 80)
})

test_that("wrappers around a list under an attribute of another share one copy", {
  l <- lapply(1:100, function(i) runif(10))
  others <- lapply(c("b", "c", "d"), function(note) {
    w <- l
    attr(w, "note") <- note
    w
  })
  w1 <- l
  attr(w1, "others") <- others
  skip_if_not(is_altrep(w1) && same_object(altrep_data1(w1), l))
  for (w in others)
    skip_if_not(is_altrep(w) && same_object(altrep_data1(w), l))

  bytes <- rws_serialize(w1)
  out <- rws_unserialize(bytes)
  inner <- attr(out, "others")

  # the first is a copy, which makes no loop with the list that has it as
  # an attribute, and the others are wrappers around the first
  expect_false(is_altrep(inner[[1]]) && same_object(altrep_data1(inner[[1]]), out))
  expect_true(same_object(altrep_data1(inner[[2]]), inner[[1]]))
  expect_true(same_object(altrep_data1(inner[[3]]), inner[[1]]))

  for (w in inner) {
    expect_true(same_object(w[[1]], out[[1]]))
    expect_true(same_object(w[[100]], out[[100]]))
  }
  expect_identical(lapply(inner, attributes), list(list(note = "b"), list(note = "c"), list(note = "d")))
  expect_identical(lapply(inner, unclass), lapply(others, unclass))
  expect_lt(length(bytes), 2 * 100 * 80)
})

test_that("two wrappers around a list, one inside the other, share their elements", {
  e <- new.env(parent = emptyenv())
  l <- lapply(1:100, function(i) if (i == 50L) e else runif(10))
  w1 <- l
  attr(w1, "note") <- "a"
  w2 <- l
  attr(w2, "note") <- "b"
  e$w2 <- w2
  rm(w2)
  skip_if_not(is_altrep(w1) && same_object(altrep_data1(w1), l) && same_object(altrep_data1(e$w2), l))

  bytes <- rws_serialize(w1)
  out <- rws_unserialize(bytes)
  inner <- out[[50]]$w2

  # a list of its own, as is the list itself when it is reached there: an
  # attribute of the first wrapper could lead to it yet
  expect_false(is_altrep(inner) && same_object(altrep_data1(inner), out))
  for (i in c(1:49, 51:100))
    expect_true(same_object(inner[[i]], out[[i]]))
  expect_identical(attributes(out), list(note = "a"))
  expect_identical(attributes(inner), list(note = "b"))
  expect_identical(unclass(inner)[-50], l[-50])
  expect_lt(length(bytes), 2 * 99 * 80)
})

test_that("the elements of a list with two references are given no ids", {
  # Without counts of references, everything may be shared.
  skip_if(getRversion() < "4.0.0")

  # as a function gets it: with the reference of the variable and its own
  l <- list(c(1L, 2L), c(3, 4))
  bytes <- rws_serialize(l)

  expect_identical(bytes[-seq_along(file_header(bytes))], c(
    as.raw(c(0x91, 0x02)),                                   # shared list of 2
    as.raw(c(0x0c, 0x02)), writeBin(1:2, raw(), endian = "little"),
    as.raw(c(0x0d, 0x02)), writeBin(c(3, 4), raw(), endian = "little"),
    as.raw(0x1f)
  ))
})

test_that("a list is shared before it is all read, with any version of R", {
  # What a writer makes of these needs wrappers for lists, which R has had
  # since R 4.4. A reader without them copies the list, and has to give
  # the copy the elements that were still to come.
  header <- c(
    as.raw(c(0x89, 0x52, 0x57, 0x53, 0x0d, 0x0a, 0x1a, 0x0a)), # magic
    as.raw(c(0x4f, 0x01, 0x00, 0x00, 0x00)),                   # an object, format 1
    as.raw(c(0x02, 0x05)), charToRaw("UTF-8")                  # strings are in UTF-8
  )
  real <- function(x) {
    c(as.raw(c(0x0d, 0x01)), writeBin(x, raw(), endian = "little"))
  }
  end <- as.raw(0x1f)

  # an environment in the empty one, new, with no flags and one binding of a value
  env <- as.raw(c(0x95, 0x05, 0x00, 0x00, 0x01, 0x00))
  note <- c(
    as.raw(c(0x89, 0x22)), charToRaw("note"),
    as.raw(c(0x10, 0x01, 0x0a)), charToRaw("a"), # a character vector of 1
    as.raw(0x00)                                 # no more attributes
  )

  # With and without the S4 bit, which a vector can only be given while
  # nothing but the reader's own list of what it is reading refers to it.
  for (s4 in c(0x00, 0x40)) {
    # list(1, e, 3), where e$w is a wrapper around the list
    bytes <- c(
      header,
      as.raw(c(0x91, 0x03)),                     # shared list of 3: object 0
      real(1),
      env, as.raw(c(0x89, 0x0a)), charToRaw("w"),
      as.raw(c(0x3b + s4, 0x00)), note,          # the data of object 0, and attributes
      real(3),
      end
    )

    out <- rws_unserialize(bytes)
    inner <- out[[2]]$w
    if (is_altrep(inner))
      expect_true(same_object(altrep_data1(inner), out))
    expect_identical(length(inner), 3L)
    expect_true(same_object(inner[[1]], out[[1]]))
    expect_true(same_object(inner[[2]], out[[2]]))
    expect_true(same_object(inner[[3]], out[[3]]))
    expect_identical(attributes(inner), list(note = "a"))
    expect_identical(isS4(inner), s4 != 0)
    expect_identical(out[c(1, 3)], list(1, 3))
    expect_null(attributes(out))

    # changed before anything looks at the elements, because looking is
    # enough for R 3.6 to treat a value as shared from then on
    out <- rws_unserialize(bytes)
    out[[1]][1] <- 0
    out[[3]][1] <- 0
    expect_identical(out[[2]]$w[[1]], 1)
    expect_identical(out[[2]]$w[[3]], 3)

    # list(1, e, 3), where e$l is a copy of the list, and has an attribute
    # that leads to a wrapper around that copy: a copy of a copy where R
    # has no wrappers for lists, made before either has the last element
    bytes <- c(
      header,
      as.raw(c(0x91, 0x03)),                     # shared list of 3: object 0
      real(1),
      env, as.raw(c(0x89, 0x0a)), charToRaw("l"),
      as.raw(c(0xbd + s4, 0x00)),                # a shared copy of the data of object 0: object 3
      as.raw(c(0x89, 0x1a)), charToRaw("env"),
      env, as.raw(c(0x89, 0x0a)), charToRaw("w"),
      as.raw(c(0x3b, 0x03)), note,               # the data of object 3, and attributes
      as.raw(0x00),
      real(3),
      end
    )

    out <- rws_unserialize(bytes)
    copy <- out[[2]]$l
    inner <- attr(copy, "env")$w
    expect_false(is_altrep(copy))
    if (is_altrep(inner))
      expect_true(same_object(altrep_data1(inner), copy))
    for (x in list(copy, inner)) {
      expect_identical(length(x), 3L)
      expect_true(same_object(x[[1]], out[[1]]))
      expect_true(same_object(x[[2]], out[[2]]))
      expect_true(same_object(x[[3]], out[[3]]))
    }
    expect_identical(names(attributes(copy)), "env")
    expect_identical(isS4(copy), s4 != 0)
    expect_identical(attributes(inner), list(note = "a"))
    expect_identical(out[c(1, 3)], list(1, 3))

    out <- rws_unserialize(bytes)
    out[[1]][1] <- 0
    out[[3]][1] <- 0
    copy <- out[[2]]$l
    expect_identical(list(copy[[1]], copy[[3]]), list(1, 3))
    expect_identical(attr(copy, "env")$w[[1]], 1)
    expect_identical(attr(copy, "env")$w[[3]], 3)
  }

  # list(1, e, list(5), 3), where e$a is a wrapper around the list, and e$b
  # is list(2, <a copy of the list>): one vector that waits is made inside
  # a list that is done before the outer one, and a list is read while
  # both wait
  bytes <- c(
    header,
    as.raw(c(0x91, 0x04)),                       # shared list of 4: object 0
    real(1),
    as.raw(c(0x95, 0x05, 0x00, 0x00, 0x02)),     # an environment as above, with two bindings
    as.raw(c(0x00, 0x89, 0x0a)), charToRaw("a"),
    as.raw(c(0x3b, 0x00)), note,                 # the data of object 0, and attributes
    as.raw(c(0x00, 0x89, 0x0a)), charToRaw("b"),
    as.raw(c(0x11, 0x02)), real(2),              # a list of 2
    as.raw(c(0x1d, 0x00)),                       # a copy of the data of object 0
    as.raw(c(0x11, 0x01)), real(5),              # a list of 1
    real(3),
    end
  )

  out <- rws_unserialize(bytes)
  inner <- out[[2]]$a
  copy <- out[[2]]$b[[2]]
  if (is_altrep(inner))
    expect_true(same_object(altrep_data1(inner), out))
  expect_false(is_altrep(copy))
  for (x in list(inner, copy)) {
    expect_identical(length(x), 4L)
    for (i in 1:4)
      expect_true(same_object(x[[i]], out[[i]]))
  }
  expect_identical(out[c(1, 3, 4)], list(1, list(5), 3))
  expect_identical(out[[2]]$b[[1]], 2)

  # structure(list(1, 3), original = <the list without the attribute>)
  bytes <- c(
    header,
    as.raw(c(0xb1, 0x02)),                       # shared list of 2 with attributes: object 0
    real(1),
    real(3),
    as.raw(c(0x89, 0x42)), charToRaw("original"),
    as.raw(c(0x1d, 0x00)),                       # a copy of the data of object 0
    as.raw(0x00),
    end
  )

  out <- rws_unserialize(bytes)
  inner <- attr(out, "original")
  expect_false(is_altrep(inner))
  expect_true(same_object(inner[[1]], out[[1]]))
  expect_true(same_object(inner[[2]], out[[2]]))
  expect_identical(inner, list(1, 3))
  expect_identical(names(attributes(out)), "original")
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

    out <- rws_unserialize(.Call(rws:::r_rws_serialize, e$s[[1]], FALSE))
    expect_true(same_object(out[[1]]$s[[1]], out))
    expect_identical(ls(out[[1]]), ls(e))
  }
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

test_that("sharing is read back from what other versions of R write", {
  # list(c(9, 9), v, v), where v is c(1, 2, 3), as two writers put it. From
  # R 4.0 on the first vector has one owner and is not a shared item, so 'v'
  # is object 1. R 3.6 cannot tell, makes it one, and 'v' is object 2.
  header <- c(
    as.raw(c(0x89, 0x52, 0x57, 0x53, 0x0d, 0x0a, 0x1a, 0x0a)), # magic
    as.raw(c(0x4f, 0x01, 0x00, 0x00, 0x00)),                   # an object, format 1
    as.raw(c(0x02, 0x05)), charToRaw("UTF-8"),                 # strings are in UTF-8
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
    c(header, as.raw(c(0x0d, 0x02)), first, v, as.raw(c(0x01, 0x01)), end),
    c(header, as.raw(c(0x8d, 0x02)), first, v, as.raw(c(0x01, 0x02)), end)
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
