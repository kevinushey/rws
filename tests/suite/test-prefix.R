test_that("compact can reuse the preceding text block and still decode independently written blocks", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(202)
    block <- function() paste(sample(letters, 2^18, TRUE), collapse = "")
    a <- block()
    b <- block()
    x <- list(paste0(a, a, b, b), runif(65536), paste0(b, a, a))
    balanced <- rws_serialize(x, "balanced")
    expect_false(any(written_blocks(balanced)$method == 3L))
    Sys.setenv(RWS_TEXT_PREFIX = 1)
    enabled <- rws_serialize(x, "balanced")
    expect_true(any(written_blocks(enabled)$method == 3L))
    expect_lt(length(enabled), length(balanced))
    expect_true(identical(rws_unserialize(enabled), x))
    Sys.setenv(RWS_TEXT_PREFIX = 0)
    expect_true(identical(rws_serialize(x, "balanced"), balanced))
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
      start <- length(file_header(bytes)) + 1L + sum(blocks$written[blocks$payload < at])
      method <- varint_at(bytes, start)[2]
      bad <- bytes
      bad[method] <- as.raw(0x13)
      expect_error(rws_unserialize(bad), "invalid text prefix")
      for (n in 1:4) {
        bad <- bytes
        bad[method + 1L] <- as.raw(n)
        expect_error(rws_unserialize(bad), "invalid text prefix")
      }
      bad <- bytes
      bad[at + 4L] <- as.raw(0L)
      expect_error(rws_unserialize(bad), "invalid compressed block")
      # A filtered vector and its short metadata break the run.
      # The final repeat can only use the two preceding full blocks.
      bad <- bytes
      last <- blocks$payload[utils::tail(matches, 1L)]
      expect_identical(readBin(bytes[last + 0:3], integer(), 1L), 524288L)
      bad[last + 0:3] <- writeBin(786432L, raw())
      expect_error(rws_unserialize(bad), "invalid text prefix")

      # A dependent first block has no source for the prefix.
      bad <- bytes
      start <- length(file_header(bytes)) + 1L
      method <- varint_at(bytes, start)[2]
      bad[method] <- as.raw(3L)
      expect_error(rws_unserialize(bad), "invalid text prefix")
      bytes[12] <- as.raw(bitwAnd(as.integer(bytes[12]), 253L))
      expect_error(rws_unserialize(bytes), "invalid text prefix")
    }
    # A matching tail is eligible starting at 4 KiB.
    Sys.unsetenv("RWS_TEXT_PREFIX")
    for (n in 4095:4096) {
      text <- paste0(a, substr(a, 1, n))
      bytes <- rws_serialize(text, "compact")
      blocks <- written_blocks(bytes)
      expect_identical(blocks$method[blocks$size == n] == 3L, n == 4096L)
      expect_true(identical(rws_unserialize(bytes), text))
    }

    # A direct raw vector can look like unfiltered text to the reader.
    # Only the suffix requested by the next frame may be used.
    Sys.setenv(RWS_TEXT_PREFIX = 1)
    # The raw bytes start with dictionary magic, so treating the
    # whole history as a raw prefix would also fail the magic check.
    direct <- charToRaw(b)
    direct[1:4] <- as.raw(c(0x37, 0xa4, 0x30, 0xec))
    mixed <- list(direct, substr(b, 1, 12000), paste0(a, a))
    encoded <- rws_serialize(mixed, "compact")
    blocks <- written_blocks(encoded)
    match <- utils::tail(which(blocks$method == 3L), 1)
    expect_true(length(match) == 1L)
    at <- blocks$payload[match]
    used <- readBin(encoded[at + 0:3], integer(), 1L)
    expect_identical(used, as.integer(sum(blocks$size[match - 1:2])))
    expect_true(used < sum(blocks$size[match - 1:3]))
    expect_identical(rws_unserialize(encoded), mixed)

    # The final buffer mixes atomic data and text. The earlier string
    # still supplies a prefix even though the integers share the block.
    buffered <- list(a, c(1L, 2L), substr(a, 1, 12000))
    encoded <- rws_serialize(buffered, "compact")
    expect_identical(utils::tail(written_blocks(encoded)$method, 1L), 3L)
    Sys.setenv(RWS_TEXT_PREFIX = 0)
    expect_lt(length(encoded), length(rws_serialize(buffered, "compact")))
    expect_identical(rws_unserialize(encoded), buffered)
    Sys.setenv(RWS_TEXT_PREFIX = 1)

    magic <- rawToChar(c(direct, direct))
    Encoding(magic) <- "bytes"
    bytes <- rws_serialize(magic, "compact")
    expect_false(any(written_blocks(bytes)$method == 3L))
    expect_identical(charToRaw(rws_unserialize(bytes)), charToRaw(magic))

    # The writer starts over at the buffered text. The requested
    # suffix spans the end of the reader's circular buffer.
    payload <- c(rep(direct, 7), direct[seq_len(2^18 - 65536)])
    wrapped <- list(payload, substr(a, 1, 12000), paste0(b, b))
    bytes <- rws_serialize(wrapped, "compact")
    expect_true(any(written_blocks(bytes)$method == 3L))
    expect_true(identical(rws_unserialize(bytes), wrapped))

    # The second block compresses well on its own. A losing prefix
    # trial must leave even the version bits unchanged.
    separate <- paste0(strrep("a", 2^18), strrep("b", 2^18))
    for (control in list(a, separate, runif(131072), charToRaw(paste0(a, a)))) {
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
    # The last two blocks repeat exactly eight blocks back, after
    # the window has rolled past the start of the string.
    x <- paste0(pieces[c(1:10, 3, 4)], collapse = "")
    plain <- rws_serialize(x, "compact")
    Sys.setenv(RWS_TEXT_PREFIX = 1)
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes), length(plain) * 0.90)
    blocks <- written_blocks(bytes)
    at <- utils::tail(blocks$payload[blocks$size == 2^18], 1L)
    expect_true(blocks$method[blocks$payload == at] == 3L)
    expect_identical(readBin(bytes[at + 0:3], integer(), 1L), 2097152L)
    expect_identical(rws_unserialize(bytes), x)
    bytes[at + 0:3] <- writeBin(2097153L, raw())
    expect_error(rws_unserialize(bytes), "invalid text prefix")
  })
})
