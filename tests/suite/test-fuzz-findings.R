# Inputs of reader bugs, found by the fuzzer (tests/fuzz/unserialize.c) or
# before it, which the fuzzer starts from as well. The fuzzer checks for
# the crashes, hangs and allocations they caused, and this that the reader
# rejects them.
test_that("the reader rejects the inputs of earlier reader bugs", {
  files <- list.files(file.path("fixtures", "fuzz"), full.names = TRUE)
  expect_true(length(files) > 0L)

  accepted <- character()
  for (file in files) {
    bytes <- readBin(file, "raw", file.size(file))
    message <- tryCatch({
      rws_unserialize(bytes)
      ""
    }, error = conditionMessage)
    if (!startsWith(message, "rws: "))
      accepted <- c(accepted, basename(file))
  }
  expect_identical(accepted, character())
})
