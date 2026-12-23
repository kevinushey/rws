test_that("file and memory readers require exactly one stream", {
  file <- tempfile()
  on.exit(unlink(file))

  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(42L, mode)
    writeBin(bytes, file)
    expect_identical(rws_read(file), 42L)
    expect_identical(rws_unserialize(bytes), 42L)

    # A file is decoded before its digest is checked, and memory after.
    short <- bytes[-length(bytes)]
    writeBin(short, file)
    expect_error(rws_read(file), "unexpected end")
    expect_error(rws_unserialize(short), "checksum mismatch")
    expect_error(rws_unserialize(with_digest(without_digest(short))), "unexpected end")
    for (extra in list(as.raw(0), rws_serialize(58L, mode))) {
      long <- c(bytes, extra)
      writeBin(long, file)
      expect_error(rws_read(file), "trailing")
      expect_error(rws_unserialize(long), "checksum mismatch")
      expect_error(rws_unserialize(redigest(long)), "trailing")
    }

    rws_save(file, list2env(list(x = 42L, y = 58L)), mode)
    saved <- readBin(file, "raw", file.size(file))
    into <- new.env()
    expect_identical(rws_load(file, into), c("x", "y"))
    expect_identical(into$x, 42L)

    # A load that fails leaves the destination as it was.
    into <- list2env(list(x = 0L))
    writeBin(saved[-length(saved)], file)
    expect_error(rws_load(file, into), "unexpected end")
    expect_identical(as.list(into), list(x = 0L))
    for (extra in list(as.raw(0), saved)) {
      writeBin(c(saved, extra), file)
      expect_error(rws_load(file, into), "trailing")
      expect_identical(as.list(into), list(x = 0L))
    }
  }
})

test_that("the end marker must finish the last decoded block", {
  # One stored block containing NULL, the end marker and one extra byte.
  header <- file_header(rws_serialize(NULL, "fast"))
  bytes <- with_digest(c(header, as.raw(c(3, 0, 0, 0x1f, 0))))
  expect_error(rws_unserialize(bytes), "trailing")
  file <- tempfile()
  on.exit(unlink(file))
  writeBin(bytes, file)
  expect_error(rws_read(file), "trailing")
})

test_that("a file can have trailing bytes beyond the reader's buffer", {
  file <- tempfile()
  on.exit(unlink(file))

  # The reader takes the header up to the end of its bitmap on its own.
  # End the stream exactly at the first 256 KiB read after that, with the
  # digest and an extra byte still on disk.
  for (mode in c("none", "fast")) {
    header <- file_header(rws_serialize(NULL, mode))
    size <- 2^18 + bitmap_end(header) - length(header)
    if (mode == "fast") {
      size <- size - 4L # three-byte decoded length and stored method
      header <- c(header, varints(size), as.raw(0))
    }
    data <- raw(size - 5L) # tag, three-byte length and end marker
    stream <- c(header, as.raw(0x0f), varints(length(data)), data, as.raw(0x1f))
    expect_length(stream, bitmap_end(header) + 2^18)
    bytes <- with_digest(stream)
    writeBin(bytes, file)
    expect_identical(rws_read(file), data)
    writeBin(c(bytes, as.raw(1)), file)
    expect_error(rws_read(file), "trailing")
  }
})

test_that("a changed byte that still decodes is reported in every mode", {
  file <- tempfile()
  on.exit(unlink(file))

  # Random bytes are stored as they are, even with compression.
  set.seed(304)
  x <- as.raw(sample(0:255, 1e5, replace = TRUE))
  changed_x <- x
  changed_x[50001] <- xor(x[50001], as.raw(1))

  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    at <- grepRaw(x[50001:50032], bytes, fixed = TRUE)
    expect_length(at, 1L)
    changed <- bytes
    changed[at] <- xor(bytes[at], as.raw(1))
    expect_identical(rws_unserialize(redigest(changed)), changed_x)

    expect_error(rws_unserialize(changed), "checksum mismatch")
    writeBin(changed, file)
    expect_error(rws_read(file), "checksum mismatch")

    rws_save(file, list2env(list(x = x)), mode)
    saved <- readBin(file, "raw", file.size(file))
    at <- grepRaw(x[50001:50032], saved, fixed = TRUE)
    saved[at] <- xor(saved[at], as.raw(1))
    writeBin(saved, file)
    into <- list2env(list(x = 0L))
    expect_error(rws_load(file, into), "checksum mismatch")
    expect_identical(as.list(into), list(x = 0L))
  }
})

test_that("a damaged file is rejected before R reads what it serialized", {
  file <- tempfile()
  on.exit(unlink(file))

  # A compact sequence and compiled code are stored as R serializes them.
  # R's unserialize() can crash on bytes that it did not write, or ask for
  # gigabytes, so it is given none of a file that does not match its digest.
  compiled <- compiler::cmpfun(sourceless_fn())
  expect_true(is_compiled(compiled))
  for (x in list(1:10, compiled)) {
    bytes <- rws_serialize(x, compress = FALSE)
    writeBin(bytes, file)
    expect_identical(rws_read(file), x)

    # what R's serialization begins with, in the binary format and version 3
    serialized <- grepRaw(as.raw(c(0x42, 0x0a, 3, 0, 0, 0)), bytes, fixed = TRUE)
    expect_length(serialized, 1L)

    # Every bit from there on, the digest included.
    expected <- "rws: input is corrupt or truncated (checksum mismatch)"
    for (at in serialized:length(bytes)) {
      for (bit in 0:7) {
        changed <- bytes
        changed[at] <- xor(bytes[at], as.raw(2^bit))
        writeBin(changed, file)
        condition <- tryCatch(rws_read(file), error = identity)
        if (!inherits(condition, "rws_corrupt_error") || !identical(conditionMessage(condition), expected))
          expect_identical(c(byte = at, bit = bit, conditionMessage(condition)), expected)
      }
    }
  }
})

test_that("a file is read on from where it was compared with its digest", {
  file <- tempfile()
  on.exit(unlink(file))

  unwrapped <- 0L
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    structure(list(value = value), class = "rws_counted")
  }
  set_wrapper("rws_counted", function(x) x$value, unwrap)

  # More follows what R serialized than the reader has read ahead, and the
  # second such item finds the file compared already. The unwrap method
  # runs between the two, if the reader gets that far.
  set.seed(621)
  counted <- structure(list(value = letters), class = "rws_counted")
  x <- list(runif(10), 1:10, counted, runif(1e5), compiler::cmpfun(sourceless_fn()), sample(1e5), 2:20)
  for (mode in c("none", "fast", "balanced", "compact")) {
    rws_write(x, file, mode)
    unwrapped <- 0L
    expect_identical(rws_read(file), x)
    expect_identical(unwrapped, 1L)

    # A change in the last byte is found before R reads the first item.
    bytes <- readBin(file, "raw", file.size(file))
    bytes[length(bytes)] <- xor(bytes[length(bytes)], as.raw(1))
    writeBin(bytes, file)
    unwrapped <- 0L
    expect_error(rws_read(file), "checksum mismatch")
    expect_identical(unwrapped, 0L)

    rws_save(file, list2env(list(x = x, y = x[[4]])), mode)
    into <- new.env()
    expect_identical(rws_load(file, into), c("x", "y"))
    expect_identical(into$x, x)
    expect_identical(into$y, x[[4]])
  }
})

test_that("a file cut short before it is compared with its digest is rejected", {
  file <- tempfile()
  on.exit(unlink(file))

  cut <- 0L
  cutting <- function(value) {
    if (cut > 0L)
      writeBin(head(bytes, -cut), file)

    structure(list(value = value), class = "rws_cutting")
  }
  set_wrapper("rws_cutting", function(x) x$value, cutting)

  unwrapped <- 0L
  counting <- function(value) {
    unwrapped <<- unwrapped + 1L
    structure(list(value = value), class = "rws_counted")
  }
  set_wrapper("rws_counted", function(x) x$value, counting)

  # The first method runs before the comparison, which the sequence asks
  # for, and the second one after it. What is cut is the end of the digest,
  # or of a vector that the reader has not read yet.
  set.seed(621)
  x <- list(
    structure(list(value = 1), class = "rws_cutting"),
    1:10,
    structure(list(value = 2), class = "rws_counted"),
    runif(1e5)
  )
  for (mode in c("none", "balanced")) {
    rws_write(x, file, mode)
    bytes <- readBin(file, "raw", file.size(file))
    # the reader has at most 256 KiB of the file when the first method runs
    expect_gt(length(bytes), 2^18 + 2000L)

    for (n in c(0L, 1L, 1000L)) {
      writeBin(bytes, file)
      cut <- n
      unwrapped <- 0L
      if (n == 0L) {
        expect_identical(rws_read(file), x)
      } else {
        condition <- tryCatch(rws_read(file), error = identity)
        expect_true(inherits(condition, "rws_corrupt_error"))
        expect_match(conditionMessage(condition), "unexpected end")
      }
      expect_identical(unwrapped, as.integer(n == 0L))
    }
  }
})

test_that("a damaged raw vector is rejected before any unwrap callback runs", {
  unwrapped <- 0L
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    structure(list(value = value), class = "rws_counted")
  }
  set_wrapper("rws_counted", function(x) x$value, unwrap)

  x <- structure(list(value = 1:10), class = "rws_counted")
  for (mode in c("none", "balanced")) {
    bytes <- rws_serialize(x, mode)
    unwrapped <- 0L
    expect_identical(rws_unserialize(bytes), x)
    expect_identical(unwrapped, 1L)

    changed <- bytes
    last <- length(bytes)
    changed[last] <- xor(bytes[last], as.raw(1))
    unwrapped <- 0L
    expect_error(rws_unserialize(changed), "checksum mismatch")
    expect_identical(unwrapped, 0L)
  }
})

test_that("a file that changes size while it is read is rejected", {
  file <- tempfile()
  change <- "none"
  unwrap <- function(value) {
    if (change == "grow")
      cat("x", file = file, append = TRUE)
    if (change == "shrink")
      writeBin(head(bytes, -1L), file)

    structure(list(value = value), class = "rws_resized")
  }
  set_wrapper("rws_resized", function(x) x$value, unwrap)
  on.exit(unlink(file))

  # The reader takes the size of the file when it opens it, and reads up
  # to the digest. Only reading the digest and looking for the end of the
  # file see a change since.
  x <- structure(list(value = 1:10), class = "rws_resized")
  for (mode in c("none", "balanced")) {
    rws_write(x, file, mode)
    bytes <- readBin(file, "raw", file.size(file))
    change <- "none"
    expect_identical(rws_read(file), x)

    change <- "grow"
    expect_error(rws_read(file), "trailing")

    writeBin(bytes, file)
    change <- "shrink"
    expect_error(rws_read(file), "unexpected end")
  }
})

test_that("the digest covers the header, which it hashes last", {
  file <- tempfile()
  on.exit(unlink(file))

  # Frame cells are a feature that a reader knows, which nothing here uses.
  for (mode in c("none", "balanced")) {
    bytes <- rws_serialize(1:10, mode)
    expect_false(has_feature(bytes, "frame_cells"))
    marked <- set_features(bytes, "frame_cells")
    expect_identical(rws_unserialize(redigest(marked)), 1:10)

    expect_error(rws_unserialize(marked), "checksum mismatch")
    writeBin(marked, file)
    expect_error(rws_read(file), "checksum mismatch")
  }
})

test_that("tests give a stream the digest that writers give it", {
  for (mode in c("none", "fast", "balanced", "compact")) {
    x <- list(1:1e5, runif(1e4), letters)
    expect_identical(redigest(rws_serialize(x, mode)), rws_serialize(x, mode))
    expect_identical(redigest(written_bytes(x, mode)), written_bytes(x, mode))
  }
})

test_that("input too short for a header and a digest is truncated", {
  bytes <- rws_serialize(NULL)
  end <- bitmap_end(bytes)
  for (n in c(end, end + digest_size - 1L)) {
    short <- bytes[seq_len(n)]
    expect_error(rws_unserialize(short), "unexpected end")

    file <- tempfile()
    writeBin(short, file)
    expect_error(rws_read(file), "unexpected end")
    unlink(file)
  }
})

test_that("a short file that is not rws's is reported as such", {
  file <- tempfile()
  on.exit(unlink(file))

  # Shorter than a header and a digest, though not shorter than the magic.
  for (text in c("hello world\n", "not an rws file\n")) {
    writeBin(charToRaw(text), file)
    expect_error(rws_read(file), "not written by rws")
    expect_error(rws_unserialize(charToRaw(text)), "not written by rws")
  }
})
