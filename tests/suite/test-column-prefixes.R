source("fixtures/values.R", local = TRUE)

test_that("a decimal suffix can follow a prefix in either column order", {
  scope_envvars(compression_switches)
  x <- fixture_column_prefixes()
  for (table in list(x, rev(x))) {
    Sys.setenv(RWS_COLUMN_PREFIXES = 0)
    old <- rws_serialize(table, "compact")
    Sys.unsetenv("RWS_COLUMN_PREFIXES")
    bytes <- rws_serialize(table, "compact")
    expect_true(has_feature(bytes, "column_prefixes"))
    expect_identical(has_feature(bytes, "column_order"), names(table)[1L] == "block")
    expect_lt(length(bytes), 0.9 * length(old))
    expect_identical(rws_unserialize(bytes), table)
    expect_identical(rws_unserialize(written_bytes(table, "compact")), table)
  }
  for (mode in c("none", "fast", "balanced"))
    expect_false(has_feature(rws_serialize(x, mode), "column_prefixes"))
})

test_that("suffixes preserve shared columns, attributes and later string references", {
  scope_envvars(compression_switches)
  x <- fixture_column_prefixes()
  attr(x$block, "note") <- "code"
  x$copy <- x$block
  input <- list(x$tract, x, x$block, unique(x$block), x$block[], x)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  result <- rws_unserialize(bytes)
  expect_identical(result, input)
  expect_true(same_object(result[[1]], result[[2]]$tract))
  expect_true(same_object(result[[2]]$block, result[[3]]))
  expect_true(same_object(result[[2]]$copy, result[[3]]))
  expect_true(same_object(result[[2]], result[[6]]))
  expect_false(same_object(result[[3]], result[[5]]))
  expect_false(has_feature(rws_serialize(list(x$block, x), "compact"), "column_prefixes"))
})

test_that("both sources can move ahead of their codes across multiple blocks", {
  scope_envvars(compression_switches)
  k <- fixture_keys(70001L)
  p <- sprintf("%06d", k %% 257L)
  q <- sprintf("%08d", k %% 211L)
  x <- data.frame(a = paste0(p, k %% 10L), b = paste0(q, sprintf("%03d", k %% 31L)), p, q)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  expect_true(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_COLUMN_ORDER = 0)
  expect_false(has_feature(rws_serialize(x, "compact"), "column_prefixes"))
})

test_that("an exact row match and an unmarked decimal representation are required", {
  scope_envvars(compression_switches)
  x <- fixture_column_prefixes()
  check <- function(x) {
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, "column_prefixes"))
    expect_false(has_feature(bytes, "column_order"))
    out <- rws_unserialize(bytes)
    expect_identical(out, x)
    expect_identical(Encoding(out[[1]]), Encoding(x[[1]]))
  }
  check(unclass(x))
  check(structure(x, class = c("data.table", "data.frame")))
  check(data.frame(x$tract, x$tract))
  check(data.frame(x$block, rev(x$tract)))
  # Include a miss beyond the sample and a marked string.
  last <- nrow(x)
  marked <- paste0(x$tract[last], "000", intToUtf8(233))
  Encoding(marked) <- "bytes"
  for (value in c(NA_character_, "000000000009999", x$tract[last], marked)) {
    y <- x
    y$block[last] <- value
    check(y)
  }
  x$tract[last] <- NA_character_
  check(x)
})
