# What the tests need to run, in base R: the handful of testthat's functions
# they use, under testthat's names and with its meanings, so that a test
# reads as one written for testthat does. testthat itself now needs a newer
# R than this package does, and the tests have to run wherever it builds.

state <- new.env()

record <- function(ok, problem) {
  if (isTRUE(ok)) {
    state$passed <- state$passed + 1L
    return(invisible(TRUE))
  }

  state$failures <- c(state$failures, sprintf("%s: %s: %s", state$file, state$test, problem))
  invisible(FALSE)
}

shown <- function(expr) {
  deparse(expr, nlines = 1L)
}

test_that <- function(desc, code) {
  state$test <- desc
  variables <- rws_variables()
  # Each test can change its session wrappers without affecting the next.
  old <- options(rws = NULL)
  on.exit(options(old))

  # a function, so that on.exit() in a test runs when that test ends
  body <- as.function(list(substitute(code)), envir = parent.frame())

  tryCatch(
    body(),
    skip = function(cnd) {
      state$skipped <- c(state$skipped, sprintf("%s: %s: %s", state$file, desc, conditionMessage(cnd)))
    },
    error = function(cnd) {
      record(FALSE, paste("error:", conditionMessage(cnd)))
    }
  )

  check_variables(variables)
  invisible()
}

# The package's environment variables that are set, by name.
rws_variables <- function() {
  values <- unclass(Sys.getenv())
  values <- values[startsWith(names(values), "RWS_")]
  values[order(names(values))]
}

# Fails a test that has left one of the package's environment variables
# other than it found it, as an on.exit() that replaces the one that
# would have put it back does, and puts them back, so that the tests after
# it run as they would have.
check_variables <- function(before) {
  after <- rws_variables()
  if (identical(after, before))
    return(invisible())

  vars <- sort(union(names(before), names(after)))
  changed <- vars[!mapply(identical, before[vars], after[vars], USE.NAMES = FALSE)]
  record(FALSE, paste("left changed:", paste(changed, collapse = ", ")))

  Sys.unsetenv(setdiff(names(after), names(before)))
  if (length(before))
    do.call(Sys.setenv, as.list(before))

  invisible()
}

skip <- function(message) {
  stop(structure(class = c("skip", "condition"), list(message = message, call = NULL)))
}

skip_if <- function(condition, message = shown(substitute(condition))) {
  if (isTRUE(condition))
    skip(message)
}

skip_if_not <- function(condition, message = paste(shown(substitute(condition)), "is not TRUE")) {
  if (!isTRUE(condition))
    skip(message)
}

skip_if_not_installed <- function(pkg) {
  if (!requireNamespace(pkg, quietly = TRUE))
    skip(paste(pkg, "is not installed"))
}

succeed <- function() {
  record(TRUE)
}

expect_identical <- function(object, expected) {
  record(
    identical(object, expected),
    paste(shown(substitute(object)), "is not identical to", shown(substitute(expected)))
  )
}

expect_true <- function(object) {
  record(
    identical(as.vector(object), TRUE),
    paste(shown(substitute(object)), "is not TRUE")
  )
}

expect_false <- function(object) {
  record(
    identical(as.vector(object), FALSE),
    paste(shown(substitute(object)), "is not FALSE")
  )
}

expect_null <- function(object) {
  record(
    is.null(object),
    paste(shown(substitute(object)), "is not NULL")
  )
}

expect_lt <- function(object, expected) {
  record(
    object < expected,
    sprintf("%s is %s, not less than %s", shown(substitute(object)), format(object), format(expected))
  )
}

expect_lte <- function(object, expected) {
  record(
    object <= expected,
    sprintf("%s is %s, more than %s", shown(substitute(object)), format(object), format(expected))
  )
}

expect_gt <- function(object, expected) {
  record(
    object > expected,
    sprintf("%s is %s, not more than %s", shown(substitute(object)), format(object), format(expected))
  )
}

expect_length <- function(object, n) {
  record(
    length(object) == n,
    sprintf("%s has length %d, not %d", shown(substitute(object)), length(object), as.integer(n))
  )
}

expect_setequal <- function(object, expected) {
  record(
    setequal(object, expected),
    paste(shown(substitute(object)), "does not have the elements of", shown(substitute(expected)))
  )
}

expect_match <- function(object, regexp) {
  record(
    all(grepl(regexp, object)),
    sprintf("%s does not match '%s'", shown(substitute(object)), regexp)
  )
}

expect_s3_class <- function(object, class) {
  record(
    !isS4(object) && inherits(object, class),
    sprintf("%s is not an S3 '%s'", shown(substitute(object)), class)
  )
}

expect_s4_class <- function(object, class) {
  record(
    isS4(object) && methods::is(object, class),
    sprintf("%s is not an S4 '%s'", shown(substitute(object)), class)
  )
}

expect_invisible <- function(call) {
  record(
    !withVisible(call)$visible,
    paste(shown(substitute(call)), "returns a visible value")
  )
}

# The message of the first condition of one of 'classes' that evaluating
# 'expr' signals, or NULL when it signals none. A warning does not stop the
# evaluation, so what a test assigns in 'expr' is there afterwards.
signalled <- function(expr, classes) {
  found <- NULL

  tryCatch(
    withCallingHandlers(
      expr,
      condition = function(cnd) {
        if (is.null(found) && inherits(cnd, classes))
          found <<- conditionMessage(cnd)

        if (inherits(cnd, "warning"))
          invokeRestart("muffleWarning")

        if (inherits(cnd, "message"))
          invokeRestart("muffleMessage")
      }
    ),
    error = function(cnd) NULL
  )

  found
}

# Whether 'message', from signalled(), is what 'regexp' asks for: a message
# that matches it, any message at all for NULL, and none for NA.
expected_condition <- function(message, regexp) {
  if (identical(regexp, NA))
    return(is.null(message))

  !is.null(message) && (is.null(regexp) || grepl(regexp, message))
}

describe_condition <- function(message, kind) {
  if (is.null(message))
    return(paste("no", kind))

  sprintf("the %s '%s'", kind, message)
}

expect_error <- function(object, regexp = NULL) {
  message <- signalled(object, "error")

  record(
    expected_condition(message, regexp),
    sprintf(
      "%s gave %s, where '%s' was expected",
      shown(substitute(object)),
      describe_condition(message, "error"),
      format(regexp)
    )
  )
}

expect_warning <- function(object, regexp = NULL) {
  message <- signalled(object, "warning")

  record(
    expected_condition(message, regexp),
    sprintf(
      "%s gave %s, where '%s' was expected",
      shown(substitute(object)),
      describe_condition(message, "warning"),
      format(regexp)
    )
  )
}

expect_silent <- function(object) {
  output <- utils::capture.output(message <- signalled(object, c("error", "warning", "message")))

  record(
    is.null(message) && length(output) == 0L,
    paste(shown(substitute(object)), "was not silent")
  )
}

# Runs helper.R and the test files in 'dir' whose names match 'filter',
# printing the name of each as it starts, and prints what was skipped and
# what failed. Returns whether nothing failed.
run_suite <- function(dir, filter = "") {
  state$passed <- 0L
  state$failures <- character()
  state$skipped <- character()

  # Tests serialize the environments their functions were made in, and with
  # them every environment around those. This one is a child of the global
  # environment, which is written by name, and not of this file's, so that
  # what a test writes does not depend on what the harness is made of.
  top <- new.env(parent = globalenv())

  # so that a class a test defines has a package to belong to, as it would
  # under testthat, and 'methods' does not make a name up for it
  top$.packageName <- "rws"

  files <- sort(list.files(dir, pattern = "^test-.*[.]R$"))

  for (file in c("helper.R", grep(filter, files, value = TRUE))) {
    state$file <- file
    state$test <- "outside of a test"

    # so that a run stopped at a time limit shows how far it got, and the
    # timestamps of a CI log how long each file took
    writeLines(file)

    # with source references, as testthat reads a test file, since the
    # functions that tests define are among what they serialize
    sys.source(file.path(dir, file), envir = top, keep.source = TRUE)
  }

  writeLines(sprintf("skipped: %s", state$skipped))
  writeLines(sprintf("FAILED: %s", state$failures))

  writeLines(
    sprintf(
      "%d passed, %d failed, %d skipped",
      state$passed,
      length(state$failures),
      length(state$skipped)
    )
  )

  length(state$failures) == 0L
}
