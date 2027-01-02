uses_mask <- function(bytes) has_feature(bytes, "missing_masks")

test_that("compact shares irregular missing positions across double columns", {
  scope_envvars(compression_switches)
  set.seed(5)
  missing <- runif(1e5) < 0.2
  x <- replicate(10, replace(rnorm(1e5), missing, NA_real_), simplify = FALSE)
  Sys.setenv(RWS_MISSING_MASKS = 0)
  ordinary <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_MISSING_MASKS")
  bytes <- rws_serialize(x, "compact")
  expect_true(uses_mask(bytes))
  expect_lt(length(bytes), 0.98 * length(ordinary))
  expect_identical(written_bytes(x, "compact"), bytes)
  expect_identical(rws_unserialize(bytes), x)
  bytes <- set_features(bytes, "missing_masks", value = FALSE)
  expect_error(rws_unserialize(redigest(bytes)), "invalid missingness mask")
})

test_that("one mask can serve different types, attributes, copies and aliases", {
  scope_compression_test()
  set.seed(275)
  n <- 65539L
  missing <- runif(n) < 0.3
  missing[1:8] <- FALSE
  missing[c(9, n)] <- TRUE
  source <- replace(sample.int(20L, n, TRUE), missing, NA_integer_)
  logicals <- replace(sample(c(TRUE, FALSE), n, TRUE), missing, NA)
  integers <- replace(sample.int(31L, n, TRUE), missing, NA_integer_)
  doubles <- replace(rnorm(n), missing, NA_real_)
  doubles[1:5] <- c(0, -0, NaN, Inf, -Inf)
  # A quieted NA and a different NaN with its own payload.
  other <- writeBin(NA_real_, raw())
  other[7] <- as.raw(0xf8)
  doubles[6] <- readBin(other, "double", 1)
  other[1] <- as.raw(0x11)
  doubles[7] <- readBin(other, "double", 1)

  Sys.setenv(RWS_MISSING_MASKS = 1, RWS_DEDUP_PAYLOADS = 1)
  for (values in list(logicals, integers, doubles)) {
    copy <- values[]
    attr(copy, "label") <- "different"
    x <- list(source, values, values, copy)
    bytes <- rws_serialize(x, "balanced")
    expect_true(uses_mask(bytes))
    expect_true(has_feature(bytes, "payloads"))
    expect_identical(written_bytes(x, "balanced"), bytes)
    out <- rws_unserialize(bytes)
    expect_identical(out, x)
    expect_true(same_object(out[[2]], out[[3]]))
    expect_false(same_object(out[[2]], out[[4]]))
    expect_identical(writeBin(out[[2]], raw()), writeBin(values, raw()))
  }
})

test_that("missingness masks require exact agreement and expire in insertion order", {
  scope_compression_test(RWS_MISSING_MASKS = 1)
  set.seed(275)
  n <- 4096L
  first <- runif(n) < 0.5
  a <- replace(rnorm(n), first, NA_real_)
  b <- replace(rnorm(n), first, NA_real_)
  others <- replicate(8, replace(rnorm(n), runif(n) < 0.5, NA_real_), simplify = FALSE)
  # As many gaps in as many runs, one row further down.
  gaps <- replace(first, c(1, n), FALSE)
  left <- replace(a, c(1, n), 0)
  right <- replace(rnorm(n), c(FALSE, gaps[-n]), NA_real_)
  for (x in list(list(a, b[-1]), list(a, c(b, 1)), list(left, right), list(a),
                 c(list(a), others, list(b)), list(rep(NA, n), rep(NA_integer_, n)),
                 list(rnorm(n), rnorm(n)))) {
    bytes <- rws_serialize(x, "compact")
    expect_false(uses_mask(bytes))
    expect_identical(rws_unserialize(bytes), x)
  }
  kept <- c(list(a), others[1:7], list(b))
  expect_true(uses_mask(rws_serialize(kept, "compact")))
  x <- c(kept, others[8], list(b[], a[]))
  bytes <- rws_serialize(x, "compact")
  expect_true(uses_mask(bytes))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a run of gaps that crosses two words of a mask counts once", {
  scope_envvars(compression_switches)
  set.seed(826)
  # Each run is the last row of 64 and the row after it. With one for each
  # 128 rows or more, the second column is tried.
  runs <- 64L * seq.int(1L, 63L, by = 2L)
  blocks <- function(runs, switch) {
    Sys.setenv(RWS_MISSING_MASKS = switch)
    column <- function() replace(random_integers(4096L), c(runs, runs + 1L), NA)
    compact_trials(list(column(), column()))[["measured_blocks"]]
  }
  expect_identical(length(runs), 32L)
  expect_identical(blocks(runs[-1L], 1), blocks(runs[-1L], 0))
  expect_gt(blocks(runs, 1), blocks(runs, 0))
})

test_that("a literal much smaller than the values present takes no trial", {
  # The trial of contexts would have measured the literals before this one.
  scope_envvars(compression_switches, RWS_CONTEXTS = 0)
  set.seed(826)
  n <- 65536L
  missing <- runif(n) < 0.2
  # as for the remainders above
  missing[seq.int(1L, n, by = 1024L)] <- FALSE
  source <- replace(sample.int(50000L, n, TRUE), missing, NA_integer_)
  trials <- function(x, switch) {
    Sys.setenv(RWS_MISSING_MASKS = switch)
    list(blocks = compact_trials(x)[["measured_blocks"]], bytes = rws_serialize(x, "compact"))
  }

  # Prediction leaves next to nothing of the remainders. Their one block is
  # measured to know that, and the values present are not.
  x <- list(source, source %% 100L)
  off <- trials(x, 0)
  on <- trials(x, 1)
  expect_identical(on$bytes, off$bytes)
  expect_identical(on$blocks, off$blocks + 1)

  # with enough other values, both are measured
  at <- sample.int(n, n / 20)
  x[[2]][at] <- ifelse(missing[at], NA, sample.int(50000L, length(at)))
  expect_identical(trials(x, 1)$blocks, trials(x, 0)$blocks + 2)
})

test_that("sparse and clustered masks skip the dense trial", {
  scope_compression_test()
  set.seed(275)
  for (at in list(1:4000, seq(1, 8192, 512), seq(1, 8192, 192))) {
    x <- replicate(2, replace(rnorm(8192), at, NA_real_), simplify = FALSE)
    Sys.setenv(RWS_MISSING_MASKS = 0)
    ordinary <- rws_serialize(x, "compact")
    Sys.setenv(RWS_MISSING_MASKS = 1)
    expect_identical(rws_serialize(x, "compact"), ordinary)
  }
})

test_that("masked columns enter prediction history at their original length", {
  scope_compression_test()
  set.seed(275)
  Sys.setenv(RWS_MISSING_MASKS = 1, RWS_DERIVED = 1)
  n <- 65536L
  missing <- runif(n) < 0.25
  # Keep the 64 samples of the integer remainder predictor complete.
  missing[seq.int(1L, n, by = 1024L)] <- FALSE
  source <- replace(sample.int(20L, n, TRUE), missing, NA_integer_)
  y <- replace(sample.int(50000L, n, TRUE), missing, NA_integer_)
  x <- list(source, calls_back(), y, y %% 100L)
  bytes <- rws_serialize(x)
  expect_true(uses_mask(bytes))
  expect_true(has_feature(bytes, "derived"))
  expect_identical(written_bytes(x, TRUE), bytes)
  expect_identical(rws_unserialize(bytes), x)

  # Here only the last column is a candidate. Its remainder prediction
  # beats the mask, so the stream should stay unchanged.
  pair <- x[3:4]
  Sys.setenv(RWS_MISSING_MASKS = 0)
  ordinary <- rws_serialize(pair)
  expect_true(has_feature(ordinary, "derived"))
  Sys.setenv(RWS_MISSING_MASKS = 1)
  expect_identical(rws_serialize(pair), ordinary)
})

test_that("a callback cannot mutate missing positions retained from a column", {
  skip_if_not_installed("data.table")
  scope_compression_test()
  set.seed(275)
  Sys.setenv(RWS_MISSING_MASKS = 1)
  n <- 65536L
  missing <- runif(n) < 0.3
  missing[100] <- TRUE
  original <- replace(sample.int(20L, n, TRUE), missing, NA_integer_)
  target <- replace(rnorm(n), missing, NA_real_)
  trigger <- structure(1L, class = "change_missing_row")
  wrap <- function(x) {
    data.table::set(dt, i = 100L, j = "a", value = -1L)
    NULL
  }
  set_wrapper("change_missing_row", wrap, identity)
  for (write in list(rws_serialize, written_bytes)) {
    dt <- data.table::data.table(a = original[])
    bytes <- write(list(dt$a, trigger, target), "compact")
    expect_true(uses_mask(bytes))
    expect_identical(dt$a[100], -1L)
    expect_identical(rws_unserialize(bytes), list(original, NULL, target))
  }
})

test_that("mask history bounds apply to rows of both widths", {
  scope_compression_test()
  set.seed(275)
  Sys.setenv(RWS_MISSING_MASKS = 1)
  for (n in c(4095L, 4096L, 1048576L, 1048577L)) {
    missing <- runif(n) < 0.3
    x <- list(replace(sample.int(10L, n, TRUE), missing, NA_integer_),
              replace(rnorm(n), missing, NA_real_))
    bytes <- rws_serialize(x)
    expect_identical(uses_mask(bytes), n %in% c(4096L, 1048576L))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("the mask switch respects each mode", {
  scope_compression_test()
  set.seed(275)
  missing <- runif(8192) < 0.25
  x <- replicate(2, replace(rnorm(8192), missing, NA_real_), simplify = FALSE)
  for (mode in c("none", "fast", "balanced", "compact")) {
    Sys.setenv(RWS_MISSING_MASKS = 0)
    ordinary <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_MISSING_MASKS")
    default <- rws_serialize(x, mode)
    Sys.setenv(RWS_MISSING_MASKS = 1)
    enabled <- rws_serialize(x, mode)
    expect_identical(default, if (mode == "compact") enabled else ordinary)
    expect_identical(uses_mask(enabled), mode %in% c("balanced", "compact"))
  }
})

test_that("a tiny dense block cannot exceed the reader's expansion limit", {
  scope_compression_test()
  set.seed(275)
  a <- b <- rep(NA_real_, 131072L)
  present <- sample.int(length(a), 32768L)
  a[present] <- rnorm(length(present))
  # One constant dense block would expand to a full MiB after scattering.
  b[present] <- 0
  x <- list(a, b)
  ordinary <- rws_serialize(x)
  Sys.setenv(RWS_MISSING_MASKS = 1)
  expect_identical(rws_serialize(x), ordinary)
  expect_identical(rws_unserialize(ordinary), x)
})

test_that("discarded matrix layouts share their ordinary cost with mask trials", {
  scope_compression_test()
  set.seed(275)
  n <- 65536L
  missing <- runif(n) < 0.25
  source <- replace(sample.int(20L, n, TRUE), missing, NA_integer_)
  y <- replace(rnorm(n), missing, NA_real_)
  for (rows in c(2L, 8192L)) {
    x <- list(source, matrix(y, nrow = rows))
    Sys.setenv(RWS_MISSING_MASKS = 1, RWS_MATRIX_ROWS = 1)
    bytes <- rws_serialize(x)
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    expect_true(uses_mask(bytes))
    expect_identical(bytes, rws_serialize(x))
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("mask slots and dense payload lengths are checked before expansion", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "missing_masks")
  marker <- as.raw(c(249, rep(255, 8), 1))
  first <- c(as.raw(12), marker, as.raw(c(0, 31)))
  bytes <- with_digest(c(header, varints(length(first)), as.raw(0), first))
  expect_error(rws_unserialize(bytes), "invalid missingness mask")
  a <- rep(c(NA_integer_, 1L), 2048)
  b <- rep(c(NA_integer_, 2L), 2048)
  stream <- function(slot = 0, tag = 12, dense = rep(2L, 2048)) {
    payload <- c(as.raw(c(17, 2, 12)), varints(length(a)), writeBin(a, raw()),
                 as.raw(tag), marker, as.raw(slot), writeBin(dense, raw()), as.raw(31))
    with_digest(c(header, varints(length(payload)), as.raw(0), payload))
  }
  expect_identical(rws_unserialize(stream()), list(a, b))
  expect_error(rws_unserialize(stream(slot = 1)), "invalid missingness mask slot")
  expect_error(rws_unserialize(stream(slot = 8)), "invalid missingness mask slot")
  expect_error(rws_unserialize(stream(tag = 15)), "invalid missingness mask")
  expect_error(rws_unserialize(stream(dense = 2L)), "corrupt or truncated")

  integer_item <- function(x) c(as.raw(12), varints(length(x)), writeBin(x, raw()))
  check_slot <- function(prefix, slot) {
    items <- do.call(c, lapply(prefix, integer_item))
    payload <- c(as.raw(c(17, length(prefix) + 1L)), items, as.raw(12), marker,
                 as.raw(slot), writeBin(rep(2L, 2048), raw()), as.raw(31))
    bytes <- with_digest(c(header, varints(length(payload)), as.raw(0), payload))
    expect_identical(rws_unserialize(bytes), c(prefix, list(b)))
  }

  # Gaps at both ends of a word of 64 rows, and in a last word that is
  # not full. Also leave one dense value at either end, so that the
  # expansion finishes with all leading gaps or the dense prefix.
  n <- 4096L + 37L
  gaps <- c(1L, 63:66, 129L, 192L, 193L, 4095:4097, n)
  for (at in list(gaps, setdiff(seq_len(n), gaps), seq_len(n - 1L), 2:n)) {
    first <- replace(seq_len(n), at, NA_integer_)
    second <- replace(rev(seq_len(n)), at, NA_integer_)
    payload <- c(as.raw(c(17, 2, 12)), varints(n), writeBin(first, raw()), as.raw(12), marker,
                 as.raw(0), writeBin(second[!is.na(second)], raw()), as.raw(31))
    bytes <- with_digest(c(header, varints(length(payload)), as.raw(0), payload))
    expect_identical(rws_unserialize(bytes), list(first, second))
  }

  # Only mixed masks take slots. A repeated mask leaves the next slot free.
  check_slot(list(integer(4096), rep(NA_integer_, 4096), a), 0L)

  # The writer may skip a trial for a single run, but the corresponding
  # literal still occupies slot zero. The alternating mask is in slot one.
  clustered <- sort(a, na.last = TRUE)
  check_slot(list(clustered, a), 1L)
  check_slot(list(clustered, clustered + 1L, a), 1L)
})
