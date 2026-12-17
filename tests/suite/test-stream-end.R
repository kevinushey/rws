test_that("file and memory readers require exactly one stream", {
  file <- tempfile()
  on.exit(unlink(file))

  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(42L, mode)
    writeBin(bytes, file)
    expect_identical(rws_read(file), 42L)
    expect_identical(rws_unserialize(bytes), 42L)

    short <- bytes[-length(bytes)]
    writeBin(short, file)
    expect_error(rws_read(file), "unexpected end")
    expect_error(rws_unserialize(short), "unexpected end")
    for (extra in list(as.raw(0), rws_serialize(58L, mode))) {
      long <- c(bytes, extra)
      writeBin(long, file)
      expect_error(rws_read(file), "trailing")
      expect_error(rws_unserialize(long), "trailing")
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
  bytes <- c(header, as.raw(c(3, 0, 0, 0x1f, 0)))
  expect_error(rws_unserialize(bytes), "trailing")
  file <- tempfile()
  on.exit(unlink(file))
  writeBin(bytes, file)
  expect_error(rws_read(file), "trailing")
})

test_that("a file can have trailing bytes beyond the reader's buffer", {
  file <- tempfile()
  on.exit(unlink(file))

  # End exactly at the first 256 KiB read, with the extra byte still on disk.
  for (mode in c("none", "fast")) {
    header <- file_header(rws_serialize(NULL, mode))
    size <- 2^18 - length(header)
    if (mode == "fast") {
      size <- size - 4L # three-byte decoded length and stored method
      header <- c(header, varints(size), as.raw(0))
    }
    data <- raw(size - 5L) # tag, three-byte length and end marker
    bytes <- c(header, as.raw(0x0f), varints(length(data)), data, as.raw(0x1f))
    expect_length(bytes, 2^18)
    writeBin(bytes, file)
    expect_identical(rws_read(file), data)
    writeBin(c(bytes, as.raw(1)), file)
    expect_error(rws_read(file), "trailing")
  }
})
