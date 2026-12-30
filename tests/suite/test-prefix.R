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

    # a frame that adds nothing, after the one with the text
    end <- start + blocks$written[matches[1]]
    expect_identical(rws_unserialize(grown_block(bytes, matches[1], end, raw())), x)
    for (empty in empty_frames())
      expect_error(rws_unserialize(grown_block(bytes, matches[1], end, empty)), "invalid compressed block")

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
  blocks <- written_blocks(bytes)
  expect_true(all(blocks$filter == "none"))
  expect_lt(blocks$size[3], 4096)
  last <- utils::tail(which(blocks$method == 3L), 1L)
  at <- blocks$payload[last]
  expect_lt(readBin(bytes[at + 0:3], integer(), 1L), 524288L)
  bytes[at + 0:3] <- writeBin(524288L, raw())
  expect_error(rws_unserialize(redigest(bytes)), "invalid text prefix")

  # A block with a filter does not: the history goes on after it, without
  # it. Pad the metadata on both sides of the packed
  # vector so that only its filter stands between the blocks of text.
  packed <- list(a, substr(b, 1, 12000), rep(1:4, 16384), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(packed, "compact")
  expect_true(identical(rws_unserialize(bytes), packed))
  expect_true(passes_filter(bytes))
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter[4], "pack")
  expect_true(all(blocks$size[3:5] >= 4096))
  last <- utils::tail(which(blocks$method == 3L), 1L)
  at <- blocks$payload[last]
  text <- setdiff(seq_len(last - 1L), 4L)
  text <- text[blocks$size[text] >= 4096]
  expect_identical(readBin(bytes[at + 0:3], integer(), 1L), as.integer(sum(blocks$size[text])))

  # No more than that.
  bad <- bytes
  bad[at + 0:3] <- writeBin(as.integer(sum(blocks$size[text])) + 1L, raw())
  expect_error(rws_unserialize(redigest(bad)), "invalid text prefix")

  # A constant block is a header with a filter and no data.
  constant <- list(a, substr(b, 1, 12000), integer(65536L), substr(b, 1, 14000), paste0(b, b))
  bytes <- rws_serialize(constant, "compact")
  expect_true(identical(rws_unserialize(bytes), constant))
  blocks <- written_blocks(bytes)
  zeros <- which(blocks$filter == "pack")
  expect_length(zeros, 1L)
  expect_identical(blocks$size[zeros], 262144)
  expect_lt(blocks$written[zeros], 16)
  expect_true(passes_filter(bytes))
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
  expect_true(passes_filter(bytes))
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
  expect_false(passes_filter(bytes))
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
  expect_identical(compact_trials(x)[["text_trials"]], 1)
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
  trials <- function(x) compact_trials(x)[["text_trials"]]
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
  set.seed(320)
  a <- paste(sample(letters, 2^18, TRUE), collapse = "")
  b <- paste(sample(letters[1:4], 12000L, TRUE), collapse = "")
  x <- paste0(a, b)
  bytes <- rws_serialize(x, "compact")
  Sys.setenv(RWS_TEXT_PREFIX = 0)
  independent <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_TEXT_PREFIX")
  Sys.setenv(RWS_TEXT_ZSTD = 0)
  prefix <- rws_serialize(x, "compact")
  # With the bundled Zstandard, the second block takes 3,754 bytes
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

# Text of 'blocks' blocks, in which nothing repeats.
random_text <- function(blocks, alphabet = c(letters, LETTERS, 0:9)) {
  paste(sample(alphabet, blocks * 2^18, TRUE), collapse = "")
}

# Words that are too many to all be in one block, so that a prefix helps.
random_prose <- function(blocks) {
  words <- vapply(1:50000, function(i) paste(sample(letters, 7L), collapse = ""), "")
  substr(paste(sample(words, ceiling(blocks * 2^15), TRUE), collapse = " "), 1, blocks * 2^18)
}

test_that("strings with nothing in common take a few prefix trials and not one for each block", {
  scope_envvars(compression_switches)
  trials <- function(x) compact_trials(x)[["prefix_trials"]]
  set.seed(673)

  # The second block loses, and so do the tenth and the 26th. The next
  # would be the 58th.
  text <- random_text(40)
  expect_identical(trials(text), 3)
  expect_identical(rws_unserialize(rws_serialize(text, "compact")), text)

  # In prose each block after the first gets a prefix. The bytes ahead of the
  # string are in a short block of their own.
  prose <- random_prose(6)
  blocks <- written_blocks(rws_serialize(prose, "compact"))
  expect_identical(blocks$method[blocks$size > 2^17], c(1L, 3L, 3L, 3L, 3L, 3L))
  expect_identical(trials(prose), 5)
})

test_that("a block that repeats earlier text gets a prefix soon after one that lost", {
  scope_envvars(compression_switches)
  trials <- function(x) compact_trials(x)[["prefix_trials"]]
  set.seed(673)
  text <- random_text(5)
  before <- substr(text, 1, 4 * 2^18)
  expect_identical(trials(text), 1)

  # An eighth of the last block is from the third. It compresses no better by
  # itself, so only the repeat can give it away. The tables of level 6 can
  # lose text from much further back than that.
  repeated <- substr(text, 2 * 2^18 + 1000, 2 * 2^18 + 999 + 2^15)
  x <- paste0(before, substr(text, 4 * 2^18 + 1, 5 * 2^18 - 2^17 - nchar(repeated)), repeated, random_text(0.5))
  expect_identical(trials(x), 2)
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(blocks$method[blocks$size == 2^18], c(1L, 1L, 1L, 1L, 3L))
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})

test_that("a block of another kind of text is tried soon after one that lost", {
  scope_envvars(compression_switches)
  set.seed(673)
  x <- paste0(random_text(4), random_text(1, c("A", "C", "G", "T")))
  expect_identical(compact_trials(x)[["prefix_trials"]], 2)
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})

test_that("a short block that loses says little of the full blocks after it", {
  scope_envvars(compression_switches)
  set.seed(673)
  text <- random_prose(6)

  # Other words that compress as well, so that nothing else gives away that
  # the text goes on as it was. They speak for less than the next block.
  x <- list(substr(text, 1, 2 * 2^18), random_prose(1 / 16), substr(text, 2 * 2^18 + 1, 6 * 2^18))
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(blocks$method[blocks$size > 2^13], c(1L, 3L, 1L, 3L, 3L, 3L, 3L))
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})

test_that("a block after one that a prefix won takes no other trial while the text goes on", {
  scope_envvars(compression_switches)
  trials <- function(x) unname(compact_trials(x)[c("prefix_trials", "ordinary_trials", "text_trials")])
  set.seed(673)

  # The second block is compared with its ordinary encoding, and so is the
  # tenth. Those between only take a prefix. Level 6 without one is for the
  # first, since a prefix saves enough on the others.
  prose <- random_prose(11)
  expect_identical(trials(prose), c(10, 3, 1))
  blocks <- written_blocks(rws_serialize(prose, "compact"))
  expect_identical(blocks$method[blocks$size > 2^17], rep(c(1L, 3L), c(1L, 10L)))
  expect_identical(rws_unserialize(rws_serialize(prose, "compact")), prose)

  # Letters that no prefix helps with take the other trials at once.
  x <- paste0(substr(prose, 1, 3 * 2^18), random_text(2, letters))
  expect_identical(trials(x), c(3, 4, 3))
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)

  # A frame of noise does not fit, and then a prefix does not do.
  noise <- as.raw(sample.int(255L, 2^18, replace = TRUE))
  x <- rawToChar(c(charToRaw(substr(prose, 1, 2 * 2^18)), noise, noise))
  Encoding(x) <- "bytes"
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  expect_identical(blocks$method[blocks$size == 2^18], c(1L, 3L, 0L, 3L))
  expect_identical(trials(x)[1:2], c(3, 4))
  expect_identical(rws_unserialize(bytes), x)

  # The last of the text is written once the integers have been measured,
  # which has no say in it.
  rows <- 6000L
  starts <- seq(1, by = 100, length.out = rows)
  steps <- sample(20L)
  states <- Reduce(function(from, stay) if (stay) from else steps[from], runif(rows - 1L) < 0.3, 1L, accumulate = TRUE)
  x <- data.frame(text = substring(prose, starts, starts + 99), state = states, stringsAsFactors = FALSE)
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(blocks$method[blocks$size > 2^13], c(1L, 3L, 3L))
  expect_identical(trials(x)[1:2], c(2, 2))
})

test_that("the match tables outlast the blocks that they are used for", {
  scope_envvars(compression_switches)
  starts <- function(x) compact_trials(x)[["matcher_starts"]]
  set.seed(673)

  # Only a prefix of more than 1 MiB needs tables of another size, and moving
  # the text, which happens from the 17th block on, keeps them.
  prose <- random_prose(20)
  expect_identical(starts(substr(prose, 1, 4 * 2^18)), 1)
  expect_identical(starts(prose), 2)
  expect_identical(starts("text"), 0)
})

test_that("strings with a layout of their own are still tried in it after a prefix has won", {
  scope_envvars(compression_switches)
  set.seed(673)

  # The second block repeats a little of the first, which leaves its prefix
  # frame larger for its size than one of the keys would be.
  text <- random_text(1, letters)
  text <- paste0(text, substr(text, 1, 2^14), random_text(15 / 16, letters))
  layouts <- function(keys) {
    x <- list(text, keys)
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    blocks <- written_blocks(bytes)
    unique(blocks$method[blocks$size > 2^17][-1])
  }
  trials <- function(x) unname(compact_trials(x)[c("prefix_trials", "ordinary_trials")])
  expect_identical(layouts(hex_keys(20000L)), c(3L, 6L))
  expect_identical(trials(list(text, hex_keys(20000L))), c(3, 4))

  # In planes, the digits that count up take next to nothing.
  counted <- paste0(sprintf("%06d", 1:40000), replicate(40000, paste(sample(LETTERS, 10L), collapse = "")))
  expect_identical(layouts(counted), c(3L, 5L))

  # Records come after all of these, and leave the counts of trials alone.
  # The numbers start at zero: from one, the list would be the rows of
  # 2,000 groups, and go out as the group of each row.
  x <- list(text, random_text(1 / 4, letters), as.list(seq_len(2000) - 1L))
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(blocks$method[blocks$size > 2^13], c(1L, 3L, 4L))
  expect_identical(trials(x), c(2, 2))

  # The block after them is compared, though a prefix does as well on it.
  x[[4L]] <- paste0(substr(text, 1, 2^14), random_text(15 / 16, letters))
  blocks <- written_blocks(rws_serialize(x, "compact"))
  expect_identical(blocks$method[blocks$size > 2^13], c(1L, 3L, 4L, 3L))
  expect_identical(trials(x), c(3, 3))
})

test_that("no number of losses puts the next trial of a prefix off for more than 64 blocks", {
  scope_envvars(compression_switches)
  set.seed(673)

  # Only the end of each string has text before it. It is a 64th of a full
  # block, so that each comes 65 of its own size after the last.
  x <- replicate(8L, random_text(1 + 1 / 64))
  expect_identical(compact_trials(as.list(x))[["prefix_trials"]], 8)
})

test_that("a string of one block brings the next trial of a prefix closer", {
  scope_envvars(compression_switches)
  trials <- function(x) compact_trials(x)[["prefix_trials"]]
  set.seed(673)

  # The second block loses, which speaks for the ninth and not the tenth.
  # There is nothing to try on the first of a string.
  x <- c(random_text(2), replicate(6L, random_text(1)), random_text(2))
  expect_identical(trials(as.list(x)), 2)
  expect_identical(trials(as.list(x[-2L])), 1)
})

test_that("a prefix reaches back two MiB and no further once the writer has moved its text", {
  scope_compression_test()
  set.seed(673)
  Sys.setenv(RWS_TEXT_PREFIX = 1)

  # The writer has room for 16 blocks. The 18th repeats the one eight blocks
  # back, and in 'far' the one nine back. The next can copy the 18th.
  pieces <- replicate(17L, random_text(1))
  x <- paste0(pieces[c(1:17, 10, 10)], collapse = "")
  far <- paste0(pieces[c(1:17, 9, 9)], collapse = "")
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  full <- blocks[blocks$size == 2^18, ]
  expect_identical(full$method[18:19], c(3L, 3L))
  expect_true(all(full$written[18:19] < 4096))
  expect_identical(readBin(bytes[full$payload[18] + 0:3], integer(), 1L), 2097152L)
  expect_identical(rws_unserialize(bytes), x)
  expect_serialized_as_written(x, "compact")

  bytes <- rws_serialize(far, "compact")
  blocks <- written_blocks(bytes)
  full <- blocks[blocks$size == 2^18, ]
  expect_true(full$written[18] > 2^17)
  expect_true(full$written[19] < 4096)
  expect_identical(rws_unserialize(bytes), far)
})

# A Zstandard frame of 'n' bytes, at least 131, that are all one match with
# the first of the 'back' bytes before it: no literals, and one sequence with
# each of its codes on its own.
copied_frame <- function(back, n) {
  offset <- floor(log2(back + 3))
  length <- floor(log2(n - 3))

  # The decoder reads from the last bit set: what is left of the offset after
  # its code, and then of the length.
  bits <- 2^(offset + length) + (back + 3 - 2^offset) * 2^length + (n - 3 - 2^length)
  sequence <- bits %/% 256^(0:((offset + length) %/% 8)) %% 256
  block <- as.raw(c(0, 1, 0x54, 0, offset, length + 36, sequence))

  size <- 8 * length(block) + 5
  c(as.raw(c(0x28, 0xb5, 0x2f, 0xfd, 0xa0)), writeBin(as.integer(n), raw()), as.raw(c(size, 0, 0)), block)
}

# A stream with a raw vector of 'n' bytes, which 'blocks' hold.
raw_stream <- function(n, blocks) {
  plain <- rws_serialize(raw(1), FALSE)
  tag <- plain[[length(file_header(plain)) + 1L]]
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "prefix")
  with_digest(c(header, stored_block(c(tag, varints(n))), blocks, stored_block(as.raw(31))))
}

# A block that holds 'data' as it is, and one that is coded with 'method'.
stored_block <- function(data) c(varints(length(data)), as.raw(0), data)
coded_block <- function(size, method, stored) c(varints(size), as.raw(method), varints(length(stored)), stored)

test_that("a prefix is found wherever the reader's text wraps", {
  set.seed(719)
  whole <- 2^21
  n <- 400L
  sizes <- sample(4096:2^16, n, TRUE)
  back <- ifelse(seq_len(n) %% 3L == 0L, sample(2^16:whole, n, TRUE), whole)
  text <- as.raw(sample(0:255, whole + sum(sizes), TRUE))

  # Two MiB, and then blocks that each copy the start of their prefix. They
  # go through the reader's room of four MiB several times, and end anywhere
  # in it. Every tenth is stored as it is.
  expect_gt(sum(sizes), 3 * 2^22)
  blocks <- lapply(1:8, function(i) stored_block(text[(i - 1) * 2^18 + seq_len(2^18)]))
  at <- whole
  for (i in seq_len(n)) {
    to <- at + seq_len(sizes[i])
    if (i %% 10L == 0L) {
      blocks[[8L + i]] <- stored_block(text[to])
    } else {
      text[to] <- text[to - back[i]]
      stored <- c(writeBin(as.integer(back[i]), raw()), copied_frame(back[i], sizes[i]))
      blocks[[8L + i]] <- coded_block(sizes[i], 3, stored)
    }
    at <- at + sizes[i]
  }
  expect_true(identical(rws_unserialize(raw_stream(length(text), unlist(blocks))), text))
})

test_that("small blocks that each use a whole prefix take as long to read as others", {
  n <- 2^14
  start <- rep(coded_block(2^18, 1, zstd_frame(raw(2^18))), 8L)
  stream <- function(back) {
    stored <- c(writeBin(as.integer(back), raw()), zstd_frame(raw(4096)))
    raw_stream(2^21 + 4096 * n, c(start, rep(coded_block(4096, 3, stored), n)))
  }
  crafted <- stream(2^21)
  control <- stream(4096)

  # The reader moved all 2 MiB for each block: 0.5 s, against 0.01 s for
  # the control.
  times <- replicate(3, c(
    system.time(rws_unserialize(crafted))[["elapsed"]],
    system.time(rws_unserialize(control))[["elapsed"]]
  ))
  expect_lt(min(times[1, ]), max(20 * min(times[2, ]), 0.25))
  expect_true(identical(rws_unserialize(crafted), raw(2^21 + 4096 * n)))
})

test_that("part of a block can repeat text from eight blocks back", {
  scope_envvars(compression_switches)
  set.seed(1)

  # Level 6 as it is loses text from so far back, here all of it.
  text <- random_text(8)
  last <- random_text(1)
  substr(last, 98304, 98303 + 2^15) <- substr(text, 1000, 999 + 2^15)
  x <- paste0(text, last)
  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  full <- blocks[blocks$size > 2^17, ]
  expect_identical(full$method[9], 3L)
  expect_lt(full$written[9], full$written[1] - 2^14)
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a prefix can be tried after any amount of text that none was tried on", {
  skip_if(under_valgrind(), "too slow")
  set.seed(673)

  # The tables hold positions of 32 bits. A string that fills a block of its
  # own is not tried, and enough of them take the text past 4 GiB.
  block <- as.raw(sample(97:122, 2^18, TRUE))
  sizes <- .Call(rws:::r_rws_match_after, block, 2^14 + 8)
  expect_identical(sizes[2], sizes[1])
  expect_lt(sizes[1], 4096)
})
