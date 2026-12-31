test_that("ordered doubles use block-local integer differences without changing bits", {
  scope_envvars(compression_switches)
  set.seed(207)
  # Widely spaced increments with small local changes favour the
  # second difference. Use two full blocks and a short final block.
  n <- 65536L + 1024L
  times <- 1.7e9 + cumsum(rexp(n, 10))
  smooth <- 1 + cumsum(2^24 + cumsum(sample.int(100, n, TRUE))) * 2^-48
  check <- function(x, method) {
    x[c(1, 550, 4000, 32768, 32769, 40000, 65537)] <- c(-0, NA_real_, NaN, Inf, -Inf, -NaN, -1)
    x[1001:1100] <- random_doubles(100)
    Sys.setenv(RWS_ORDERED = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_ORDERED")
    after <- rws_serialize(x, "compact")
    expect_lt(length(after), length(before))
    expect_true(has_feature(after, "ordered"))
    blocks <- written_blocks(after)
    methods <- as.integer(after[blocks$payload[blocks$filter == "predict"]])
    expect_true(method %in% methods)
    expect_true(identical(after, written_bytes(x, "compact")))
    Sys.setenv(RWS_ORDERED = 0)
    y <- rws_unserialize(after)
    expect_true(identical(writeBin(x, raw()), writeBin(y, raw())))
    at <- blocks$payload[blocks$filter == "predict"][1L]
    bad <- after
    # Method 6 requires the decimal feature. Method 7 is unassigned.
    for (id in 6:7) {
      bad[at] <- as.raw(id)
      expect_error(rws_unserialize(redigest(bad)), "unknown prediction method")
    }
    bad[at] <- as.raw(0L)
    expect_error(rws_unserialize(redigest(bad)), "invalid prediction method")
    bad <- after
    bad[at + 1L] <- as.raw(0L)
    expect_error(rws_unserialize(redigest(bad)), "invalid prediction frame")
    # An older prediction bit permits entry to the decoder, but
    # cannot authorize the new methods or the wrong element width.
    legacy <- set_features(after, "predict")
    wrong <- legacy
    start <- length(file_header(after)) + 1L + sum(blocks$written[blocks$payload < at])
    offset <- varint_at(after, start)[2]
    expect_identical(wrong[offset], as.raw(0xd0))
    wrong[offset] <- as.raw(0xc0)
    expect_error(rws_unserialize(redigest(wrong)), "unknown prediction method")
    legacy <- set_features(legacy, "ordered", value = FALSE)
    expect_error(rws_unserialize(redigest(legacy)), "unknown prediction method")
    after <- set_features(after, "ordered", value = FALSE)
    expect_error(rws_unserialize(redigest(after)), "unknown block filter|invalid prediction")

    disabled <- rws_serialize(x, TRUE)
    Sys.unsetenv("RWS_ORDERED")
    expect_true(identical(disabled, rws_serialize(x, TRUE)))
    Sys.setenv(RWS_ORDERED = 1)
    bytes <- rws_serialize(x, TRUE)
    b <- written_blocks(bytes)
    predicted <- b$filter == "predict"
    codes <- as.integer(bytes[b$payload[predicted]])
    stats <- .Call(rws:::r_rws_diagnostics, x)
    expect_true(method %in% codes)
    expect_identical(stats[["first_order"]], as.double(sum(codes == 4L)))
    expect_identical(stats[["second_order"]], as.double(sum(codes == 5L)))
    expect_identical(stats[["predict_blocks"]], as.double(sum(predicted)))
    expect_identical(stats[["predict_bytes"]], as.double(sum(b$written[predicted])))
  }
  check(times, 4L)
  check(smooth, 5L)

  Sys.setenv(RWS_ORDERED = 1, RWS_PREDICT = 1)
  mixed <- list(times, as.double(sample.int(10000L, 32768L, TRUE)) * 3600)
  bytes <- rws_serialize(mixed, TRUE)
  expect_true(has_feature(bytes, "predict"))
  expect_true(has_feature(bytes, "ordered"))
  expect_identical(rws_unserialize(bytes), mixed)
  Sys.unsetenv(compression_switches)

  # Make exactly 8 or 9 of the 32 sampled neighbours tie with
  # their distant counterparts. Either block compresses well if tried.
  for (hits in c(23L, 24L)) {
    x <- times[1:32768]
    offset <- 1024L * (seq_len(32L - hits) - 1L)
    x[offset + 2L] <- x[offset + 513L]
    Sys.setenv(RWS_ORDERED = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_ORDERED")
    after <- rws_serialize(x, "compact")
    if (hits == 23L)
      expect_true(identical(before, after))
    else
      expect_true(has_feature(after, "ordered"))
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(after), raw())))
  }

  for (x in list(sample(times), runif(n), rnorm(n))) {
    Sys.setenv(RWS_ORDERED = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_ORDERED")
    expect_true(identical(before, rws_serialize(x, "compact")))
  }
})

ordered_trials <- function(x) unname(compact_trials(x)["ordered_trials"])

test_that("ordered differences are made only where a sample of them is small", {
  scope_envvars(compression_switches)
  set.seed(824)
  n <- 32768L
  # The 64 rows that are sampled. The step from each to the next counts.
  sampled <- 2 + (0:63 * (n - 2)) %/% 64
  # Steps of 2^36 or so units in the last place, all the same but for 64.
  # Numbers from 1 to 2 have patterns that go up by one for each unit.
  steps <- function(at) {
    step <- rep(2^36 + 12345677, n - 1)
    step[at] <- step[at] + 2^30 + sample.int(2^30, 64)
    1 + cumsum(c(0, step)) * 2^-52
  }
  written <- function(x) {
    Sys.setenv(RWS_ORDERED = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_ORDERED")
    after <- rws_serialize(x, "compact")
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(after), raw())))
    list(before = before, after = after)
  }

  # Three rows on, the odd steps are not seen, and differences win.
  x <- steps(sampled + 3)
  expect_identical(ordered_trials(x), 1)
  tried <- written(x)
  expect_true(has_feature(tried$after, "ordered"))
  expect_lt(length(tried$after), length(tried$before) / 2)
  # The step that they share counts once, not for each of the 64 rows,
  # or second differences would look 38 bits a value smaller.
  blocks <- written_blocks(tried$after)
  expect_identical(tried$after[blocks$payload[blocks$filter == "predict"]], as.raw(4L))

  # The same steps where the sample sees them: what each adds to the step
  # before it takes 32 bits, over a byte more than the block does without.
  x <- steps(sampled)
  expect_identical(ordered_trials(x), 0)
  passed <- written(x)
  expect_lt(length(passed$before), (32 - 8) / 8 * n)
  expect_true(identical(passed$before, passed$after))

  # A sample that sees only even steps, of a slope that is noisy elsewhere.
  # The noise fills four planes as it is, and spills into a fifth in the
  # differences, so the trial is made and loses.
  noise <- sample.int(2^31 - 1, n)
  noise[c(sampled - 1, sampled, sampled + 1)] <- 0
  x <- 1 + ((seq_len(n) - 1) * 2^36 + noise) * 2^-52
  expect_identical(ordered_trials(x), 1)
  lost <- written(x)
  expect_true(identical(lost$before, lost$after))

  # The random numbers have 32 bits, and the zeros below these don't count.
  zeros <- written(sort(runif(n)))
  expect_true(has_feature(zeros$after, "ordered"))
  expect_lt(length(zeros$after), length(zeros$before))
})

test_that("blocks of floats are left to float32", {
  scope_envvars(compression_switches)
  set.seed(824)
  # Steps of whole units in the last place of a float from 1 to 2
  x <- 1 + cumsum(sample(0:200, 32768L, TRUE)) * 2^-23
  expect_identical(ordered_trials(x), 0)
  floats <- rws_serialize(x, "compact")
  expect_true(has_feature(floats, "float32"))
  expect_false(has_feature(floats, "ordered"))
  # Differences of the doubles would have won without it.
  Sys.setenv(RWS_FLOAT32 = 0)
  expect_identical(ordered_trials(x), 1)
  expect_true(has_feature(rws_serialize(x, "compact"), "ordered"))
})

test_that("ordered predictions decode known zigzag codes in little-endian planes", {
  # The keys of -1, -0, +0 and +1 are 400fffffffffffff, 7fffffffffffffff,
  # 8000000000000000 and bff0000000000000. All following keys equal +1's.
  # Construct the two sets of residuals independently of the writer.
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "ordered")
  expected <- c(-1, -0, 0, rep(1, 125))
  check <- function(method, words) {
    codes <- matrix(raw(1024), nrow = 128)
    for (i in seq_along(words)) {
      starts <- seq.int(15L, 1L, -2L)
      codes[i, ] <- as.raw(strtoi(substring(words[i], starts, starts + 1L), 16L))
    }
    frames <- lapply(1:8, function(j) zstd_frame(codes[, j]))
    payload <- c(as.raw(method), do.call(c, frames))
    bytes <- with_digest(c(
      header,
      as.raw(c(3, 0, 0x8d)), varints(128),
      varints(1024), as.raw(0xd0), varints(length(payload)), payload,
      as.raw(c(1, 0, 31))
    ))
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(expected, raw()))
  }
  check(4, c("801ffffffffffffe", "7fe0000000000000", "0000000000000002", "7fe0000000000000"))
  check(5, c(
    "801ffffffffffffe", "003ffffffffffffd", "7fdffffffffffffd",
    "7fdffffffffffffe", "7fdfffffffffffff"
  ))
})
