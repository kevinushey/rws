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
  pair <- list(wrap = wrap, unwrap = unwrap)
  list(.rws = list(wrappers = setNames(list(pair), class)))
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

  in_fresh_session({
    packed <- rws::rws_read(file, unwrap = FALSE)
    stopifnot(identical(packed, 21), !isNamespaceLoaded("rwsdeclared"))
    x <- rws::rws_read(file)
    stopifnot(isNamespaceLoaded("rwsdeclared"), !"package:rwsdeclared" %in% search())
    stopifnot(inherits(x, "rws_declared"), identical(x$value, 21), identical(x$doubled, 42))
  }, file, c(lib, .libPaths()))
})

test_that("wrap = FALSE skips discovery and methods for just this write", {
  x <- item(3)
  y <- item(4, "rws_other")
  objects <- list(x, y, x)
  plain <- rws_serialize(objects)
  looked <- FALSE
  ns <- local_namespace("rwsalpha", list())
  delayedAssign(".rws", {
    looked <- TRUE
    declare(function(x) x[[1L]], identity)$.rws
  }, assign.env = ns)
  set_wrapper("rws_other", function(x) x[[1L]], identity)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  expect_identical(rws_serialize(objects, wrap = FALSE), plain)
  rws_write(objects, file, wrap = FALSE)
  expect_identical(rws_read(file), objects)
  expect_silent(rws_save(file, list2env(list(a = x, b = objects)), wrap = FALSE))
  target <- new.env()
  rws_load(file, target)
  expect_identical(target$b, objects)
  expect_true(same_object(target$a, target$b[[1L]]))
  expect_false(looked)

  expect_identical(roundtrip(objects), list(3, 4, 3))
  expect_true(looked)
})

test_that("unwrap = FALSE keeps nested and shared values packed without warnings", {
  calls <- 0L
  unwrap <- function(value) {
    calls <<- calls + 1L
    item(value$inside)
  }
  local_namespace("rwsalpha", declare(function(x) list(inside = x[[1L]]), unwrap))
  set_wrapper("rws_other", function(x) NULL, function(x) stop("should not run"))
  inner <- item(item(1, "rws_other"))
  outer <- item(inner)
  objects <- list(outer, inner, outer)
  packed <- list(inside = NULL)
  check <- function(result) {
    expect_identical(result, list(list(inside = packed), packed, list(inside = packed)))
    expect_true(same_object(result[[1L]], result[[3L]]))
    expect_true(same_object(result[[1L]]$inside, result[[2L]]))
  }
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  for (compress in c("none", "balanced")) {
    bytes <- rws_serialize(objects, compress)
    check(rws_unserialize(bytes, unwrap = FALSE))
    rws_write(objects, file, compress)
    check(rws_read(file, unwrap = FALSE))
    rws_save(file, list2env(list(a = objects, b = inner)), compress)
    target <- new.env()
    expect_silent(loaded <- rws_load(file, target, unwrap = FALSE))
    expect_identical(loaded, c("a", "b"))
    check(target$a)
    expect_true(same_object(target$a[[2L]], target$b))
  }
  expect_identical(calls, 0L)
  expect_error(rws_unserialize(bytes), "should not run")
  expect_identical(roundtrip(item(1)), item(1))
  expect_identical(calls, 1L)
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

test_that("the session option overrides a declaration only when writing", {
  ns <- local_namespace("rwsalpha", declare(function(x) "package", identity))
  x <- item(1)
  package <- rws_serialize(x)

  pair <- list(wrap = function(x) "session", unwrap = function(x) paste(x, "here"))
  old <- options(rws = list(wrappers = list(rws_item = pair)))
  session <- rws_serialize(x)
  expect_identical(rws_unserialize(session), "session here")
  expect_identical(rws_unserialize(package), "package")

  # A wrapper for an earlier class wins even over a session wrapper.
  ns$.rws$wrappers$child <- list(wrap = function(x) "child", unwrap = identity)
  expect_identical(roundtrip(item(1, c("child", "rws_item"))), "child")

  # Neither source can stand in for the other.
  ns$.rws$wrappers$rws_item <- NULL
  expect_error(rws_unserialize(package), "no wrapper.*rws_item.*package 'rwsalpha'")
  ns$.rws <- declare(function(x) "package", identity)$.rws
  options(old)
  expect_error(rws_unserialize(session), "no wrapper.*rws_item.*'rws' option")
  expect_identical(roundtrip(x), "package")
})

test_that("only the wrappers entry supplies methods", {
  x <- item(1)
  plain <- rws_serialize(x)
  pair <- list(wrap = function(x) "session", unwrap = identity)
  ns <- local_namespace("rwsalpha", list())
  partial <- list(wrappers_extra = list(rws_item = pair))
  for (config in list(NULL, 1, list(), list(rws_item = pair), partial)) {
    ns$.rws <- config
    options(rws = config)
    expect_identical(rws_serialize(x), plain)
  }

  ns$.rws <- declare(function(x) "package", identity)$.rws
  ns$.rws$other <- 42
  expect_identical(roundtrip(x), "package")
  options(rws = list(other = 42, wrappers = list(rws_item = pair)))
  expect_identical(roundtrip(x), "session")
  expect_identical(getOption("rws")$other, 42)
})

test_that("session wrappers must be set again when reading in a fresh session", {
  file <- tempfile()
  on.exit(unlink(file))
  options(rws = list(wrappers = list(rws_item = list(wrap = unclass, unwrap = identity))))
  rws_write(item(3), file)
  in_fresh_session({
    stopifnot(identical(rws::rws_read(file, unwrap = FALSE), list(3)))
    failed <- tryCatch(rws::rws_read(file), error = conditionMessage)
    stopifnot(is.character(failed), grepl("no wrapper.*rws_item.*'rws' option", failed))
    options(rws = list(wrappers = list(rws_item = list(wrap = unclass, unwrap = identity))))
    stopifnot(identical(rws::rws_read(file), list(3)))
  }, file)
})

test_that("a class that terra has no method for is one whose wrapper fails", {
  skip_if("terra" %in% loadedNamespaces(), "terra is loaded")

  # terra before 1.8-5 has none for SpatExtent, which plain serialization
  # would restore without its data
  wrap <- function(x) if (inherits(x, "SpatRaster")) unclass(x) else stop("no method")
  local_namespace("terra", list(wrap = wrap, unwrap = function(x) list("unwrap", x)))
  expect_error(rws_serialize(item(1, "SpatExtent")), "no method")
  extent <- item(1, "SpatExtent")
  expect_identical(rws_unserialize(rws_serialize(extent, wrap = FALSE)), extent)

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  result <- with_warnings(rws_save(file, list2env(list(
    extent = item(1, "SpatExtent"),
    raster = item(1, "SpatRaster")
  ))))
  expect_identical(
    result$warnings,
    "rws: cannot wrap an object of class 'SpatExtent' in 'extent', so it was saved as it is: no method"
  )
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

  ns$.rws <- declare(function(x) "declared", identity, "SpatRaster")$.rws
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
    ns$.rws <- list(wrappers = value)
    expect_identical(rws_serialize(x), plain)
    drop_namespace("rwsalpha")
  }

  # one for a class, though, is an error when it is needed, and only then
  incomplete <- list(NULL, 1, list(), pair["wrap"], pair["unwrap"], list(wrap = 1, unwrap = 1))
  for (value in incomplete) {
    ns <- local_namespace("rwsalpha", list())
    ns$.rws <- list(wrappers = list(rws_item = value))
    expect_error(rws_serialize(x), "'rws_item' from package 'rwsalpha' lacks a 'wrap' or 'unwrap'")
    expect_identical(roundtrip(list(1)), list(1))
    drop_namespace("rwsalpha")
  }
})

test_that("a declaration without the name of a class is passed over", {
  pair <- list(wrap = function(x) "wrapped", unwrap = identity)
  wrappers <- setNames(list(pair, pair, pair), c("", "rws_item", NA))
  local_namespace("rwsalpha", list(.rws = list(wrappers = wrappers)))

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
  ns$.rws <- declare(function(x) "wrapped", identity)$.rws
  wrapped <- rws_serialize(x)

  check <- function() {
    expect_identical(rws_serialize(x), bytes)
    expect_identical(roundtrip(item(1, "rws_other")), "found")
    # what needs it says why it cannot be read
    expect_error(rws_unserialize(wrapped), "lazy-load database is corrupt")
  }
  rm(".rws", envir = ns)
  delayedAssign(".rws", fail(), ns, ns)
  check()

  # The option still works, but cannot read the package's file.
  set_wrapper("rws_item", function(x) "session", identity)
  expect_identical(roundtrip(x), "session")
  expect_error(rws_unserialize(wrapped), "lazy-load database is corrupt")
  set_wrapper("rws_item")

  # one that can is evaluated, and only once
  count <- 0L
  rm(".rws", envir = ns)
  delayedAssign(".rws", {
    count <- count + 1L
    declare(function(x) "wrapped", identity)$.rws
  }, environment(), ns)
  expect_identical(roundtrip(x), "wrapped")
  expect_identical(roundtrip(x), "wrapped")
  expect_identical(count, 1L)
})

test_that("an active binding is not a declaration", {
  # it could be another list each time it is looked at
  count <- 0L
  wrappers <- function() {
    count <<- count + 1L
    declare(function(x) "wrapped", identity)$.rws
  }
  ns <- local_namespace("rwsalpha", declare(function(x) "wrapped", identity))
  x <- item(1)
  wrapped <- rws_serialize(x)
  rm(".rws", envir = ns)
  plain <- rws_serialize(x)

  makeActiveBinding(".rws", wrappers, ns)
  expect_identical(rws_serialize(x), plain)
  expect_error(rws_unserialize(wrapped), "'.rws' in package 'rwsalpha' is an active binding")
  expect_identical(count, 0L)
})

test_that("the reader requires the package declaration that wrote the file", {
  ns <- local_namespace("rwsalpha", declare(unclass, identity))
  bytes <- rws_serialize(item(1))
  rm(".rws", envir = ns)
  expect_error(rws_unserialize(bytes), "no wrapper.*rws_item.*package 'rwsalpha'")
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
    result <- with_warnings(rws_save(file, workspace, mode))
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
  result <- with_warnings(rws_save(file, workspace))
  expect_identical(dead, 2L)
  expect_identical(sub(".* in '(.*)', so .*", "\\1", result$warnings), c("again", "nested"))

  # the file is in place before a warning can become an error
  old <- options(warn = 2)
  on.exit(options(old), add = TRUE)
  unlink(file)
  # not expect_error(), which keeps a warning from becoming an error
  condition <- tryCatch(rws_save(file, workspace), error = identity)
  expect_s3_class(condition, "error")
  expect_match(conditionMessage(condition), "'again', so it was saved as it is")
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
    result <- with_warnings(rws_load(files[[1L]], target))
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
  rm(".rws", envir = ns)
  check("no wrapper")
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
  result <- with_warnings(rws_save(file, list2env(list(a = first, b = item(1, "rws_other")))))
  expect_identical(
    result$warnings,
    "rws: cannot wrap an object of class 'rws_item' in 'a', so it was saved as it is: but not this"
  )
  target <- new.env()
  rws_load(file, target)
  expect_identical(target$a, structure(list("found"), class = "rws_item"))
  expect_identical(target$b, "found")
})

test_that("the outer method runs in either read order when an inner wrapper fails", {
  outer <- function(value) {
    calls <<- calls + 1L
    item(value$inside, "rws_outer")
  }
  wrappers <- list(
    rws_item = list(
      wrap = function(x) list(packed = x[[1L]]),
      unwrap = function(value) stop("not now")
    ),
    rws_outer = list(wrap = function(x) list(inside = x[[1L]]), unwrap = outer)
  )
  local_namespace("rwsalpha", list(.rws = list(wrappers = wrappers)))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  # 'a' is read before 'held' and 'z' after it. Either the inner object
  # itself or a list containing it can be shared with another variable.
  inner <- item(1)
  shared <- list(inner)
  packed <- list(packed = 1)
  cases <- list(
    list(workspace = list(held = item(inner, "rws_outer")), inside = packed),
    list(workspace = list(a = inner, held = item(inner, "rws_outer")), inside = packed),
    list(workspace = list(a = shared, held = item(shared, "rws_outer")), inside = list(packed)),
    list(workspace = list(held = item(shared, "rws_outer"), z = shared), inside = list(packed))
  )
  for (case in cases) {
    calls <- 0L
    rws_save(file, list2env(case$workspace))
    target <- new.env()
    result <- with_warnings(rws_load(file, target))
    expect_identical(calls, 1L)
    expect_identical(target$held, item(case$inside, "rws_outer"))
    expect_identical(length(result$warnings), 1L)
    first <- names(case$workspace)[[1L]]
    expect_match(result$warnings, sprintf("class 'rws_item' in '%s'.*: not now", first))
  }

  # A session wrapper can reject the packed value with its own error.
  strict <- function(value) {
    if (!inherits(value$inside, "rws_item"))
      stop("need the original")
    outer(value)
  }
  set_wrapper("rws_outer", wrappers$rws_outer$wrap, strict)
  rws_save(file, list2env(list(held = item(inner, "rws_outer"))))
  target <- new.env()
  result <- with_warnings(rws_load(file, target))
  expect_identical(target$held, list(inside = packed))
  expect_identical(length(result$warnings), 2L)
  expect_match(result$warnings[[1L]], "class 'rws_item' in 'held'.*: not now")
  expect_match(result$warnings[[2L]], "class 'rws_outer' in 'held'.*: need the original")
})

test_that("a workspace is not loaded if R needs an object that cannot be unwrapped", {
  broken <- TRUE
  packed <- global_fn(function() stop("called"))
  wrap <- function(x) {
    if (is.environment(x))
      new.env(parent = emptyenv())
    else if (is.pairlist(x))
      pairlist(x = 1)
    else
      packed
  }
  unwrap <- function(value) {
    if (broken)
      stop("not now")
    if (is.pairlist(value))
      return(structure(value, class = "rws_item"))
    if (is.function(value))
      return(structure(global_fn(function() "active"), class = "rws_item"))
    structure(list2env(list(k = 1), parent = globalenv()), class = "rws_item")
  }
  local_namespace("rwsalpha", declare(wrap, unwrap))

  # what it is wrapped as is of the type that R needs, each time
  e <- structure(list2env(list(k = 1), parent = globalenv()), class = "rws_item")
  fun <- eval(quote(function() k), e)
  promises <- new.env(parent = emptyenv())
  delayedAssign("delayed", k, e, promises)
  frame <- evalq(environment(), pairlist(1, x = 2), baseenv())
  delayedAssign("delayed", k, e, frame)
  active <- structure(global_fn(function() "active"), class = "rws_item")
  bound <- new.env(parent = emptyenv())
  makeActiveBinding("act", active, bound)
  cells <- evalq(environment(), pairlist(1, x = 2), baseenv())
  makeActiveBinding("act", active, cells)
  formals <- structure(pairlist(x = 1), class = "rws_item")
  # structure() would make an ordinary vector of it
  deferred <- as.character(1:10)
  attr(deferred, "note") <- e

  cases <- list(
    list(a = 1, needs = fun, role = "an environment"),
    list(a = 1, needs = new.env(parent = e), role = "an environment"),
    list(a = 1, needs = promises, role = "an environment"),
    list(a = 1, needs = frame, role = "an environment"),
    list(a = 1, needs = list(1, fun), role = "an environment"),
    # after a variable that has it as a value
    list(a = e, needs = fun, role = "an environment"),
    list(a = 1, needs = compiler::compile(as.call(list(fun))), role = "a part of compiled code or of an ALTREP vector"),
    # an attribute of one is written as compiled code is
    list(a = 1, needs = deferred, role = "a part of compiled code or of an ALTREP vector"),
    list(a = 1, needs = bound, role = "the function of an active binding"),
    list(a = 1, needs = cells, role = "the function of an active binding"),
    list(a = 1, needs = eval(call("function", formals, quote(x))), role = "the formals of a function")
  )
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  # the wrapper's error is in the message; the error is the library's
  rws_error <- c("rws_error", "error", "condition")
  check <- function(workspace, role) {
    broken <<- TRUE
    suppressWarnings(rws_save(file, workspace, force = FALSE))
    target <- list2env(list(old = 1))
    message <- paste0("cannot load 'needs', which needs an object of class 'rws_item' as ", role, ".*: not now")
    expect_error(rws_load(file, target), message)
    expect_identical(class(tryCatch(rws_load(file, target), error = identity)), rws_error)
    expect_identical(ls(target), "old")

    broken <<- FALSE
    message <- paste0("cannot load 'needs' with unwrapping disabled.*'rws_item'.*", role)
    expect_error(rws_load(file, target, unwrap = FALSE), message)
    expect_identical(class(tryCatch(rws_load(file, target, unwrap = FALSE), error = identity)), rws_error)
    expect_identical(ls(target), "old")
    expect_silent(rws_load(file, target))
    expect_identical(ls(target), sort(c("old", ls(workspace))))
  }
  for (case in cases)
    check(list2env(case[c("a", "needs")]), case$role)

  # as variables of the workspace itself
  workspace <- list2env(list(a = 1))
  delayedAssign("needs", k, e, workspace)
  check(workspace, "an environment")
  workspace <- list2env(list(a = 1))
  makeActiveBinding("needs", active, workspace)
  check(workspace, "the function of an active binding")

  # where any value does, it is a value
  broken <- TRUE
  rws_save(file, list2env(list(a = 1, z = e, f = active)))
  target <- new.env()
  result <- with_warnings(rws_load(file, target))
  expect_identical(length(result$warnings), 2L)
  expect_identical(target$f, packed)
  expect_identical(typeof(target$z), "environment")
})

test_that("a single object can also require the original value when unwrapping is disabled", {
  # A packed environment is still an environment, but it could bind different names.
  e <- structure(new.env(), class = "rws_item")
  f <- eval(quote(function() x), e)
  local_namespace("rwsalpha", declare(function(x) new.env(parent = emptyenv()), identity))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  message <- "unwrapping disabled.*'rws_item'.*an environment"
  for (object in list(f, list(e, f))) {
    rws_write(object, file)
    expect_error(rws_read(file, unwrap = FALSE), message)
    bytes <- rws_serialize(object)
    expect_error(rws_unserialize(bytes, unwrap = FALSE), message)
  }
})

test_that("a damaged file is told from an object that could not be unwrapped", {
  # NULL is what the closure below gets for its environment as well
  unwrapped <- FALSE
  unwrap <- function(value) {
    if (!unwrapped)
      stop("not now")
    NULL
  }
  local_namespace("rwsalpha", declare(function(x) NULL, unwrap))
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

  # the missing argument is no environment
  bytes[at + 4L] <- as.raw(0x02)
  writeBin(redigest(bytes), file)
  target <- new.env()
  expect_error(rws_load(file, target), "invalid closure environment")
  expect_identical(ls(target), character())

  # NULL is what C code can leave a function with, and not here what 'a'
  # was wrapped as: the function is read as unserialize() reads it, and
  # only 'a' could not be unwrapped
  bytes[at + 4L] <- as.raw(0x00)
  writeBin(redigest(bytes), file)
  result <- with_warnings(rws_load(file, target))
  expect_identical(length(result$warnings), 1L)
  expect_null(target$a)
  expect_true(same_object(environment(target$f), baseenv()))

  # the environment of a function that was wrapped as NULL is still needed
  e <- structure(new.env(), class = "rws_item")
  rws_save(file, list2env(list(f = eval(quote(function() x), e))), "none")
  target <- new.env()
  expect_error(rws_load(file, target), "needs an object of class 'rws_item' as .*: not now")
  expect_identical(ls(target), character())

  # and NULL that it is unwrapped as is no environment either
  unwrapped <- TRUE
  expect_error(rws_load(file, target), "invalid closure environment")
  expect_identical(ls(target), character())
})

test_that("what an object was wrapped as is saved again as any other", {
  local_namespace("rwsalpha", declare(function(x) list(packed = x[[1L]]), function(value) stop("not now")))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, list2env(list(x = item(1))))

  target <- new.env()
  with_warnings(rws_load(file, target))
  expect_silent(rws_save(file, target))
  again <- new.env()
  expect_silent(rws_load(file, again))
  expect_identical(again$x, list(packed = 1))
})

test_that("programs that embed an earlier rws find the same wrappers", {
  registry <- rws:::wrapper_registry
  local_namespace("rwsalpha", declare(function(x) "declared", function(x) "read"))
  set_wrapper("rws_other", unclass, identity)

  # rws 0.3.0 calls XLENGTH() on it, and takes the elements by position
  methods <- registry$methods
  expect_true(is.list(methods))
  own <- c("rws_item", "rws_other")
  expect_identical(intersect(names(methods), own), c("rws_other", "rws_item"))
  expect_identical(methods$rws_other[[1L]], "")
  expect_identical(rws:::find_unwrap("rws_other", "")(1), 1)
  expect_identical(methods$rws_item[[1L]], "rwsalpha")
  expect_identical(methods$rws_item[[2L]](1), "declared")
  extended <- names(registry$extend(methods["rws_item"]))
  expect_identical(intersect(extended, own), own)
  expect_identical(rws:::find_unwrap("rws_item", "rwsalpha")(1), "read")
  expect_error(rws:::find_unwrap("rws_missing", "rwsalpha"), "no wrapper")
})
