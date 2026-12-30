# The classes that callers tell rws's errors apart by: see "Errors" in
# ?rws_save, and in inst/include/rws.h for programs that call the library.

# The classes of the error that 'expr' ends with, or NULL if it has none.
error_classes <- function(expr) {
  condition <- tryCatch(expr, error = identity)
  if (inherits(condition, "error"))
    class(condition)
}

classes_of <- function(...) c(..., "rws_error", "error", "condition")

test_that("input that is not a whole stream of rws's is an rws_corrupt_error", {
  file <- tempfile()
  on.exit(unlink(file))
  corrupt <- classes_of("rws_corrupt_error")
  bytes <- rws_serialize(as.numeric(1:100))

  check <- function(bytes, message) {
    expect_identical(error_classes(rws_unserialize(bytes)), corrupt)
    expect_error(rws_unserialize(bytes), message)

    writeBin(bytes, file)
    expect_identical(error_classes(rws_read(file)), corrupt)
    expect_error(rws_read(file), message)
  }

  check(bytes[1:40], "corrupt or truncated")
  check(replace(bytes, length(bytes), !bytes[length(bytes)]), "checksum mismatch")
  check(c(bytes, as.raw(0)), "corrupt or truncated")
  check(raw(), "unexpected end of input")
  check(serialize(1, NULL), "not written by rws")

  rws_save(file, list2env(list(a = bytes)))
  saved <- readBin(file, "raw", file.size(file))
  writeBin(saved[1:40], file)
  expect_identical(error_classes(rws_load(file, new.env())), corrupt)
})

test_that("an error that damage can cause is an rws_corrupt_error for a file that does not match its checksum", {
  file <- tempfile()
  on.exit(unlink(file))
  corrupt <- classes_of("rws_corrupt_error")
  plain <- classes_of()

  # With the digest of the changed bytes, each is the error that it is in
  # memory, where the digest is compared first.
  check <- function(bytes, message) {
    writeBin(bytes, file)
    expect_identical(error_classes(rws_read(file)), corrupt)
    expect_error(rws_read(file), "checksum mismatch")
    expect_identical(error_classes(rws_unserialize(bytes)), corrupt)

    writeBin(redigest(bytes), file)
    expect_identical(error_classes(rws_read(file)), plain)
    expect_error(rws_read(file), message)
    expect_identical(error_classes(rws_unserialize(redigest(bytes))), plain)
  }

  # the content byte, which follows the magic
  workspace <- rws_serialize(1, compress = FALSE)
  workspace[9] <- charToRaw("w")
  check(workspace, "holds a workspace")

  # A decomposition is replayed from its matrix, and compared with a hash
  # of what was saved. A build that cannot replay one says so first.
  if (replays_qr()) {
    qr <- readBin("fixtures/v2/qr.rws", "raw", file.size("fixtures/v2/qr.rws"))
    at <- length(qr) - digest_size - 100L
    qr[at] <- xor(qr[at], as.raw(1))
    check(qr, "QR matrix was not restored")
  }

  rws_write(1, file)
  bytes <- readBin(file, "raw", file.size(file))
  bytes[length(bytes)] <- xor(bytes[length(bytes)], as.raw(1))
  writeBin(bytes, file)
  expect_identical(error_classes(rws_load(file, new.env())), corrupt)
})

test_that("a string with a zero byte in it is an rws_corrupt_error", {
  file <- tempfile()
  on.exit(unlink(file))
  corrupt <- classes_of("rws_corrupt_error")

  # R has no such string, and its error for one has no class of rws's. The
  # reader looks at eight bytes at a time, and then at what is left.
  strings <- list(c("short", 2L), c("a string", 2L), c("a longer string", 6L), c("a longer string", 13L))
  for (mode in c("none", "balanced")) {
    for (string in strings) {
      bytes <- rws_serialize(string[[1]], mode)
      at <- grepRaw(string[[1]], bytes, fixed = TRUE)
      expect_length(at, 1L)
      bytes[at + as.integer(string[[2]]) - 1L] <- as.raw(0)
      bytes <- redigest(bytes)

      expect_identical(error_classes(rws_unserialize(bytes)), corrupt)
      expect_error(rws_unserialize(bytes), "zero byte in a string")
      writeBin(bytes, file)
      expect_identical(error_classes(rws_read(file)), corrupt)
    }
  }
})

test_that("a symbol whose name is marked as bytes is an rws_corrupt_error (#790)", {
  file <- tempfile()
  on.exit(unlink(file))
  corrupt <- classes_of("rws_corrupt_error")

  # R has no such symbol, and its error for one has no class of rws's.
  # 'bytes' has one symbol, called name. A string's size and encoding come
  # before it, and R only marks one that is not ASCII.
  damage <- function(bytes) {
    at <- grepRaw("name", bytes, fixed = TRUE)
    expect_length(at, 1L)
    expect_identical(bytes[at - 1L], varints((4 * 4 + 0 + 1) * 2)) # native
    bytes[at - 1L] <- varints((4 * 4 + 3 + 1) * 2) # bytes
    bytes[at + 3L] <- as.raw(0xe9)
    bytes
  }

  # The digest of a file is compared once all of it is read, so there the
  # symbol comes first even where the digest does not match.
  check <- function(bytes, read) {
    for (bytes in list(damage(bytes), redigest(damage(bytes)))) {
      writeBin(bytes, file)
      expect_identical(error_classes(read(file)), corrupt)
      expect_error(read(file), "invalid symbol name")
    }
  }

  for (mode in c("none", "balanced")) {
    bytes <- rws_serialize(as.name("name"), mode)
    check(bytes, rws_read)
    expect_identical(error_classes(rws_unserialize(redigest(damage(bytes)))), corrupt)
    expect_error(rws_unserialize(redigest(damage(bytes))), "invalid symbol name")

    rws_save(file, list2env(list(name = 1)), mode)
    check(readBin(file, "raw", file.size(file)), function(file) rws_load(file, new.env()))
  }

  # the encodings that a symbol's name can have
  latin1 <- "caf\xe9"
  Encoding(latin1) <- "latin1"
  for (name in c("name", "caf\u00e9", latin1))
    expect_identical(roundtrip(as.name(name)), as.name(name))
})

test_that("input from a version that this one cannot read is an rws_unsupported_error", {
  file <- tempfile()
  on.exit(unlink(file))
  unsupported <- classes_of("rws_unsupported_error")
  bytes <- rws_serialize(1, compress = FALSE)

  check <- function(at, value, message) {
    bytes[at] <- as.raw(value)
    expect_identical(error_classes(rws_unserialize(bytes)), unsupported)
    expect_error(rws_unserialize(bytes), message)

    writeBin(bytes, file)
    expect_identical(error_classes(rws_read(file)), unsupported)
  }

  check(10, 1, "format version 1, but rws reads only version 2")

  # no bit of a ninth byte is assigned, and the reader has room for sixteen
  bytes <- with_bitmap(bytes, c(bytes[flags_byte + 0:7], raw(9)))
  check(flags_byte + 8L, 0x80, "unsupported extensions 0x800000000000000000")
  check(flags_byte + 16L, 0x80, "unsupported features in bitmap byte 17")
})

test_that("a file that cannot be opened, read or written is an rws_io_error", {
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  io <- classes_of("rws_io_error")

  missing <- file.path(dir, "missing", "object.rws")
  expect_identical(error_classes(rws_load(missing, new.env())), io)
  expect_identical(error_classes(rws_read(missing)), io)
  expect_identical(error_classes(rws_save(missing, new.env())), io)
  expect_identical(error_classes(rws_write(1, missing)), io)
  for (compress in c("fast", "balanced", "compact"))
    expect_identical(error_classes(rws_write(1, missing, compress)), io)

  # a directory is neither read nor replaced
  expect_identical(error_classes(rws_read(dir)), io)
  expect_identical(error_classes(rws_write(1, dir)), io)
})

test_that("running out of memory is an rws_memory_error", {
  expect_identical(error_classes(.Call(rws:::r_rws_no_memory)), classes_of("rws_memory_error"))
})

test_that("an error that is none of those is still an rws_error", {
  file <- tempfile()
  on.exit(unlink(file))
  plain <- classes_of()

  rws_write(1, file)
  expect_identical(error_classes(rws_load(file, new.env())), plain)
  expect_identical(error_classes(rws_save(file, 1)), plain)

  rws_save(file, list2env(list(a = 1)))
  expect_identical(error_classes(rws_read(file)), plain)

  locked <- new.env()
  lockEnvironment(locked)
  expect_identical(error_classes(rws_load(file, locked)), plain)
})

test_that("an error reports the call it was made in, as before it had a class", {
  read <- function(bytes) rws_unserialize(bytes)
  condition <- tryCatch(read(serialize(1, NULL)), error = identity)
  expect_identical(deparse(conditionCall(condition)), "rws_unserialize(bytes)")
  expect_identical(conditionMessage(condition), "rws: input was not written by rws")
})

test_that("the errors of R code that rws runs are signalled as they are", {
  mine <- structure(
    class = c("my_error", "error", "condition"),
    list(message = "not one of rws's", call = NULL)
  )
  set_wrapper("rws_failing", function(x) stop(mine), function(value) stop(mine))
  x <- structure(list(), class = "rws_failing")

  expect_identical(tryCatch(rws_serialize(x), error = identity), mine)

  set_wrapper("rws_failing", function(x) 1, function(value) stop(mine))
  expect_identical(tryCatch(rws_unserialize(rws_serialize(x)), error = identity), mine)
})
