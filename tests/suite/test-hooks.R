# The hooks that a program gives the C API: see "Hooks" in inst/include/rws.h.
# The R functions have none, so these go through routines of the package's.
write_hooked <- function(x, refhook = NULL, compress = "none", file = NULL, stop = 0L) {
  .Call(rws:::r_rws_write_hooked, x, file, compress, refhook, stop)
}

read_hooked <- function(input, refhook, envir = NULL) {
  .Call(rws:::r_rws_read_hooked, input, envir, refhook)
}

modes <- c("none", "fast", "balanced", "compact")

# A pair of hooks that name each object they are asked about by its place in
# 'objects', unless 'accept' returns FALSE for it.
naming <- function(accept = function(x) TRUE) {
  self <- new.env()
  self$objects <- list()
  self$asked <- list()
  self$found <- character()
  self$write <- function(x) {
    self$asked[[length(self$asked) + 1L]] <- x
    if (!accept(x))
      return(NULL)
    self$objects[[length(self$objects) + 1L]] <- x
    c("object", length(self$objects))
  }
  self$read <- function(name) {
    self$found <- c(self$found, name[[2L]])
    self$objects[[as.integer(name[[2L]])]]
  }
  self
}

test_that("a named object is replaced by its name wherever it is", {
  e <- new.env()
  e$contents <- "not in the bytes"
  ptr <- new_extptr(NULL, NULL)
  ref <- new_weakref(e, NULL)
  fn <- as.function(alist(contents), envir = e)
  child <- new.env(parent = e)
  delayedAssign("lazy", contents, eval.env = e, assign.env = child)
  x <- list(e, fn, ptr, structure(1, env = e), ref, child, ptr, y ~ x)
  environment(x[[8L]]) <- e

  for (compress in modes) {
    hooks <- naming(function(x) !identical(x, child))
    bytes <- write_hooked(x, hooks$write, compress)[[1L]]
    expect_true(has_feature(bytes, "named"))
    expect_identical(hooks$asked, list(e, ptr, ref, child))
    expect_identical(length(grepRaw("not in the bytes", bytes, fixed = TRUE)), 0L)

    out <- read_hooked(bytes, hooks$read)
    expect_identical(hooks$found, c("1", "2", "3"))
    expect_identical(out[[1L]], e)
    expect_identical(environment(out[[2L]]), e)
    expect_identical(out[[3L]], ptr)
    expect_identical(attr(out[[4L]], "env"), e)
    expect_true(same_object(out[[5L]], ref))
    expect_false(identical(out[[6L]], child))
    expect_identical(parent.env(out[[6L]]), e)
    expect_identical(out[[6L]]$lazy, "not in the bytes")
    expect_identical(out[[7L]], ptr)
    expect_identical(environment(out[[8L]]), e)
  }
})

test_that("a hook that names nothing changes nothing", {
  e <- new.env(parent = globalenv())
  e$self <- e
  e$child <- new.env(parent = e)
  e$child$fn <- as.function(alist(self), envir = e$child)
  x <- list(e$child, e, new_extptr(e, NULL), runif(1000))
  for (compress in modes) {
    hooks <- naming(function(x) FALSE)
    bytes <- write_hooked(x, hooks$write, compress)[[1L]]
    expect_false(has_feature(bytes, "named"))
    expect_identical(bytes, rws_serialize(x, compress))
    # once each, though the child is reached again before its parent has an id
    expect_identical(length(hooks$asked), 3L)
    expect_identical(read_hooked(bytes, hooks$read)[[4L]], x[[4L]])
    expect_identical(hooks$found, character())
  }
})

test_that("the hook is not asked about environments that are written symbolically", {
  x <- list(
    globalenv(), baseenv(), emptyenv(), asNamespace("stats"), as.environment("package:stats"),
    .BaseNamespaceEnv, stats::median
  )
  hooks <- naming()
  bytes <- write_hooked(x, hooks$write)[[1L]]
  expect_identical(hooks$asked, list())
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a workspace can refer to named objects, but not to itself", {
  file <- tempfile()
  on.exit(unlink(file))
  outside <- new.env()
  ws <- new.env()
  ws$self <- ws
  ws$fn <- as.function(alist(NULL), envir = outside)
  ws$n <- 1

  for (compress in modes) {
    hooks <- naming()
    .Call(rws:::r_rws_save_hooked, ws, file, compress, hooks$write)
    expect_identical(hooks$asked, list(outside))

    into <- new.env()
    expect_identical(read_hooked(file, hooks$read, into), c("fn", "n", "self"))
    expect_identical(into$self, into)
    expect_identical(environment(into$fn), outside)

    # nothing is assigned where the hook fails, or where there is none
    into <- new.env()
    expect_error(read_hooked(file, function(name) stop("no such object"), into), "no such object")
    expect_error(rws_load(file, into), "only a reference hook can find")
    expect_identical(ls(into, all.names = TRUE), character())
  }
})

test_that("objects that R serializes itself refer to named objects", {
  e <- new.env()
  x <- as.character(seq_len(10L))
  attr(x, "env") <- e
  skip_if_not(is_altrep(x))
  code <- compiler::compile(call("identity", e))
  for (compress in modes) {
    hooks <- naming()
    bytes <- write_hooked(list(x, code), hooks$write, compress)[[1L]]
    out <- read_hooked(bytes, hooks$read)
    expect_identical(hooks$asked, list(e))
    expect_identical(attr(out[[1L]], "env"), e)
    expect_identical(eval(out[[2L]]), e)
  }
})

test_that("the hook comes before a wrapper, which has what it does not name", {
  set_wrapper("rws_hooked", function(x) x$value, function(value) list2env(list(value = value)))
  wrapped <- structure(list2env(list(value = 7)), class = "rws_hooked")
  x <- list(wrapped, wrapped)

  hooks <- naming()
  bytes <- write_hooked(x, hooks$write)[[1L]]
  expect_false(has_feature(bytes, "custom"))
  expect_identical(read_hooked(bytes, hooks$read), x)

  hooks <- naming(function(x) FALSE)
  bytes <- write_hooked(x, hooks$write)[[1L]]
  expect_true(has_feature(bytes, "custom"))
  expect_identical(length(hooks$asked), 1L)
  out <- read_hooked(bytes, hooks$read)
  expect_identical(out[[1L]]$value, 7)
  expect_identical(out[[1L]], out[[2L]])
})

test_that("a hook can put any object in the place of one, except where R needs an environment", {
  e <- new.env()
  bytes <- write_hooked(list(e, e), function(x) "data")[[1L]]
  value <- data.frame(x = c(1, 2))
  out <- read_hooked(bytes, function(name) value)
  expect_identical(out, list(value, value))
  expect_true(same_object(out[[1L]], out[[2L]]))
  expect_identical(read_hooked(bytes, function(name) NULL), list(NULL, NULL))

  bytes <- write_hooked(as.function(alist(NULL), envir = e), function(x) "data")[[1L]]
  expect_error(read_hooked(bytes, function(name) value), "type 'list' where R needs an environment")
})

test_that("a hook can read and write other objects, and collect garbage", {
  # a chain of environments, each in a stream of its own
  inner <- list2env(list(value = 1:3))
  outer <- list2env(list(inner = inner, value = runif(100)))
  streams <- list()
  save_env <- function(env) {
    name <- if (identical(env, inner)) "inner" else "outer"
    if (is.null(streams[[name]])) {
      streams[[name]] <<- raw()
      streams[[name]] <<- write_hooked(mget(ls(env), env), save_env, "balanced")[[1L]]
    }
    gc()
    name
  }
  load_env <- function(name) {
    gc()
    list2env(read_hooked(streams[[name]], load_env), new.env())
  }

  x <- list(runif(5000), outer, letters, as.numeric(1:5000))
  for (compress in modes) {
    streams <- list()
    bytes <- write_hooked(x, save_env, compress)[[1L]]
    expect_identical(sort(names(streams)), c("inner", "outer"))
    out <- read_hooked(bytes, load_env)
    expect_identical(out[-2L], x[-2L])
    expect_identical(out[[2L]]$value, outer$value)
    expect_identical(out[[2L]]$inner$value, 1:3)
  }
})

test_that("a hook can drop what was written before it was asked", {
  named <- new.env()
  for (compress in modes) {
    # Without a hash table, the bindings are written in the order they are
    # made in. The writer borrows the data of the first for the result, or
    # to compare the last with.
    x <- new.env(hash = FALSE, parent = globalenv())
    x$a <- as.numeric(sample.int(1e5L))
    x$b <- named
    x$c <- x$a + 0
    before <- x$c + 0

    junk <- NULL
    hook <- function(env) {
      if (!identical(env, named))
        return(NULL)
      rm("a", envir = x)
      gc()
      # what takes the memory of the vector that is gone
      junk <<- lapply(1:20, function(i) rep(-1, 1e5L))
      "b"
    }
    bytes <- write_hooked(x, hook, compress)[[1L]]
    expect_identical(sort(ls(x)), c("b", "c"))
    out <- read_hooked(bytes, function(name) named)
    expect_identical(mget(c("a", "b", "c"), out), list(a = before, b = named, c = before))
  }
})

test_that("a name lasts as long as the writer goes by its strings", {
  envs <- lapply(1:20, function(i) new.env(parent = emptyenv()))
  n <- 0L
  hook <- function(x) {
    n <<- n + 1L
    paste("name of environment", n)
  }
  x <- c(envs, sprintf("a string of its own: %d", 1:20))
  on.exit(gctorture(FALSE))
  gctorture(TRUE)
  bytes <- write_hooked(x, hook)
  gctorture(FALSE)
  out <- read_hooked(bytes[[1L]], identity)
  expect_identical(unlist(out), c(paste("name of environment", 1:20), unlist(x[21:40])))
})

test_that("a hook must return a name", {
  e <- new.env()
  for (value in list(1L, list("a"), character(), quote(a)))
    expect_error(write_hooked(e, function(x) value), "must return NULL or a character vector")
  expect_error(write_hooked(e, function(x) c("a", NA)), "returned a missing value")
  expect_error(write_hooked(e, function(x) stop("cannot name it")), "cannot name it")

  # names are any strings, and an attribute of them is not kept
  names <- c(a = "", b = "a b", c = intToUtf8(233))
  bytes <- write_hooked(e, function(x) names)[[1L]]
  read_hooked(bytes, function(name) seen <<- name)
  expect_identical(seen, unname(names))
  expect_identical(Encoding(seen), Encoding(unname(names)))
  # those of ALTREP vectors too
  bytes <- write_hooked(e, function(x) as.character(1:3))[[1L]]
  expect_identical(read_hooked(bytes, identity), c("1", "2", "3"))
})

test_that("a failed hook leaves the file at the destination as it was", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_write("old", file)
  for (compress in modes) {
    expect_error(write_hooked(list(1, new.env()), function(x) stop("cannot name it"), compress, file), "cannot name it")
    expect_error(write_hooked(as.numeric(1:1e5), NULL, compress, file, stop = 1L), "stopped by its progress hook")
    expect_identical(rws_read(file), "old")
  }
  expect_identical(list.files(dirname(file), basename(file)), basename(file))
})

test_that("damaged names are rejected", {
  e <- new.env()
  bytes <- without_digest(write_hooked(e, function(x) "a")[[1L]])
  item <- as.raw(c(0x3f, 32, 0x80, 1, 10, 97, 0x1f))
  expect_identical(tail(bytes, 7L), item)
  header <- head(bytes, -7L)
  read <- function(...) read_hooked(with_digest(c(header, as.raw(c(...)))), function(name) name)

  expect_identical(read(item), "a")
  expect_error(read(0x3f, 33, 0x80, 1, 10, 97, 0x1f), "unknown item kind")
  for (flags in c(0, 0x81, 0xa0, 0xc0))
    expect_error(read(0x3f, 32, flags, 1, 10, 97, 0x1f), "invalid item flags")
  expect_error(read(0x3f, 32, 0x80, 0, 0x1f), "invalid reference name")
  expect_error(read(0x3f, 32, 0x80, 1, 0, 0x1f), "invalid reference name")
  expect_error(read(0x3f, 32, 0x80, 100, 10, 97, 0x1f), "corrupt or truncated")

  # a hook does not make up for a feature that the header leaves out
  unannounced <- redigest(set_features(with_digest(bytes), "named", value = FALSE))
  expect_error(read_hooked(unannounced, identity), "unannounced extended item")
})

test_that("a progress hook is told what a write has put out so far", {
  file <- tempfile()
  on.exit(unlink(file))
  n <- 6e6
  numbers <- list(numeric = as.numeric(seq_len(n)) / 3, random = runif(n))
  for (x in c(numbers, list(both = numbers))) {
    for (compress in modes) {
      written <- write_hooked(x, NULL, compress, file)[[2L]]
      expect_false(is.unsorted(written))
      expect_identical(written[length(written)], file.size(file))
      # 48 MB or more, with a look after each 16 MiB that goes in. What is
      # left of one vector waits for the next, so two looks can be further apart.
      expect_gt(length(written), 2)
      expect_lt(max(diff(c(0, written))), 32 * 2^20)

      in_memory <- write_hooked(x, NULL, compress)
      expect_false(is.unsorted(in_memory[[2L]]))
      expect_identical(tail(in_memory[[2L]], 1L), as.numeric(length(in_memory[[1L]])))
    }
  }

  # one that is over before that makes the last call alone
  small <- write_hooked(1, NULL, "none", file)[[2L]]
  expect_identical(small, file.size(file))
})

test_that("a progress hook can stop a write in the middle of a vector", {
  file <- tempfile()
  on.exit(unlink(file))
  x <- runif(6e6)
  for (compress in modes) {
    expect_error(write_hooked(x, NULL, compress, file, stop = 2L), "stopped by its progress hook")
    expect_false(file.exists(file))
  }
})
