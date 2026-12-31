test_that("separate shuffled frames stop once packing must win", {
  skip_if_not(packs_decimals())
  scope_compression_test()
  set.seed(495)
  prices <- sample.int(10000000L, 32768L, TRUE) / 1e5
  stats <- .Call(rws:::r_rws_diagnostics, prices)
  expect_identical(stats[["packed_blocks"]] + stats[["repacked_blocks"]], 1)
  expect_identical(stats[["shuffle_stopped"]], 1)

  # An incomplete trial says nothing about the next block. Here the
  # middle planes compress well even though their neighbors do not.
  next_block <- plane_elements(length(prices), c(TRUE, FALSE, FALSE, FALSE, FALSE, TRUE))
  x <- c(prices, next_block)
  expect_identical(payload_blocks(x)$written[2], payload_blocks(next_block)$written)
  expect_compressed_roundtrip(x)

  # The first block suggests skipping four planes. The low byte of
  # cents compresses, invalidating that hint before the trial stops.
  noise <- plane_elements(length(prices), rep(TRUE, 6))
  cents <- sample.int(100000L, length(prices), TRUE) / 100
  x <- c(noise, cents, next_block)
  expect_identical(.Call(rws:::r_rws_diagnostics, x)[["shuffle_stopped"]], 1)
  expect_identical(payload_blocks(x)$written[3], payload_blocks(next_block)$written)
  expect_compressed_roundtrip(x)

  # The same prices in a shorter block can still try a single frame.
  stats <- .Call(rws:::r_rws_diagnostics, prices[1:1024])
  expect_identical(stats[["shuffle_stopped"]], 0)
})

test_that("a frame that wins by a byte has room to end in", {
  scope_compression_test()
  n <- 1024L

  # Write each block in compact mode and return the bytes by which 'winner'
  # beats the other two frames, which can be negative. The smallest of the
  # three has to be the one written.
  margins <- function(blocks, winner) {
    vapply(blocks, function(x) {
      data <- writeBin(x, raw())
      planes <- matrix(data, ncol = n)
      sizes <- c(
        plain = length(zstd_frame(data)),
        apart = sum(apply(planes, 1L, function(plane) length(zstd_frame(plane)))),
        whole = length(zstd_frame(as.vector(t(planes))))
      )
      header <- length(varints(length(data))) + 1L + length(varints(min(sizes)))

      bytes <- rws_serialize(x, "compact")
      blocks <- written_blocks(bytes)
      expect_identical(as.double(blocks$written[blocks$size == length(data)]), as.double(header + min(sizes)))
      expect_identical(rws_unserialize(bytes), x)

      min(sizes[names(sizes) != winner]) - sizes[[winner]]
    }, 0)
  }

  # The more elements repeat an earlier one, the better the block does
  # without shuffling.
  set.seed(787)
  low <- sample.int(2^30, n)
  from <- sample.int(n / 2, n, TRUE)
  at <- sample(seq(n / 2 + 1, n))
  repeats <- lapply(seq(100L, 300L), function(k) {
    low[at[seq_len(k)]] <- low[from[at[seq_len(k)]]]
    1 + low * 2^-52
  })
  wins <- margins(repeats, "plain")
  expect_true(all(c(-1, 1) %in% sign(wins)))
  expect_true(1 %in% wins)
  expect_gt(sum(wins %in% 1:16), 4)

  # The more two planes have in common, the better one frame does.
  set.seed(787)
  first <- random_raw(n)
  other <- random_raw(n)
  third <- random_raw(n)
  high <- as.raw(c(0, 60, 120, 180, 240))[sample.int(5L, n, TRUE)]
  alike <- lapply(seq(600L, 900L), function(k) {
    second <- replace(first, seq_len(k), other[seq_len(k)])
    from_planes(list(first, second, third, high))
  })
  wins <- margins(alike, "whole")
  expect_true(all(c(-1, 1) %in% sign(wins)))
  expect_true(1 %in% wins)
  expect_gt(sum(wins %in% 1:16), 4)
})

test_that("a full delta search stops before scanning or coding a losing block", {
  scope_compression_test()
  set.seed(495)
  check <- function(x, sampled) {
    Sys.setenv(RWS_DELTA = 0)
    ordinary <- rws_serialize(x)
    Sys.setenv(RWS_DELTA = 1)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_identical(stats[["delta_scan_skipped"]], as.numeric(sampled))
    expect_identical(stats[["delta_codes_skipped"]], as.numeric(!sampled))
    bytes <- rws_serialize(x)
    expect_identical(bytes, ordinary)
    expect_identical(rws_unserialize(bytes), x)
  }

  # Random differences take more bits than the values themselves.
  check(sample.int(1024L, 32768L, TRUE), TRUE)
  # The sample misses a jump that rules out coding the whole block.
  ids <- cumsum(sample(1:5, 32768L, TRUE))
  ids[1024L] <- 1000000000L
  check(ids, FALSE)
})

test_that("a full delta search keeps candidates missed by the sample", {
  scope_compression_test(RWS_DELTA = 1)
  set.seed(495)
  ids <- cumsum(sample(1:5, 32768L, TRUE))
  check <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_identical(written_blocks(bytes)$filter[2], "delta")
    expect_identical(rws_unserialize(bytes), x)
  }

  # Every sampled integer pair but the first contains a missing value.
  at <- 1L + floor((1:23) * length(ids) / 24)
  check(replace(ids, at, NA_integer_))

  # Only a value between the sampled pairs needs a decimal scale.
  if (packs_decimals())
    check(replace(as.double(ids), 1024L, ids[1024L] + 0.1))
})

# The search stops at the first group of 256 differences whose range is too
# wide, and at the first value that no decimal scale holds.
test_that("a full delta search does not stop at a block that can still win", {
  scope_compression_test(RWS_DELTA = 1)
  set.seed(828)
  steps <- sample(1:5, 32768L, TRUE)
  # Places that a sampled pair does not reach, on both sides of a group's end.
  at <- c(2L, 3L, 255:258, 32767:32768)

  written <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    blocks <- written_blocks(bytes)
    # The exponent follows two whole numbers of eight bytes and the width.
    c(list(filter = blocks$filter[2]), if (blocks$filter[2] == "delta") list(
      bits = as.integer(bytes[blocks$payload[2] + 16L]),
      exponent = as.integer(bytes[blocks$payload[2] + 17L])
    ))
  }

  for (i in at) {
    # One larger step, after which the range still fits.
    ids <- cumsum(replace(steps, i, 100L))
    won <- list(filter = "delta", bits = 7L, exponent = 0L)
    expect_identical(written(ids), won)
    expect_identical(written(as.double(ids)), won)
    expect_identical(written(replace(ids, 1000L, NA_integer_)), won)

    # The only value that needs a larger scale sends the search back.
    if (packs_decimals()) {
      x <- as.double(cumsum(steps))
      x[i] <- x[i] + 0.1
      expect_identical(written(x), list(filter = "delta", bits = 6L, exponent = 1L))
    }
  }

  # Whole amounts, then tenths, then cents send it back twice.
  if (packs_decimals()) {
    cents <- c(100L * sample(0:1, 300L, TRUE), 10L * sample(0:9, 300L, TRUE), sample(0:99, 32168L, TRUE))
    expect_identical(written(cumsum(cents) / 100), list(filter = "delta", bits = 7L, exponent = 2L))

    # A cent after 3,000 whole amounts goes straight to cents: 11 groups
    # come before it, and the block has 128.
    cents <- c(100L * sample(0:1, 3000L, TRUE), 1L, sample(0:99, 29767L, TRUE))
    x <- cumsum(cents) / 100
    expect_identical(written(x), list(filter = "delta", bits = 7L, exponent = 2L))
    expect_identical(.Call(rws:::r_rws_diagnostics, x)[["delta_groups"]], 11 + 128)
  }
})

test_that("a full delta search stops at the first group that rules the block out", {
  scope_compression_test()
  set.seed(828)
  check <- function(x, groups) {
    Sys.setenv(RWS_DELTA = 0)
    ordinary <- rws_serialize(x)
    Sys.setenv(RWS_DELTA = 1)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_identical(stats[["delta_scan_skipped"]], 0)
    expect_identical(stats[["delta_codes_skipped"]], 1)
    expect_identical(stats[["delta_groups"]], groups)
    bytes <- rws_serialize(x)
    expect_identical(bytes, ordinary)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  }

  ids <- cumsum(sample(1:5, 32768L, TRUE))
  for (i in c(3L, 200L, 257:258, 1000L, 20000L, 32768L)) {
    # The group of the difference between this value and the one before
    group <- (i - 2) %/% 256 + 1
    check(replace(ids, i, 1000000000L), group)
    check(replace(ids, c(150L, i), c(NA, 1000000000L)), group)
    check(replace(as.double(ids), i, 1e12), group)

    # No scale holds these, so that their group is never complete.
    for (special in c(NA, NaN, -0, Inf, 1e300))
      check(replace(as.double(ids), i, special), group - 1)
  }

  # A block that wins has every group checked once.
  for (n in 8192:8194) {
    x <- ids[seq_len(n)]
    for (won in c(list(x, replace(x, 150L, NA)), if (packs_decimals()) list(x / 10))) {
      stats <- .Call(rws:::r_rws_diagnostics, won)
      expect_identical(stats[["delta_blocks"]], 1)
      expect_identical(stats[["delta_groups"]], ceiling((n - 1) / 256))
    }
  }
})

test_that("a small winner rules out palette indices and both patch widths", {
  scope_compression_test()
  x <- rep(0:3, 16384L)
  ordinary <- rws_serialize(x)
  Sys.setenv(RWS_PALETTE = 1, RWS_PATCHES = 1)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(stats[["palette_skipped"]], 1)
  expect_identical(stats[["patch_width_skipped"]], 2)
  bytes <- rws_serialize(x)
  expect_identical(bytes, ordinary)
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a palette replaces packing only when the complete block is smaller", {
  scope_compression_test()
  set.seed(258)
  x <- sample(rep(0:255 + 256L * (0:255 %% 16L), 8))

  # Packing uses 12 bits per value. The palette uses 256 four-byte
  # entries, one byte per index and a two-byte count. Its header adds
  # five bytes. A three-byte base makes the two blocks tie at 3079.
  check <- function(base, packed, winner) {
    values <- x + base
    Sys.setenv(RWS_PALETTE = 0, RWS_DELTA = 0, RWS_PATCHES = 0)
    ordinary <- rws_serialize(values)
    expect_identical(written_blocks(ordinary)$written[2], packed)

    Sys.setenv(RWS_PALETTE = 1, RWS_DELTA = 1, RWS_PATCHES = 1)
    bytes <- rws_serialize(values)
    expect_identical(written_blocks(bytes)$filter[2], winner)
    expect_identical(written_blocks(bytes)$written[2], min(packed, 3079))
    expect_identical(written_bytes(values, TRUE), bytes)
    expect_identical(rws_unserialize(bytes), values)
    stats <- .Call(rws:::r_rws_diagnostics, values)
    expect_identical(stats[["palette_blocks"]], as.numeric(winner == "palette"))
    if (winner == "pack")
      expect_identical(bytes, ordinary)
  }

  check(0L, 3077, "pack")
  check(8192L, 3079, "pack")
  check(1048576L, 3080, "palette")
})

test_that("a palette is written for any number of values that leaves the block smaller", {
  scope_compression_test()
  set.seed(829)

  written <- function(x, palette) {
    Sys.setenv(RWS_PALETTE = palette)
    bytes <- rws_serialize(x)
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
    blocks <- written_blocks(bytes)
    blocks[blocks$size == length(x) * if (is.double(x)) 8 else 4, ]
  }
  varint_size <- function(x) 1 + (x >= 2^7) + (x >= 2^14)

  # returns whether the palette won
  check <- function(values, rows) {
    count <- length(values)
    x <- sample(c(values, sample(values, rows - count, TRUE)))
    width <- if (is.double(x)) 8 else 4
    ordinary <- written(x, 0)
    found <- written(x, 1)

    # a count of two bytes, the values and the indices, after a header with
    # the size of the block, the method and the size of the palette
    size <- 2 + width * count + ceiling(rows * ceiling(log2(count)) / 8)
    size <- varint_size(width * rows) + 1 + varint_size(size) + size
    fits <- count <= 2048 && size < ordinary$written
    if (fits) {
      expect_identical(found$filter, "palette")
      expect_identical(found$written, size)
    } else {
      expect_identical(found, ordinary)
    }
    fits
  }

  # around the powers of two, where an index takes a bit more
  for (count in c(2L, 3L, 255:257, 511:513, 1023:1025, 2047:2049)) {
    check(runif(count), 8192L)
    check(sample.int(2^30, count), 8192L)
  }

  # around the count from where on the palette is the larger
  won <- vapply(395:445, function(count) check(runif(count), 2048L), TRUE)
  expect_true(any(won) && !all(won))
  won <- vapply(1205:1225, function(count) check(sample.int(2^30, count), 2048L), TRUE)
  expect_true(any(won) && !all(won))
})

test_that("a palette that cannot beat the winner so far is not looked for", {
  scope_compression_test(RWS_PALETTE = 1)
  set.seed(830)
  skipped <- function(x) .Call(rws:::r_rws_diagnostics, x)[["palette_skipped"]]

  # Packing takes a bit for each value. So would a palette, and there is
  # room for those bits but not for the two values as well.
  x <- sample(0:1, 65536L, TRUE)
  expect_identical(written_blocks(rws_serialize(x))$filter[2], "pack")
  expect_identical(skipped(x), 1)

  # The first of two vectors is a palette. The second is one more, and is
  # predicted from it in next to no bytes before a palette is tried.
  first <- sample.int(2^30, 1000L)[sample.int(1000L, 65536L, TRUE)]
  x <- list(first, first + 1L)
  expect_identical(skipped(x), 0)
  Sys.setenv(RWS_LINEAR = 1)
  expect_identical(skipped(x), 1)
  bytes <- rws_serialize(x)
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter[blocks$size == 4 * 65536], c("palette", "column"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a block is given up at the first value that makes a palette too large", {
  scope_compression_test(RWS_PALETTE = 1)
  set.seed(831)
  read <- function(x) .Call(rws:::r_rws_diagnostics, x)[["palette_rows"]]

  # 2,048 doubles of which the first ones are all different. An index takes
  # nine bits for 300 and for 450 of them, and only 300 leave the block
  # smaller. The 450 are not all read, let alone the rows after them.
  draw <- function(count) {
    values <- runif(count)
    c(values, sample(values, 2048L - count, TRUE))
  }
  expect_identical(read(draw(300L)), 2048)
  rows <- read(draw(450L))
  expect_gt(rows, 300)
  expect_lt(rows, 450)

  # with room for the most entries that a palette can have
  expect_identical(read(runif(8192L)), 2049)
})

test_that("a palette of doubles that a fixed hash puts in one slot takes as long as another", {
  scope_envvars(compression_switches)
  set.seed(555)
  # Bits k whose k ^ (k >> 32), which the palette hashes, are words that
  # all start in one slot without a seed.
  h <- hash_multiples(2048L)
  palette <- limbs_as_doubles(cbind(bitwXor(h[, 1], h[, 3]), bitwXor(h[, 2], h[, 4]), h[, 3], h[, 4]))
  x <- palette[sample.int(2048L, 1048576L, TRUE)]

  # Without a seed, the palette took 20 times as long as the rest of a
  # compact write.
  write <- function(palettes) {
    if (!palettes)
      scope_envvars(RWS_PALETTE = 0)
    system.time(rws_serialize(x, "compact"))[["elapsed"]]
  }
  times <- replicate(3, c(write(TRUE), write(FALSE)))
  expect_lt(min(times[1, ]), max(4 * min(times[2, ]), 0.25))

  bytes <- rws_serialize(x, "compact")
  expect_true(any(written_blocks(bytes)$filter == "palette"))
  expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))
})
