# Wrappers that a package declares in its namespace, and what becomes of a
# workspace when a wrapper fails.

# A namespace with 'values' in it, for as long as 'frame' lasts.
local_namespace <- function(name, values, frame = parent.frame()) {
  ns <- list2env(values, parent = baseenv())
  info <- new.env(parent = baseenv())
  info$spec <- c(name = name, version = "1.0")
  ns$.__NAMESPACE__. <- info
  .Internal(registerNamespace(name, ns))
  do.call(on.exit, list(call("drop_namespace", name), TRUE, FALSE), envir = frame)
  ns
}

drop_namespace <- function(name) {
  if (name %in% loadedNamespaces())
    .Internal(unregisterNamespace(name))
}

item <- function(x, class = "rws_item") {
  structure(list(x), class = class)
}

declare <- function(wrap, unwrap, class = "rws_item") {
  list(.rws_wrappers = setNames(list(list(wrap = wrap, unwrap = unwrap)), class))
}

catch_warnings <- function(expr) {
  messages <- character()
  value <- withCallingHandlers(expr, warning = function(cnd) {
    messages <<- c(messages, conditionMessage(cnd))
    invokeRestart("muffleWarning")
  })
  list(value = value, warnings = messages)
}

test_that("a package that knows nothing of rws can declare its wrappers", {
  lib <- tempfile()
  dir.create(lib)
  file <- tempfile()
  on.exit(unlink(c(lib, file), recursive = TRUE))
  # R CMD check sets it to a file that R 3.6 looks for in the wrong directory
  scope_envvars("R_TESTS")
  args <- c("CMD", "INSTALL", "--no-byte-compile", "-l", shQuote(lib), "fixtures/rwsdeclared")
  expect_identical(system2(file.path(R.home("bin"), "R"), args), 0L)

  x <- structure(list(value = 21), class = "rws_declared")
  plain <- rws_serialize(x)
  loadNamespace("rwsdeclared", lib.loc = lib)
  on.exit(unloadNamespace("rwsdeclared"), add = TRUE, after = FALSE)
  expect_identical(roundtrip(x)$doubled, 42)
  rws_write(x, file)

  # as long as the package is loaded
  unloadNamespace("rwsdeclared")
  expect_identical(rws_serialize(x), plain)

  script <- tempfile(fileext = ".R")
  on.exit(unlink(script), add = TRUE)
  writeLines(c(
    "args <- commandArgs(TRUE)",
    ".libPaths(args[-1])",
    "x <- rws::rws_read(args[[1]])",
    "stopifnot(isNamespaceLoaded('rwsdeclared'), !'package:rwsdeclared' %in% search())",
    "stopifnot(inherits(x, 'rws_declared'), identical(x$value, 21), identical(x$doubled, 42))"
  ), script)
  args <- c("--vanilla", shQuote(c(script, file, lib, .libPaths())))
  expect_identical(system2(file.path(R.home("bin"), "Rscript"), args), 0L)
})

test_that("a declared wrapper is used wherever its objects are, and once for each", {
  calls <- 0L
  wrap <- function(x) {
    calls <<- calls + 1L
    x[[1L]]
  }
  local_namespace("rwsalpha", declare(wrap, function(value) item(value + 1)))

  x <- item(1)
  y <- structure(1:2, note = x)
  for (mode in c("none", "fast", "balanced", "compact")) {
    calls <- 0L
    out <- rws_unserialize(rws_serialize(list(x, list(x), y), mode))
    expect_identical(calls, 1L)
    expect_identical(out[[1L]], item(2))
    expect_true(same_object(out[[1L]], out[[2L]][[1L]]))
    expect_true(same_object(out[[1L]], attr(out[[3L]], "note")))
  }
})

test_that("a wrapper that is registered comes before one that is declared", {
  local_namespace("rwsalpha", declare(function(x) "declared", identity))
  declared <- rws_serialize(item(1))
  expect_identical(rws_unserialize(declared), "declared")

  rws_register_wrapper("rws_item", function(x) "registered", function(x) paste(x, "here"))
  on.exit(rws_unregister_wrapper("rws_item"), add = TRUE)
  expect_identical(roundtrip(item(1)), "registered here")

  # the file says which wrapper wrote it
  expect_identical(rws_unserialize(declared), "declared")
  rws_unregister_wrapper("rws_item")
  expect_identical(roundtrip(item(1)), "declared")
})

test_that("a package that also registers its wrapper is read as it was written", {
  # as one can that is to work with versions of rws that knew no declarations
  ns <- local_namespace("rwsalpha", declare(function(x) "declared", function(x) paste(x, "here")))
  register <- quote(register("rws_item", function(x) "registered", identity))
  eval(register, list(register = rws_register_wrapper), ns)
  on.exit(rws_unregister_wrapper("rws_item"), add = TRUE)
  expect_identical(rws:::wrapper_registry$registered$rws_item$package, "rwsalpha")

  bytes <- rws_serialize(item(1))
  expect_identical(rws_unserialize(bytes), "declared here")
  rws_unregister_wrapper("rws_item")
  expect_identical(rws_unserialize(bytes), "declared here")

  # a class that it does not declare
  register[[2L]] <- "rws_other"
  eval(register, list(register = rws_register_wrapper), ns)
  on.exit(rws_unregister_wrapper("rws_other"), add = TRUE)
  expect_identical(roundtrip(item(1, "rws_other")), "registered")
})

test_that("a class that terra has no method for is one whose wrapper fails", {
  skip_if("terra" %in% loadedNamespaces(), "terra is loaded")

  # terra before 1.8-5 has none for SpatExtent, which plain serialization
  # would restore without its data
  wrap <- function(x) if (inherits(x, "SpatRaster")) unclass(x) else stop("no method")
  local_namespace("terra", list(wrap = wrap, unwrap = function(x) list("unwrap", x)))
  expect_error(rws_serialize(item(1, "SpatExtent")), "no method")

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  result <- catch_warnings(rws_save(file, list2env(list(
    extent = item(1, "SpatExtent"),
    raster = item(1, "SpatRaster")
  ))))
  expect_match(result$warnings, "class 'SpatExtent' in 'extent', so it was saved as it is: no method")
  target <- new.env()
  rws_load(file, target)
  expect_identical(target$extent, item(1, "SpatExtent"))
  expect_identical(target$raster, list("unwrap", list(1)))
})

test_that("a package that declares wrappers for terra's classes replaces those of rws", {
  skip_if("terra" %in% loadedNamespaces(), "terra is loaded")

  functions <- list(
    wrap = function(x) list("wrap", unclass(x)),
    unwrap = function(x) list("unwrap", x)
  )
  ns <- local_namespace("terra", functions)
  x <- item(1, "SpatRaster")
  provided <- rws_serialize(x)
  expect_identical(rws_unserialize(provided), list("unwrap", list("wrap", list(1))))

  ns$.rws_wrappers <- declare(function(x) "declared", identity, "SpatRaster")$.rws_wrappers
  expect_identical(roundtrip(x), "declared")
  expect_identical(rws_unserialize(provided), list("unwrap", list("wrap", list(1))))
  expect_identical(roundtrip(item(1, "SpatVector"))[[1L]], "unwrap")
})

test_that("a wrap method can load the package that declares a wrapper for its result", {
  on.exit(drop_namespace("rwsbeta"))
  wrap <- function(x) {
    local_namespace("rwsbeta", declare(function(x) "inner", identity, "rws_inner"), globalenv())
    item(1, "rws_inner")
  }
  local_namespace("rwsalpha", declare(wrap, function(value) list("outer", value)))
  expect_identical(roundtrip(item(1)), list("outer", "inner"))
})

test_that("a class that R stores in another encoding finds its declaration", {
  utf8 <- "\u00e9"
  latin1 <- iconv(utf8, "UTF-8", "latin1")
  local_namespace("rwsalpha", declare(function(x) "found", identity, utf8))
  expect_identical(roundtrip(item(1, latin1)), "found")
})

test_that("anything but a named list of functions is not a declaration", {
  x <- item(1)
  plain <- rws_serialize(x)
  pair <- list(wrap = unclass, unwrap = identity)
  for (value in list(NULL, 1, "rws_item", pair$wrap, list(), list(pair), new.env())) {
    ns <- local_namespace("rwsalpha", list())
    assign(".rws_wrappers", value, ns)
    expect_identical(rws_serialize(x), plain)
    drop_namespace("rwsalpha")
  }

  # one for a class, though, is an error when it is needed, and only then
  incomplete <- list(NULL, 1, list(), pair["wrap"], pair["unwrap"], list(wrap = 1, unwrap = 1))
  for (value in incomplete) {
    ns <- local_namespace("rwsalpha", list())
    ns$.rws_wrappers <- list(rws_item = value)
    expect_error(rws_serialize(x), "'rws_item' from package 'rwsalpha' lacks a 'wrap' or 'unwrap'")
    expect_identical(roundtrip(list(1)), list(1))
    drop_namespace("rwsalpha")
  }
})

test_that("a declaration without the name of a class is passed over", {
  pair <- list(wrap = function(x) "wrapped", unwrap = identity)
  wrappers <- setNames(list(pair, pair, pair), c("", "rws_item", NA))
  local_namespace("rwsalpha", list(.rws_wrappers = wrappers))

  # the reader takes neither for the class of a wrapped object
  for (class in c("", NA)) {
    x <- item(1, class)
    expect_identical(roundtrip(x), x)
  }
  expect_identical(roundtrip(item(1)), "wrapped")
})

test_that("a declaration that cannot be evaluated costs only its own objects", {
  fail <- function() stop("lazy-load database is corrupt")
  ns <- local_namespace("rwsalpha", list(fail = fail))
  local_namespace("rwsbeta", declare(function(x) "found", identity, "rws_other"))
  x <- item(1)
  bytes <- rws_serialize(x)
  ns$.rws_wrappers <- declare(function(x) "wrapped", identity)$.rws_wrappers
  wrapped <- rws_serialize(x)

  check <- function() {
    expect_identical(rws_serialize(x), bytes)
    expect_identical(roundtrip(item(1, "rws_other")), "found")
    # what needs it says why it cannot be read
    expect_error(rws_unserialize(wrapped), "lazy-load database is corrupt")
  }
  rm(".rws_wrappers", envir = ns)
  delayedAssign(".rws_wrappers", fail(), ns, ns)
  check()
  rm(".rws_wrappers", envir = ns)
  makeActiveBinding(".rws_wrappers", global_fn(fail), ns)
  check()

  # what the package registered is as good
  register <- quote(register("rws_item", function(x) "registered", identity))
  eval(register, list(register = rws_register_wrapper), ns)
  on.exit(rws_unregister_wrapper("rws_item"), add = TRUE)
  expect_identical(roundtrip(x), "registered")
  rws_unregister_wrapper("rws_item")

  # one that can is evaluated, and only once
  count <- 0L
  rm(".rws_wrappers", envir = ns)
  delayedAssign(".rws_wrappers", {
    count <- count + 1L
    declare(function(x) "wrapped", identity)$.rws_wrappers
  }, environment(), ns)
  expect_identical(roundtrip(x), "wrapped")
  expect_identical(roundtrip(x), "wrapped")
  expect_identical(count, 1L)
})

test_that("a file whose package declares the wrapper no longer cannot be read", {
  ns <- local_namespace("rwsalpha", declare(unclass, identity))
  bytes <- rws_serialize(item(1))
  rm(".rws_wrappers", envir = ns)
  expect_error(rws_unserialize(bytes), "no wrapper registered.*rws_item.*package 'rwsalpha'")
  drop_namespace("rwsalpha")
  expect_error(rws_unserialize(bytes), "rwsalpha")
})

test_that("an object that cannot be wrapped does not cost a workspace the rest", {
  dead <- 0L
  wrap <- function(x) {
    if (is.null(x[[1L]])) {
      dead <<- dead + 1L
      stop("dead pointer")
    }
    x[[1L]]
  }
  local_namespace("rwsalpha", declare(wrap, function(value) item(value * 10)))
  workspace <- list2env(list(a = 1, dead = item(NULL), good = item(2), nested = list(item(NULL), 3)))

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  for (mode in c("none", "fast", "balanced", "compact")) {
    result <- catch_warnings(rws_save(file, workspace, mode))
    expect_identical(
      result$warnings,
      sprintf(
        "rws: cannot wrap an object of class 'rws_item' in '%s', so it was saved as it is: dead pointer",
        c("dead", "nested")
      )
    )
    target <- new.env()
    expect_silent(rws_load(file, target))
    expect_identical(target$a, 1)
    expect_identical(target$dead, workspace$dead)
    expect_identical(target$nested, workspace$nested)
    # comes after one that failed
    expect_identical(target$good, item(20))
  }

  # once for an object that is reached again
  workspace$again <- workspace$dead
  dead <- 0L
  result <- catch_warnings(rws_save(file, workspace))
  expect_identical(dead, 2L)
  expect_identical(sub(".* in '(.*)', so .*", "\\1", result$warnings), c("again", "nested"))

  # the file is in place before a warning can become an error
  old <- options(warn = 2)
  on.exit(options(old), add = TRUE)
  unlink(file)
  # not expect_error(), which keeps a warning from becoming an error
  message <- tryCatch(rws_save(file, workspace), error = conditionMessage)
  expect_match(message, "'again', so it was saved as it is")
  target <- new.env()
  rws_load(file, target)
  expect_true(same_object(target$again, target$dead))
  options(old)

  # there is nothing else to save of a single object
  expect_error(rws_write(workspace$dead, file), "dead pointer")
  expect_error(rws_serialize(as.list(workspace)), "dead pointer")
})

test_that("a condition that a method returns is a value, and not its failure", {
  unwrap <- function(value) structure(value, seen = TRUE)
  local_namespace("rwsalpha", declare(function(x) simpleError("wrapped"), unwrap))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  expect_silent(rws_save(file, list2env(list(x = item(1)))))
  target <- new.env()
  expect_silent(rws_load(file, target))
  expect_identical(target$x, structure(simpleError("wrapped"), seen = TRUE))
})

test_that("an object that cannot be unwrapped does not cost a workspace the rest", {
  broken <- FALSE
  unwrap <- function(value) if (broken) stop("no memory left") else item(value)
  ns <- local_namespace("rwsalpha", declare(function(x) x[[1L]], unwrap))
  workspace <- list2env(list(a = 1, x = item(2), y = list(item(3))))
  workspace$z <- workspace$x

  files <- c(tempfile(), tempfile())
  on.exit(unlink(files), add = TRUE)
  rws_save(files[[1L]], workspace)
  rws_write(as.list(workspace), files[[2L]])

  check <- function(problem) {
    target <- new.env()
    result <- catch_warnings(rws_load(files[[1L]], target))
    expect_identical(result$value, c("a", "x", "y", "z"))
    expect_identical(length(result$warnings), 2L)
    start <- "rws: cannot unwrap an object of class 'rws_item' in '%s', so it was loaded still wrapped: "
    expect_true(all(startsWith(result$warnings, sprintf(start, c("x", "y")))))
    expect_true(all(grepl(problem, result$warnings)))
    expect_identical(mget(ls(target), target), list(a = 1, x = 2, y = list(3), z = 2))
    expect_error(rws_read(files[[2L]]), problem)

    # the variables are in place before a warning can become an error
    old <- options(warn = 2)
    on.exit(options(old))
    target <- new.env()
    message <- tryCatch(rws_load(files[[1L]], target), error = conditionMessage)
    expect_match(message, "still wrapped")
    expect_identical(ls(target), c("a", "x", "y", "z"))
  }

  broken <- TRUE
  check("no memory left")
  rm(".rws_wrappers", envir = ns)
  check("no wrapper registered")
  drop_namespace("rwsalpha")
  check("rwsalpha")
})

test_that("a wrap method that fails can have loaded a package that others need", {
  on.exit(drop_namespace("rwsbeta"))
  wrap <- function(x) {
    local_namespace("rwsbeta", declare(function(x) "found", identity, "rws_other"), globalenv())
    stop("but not this")
  }
  local_namespace("rwsalpha", declare(wrap, identity))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  # one inside of what it fails for, and one after it
  first <- structure(list(item(1, "rws_other")), class = "rws_item")
  result <- catch_warnings(rws_save(file, list2env(list(a = first, b = item(1, "rws_other")))))
  expect_match(result$warnings, "in 'a', so it was saved as it is: but not this")
  target <- new.env()
  rws_load(file, target)
  expect_identical(target$a, structure(list("found"), class = "rws_item"))
  expect_identical(target$b, "found")
})

test_that("an environment that cannot be unwrapped leaves what is evaluated in it", {
  wrap <- function(x) list(k = get("k", x))
  broken <- TRUE
  unwrap <- function(value) {
    if (broken)
      stop("not now")
    structure(list2env(value, parent = globalenv()), class = "rws_item")
  }
  local_namespace("rwsalpha", declare(wrap, unwrap))

  e <- structure(list2env(list(k = 1), parent = globalenv()), class = "rws_item")
  fun <- eval(quote(function() k), e)
  promises <- new.env(parent = emptyenv())
  delayedAssign("delayed", k, e, promises)
  delayedAssign("forced", k, e, promises)
  force(promises$forced)
  # an unnamed cell has the frame written with its promises as they are
  frame <- evalq(environment(), pairlist(1, x = 2), baseenv())
  delayedAssign("delayed", k, e, frame)
  delayedAssign("forced", k, e, frame)
  force(frame$forced)

  workspace <- list2env(list(
    a = 1,
    child = new.env(parent = e),
    frame = frame,
    fun = fun,
    promises = promises,
    z = e
  ))
  delayedAssign("own", k, e, workspace)
  files <- c(tempfile(), tempfile())
  on.exit(unlink(files), add = TRUE)

  for (mode in c("none", "balanced")) {
    broken <- TRUE
    rws_save(files[[1L]], workspace, mode, force = FALSE)
    target <- new.env()
    result <- catch_warnings(rws_load(files[[1L]], target))
    expect_identical(length(result$warnings), 1L)
    expect_match(result$warnings, "'child', so it was loaded still wrapped: not now")
    expect_identical(target$a, 1)
    expect_identical(target$z, list(k = 1))

    # one takes its place for them all, with what is left of it
    stand_in <- environment(target$fun)
    expect_identical(as.list(stand_in, all.names = TRUE), list(.rws_wrapped = list(k = 1)))
    expect_identical(parent.env(stand_in), globalenv())
    expect_identical(parent.env(target$child), stand_in)
    stand_in$k <- 5
    expect_identical(target$promises$delayed, 5)
    expect_identical(target$promises$forced, 1)
    expect_identical(target$frame$delayed, 5)
    expect_identical(target$frame$forced, 1)
    expect_identical(target$own, 5)
    expect_identical(target$fun(), 5)

    # it is an environment like any other from then on
    expect_silent(rws_save(files[[2L]], target))
    again <- new.env()
    expect_silent(rws_load(files[[2L]], again))
    expect_identical(environment(again$fun)$.rws_wrapped, list(k = 1))

    broken <- FALSE
    target <- new.env()
    expect_silent(rws_load(files[[1L]], target))
    expect_identical(target$fun(), 1)
    expect_identical(environment(target$fun), target$z)
  }

  broken <- TRUE
  expect_error(rws_unserialize(rws_serialize(fun)), "not now")
})

test_that("environments that cannot be unwrapped stay apart, whatever they were wrapped as", {
  shared <- new.env(parent = emptyenv())
  shared$k <- 0
  for (packed in list(NULL, shared)) {
    ns <- local_namespace("rwsalpha", declare(function(x) packed, function(value) stop("not now")))
    make <- function() {
      e <- structure(new.env(parent = globalenv()), class = "rws_item")
      eval(quote(function() k), e)
    }
    one <- make()
    two <- make()
    file <- tempfile()
    on.exit(unlink(file), add = TRUE)
    rws_save(file, list2env(list(one = one, two = two, three = one)))

    target <- new.env()
    result <- catch_warnings(rws_load(file, target))
    expect_identical(length(result$warnings), 2L)
    first <- environment(target$one)
    second <- environment(target$two)
    expect_identical(environment(target$three), first)
    expect_false(identical(first, second))
    for (e in list(first, second)) {
      expect_identical(ls(e, all.names = TRUE), ".rws_wrapped")
      expect_identical(typeof(e$.rws_wrapped), typeof(packed))
    }
    assign("k", 1, first)
    assign("k", 2, second)
    expect_identical(c(target$one(), target$two(), target$three()), c(1, 2, 1))
    drop_namespace("rwsalpha")
  }
})

test_that("the function of an active binding that cannot be unwrapped is bound as a value", {
  # not one to call, though it could be
  packed <- global_fn(function() stop("called too"))
  local_namespace("rwsalpha", declare(function(x) packed, function(value) stop("not now")))
  active <- structure(global_fn(function() stop("called")), class = "rws_item")

  inner <- new.env(parent = emptyenv())
  frame <- evalq(environment(), pairlist(1, x = 2), baseenv())
  workspace <- list2env(list(a = 1, frame = frame, inner = inner))
  for (e in list(inner, frame, workspace)) {
    makeActiveBinding("act", active, e)
    lockBinding("act", e)
  }

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, workspace)
  target <- new.env()
  result <- catch_warnings(rws_load(file, target))
  expect_match(result$warnings, "'act', so it was loaded still wrapped: not now")
  expect_identical(target$a, 1)
  for (e in list(target$inner, target$frame, target)) {
    expect_false(bindingIsActive("act", e))
    expect_true(bindingIsLocked("act", e))
    expect_identical(e$act, packed)
  }
})

test_that("only what could not be unwrapped can take the place of an environment", {
  # NULL is what the closure below has for its environment as well
  local_namespace("rwsalpha", declare(function(x) NULL, function(value) stop("not now")))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, list2env(list(a = item(1), f = as.function(alist(NULL), globalenv()))), "none")
  bytes <- readBin(file, "raw", file.size(file))

  # a closure without flags, formals or body, in the global environment,
  # whether or not it has an id
  closure <- as.raw(c(0x94, 0x00, 0x00, 0x00, 0x03))
  bits <- as.raw(c(0x80, 0x00, 0x00, 0x00, 0x00))
  starts <- seq_len(length(bytes) - 4L)
  at <- Filter(function(i) identical(bytes[i + 0:4] | bits, closure), starts)
  expect_identical(length(at), 1L)
  bytes[at + 4L] <- as.raw(0x00)
  writeBin(redigest(bytes), file)

  target <- new.env()
  expect_error(rws_load(file, target), "invalid closure environment")
  expect_identical(ls(target), character())
})

test_that("what an object was wrapped as is saved again as any other", {
  local_namespace("rwsalpha", declare(function(x) list(packed = x[[1L]]), function(value) stop("not now")))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, list2env(list(x = item(1))))

  target <- new.env()
  catch_warnings(rws_load(file, target))
  expect_silent(rws_save(file, target))
  again <- new.env()
  expect_silent(rws_load(file, again))
  expect_identical(again$x, list(packed = 1))
})

test_that("programs that embed an earlier rws find the same wrappers", {
  registry <- rws:::wrapper_registry
  local_namespace("rwsalpha", declare(function(x) "declared", function(x) "read"))
  rws_register_wrapper("rws_other", unclass, identity)
  on.exit(rws_unregister_wrapper("rws_other"), add = TRUE)

  # rws 0.3.0 calls XLENGTH() on it, and takes the elements by position
  methods <- registry$methods
  expect_true(is.list(methods))
  expect_identical(names(methods)[1:2], c("rws_other", "rws_item"))
  expect_identical(methods$rws_item[[1L]], "rwsalpha")
  expect_identical(methods$rws_item[[2L]](1), "declared")
  expect_identical(names(registry$extend(methods["rws_item"])), c("rws_item", "rws_other"))
  expect_identical(rws:::find_unwrap("rws_item", "rwsalpha")(1), "read")
  expect_error(rws:::find_unwrap("rws_missing", "rwsalpha"), "no wrapper registered")
})
