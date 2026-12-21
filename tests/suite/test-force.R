# The value of 'expr', and the message of each warning it gives, in order.
with_warnings <- function(expr) {
  messages <- character()
  value <- withCallingHandlers(expr, warning = function(cnd) {
    messages <<- c(messages, conditionMessage(cnd))
    invokeRestart("muffleWarning")
  })
  list(value = value, warnings = messages)
}

test_that("a workspace is saved with the values of its promises", {
  source <- list2env(list(value = 42, count = 0), parent = baseenv())
  workspace <- new.env(parent = globalenv())
  delayedAssign("x", { count <- count + 1; value }, eval.env = source, assign.env = workspace)
  delayedAssign(".hidden", value + 1, eval.env = source, assign.env = workspace)
  lockBinding("x", workspace)

  file <- tempfile()
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    expect_silent(rws_save(file, workspace, mode))
    expect_identical(source$count, 1)

    # the reader makes a promise that has its value, and evaluates nothing
    target <- new.env()
    expect_identical(rws_load(file, target), c(".hidden", "x"))
    expect_identical(eval(quote(substitute(.hidden)), target), quote(value + 1))
    expect_identical(target$x, 42)
    expect_identical(target$.hidden, 43)
    expect_true(bindingIsLocked("x", target))
  }
  expect_identical(source$count, 1)
})

test_that("a dataset from data() outlives its package's files", {
  # as data() leaves one: a promise to read a lazy-load database
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  database <- file.path(dir, "Rdata")
  tools:::makeLazyLoadDB(list2env(list(things = letters)), database)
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
  expect_identical(rws_load(file, target), c("a", "added", "c", "changed"))
  expect_identical(target$a, "evaluated by another")
  expect_identical(target$added, "after")
  expect_identical(target$changed, "after")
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
      "rws: cannot evaluate 'bad', so it was saved unevaluated: bad",
      "rws: cannot evaluate 'worse', so it was saved unevaluated: worse"
    )
  )

  target <- new.env(parent = globalenv())
  expect_identical(rws_load(file, target), c("bad", "good", "ready", "worse"))
  expect_identical(target$good, 2)
  target$ready <- TRUE
  expect_warning(value <- target$bad, "restarting interrupted promise evaluation")
  expect_identical(value, 42)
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

test_that("an error whose message is not a string does not end the save", {
  file <- tempfile()
  on.exit(unlink(file))
  for (message in list(1, character(), NA_character_)) {
    workspace <- list2env(list(x = 42))
    local({
      condition <- structure(class = c("error", "condition"), list(message = message, call = NULL))
      delayedAssign("bad", signalCondition(condition), assign.env = workspace)
    })
    expect_warning(
      rws_save(file, workspace),
      "cannot evaluate 'bad', so it was saved unevaluated: the error has no message$"
    )
    target <- new.env()
    expect_identical(rws_load(file, target), c("bad", "x"))
  }
})

test_that("an interrupt in a promise ends the save and leaves the file alone", {
  workspace <- list2env(list(x = "new"))
  interrupt <- structure(class = c("interrupt", "condition"), list(message = "", call = NULL))
  delayedAssign("p", signalCondition(interrupt), assign.env = workspace)

  file <- tempfile()
  on.exit(unlink(file))
  rws_write("old", file)
  result <- tryCatch(rws_save(file, workspace), interrupt = function(cnd) "interrupted")
  expect_identical(result, "interrupted")
  expect_identical(rws_read(file), "old")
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
})

test_that("the arguments of a call are saved with their values", {
  file <- tempfile()
  on.exit(unlink(file))
  f <- global_fn(function(given, omitted, default = given * 2) {
    rws::rws_save(get("file", parent.frame()), environment())
  })
  local({
    base <- 20
    expect_silent(f(base + 1))
  })

  target <- new.env()
  rws_load(file, target)
  expect_identical(target$given, 21)
  expect_identical(target$default, 42)
  expect_true(eval(quote(missing(omitted)), target))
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
