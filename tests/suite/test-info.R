test_that("rws_info() describes a workspace and an object in every mode", {
  file <- tempfile()
  on.exit(unlink(file))
  workspace <- list2env(list(x = runif(100), y = letters))

  for (mode in c("none", "fast", "balanced", "compact")) {
    expected <- list(
      content = "workspace",
      format = 2L,
      compressed = mode != "none",
      rws_version = packageVersion("rws"),
      r_version = getRversion(),
      encoding = native_encoding()
    )

    rws_save(file, workspace, compress = mode)
    expect_identical(rws_info(file), expected)

    rws_write(workspace$x, file, compress = mode)
    expected$content <- "object"
    expect_identical(rws_info(file), expected)
  }

  # the default, as for rws_save() and rws_load()
  expect_identical(formals(rws_info)$file, formals(rws_load)$file)
})

test_that("rws_info() reports what a header says, whatever this build wrote", {
  file <- tempfile()
  on.exit(unlink(file))
  bytes <- rws_serialize(42L, "none")
  end <- bitmap_end(bytes)
  info <- function(bytes) {
    writeBin(bytes, file)
    rws_info(file)
  }

  # the versions of another writer, and what a later one puts after them
  other <- as.raw(c(1, 22, 255, 3, 6, 3))
  for (writer in list(other, c(other, as.raw(7)), c(other, raw(249)))) {
    replaced <- c(bytes[seq_len(end)], as.raw(length(writer)), writer, bytes[-seq_len(end + 7L)])
    described <- info(replaced)
    expect_identical(described$rws_version, package_version("1.22.255"))
    expect_identical(described$r_version, R_system_version("3.6.3"))
    expect_identical(described$encoding, native_encoding())
  }

  # the longest name of an encoding, and a header without one
  name <- strrep("x", 63L)
  after <- bytes[-seq_along(file_header(bytes))]
  named <- c(set_features(bytes[seq_len(end + 7L)], "encoding"), as.raw(63L), charToRaw(name), after)
  expect_identical(info(named)$encoding, name)
  unnamed <- c(set_features(bytes[seq_len(end + 7L)], "encoding", value = FALSE), after)
  expect_identical(info(unnamed)$encoding, NA_character_)
  expect_identical(rws_unserialize(redigest(unnamed)), 42L)

  # the frozen files, whose blocks rws 0.3.0 wrote
  fixtures <- list.files(file.path("fixtures", "v2"), pattern = "[.]rws$", full.names = TRUE)
  expect_gt(length(fixtures), 0L)
  contents <- c(w = "workspace", o = "object")
  for (fixture in fixtures) {
    header <- readBin(fixture, "raw", 64L)
    described <- rws_info(fixture)
    expect_identical(described$content, contents[[rawToChar(header[9])]])
    expect_identical(described$format, 2L)
    expect_identical(described$rws_version, package_version("0.3.0"))
    expect_identical(described$compressed, has_feature(header, "blocks"))
  }
})

test_that("rws_info() describes a file that this build cannot read like any other", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(a = 1)), compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  expected <- rws_info(file)

  # Bit 63 is unassigned, and so is every bit of a longer bitmap.
  for (n in c(8L, 9L, 255L)) {
    bits <- c(saved[flags_byte], raw(n - 2L), as.raw(0x80))
    writeBin(with_bitmap(saved, bits), file)
    expect_identical(rws_info(file), expected)
    expect_error(rws_load(file, new.env()), "unsupported")
  }

  # the first bit without a use yet, in the shortest bitmap that has it
  free <- min(setdiff(0:127, feature_bits))
  bits <- c(saved[flags_byte], raw(free %/% 8L - 1L), as.raw(bitwShiftL(1L, free %% 8L)))
  writeBin(with_bitmap(saved, bits), file)
  expect_identical(rws_info(file), expected)
  expect_error(rws_load(file, new.env()), "unsupported")

  # a longer bitmap that requires nothing more
  for (n in c(8L, 9L, 255L)) {
    writeBin(with_bitmap(saved, c(saved[flags_byte], raw(n - 1L))), file)
    expect_identical(rws_info(file), expected)
    expect_identical(rws_load(file, new.env()), "a")
  }
})

test_that("rws_info() reads the header and nothing after it", {
  file <- tempfile()
  on.exit(unlink(file))
  x <- runif(1e5)
  rws_write(x, file)
  bytes <- readBin(file, "raw", file.size(file))
  expected <- rws_info(file)

  # damage after the header, which a reader finds
  damaged <- bytes
  at <- length(bytes) %/% 2L
  damaged[at] <- xor(damaged[at], as.raw(1))
  writeBin(damaged, file)
  expect_identical(rws_info(file), expected)
  expect_error(rws_read(file), "corrupt or truncated")

  # a file cut short after the header, with room for a digest
  writeBin(bytes[seq_len(length(file_header(bytes)) + digest_size)], file)
  expect_identical(rws_info(file), expected)
  expect_error(rws_read(file), "corrupt or truncated")

  # a wrapper that would run on a read, and a package that would be loaded
  set_wrapper("rws_info_test", function(x) unclass(x), function(x) stop("unwrap called"))
  on.exit(set_wrapper("rws_info_test"), add = TRUE)
  rws_write(structure(list(1), class = "rws_info_test"), file)
  expect_error(rws_read(file), "unwrap called")
  expect_identical(rws_info(file)$content, "object")
})

test_that("rws_info() stops for a file that is not one of this format", {
  file <- tempfile()
  on.exit(unlink(file))
  fails <- function(message, class) {
    expect_error(rws_info(file), message)
    expect_identical(class(tryCatch(rws_info(file), error = identity))[1:2], c(class, "rws_error"))
  }
  fails("cannot open", "rws_io_error")

  saveRDS(1, file)
  fails("input was not written by rws", "rws_corrupt_error")
  writeBin(raw(), file)
  fails("corrupt or truncated", "rws_corrupt_error")

  bytes <- rws_serialize(42L, "none")
  stops <- function(at, value, message, class = "rws_corrupt_error") {
    bytes[at] <- as.raw(value)
    writeBin(bytes, file)
    fails(message, class)
  }
  stops(10, 1, "format version 1, but rws reads only version 2", "rws_unsupported_error")
  stops(9, charToRaw("W"), "unknown content type")
  stops(bitmap_end(bytes) + 1L, 5, "invalid writer version")
  stops(writer_end(bytes) + 1L, 0, "invalid encoding name")
  stops(writer_end(bytes) + 2L, 0xe9, "invalid encoding name")

  # a header that ends early
  header <- file_header(bytes)
  for (n in c(4L, 10L, bitmap_end(bytes), writer_end(bytes) - 1L, length(header) - 1L)) {
    writeBin(c(header[seq_len(n)], raw(digest_size)), file)
    fails(if (n < 8L) "not written by rws" else "unexpected end of input", "rws_corrupt_error")
  }

  expect_error(rws_info(NA_character_), "'file' must be a single string")
  expect_error(rws_info(c(file, file)), "'file' must be a single string")
  expect_error(rws_info(42), "'file' must be a single string")
})
