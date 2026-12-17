# Inputs of reader bugs, found by the fuzzer (tests/fuzz/unserialize.c) or
# before it, which the fuzzer starts from as well. The fuzzer checks for
# the crashes, hangs and allocations they caused, and this that the reader
# rejects them. An input whose digest is not that of its bytes is rejected
# before anything that it was made to reach, so each must have its own.
test_that("the reader rejects the inputs of earlier reader bugs", {
  files <- list.files(file.path("fixtures", "fuzz"), pattern = "\\.rws$", full.names = TRUE)
  expect_true(length(files) > 0L)

  wrong <- character()
  for (file in files) {
    bytes <- readBin(file, "raw", file.size(file))
    message <- tryCatch({
      rws_unserialize(bytes)
      "read without an error"
    }, error = conditionMessage)
    if (!identical(bytes, redigest(bytes)))
      message <- "its digest is not that of its bytes"
    if (!startsWith(message, "rws: "))
      wrong <- c(wrong, sprintf("%s (%s)", basename(file), message))
  }
  if (length(wrong) > 0L)
    stop("inputs that do not reach a check of the reader: ", paste(wrong, collapse = ", "))
})

# Inputs that the fuzzer must not report: it runs them first, so a false
# finding among them fails a run at once.
test_that("the reader reads the inputs that the fuzzer must not report", {
  files <- list.files(file.path("fixtures", "fuzz", "accepted"), pattern = "\\.rws$", full.names = TRUE)
  expect_true(length(files) > 0L)

  rejected <- character()
  for (file in files) {
    bytes <- readBin(file, "raw", file.size(file))
    message <- tryCatch({
      rws_unserialize(bytes)
      NULL
    }, error = conditionMessage)
    if (!is.null(message))
      rejected <- c(rejected, sprintf("%s (%s)", basename(file), message))
  }
  if (length(rejected) > 0L)
    stop("inputs rejected by the reader: ", paste(rejected, collapse = ", "))
})
