test_that("arguments are checked", {
  expect_error(rws_save(1, globalenv()), "single string")
  expect_error(rws_save(c("a", "b"), globalenv()), "single string")
  expect_error(rws_load(NA_character_), "single string")
  expect_error(rws_save(tempfile(), list()), "environment")
  expect_error(rws_load(tempfile(), "a"), "environment")
  expect_error(rws_unserialize("a"), "raw vector")
})

test_that("files that cannot be opened are reported", {
  missing <- file.path(tempfile(), "missing.rws")
  expect_error(rws_load(missing, new.env()), "cannot open")
  expect_error(rws_read(missing), "cannot open")
  expect_error(rws_save(missing, new.env()), "cannot open")
  expect_error(rws_write(1, missing), "cannot open")
})

test_that("a workspace and an object are not confused", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))

  rws_write(1, file)
  expect_error(rws_load(file, new.env()), "single object")

  rws_save(file, new.env(parent = emptyenv()))
  expect_error(rws_read(file), "workspace")
})

test_that("input that rws did not write is rejected", {
  expect_error(rws_unserialize(raw()), "corrupt or truncated")
  expect_error(rws_unserialize(as.raw(1:100)), "not written by rws")
  expect_error(rws_unserialize(serialize(1, NULL)), "not written by rws")

  bytes <- rws_serialize(1)
  bytes[[10]] <- as.raw(99)
  expect_error(rws_unserialize(bytes), "format version")
})

test_that("an integer that does not fit in 64 bits is rejected", {
  bytes <- rws_serialize(c(1, 2))
  header <- file_header(bytes)
  tag <- bytes[[length(header) + 1L]]

  # the length of a vector in ten bytes, the last of which has one bit
  # left to give
  nine <- as.raw(rep(0xff, 9))
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x02), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x7e), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x81), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x01), raw(16))), "length exceeds input size")

  # and the size of a block
  header <- file_header(rws_serialize(c(1, 2), compress = TRUE))
  expect_error(rws_unserialize(c(header, nine, as.raw(0x02), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, nine, as.raw(0x01), raw(16))), "invalid block size")
})

test_that("truncated input is an error", {
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  x <- list(1:10, "a", quote(f(x)), e, sourceless_fn(), 1:3 + 0L, sum)

  bytes <- rws_serialize(x)
  for (n in seq_len(length(bytes) - 1L))
    expect_error(rws_unserialize(bytes[seq_len(n)]), "rws: |unserialize|ReadItem|read")

  expect_error(rws_unserialize(c(bytes, as.raw(0))), NA)
})

test_that("corrupt input does not crash", {
  # Nothing here is an ALTREP vector or another object stored with R's own
  # serialization: R's unserialize() does not survive corrupt input.
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  x <- list(c(1L, 5L, 3L), c("a", "b", "a"), quote(f(x, y = 1)), e, sourceless_fn(), mtcars[1:2, 1:2])

  bytes <- rws_serialize(x)
  for (i in seq_along(bytes)) {
    for (value in as.raw(c(0, 1, 127, 128, 255))) {
      corrupt <- bytes
      corrupt[[i]] <- value
      suppressMessages(suppressWarnings(try(rws_unserialize(corrupt), silent = TRUE)))
    }
  }

  succeed()
})
