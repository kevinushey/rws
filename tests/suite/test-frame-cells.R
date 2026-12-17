test_that("a frame keeps unnamed cells and attributes on its binding list", {
  plain <- evalq(environment(), pairlist(1, x = 2), baseenv())
  annotated <- structure(pairlist(x = 2), note = "kept")
  marked <- evalq(environment(), annotated, baseenv())
  mixed <- structure(pairlist(1, x = 2, x = 3), note = "tail")
  e <- evalq(environment(), mixed, baseenv())
  e$self <- e
  delayedAssign("lazy", stop("forced"), eval.env = baseenv(), assign.env = e)
  makeActiveBinding("act", global_fn(function() stop("called")), e)
  lockBinding("act", e)
  lockBinding("x", e)
  lockEnvironment(e, bindings = FALSE)

  file <- tempfile()
  on.exit(unlink(file))
  items <- list(plain, marked, e)
  source <- list2env(list(items = items), parent = emptyenv())
  for (mode in c("none", "fast", "balanced", "compact")) {
    memory <- rws_unserialize(rws_serialize(items, compress = mode))
    rws_write(items, file, compress = mode)
    disk <- rws_read(file)
    rws_save(file, source, compress = mode)
    into <- new.env(parent = emptyenv())
    rws_load(file, into)
    for (out in list(memory, disk, into$items)) {
      expect_serialized_alike(out, items)
      expect_identical(out[[1L]]$x, 2)
      expect_identical(out[[2L]]$x, 2)
      copy <- out[[3L]]
      expect_identical(copy$self, copy)
      expect_true(environmentIsLocked(copy))
      expect_true(bindingIsLocked("x", copy))
      expect_true(bindingIsLocked("act", copy))
      expect_true(bindingIsActive("act", copy))
      expect_identical(substitute(lazy, copy), quote(stop("forced")))
      expect_error(copy$act, "called")
    }
  }
})

test_that("an unnamed cell survives removal of the visible binding", {
  e <- evalq(environment(), pairlist(x = 1, 2, x = 3), baseenv())
  out <- rws_unserialize(serialize_collecting(e))
  expect_serialized_alike(out, e)
  expect_identical(out$x, 1)
  rm(x, envir = out)
  expect_identical(out$x, 3)
})

test_that("frame cells require the format extension and a plain environment", {
  e <- evalq(environment(), pairlist(x = 1, x = 2), globalenv())
  bytes <- rws_serialize(e, compress = FALSE)
  at <- length(file_header(bytes)) + 4L
  expect_identical(bytes[at + 0:2], as.raw(c(4, 2, 0)))

  bad <- bytes
  bad[extension_bytes[1]] <- bad[extension_bytes[1]] & as.raw(0x7f)
  expect_error(rws_unserialize(redigest(bad)), "invalid environment flags")
  bad <- bytes
  bad[at] <- as.raw(6)
  expect_error(rws_unserialize(redigest(bad)), "invalid environment flags")
  bad <- bytes
  bad[at + 1L] <- as.raw(0)
  expect_error(rws_unserialize(redigest(bad)), "empty frame")
  bad <- bytes
  bad[at + 2L] <- as.raw(0x80)
  expect_error(rws_unserialize(redigest(bad)), "active binding")
  bad <- bytes
  bad[at + 3L] <- as.raw(0x02)
  expect_error(rws_unserialize(redigest(bad)), "frame tag")
})

test_that("a plain frame can hide a locked active binding", {
  fun <- global_fn(function() stop("active binding called"))
  e <- evalq(environment(), pairlist(x = NULL, x = fun), globalenv())
  bytes <- rws_serialize(e, compress = FALSE)
  # First cell holds a tag x and NULL. The second starts with its flags.
  at <- length(file_header(bytes)) + 11L
  expect_identical(bytes[at], as.raw(0))
  bytes[at] <- as.raw(0xc0)
  out <- roundtrip(rws_unserialize(redigest(bytes)))
  expect_null(out$x)
  rm(x, envir = out)
  expect_true(bindingIsLocked("x", out))
  expect_true(bindingIsActive("x", out))
  expect_error(out$x, "active binding called")
})

test_that("frame cells preserve missing arguments, forced promises and compiled locals", {
  f <- as.function(alist(a = , a = , environment()), envir = baseenv())
  out <- roundtrip(f())
  expect_true(evalq(missing(a), out))
  rm(a, envir = out)
  expect_true(evalq(missing(a), out))

  # The bytecode interpreter can keep numbers directly in the binding.
  body <- quote({
    total <- 0L
    for (i in 1:100L)
      total <- total + i
    twice <- total * 2
    positive <- total > 0L
    environment()
  })
  f <- compiler::cmpfun(as.function(c(alist(a = 1, a = 2), list(body)), envir = baseenv()))
  e <- f()
  delayedAssign("p", 3, eval.env = baseenv(), assign.env = e)
  force(e$p)
  out <- roundtrip(e)
  expect_serialized_alike(out, e)
  expect_identical(out$total, 5050L)
  expect_identical(out$twice, 10100)
  expect_true(out$positive)
  expect_identical(out$p, 3)
})

test_that("workspace variables need names even when the frame can be saved as an object", {
  e <- evalq(environment(), pairlist(1, x = 2), baseenv())
  file <- tempfile()
  on.exit(unlink(file))
  rws_write(e, file)
  expect_error(rws_save(file, e), "unnamed binding")
  expect_serialized_alike(rws_read(file), e)
})

test_that("a wrapper cannot shorten the saved frame halfway through a write", {
  e <- evalq(environment(), structure(pairlist(a = 1, b = 2), note = "save"), baseenv())
  e$a <- structure(1, class = "rws_shorten_frame")
  wrap <- function(x) {
    rm(b, envir = e)
    unclass(x)
  }
  rws_register_wrapper("rws_shorten_frame", wrap, identity)
  on.exit(rws_unregister_wrapper("rws_shorten_frame"))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_write("previous", file)
  expect_error(rws_write(e, file), "frame changed")
  expect_false(exists("b", envir = e, inherits = FALSE))
  expect_identical(rws_read(file), "previous")
})

test_that("dimensions retained on a shortened frame are metadata", {
  cells <- pairlist(a = 1, b = 2)
  # dim<- would also clear the tags.
  attr(cells, "dim") <- 2L
  file <- tempfile()
  on.exit(unlink(file))

  for (labels in list(NULL, list(c("a", "b")))) {
    if (!is.null(labels))
      attr(cells, "dimnames") <- labels
    e <- evalq(environment(), cells, baseenv())
    rm(b, envir = e)
    expected <- unserialize(serialize(e, NULL))
    expect_serialized_alike(expected, e)

    rws_write(e, file)
    for (out in list(roundtrip(e), rws_read(file))) {
      expect_serialized_alike(out, expected)
      expect_identical(names(out), "a")
      expect_identical(out$a, 1)
      expect_false(exists("b", envir = out, inherits = FALSE))
      rm(a, envir = out)
      expect_identical(length(out), 0L)
    }
  }

  # Shortening the pairlist itself can leave the same attributes behind.
  cells[[2L]] <- NULL
  expect_identical(length(cells), 1L)
  expect_identical(dim(cells), 2L)
  expect_kept(cells)
})

test_that("data borrowed from an earlier frame cell stays alive until commit", {
  make <- function() {
    cells <- pairlist(a = rep(as.raw(42), 32768L), b = structure(1, class = "rws_drop_earlier"))
    attr(cells, "note") <- "frame"
    evalq(environment(), cells, baseenv())
  }
  e <- make()
  wrap <- function(x) {
    rm(a, envir = e)
    gc()
    unclass(x)
  }
  rws_register_wrapper("rws_drop_earlier", wrap, identity)
  on.exit(rws_unregister_wrapper("rws_drop_earlier"))
  out <- rws_unserialize(rws_serialize(e, compress = "none"))
  expect_false(exists("a", e, inherits = FALSE))
  expect_identical(out$a, rep(as.raw(42), 32768L))
  expect_identical(out$b, 1)
})

test_that("removing the cell being read cannot leave a dangling frame reference", {
  e <- evalq(environment(), structure(pairlist(x = 1), note = "frame"), baseenv())
  e$x <- structure(list(e), class = "rws_remove_current")
  unwrap <- function(frame) {
    rm(x, envir = frame)
    gc()
    1
  }
  rws_register_wrapper("rws_remove_current", function(x) x[[1L]], unwrap)
  on.exit(rws_unregister_wrapper("rws_remove_current"))
  expect_error(roundtrip(e), "frame changed while reading")
})

test_that("a frame longer than the first batch of cells keeps its order", {
  named <- setNames(as.list(seq_len(1000L)), sprintf("v%04d", seq_len(1000L)))
  e <- evalq(environment(), as.pairlist(c(list(0L), named)), baseenv())
  expect_kept(e)
  out <- roundtrip(e)
  expect_identical(out$v0001, 1L)
  expect_identical(out$v1000, 1000L)
})

test_that("a binding loaded after the cell being read is not dropped", {
  nested <- tempfile()
  on.exit(unlink(nested))
  rws_save(nested, evalq(environment(), list(x = 1, x = 2), baseenv()))

  # The shadowed x is spliced in after the cell for x, before y is read.
  e <- evalq(environment(), structure(pairlist(x = 1, y = 2), note = "frame"), baseenv())
  e$x <- structure(list(e), class = "rws_load_shadowed")
  unwrap <- function(frame) {
    rws_load(nested, frame)
    3
  }
  rws_register_wrapper("rws_load_shadowed", function(x) x[[1L]], unwrap)
  on.exit(rws_unregister_wrapper("rws_load_shadowed"), add = TRUE)
  expect_error(roundtrip(e), "frame changed while reading")
})
