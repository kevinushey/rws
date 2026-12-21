test_that("the final block can add an extension after a dictionary set a flag", {
  scope_compression_test(on = "RWS_STRING_PLANES")
  set.seed(74)
  labels <- sample(letters[1:4], 12000, replace = TRUE)
  ids <- sprintf("id-%07d", 1:1024)
  x <- list(labels, ids)

  # The dictionary precedes a single string block, still buffered when
  # the writer reaches the end of the object.
  bytes <- rws_serialize(x, "balanced")
  expect_true(has_feature(bytes, "string_planes"))
  expect_true(has_feature(bytes, "blocks"))
  expect_true(has_feature(bytes, "dictionaries"))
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
  # Earlier workspaces used 'W'. Reject them before interpreting any
  # of their feature bits, even ones that are unknown in this layout.
  check(9, charToRaw("W"), "unknown content type")
  check(c(9, 11, flags_byte + 6L), c(0x57, 7, 4), "unknown content type")
  # Reject the content byte before reading the zero-length encoding name.
  check(c(9, flags_byte, bitmap_end(saved) + 1L), c(0, 2, 0), "unknown content type")
  check(10, 2, "format version 2, but rws reads only version 1")
  check(10, 99, "format version 99, but rws reads only version 1")

  require_features <- function(message, ...) {
    header <- set_features(saved, ...)
    at <- flags_byte:bitmap_end(header)
    check(at, header[at], message)
  }

  # Every extension except promise state requires compressed blocks.
  for (name in names(feature_bits)[feature_bits > feature_bits[["promise_state"]]])
    require_features("block filters require compression", name)

  require_features("payload references require compression", "payloads")
  require_features("chunked dictionaries require dictionaries", "blocks", "chunks")
  require_features("string dictionaries require compression", "dictionaries")
  require_features("prefix runs require text prefixes", "blocks", "prefix_runs")
  require_features("float32 strides require float32 blocks", "blocks", "float32_strides")
  require_features("one-column row dictionaries require row dictionaries", "blocks", "matrix_column")
  require_features("shared dictionaries require one-column row dictionaries", "blocks", "matrix_rows", "shared_dictionaries")
  require_features("wide matrices of many rows require wide matrices", "blocks", "wide_rows")
  require_features("column sums require derived columns", "blocks", "sums")
  require_features("recycled tables require derived columns", "blocks", "recycled")
  require_features("column quotients require derived columns", "blocks", "ratios")
  require_features("scattered changes require derived columns", "blocks", "changes")
  require_features("long keys require derived columns or matrix selections", "blocks", "long_keys")
  require_features("coded steps require coded columns", "blocks", "context_steps")

  mapped <- "mapped derived keys require derived columns and row maps"
  require_features(mapped, "blocks", "mapped_keys")
  require_features(mapped, "blocks", "mapped_keys", "derived")
  require_features(mapped, "blocks", "mapped_keys", "row_maps")

  referenced <- "referenced columns require column transforms and payload references"
  require_features(referenced, "blocks", "reference_columns")
  require_features(referenced, "blocks", "reference_columns", "columns")
  require_features(referenced, "blocks", "reference_columns", "payloads")
  require_features(referenced, "blocks", "reference_columns", "transpose")

  large <- "large coded dictionaries require coded columns and dictionaries"
  require_features(large, "blocks", "large_contexts", "dictionaries")
  require_features(large, "blocks", "large_contexts", "contexts")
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
    expect_identical(bytes[9:10], c(charToRaw("o"), as.raw(1)))
    expect_identical(as.integer(bytes[11]), max(feature_bits) %/% 8L + 1L)
    expect_identical(bytes[13:bitmap_end(bytes)], raw(bitmap_end(bytes) - 12L))
    expect_identical(has_feature(bytes, "blocks"), mode != "none")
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
  expect_identical(saved[9:10], c(charToRaw("w"), as.raw(1)))

  reject <- function(bytes, message) {
    writeBin(bytes, file)
    into <- list2env(list(a = 0))
    expect_error(rws_load(file, into), message)
    expect_identical(as.list(into), list(a = 0))
    bytes[9] <- charToRaw("o")
    expect_error(rws_unserialize(bytes), message)
  }

  # The first unassigned bit follows the column order bit.
  reject(with_bitmap(saved, c(saved[flags_byte], raw(5), as.raw(4))), "unsupported extensions 0x4000000000000")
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

test_that("only an attributed list can carry two nonempty spans in its column order", {
  header <- set_features(file_header(rws_serialize(1L, "compact")), "column_order")
  marker <- as.raw(c(243, rep(255, 8), 1))
  object <- function(n, first, middle, last, tag = 0x31) {
    # The first item in the stream is a one-byte raw vector, the others NULL.
    data <- c(as.raw(tag), marker, varints(n), as.raw(c(first, middle, last)),
              as.raw(c(15, 1, 42)), raw(n - 1L), as.raw(c(0, 31)))
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  bytes <- object(256, 0, 255, 255)
  expected <- vector("list", 256L)
  expected[[256L]] <- as.raw(42)
  expect_identical(rws_unserialize(bytes), expected)
  unmarked <- redigest(set_features(bytes, "column_order", value = FALSE))
  expect_error(rws_unserialize(unmarked), "unexpected column order")
  for (tag in c(0x11, 0x32))
    expect_error(rws_unserialize(object(2, 0, 1, 1, tag)), "unexpected column order")
  for (bad in list(object(2, 1, 1, 1), object(2, 0, 1, 0), object(2, 0, 1, 2), object(257, 0, 1, 1)))
    expect_error(rws_unserialize(bad), "invalid column order")
})

test_that("a decimal suffix needs a decoded prefix column, a width and a value that fits", {
  header <- set_features(file_header(rws_serialize(1L, "compact")), "column_prefixes")
  marker <- as.raw(c(241, rep(255, 8), 1))
  object <- function(source = 0, width = 4, value = 7L, prefix = "1", rows = 1, wrap = NULL, tag = 17, n = 2) {
    first <- c(as.raw(tag), varints(n), as.raw(c(wrap, 16, 1)),
               varints(8L * nchar(prefix, "bytes") + 2L), charToRaw(prefix))
    data <- c(first, as.raw(16), marker, as.raw(c(rows, source, width)),
              writeBin(value, raw()), raw(n - 2L), as.raw(31))
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  top <- c(as.raw(16), marker, as.raw(c(1, 0, 4)), writeBin(7L, raw()), as.raw(31))
  bytes <- with_digest(c(header, varints(length(top)), as.raw(0), top))
  expect_error(rws_unserialize(bytes), "unexpected column prefix")

  bytes <- object()
  expect_identical(rws_unserialize(bytes), list("1", "10007"))
  expect_length(rws_unserialize(object(n = 256)), 256L)
  expect_error(rws_unserialize(object(n = 257)), "invalid column prefix")
  expect_error(rws_unserialize(object(tag = 18)), "invalid column prefix")
  longest <- strrep("1", 32L)
  expect_identical(rws_unserialize(object(prefix = longest)), list(longest, paste0(longest, "0007")))
  expect_error(rws_unserialize(object(prefix = "")), "invalid column prefix")
  expect_error(rws_unserialize(object(prefix = strrep("1", 33L))), "invalid column prefix")
  unmarked <- redigest(set_features(bytes, "column_prefixes", value = FALSE))
  expect_error(rws_unserialize(unmarked), "unexpected column prefix")
  for (bad in list(object(source = 2), object(width = 0), object(width = 5), object(prefix = "x")))
    expect_error(rws_unserialize(bad), "invalid column prefix")
  for (bad in list(object(source = 1), object(rows = 2)))
    expect_error(rws_unserialize(bad), "invalid prefix column")
  # RWS_WRAP of "1". Runtimes without R_tryWrap restore it as a plain copy.
  wrapped <- as.raw(c(25, 0, 16, 1, 10, 49, 31))
  probe <- with_digest(c(header, varints(length(wrapped)), as.raw(0), wrapped))
  if (is_altrep(rws_unserialize(probe)))
    expect_error(rws_unserialize(object(wrap = c(25, 0))), "invalid prefix column")
  # 2^21 + 1 in four varint bytes.
  for (rows in list(0, c(129, 128, 128, 1)))
    expect_error(rws_unserialize(object(rows = rows)), "invalid prefix column length")
  for (value in c(10000L, -1L))
    expect_error(rws_unserialize(object(value = value)), "invalid decimal suffix")
})
