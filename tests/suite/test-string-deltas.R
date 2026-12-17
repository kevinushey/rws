test_that("ordered references use differences within a character vector", {
  compression_test({
    set.seed(312)
    ids <- sprintf("id-%07d", sample.int(999999L, 150000L))
    copy <- ids[seq_along(ids)]
    subset <- ids[sort(sample.int(length(ids), 80000L))]
    mixed <- rev(ids)
    mixed[1:5] <- c(NA, "first", "", ids[1], "first")
    mixed[1000] <- NA
    attr(mixed, "last") <- ids[10]
    x <- list(ids, copy, subset, mixed, mixed, c("first", "", ids[9]))
    for (mode in c("fast", "balanced", "compact")) {
      Sys.setenv(RWS_STRING_DELTAS = 0)
      before <- rws_serialize(x, mode)
      expect_false(has_feature(before, 25))
      Sys.unsetenv("RWS_STRING_DELTAS")
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, 25))
      expect_lt(length(bytes), length(before) * 0.6)
      expect_identical(bytes, written_bytes(x, mode))
      y <- rws_unserialize(bytes)
      expect_identical(y, x)
      expect_true(same_object(y[[4]], y[[5]]))
      bytes[extension_bytes[3]] <- as.raw(bitwAnd(as.integer(bytes[extension_bytes[3]]), 253L))
      expect_error(rws_unserialize(redigest(bytes)), "unexpected string differences")
    }

    expect_false(has_feature(rws_serialize(x, "none"), 25))
  })
})

test_that("the ordered reference sample skips shuffled ids and runs", {
  compression_test({
    set.seed(3)
    n <- 200000L
    ids <- sprintf("id-%07d", sample.int(9999999L, n))

    # Taking the first pair of every interval would see 32 small steps
    # even though the rest of the vector is shuffled.
    set.seed(112)
    j <- sample.int(n)
    at <- 1L + (0:31) * (n %/% 32L)
    j[at] <- 1:32
    j[at + 1L] <- 2:33
    cases <- list(ids, list(ids, ids[j]), list(ids, sample(ids)), list(ids, rep(ids[1], 10000)))
    for (mode in c("fast", "balanced", "compact")) {
      for (value in cases) {
        Sys.setenv(RWS_STRING_DELTAS = 0)
        before <- rws_serialize(value, mode)
        Sys.unsetenv("RWS_STRING_DELTAS")
        expect_true(identical(rws_serialize(value, mode), before))
      }
    }
  })
})

test_that("differences cannot point outside the string table", {
  header <- file_header(rws_serialize(1, TRUE))
  header[extension_bytes[3]] <- as.raw(2)
  item <- function(code, n = 2) {
    marker <- c(252, rep(255, 8), 1)
    data <- as.raw(c(0x90, marker, n, 10, 97, code, 31))
    with_digest(c(header, as.raw(c(length(data), 0)), data))
  }
  expect_identical(rws_unserialize(item(1)), c("a", "a"))
  expect_identical(rws_unserialize(item(c(10, 98, 0, 3, 5), 5)), c("a", "b", NA, "a", "b"))
  expect_error(rws_unserialize(item(1, c(rep(255, 9), 1))), "length exceeds input size")
  expect_error(rws_unserialize(item(3)), "unknown string")
  expect_error(rws_unserialize(item(5)), "unknown string")
  expect_error(rws_unserialize(item(c(129, 128, 128, 128, 32))), "invalid string difference")
})
