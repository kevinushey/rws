# Reads an input as the fuzzer does (tests/fuzz/unserialize.c): an object
# with rws_unserialize(), and a workspace with rws_load() into a new
# environment and then once more into the same one, where the second load
# puts each variable in place of the first one's. Returns the message of
# each read's error, NA for a read without one; a workspace that the first
# load rejects is not loaded again.
read_fuzz_input <- function(bytes) {
  if (length(bytes) < 9L || bytes[9L] != charToRaw("w")) {
    return(tryCatch({
      rws_unserialize(bytes)
      NA_character_
    }, error = conditionMessage))
  }

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  writeBin(bytes, file)

  envir <- new.env()
  messages <- character()
  for (i in 1:2) {
    messages[i] <- tryCatch({
      rws_load(file, envir)
      NA_character_
    }, error = conditionMessage)
    if (!is.na(messages[i]))
      break
  }
  messages
}

# Inputs of reader bugs, found by the fuzzer or before it, which the fuzzer
# starts from as well. The fuzzer checks for the crashes, hangs and
# allocations they caused, and this that the reader rejects them. An input
# whose digest is not that of its bytes is rejected before anything that
# it was made to reach, so each must have its own.
test_that("the reader rejects the inputs of earlier reader bugs", {
  files <- list.files(file.path("fixtures", "fuzz"), pattern = "\\.rws$", full.names = TRUE)
  expect_true(length(files) > 0L)

  wrong <- character()
  for (file in files) {
    bytes <- readBin(file, "raw", file.size(file))
    message <- c(na.omit(read_fuzz_input(bytes)), "read without an error")[1L]
    if (!identical(bytes, redigest(bytes)))
      message <- "its digest is not that of its bytes"
    if (!startsWith(message, "rws: "))
      wrong <- c(wrong, sprintf("%s (%s)", basename(file), message))
  }
  if (length(wrong) > 0L)
    stop("inputs that do not reach a check of the reader: ", paste(wrong, collapse = ", "))
})

# Inputs that the fuzzer must not report: it runs them first, so a false
# finding among them fails a run at once. A workspace has to load once: one
# with two variables of a name is rightly rejected where the first load
# has put them.
test_that("the reader reads the inputs that the fuzzer must not report", {
  files <- list.files(file.path("fixtures", "fuzz", "accepted"), pattern = "\\.rws$", full.names = TRUE)
  expect_true(length(files) > 0L)

  rejected <- character()
  for (file in files) {
    bytes <- readBin(file, "raw", file.size(file))
    message <- read_fuzz_input(bytes)[1L]
    if (!is.na(message))
      rejected <- c(rejected, sprintf("%s (%s)", basename(file), message))
  }
  if (length(rejected) > 0L)
    stop("inputs rejected by the reader: ", paste(rejected, collapse = ", "))
})

test_that("an input that holds a workspace is loaded, and loaded again", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, list2env(list(x = 1L, y = letters)))
  bytes <- readBin(file, "raw", file.size(file))

  expect_identical(read_fuzz_input(bytes), c(NA_character_, NA_character_))

  # the loader's own error, where rws_unserialize() would only say that
  # the stream holds no object
  cut <- redigest(head(bytes, -9L))
  expect_match(read_fuzz_input(cut), "^rws: ")
  expect_false(identical(read_fuzz_input(cut), tryCatch(rws_unserialize(cut), error = conditionMessage)))

  rws_save(file, evalq(environment(), list(x = 1, x = 2), globalenv()))
  bytes <- readBin(file, "raw", file.size(file))
  again <- read_fuzz_input(bytes)
  expect_identical(is.na(again), c(TRUE, FALSE))
  expect_match(again[2L], "target already has shadowed bindings")
})
