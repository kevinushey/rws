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
    expect_true(has_feature(bytes, 24)) # string planes
    expect_true(has_feature(bytes, 0))  # blocks
    expect_true(has_feature(bytes, 2))  # dictionaries
    expect_identical(written_bytes(x, "balanced"), bytes)
    expect_identical(rws_unserialize(bytes), x)

    # Rewriting the feature bitmap must leave the encoding name untouched.
    encoding <- function(bytes) file_header(bytes)[-seq_len(bitmap_end(bytes))]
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
  check(c(9, flags_byte, bitmap_end(saved) + 1L), c(0, 2, 0), "unknown content type")
  check(10, 99, "format version 99,")
  # The high bit of the third extension byte was reserved in version 1.
  check(10:14, c(1, 0, 0, 0x80, 0), "format version 1 with unsupported features")
  check(13:15, c(1, 0, 0x80), "format version 2 with unsupported extensions 0x80000000")
  check(13, 1, "block filters require compression")
  check(flags_byte, 0x20, "payload references require compression")
  check(c(flags_byte, 15), c(0x01, 0x10), "payload window requires payload references")
  check(flags_byte, 0xa1, "does not know") # large window flag without the extension
  check(flags_byte, 0x11, "chunked dictionaries require dictionaries")
  check(flags_byte, 0x04, "string dictionaries require compression")
})

# Replace just the length-prefixed bitmap. The encoding name and body
# begin immediately after it, even when the bitmap exceeds a machine word.
with_bitmap <- function(bytes, bits) {
  c(bytes[1:10], as.raw(length(bits)), bits, bytes[-seq_len(bitmap_end(bytes))])
}

test_that("version 2 separates the version from a variable-length feature bitmap", {
  file <- tempfile()
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(42L, mode)
    expect_identical(bytes[9:10], as.raw(c(0x4f, 2)))
    expect_true(as.integer(bytes[11]) >= 4L)
    expect_identical(bytes[13:bitmap_end(bytes)], raw(bitmap_end(bytes) - 12L))
    expect_identical(has_feature(bytes, 0), mode != "none")
    expect_identical(written_bytes(42L, mode), bytes)

    for (width in c(1L, 3L, 4L, 5L, 8L, 9L, 255L)) {
      padded <- with_bitmap(bytes, c(bytes[flags_byte], raw(width - 1L)))
      expect_identical(rws_unserialize(padded), 42L)
      writeBin(padded, file)
      expect_identical(rws_read(file), 42L)
    }
  }

  # An empty bitmap requests no features, including no encoding name.
  bytes <- rws_serialize(42L, "none")
  empty <- c(bytes[1:10], as.raw(0), bytes[-seq_along(file_header(bytes))])
  expect_identical(rws_unserialize(empty), 42L)
})

test_that("unknown and truncated bitmaps stop before the first workspace binding", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(a = 1, b = 2)), compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  expect_identical(saved[9:10], as.raw(c(0x57, 2)))

  reject <- function(bytes, message) {
    writeBin(bytes, file)
    into <- list2env(list(a = 0))
    expect_error(rws_load(file, into), message)
    expect_identical(as.list(into), list(a = 0))
    bytes[9] <- charToRaw("O")
    expect_error(rws_unserialize(bytes), message)
  }

  for (n in c(5L, 8L, 9L, 255L)) {
    bits <- c(saved[flags_byte], raw(n - 2L), as.raw(0x80))
    reject(with_bitmap(saved, bits), "unsupported")
  }
  for (n in 10:14)
    reject(saved[seq_len(n)], "unexpected end of input")
  reject(c(saved[1:10], as.raw(255), raw(254)), "unexpected end of input")
})
