# The blocks of 'bytes' whose codes are in bins: a packing filter with
# codec 7.
binned_blocks <- function(bytes) {
  blocks <- written_blocks(bytes)
  blocks[blocks$filter == "pack" & blocks$method %% 16L == 7L, ]
}

# The header of the first such block, as src/rws-bins.c lays it out: where
# it starts and ends, where each bin has the width of its distances, and
# where the states and the two bit counts are.
first_bins <- function(bytes) {
  blocks <- written_blocks(bytes)
  k <- which(blocks$filter == "pack" & blocks$method %% 16L == 7L)[1L]
  at <- blocks$payload[k]
  order <- as.integer(bytes[at])
  count <- as.integer(bytes[at + 2L]) + 1L
  pos <- at + 3L + 4L * order
  widths <- integer(count)
  for (i in seq_len(count)) {
    widths[i] <- varint_at(bytes, pos)[[2]]
    pos <- varint_at(bytes, widths[i] + 1L)[[2]]
  }
  list(
    at = at,
    end = length(file_header(bytes)) + sum(blocks$written[seq_len(k)]),
    order = order,
    log = as.integer(bytes[at + 1L]),
    count = count,
    widths = widths,
    states = pos,
    distance_bits = pos + 8L
  )
}

test_that("compact codes numbers that crowd part of their range in bins", {
  scope_envvars(compression_switches)
  set.seed(2502)
  n <- 100000L
  cases <- list(
    measurements = as.integer(round(rnorm(n, 1000, 150))),
    decimals = round(rnorm(n, 0, 300), 2),
    counts = replace(rgeom(n, 0.01), sample.int(n, n %/% 20L), NA_integer_),
    prices = replace(round(rlnorm(n, 5, 0.8), 2), c(7L, 70000L), NA_real_)
  )
  for (name in names(cases)) {
    v <- cases[[name]]
    bytes <- rws_serialize(v, "compact")
    Sys.setenv(RWS_BINS = 0)
    without <- rws_serialize(v, "compact")
    Sys.unsetenv("RWS_BINS")
    expect_lt(length(bytes), 0.98 * length(without))
    expect_true(has_feature(bytes, "bins"))
    expect_false(has_feature(without, "bins"))
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(v, raw()))
    expect_identical(written_bytes(v, "compact"), bytes)

    binned <- binned_blocks(bytes)
    expect_identical(nrow(binned), nrow(written_blocks(bytes)) - 2L)
    trials <- compact_trials(v)
    expect_identical(trials[["bins_bytes"]], sum(binned$written))
    expect_identical(trials[["bins_blocks"]], as.double(nrow(binned)))
    expect_identical(first_bins(bytes)$order, 0L)

    for (mode in c("fast", "balanced"))
      expect_false(has_feature(rws_serialize(v, mode), "bins"))
    Sys.setenv(RWS_BINS = 1)
    expect_true(has_feature(rws_serialize(v, "balanced"), "bins"))
    expect_false(has_feature(rws_serialize(v, "fast"), "bins"))
    Sys.unsetenv("RWS_BINS")

    missing <- set_features(bytes, "bins", value = FALSE)
    expect_error(rws_unserialize(redigest(missing)), "invalid bins block")
  }
})

test_that("bins take the differences of numbers that stay near their neighbours", {
  scope_compression_test(on = "RWS_BINS")
  set.seed(2502)
  n <- 100000L
  steps <- sample(-3:3, n, TRUE, prob = c(1, 2, 6, 20, 6, 2, 1))
  walk <- cumsum(steps)
  cents <- (100000L + walk) / 100
  # the whole range of an integer, which leaves no bit for a difference's sign
  wide <- as.integer(-2000000000 + cumsum(as.numeric(sample(61000:61070, 65536L, TRUE))))
  for (v in list(walk, cents, replace(walk, c(1L, 500L, n), NA_integer_), wide)) {
    bytes <- rws_serialize(v, "compact")
    expect_true(has_feature(bytes, "bins"))
    expect_identical(first_bins(bytes)$order, 1L)
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(v, raw()))
  }
  expect_identical(written_blocks(rws_serialize(wide, "compact"))$bits[2L], 32)

  # A step takes about two bits, where the same steps in any order take
  # their range.
  expect_lt(length(rws_serialize(walk, "compact")), n * 2.2 / 8)
  expect_identical(first_bins(rws_serialize(steps, "compact"))$order, 0L)
})

test_that("bins keep the bits of special doubles and missing integers", {
  scope_compression_test(on = "RWS_BINS")
  set.seed(2502)
  n <- 40000L
  x <- round(rnorm(n), 2)
  special <- c(-0, NA_real_, NaN)
  x[sample.int(n, 300L)] <- special
  y <- as.integer(round(rnorm(n, 0, 300)))
  y[sample.int(n, 300L)] <- NA_integer_
  for (v in list(x, y)) {
    bytes <- rws_serialize(v, "compact")
    expect_true(has_feature(bytes, "bins"))
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(v, raw()))
  }
  expect_identical(written_blocks(rws_serialize(x, "compact"))$special[2L], 3)
})

test_that("bins take the codes of a grid and of a plan that sets outliers aside", {
  scope_compression_test(on = c("RWS_BINS", "RWS_GRID"))
  if (!packs_decimals())
    return()
  set.seed(2502)
  n <- 32768L
  tenths <- round(rnorm(n, 1000, 150)) * 0.1
  expect_false(all(tenths == round(tenths, 1)))
  bytes <- rws_serialize(tenths, "compact")
  expect_true(has_feature(bytes, "bins"))
  expect_true(has_feature(bytes, "grid"))
  expect_gt(binned_blocks(bytes)$exponent[1L], 9)
  expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(tenths, raw()))

  # Two numbers too far from the others for one range of codes. A plan
  # that sets them aside is found once the first has failed, where a few
  # of the others show how far they reach.
  far <- round(pmin(pmax(rnorm(n, 5, 1), 3), 7), 2)
  far[c(100L, 200L)] <- c(1e12, 2e12)
  expect_gt(.Call(rws:::r_rws_diagnostics, far)[["pack_width"]], 0)
  bytes <- rws_serialize(far, "compact")
  expect_true(has_feature(bytes, "bins"))
  expect_identical(binned_blocks(bytes)$special[1L], 2)
  expect_identical(rws_unserialize(bytes), far)
})

test_that("blocks of any length and numbers that no cell finds come back", {
  scope_compression_test(on = "RWS_BINS")
  set.seed(2502)
  # every number of leftover lanes, with and without a sample
  for (n in c(3000L, 3001L, 3002L, 3003L, 4099L, 65537L, 65538L, 65539L)) {
    v <- as.integer(round(rnorm(n, 0, 40)))
    bytes <- rws_serialize(v, "compact")
    expect_true(has_feature(bytes, "bins"))
    expect_identical(rws_unserialize(bytes), v)
    w <- cumsum(v)
    expect_identical(rws_unserialize(rws_serialize(w, "compact")), w)
  }

  # Outliers widen the range that the cells divide, until a cell holds
  # most of the bins.
  n <- 65536L
  crowded <- as.integer(round(rnorm(n, 5000, 300)))
  crowded[sample.int(n, 600L)] <- sample.int(2000000000L, 600L)
  bytes <- rws_serialize(crowded, "compact")
  expect_true(has_feature(bytes, "bins"))
  expect_gt(first_bins(bytes)$count, 6L)
  expect_identical(rws_unserialize(bytes), crowded)

  # a number that comes up often is a bin of its own, with no bits
  common <- ifelse(runif(n) < 0.6, 77L, sample.int(100000L, n, TRUE))
  bytes <- rws_serialize(common, "compact")
  expect_true(0L %in% as.integer(bytes[first_bins(bytes)$widths]))
  expect_identical(rws_unserialize(bytes), common)
})

test_that("bins have to save a quarter of a bit for each element", {
  scope_envvars(compression_switches)
  set.seed(2502)
  n <- 65536L
  # Zstandard codes a byte that holds the whole of a count about as well,
  # and long runs far better.
  for (v in list(rpois(n, 30), runif(n) < 0.01, sample.int(4096L, n, TRUE), rep(1:64, each = 1024L))) {
    bytes <- rws_serialize(v, "compact")
    expect_false(has_feature(bytes, "bins"))
    Sys.setenv(RWS_BINS = 0)
    expect_identical(rws_serialize(v, "compact"), bytes)
    Sys.unsetenv("RWS_BINS")
  }
  expect_gt(compact_trials(rpois(n, 30))[["bins_skipped"]], 0)

  # too few numbers for a table, and a constant
  expect_false(has_feature(rws_serialize(as.integer(round(rnorm(1000L, 0, 40))), "compact"), "bins"))
  expect_false(has_feature(rws_serialize(rep(7L, n), "compact"), "bins"))
})

test_that("a reader rejects bins that do not add up", {
  scope_compression_test(on = "RWS_BINS")
  set.seed(2502)
  v <- as.integer(round(rnorm(4096L, 1000, 150)))
  bytes <- rws_serialize(v, "compact")
  expect_identical(rws_unserialize(bytes), v)
  at <- first_bins(bytes)
  expect_identical(at$log, 12L)
  change <- function(where, value) {
    changed <- bytes
    changed[where] <- as.raw(value)
    redigest(changed)
  }
  rejected <- function(changed, message) expect_error(rws_unserialize(changed), message)

  rejected(change(at$at, 2L), "invalid bins header")       # an order that there is not
  rejected(change(at$at + 1L, 3L), "invalid bins header")  # a table too small
  rejected(change(at$at + 1L, 13L), "invalid bins header") # and too large
  rejected(change(at$at + 1L, 11L), "invalid bin")         # weights for a table of half the size
  rejected(change(at$at + 2L, at$count), "corrupt")        # a bin more than there is
  rejected(change(at$at + 2L, at$count - 2L), "corrupt")   # and one fewer

  width <- at$widths[1L]
  rejected(change(width, 33L), "invalid bin")
  rejected(change(width, as.integer(bytes[width]) + 1L), "corrupt")
  rejected(change(width + 1L, 0L), "invalid bin") # no weight
  rejected(change(at$states, bitwXor(as.integer(bytes[at$states]), 1L)), "corrupt")
  rejected(change(at$states + 1L, 0x10L), "invalid bins state")
  # a byte more of distances than there is
  rejected(change(at$distance_bits, bitwXor(as.integer(bytes[at$distance_bits]), 8L)), "invalid bins size")

  # Whatever a byte of the bins is changed to, the reader says so or reads
  # other numbers.
  for (i in 1:300) {
    changed <- bytes
    where <- sample(seq(at$at, at$end), 1L)
    changed[where] <- as.raw(sample.int(256L, 1L) - 1L)
    out <- tryCatch(rws_unserialize(redigest(changed)), error = identity)
    expect_true(inherits(out, "rws_corrupt_error") || (is.integer(out) && length(out) == length(v)))
  }
})
