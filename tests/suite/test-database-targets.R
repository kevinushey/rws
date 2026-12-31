test_that("a database load target is refused before reading or assigning bindings", {
  file <- tempfile()
  on.exit(unlink(file))
  unwrapped <- 0L
  set_wrapper("database_probe", unclass, function(x) {
    unwrapped <<- unwrapped + 1L
    x
  })
  source <- list2env(list(a = 1, b = structure(2, class = "database_probe")))
  refused <- "cannot load into a user-defined database environment"
  target <- database_env()
  assignments <- database_assignments()

  for (mode in c("none", "fast", "balanced", "compact")) {
    rws_save(file, source, compress = mode)
    condition <- tryCatch(rws_load(file, target), error = identity)
    expect_s3_class(condition, "rws_error")
    expect_match(conditionMessage(condition), refused)
    expect_identical(database_assignments(), assignments)
    expect_identical(unwrapped, 0L)
    expect_identical(ls(target), character())
  }

  # HASHTAB identifies a database even if its class was removed.
  class(target) <- NULL
  expect_error(rws_load(file, target), refused)
  expect_identical(database_assignments(), assignments)
  expect_identical(unwrapped, 0L)
})

test_that("a database load target is refused without HASHTAB or an input file", {
  .Call(rws:::r_rws_hide_internals, "HASHTAB")
  on.exit(.Call(rws:::r_rws_restore_internals, "HASHTAB"))

  target <- database_env()
  assignments <- database_assignments()
  expect_error(rws_load(tempfile(), target), "cannot load into a user-defined database environment")
  expect_identical(database_assignments(), assignments)
})
