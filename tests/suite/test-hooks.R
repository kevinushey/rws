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
  unwrapped <- 0
  counted <- list(
    wrap = function(x) unclass(x),
    unwrap = function(x) {
      unwrapped <<- unwrapped + 1
      structure(x, class = "counted")
    }
  )
  old <- options(rws = list(wrappers = list(counted = counted)))
  on.exit(options(old), add = TRUE)
  ws <- new.env()
  # comes before any reference to the named object
  ws$first <- structure(1, class = "counted")
  ws$self <- ws
  ws$fn <- as.function(alist(NULL), envir = outside)
  ws$n <- 1

  for (compress in modes) {
    hooks <- naming()
    .Call(rws:::r_rws_save_hooked, ws, file, compress, hooks$write)
    expect_identical(hooks$asked, list(outside))

    into <- new.env()
    expect_identical(read_hooked(file, hooks$read, into), c("first", "fn", "n", "self"))
    expect_identical(into$first, ws$first)
    expect_identical(into$self, into)
    expect_identical(environment(into$fn), outside)

    # nothing is assigned where the hook fails, or where there is none
    into <- new.env()
    into$first <- "as it was"
    unwrapped <- 0
    expect_error(read_hooked(file, function(name) stop("no such object"), into), "no such object")
    expect_identical(unwrapped, 1)
    # without a hook the read stops before it runs any code
    expect_error(rws_load(file, into), "only a reference hook can find")
    expect_identical(unwrapped, 1)
    expect_identical(as.list(into), list(first = "as it was"))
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
  expect_error(read_hooked(bytes, function(name) value), "gave an object of type 'list', which cannot be used as an environment")
})

test_that("compiled code gets the kind of object that was named, or none", {
  e <- new.env()
  ptr <- new_extptr(NULL, NULL)
  fn <- as.function(alist(NULL), envir = e)
  code <- compiler::compile(as.call(list(as.name("list"), fn, ptr)))
  name <- function(x) typeof(x)
  message <- "which cannot be used as a part of compiled code"

  for (compress in modes) {
    # the hook is asked once, so the code can have a reference to what it gave
    for (x in list(code, list(e, ptr, code))) {
      bytes <- write_hooked(x, name, compress)[[1L]]
      out <- read_hooked(bytes, function(name) if (name == "environment") e else ptr)
      value <- eval(if (is.list(out)) out[[3L]] else out)
      expect_identical(environment(value[[1L]]), e)
      expect_identical(value[[2L]], ptr)

      # R would make the base environment of NULL, and not look at the others
      for (other in list(NULL, list(1), ptr))
        expect_error(read_hooked(bytes, function(name) if (name == "environment") other else ptr), message)
      expect_error(read_hooked(bytes, function(name) e), "type 'environment', which cannot be used")
    }
  }
})

test_that("an ALTREP vector that R serializes gets the kind of object that was named", {
  e <- new.env()
  lazy <- as.character(1:10)
  attr(lazy, "env") <- e
  bytes <- write_hooked(lazy, function(x) "a")[[1L]]
  expect_identical(attr(read_hooked(bytes, function(name) e), "env"), e)
  expect_error(read_hooked(bytes, function(name) list(1)), "or of an ALTREP vector")
})

test_that("a vector that a hook gives for two objects is not modified through one of them", {
  bytes <- write_hooked(list(new.env(), new.env()), function(x) "a")[[1L]]
  # as a hook in C can, which has not marked the vector as shared
  native <- native_routines()
  cell <- .Call(native$cons, c(1, 2) + 0, NULL, FALSE)
  out <- read_hooked(bytes, function(name) .Call(native$car, cell))
  out[[1L]][[1L]] <- 9
  expect_identical(out[[2L]], c(1, 2))
  expect_identical(car(cell), c(1, 2))
})

test_that("a wrapper that the hook installs breaks no cycle that is being written", {
  old <- options(rws = NULL)
  on.exit(options(old))
  late <- list(wrap = function(x) "packed", unwrap = function(x) "unpacked")
  other <- list(other = late)

  parent <- new.env()
  child <- structure(new.env(parent = parent), class = "late")
  parent$child <- child
  hook <- function(x) {
    if (identical(x, parent))
      options(rws = list(wrappers = list(late = late)))
    NULL
  }

  # whether the write starts with wrappers or without any
  for (start in list(NULL, list(wrappers = other))) {
    options(rws = start)
    out <- read_hooked(write_hooked(child, hook)[[1L]], stop)
    expect_true(is.environment(out))
    expect_identical(parent.env(out)$child, out)
  }
})

test_that("damage is not taken for what a hook gave", {
  e <- new.env()
  stream <- without_digest(write_hooked(list(e, as.function(alist(NULL), envir = globalenv())), function(x) "a")[[1L]])
  global <- length(stream) - 1L
  # before R 4.0 every closure can be shared, and has a marker after its parts
  if (stream[global] == as.raw(0x00))
    global <- global - 1L
  expect_identical(stream[global], as.raw(0x03))
  stream[global] <- as.raw(0x02) # RWS_MISSING_ARG
  corrupt <- function(object, message) {
    condition <- tryCatch(object, error = identity)
    expect_true(inherits(condition, "rws_corrupt_error"))
    expect_true(grepl(message, conditionMessage(condition), fixed = TRUE))
  }
  corrupt(read_hooked(with_digest(stream), function(name) e), "invalid closure environment")

  # the kind of the object, which the function needs to be an environment
  file <- tempfile()
  on.exit(unlink(file))
  bytes <- write_hooked(list(e, as.function(alist(NULL), envir = e)), function(x) "a")[[1L]]
  at <- grepRaw(as.raw(c(0x3f, 32, 0x80, 21)), bytes, offset = length(file_header(bytes)) + 1L, fixed = TRUE) + 3L
  expect_identical(bytes[at], as.raw(21L))
  bytes[at] <- as.raw(23L) # RWS_WEAKREF
  writeBin(bytes, file)
  corrupt(read_hooked(bytes, function(name) e), "checksum mismatch")
  corrupt(read_hooked(file, function(name) e), "checksum mismatch")
  writeBin(redigest(bytes), file)
  expect_error(read_hooked(file, function(name) e), "the reference hook gave an object of type 'environment'")

  # a feature bit that the writer did not set
  ordinary <- rws_serialize(1)
  bits <- c(ordinary[flags_byte - 1L + seq_len(bitmap_end(ordinary) - flags_byte + 1L)], raw(8L))[1:8]
  valid <- set_features(with_bitmap(ordinary, bits), "named")
  damaged <- c(without_digest(valid), tail(with_bitmap(ordinary, bits), digest_size))
  writeBin(damaged, file)
  corrupt(rws_read(file), "checksum mismatch")
  corrupt(rws_unserialize(damaged), "checksum mismatch")
  writeBin(redigest(valid), file)
  expect_error(rws_read(file), "only a reference hook can find")
  expect_error(rws_unserialize(redigest(valid)), "only a reference hook can find")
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
  old <- gctorture(TRUE)
  on.exit(gctorture(old))
  bytes <- write_hooked(x, hook)
  gctorture(old)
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
  seen <- read_hooked(bytes, identity)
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

  # a workspace saves a variable whose wrapper fails as it is, but not one
  # whose name the hook could not give
  ws <- new.env()
  ws$first <- 1
  ws$second <- new.env()
  failure <- structure(class = c("naming_error", "error", "condition"), list(message = "cannot name it", call = NULL))
  for (compress in modes) {
    condition <- tryCatch(.Call(rws:::r_rws_save_hooked, ws, file, compress, function(x) stop(failure)), error = identity)
    expect_identical(condition, failure)
    expect_identical(rws_read(file), "old")
  }
  expect_identical(list.files(dirname(file), basename(file)), basename(file))
})

test_that("damaged names are rejected", {
  e <- new.env()
  bytes <- without_digest(write_hooked(e, function(x) "a")[[1L]])
  item <- as.raw(c(0x3f, 32, 0x80, 21, 1, 10, 97, 0x1f))
  expect_identical(tail(bytes, 8L), item)
  header <- head(bytes, -8L)
  read <- function(...) read_hooked(with_digest(c(header, as.raw(c(...)))), function(name) name)

  expect_identical(read(item), "a")
  expect_error(read(0x3f, 33, 0x80, 21, 1, 10, 97, 0x1f), "unknown item kind")
  for (flags in c(0, 0x81, 0xa0, 0xc0))
    expect_error(read(0x3f, 32, flags, 21, 1, 10, 97, 0x1f), "invalid item flags")
  for (kind in c(0, 20, 24, 0x95))
    expect_error(read(0x3f, 32, 0x80, kind, 1, 10, 97, 0x1f), "invalid reference kind")
  expect_error(read(0x3f, 32, 0x80, 21, 0, 0x1f), "invalid reference name")
  expect_error(read(0x3f, 32, 0x80, 21, 1, 0, 0x1f), "invalid reference name")
  expect_error(read(0x3f, 32, 0x80, 21, 100, 10, 97, 0x1f), "corrupt or truncated")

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
      # with a hook, a vector goes to the file in pieces
      expect_true(identical(rws_read(file), x))

      # without compression the vector stays where it is until the end
      in_memory <- write_hooked(x, NULL, compress)
      if (compress == "none")
        expect_identical(length(in_memory[[2L]]), 1L)
      else
        expect_gt(length(in_memory[[2L]]), 2)
      expect_false(is.unsorted(in_memory[[2L]]))
      expect_identical(tail(in_memory[[2L]], 1L), as.numeric(length(in_memory[[1L]])))
    }
  }

  # one that is over before that makes the last call alone, however often
  # the search for how to write it looks for an interrupt
  a <- rep_len(c(3L, 41L, 7L, 90L, 12L), 20000L)
  b <- rep_len(1:997, 20000L)
  table <- data.frame(a = a, b = b, c = a * 7L + b, d = b %/% 3L, e = (a + b) / 4, f = sprintf("k%d", a))
  for (x in list(1, table)) {
    for (compress in modes) {
      expect_identical(write_hooked(x, NULL, compress, file)[[2L]], file.size(file))
      small <- write_hooked(x, NULL, compress)
      expect_identical(small[[2L]], as.numeric(length(small[[1L]])))
    }
  }
})

test_that("a progress hook can stop a write in the middle of a vector", {
  file <- tempfile()
  on.exit(unlink(file))
  x <- runif(6e6)
  for (compress in modes) {
    expect_error(write_hooked(x, NULL, compress, file, stop = 2L), "stopped by its progress hook")
    expect_false(file.exists(file))
    # in memory, the only report of a write without compression is the last
    stop <- if (compress == "none") 1L else 2L
    expect_error(write_hooked(x, NULL, compress, stop = stop), "stopped by its progress hook")
  }
})
