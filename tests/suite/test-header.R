test_that("the final block can add an extension after a dictionary set a flag", {
  scope_compression_test(on = "RWS_STRING_PLANES")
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
  check(10, 2, "format version 2, but rws reads only version 1")
  check(10, 99, "format version 99, but rws reads only version 1")
  check(13, 1, "block filters require compression")
  # Bit 11 is the float32 filter. It was the XOR encoding, which
  # development builds wrote (#368).
  check(13, 8, "block filters require compression")
  # Bits of encodings removed before the format was final, which
  # development builds wrote (#433): 27 was the double dictionary and
  # 29 vector chunks.
  check(15, 0x08, "unsupported extensions 0x08000000")
  check(15, 0x20, "unsupported extensions 0x20000000")
  check(flags_byte, 0x20, "payload references require compression")
  check(c(flags_byte, 15), c(0x01, 0x10), "payload window requires payload references")
  check(c(flags_byte, 16), c(0x01, 0x02), "one-column row dictionaries require row dictionaries")
  check(c(flags_byte, 16), c(0x01, 0x04), "float32 strides require float32 blocks")
  check(c(flags_byte, 16), c(0x01, 0x08), "column sums require derived columns")
  check(c(flags_byte, 17), c(0x01, 0x01), "recycled tables require derived columns")
  check(c(flags_byte, 17), c(0x01, 0x10), "column quotients require derived columns")
  # Bit 37 alone, with bit 14 (derived columns) or with bit 30 (row maps).
  mapped <- "mapped derived keys require derived columns and row maps"
  check(c(flags_byte, 16), c(0x01, 0x20), mapped)
  check(c(flags_byte, 13, 16), c(0x01, 0x40, 0x20), mapped)
  check(c(flags_byte, 15, 16), c(0x01, 0x40, 0x20), mapped)
  # Bit 36 is row pins.
  check(16, 0x10, "block filters require compression")
  # Bit 38 without bit 17 (text prefixes).
  check(c(flags_byte, 16), c(0x01, 0x40), "prefix runs require text prefixes")
  # Bit 39 alone, with bit 13 (column transforms) or with payload references.
  referenced <- "referenced columns require column transforms and payload references"
  check(c(flags_byte, 16), c(0x01, 0x80), referenced)
  check(c(flags_byte, 13, 16), c(0x01, 0x20, 0x80), referenced)
  check(c(flags_byte, 16), c(0x21, 0x80), referenced)
  check(c(flags_byte, 15, 16), c(0x01, 0x80, 0x80), referenced)
  # Bit 41 is matrix selections.
  check(17, 0x02, "block filters require compression")
  # Bit 42 without bit 26 (wide matrices).
  check(c(flags_byte, 17), c(0x01, 0x04), "wide matrices of many rows require wide matrices")
  # Bit 43 without bit 14 (derived columns) or bit 41.
  check(c(flags_byte, 17), c(0x01, 0x08), "long keys require derived columns or matrix selections")
  # Bit 45 is replayed QR matrices, and bit 46 columns coded from their
  # contexts.
  check(17, 0x20, "block filters require compression")
  check(17, 0x40, "block filters require compression")
  # Bit 47 without bit 46, or without dictionaries.
  large <- "large coded dictionaries require coded columns and dictionaries"
  check(c(flags_byte, 17), c(0x05, 0x80), large)
  check(c(flags_byte, 17), c(0x01, 0xc0), large)
  # Bit 48, steps and differences, without bit 46.
  check(c(flags_byte, 18), c(0x01, 0x01), "coded steps require coded columns")
  # Bit 7 is no feature. It was compact mode's larger payload window,
  # which development builds wrote with bit 28 (#431).
  check(flags_byte, 0xa1, "does not know")
  check(c(flags_byte, 15), c(0xa1, 0x10), "does not know")
  check(flags_byte, 0x11, "chunked dictionaries require dictionaries")
  check(flags_byte, 0x04, "string dictionaries require compression")
})

# Replace just the length-prefixed bitmap. The encoding name and body
# begin immediately after it, even when the bitmap exceeds a machine word.
# The digest covers the bitmap, so the stream gets a new one.
with_bitmap <- function(bytes, bits) {
  redigest(c(bytes[1:10], as.raw(length(bits)), bits, bytes[-seq_len(bitmap_end(bytes))]))
}

test_that("the header separates the version from a variable-length feature bitmap", {
  file <- tempfile()
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(42L, mode)
    expect_identical(bytes[9:10], as.raw(c(0x4f, 1)))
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
  empty <- redigest(c(bytes[1:10], as.raw(0), bytes[-seq_along(file_header(bytes))]))
  expect_identical(rws_unserialize(empty), 42L)
})

test_that("unknown and truncated bitmaps stop before the first workspace binding", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(a = 1, b = 2)), compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  expect_identical(saved[9:10], as.raw(c(0x57, 1)))

  reject <- function(bytes, message) {
    writeBin(bytes, file)
    into <- list2env(list(a = 0))
    expect_error(rws_load(file, into), message)
    expect_identical(as.list(into), list(a = 0))
    bytes[9] <- charToRaw("O")
    expect_error(rws_unserialize(bytes), message)
  }

  # The last bit of each bitmap. Every bit of the first six bytes that
  # is not a flag is a feature, or was one.
  for (n in c(7L, 8L, 9L, 255L)) {
    bits <- c(saved[flags_byte], raw(n - 2L), as.raw(0x80))
    message <- if (n == 7L) "format version 1 with unsupported extensions 0x80000000000000" else "unsupported"
    reject(with_bitmap(saved, bits), message)
  }
  for (n in 10:14)
    reject(saved[seq_len(n)], "unexpected end of input")
  reject(c(saved[1:10], as.raw(255), raw(254)), "unexpected end of input")
})

test_that("the extended item escape is distinct from existing tags and terminators", {
  header <- file_header(rws_serialize(NULL, "none"))
  object <- function(...) with_digest(c(header, as.raw(c(..., 0x1f))))

  # The example in development.Rmd replaces a shared one-byte raw vector
  # with a hypothetical kind 32. The same reference follows both.
  x <- as.raw(42)
  ordinary <- object(0x91, 2, 0x8f, 1, 42, 1, 1)
  expect_identical(rws_serialize(list(x, x), "none"), ordinary)
  out <- rws_unserialize(ordinary)
  expect_identical(out, list(x, x))
  expect_true(same_object(out[[1]], out[[2]]))
  extended <- c(0x3f, 32, 0x80, 42)
  expect_error(rws_unserialize(object(0x91, 2, extended, 1, 1)), "unannounced extended item")

  # A pairlist tail and an attribute value both take ordinary items.
  expect_error(rws_unserialize(object(0x13, 1, 0, 0, 0, extended)), "unannounced extended item")
  expect_error(rws_unserialize(object(0xac, 0, 0x89, 10, 97, extended, 0)), "unannounced extended item")

  # Attribute lists and streams still require their own terminators.
  expect_identical(rws_unserialize(object(0xac, 0, 0)), integer())
  expect_error(rws_unserialize(object(0xac, 0, extended)), "invalid attribute name")
  expect_error(rws_unserialize(object(0, 0x3f)), "missing end marker")
  expect_error(rws_unserialize(object(0x1f)), "unknown item kind")
})

test_that("an unsupported item feature stops the load before the first binding", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(a = NULL, b = NULL)), "none")
  saved <- without_digest(readBin(file, "raw", file.size(file)))

  # Replace the second NULL with the example item and require a feature
  # beyond the reader's bitmap. The first binding alone could overwrite a value.
  expect_identical(tail(saved, 2L), as.raw(c(0, 0x1f)))
  bytes <- with_digest(c(head(saved, -2L), as.raw(c(0x3f, 32, 0x80, 42, 0x1f))))
  writeBin(with_bitmap(bytes, c(saved[flags_byte], raw(7), as.raw(1))), file)
  into <- list2env(list(a = 1, b = 2))
  expect_error(rws_load(file, into), "unsupported")
  expect_identical(into$a, 1)
  expect_identical(into$b, 2)
})
