test_that("mixed hex and UUID keys pack alongside references and other strings", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(8)
    ids <- hex_keys(20000L)
    ids[1:7] <- c("", NA, ids[10], "0123456789abcdefABCDef0123456789",
                  intToUtf8(233L), strrep("0", 32), strrep("F", 32))
    attr(ids, "sample") <- ids[1:1000]
    x <- list(1L, ids, ids[1:1000], ids)
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_HEX = 0)
      before <- rws_serialize(x, mode)
      Sys.unsetenv("RWS_HEX")
      bytes <- rws_serialize(x, mode)
      expect_lt(length(bytes), length(before) * 0.90)
      expect_true(has_feature(bytes, 32))
      expect_identical(bytes, written_bytes(x, mode))
      out <- rws_unserialize(bytes)
      expect_identical(out, x)
      expect_identical(Encoding(out[[2]]), Encoding(ids))
      expect_true(same_object(out[[2]], out[[4]]))
    }
    expect_false(has_feature(rws_serialize(ids, "fast"), 32))
    blocks <- written_blocks(rws_serialize(ids, "balanced"))
    packed <- blocks$method == 8
    expect_true(any(packed))
    stats <- .Call(rws:::r_rws_diagnostics, ids)
    expect_identical(stats[["packed_blocks"]], as.numeric(sum(packed)))
    expect_identical(stats[["packed_bytes"]], as.numeric(sum(blocks$written[packed])))
  })
})

test_that("a mostly uniform column can beat fixed-width planes", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(278)
    ids <- hex_keys(10000L)
    plain <- -seq(1, 10000, 10)
    ids[plain] <- gsub("-", "", ids[plain], fixed = TRUE)
    x <- list(ids, ids[seq(20, 10000, 20)], toupper(ids))
    bytes <- rws_serialize(x, "compact")
    expect_true(has_feature(bytes, 32))
    expect_identical(rws_unserialize(bytes), x)
  })
})

test_that("hex packing preserves split keys, literal runs and foreign bytes", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(8)
    ids <- hex_keys(20000L)
    ids[101:200] <- strrep(letters[1:10], 150:249)
    binary <- rawToChar(as.raw(1:255))
    Encoding(binary) <- "bytes"
    ids[201:209] <- c(strrep("A", 31), strrep("a", 33), paste0(strrep("0", 31), "g"),
                      paste0(strrep("b", 31), "A"), strrep("-", 36), binary,
                      NA_character_, intToUtf8(233), "0")
    bytes <- rws_serialize(ids, "compact")
    expect_true(sum(written_blocks(bytes)$method == 8) >= 2)
    out <- rws_unserialize(bytes)
    expect_identical(out, ids)
    expect_identical(Encoding(out), Encoding(ids))
    expect_identical(charToRaw(out[[206]]), as.raw(1:255))
  })
})

test_that("hex packing leaves other text and smaller frames alone", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(9)
    for (x in list(sprintf("%032d", 1:5000), sprintf("%32s", as.character(1:5000)), hex_keys(50))) {
      Sys.setenv(RWS_HEX = 0)
      before <- rws_serialize(x, "balanced")
      Sys.unsetenv("RWS_HEX")
      expect_identical(rws_serialize(x, "balanced"), before)
    }
  })
})

test_that("hex blocks require their feature and complete key and literal streams", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(8)
    bytes <- rws_serialize(hex_keys(1000L))
    expect_true(has_feature(bytes, 32))
    header <- file_header(bytes)
    bytes[flags_byte + 4L] <- as.raw(0)
    expect_error(rws_unserialize(redigest(bytes)), "invalid hex block")

    u32 <- function(x) writeBin(as.integer(x), raw(), endian = "little")
    block <- function(commands, offset = 24L, n = 34L, method = 8L) {
      data <- c(u32(offset), u32(length(commands)), raw(16L), zstd_frame(as.raw(commands)))
      with_digest(c(header, varints(n), as.raw(method), varints(length(data)), data))
    }
    # A filtered block is rejected before the incomplete literal run.
    expect_error(rws_unserialize(block(5, method = 0x18, n = 64)), "invalid hex block")
    expect_error(rws_unserialize(block(1, offset = 25, n = 64)), "invalid hex block")
    expect_error(rws_unserialize(block(1, offset = 8, n = 64)), "invalid hex block")
    expect_error(rws_unserialize(block(1, offset = 104, n = 64)), "invalid hex block")
    expect_error(rws_unserialize(block(5, n = 64)), "invalid hex run")
    expect_error(rws_unserialize(block(c(0, 1), n = 72)), "invalid hex key")
    expect_error(rws_unserialize(block(0, n = 72)), "invalid hex block")
  })
})

test_that("a hex block restores all four styles in key order", {
  header <- file_header(rws_serialize(1, "balanced"))
  header[flags_byte + 4L] <- as.raw(1)
  id <- "0123456789abcdef0123456789abcdef"
  uuid <- "01234567-89ab-cdef-0123-456789abcdef"
  key <- rep(as.raw(seq(1, 255, by = 34)), 2)
  # A literal tag and length, four styles, then the end marker.
  commands <- as.raw(c(5, 16, 4, 0:3, 4, 31))
  frame <- zstd_frame(commands)
  block <- function(n, keys = 4L) {
    offset <- 8L + 16L * keys
    data <- c(writeBin(c(offset, length(commands)), raw(), endian = "little"), rep(key, keys), frame)
    with_digest(c(header, varints(n), as.raw(8), varints(length(data)), data))
  }
  expect_identical(rws_unserialize(block(147)), c(id, uuid, toupper(id), toupper(uuid)))
  # The final dashed key ends at 146, and the literal end marker at 147.
  expect_error(rws_unserialize(block(145)), "invalid hex key")
  expect_error(rws_unserialize(block(146)), "invalid hex run")
  expect_error(rws_unserialize(block(147, keys = 5L)), "invalid hex block")
})
