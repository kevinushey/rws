has_row_map <- function(bytes) bitwAnd(as.integer(bytes[13L]), 64L) != 0L

test_that("a shared selection restores independent columns, their aliases and attributes", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(272)
    n <- 20003L
    d <- data.frame(id = sample.int(n), x = rnorm(n), y = rnorm(n), z = rnorm(n))
    d$x[1:6] <- c(0, -0, NA_real_, NaN, -NaN, Inf)
    d$x[7:100] <- random_doubles(94)
    d$group <- factor(d$id %% 7L)
    for (rows in list(c(1:100, 102:n), order(d$id), sample.int(n, n, TRUE))) {
      sub <- d[rows, ]
      sub$z[3L] <- -100
      sub$extra <- sub$y + 1
      attr(sub$x, "note") <- "independent"
      input <- list(d, sub, sub$x, d$x)
      Sys.setenv(RWS_ROW_MAPS = 0)
      before <- rws_serialize(input, "compact")
      Sys.unsetenv("RWS_ROW_MAPS")
      after <- rws_serialize(input, "compact")
      expect_true(has_row_map(after))
      expect_lt(length(after), length(before))
      expect_identical(after, written_bytes(input, "compact"))
      restored <- rws_unserialize(after)
      expect_true(identical(restored, input, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
      expect_identical(writeBin(as.vector(restored[[2]]$x), raw()), writeBin(as.vector(sub$x), raw()))
      expect_true(same_object(restored[[2]]$x, restored[[3]]))
      expect_true(same_object(restored[[1]]$x, restored[[4]]))
      expect_false(same_object(restored[[2]]$x, restored[[4]]))
      after[13L] <- as.raw(bitwAnd(as.integer(after[13L]), 191L))
      expect_error(rws_unserialize(after), "invalid row map")
    }
  })
})

test_that("unrelated tables, reverse subsets and disabled modes keep the ordinary layout", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(5)
    d <- data.frame(a = rnorm(4096), b = rnorm(4096))
    sub <- d[-1L, ]
    unrelated <- data.frame(a = rnorm(4096), b = rnorm(4096))
    tiny <- data.frame(a = rep(1L, 4096), b = rep(2L, 4096))
    for (input in list(list(sub, d), list(d, unrelated), list(tiny, tiny[-1L, ]))) {
      Sys.setenv(RWS_ROW_MAPS = 0)
      ordinary <- rws_serialize(input, "compact")
      Sys.setenv(RWS_ROW_MAPS = 1)
      expect_identical(rws_serialize(input, "compact"), ordinary)
      expect_identical(rws_unserialize(ordinary), input)
    }
    for (mode in c("fast", "none", "balanced")) {
      Sys.unsetenv("RWS_ROW_MAPS")
      expect_false(has_row_map(rws_serialize(list(d, sub), mode)))
      Sys.setenv(RWS_ROW_MAPS = 1)
      bytes <- rws_serialize(list(d, sub), mode)
      expect_identical(has_row_map(bytes), mode == "balanced")
      expect_identical(rws_unserialize(bytes), list(d, sub))
    }
  })
})

test_that("a row map shares the exact history without changing older predictor slots", {
  compression_test({
    set.seed(227)
    x <- sample.int(1000000L, 8192L, TRUE)
    d <- data.frame(id = sample.int(8192L), a = rnorm(8192L), b = rnorm(8192L))
    sub <- d[4096:1, ]
    before <- integer(2^20)
    gap <- lapply(1:16, function(i) integer(1024 + i))
    input <- c(list(before, d), gap, list(sub, x, x %% 10L))
    Sys.setenv(RWS_ROW_MAPS = 1)
    only <- rws_serialize(input, "compact")
    expect_true(has_row_map(only))
    expect_identical(bitwAnd(as.integer(only[11]), 64L), 0L)
    expect_identical(rws_unserialize(only), input)

    Sys.setenv(RWS_DERIVED = 1)
    both <- rws_serialize(input, "compact")
    expect_true(has_row_map(both))
    expect_identical(bitwAnd(as.integer(both[11]), 64L), 64L)
    expect_identical(rws_unserialize(both), input)

    # The combined cache holds x across the gap, but an older reader
    # would evict it. A newer key still supports a derived block.
    y <- sample.int(1000000L, 8192L, TRUE)
    legacy <- c(list(d, x), gap, list(x %% 10L, y, y %% 10L))
    bytes <- rws_serialize(legacy, "compact")
    expect_false(has_row_map(bytes))
    expect_identical(bitwAnd(as.integer(bytes[11]), 64L), 64L)
    Sys.setenv(RWS_ROW_MAPS = 0)
    expect_identical(bytes, rws_serialize(legacy, "compact"))
    expect_identical(rws_unserialize(bytes), legacy)
  })
})

test_that("row maps check the key, prior map, counts and selected positions", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[13L] <- as.raw(64)
  marker <- as.raw(c(249, rep(255, 8), 1))
  mask <- as.raw(c(rep(255, 128), 0))
  stream <- function(slot = 0L, mode = 1L, n = 1024L, body = mask, tag = 12L) {
    data <- c(
      as.raw(c(17, 2, 12)), varints(1025), writeBin(1:1025, raw()),
      as.raw(tag), marker, as.raw(c(slot, mode)), varints(n), body, as.raw(31)
    )
    c(header, varints(length(data)), as.raw(0), data)
  }
  expect_identical(rws_unserialize(stream()), list(1:1025, 1:1024))
  expect_error(rws_unserialize(stream(slot = 1)), "invalid row map source")
  expect_error(rws_unserialize(stream(tag = 13)), "invalid row map source")
  expect_error(rws_unserialize(stream(tag = 15)), "invalid row map")
  expect_error(rws_unserialize(stream(mode = 0)), "invalid row map reuse")
  expect_error(rws_unserialize(stream(mode = 3)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1023)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1026)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1025)), "invalid row map bitmap")
  mask[129] <- as.raw(1)
  expect_error(rws_unserialize(stream()), "invalid row map bitmap")
  mask[129] <- as.raw(2)
  expect_error(rws_unserialize(stream(n = 1025)), "invalid row map bitmap")
  expect_error(rws_unserialize(stream(mode = 2, body = writeBin(2:1025, raw()))), "invalid row map index")
})

test_that("a callback can change a column after a row map is planned", {
  skip_if_not_installed("data.table")
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
    set.seed(917)
    d <- data.frame(id = sample.int(4096L), x = rnorm(4096L), y = rnorm(4096L))
    sub <- d[4096:100, ]
    dt <- data.table::data.table(x = sub$x)
    sub$x <- dt$x
    attr(sub$id, "trigger") <- structure(1L, class = "rws_edit_subset")
    rws_register_wrapper("rws_edit_subset", function(x) {
      data.table::set(dt, i = 100L, j = "x", value = 42)
      1L
    }, identity)
    on.exit(rws_unregister_wrapper("rws_edit_subset"))
    bytes <- rws_serialize(list(d, sub), "compact")
    expect_true(has_row_map(bytes))
    expect_identical(sub$x[100L], 42)
    restored <- rws_unserialize(bytes)
    expect_identical(restored[[2]]$x, sub$x)
    expect_identical(restored[[2]]$y, sub$y)

    # With whole-payload reuse disabled, data.table still opts out.
    mutable <- data.table::as.data.table(d)
    expect_false(has_row_map(rws_serialize(list(d, mutable[-1L]), "compact")))
    expect_false(has_row_map(rws_serialize(list(mutable, d[-1L, ]), "compact")))
  })
})
