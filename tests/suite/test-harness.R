# What the harness does when a test goes wrong, which the other tests only
# reach by mistake.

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
