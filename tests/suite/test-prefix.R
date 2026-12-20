test_that("compact can reuse the preceding text block and still decode independently written blocks", {
  scope_envvars(compression_switches)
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
  expect_true(has_feature(bytes, "prefix"))
  expect_true(identical(bytes, written_bytes(x, "compact")))
  Sys.setenv(RWS_TEXT_PREFIX = 0)
  expect_identical(rws_unserialize(bytes), x)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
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
      expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")
    }
    start <- length(file_header(bytes)) + 1L + sum(blocks$written[blocks$payload < at])
    method <- varint_at(bytes, start)[2]
    bad <- bytes
    bad[method] <- as.raw(0x13)
    expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")
    for (n in 1:4) {
      bad <- bytes
      bad[method + 1L] <- as.raw(n)
      expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")
    }
    bad <- bytes
    bad[at + 4L] <- as.raw(0L)
    expect_error(rws_unserialize(redigest(bad)), "invalid compressed block")

    # A dependent first block has no source for the prefix.
    bad <- bytes
    start <- length(file_header(bytes)) + 1L
    method <- varint_at(bytes, start)[2]
    bad[method] <- as.raw(3L)
    expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")
    bytes <- set_features(bytes, "prefix", value = FALSE)
    expect_error(rws_unserialize(redigest(bytes)), "invalid text prefix")
  }

  # A matching tail is eligible starting at 4 KiB.
  Sys.unsetenv("RWS_TEXT_PREFIX")
  for (n in 4095:4096) {
    text <- paste0(a, substr(a, 1, n))
    bytes <- rws_serialize(text, "compact")
    blocks <- written_blocks(bytes)
    expect_identical(blocks$method[blocks$size == n] == 3L, n == 4096L)
    expect_true(identical(rws_unserialize(bytes), text))
    if (n == 4096L) {
      # Ask for 4097 bytes from a frame that produces only 4096.
      tail_block <- which(blocks$size == n)
      start <- length(file_header(bytes)) + 1L + sum(blocks$written[seq_len(tail_block - 1L)])
      expect_identical(varint_at(bytes, start)[1], 4096)
      bytes[start] <- as.raw(0x81)
      expect_error(rws_unserialize(redigest(bytes)), "invalid compressed block")
    }

    # Now vary the history instead of the tail. The first block
    # includes the vector header and both string lengths (2 + 3 + 4 bytes).
    text <- c(substr(a, 1, n - 9L), a)
    bytes <- rws_serialize(text, "compact")
    blocks <- written_blocks(bytes)
    expect_true(blocks$size[1] == n)
    expect_identical(blocks$method[2] == 3L, n == 4096L)
    if (n == 4096L) {
      at <- blocks$payload[2]
      expect_identical(readBin(bytes[at + 0:3], integer(), 1L), n)
    }
    expect_identical(rws_unserialize(bytes), text)
  }

  # A short block without a filter resets the history.
  short <- list(a, paste0(b, b))
  bytes <- rws_serialize(short, "compact")
  expect_true(identical(rws_unserialize(bytes), short))
  expect_false(has_feature(bytes, "prefix_runs"))
  blocks <- written_blocks(bytes)
  expect_true(all(blocks$filter == "none"))
  expect_lt(blocks$size[3], 4096)
  last <- utils::tail(which(blocks$method == 3L), 1L)
  at <- blocks$payload[last]
  expect_lt(readBin(bytes[at + 0:3], integer(), 1L), 524288L)
  bytes[at + 0:3] <- writeBin(524288L, raw())
  expect_error(rws_unserialize(redigest(bytes)), "invalid text prefix")
  # Bit 10 is about blocks with a filter, and changes nothing here.
  bytes <- set_features(bytes, "prefix_runs")
  expect_true(has_feature(bytes, "prefix_runs"))
  expect_error(rws_unserialize(redigest(bytes)), "invalid text prefix")

  # A block with a filter does not: the history goes on after it, without
  # it, and bit 10 says so. Pad the metadata on both sides of the packed
  # vector so that only its filter stands between the blocks of text.
  packed <- list(a, substr(b, 1, 12000), rep(1:4, 16384), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(packed, "compact")
  expect_true(identical(rws_unserialize(bytes), packed))
  expect_true(has_feature(bytes, "prefix_runs"))
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter[4], "pack")
  expect_true(all(blocks$size[3:5] >= 4096))
  last <- utils::tail(which(blocks$method == 3L), 1L)
  at <- blocks$payload[last]
  text <- setdiff(seq_len(last - 1L), 4L)
  text <- text[blocks$size[text] >= 4096]
  expect_identical(readBin(bytes[at + 0:3], integer(), 1L), as.integer(sum(blocks$size[text])))

  # No more than that, and for a reader that is not told of bit 10 no
  # more than follows the filter.
  bad <- bytes
  bad[at + 0:3] <- writeBin(as.integer(sum(blocks$size[text])) + 1L, raw())
  expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")
  bad <- set_features(bytes, "prefix_runs", value = FALSE)
  expect_false(has_feature(bad, "prefix_runs"))
  expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")

  # The first frame after the filter is the one that needs the bit. With
  # nothing before the filter to reach back to, the stream is as before.
  after <- list(rep(1:4, 16384), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(after, "compact")
  expect_true(any(written_blocks(bytes)$method == 3L))
  expect_false(has_feature(bytes, "prefix_runs"))
  expect_true(identical(rws_unserialize(bytes), after))

  # A constant block is a header with a filter and no data.
  constant <- list(a, substr(b, 1, 12000), integer(65536L), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(constant, "compact")
  expect_true(identical(rws_unserialize(bytes), constant))
  blocks <- written_blocks(bytes)
  zeros <- which(blocks$filter == "pack")
  expect_length(zeros, 1L)
  expect_identical(blocks$size[zeros], 262144)
  expect_lt(blocks$written[zeros], 16)
  expect_true(has_feature(bytes, "prefix_runs"))
  expect_true(any(which(blocks$method == 3L) > zeros))

  # A block written as smaller blocks is passed over when every one of
  # them has a filter.
  set.seed(432)
  narrow <- sample.int(4L, 32768L, TRUE)
  wide <- sample.int(1000000L, 32768L, TRUE)
  children <- list(a, substr(b, 1, 12000), c(narrow, wide), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(children, "compact")
  expect_true(identical(rws_unserialize(bytes), children))
  blocks <- written_blocks(bytes)
  split <- which(blocks$size == 32768L)
  expect_length(split, 8L)
  expect_true(all(blocks$filter[split] == "pack"))
  expect_true(length(unique(blocks$written[split])) > 1L)
  expect_true(has_feature(bytes, "prefix_runs"))
  last <- utils::tail(which(blocks$method == 3L), 1L)
  expect_gt(last, max(split))
  text <- setdiff(seq_len(last - 1L), split)
  text <- text[blocks$size[text] >= 4096]
  at <- blocks$payload[last]
  expect_identical(readBin(bytes[at + 0:3], integer(), 1L), as.integer(sum(blocks$size[text])))

  # One of them without a filter ends the run, as a block of its own
  # would: a reader takes it for text. The text after it starts again.
  noise <- as.integer(runif(32768L, -2^31 + 1, 2^31 - 1))
  children <- list(a, substr(b, 1, 12000), c(narrow, noise), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(children, "compact")
  expect_true(identical(rws_unserialize(bytes), children))
  blocks <- written_blocks(bytes)
  split <- which(blocks$size == 32768L)
  expect_length(split, 8L)
  expect_identical(sort(unique(blocks$filter[split])), c("none", "pack"))
  expect_false(has_feature(bytes, "prefix_runs"))
  frames <- which(blocks$method == 3L)
  for (frame in frames[frames > max(split)]) {
    at <- blocks$payload[frame]
    text <- (max(split) + 1L):(frame - 1L)
    text <- text[blocks$size[text] >= 4096]
    expect_lte(readBin(bytes[at + 0:3], integer(), 1L), sum(blocks$size[text]))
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
  # trial must leave even the feature bits unchanged.
  separate <- paste0(strrep("a", 2^18), strrep("b", 2^18))
  for (control in list(a, separate, runif(131072), charToRaw(paste0(a, a)))) {
    Sys.setenv(RWS_TEXT_PREFIX = 0)
    plain <- rws_serialize(control, "compact")
    Sys.unsetenv("RWS_TEXT_PREFIX")
    expect_true(identical(plain, rws_serialize(control, "compact")))
  }
})

test_that("a stored block supplies a prefix after its own prefix trial runs out of space", {
  scope_compression_test()
  set.seed(202)
  Sys.unsetenv("RWS_TEXT_PREFIX")

  # The first block starts the history. The noise cannot fit in a
  # prefix frame, but its repeat can reuse the stored bytes.
  noise <- as.raw(sample.int(255L, 2^18, replace = TRUE))
  x <- rawToChar(c(rep(as.raw(0x61), 2^18), noise, noise))
  Encoding(x) <- "bytes"
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  expect_identical(blocks$method[blocks$size == 2^18], c(1L, 0L, 3L))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("text prefixes stop at mixed blocks outside the level 6 limits", {
  scope_compression_test()
  set.seed(202)
  text <- paste(sample(letters, 2^18, TRUE), collapse = "")
  Sys.unsetenv("RWS_TEXT_PREFIX")

  # All three mixed blocks exceed 4 KiB and repeat earlier text.
  # Only the first meets both limits once raw bytes are accounted for.
  check <- function(payload, chars, eligible) {
    x <- list(text, raw(payload), substr(text, 1, chars))
    bytes <- rws_serialize(x, "compact")
    blocks <- written_blocks(bytes)
    expect_true(utils::tail(blocks$size, 1L) >= 4096L)
    expect_identical(any(blocks$method == 3L), eligible)
    expect_identical(rws_unserialize(bytes), x)

    if (!eligible) {
      # The first copy must start a fresh history. The second can
      # refer to that copy, even if the reader retained older bytes.
      y <- c(x, list(paste0(text, text)))
      bytes <- rws_serialize(y, "compact")
      blocks <- written_blocks(bytes)
      at <- blocks$payload[blocks$method == 3L]
      expect_length(at, 1L)
      expect_identical(readBin(bytes[at[1] + 0:3], integer(), 1L), 262144L)
      expect_identical(rws_unserialize(bytes), y)
      expect_serialized_as_written(y, "compact")
    }
  }
  check(3968L, 12000L, TRUE)
  check(4032L, 12000L, FALSE)
  check(800L, 3500L, FALSE)
})

test_that("a text prefix can refer to a reconstructed record block", {
  scope_compression_test()
  set.seed(202)
  Sys.unsetenv(c("RWS_RECORDS", "RWS_TEXT_PREFIX"))

  # The short integers favor gathering records. The full string
  # starts a new block and repeats the text before those integers.
  text <- paste(sample(letters, 2^18, TRUE), collapse = "")
  x <- list(substr(text, 1, 2^16), as.list(seq_len(2000)), text)
  bytes <- rws_serialize(x, "compact")
  expect_identical(written_blocks(bytes)$method[1:2], c(4L, 3L))
  expect_identical(rws_unserialize(bytes), x)

  # Only the mixed block tries independent level 6. The attempt counts
  # even though the record layout wins.
  Sys.setenv(RWS_TEXT_ZSTD = 1)
  expect_identical(written_blocks(rws_serialize(x, "compact"))$method[1:2], c(4L, 3L))
  expect_identical(.Call(rws:::r_rws_compact_trials, x)[3L], 1)
})

test_that("text references span intervening blocks and roll over at two MiB", {
  scope_compression_test()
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
  expect_error(rws_unserialize(redigest(bytes)), "invalid text prefix")
})

test_that("compact tries independent level 6 only after weak text savings", {
  scope_envvars(compression_switches)
  trials <- function(x) .Call(rws:::r_rws_compact_trials, x)[3L]
  set.seed(494)
  a <- paste(sample(letters, 2^18, TRUE), collapse = "")
  # Two full blocks. The second is an exact match to the prefix.
  repeated <- strrep(a, 2L)
  expect_identical(trials(repeated), 1)
  expect_true(has_feature(rws_serialize(repeated, "compact"), "prefix"))

  # As with the labels of batting records, a modest prefix win over
  # level 1 leaves room for a smaller independent frame.
  ids <- sprintf(
    "%04d%02d%02d",
    sample.int(50L, 14000L, TRUE),
    sample.int(80L, 14000L, TRUE),
    sample.int(25L, 14000L, TRUE)
  )
  x <- paste0(a, paste(sort(ids, method = "radix"), collapse = ""))
  expect_identical(trials(x), 2)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "prefix"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_TEXT_ZSTD = 0)
  prefix <- rws_serialize(x, "compact")
  expect_true(has_feature(prefix, "prefix"))
  expect_lt(length(bytes), length(prefix))
  Sys.unsetenv("RWS_TEXT_ZSTD")

  # A specialized layout can clear its own threshold on the first block.
  keys <- hex_keys(5000L)
  expect_identical(trials(keys), 0)
  expect_identical(rws_unserialize(rws_serialize(keys, "compact")), keys)
})

test_that("a tied independent frame needs no prefix history", {
  scope_envvars(compression_switches)
  set.seed(112)
  a <- paste(sample(letters, 2^18, TRUE), collapse = "")
  b <- paste(sample(letters[1:4], 12000L, TRUE), collapse = "")
  x <- paste0(a, b)
  bytes <- rws_serialize(x, "compact")
  Sys.setenv(RWS_TEXT_PREFIX = 0)
  independent <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_TEXT_PREFIX")
  Sys.setenv(RWS_TEXT_ZSTD = 0)
  prefix <- rws_serialize(x, "compact")
  # With the bundled Zstandard, the second block takes 3,763 bytes
  # either way. Other versions can choose different matches.
  plain <- written_blocks(independent)
  matched <- written_blocks(prefix)
  i <- which(plain$size == 12000L)
  j <- which(matched$size == 12000L)
  skip_if_not(
    length(i) == 1L && length(j) == 1L && plain$method[i] == 1L && matched$method[j] == 3L &&
      plain$written[i] == matched$written[j],
    "tied text frames"
  )
  expect_true(identical(bytes, independent))
})
