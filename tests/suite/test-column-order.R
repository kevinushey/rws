# Compact mode should recover the savings from a good physical order
# while keeping the original positions, attributes and shared columns.
check_column_order <- function(x, fraction) {
  scope_envvars(compression_switches)
  Sys.setenv(RWS_COLUMN_ORDER = 0)
  old <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_COLUMN_ORDER")
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), fraction * length(old))
  expect_true(has_feature(bytes, "column_order"))
  expect_identical(written_bytes(x, "compact"), bytes)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))

  for (mode in c("none", "fast", "balanced"))
    expect_false(has_feature(rws_serialize(x, mode), "column_order"))
  Sys.setenv(RWS_CONTEXTS = 0)
  expect_false(has_feature(rws_serialize(x, "compact"), "column_order"))
}

test_that("a distant key can explain a column across many slow-changing columns", {
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  x <- data.frame(key)
  for (j in 1:25)
    x[[paste0("group", j)]] <- rep(sample.int(32L, n / 128L, TRUE), each = 128L)
  x$code <- sprintf("label-%d", ifelse(runif(n) < 0.95, key %% 50L, key %% 17L))
  check_column_order(x, 0.8)
})

test_that("a difference can be written ahead of the value it predicts", {
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  slot <- sample.int(1200L, 300L)[key] + 100L
  delay <- sample(-18L:18L, n, TRUE)
  clock <- function(x) x %/% 60L * 100L + x %% 60L
  x <- data.frame(key, actual = clock(slot + delay), planned = clock(slot), delay = as.double(delay))
  check_column_order(x, 0.98)
})

test_that("a useful existing predictor can outweigh the advantage of a later difference", {
  scope_envvars(compression_switches)
  set.seed(44)
  n <- 65536L
  key <- sample.int(300L, n, TRUE)
  actual <- sample.int(1200L, 300L)[key] + 100L
  delay <- sample(-18L:18L, n, TRUE)
  x <- data.frame(key, actual, planned = actual - delay, delay)
  for (tbl in list(x, x[-1L], x[c("key", "delay", "planned", "actual")]))
    expect_false(has_feature(rws_serialize(tbl, "compact"), "column_order"))
})

source("fixtures/values.R", local = TRUE)

test_that("logical column positions, attributes and shared references survive the move", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  x$delay <- as.double(x$delay)
  x$delay[1:3] <- c(NA_real_, fixture_nan, fixture_negative_zero)
  attr(x$planned, "note") <- "planned"
  names(x)[2:3] <- "time"
  input <- list(x, x[[2L]], x[[3L]], x[[4L]], x)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_true(identical(out, input, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  expect_true(same_object(out[[1]], out[[5]]))
  for (i in 2:4)
    expect_true(same_object(out[[1]][[i]], out[[i]]))
})

test_that("the difference trial needs an eligible table and both coding methods", {
  scope_envvars(compression_switches)
  x <- fixture_column_order()
  uses_order <- function(x) has_feature(rws_serialize(x, "compact"), "column_order")
  expect_true(uses_order(x))
  expect_false(uses_order(unclass(x)))
  expect_false(uses_order(structure(x, class = c("data.table", "data.frame"))))
  expect_false(uses_order(x[-1L, ]))
  expect_false(uses_order(transform(x, index = seq_len(nrow(x)))))
  nested <- x
  nested$extra <- vector("list", nrow(x))
  expect_false(uses_order(nested))
  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  expect_false(uses_order(x))
  Sys.unsetenv("RWS_CONTEXT_STEPS")
  Sys.setenv(RWS_DERIVED = 0)
  expect_false(uses_order(x))
})

test_that("a row map takes precedence over reordering its columns", {
  scope_envvars(compression_switches)
  set.seed(44)
  x <- fixture_column_order()
  x$uid <- sample.int(nrow(x))
  x$amount <- rnorm(nrow(x))
  sub <- x[sample.int(nrow(x)), ]
  expect_true(has_feature(rws_serialize(sub, "compact"), "column_order"))
  x$extra <- vector("list", nrow(x))
  input <- list(x, sub)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "row_maps"))
  expect_false(has_feature(bytes, "column_order"))
  expect_identical(rws_unserialize(bytes), input)
})
