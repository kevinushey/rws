# What the harness and the helpers that scope environment variables do in
# the cases that the other tests reach only by mistake.

test_that("a test that leaves a variable of the package changed fails, and the variable is put back", {
  scope_envvars("RWS_HARNESS_SET", RWS_HARNESS_KEPT = "kept")

  # The failure of the test within is taken back out of what the run
  # records, with the name of this test.
  outer <- mget(c("test", "passed", "failures"), envir = state)
  test_that("leaks", {
    Sys.setenv(RWS_HARNESS_SET = "set")
    Sys.unsetenv("RWS_HARNESS_KEPT")
  })
  failures <- state$failures[seq_along(state$failures) > length(outer$failures)]
  list2env(outer, envir = state)

  expect_identical(failures, paste0(state$file, ": leaks: left changed: RWS_HARNESS_KEPT, RWS_HARNESS_SET"))
  expect_true(is.na(Sys.getenv("RWS_HARNESS_SET", NA)))
  expect_identical(Sys.getenv("RWS_HARNESS_KEPT"), "kept")
})

test_that("a run names each file before it runs it", {
  dir <- tempfile("suite")
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE), add = TRUE)

  writeLines("", file.path(dir, "helper.R"))
  for (name in c("a", "b", "c"))
    writeLines(sprintf('writeLines("in %s")', name), file.path(dir, sprintf("test-%s.R", name)))

  # The run within keeps its counts where this one does: put this one's
  # back, even if the run within fails, or the failures before it are lost.
  outer <- mget(ls(state), envir = state)
  output <- tryCatch(
    utils::capture.output(passed <- run_suite(dir, "a|c")),
    finally = {
      rm(list = ls(state), envir = state)
      list2env(outer, envir = state)
    }
  )

  expect_true(passed)
  expect_identical(output, c("helper.R", "test-a.R", "in a", "test-c.R", "in c", "0 passed, 0 failed, 0 skipped"))
})

test_that("scopes put back what was set and unset what was not, last scope first", {
  scope_envvars("RWS_HARNESS_UNSET", RWS_HARNESS_SET = "before", RWS_PREDICT = "before")
  switches <- Sys.getenv(compression_switches, unset = NA_character_, names = TRUE)

  # Two scopes of one frame over the same variables, which end on an error.
  # The second saw what the first had set.
  f <- function() {
    scope_compression_test(on = "RWS_PREDICT", RWS_HARNESS_SET = "first", RWS_HARNESS_UNSET = "first")
    expect_true(is.na(Sys.getenv("RWS_PREDICT", NA)))
    expect_identical(Sys.getenv("RWS_QR"), "0")

    scope_envvars("RWS_HARNESS_SET", RWS_HARNESS_UNSET = "second")
    expect_true(is.na(Sys.getenv("RWS_HARNESS_SET", NA)))
    expect_identical(Sys.getenv("RWS_HARNESS_UNSET"), "second")

    stop("the scopes end")
  }
  expect_error(f(), "the scopes end")

  expect_identical(Sys.getenv(compression_switches, unset = NA_character_, names = TRUE), switches)
  expect_identical(Sys.getenv("RWS_PREDICT"), "before")
  expect_identical(Sys.getenv("RWS_HARNESS_SET"), "before")
  expect_true(is.na(Sys.getenv("RWS_HARNESS_UNSET", NA)))
})

test_that("the package has none of the routines of the suite's own library", {
  package <- names(getDLLRegisteredRoutines("rws")$.Call)
  expect_true(length(package) > 0L)

  # a routine that needs nothing of rws is in suite/helper.c, and not both
  expect_identical(intersect(sub("^r_rws_", "", package), names(native_routines())), character())
})

test_that("the package's routines for tests check what they are given", {
  env <- new.env()
  delayedAssign("promise", 1, assign.env = env)
  block <- as.raw(rep(1:16, 256))
  expect_true(.Call(rws:::r_rws_same_promise, "promise", env, env))

  # the library's own functions do not: a number was a segfault here
  for (value in list(1, NULL, character(), "env", list(env))) {
    expect_error(.Call(rws:::r_rws_same_promise, "promise", value, env), "'x' must be an environment")
    expect_error(.Call(rws:::r_rws_same_promise, "promise", env, value), "'y' must be an environment")
    expect_error(.Call(rws:::r_rws_same_promise, "none", env, value), "'y' must be an environment")
    expect_error(.Call(rws:::r_rws_unbind_cell, value, "promise"), "'env' must be an environment")
  }
  for (value in list(1, NULL, character(), NA_character_, c("promise", "promise"))) {
    expect_error(.Call(rws:::r_rws_same_promise, value, env, env), "'name' must be a single string")
    expect_error(.Call(rws:::r_rws_unbind_cell, env, value), "'name' must be a single string")
    expect_error(.Call(rws:::r_rws_without_environment, value, NULL), "'type' must be a single string")
    expect_error(.Call(rws:::r_rws_find_unwrap, value, "rws"), "'class' must be a single string")
    expect_error(.Call(rws:::r_rws_find_unwrap, "none", value), "'package' must be a single string")
  }
  for (value in list(1, NULL, list("HASHTAB"))) {
    expect_error(.Call(rws:::r_rws_hide_internals, value), "'names' must be a character vector")
    expect_error(.Call(rws:::r_rws_restore_internals, value), "'names' must be a character vector")
  }
  for (value in list(-1, -0.5, NA, NULL)) {
    expect_error(.Call(rws:::r_rws_replayed, 1, TRUE, value), "'limit' must be a count")
    expect_error(.Call(rws:::r_rws_match_after, block, value), "'count' must be a count")
  }
  for (value in list(1, NULL, integer(2^16 + 1))) {
    expect_error(.Call(rws:::r_rws_pack, value, 0L), "'x' must be an integer vector of at most a block")
    expect_error(.Call(rws:::r_rws_unpack, raw(), value, 0L), "'x' must be an integer vector of at most a block")
  }
  for (value in c(0L, 5L, NA))
    expect_error(.Call(rws:::r_rws_logarithms, 1, value), "'function' must be from 1 to 4")
  # which would not have ended
  expect_error(.Call(rws:::r_rws_match_after, block, Inf), "'count' must be a count")
})
