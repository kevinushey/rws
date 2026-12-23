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

test_that("R finds the suite's ALTREP classes only in a process that has made a vector of one", {
  file <- tempfile()
  on.exit(unlink(file))
  # R writes the global environment by name: the process that reads the
  # file hands its own to the class's Unserialize method.
  saveRDS(list(fresh_state(1:3), changing_state(globalenv())), file)
  expect_true(is_altrep(unserialize(serialize(fresh_state(1:3), NULL))))

  # R loads the package that a stream names to look for a class, and makes
  # an empty vector of a class that it does not find. changing_state's
  # method would have set value[100] to -1.
  in_fresh_session({
    value <- as.double(1:200)
    warnings <- character()
    x <- withCallingHandlers(readRDS(file), warning = function(cnd) {
      warnings <<- c(warnings, conditionMessage(cnd))
      invokeRestart("muffleWarning")
    })

    stopifnot(
      isNamespaceLoaded("rws"),
      identical(x, list(integer(), integer())),
      identical(value, as.double(1:200)),
      length(warnings) == 2L,
      grepl("fresh_state", warnings[1L], fixed = TRUE),
      grepl("changing_state", warnings[2L], fixed = TRUE)
    )
  }, file)
})
