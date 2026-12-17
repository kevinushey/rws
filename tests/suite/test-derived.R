derived_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  at[as.integer(bytes[at]) >= 6L]
}

check_derived <- function(x, methods) {
  Sys.setenv(RWS_DERIVED = 0)
  before <- rws_serialize(x, "compact")
  fast <- rws_serialize(x, "fast")
  balanced <- rws_serialize(x, TRUE)
  Sys.unsetenv("RWS_DERIVED")
  expect_identical(rws_serialize(x, "balanced"), balanced)
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), length(before))
  expect_identical(bitwAnd(as.integer(bytes[extension_bytes[1]]), 96L), 64L)
  expect_identical(bytes, written_bytes(x, "compact"))
  expect_identical(bytes[derived_headers(bytes)], as.raw(methods))
  Sys.setenv(RWS_DERIVED = 1)
  expect_identical(rws_serialize(x, "fast"), fast)
  expect_identical(rws_serialize(x, TRUE), bytes)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(stats[["derived"]], as.numeric(length(methods)))
  expect_identical(stats[["column_blocks"]], stats[["derived"]])
  expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
  Sys.setenv(RWS_DERIVED = 0)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  bytes
}

test_that("changes of offset leave a slope visible in adjacent differences", {
  compression_test({
    set.seed(159)
    hour <- as.double(sample(0:23, 32768, TRUE))
    time <- 1500000000 + rep(0:127, each = 256) * 86400 + 3600 * hour
    expect_lt(cor(hour, time)^2, 0.01)
    Sys.setenv(RWS_LINEAR = 1)
    bytes <- rws_serialize(list(hour, time), "compact")
    blocks <- written_blocks(bytes)
    at <- blocks$payload[blocks$filter == "column"]
    expect_length(at, 1L)
    expect_identical(bytes[at], as.raw(2))
    expect_identical(readBin(bytes[at + 8:11], integer(), 1L), 3600L * 64L)
    expect_identical(bitwAnd(as.integer(bytes[extension_bytes[1]]), 96L), 32L)
    expect_identical(rws_unserialize(bytes), list(hour, time))
  })
})

test_that("affine predictions preserve double bits across blocks and changes of slope", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(160)
    x <- rnorm(65536L)
    y <- x * 1.8 + 32
    y[8193:32768] <- x[8193:32768] * -3 - 7
    y[32769:65536] <- as.vector(scale(x[32769:65536]))
    x[2:6] <- c(NA_real_, Inf, -Inf, NaN, -0)
    y[11:16] <- c(NA_real_, NaN, -0, Inf, -Inf, pi)
    y[30002] <- .Machine$double.xmin / 2
    y[65536] <- -0
    bytes <- check_derived(list(x, y), c(6, 6))
    at <- derived_headers(bytes)
    expect_identical(bytes[at + 2L], as.raw(c(2, 1)))
    expect_identical(readBin(bytes[at[1] + 8:11], integer(), 1L), 8192L)
    expect_identical(readBin(bytes[at[2] + 4:7], integer(), 1L), 32768L)
    expect_lt(length(bytes), length(rws_serialize(x, "compact")) + 60000L)
  })
})

test_that("quotients and remainders use floor division and keep every exception", {
  compression_test({
    set.seed(161)
    x <- sample(-50000:50000, 32768, TRUE)
    q <- as.double(x %/% 100L)
    r <- x %% 100L
    x[2:3] <- c(NA_integer_, -2147483647L)
    q[4:7] <- c(NA_real_, -0, NaN, Inf)
    r[8:9] <- c(NA_integer_, 2147483647L)
    bytes <- check_derived(list(x, q, r), 7:8)
    at <- derived_headers(bytes)
    expect_identical(bytes[at + 1L], as.raw(1:2))
    expect_identical(bytes[at + 2L], as.raw(c(100, 100)))
    z <- as.double(x)
    z[100:102] <- c(-Inf, 0.25, 2^40)
    check_derived(list(z, r), 8L)
  })
})

test_that("derived keys cover later rows and evict by payload count", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(162)
    x <- sample.int(1000000L, 524288L + 65536L, TRUE)
    bytes <- check_derived(list(x, 3L * x + 7L), rep(6, 9))
    last <- tail(derived_headers(bytes), 1L)
    expect_identical(readBin(bytes[last + 4:7], integer(), 1L), 524288L)

    key <- x[1:4096]
    gap <- lapply(1:16, function(i) integer(4096 + i))
    kept <- c(list(key), gap[1:15], list(key %% 10L))
    bytes <- check_derived(kept, 8L)
    expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(16))
    evicted <- c(list(key), gap, list(key %% 10L))
    before <- rws_serialize(evicted, "compact")
    Sys.setenv(RWS_DERIVED = 1)
    expect_identical(rws_serialize(evicted, "compact"), before)
  })
})

test_that("feature bits track winning filters in a workspace with payload references", {
  compression_test({
    skip_if_not(packs_decimals())
    set.seed(163)
    x <- rnorm(32768L)
    key <- sample.int(100000L, 32768L, TRUE)
    value <- list(x, x[], key, -2L * key, 1.8 * x + 32, x)
    Sys.setenv(RWS_DEDUP_PAYLOADS = 1, RWS_LINEAR = 1, RWS_DERIVED = 1)
    file <- tempfile()
    on.exit(unlink(file))
    rws_save(file, list2env(list(value = value)), compress = "compact")
    bytes <- readBin(file, raw(), file.size(file))
    expect_identical(bitwAnd(as.integer(bytes[extension_bytes[1]]), 96L), 96L)
    expect_true(has_feature(bytes, 5))
    expect_identical(bytes[derived_headers(bytes) + 1L], as.raw(3))
    set_compression_switches("0")
    out <- new.env()
    rws_load(file, out)
    expect_true(identical(out$value, value, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out$value[[1]], out$value[[6]]))
    expect_false(same_object(out$value[[1]], out$value[[2]]))
  })
})

test_that("unrelated data and losing predictions leave the format alone", {
  compression_test({
    set.seed(164)
    key <- runif(32768)
    y <- runif(length(key))
    # Even an exact fit on every sampled position can be a bad plan.
    at <- seq.int(1L, length(y), by = 512L)
    y[at] <- 2 * key[at]
    for (x in list(list(key, rnorm(length(y))), list(key, y))) {
      Sys.setenv(RWS_DERIVED = 0)
      before <- rws_serialize(x, "compact")
      Sys.setenv(RWS_DERIVED = 1)
      expect_identical(rws_serialize(x, "compact"), before)
    }
  })
})

test_that("derived blocks have independent decoding examples and check their headers", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[extension_bytes[1]] <- as.raw(64)
  key <- rep(c(1 + 2^-27, -101, 0, 101), 256)
  items <- c(as.raw(c(0x91, 2, 0x0d)), varints(length(key)), writeBin(key, raw()), as.raw(c(0x8d, 16)))
  prefix <- c(varints(length(items)), as.raw(0), items)
  segment <- function(end, slope = 1, offset = 0) {
    c(writeBin(as.integer(end), raw()), writeBin(c(slope, offset), raw()))
  }
  block <- function(method, param, model = raw(), id = 1, start = 0L, frame = zstd_frame(raw(128))) {
    payload <- c(
      as.raw(c(method, id)), writeBin(as.integer(param), raw(), size = 2L),
      writeBin(start, raw()), model, frame
    )
    with_digest(c(header, prefix, varints(128), as.raw(0xf0), varints(length(payload)), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(block(7, 100)), list(key, rep(c(0, -2, 0, 1), 4)))
  expect_identical(rws_unserialize(block(8, 100)), list(key, rep(c(0, 99, 0, 1), 4)))
  expect_error(rws_unserialize(block(9, 1)), "invalid derived column transform")
  expect_error(rws_unserialize(block(7, 1)), "invalid derived column transform")
  expect_error(rws_unserialize(block(7, 10, id = 2)), "invalid derived column key")
  expect_error(rws_unserialize(block(7, 10, start = 1009L)), "invalid derived column offset")
  expect_error(rws_unserialize(block(8, 10, frame = raw(8))), "invalid derived column frame")
  expect_error(rws_unserialize(block(6, 0)), "invalid derived column transform")
  expect_error(rws_unserialize(block(6, 17)), "invalid derived column transform")
  expect_error(rws_unserialize(block(6, 2)), "short derived column header")
  unmarked <- block(7, 10)
  unmarked[extension_bytes[1]] <- as.raw(32)
  expect_error(rws_unserialize(redigest(unmarked)), "invalid column transform")
  expect_error(rws_unserialize(block(2, 10)), "invalid column transform")

  # A fused multiply-add would give -2^-54 for the first row.
  bytes <- block(6, 2, c(segment(1, 1 - 2^-27, -1), segment(16, 2, 3)))
  if (packs_decimals()) {
    expected <- list(key, c(0, key[2:16] * 2 + 3))
    expect_true(identical(rws_unserialize(bytes), expected, num.eq = FALSE))
    expect_error(rws_unserialize(block(6, 1, segment(15))), "incomplete derived column segments")
    expect_error(rws_unserialize(block(6, 1, segment(17))), "invalid derived column segment")
    expect_error(rws_unserialize(block(6, 1, segment(16, Inf))), "invalid derived column segment")
    expect_error(rws_unserialize(block(6, 2, c(segment(8), segment(8)))), "invalid derived column segment")
  } else {
    expect_error(rws_unserialize(bytes), "cannot be read exactly")
  }
})
