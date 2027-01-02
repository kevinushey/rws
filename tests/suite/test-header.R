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

  # Rewriting the feature bitmap must leave the rest of the header untouched.
  rest <- function(bytes) file_header(bytes)[-seq_len(bitmap_end(bytes))]
  expect_identical(rest(bytes), rest(rws_serialize(NULL, "balanced")))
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
  check(9, charToRaw("W"), "unknown content type")
  # Reject the content byte before a feature bit that is unknown too.
  check(c(9, flags_byte + 7L), c(0, 0x80), "unknown content type")
  # Reject the content byte before reading the zero-length encoding name.
  check(c(9, flags_byte, writer_end(saved) + 1L), c(0, 2, 0), "unknown content type")
  check(10, 1, "format version 1, but rws reads only version 2")
  check(10, 3, "format version 3, but rws reads only version 2")
  check(10, 99, "format version 99, but rws reads only version 2")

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
  require_features("float32 strides require float32 blocks", "blocks", "float32_strides")
  require_features("float32 lattices require float32 blocks", "blocks", "float32_lattice")
  require_features("one-column row dictionaries require row dictionaries", "blocks", "matrix_column")
  require_features("shared dictionaries require one-column row dictionaries", "blocks", "matrix_rows", "shared_dictionaries")
  require_features("wide matrices of many rows require wide matrices", "blocks", "wide_rows")
  require_features("column sums require derived columns", "blocks", "sums")
  require_features("recycled tables require derived columns", "blocks", "recycled")
  require_features("column quotients require derived columns", "blocks", "ratios")
  require_features("scattered changes require derived columns", "blocks", "changes")
  require_features("missing terms require derived columns", "blocks", "missing_terms")
  require_features("logarithms require derived columns", "blocks", "logarithms")
  require_features("fit corrections require replayed fit vectors", "blocks", "fit_corrections")
  require_features("long keys require derived columns, matrix selections or matrix products", "blocks", "long_keys")
  require_features("coded steps require coded columns", "blocks", "context_steps")

  mapped <- "mapped derived keys require derived columns and row maps"
  require_features(mapped, "blocks", "mapped_keys")
  require_features(mapped, "blocks", "mapped_keys", "derived")
  require_features(mapped, "blocks", "mapped_keys", "row_maps")

  large <- "large coded dictionaries require coded columns and dictionaries"
  require_features(large, "blocks", "large_contexts", "dictionaries")
  require_features(large, "blocks", "large_contexts", "contexts")
})

test_that("the header separates the version from a variable-length feature bitmap", {
  file <- tempfile()
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(42L, mode)
    expect_identical(bytes[9:10], c(charToRaw("o"), as.raw(2)))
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
  writer <- bytes[(bitmap_end(bytes) + 1L):writer_end(bytes)]
  empty <- redigest(c(bytes[1:10], as.raw(0), writer, bytes[-seq_along(file_header(bytes))]))
  expect_identical(rws_unserialize(empty), 42L)
})

test_that("the header names the versions of rws and R that wrote it", {
  file <- tempfile()
  on.exit(unlink(file))
  version <- function(x) as.raw(unlist(x)[1:3])
  versions <- c(version(packageVersion("rws")), version(getRversion()))
  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(42L, mode)
    end <- bitmap_end(bytes)
    expect_identical(bytes[end + 1:7], c(as.raw(6), versions))
    expect_identical(writer_end(bytes), end + 7L)
    expect_match(written_encoding(bytes), "^([[:alnum:]].*)?$")

    # A reader goes by none of it, and skips what a later writer adds.
    replaced <- function(versions) {
      redigest(c(bytes[seq_len(end)], as.raw(length(versions)), versions, bytes[-seq_len(end + 7L)]))
    }
    for (writer in list(raw(6), rep(as.raw(255), 6), c(versions, as.raw(1)), c(versions, raw(249)))) {
      other <- replaced(writer)
      expect_identical(rws_unserialize(other), 42L)
      writeBin(other, file)
      expect_identical(rws_read(file), 42L)
    }
    for (short in list(raw(), versions[1:5]))
      expect_error(rws_unserialize(replaced(short)), "invalid writer version")
  }

  # a stream that ends among the versions, with the digest of what it has
  short <- with_digest(bytes[seq_len(end + 4L)])
  writeBin(short, file)
  expect_error(rws_unserialize(short), "unexpected end of input")
  expect_error(rws_read(file), "unexpected end of input")
})

test_that("unknown and truncated bitmaps stop before the first workspace binding", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(a = 1, b = 2)), compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  expect_identical(saved[9:10], c(charToRaw("w"), as.raw(2)))

  reject <- function(bytes, message, class) {
    writeBin(bytes, file)
    into <- list2env(list(a = 0))
    expect_error(rws_load(file, into), message)
    expect_identical(as.list(into), list(a = 0))
    bytes[9] <- charToRaw("o")
    expect_error(rws_unserialize(bytes), message)
    expect_identical(class(tryCatch(rws_unserialize(bytes), error = identity))[1:2], c(class, "rws_error"))
  }

  # Every bit of the first eight bytes has a use. The reader has room for
  # the features of sixteen, and tells of a longer bitmap by the byte.
  for (n in c(9L, 16L, 17L, 255L)) {
    bits <- c(saved[flags_byte], raw(n - 2L), as.raw(0x80))
    message <- if (n <= 16L) {
      sprintf("format version 2 with unsupported extensions 0x80%s$", strrep("00", n - 1L))
    } else {
      sprintf("format version 2 with unsupported features in bitmap byte %d$", n)
    }
    reject(with_bitmap(saved, bits), message, "rws_unsupported_error")
  }
  # the first bit without a use yet, in the shortest bitmap that has it
  free <- min(setdiff(0:127, feature_bits))
  bits <- c(saved[flags_byte], raw(free %/% 8L - 1L), as.raw(bitwShiftL(1L, free %% 8L)))
  reject(with_bitmap(saved, bits), "unsupported", "rws_unsupported_error")
  for (n in 10:14)
    reject(saved[seq_len(n)], "unexpected end of input", "rws_corrupt_error")
  reject(c(saved[1:10], as.raw(255), raw(254)), "unexpected end of input", "rws_corrupt_error")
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

test_that("a list of row numbers requires its feature and the group of each row", {
  header <- set_features(file_header(rws_serialize(1L, "compact")), "partitions")
  marker <- as.raw(c(234, rep(255, 8), 1))
  item <- function(groups, tag = 12) c(as.raw(tag), varints(length(groups)), writeBin(groups, raw(), endian = "little"))
  object <- function(
    groups = c(1L, 2L, 1L),
    length = 2,
    flags = 0,
    tag = 12,
    list_tag = 17,
    before = raw(),
    after = raw()
  ) {
    list <- c(as.raw(list_tag), marker, as.raw(flags), varints(length), item(groups, tag))
    data <- c(before, list, after, as.raw(31))
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  bytes <- object()
  expect_identical(rws_unserialize(bytes), list(c(1L, 3L), 2L))
  expect_identical(rws_unserialize(object(c(3L, 1L, 1L), 3)), list(2:3, integer(), 1L))
  expect_identical(rws_unserialize(object(integer(), 0)), list())
  expect_identical(rws_unserialize(object(flags = 2)), list(c(1L, 3L), 2L))
  unmarked <- redigest(set_features(bytes, "partitions", value = FALSE))
  expect_error(rws_unserialize(unmarked), "unexpected list of row numbers")
  expect_error(rws_unserialize(object(list_tag = 18)), "unexpected list of row numbers")
  for (flags in c(4, 8, 0x80, 0xff))
    expect_error(rws_unserialize(object(flags = flags)), "invalid list of row numbers")
  for (tag in c(11, 13, 16, 17, 0x2c, 0x4c, 0x8c))
    expect_error(rws_unserialize(object(tag = tag)), "invalid groups of rows")
  for (length in c(4, 2^31, 2^53))
    expect_error(rws_unserialize(object(length = length)), "invalid length of a list of row numbers")
  expect_error(rws_unserialize(object(integer(), 1)), "invalid length of a list of row numbers")
  for (group in c(0L, 3L, -1L, NA_integer_, .Machine$integer.max))
    expect_error(rws_unserialize(object(c(1L, group, 2L))), "invalid group of a row")
  expect_error(rws_unserialize(object(1L, 0)), "invalid group of a row")

  # With ids, the list and then its elements take them in order.
  out <- rws_unserialize(object(flags = 1, before = as.raw(c(17, 2)), after = as.raw(c(1, 1))))
  expect_identical(out, list(list(c(1L, 3L), 2L), 2L))
  expect_true(same_object(out[[1L]][[2L]], out[[2L]]))
  out <- rws_unserialize(object(flags = 1, list_tag = 0x91, before = as.raw(c(17, 3)), after = as.raw(c(1, 0, 1, 1))))
  expect_identical(out, list(list(c(1L, 3L), 2L), list(c(1L, 3L), 2L), c(1L, 3L)))
  expect_true(same_object(out[[1L]], out[[2L]]))
  expect_true(same_object(out[[1L]][[1L]], out[[3L]]))
  without_ids <- object(before = as.raw(c(17, 2)), after = as.raw(c(1, 0)))
  expect_error(rws_unserialize(without_ids), "reference to an unknown object")

  # The attributes follow the item.
  name <- c(as.raw(c(0x89, 0x22)), charToRaw("note"))
  out <- rws_unserialize(object(list_tag = 0x31, after = c(name, item(7L), as.raw(0))))
  expect_identical(out, structure(list(c(1L, 3L), 2L), note = 7L))

  # The elements are as long together as the item, which is in the input.
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  truncated <- with_digest(c(header, stored(c(as.raw(17), marker, as.raw(0), varints(2), as.raw(12), varints(2^20)))))
  expect_error(rws_unserialize(truncated), "corrupt or truncated")

  # The reader validates 2^18 group numbers at a time. The last group
  # starts a new batch, even though only one row remains.
  n <- 2^18
  prefix <- stored(c(as.raw(17), marker, as.raw(c(0, 2, 12)), varints(n + 1L)))
  ones <- stored(writeBin(rep(1L, n / 4L), raw(), endian = "little"))
  last <- function(group) {
    tail <- stored(c(writeBin(group, raw(), endian = "little"), as.raw(31)))
    rws_unserialize(with_digest(c(header, prefix, rep(ones, 4L), tail)))
  }
  expect_identical(last(1L), list(seq_len(n + 1L), integer()))
  expect_identical(last(2L), list(seq_len(n), as.integer(n + 1L)))
  expect_error(last(3L), "invalid group of a row")

  # Whatever one byte of the item becomes, the reader gives a value or
  # refuses the file.
  bytes <- object(c(1L, 3L, 1L, 2L), 3, flags = 1, before = as.raw(c(17, 2)), after = as.raw(c(1, 2)))
  refused <- 0L
  for (at in seq(length(header) + 3L, length(bytes) - 9L)) {
    for (value in 0:255) {
      changed <- redigest(replace(bytes, at, as.raw(value)))
      # R says so when a tag names a package environment that is not attached
      out <- suppressMessages(tryCatch(rws_unserialize(changed), error = identity))
      if (inherits(out, "error")) {
        expect_true(inherits(out, "rws_error"))
        refused <- refused + 1L
      }
    }
  }
  expect_gt(refused, 4000L)
})

test_that("a vector computed from a fit requires its feature and a double vector in a list", {
  skip_if_not(packs_decimals())
  header <- set_features(file_header(rws_serialize(1L, "compact")), "glm")
  marker <- as.raw(c(240, rep(255, 8), 1))
  predictors <- c(as.raw(c(17, 2, 13, 2)), writeBin(c(1, 2), raw()))
  object <- function(tag = 13, before = predictors) {
    # The fitted values of the identity link: two of them, from the
    # element one position deep at 0, without corrections, and their hash.
    record <- c(as.raw(tag), marker, as.raw(c(2, 2, 0, 1, 0, 0)), .Call(rws:::r_rws_qr_hash, c(1, 2)))
    data <- c(before, record, as.raw(31))
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  bytes <- object()
  expect_identical(rws_unserialize(bytes), list(c(1, 2), c(1, 2)))
  unmarked <- redigest(set_features(bytes, "glm", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid glm vector")
  for (tag in c(12, 14, 0x8c))
    expect_error(rws_unserialize(object(tag)), "invalid")
  expect_error(rws_unserialize(object(before = raw())), "invalid fit element")
})

test_that("a timestamp marker requires its feature and a plain integer item", {
  header <- set_features(file_header(rws_serialize(1L, "compact")), "timestamps")
  marker <- as.raw(c(242, rep(255, 8), 1))
  object <- function(tag = 12L, seconds = 0L) {
    data <- c(as.raw(16), marker, as.raw(c(tag, 1)), writeBin(seconds, raw()), as.raw(31))
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  bytes <- object()
  expect_identical(rws_unserialize(bytes), "1970-01-01 00:00:00")
  expect_identical(rws_unserialize(object(seconds = -2147483647L)), "1901-12-13 20:45:53")
  expect_identical(rws_unserialize(object(seconds = 2147483647L)), "2038-01-19 03:14:07")
  expect_identical(rws_unserialize(object(seconds = NA_integer_)), NA_character_)
  unmarked <- redigest(set_features(bytes, "timestamps", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid timestamp vector")
  for (tag in c(13, 16, 0x2c, 0x8c))
    expect_error(rws_unserialize(object(tag)), "invalid timestamp vector")

  # Sixteen constant blocks of 65,536 seconds reach the vector limit.
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  limit <- function(extra) {
    prefix <- stored(c(as.raw(16), marker, as.raw(12), varints(2^20 + extra)))
    zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
    last <- stored(c(raw(4L * extra), as.raw(31)))
    with_digest(c(header, prefix, rep(zeros, 16L), last))
  }
  expect_identical(rws_unserialize(limit(0L)), rep("1970-01-01 00:00:00", 2^20))
  expect_error(rws_unserialize(limit(1L)), "invalid timestamp length")
})

test_that("a date marker requires its feature and two plain integer items", {
  header <- set_features(file_header(rws_serialize(1L, "compact")), "dates")
  marker <- as.raw(c(237, rep(255, 8), 1))
  item <- function(x, tag = 12L) c(as.raw(tag), varints(length(x)), writeBin(x, raw()))
  object <- function(year, day, tags = c(12L, 12L)) {
    data <- c(as.raw(16), marker, item(year, tags[[1]]), item(day, tags[[2]]), as.raw(31))
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  expect_date <- function(year, day, date)
    expect_identical(rws_unserialize(object(year, day)), date)
  expect_date(1970L, 0L, "1970-01-01")
  expect_date(0L, 0L, "0000-01-01")
  expect_date(9999L, 364L, "9999-12-31")
  expect_date(2000L, 365L, "2000-12-31")
  expect_date(1900L, 59L, "1900-03-01")
  expect_date(NA_integer_, NA_integer_, NA_character_)
  expect_date(NA_integer_, 0L, "")
  expect_date(c(NA, 2024L, NA, NA), c(0L, 59L, 0L, NA), c("", "2024-02-29", "", NA))
  expect_date(integer(), integer(), character())
  expect_date(c(2024L, NA, 2024L), c(59L, NA, 59L), c("2024-02-29", NA, "2024-02-29"))

  bytes <- object(1970L, 0L)
  unmarked <- redigest(set_features(bytes, "dates", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid date vector")
  for (tag in c(13, 16, 0x2c, 0x8c)) {
    expect_error(rws_unserialize(object(1970L, 0L, c(tag, 12))), "invalid date vector")
    expect_error(rws_unserialize(object(1970L, 0L, c(12, tag))), "invalid date vector")
  }
  expect_error(rws_unserialize(object(1970L, 0:1)), "invalid date length")
  expect_error(rws_unserialize(object(c(1970L, 1971L), 0L)), "invalid date length")
  for (year in c(-1L, 10000L, .Machine$integer.max, -.Machine$integer.max))
    expect_error(rws_unserialize(object(year, 0L)), "invalid date\\)")
  for (day in c(-1L, 365L, 366L, .Machine$integer.max, -.Machine$integer.max))
    expect_error(rws_unserialize(object(1900L, day)), "invalid date\\)")
  for (day in c(-1L, 1L, 365L))
    expect_error(rws_unserialize(object(NA_integer_, day)), "invalid date\\)")
  expect_error(rws_unserialize(object(1970L, NA_integer_)), "invalid date\\)")

  # Sixteen constant blocks of 65,536 numbers reach the vector limit.
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  limit <- function(extra) {
    zeros <- rep(c(varints(2^18), as.raw(c(48, 0, 0))), 16L)
    start <- c(as.raw(12), varints(2^20 + extra))
    with_digest(c(
      header,
      stored(c(as.raw(16), marker, start)), zeros,
      stored(c(raw(4L * extra), start)), zeros,
      stored(c(raw(4L * extra), as.raw(31)))
    ))
  }
  expect_identical(rws_unserialize(limit(0L)), rep("0000-01-01", 2^20))
  expect_error(rws_unserialize(limit(1L)), "invalid date length")
})

test_that("adjacent columns require a marked record block of equal integer vectors", {
  source("fixtures/values.R", local = TRUE)
  scope_envvars(compression_switches)
  bytes <- rws_serialize(fixture_adjacent(), "compact")
  unmarked <- function(bit) redigest(set_features(bytes, bit, value = FALSE))
  expect_error(rws_unserialize(unmarked("records")), "adjacent columns require record blocks")
  expect_error(rws_unserialize(unmarked("adjacent")), "invalid record streams")

  # Split the 256-byte integer payload into adjacent record entries. The
  # constant block decodes to zeros, irrespective of the shape of the map.
  record <- function(lengths, mask = 0x4b) {
    map <- as.integer(lengths + 1L)
    map[1] <- map[1] + bitwShiftL(2L, 12L)
    payload <- c(
      as.raw(c(mask, 4 * length(map), 0)), writeBin(map, raw()),
      as.raw(c(2, 0, 0x8c, 64, 0x80, 2, 0x30, 0, 0))
    )
    with_digest(c(file_header(bytes), varints(258), as.raw(c(4, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(record(c(128L, 128L))), integer(64L))
  expect_error(rws_unserialize(record(c(128L, 128L), 0x53)), "invalid record streams")
  for (bad in list(256L, c(124L, 132L), rep(36L, 7L)))
    expect_error(rws_unserialize(record(bad)), "invalid adjacent column length")
})

test_that("a digits marker requires its feature, a valid shape and plain whole numbers", {
  source("fixtures/values.R", local = TRUE)
  header <- set_features(file_header(rws_serialize(1L, "compact")), "digits")
  marker <- as.raw(c(238, rep(255, 8), 1))
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  item <- function(numbers = 7L, form = 1L, prefix = "", suffix = "", tag = if (is.double(numbers)) 13L else 12L) {
    affix <- c(charToRaw(prefix), charToRaw(suffix))
    shape <- c(as.raw(c(form, nchar(prefix, "bytes"), nchar(suffix, "bytes"))), affix)
    c(as.raw(16), marker, shape, as.raw(tag), varints(length(numbers)), writeBin(numbers, raw(), endian = "little"))
  }
  object <- function(...) with_digest(c(header, stored(c(item(...), as.raw(31)))))
  read <- function(...) rws_unserialize(object(...))

  expect_identical(read(), "7")
  expect_identical(read(c(0L, 7L, 1234L, NA_integer_), 3L, "a-", "/z"), c("a-000/z", "a-007/z", "a-1234/z", NA))
  expect_identical(read(c(7L, 7L, NA_integer_, NA_integer_, 8L), 0x81L), c("7", "7", NA, NA, "8"))
  expect_identical(read(.Machine$integer.max), "2147483647")
  expect_identical(read(c(0, 999999999999999, NA_real_), 15L), c("000000000000000", "999999999999999", NA))
  wide <- strrep("x", 64L)
  expect_identical(read(prefix = wide, suffix = wide), paste0(wide, "7", wide))

  # The item, and then the strings with the id 'id' and with the first.
  referred <- function(numbers, form, id) {
    data <- c(as.raw(c(17, 2)), item(numbers, form), as.raw(c(16, 2)), varints(2L * id + 1L), as.raw(c(1, 31)))
    rws_unserialize(with_digest(c(header, stored(data))))
  }

  # Every element takes a string id, or with 0x80 only the first of each
  # number. The writer can leave the flag out where strings repeat.
  for (form in c(1L, 0x81L)) {
    out <- referred(c(7L, 7L, NA, 8L), form, if (form == 1L) 2L else 1L)
    expect_identical(out, list(c("7", "7", NA, "8"), c("8", "7")))
  }

  # The reader moves these to other slots, since they all start at one. If
  # it lost any, the zero after them would not have the next id.
  for (real in c(FALSE, TRUE)) {
    numbers <- clustered_numbers(real)[1:8192]
    strings <- sprintf("%.0f", numbers)
    expect_identical(
      referred(c(numbers, numbers, if (real) 0 else 0L), 0x81L, length(numbers)),
      list(c(strings, strings, "0"), c("0", strings[1L]))
    )
  }

  # Split anywhere, the item is the same in two blocks as in one.
  for (numbers in list(c(5L, 12L, 5L, NA), c(5e9, NA, 5e9))) {
    whole <- object(numbers, 0x83L, "ab-", "/z")
    data <- whole[seq.int(length(header) + 3L, length(whole) - digest_size)]
    expect_identical(with_digest(c(header, stored(data))), whole)
    for (i in seq_len(length(data) - 1L)) {
      split <- with_digest(c(header, stored(data[seq_len(i)]), stored(data[-seq_len(i)])))
      expect_identical(rws_unserialize(split), rws_unserialize(whole))
    }
  }

  unmarked <- redigest(set_features(object(), "digits", value = FALSE))
  expect_error(rws_unserialize(unmarked), "unexpected strings of digits")
  for (form in c(0L, 16L, 0x80L, 0x90L))
    expect_error(read(form = form), "invalid shape for strings of digits")
  longer <- strrep("x", 65L)
  expect_error(read(prefix = longer), "invalid shape for strings of digits")
  expect_error(read(suffix = longer), "invalid shape for strings of digits")
  expect_error(read(suffix = intToUtf8(233L)), "invalid text around digits")
  zero <- object(prefix = "x")
  at <- length(header) + 1L + 1L + 1L + length(marker) + 3L + 1L
  expect_identical(zero[at], charToRaw("x"))
  zero[at] <- as.raw(0)
  expect_error(rws_unserialize(redigest(zero)), "invalid text around digits")

  # a logical or character vector, and a shared or attributed one
  for (tag in c(10, 16, 0x2c, 0x8c))
    expect_error(read(tag = tag), "invalid numbers for strings of digits")
  for (form in c(1L, 0x81L)) {
    for (number in list(-1L, -1, 0.5, 1e15, -0.0, fixture_nan, Inf, -Inf))
      expect_error(read(number, form), "invalid number for a string of digits")
  }

  # Sixteen constant blocks of 65,536 numbers reach the vector limit.
  limit <- function(extra) {
    prefix <- stored(c(as.raw(16), marker, as.raw(c(0x81, 0, 0, 12)), varints(2^20 + extra)))
    zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
    last <- stored(c(raw(4L * extra), as.raw(31)))
    with_digest(c(header, prefix, rep(zeros, 16L), last))
  }
  expect_identical(rws_unserialize(limit(0L)), rep("0", 2^20))
  expect_error(rws_unserialize(limit(1L)), "too many strings of digits")
})
