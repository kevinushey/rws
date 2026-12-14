test_that("compact can reuse the preceding text block and still decode independently written blocks", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(202)
    block <- function() paste(sample(letters, 2^18, TRUE), collapse = "")
    a <- block()
    b <- block()
    x <- list(paste0(a, a, b, b), runif(65536), paste0(b, a, a))
    Sys.setenv(RWS_TEXT_PREFIX = 0)
    independent <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_TEXT_PREFIX")
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes), 0.8 * length(independent))
    expect_true(bitwAnd(as.integer(bytes[12]), 2L) != 0L)
    expect_true(identical(bytes, written_bytes(x, "compact")))
    Sys.setenv(RWS_TEXT_PREFIX = 0)
    expect_identical(rws_unserialize(bytes), x)
    file <- tempfile()
    on.exit(unlink(file))
    writeBin(bytes, file)
    expect_identical(rws_read(file), x)
    blocks <- written_blocks(bytes)
    matches <- which(blocks$method == 3L)
    expect_true(length(matches) >= 3L)
    if (length(matches)) {
      bad <- bytes
      at <- blocks$payload[matches[1]]
      for (n in c(0L, 4095L, 2097153L)) {
        bad[at + 0:3] <- writeBin(n, raw())
        expect_error(rws_unserialize(bad), "invalid text prefix")
      }
      bad <- bytes
      bad[at + 4L] <- as.raw(0L)
      expect_error(rws_unserialize(bad), "invalid compressed block")
      # A dependent first block has no source for the prefix.
      bad <- bytes
      start <- length(file_header(bytes)) + 1L
      method <- varint_at(bytes, start)[2]
      bad[method] <- as.raw(3L)
      expect_error(rws_unserialize(bad), "invalid text prefix")
      bytes[12] <- as.raw(bitwAnd(as.integer(bytes[12]), 253L))
      expect_error(rws_unserialize(bytes), "invalid text prefix")
    }
    # A direct raw vector can look like unfiltered text to the reader.
    # Only the suffix requested by the next frame may be used.
    Sys.setenv(RWS_TEXT_PREFIX = 1)
    mixed <- list(charToRaw(paste0(b, b)), paste0(a, a), charToRaw(b), paste0(b, b))
    encoded <- rws_serialize(mixed, "compact")
    expect_true(any(written_blocks(encoded)$method == 3L))
    expect_identical(rws_unserialize(encoded), mixed)

    for (control in list(a, runif(131072), charToRaw(paste0(a, a)))) {
      Sys.setenv(RWS_TEXT_PREFIX = 0)
      plain <- rws_serialize(control, "compact")
      Sys.unsetenv("RWS_TEXT_PREFIX")
      expect_true(identical(plain, rws_serialize(control, "compact")))
    }
  })
})

test_that("text references span intervening blocks and roll over at two MiB", {
  compression_test({
    set.seed(1202)
    make <- function() paste(sample(letters, 2^18, TRUE), collapse = "")
    pieces <- replicate(10L, make())
    # The first match crosses two blocks. The other spans four blocks
    # after the start of the window has moved.
    x <- paste0(pieces[c(1:3, 1, 4:10, 7)], collapse = "")
    plain <- rws_serialize(x, "compact")
    Sys.setenv(RWS_TEXT_PREFIX = 1)
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes), length(plain) * 0.90)
    expect_true(sum(written_blocks(bytes)$method == 3L) >= 2L)
    expect_identical(rws_unserialize(bytes), x)
  })
})
