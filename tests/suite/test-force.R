test_that("a workspace is saved with the values of its promises", {
  file <- tempfile()
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    source <- list2env(list(value = 42, evaluated = character()), parent = baseenv())
    workspace <- new.env(parent = globalenv())
    delayedAssign("x", { evaluated <- c(evaluated, "x"); value }, source, workspace)
    delayedAssign(".hidden", { evaluated <- c(evaluated, ".hidden"); value + 1 }, source, workspace)
    lockBinding("x", workspace)

    # once each, in the order of their names, and not again by a second save
    expect_silent(rws_save(file, workspace, mode))
    expect_identical(source$evaluated, c(".hidden", "x"))
    expect_silent(rws_save(file, workspace, mode))
    expect_identical(source$evaluated, c(".hidden", "x"))

    target <- new.env()
    expect_identical(rws_load(file, target), c(".hidden", "x"))
    expect_true(is.call(eval(quote(substitute(x)), target)))
    expect_identical(target$x, 42)
    expect_identical(target$.hidden, 43)
    expect_true(bindingIsLocked("x", target))
    expect_identical(source$evaluated, c(".hidden", "x"))
  }
})

test_that("a dataset from data() outlives its package's files", {
  # as data() leaves one: a promise to read a lazy-load database. Another
  # session writes the database, as one does when a package is installed:
  # R keeps the compressor that it writes one with for as long as it runs,
  # in a block that valgrind reports as possibly lost (#627).
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  database <- file.path(dir, "Rdata")
  in_fresh_session(tools:::makeLazyLoadDB(list2env(list(things = letters)), file), database)
  attach_promise <- function() {
    workspace <- new.env()
    lazyLoad(database, workspace)
    workspace
  }
  forced <- attach_promise()
  unforced <- attach_promise()

  files <- file.path(dir, c("forced.rws", "unforced.rws"))
  rws_save(files[[1L]], forced)
  rws_save(files[[2L]], unforced, force = FALSE)
  unlink(paste0(database, c(".rdb", ".rdx")))
  # R keeps what it has read of a small one
  .Internal(lazyLoadDBflush(paste0(database, ".rdb")))

  target <- new.env()
  rws_load(files[[1L]], target)
  expect_identical(target$things, letters)
  rws_load(files[[2L]], target)
  expect_error(suppressWarnings(target$things))
})

test_that("promises are left alone with force = FALSE, and by the other writers", {
  workspace <- new.env(parent = globalenv())
  delayedAssign("x", stop("forced"), assign.env = workspace)

  files <- c(tempfile(), tempfile())
  on.exit(unlink(files))
  expect_silent(rws_save(files[[1L]], workspace, force = FALSE))
  expect_silent(rws_write(workspace, files[[2L]]))
  expect_silent(bytes <- rws_serialize(workspace))
  expect_false(has_feature(bytes, "promise_state"))

  target <- new.env()
  rws_load(files[[1L]], target)
  expect_error(target$x, "forced")
  expect_error(rws_read(files[[2L]])$x, "forced")
})

test_that("only promises bound in the workspace itself are evaluated", {
  workspace <- new.env(parent = globalenv())
  workspace$nested <- new.env(parent = globalenv())
  delayedAssign("x", stop("nested"), assign.env = workspace$nested)
  workspace$dots <- eval(quote((function(...) environment())(stop("dots"))), globalenv())
  workspace$fn <- eval(quote((function(x) function() x)(stop("closure"))), globalenv())
  makeActiveBinding("active", global_fn(function() stop("called")), workspace)

  file <- tempfile()
  on.exit(unlink(file))
  expect_silent(rws_save(file, workspace))

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  expect_error(target$nested$x, "nested")
  expect_error(eval(quote(..1), target$dots), "dots")
  expect_error(target$fn(), "closure")
  expect_error(target$active, "called")
})

test_that("what promises do to the workspace is saved", {
  workspace <- new.env(parent = globalenv())
  workspace$changed <- "before"
  workspace$removed <- "before"
  delayedAssign("b_removed", stop("removed before its turn"), assign.env = workspace)
  delayedAssign(
    "a",
    {
      rm("removed", "b_removed", envir = workspace)
      workspace$added <- "after"
      workspace$changed <- "after"
      delayedAssign("later", stop("not evaluated"), assign.env = workspace)
      c
    },
    eval.env = list2env(list(workspace = workspace), parent = workspace),
    assign.env = workspace
  )
  delayedAssign("c", "evaluated by another", assign.env = workspace)

  file <- tempfile()
  on.exit(unlink(file))
  expect_silent(rws_save(file, workspace))

  target <- new.env()
  expect_identical(rws_load(file, target), c("a", "added", "c", "changed", "later"))
  expect_identical(target$a, "evaluated by another")
  expect_identical(target$added, "after")
  expect_identical(target$changed, "after")
  expect_error(target$later, "not evaluated")
})

test_that("a promise that fails is saved unevaluated, with a warning", {
  workspace <- new.env(parent = globalenv())
  workspace$ready <- FALSE
  for (name in c("bad", "worse"))
    eval(bquote(delayedAssign(.(name), if (ready) 42 else stop(.(name)), workspace, workspace)))
  delayedAssign("good", 1 + 1, assign.env = workspace)

  file <- tempfile()
  on.exit(unlink(file))
  result <- with_warnings(rws_save(file, workspace))
  expect_null(result$value)
  expect_identical(
    result$warnings,
    c(
      "rws: cannot evaluate 'bad': bad",
      "rws: cannot evaluate 'worse': worse"
    )
  )

  target <- new.env(parent = globalenv())
  expect_identical(rws_load(file, target), c("bad", "good", "ready", "worse"))
  expect_identical(target$good, 2)
  target$ready <- TRUE
  expect_warning(value <- target$bad, "restarting interrupted promise evaluation")
  expect_identical(value, 42)
})

test_that("a shadowed name does not retry a failed default", {
  file <- tempfile()
  on.exit(unlink(file))
  f <- as.function(alist(
    x = { attempts <- attempts + 1L; if (attempts == 1L) stop("first"); 42L },
    x = 10L,
    environment()
  ), envir = globalenv())
  frame <- f()
  frame$attempts <- 0L
  result <- with_warnings(rws_save(file, frame))
  expect_identical(frame$attempts, 1L)
  expect_length(result$warnings, 1L)

  target <- new.env(hash = FALSE, parent = baseenv())
  expect_identical(rws_load(file, target), c("attempts", "x", "x"))
  expect_identical(target$attempts, 1L)
  expect_warning(value <- target$x, "restarting interrupted promise evaluation")
  expect_identical(value, 42L)
  expect_identical(target$attempts, 2L)
  rm(x, envir = target)
  expect_identical(target$x, 10L)
})

test_that("the warning for a promise that removed itself reports only the failure", {
  file <- tempfile()
  on.exit(unlink(file))
  workspace <- new.env(parent = baseenv())
  delayedAssign("x", { rm(x); stop("removed") }, workspace, workspace)
  result <- with_warnings(rws_save(file, workspace))
  expect_identical(result$warnings, "rws: cannot evaluate 'x': removed")
  expect_identical(rws_load(file, new.env()), character())
})

test_that("the warning for a promise comes once the file is in place", {
  workspace <- list2env(list(x = 42))
  delayedAssign("bad", stop("boom"), assign.env = workspace)

  file <- tempfile()
  on.exit(unlink(file))
  old <- options(warn = 2)
  on.exit(options(old), add = TRUE)
  # not expect_error(), which keeps a warning from becoming an error
  message <- tryCatch(rws_save(file, workspace), error = conditionMessage)
  expect_match(message, "cannot evaluate 'bad'.*boom")

  target <- new.env()
  rws_load(file, target)
  expect_identical(target$x, 42)
})

test_that("an error without a usable message does not end the save", {
  # signalCondition() asks for the message too, and gets one
  asked <- 0
  registerS3method("conditionMessage", "rws_no_message", function(c) {
    asked <<- asked + 1
    if (asked > 1)
      stop("no message")
    "unused"
  }, baseenv())
  condition <- function(message, class = NULL) {
    structure(class = c(class, "error", "condition"), list(message = message, call = NULL))
  }
  bytes <- rawToChar(as.raw(255))
  Encoding(bytes) <- "bytes"
  conditions <- list(
    simpleError(bytes),
    condition(1),
    condition(character()),
    condition(NA_character_),
    condition("unused", "rws_no_message")
  )

  file <- tempfile()
  on.exit(unlink(file))
  for (cnd in conditions) {
    workspace <- list2env(list(x = 42))
    eval(bquote(delayedAssign("bad", signalCondition(.(cnd)), assign.env = workspace)))
    expect_warning(
      rws_save(file, workspace),
      "cannot evaluate 'bad': the error has no message$"
    )
    target <- new.env()
    expect_identical(rws_load(file, target), c("bad", "x"))
  }
})

test_that("an interrupt in a promise ends the save and leaves the file alone", {
  workspace <- list2env(list(x = "new"))
  interrupt <- structure(class = c("interrupt", "condition"), list(message = "", call = NULL))
  delayedAssign("p", signalCondition(interrupt), assign.env = workspace)

  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  file <- file.path(dir, "workspace.rws")
  rws_write("old", file)
  result <- tryCatch(rws_save(file, workspace), interrupt = function(cnd) "interrupted")
  expect_identical(result, "interrupted")
  expect_identical(rws_read(file), "old")
  expect_identical(list.files(dir), "workspace.rws")
})

test_that("a promise that changes the working directory does not move the file", {
  dirs <- normalizePath(c(tempfile(), tempfile()), mustWork = FALSE)
  for (dir in dirs) {
    dir.create(dir)
    rws_write("old", file.path(dir, "workspace.rws"))
  }
  old <- setwd(dirs[[1L]])
  on.exit({
    setwd(old)
    unlink(dirs, recursive = TRUE)
  })

  workspace <- new.env()
  delayedAssign("x", { setwd(dirs[[2L]]); 42 }, assign.env = workspace)
  rws_save("workspace.rws", workspace)

  target <- new.env()
  rws_load(file.path(dirs[[1L]], "workspace.rws"), target)
  expect_identical(target$x, 42)
  expect_identical(rws_read(file.path(dirs[[2L]], "workspace.rws")), "old")
  expect_identical(list.files(dirs), c("workspace.rws", "workspace.rws"))
})

test_that("nothing is evaluated for a file that cannot be written", {
  workspace <- new.env()
  delayedAssign("x", stop("forced"), assign.env = workspace)
  expect_error(rws_save(file.path(tempfile(), "workspace.rws"), workspace), "cannot open")
  expect_false(has_feature(rws_serialize(workspace), "promise_state"))
})

test_that("a promise under evaluation is saved as it is", {
  file <- tempfile()
  on.exit(unlink(file))
  f <- global_fn(function(file, x = rws::rws_save(file, environment())) {
    x
    "done"
  })
  result <- with_warnings(f(file))
  expect_identical(result$value, "done")
  expect_length(result$warnings, 1L)
  expect_match(result$warnings, "cannot evaluate 'x'.*promise already under evaluation")

  target <- new.env()
  expect_identical(rws_load(file, target), c("file", "x"))
  expect_identical(target$file, file)
  expect_error(target$x, "promise already under evaluation")
})

test_that("the arguments of a call are evaluated, but not those in dots", {
  seen <- new.env(parent = baseenv())
  see <- function(name, value) {
    assign(name, TRUE, envir = seen)
    value
  }
  frame <- (function(given, omitted, default = see("default", given * 2), ...) environment())(
    see("given", 21), , , see("dots", 1)
  )

  file <- tempfile()
  on.exit(unlink(file))
  expect_silent(rws_save(file, frame))
  expect_identical(ls(seen), c("default", "given"))

  target <- new.env()
  rws_load(file, target)
  expect_identical(target$given, 21)
  expect_identical(target$default, 42)
  expect_true(eval(quote(missing(omitted)), target))
  expect_true(eval(quote(missing(default)), target))
  expect_identical(eval(quote(..1), target), 1)
})

test_that("nothing is evaluated for a call with an argument that is not valid", {
  workspace <- new.env()
  delayedAssign("x", stop("forced"), assign.env = workspace)

  file <- tempfile()
  for (force in list(NA, NULL, 1, "TRUE", c(TRUE, TRUE), logical()))
    expect_error(rws_save(file, workspace, force = force), "'force' must be TRUE or FALSE")
  expect_error(rws_save(file, workspace, "smallest"), "'compress' must be")
  expect_false(file.exists(file))
  expect_false(has_feature(rws_serialize(workspace), "promise_state"))
})
