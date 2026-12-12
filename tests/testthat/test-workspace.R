test_that("a workspace round-trips through a file", {
  workspace <- new.env(parent = globalenv())
  workspace$x <- runif(100)
  workspace$y <- workspace$x
  workspace$.hidden <- "a"
  workspace$f <- function() length(x)
  environment(workspace$f) <- workspace

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  expect_invisible(rws_save(file, workspace))

  target <- new.env(parent = globalenv())
  names <- rws_load(file, target)
  expect_setequal(names, c("x", "y", ".hidden", "f"))
  expect_identical(target$x, workspace$x)
  expect_identical(target$.hidden, "a")
  expect_true(same_object(target$x, target$y))
})

test_that("references to the saved environment follow the load", {
  workspace <- new.env(parent = globalenv())
  workspace$value <- 1
  workspace$f <- function() value
  environment(workspace$f) <- workspace
  workspace$self <- workspace

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  expect_true(same_object(environment(target$f), target))
  expect_true(same_object(target$self, target))

  target$value <- 2
  expect_identical(target$f(), 2)
})

test_that("bindings keep their kind in a workspace", {
  workspace <- new.env(parent = globalenv())
  workspace$locked <- 1
  lockBinding("locked", workspace)
  delayedAssign("delayed", stop("forced"), eval.env = workspace, assign.env = workspace)
  makeActiveBinding("active", global_fn(function() "active"), workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  target <- new.env(parent = globalenv())
  target$active <- "replaced by the active binding"
  rws_load(file, target)

  expect_true(bindingIsLocked("locked", target))
  expect_true(bindingIsActive("active", target))
  expect_identical(target$active, "active")
  expect_error(target$delayed, "forced")
})

test_that("an active binding replaces one that is already there", {
  workspace <- new.env(parent = globalenv())
  makeActiveBinding("active", global_fn(function() "loaded"), workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  # in a hashed and in an unhashed frame, which R looks up differently
  for (hash in c(TRUE, FALSE)) {
    target <- new.env(hash = hash, parent = globalenv())
    makeActiveBinding("active", function() stop("the old binding was evaluated"), target)

    expect_error(rws_load(file, target), NA)
    expect_true(bindingIsActive("active", target))
    expect_identical(target$active, "loaded")
  }
})

test_that("a binding that cannot be removed is left as it was", {
  workspace <- new.env(parent = globalenv())
  makeActiveBinding("active", global_fn(function() "loaded"), workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  # an ordinary binding has to be removed to make way for an active one,
  # and a locked environment does not allow that
  target <- new.env(parent = globalenv())
  target$active <- "ordinary"
  lockEnvironment(target)

  expect_error(rws_load(file, target))
  expect_false(bindingIsActive("active", target))
  expect_identical(target$active, "ordinary")
})

test_that("changing a loaded object leaves the objects it is shared with alone", {
  workspace <- new.env(parent = globalenv())
  workspace$x <- c(1, 2, 3)
  workspace$y <- workspace$x
  workspace$l <- list(workspace$x, c(4, 5, 6))
  workspace$l[[3]] <- workspace$l[[2]]

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  # The changes come before anything looks at the bindings, because looking
  # is enough for R 3.6 to treat a value as shared from then on.
  target <- new.env(parent = globalenv())
  rws_load(file, target)
  evalq(y[1] <- 0, target)
  evalq(l[[2]][1] <- 0, target)

  expect_identical(target$y, c(0, 2, 3))
  expect_identical(target$x, c(1, 2, 3))
  expect_identical(target$l, list(c(1, 2, 3), c(0, 5, 6), c(4, 5, 6)))
})

test_that("saving replaces a file and leaves nothing else behind", {
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  file <- file.path(dir, "workspace.rws")

  workspace <- new.env(parent = emptyenv())
  workspace$x <- 1
  rws_save(file, workspace)
  workspace$x <- 2
  rws_save(file, workspace)
  expect_identical(list.files(dir, all.files = TRUE, no.. = TRUE), "workspace.rws")

  target <- new.env(parent = emptyenv())
  rws_load(file, target)
  expect_identical(target$x, 2)
})

test_that("an empty workspace round-trips", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, new.env(parent = emptyenv()))

  target <- new.env(parent = emptyenv())
  expect_identical(rws_load(file, target), character())
  expect_identical(ls(target, all.names = TRUE), character())
})

test_that("single objects round-trip through a file", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))

  expect_invisible(rws_write(mtcars, file))
  expect_identical(rws_read(file), mtcars)
})
