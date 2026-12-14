test_that("ordered doubles use block-local integer differences without changing bits", {
  compression_test({
    Sys.unsetenv(compression_switches)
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
      expect_true(bitwAnd(as.integer(after[12]), 64L) != 0L)
      blocks <- written_blocks(after)
      methods <- as.integer(after[blocks$payload[blocks$filter == "predict"]])
      expect_true(method %in% methods)
      expect_true(identical(after, written_bytes(x, "compact")))
      Sys.setenv(RWS_ORDERED = 0)
      y <- rws_unserialize(after)
      expect_true(identical(writeBin(x, raw()), writeBin(y, raw())))
      at <- blocks$payload[blocks$filter == "predict"][1L]
      bad <- after
      bad[at] <- as.raw(6L)
      expect_error(rws_unserialize(bad), "unknown prediction method")
      bad[at] <- as.raw(0L)
      expect_error(rws_unserialize(bad), "invalid prediction method")
      bad <- after
      bad[at + 1L] <- as.raw(0L)
      expect_error(rws_unserialize(bad), "invalid prediction frame")
      after[12] <- as.raw(bitwAnd(as.integer(after[12]), 191L))
      expect_error(rws_unserialize(after), "unknown block filter|invalid prediction")
    }
    check(times, 4L)
    check(smooth, 5L)

    for (x in list(sample(times), runif(n), rnorm(n))) {
      Sys.setenv(RWS_ORDERED = 0)
      before <- rws_serialize(x, "compact")
      Sys.unsetenv("RWS_ORDERED")
      expect_true(identical(before, rws_serialize(x, "compact")))
    }
  })
})
