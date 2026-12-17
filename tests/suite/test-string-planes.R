test_that("fixed-width character vectors compete with ordinary text blocks", {
  compression_test({
    set.seed(212)
    ids <- sprintf("id-%07d", 1:60000)
    times <- format(as.POSIXct("2024-01-01", tz = "UTC") + sort(sample.int(3e7, 60000)))
    for (mode in c("balanced", "compact")) {
      for (x in list(ids, sample(ids), times, sample(times))) {
        Sys.setenv(RWS_STRING_PLANES = 0)
        before <- rws_serialize(x, mode)
        Sys.unsetenv("RWS_STRING_PLANES")
        after <- rws_serialize(x, mode)
        expect_lt(length(after), length(before) * 0.85)
        expect_true(has_feature(after, 24))
        expect_identical(after, written_bytes(x, mode))
        expect_identical(rws_unserialize(after), x)
        after[extension_bytes[3]] <- as.raw(bitwAnd(as.integer(after[extension_bytes[3]]), 254L))
        expect_error(rws_unserialize(redigest(after)), "invalid string planes")
      }
    }

    boundary <- ids[1:1024]
    bytes <- rws_serialize(boundary)
    expect_true(has_feature(bytes, 24))
    stats <- .Call(rws:::r_rws_diagnostics, boundary)
    expect_identical(stats[["shuffled_blocks"]], 1)
    expect_identical(stats[["shuffled_bytes"]], as.numeric(length(bytes) - length(file_header(bytes)) - digest_size))
    expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))

    for (x in list(ids[1:1023], ids[1:20], rep(ids[1:100], 300), paste(state.name, 1:10000))) {
      Sys.setenv(RWS_STRING_PLANES = 0)
      before <- rws_serialize(x)
      Sys.unsetenv("RWS_STRING_PLANES")
      expect_identical(rws_serialize(x), before)
    }
    expect_false(has_feature(rws_serialize(ids, "fast"), 24))
  })
})

test_that("shuffling a block cannot displace a smaller ordinary frame", {
  compression_test({
    # Windows in random order share long substrings within rows.
    set.seed(200)
    text <- paste(sample(letters, 6000, TRUE), collapse = "")
    starts <- sample.int(5000)
    x <- substring(text, starts, starts + 60L)
    expect_identical(length(unique(x)), 5000L)
    before <- rws_serialize(x)
    Sys.unsetenv("RWS_STRING_PLANES")
    after <- rws_serialize(x)
    expect_identical(after, before)
    expect_identical(rws_unserialize(after), x)
  })
})

test_that("string planes preserve all headers, including references and encoding marks", {
  compression_test({
    Sys.unsetenv(compression_switches)
    ids <- sprintf("id-%07d", 1:60000)
    ids[c(7, 101, 102)] <- c("", NA, ids[10])
    ids[1001] <- paste0("x", intToUtf8(233L))
    attr(ids, "sample") <- ids[1:2000]
    x <- list(1L, ids, ids[1:1000], ids, rep("other", 512))
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, 24))
      out <- rws_unserialize(bytes)
      expect_identical(out, x)
      expect_true(same_object(out[[2]], out[[4]]))
      expect_identical(Encoding(out[[2]]), Encoding(ids))
    }
  })
})

test_that("string planes run from the first column through the last partial row", {
  x <- sprintf("%03d", 1:100)
  bytes <- rws_serialize(x, FALSE)
  body <- without_digest(bytes)[-seq_along(file_header(bytes))]
  stride <- 4L
  expect_true(length(body) %% stride != 0)
  indices <- seq_along(body) - 1L
  frame <- zstd_frame(body[order(indices %% stride, indices)])
  header <- file_header(rws_serialize(x, TRUE))
  header[extension_bytes[3]] <- as.raw(1)
  block <- c(varints(length(body)), as.raw(7), varints(length(frame) + 1), as.raw(stride), frame)
  expect_identical(rws_unserialize(with_digest(c(header, block))), x)
})

test_that("string planes validate the stride and the compressed bytes", {
  header <- file_header(rws_serialize(1, TRUE))
  header[extension_bytes[3]] <- as.raw(1)
  block <- function(..., method = 7) with_digest(c(header, as.raw(c(100, method, ...))))
  expect_error(rws_unserialize(block(2, 6, 1, method = 0x17)), "invalid string planes")
  expect_error(rws_unserialize(block(2, 1, 1)), "invalid string planes")
  expect_error(rws_unserialize(block(1, 6)), "invalid string planes")
  expect_error(rws_unserialize(block(2, 0, 1)), "invalid string planes")
  expect_error(rws_unserialize(block(2, 65, 1)), "invalid string planes")
  expect_error(rws_unserialize(block(2, 6, 1)), "invalid compressed block")
})

test_that("a fresh block can select a different string stride", {
  compression_test({
    Sys.unsetenv("RWS_STRING_PLANES")
    x <- list(sprintf("id-%07d", 1:10000), numeric(50000), sprintf("timestamp-%09d", 1:10000))
    bytes <- rws_serialize(x)
    blocks <- written_blocks(bytes)
    expect_identical(bytes[blocks$payload[blocks$method == 7]], as.raw(c(11, 21)))
    expect_identical(rws_unserialize(bytes), x)
  })
})

test_that("a text prefix uses the reconstructed bytes of a string-plane block", {
  compression_test({
    Sys.unsetenv(c("RWS_STRING_PLANES", "RWS_TEXT_PREFIX"))
    set.seed(236)
    ids <- sprintf("id-%07d", sample.int(9999999, 20000))
    # The header of a ten-byte ASCII literal is 82, the letter R.
    # Repeat the encoded literals in a string larger than one block.
    text <- strrep(paste0("R", ids, collapse = ""), 2)
    x <- list(ids, text)
    bytes <- rws_serialize(x, "compact")
    expect_identical(written_blocks(bytes)$method[1:2], c(7L, 3L))
    expect_identical(rws_unserialize(bytes), x)
  })
})
