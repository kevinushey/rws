test_that("balanced and compact gather short numeric payloads without changing the object graph", {
  compression_test({
    set.seed(206)
    note <- runif(17)
    records <- lapply(seq_len(5000), function(i) {
      list(
        id = i,
        name = paste0("record-", i),
        x = structure(round(runif(8), 2), note = note),
        tags = sample(letters, 3),
        active = sample(c(TRUE, FALSE, NA), 4, TRUE),
        n = sample.int(100L, 5)
      )
    })
    records[[5]] <- records[[2]]
    plain <- rws_serialize(records, "compact")
    before <- rws_serialize(records, "balanced")
    fast <- rws_serialize(records, "fast")
    Sys.unsetenv("RWS_RECORDS")
    bytes <- rws_serialize(records, "compact")
    expect_lt(length(bytes), length(plain) * 0.8)
    balanced <- rws_serialize(records, "balanced")
    expect_lt(length(balanced), length(before) * 0.8)
    expect_serialized_as_written(records, TRUE)
    expect_identical(rws_unserialize(balanced), records)
    expect_serialized_as_written(records, "compact")
    blocks <- written_blocks(bytes)
    expect_gt(sum(blocks$method == 6L), 1L)

    Sys.setenv(RWS_RECORDS = 1)
    expect_identical(rws_serialize(records, "fast"), fast)
    measured <- rws_serialize(records, TRUE)
    expect_identical(measured, balanced)
    blocks <- written_blocks(measured)
    stats <- .Call(rws:::r_rws_diagnostics, records)
    expect_gt(stats[["record_blocks"]], 0)
    if (packs_decimals())
      expect_gt(stats[["decimal_plans"]], 0)
    expect_identical(stats[["record_bytes"]], sum(blocks$written[blocks$method == 6L]))
    expect_identical(sum(stats[1:6]), as.numeric(length(measured)))

    Sys.setenv(RWS_RECORDS = 0)
    out <- rws_unserialize(bytes)
    expect_identical(out, records)
    expect_true(same_object(out[[2]], out[[5]]))
    expect_true(same_object(attr(out[[1]]$x, "note"), attr(out[[5000]]$x, "note")))
    bytes[extension_bytes] <- plain[extension_bytes]
    expect_error(rws_unserialize(redigest(bytes)), "invalid record block")
  })
})

test_that("balanced samples short numeric payloads before gathering a single stream", {
  compression_test({
    set.seed(206)
    check <- function(x, gather) {
      Sys.setenv(RWS_RECORDS = 0)
      plain <- rws_serialize(x, TRUE)
      Sys.setenv(RWS_RECORDS = 1)
      full <- rws_serialize(x, TRUE)
      expect_lt(length(full), length(plain))
      expect_true(any(written_blocks(full)$method == 6L))

      Sys.unsetenv("RWS_RECORDS")
      bytes <- rws_serialize(x, "balanced")
      expect_identical(bytes, if (gather) full else plain)
      # Compact can choose a different encoding within each stream.
      compact <- rws_serialize(x, "compact")
      expect_true(any(written_blocks(compact)$method == 6L))
      expect_identical(rws_unserialize(compact), x)
      expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    }

    # The first 16 payloads stay in place. The last of the next 32
    # values determines whether the sample fits in 24 bits.
    x <- lapply(1:2000, function(i) sample.int(100L, 6L, TRUE))
    x[[17]][1] <- 0L
    x[[22]][2] <- 16777215L
    check(x, TRUE)
    x[[22]][2] <- 16777216L
    check(x, FALSE)
    x[[22]][2] <- 0L
    x[[22]][3] <- 16777216L
    check(x, TRUE)

    check(lapply(1:2000, function(i) rnorm(8)), FALSE)
    if (packs_decimals())
      check(lapply(1:2000, function(i) round(runif(8), 2)), TRUE)
  })
})

test_that("record blocks preserve exact bits and reset around long vectors", {
  compression_test({
    set.seed(206)
    x <- lapply(1:3000, function(i) {
      list(values = c(runif(i %% 11), -0, Inf, -Inf, NA_real_, NaN, -NaN), codes = sample.int(7L, 4, TRUE))
    })
    after <- lapply(1:3000, function(i) list(i, sample.int(16L, 4)))
    data <- list(x, random_raw(2^18), runif(512), integer(1023), rev(x), x, after)
    Sys.setenv(RWS_RECORDS = 1)
    bytes <- rws_serialize(data, "compact")
    blocks <- written_blocks(bytes)
    direct <- which(blocks$method == 0L & blocks$size == 2^18)
    gathered <- which(blocks$method == 6L)
    expect_length(direct, 1L)
    expect_true(any(gathered < direct))
    expect_true(any(gathered > direct))
    expect_true(identical(rws_unserialize(bytes), data, num.eq = FALSE, single.NA = FALSE))
    file <- tempfile()
    on.exit(unlink(file))
    rws_write(data, file, "compact")
    out <- rws_read(file)
    expect_true(identical(out, data, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out[[1]], out[[6]]))
    expect_true(same_object(out[[1]][[1]], out[[5]][[3000]]))
  })
})

test_that("a losing record trial leaves the old stream and version intact", {
  compression_test({
    x <- lapply(1:3000, function(i) integer(8))
    before <- rws_serialize(x, "compact")
    stats <- .Call(rws:::r_rws_diagnostics, x)
    Sys.setenv(RWS_RECORDS = 1)
    expect_identical(rws_serialize(x, "compact"), before)
    expect_identical(.Call(rws:::r_rws_diagnostics, x), stats)
  })
})

test_that("a later payload can use the same key across winning and losing record trials", {
  compression_test({
    set.seed(262)
    Sys.setenv(RWS_RECORDS = 1, RWS_PREDICT = 1, RWS_DEDUP_PAYLOADS = 1)
    key <- sample.int(31L, 8192L, TRUE)
    for (win in c(FALSE, TRUE)) {
      records <- lapply(1:2000, function(i) if (win) sample.int(100L, 6L, TRUE) else integer(8))
      # The dependent vector flushes the records before the copy looks up key.
      x <- list(key, records, runif(31L)[key], key[])
      bytes <- rws_serialize(x)
      blocks <- written_blocks(bytes)
      expect_identical(any(blocks$method == 6L), win)
      expect_true(has_feature(bytes, 5))
      expect_identical(.Call(rws:::r_rws_diagnostics, x)[["lookup"]], 1)
      expect_identical(bytes, written_bytes(x, TRUE))
      expect_identical(rws_unserialize(bytes), x)
    }
  })
})

test_that("record streams must describe exactly one block", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[extension_bytes[2]] <- as.raw(32)
  # A tag and a length, then 64 zero integers packed into a constant block.
  record <- function(
    gap = 2L,
    bytes = 256L,
    stream = 1L,
    mask = 11L,
    method = 0x30,
    decoded = 258L,
    extra = raw()
  ) {
    map <- bitwShiftL(gap, 12L) + bytes + stream
    payload <- c(
      as.raw(c(mask, 4 * length(map), 0)), writeBin(as.integer(map), raw()),
      as.raw(c(2, 0, 0x8c, 64, 0x80, 2, method, 0, 0)), extra
    )
    size <- as.raw(c(0x80 + decoded %% 128L, decoded %/% 128L))
    with_digest(c(header, size, as.raw(c(6, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(record()), integer(64))
  expect_error(rws_unserialize(record(gap = 3L)), "invalid record map")
  # The second entry consumes the entire stream, leaving just the
  # zero-length first entry to reject.
  empty <- record(gap = c(2L, 0L), bytes = c(0L, 256L))
  expect_error(rws_unserialize(empty), "invalid record map")
  expect_error(rws_unserialize(record(bytes = 252L)), "invalid record map")
  expect_error(rws_unserialize(record(bytes = 260L)), "invalid record map")
  expect_error(rws_unserialize(record(stream = 3L, mask = 35L)), "invalid record map")
  # The two lengths fit the stream exactly, but each splits a double.
  split <- record(gap = c(2L, 0L), bytes = c(252L, 4L), stream = 2L, mask = 19L)
  expect_error(rws_unserialize(split), "invalid record map")
  expect_error(rws_unserialize(record(decoded = 257L)), "invalid record streams")
  expect_error(rws_unserialize(record(decoded = 259L)), "invalid record streams")
  for (mask in c(3L, 9L, 10L, 75L))
    expect_error(rws_unserialize(record(mask = mask)), "invalid record streams")
  expect_error(rws_unserialize(record(extra = raw(1L))), "invalid record streams")
  expect_error(rws_unserialize(record(method = 6L)), "invalid record block")
})

test_that("record blocks frame a direct payload with a partial final block", {
  compression_test({
    Sys.setenv(RWS_RECORDS = 1)
    set.seed(261)
    records <- function() lapply(1:2000, function(i) sample.int(100L, 6L, TRUE))
    bytes <- as.raw(sample.int(256L, 2L * 262144L + 73L, TRUE) - 1L)
    x <- list(records(), bytes, records(), bytes)

    file <- tempfile()
    on.exit(unlink(file), add = TRUE)
    encoded <- rws_serialize(x, "balanced")
    blocks <- written_blocks(encoded)
    expect_identical(blocks$method[c(1L, nrow(blocks))], c(6L, 6L))
    expect_identical(blocks$size[2:4], c(262144, 262144, 73))
    rws_write(x, file, "balanced")
    expect_identical(readBin(file, "raw", file.size(file)), encoded)
    for (out in list(rws_unserialize(encoded), rws_read(file))) {
      expect_identical(out, x)
      expect_true(same_object(out[[2]], out[[4]]))
    }
  })
})
