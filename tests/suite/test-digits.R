source("fixtures/values.R", local = TRUE)

# The bytes of 'x' without the trial, and with it.
with_and_without <- function(x, mode) {
  Sys.setenv(RWS_DIGITS = 0)
  plain <- rws_serialize(x, mode)
  Sys.unsetenv("RWS_DIGITS")
  list(plain = plain, digits = rws_serialize(x, mode))
}

test_that("numbers reproduce the digits, the text around them, attributes, aliases and later strings", {
  scope_envvars(compression_switches)
  for (x in fixture_digits()) {
    attr(x, "label") <- x[1:2]
    tail <- c("before", "after", x[1:10], "after", "before")
    value <- list(c("before", x[1L]), x, x, tail, tail[2:9], rev(x))
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without(value, mode)
      expect_true(has_feature(bytes$digits, "digits"))
      expect_lt(length(bytes$digits), length(bytes$plain))
      expect_identical(written_bytes(value, mode), bytes$digits)
      out <- rws_unserialize(bytes$digits)
      expect_identical(out, value)
      expect_true(same_object(out[[2]], out[[3]]))
      expect_identical(Encoding(out[[2]]), Encoding(x))
    }
    for (mode in c("none", "fast"))
      expect_false(has_feature(rws_serialize(value, mode), "digits"))
  }
})

test_that("numbers keep the least number of digits", {
  scope_envvars(compression_switches)
  key <- fixture_keys(4096L)
  check <- function(x, use = TRUE) {
    bytes <- rws_serialize(x, "compact")
    expect_identical(has_feature(bytes, "digits"), use)
    expect_identical(rws_unserialize(bytes), x)
  }
  check(sprintf("%.0f", key * 37))
  check(sprintf("%05d", key * 37L))
  check(sprintf("n%05d", key * 37L))
  check(sprintf("%05d.csv", key * 37L))
  # one int short of the last, one past it, and the most digits there are
  check(sprintf("%.0f", 2147483647 - key))
  check(replace(sprintf("%.0f", 2147483647 - key), 4001L, "2147483648"))
  check(replace(sprintf("%015.0f", key * 2^20), 4001L, "999999999999999"))

  # two spellings of a number, or a zero that no width explains
  x <- sprintf("%.0f", 100000 + key * 37)
  check(replace(x, 4001:4002, c("7", "007")), FALSE)
  check(replace(x, 4001L, "0123456"), FALSE)
})

test_that("one string of another shape keeps the ordinary encoding", {
  scope_envvars(compression_switches)
  x <- sprintf("%.0f", 100000 + fixture_keys(4096L) * 37)
  bad <- c(
    "", "-1", "+1", " 1", "1 ", "1.5", "1e+05", "0x1f", "1234567890123456",
    "other", intToUtf8(c(0x661, 0x662)), "12/x"
  )
  expect_true(has_feature(rws_serialize(x, "compact"), "digits"))
  for (s in bad) {
    x[4001L] <- s
    bytes <- with_and_without(x, "compact")
    expect_identical(bytes$digits, bytes$plain)
    expect_identical(rws_unserialize(bytes$digits), x)
  }

  affix <- strrep("x", 65L)
  accented <- intToUtf8(233L)
  plain <- replace(x, 4001L, "7")
  for (v in list(paste0(affix, plain), paste0(plain, affix), paste0(accented, plain), rep("17", 4096L), rep(NA_character_, 4096L), plain[1:1023]))
    expect_false(has_feature(rws_serialize(v, "compact"), "digits"))
  expect_true(has_feature(rws_serialize(paste0(strrep("x", 64L), plain, strrep("y", 64L)), "compact"), "digits"))
})

test_that("strings that repeat are weighed against references and indices", {
  scope_envvars(compression_switches)
  set.seed(648)
  labels <- function(n) sprintf("%015.0f", floor(runif(n) * 1e15))
  check <- function(x, use) {
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without(x, mode)
      expect_identical(has_feature(bytes$digits, "digits"), use)
      if (use)
        expect_lt(length(bytes$digits), length(bytes$plain))
      else
        expect_identical(bytes$digits, bytes$plain)
      expect_identical(rws_unserialize(bytes$digits), x)
    }
  }
  # a sequence that comes round again, and labels that a dictionary holds
  check(rep(labels(6000L), length.out = 40000L), FALSE)
  check(sample(labels(1500L), 40000L, TRUE), FALSE)
  check(sprintf("%05d", sample.int(99999L, 40000L, TRUE)), TRUE)
  # Its period shares no factor with the length, so that even steps
  # through the column meet no string twice.
  check(rep_len(sprintf("%09d", sample.int(999999999L, 4097L)), 2^18), FALSE)
})

test_that("a trial that loses leaves nothing behind for later columns", {
  scope_envvars(compression_switches)
  set.seed(648)
  n <- 6000L
  na <- runif(n) < 0.3
  ids <- sprintf("%015.0f", floor(runif(n) * 1e15))
  value <- list(
    c(ids, "other"),
    replace(sample(ids), na, NA),
    replace(sample.int(1e9L, n), na, NA),
    replace(runif(n), na, NA)
  )
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without(value, mode)
    expect_identical(has_feature(bytes$digits, "missing_masks"), mode == "compact")
    expect_identical(bytes$digits, bytes$plain)
    expect_identical(rws_unserialize(bytes$digits), value)
  }
})

# Columns of 'n' rows that the trial takes and columns that it turns down,
# among numeric ones with the same keys, rows and missing values.
mixed_columns <- function(n) {
  keys <- list(sample.int(1e6L, n), sample.int(300L, n, TRUE), cumsum(sample.int(9L, n, TRUE)), sample.int(n %/% 2L, n, TRUE))
  gaps <- list(runif(n) < 0.3, seq_len(n) %% 7L == 0L, logical(n))
  known <- sprintf("%015.0f", floor(runif(n) * 1e15))
  column <- function(kind) {
    key <- keys[[sample.int(4L, 1L)]]
    x <- switch(
      kind,
      sprintf("%07d", key),
      sprintf("id-%.0f/x", 5e9 + key),
      known[key %% n + 1L],
      sample(known),
      rep_len(known[seq_len(n %/% 5L + 1L)], n),
      sprintf("%d%s", key, sample(c("", "x"), n, TRUE)),
      key,
      key * 1.5,
      as.double(key),
      runif(n)
    )
    replace(x, gaps[[sample.int(3L, 1L)]], NA)
  }
  lapply(sample.int(10L, 12L, TRUE), column)
}

test_that("columns that take and turn down the numbers mix with any others", {
  scope_envvars(compression_switches)
  used <- 0L
  for (seed in 1:30) {
    set.seed(seed)
    value <- mixed_columns(sample(c(1024L, 5000L, 9000L), 1L))
    if (seed %% 2L)
      value <- as.data.frame(value, col.names = paste0("v", seq_along(value)), stringsAsFactors = FALSE)
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without(value, mode)
      used <- used + has_feature(bytes$digits, "digits")
      expect_identical(rws_unserialize(bytes$digits), value)
      expect_lt(length(bytes$digits), 1.02 * length(bytes$plain) + 200)
    }
  }
  expect_gt(used, 30L)
})

test_that("a column of known strings in the same order stays as references", {
  scope_envvars(compression_switches)
  x <- sprintf("%09d", 1e8L + fixture_keys(8192L))
  # the extra label keeps the first vector in the ordinary format
  value <- list(c(x, "other"), x[-1L])
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without(value, mode)
    expect_true(has_feature(bytes$digits, "string_deltas"))
    expect_identical(bytes$digits, bytes$plain)
  }
})

test_that("numbers and the strings that spell them share the payload history", {
  scope_envvars(compression_switches, RWS_DEDUP_PAYLOADS = 1)
  key <- 100000L + 37L * fixture_keys(8192L)
  for (numbers in list(key, key * 2^16)) {
    x <- sprintf("%.0f", numbers)
    for (value in list(list(x, numbers), list(numbers, x))) {
      bytes <- rws_serialize(value, "compact")
      expect_true(has_feature(bytes, "digits"))
      expect_true(has_feature(bytes, "payloads"))
      expect_lt(length(bytes), 1.05 * length(rws_serialize(numbers, "compact")) + 100)
      expect_identical(rws_unserialize(bytes), value)
    }
  }
})

test_that("later references count an id for each number", {
  scope_envvars(compression_switches)
  x <- fixture_digits()
  # Without repeats, every string takes an id. With them, only the first
  # of each does, and strings known before take another.
  for (v in x) {
    known <- unique(v[!is.na(v)])[1:50]
    value <- list(c("a", known), v, c("b", known, v[3000:3010], "b"), rev(v)[1:900])
    bytes <- rws_serialize(value, "compact")
    expect_true(has_feature(bytes, "digits"))
    expect_identical(rws_unserialize(bytes), value)
  }
})

test_that("a reader finds numbers that a fixed hash puts in one slot in few steps", {
  steps <- function(x) .Call(rws:::r_rws_digits_steps, x) / length(x)
  expect_lt(steps(seq_len(16384L)), 1)
  expect_lt(steps(2^49 + seq_len(16384L)), 2)

  set.seed(717)
  for (real in c(FALSE, TRUE)) {
    numbers <- clustered_numbers(real)
    expect_gt(length(numbers), 16000L)

    # Without a limit, these take some 10,000 steps each. A table that goes
    # by the seed after eight, and moves what it has once more on the way,
    # takes 17. With rws_value_slot() on its own, it would take hundreds more
    # with some of the seeds.
    taken <- replicate(32L, {
      scope_hash_seed(random_raw(8L))
      steps(numbers)
    })
    expect_lt(max(taken), 20)

    # Without a seed, numbers could be made for the second table as well.
    expect_gt(length(unique(taken)), 1L)
  }
})

test_that("numbers in a leading column preserve pending row maps", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_DIGITS = 1)
  set.seed(377)
  frame <- function(k, prefix) {
    as.data.frame(replicate(k, rnorm(4096L), simplify = FALSE), col.names = paste0(prefix, seq_len(k)))
  }
  # The four sources and 28 intervening columns fill the row history.
  # A new literal would evict the first source and each miss the next.
  source <- frame(4L, "a")
  odd <- seq.int(1L, 4096L, 2L)
  sub <- data.frame(
    id = fixture_digits()$padded[odd],
    source[odd, ],
    stringsAsFactors = FALSE,
    check.names = FALSE
  )
  row.names(sub) <- NULL
  input <- list(source, frame(28L, "x"), sub)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "digits"))
  expect_true(has_feature(bytes, "row_pins"))
  expect_true(has_feature(bytes, "row_maps"))
  expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 0L)
  expect_identical(rws_unserialize(bytes), input)
})
