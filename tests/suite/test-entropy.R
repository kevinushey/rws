test_that("compact compares entropy coding with packed and shuffled blocks", {
  compression_test({
    set.seed(205)
    sparse <- runif(65536L) < 0.01
    skewed <- sample.int(20L, 65536L, TRUE, prob = .6^(1:20))
    wide <- sample.int(256L, 65536L, TRUE, prob = c(300, rep(1, 255)))
    wide[1:2] <- c(1L, 256L)
    values <- as.double(skewed[1:32768])
    if (packs_decimals())
      values <- values / 10
    values[1:3] <- c(-0, NA_real_, Inf)
    cases <- list(sparse, replace(skewed, 100L, NA_integer_), wide, values)
    # The 43% logical vector offers less than the required 3% saving.
    controls <- list(runif(65536L) < .43, runif(65536L) < .5, rep(1:4, each = 16384L), rep(1L, 65536L))
    encode <- function(x) rws_serialize(x, "compact")
    before <- lapply(cases, encode)
    unchanged <- lapply(controls, encode)
    balanced <- rws_serialize(sparse, "balanced")
    Sys.unsetenv("RWS_ENTROPY")
    for (i in seq_along(cases)) {
      x <- cases[[i]]
      bytes <- encode(x)
      old_size <- written_blocks(before[[i]])$written[2L]
      expect_lte(written_blocks(bytes)$written[2L], old_size * .97)
      expect_true(any(written_blocks(bytes)$method %% 16L == 4L))
      expect_identical(bitwAnd(as.integer(bytes[12]), 16L), 16L)
      expect_true(identical(x, rws_unserialize(bytes), num.eq = FALSE, single.NA = FALSE))
      expect_identical(written_bytes(x, "compact"), bytes)
    }
    expect_identical(lapply(controls, encode), unchanged)
    expect_identical(rws_serialize(sparse, "balanced"), balanced)
  })
})

test_that("an entropy block needs its version, a valid table and a complete code stream", {
  compression_test({
    Sys.unsetenv("RWS_ENTROPY")
    set.seed(205)
    bytes <- rws_serialize(runif(65536L) < .05, "compact")
    blocks <- written_blocks(bytes)
    start <- blocks$payload[blocks$method %% 16L == 4L]
    expect_length(start, 1L)
    expect_error(rws_unserialize(replace(bytes, 12L, as.raw(0))), "invalid entropy")
    # The method, width, base and two-byte stored size precede the table.
    expect_error(rws_unserialize(replace(bytes, start - 5L, as.raw(4))), "invalid entropy block")
    expect_error(rws_unserialize(replace(bytes, start - 4L, as.raw(9))), "invalid entropy block")
    expect_error(rws_unserialize(replace(bytes, start + 0:3, raw(4))), "invalid entropy table")
    expect_error(rws_unserialize(replace(bytes, start + 0:1, as.raw(255))), "invalid entropy table")
    size <- varint_at(bytes, start - 2L)[1L]
    for (delta in c(-1L, 1L)) {
      changed <- replace(bytes, start - 2:1, varints(size + delta))
      expect_error(rws_unserialize(changed), "invalid entropy stream")
    }
    expect_error(rws_unserialize(replace(bytes, start + 4:7, raw(4))), "invalid entropy")
    expect_error(rws_unserialize(bytes[seq_len(start + 20L)]), "unexpected end of input")

    # Give FALSE all 4096 slots. No bytes follow the four states, and
    # each state stays unchanged throughout decoding, even a wrong one.
    payload <- function(data) {
      c(bytes[seq_len(start - 3L)], varints(length(data)), data, bytes[(start + size):length(bytes)])
    }
    header <- as.raw(c(0, 16, 0, 0, rep(c(0, 0, 128, 0), 4)))
    expect_identical(rws_unserialize(payload(header)), rep(FALSE, 65536L))
    expect_error(rws_unserialize(payload(header[-1L])), "invalid entropy header")
    header[5L] <- as.raw(1)
    expect_error(rws_unserialize(payload(header)), "invalid entropy state")
  })
})

test_that("compact marks entropy coding selected by smaller blocks", {
  compression_test({
    Sys.unsetenv("RWS_ENTROPY")
    set.seed(205)
    x <- c(as.integer(runif(32768L) < .05), as.integer(runif(32768L) < .01) + 1000000L)
    bytes <- rws_serialize(x, "compact")
    expect_gt(sum(written_blocks(bytes)$method %% 16L == 4L), 1L)
    expect_identical(bitwAnd(as.integer(bytes[12]), 16L), 16L)
    expect_identical(rws_unserialize(bytes), x)
    expect_identical(written_bytes(x, "compact"), bytes)
  })
})

test_that("a losing subdivision leaves no entropy version bit", {
  compression_test({
    Sys.unsetenv("RWS_ENTROPY")
    set.seed(205)
    part <- as.integer(runif(8192L) < .05)
    child <- written_blocks(rws_serialize(part, "compact"))
    expect_true(any(child$method %% 16L == 4L))

    # Different ranges invite subdivision, but the repeated parts
    # compress better together, after several children have been tried.
    x <- rep(c(part, part + 1000000L), 4L)
    bytes <- rws_serialize(x, "compact")
    blocks <- written_blocks(bytes)
    expect_true(any(blocks$size == 2^18))
    expect_false(any(blocks$method %% 16L == 4L))
    expect_identical(bitwAnd(as.integer(bytes[12]), 16L), 0L)
    Sys.setenv(RWS_ENTROPY = "0")
    expect_identical(bytes, rws_serialize(x, "compact"))
  })
})
