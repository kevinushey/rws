test_that("the final block can add an extension after a dictionary set a flag", {
  compression_test({
    Sys.unsetenv("RWS_STRING_PLANES")
    set.seed(74)
    labels <- sample(letters[1:4], 12000, replace = TRUE)
    ids <- sprintf("id-%07d", 1:1024)
    x <- list(labels, ids)

    # The dictionary precedes a single string block, still buffered when
    # the writer reaches the end of the object.
    bytes <- rws_serialize(x, "balanced")
    expect_identical(bytes[13] & as.raw(1), as.raw(1))
    expect_identical(bytes[14] & as.raw(5), as.raw(5))
    expect_identical(written_bytes(x, "balanced"), bytes)
    expect_identical(rws_unserialize(bytes), x)

    # Rewriting the fixed header must leave the encoding name untouched.
    encoding <- function(bytes) file_header(bytes)[-seq_len(14L)]
    expect_identical(encoding(bytes), encoding(rws_serialize(NULL, "balanced")))
  })
})

test_that("invalid header requirements fail before restoring bindings", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(a = 1, b = 2)), compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  object <- rws_serialize(1, compress = FALSE)

  check <- function(at, value, message) {
    saved[at] <- as.raw(value)
    writeBin(saved, file)
    into <- list2env(list(a = 0))
    expect_error(rws_load(file, into), message)
    expect_identical(as.list(into), list(a = 0))

    object[at] <- as.raw(value)
    expect_error(rws_unserialize(object), message)
  }

  check(9, 0, "unknown content type")
  # Reject the content byte before reading the zero-length encoding name.
  check(c(9, 14, 15), c(0, 2, 0), "unknown content type")

  # A known extension does not change the reported base version or the
  # mask of unknown requirements.
  check(10:11, c(99, 1), "format version 99,")
  check(11:13, c(1, 0, 0x80), "format version 1 with unsupported extensions 0x80000000")
  check(11, 1, "block filters require compression")
  check(14, 0x20, "payload references require compression")
  check(13:14, c(0x10, 0x01), "payload window requires payload references")
  check(14, 0xa1, "does not know") # large window flag without the extension
  check(14, 0x11, "chunked dictionaries require dictionaries")
  check(14, 0x04, "string dictionaries require compression")
})
