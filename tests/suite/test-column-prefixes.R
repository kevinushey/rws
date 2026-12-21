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
  # A separate full copy would choose string deltas instead.
  input <- list(x, x$tract, x$block, unique(x$block), x$block[1:512], x)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  result <- rws_unserialize(bytes)
  expect_identical(result, input)
  expect_true(same_object(result[[1]]$tract, result[[2]]))
  expect_true(same_object(result[[1]]$block, result[[3]]))
  expect_true(same_object(result[[1]]$copy, result[[3]]))
  expect_true(same_object(result[[1]], result[[6]]))
  expect_false(same_object(result[[3]], result[[5]]))
  expect_false(has_feature(rws_serialize(list(x$block, x), "compact"), "column_prefixes"))
})

test_that("both sources can move ahead of their codes across multiple blocks", {
  scope_envvars(compression_switches)
  k <- fixture_keys(70001L)
  # Enough full codes to outgrow the local dictionary on each side.
  p <- sprintf("%06d", k %% 2003L)
  q <- sprintf("%08d", k %% 2013L)
  a <- paste0(p, k %% 10L)
  b <- paste0(q, sprintf("%03d", k %% 31L))
  x <- data.frame(a, b, p, q, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  expect_true(has_feature(bytes, "column_order"))
  # Each suffix header occupies its own short, uncompressed block.
  marker <- as.raw(c(241, rep(255, 8), 1))
  at <- grepRaw(marker, bytes, all = TRUE, fixed = TRUE)
  expect_length(at, 2L)
  expect_identical(bytes[at[1L] + 10:14], c(varints(nrow(x)), as.raw(c(2, 1))))
  expect_identical(bytes[at[2L] + 10:14], c(varints(nrow(x)), as.raw(c(3, 3))))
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
  check(data.frame(x$tract, x$tract, stringsAsFactors = FALSE))
  # The local dictionaries would have identical indices.
  tract <- sprintf("%03d", fixture_keys(nrow(x)) %% 40L)
  check(data.frame(block = paste0(tract, "7"), tract, stringsAsFactors = FALSE))
  check(data.frame(x$block, rev(x$tract), stringsAsFactors = FALSE))
  # Adding one digit to every suffix takes the column beyond the
  # four-digit limit. A 33-byte tract also exceeds the format.
  check(data.frame(paste0(x$block, "0"), x$tract, stringsAsFactors = FALSE))
  extra <- strrep("0", 22L)
  check(data.frame(paste0(extra, x$block), paste0(extra, x$tract), stringsAsFactors = FALSE))
  # Include a miss beyond the sample and a marked string.
  last <- nrow(x)
  marked <- paste0(x$tract[last], "000", intToUtf8(233))
  Encoding(marked) <- "bytes"
  for (value in c(NA_character_, "000000000009999", x$tract[last], paste0(x$tract[last], "000A"), marked)) {
    y <- x
    y$block[last] <- value
    check(y)
  }
  x$tract[last] <- NA_character_
  check(x)
})

test_that("an earlier attribute can turn a prefix into a reference", {
  scope_envvars(compression_switches)
  x <- fixture_column_prefixes()
  x$other <- rep(1L, nrow(x))
  attr(x$other, "codes") <- x$tract
  x <- x[c("other", "tract", "block")]
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "column_prefixes"))
  out <- rws_unserialize(bytes)
  expect_identical(out, x)
  expect_true(same_object(attr(out$other, "codes"), out$tract))

  # The first pair cannot use a snapshot. Leave the move for the second.
  x <- x[c("other", "block", "tract")]
  x$area <- paste0("1", x$block)
  x$region <- paste0("1", x$tract)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  out <- rws_unserialize(bytes)
  expect_identical(out, x)
  expect_true(same_object(attr(out$other, "codes"), out$tract))
})

test_that("moving a prefix cannot make its attribute write the code column", {
  scope_envvars(compression_switches)
  set.seed(485)
  key <- c(0:17219, sample(0:17219, 72000L - 17220L, TRUE))
  block <- sprintf("%05d", key)
  x <- data.frame(key, block, tract = substr(block, 1L, 1L), stringsAsFactors = FALSE)
  attr(x$tract, "codes") <- x$block
  # Moving tract ahead of extra would also write block before key.
  extra <- paste0(x$tract, sample(0:9, length(key), TRUE))
  for (table in list(x, cbind(extra, x, stringsAsFactors = FALSE))) {
    bytes <- rws_serialize(table, "compact")
    expect_true(has_feature(bytes, "large_contexts"))
    out <- rws_unserialize(bytes)
    expect_identical(out, table)
    expect_true(same_object(attr(out$tract, "codes"), out$block))
  }
})

test_that("a moved prefix is still available after a match that cannot move", {
  scope_envvars(compression_switches)
  set.seed(551)
  tract <- sprintf("%05d", sample.int(16384L))
  x <- data.frame(
    a = paste0(tract, "12"),
    b = paste0(tract, "3"),
    short = substr(tract, 1L, 2L),
    tract,
    stringsAsFactors = FALSE
  )
  # Only b matches short. It must reuse tract since short cannot move as well.
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  expect_lt(length(bytes), 1.1 * length(rws_serialize(x[-2L], "compact")))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a prefix whose data went out with a wrapper keeps its sharing", {
  scope_envvars(compression_switches)
  x <- fixture_column_prefixes()
  view <- .Internal(wrap_meta(x$tract, NA_integer_, 0L))
  skip_if_not(is_altrep(view))
  expect_true(same_object(altrep_data1(view), x$tract))
  input <- list(view, x, x$tract)
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "column_prefixes"))
  out <- rws_unserialize(bytes)
  expect_identical(out, input)
  expect_true(same_object(out[[2]]$tract, out[[3]]))
})

test_that("a callback cannot change the leading digits of an independent column", {
  skip_if_not_installed("data.table")
  scope_envvars(compression_switches)
  trigger <- structure(1L, class = "rws_edit_prefix")
  changed <- "98765432100"
  wrap <- function(value) {
    if (writing)
      data.table::set(d, i = 100L, j = "tract", value = changed)
    list(d)
  }
  unwrap <- function(value) {
    if (!writing)
      data.table::set(value[[1]], i = 100L, j = "tract", value = changed)
    NULL
  }
  rws_register_wrapper("rws_edit_prefix", wrap, unwrap)
  on.exit(rws_unregister_wrapper("rws_edit_prefix"), add = TRUE)

  for (writing in c(TRUE, FALSE)) {
    x <- fixture_column_prefixes()
    original <- x$tract[100L]
    d <- data.frame(tract = x$tract, stringsAsFactors = FALSE)
    expect_true(same_object(d$tract, x$tract))
    if (writing)
      x$block[100L] <- paste0(changed, "0003")
    bytes <- rws_serialize(list(d, trigger, x), "compact")
    expect_false(has_feature(bytes, "column_prefixes"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[1]]$tract[100L], if (writing) original else changed)
    expect_true(same_object(out[[1]]$tract, out[[3]]$tract))
    expect_identical(out[[3]]$block, x$block)
  }
})

test_that("a resumed interrupt cannot change a prefix already written", {
  skip_if_not_installed("data.table")
  scope_envvars(compression_switches)
  k <- fixture_keys(16384L)
  for (both in c(TRUE, FALSE)) {
    tract <- sprintf("%03d", k %% 257L)
    block <- paste0(tract, k %% 10L)
    gap <- sprintf("group-%d", k %% 17L)
    x <- data.frame(tract, gap, block, stringsAsFactors = FALSE)
    original <- tract[]
    # Leave 32 KiB until the writer polls. The tract's 64 KiB of
    # dictionary indices take it past that point before the block codes.
    input <- list(raw(2^24 - 2^15), x)
    expect_true(has_feature(rws_serialize(input, "compact"), "column_prefixes"))
    # R itself can deliver a pending interrupt at the next collection.
    gc()
    result <- withCallingHandlers(
      .Call(rws:::r_rws_serialize_interrupted, input, "compact", FALSE),
      interrupt = function(condition) {
        if (both) {
          data.table::set(x, i = 100L, j = "tract", value = "999")
          data.table::set(x, i = 100L, j = "block", value = "9994")
        } else {
          data.table::set(x, i = seq_along(tract), j = "tract", value = substring(tract, 1L, 2L))
        }
        invokeRestart("resume")
      }
    )
    expect_false(result[[2]])
    expect_identical(has_feature(result[[1]], "column_prefixes"), !both)
    out <- rws_unserialize(result[[1]])[[2]]
    expect_identical(out$tract, original)
    expect_identical(out$block, x$block)
  }
})

test_that("a prefix that already predicts the code keeps its dictionary indices", {
  scope_envvars(compression_switches)
  set.seed(551)
  k <- sample.int(512L, 65536L, replace = TRUE)
  tract <- sprintf("%03d", k)
  block <- paste0(tract, sprintf("%02d", k %% 64L))
  x <- data.frame(tract, block, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  Sys.setenv(RWS_COLUMN_PREFIXES = 0)
  expect_identical(bytes, rws_serialize(x, "compact"))
  expect_false(has_feature(bytes, "column_prefixes"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a later column can reuse the same indices under different labels", {
  scope_envvars(compression_switches)
  set.seed(551)
  tract <- rep(as.character(0:3), 32768L)
  block <- paste0(tract, sprintf("%03d", sample(0:999, length(tract), TRUE)))
  x <- data.frame(tract, block, stringsAsFactors = FALSE)
  expect_true(has_feature(rws_serialize(x, "compact"), "column_prefixes"))
  check <- function(input) {
    Sys.setenv(RWS_COLUMN_PREFIXES = 0)
    plain <- rws_serialize(input, "compact")
    Sys.unsetenv("RWS_COLUMN_PREFIXES")
    bytes <- rws_serialize(input, "compact")
    expect_identical(bytes, plain)
    expect_identical(rws_unserialize(bytes), input)
  }

  ids <- match(block, unique(block)) - 1L
  # A code can also determine a zone shared by several codes.
  suffix <- as.integer(substr(block, 2L, 4L))
  shifted <- ids + rep(c(0L, 4000L), each = 65536L)
  for (zone in list(paste0("zone-", block), ids, as.double(ids), suffix, paste0("zone-", suffix), shifted)) {
    # Prediction history also spans elements of the enclosing list.
    check(data.frame(x, zone, stringsAsFactors = FALSE))
    check(list(x, zone))
  }
  # Even a wrapper carrying metadata writes its backing vector.
  view <- .Internal(wrap_meta(ids, NA_integer_, 1L))
  if (is_altrep(view))
    check(list(x, view))
  # A few residuals still cost less than losing the predictor.
  check(list(x, replace(ids, length(ids), -1L)))
  check(list(x, replace(ids, which(duplicated(ids))[1L], NA_integer_)))
})

test_that("a separate key can predict the dictionary better than a suffix", {
  scope_envvars(compression_switches)
  set.seed(127)
  n <- 131072L
  key <- c(0:511, sample(0:511, n - 512L, TRUE))
  tract <- sprintf("%02d", key %/% 100L)
  block <- sprintf("%04d", key)
  x <- data.frame(key, tract, block, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  Sys.setenv(RWS_COLUMN_PREFIXES = 0)
  expect_identical(bytes, rws_serialize(x, "compact"))
  expect_false(has_feature(bytes, "column_prefixes"))
  expect_identical(rws_unserialize(bytes), x)

  # The first pair already has a key. Leave the move for the second.
  Sys.unsetenv("RWS_COLUMN_PREFIXES")
  area <- sprintf("%07d", sample.int(n))
  x <- data.frame(key, block, tract, code = paste0(area, "1"), area, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("ordered copies keep the deltas of their string ids", {
  scope_envvars(compression_switches)
  set.seed(121)
  tract <- sprintf("%03d", rep(0:127, each = 128L))
  suffix <- sprintf("%03d", unlist(replicate(128L, sample(0:127), simplify = FALSE)))
  block <- paste0(tract, suffix)
  x <- data.frame(tract, block = block[], stringsAsFactors = FALSE)
  expect_false(same_object(x$block, block))
  check <- function(input) {
    Sys.setenv(RWS_COLUMN_PREFIXES = 0)
    old <- rws_serialize(input, "compact")
    Sys.unsetenv("RWS_COLUMN_PREFIXES")
    bytes <- rws_serialize(input, "compact")
    expect_true(has_feature(old, "string_deltas"))
    expect_identical(bytes, old)
    expect_identical(rws_unserialize(bytes), input)
  }
  for (table in list(x, rev(x))) {
    check(list(block, table))
    check(list(table, block))
    check(data.frame(codes = block, table, stringsAsFactors = FALSE))
  }
  out <- rws_unserialize(rws_serialize(list(x, block), "compact"))
  expect_false(same_object(out[[1]]$block, out[[2]]))
  # The first-use ids are close even though the rows are far apart.
  for (step in 255:256) {
    i <- seq_along(block)
    j <- as.vector(rbind(i, (i + step - 1L) %% length(i) + 1L))
    check(data.frame(
      tract = rep(tract, each = 2L),
      block = rep(block, each = 2L),
      copy = block[j],
      stringsAsFactors = FALSE
    ))
  }
  check(data.frame(x, copy = replace(block, 1L, NA_character_), stringsAsFactors = FALSE))
  check(data.frame(x, copy = rev(block), stringsAsFactors = FALSE))
  # A ninth column can use string ids even outside the prefix search.
  for (j in 1:6)
    x[[paste0("extra", j)]] <- rep("constant", nrow(x))
  x$copy <- block[]
  check(x)

  tract <- sprintf("%07d", sample.int(65536L))
  block <- paste0(tract, "1234")
  x <- data.frame(tract, block, stringsAsFactors = FALSE)
  check(list(x, block[-1L]))
  both <- c(block, rev(block))
  check(list(x, both))
  view <- .Internal(wrap_meta(both, NA_integer_, 0L))
  if (is_altrep(view))
    check(list(x, view))
  small <- list(x, block[1:4096])
  expect_true(has_feature(rws_serialize(small, "compact"), "column_prefixes"))

  block <- paste0(tract, sprintf("%04d", sample(0:9999, length(tract), TRUE)))
  x <- data.frame(tract, block, stringsAsFactors = FALSE)
  check(list(x, block[1:32768], block[32769:65536]))
  small <- list(x, block[1:2048], block[2049:4096])
  expect_true(has_feature(rws_serialize(small, "compact"), "column_prefixes"))
})

test_that("long repeated sequences can reuse earlier text blocks", {
  scope_envvars(compression_switches)
  set.seed(551)
  k <- rep(sample(0:65535), 15L)
  tract <- sprintf("%04d", k %/% 64L)
  block <- paste0(tract, sprintf("%02d", k %% 64L))
  x <- data.frame(tract, block, stringsAsFactors = FALSE)
  reversed <- rev(x)
  bytes <- rws_serialize(x, "compact")
  moved <- rws_serialize(reversed, "compact")
  Sys.setenv(RWS_COLUMN_PREFIXES = 0)
  expect_identical(bytes, rws_serialize(x, "compact"))
  expect_false(has_feature(bytes, "column_prefixes"))
  expect_identical(rws_unserialize(bytes), x)
  # Reordering can change the string ids before the text trial.
  expect_lt(length(moved), 1.01 * length(rws_serialize(reversed, "compact")))
  expect_false(has_feature(moved, "column_prefixes"))
  expect_identical(rws_unserialize(moved), reversed)
})

test_that("distinct sampled suffixes can still compress well in runs", {
  scope_envvars(compression_switches)
  tract <- sprintf("%03d", fixture_keys(16384L) %% 40L)
  block <- paste0(tract, sprintf("%04d", (seq_along(tract) - 1L) %/% 64L))
  x <- data.frame(block, tract, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "column_prefixes"))
  expect_identical(rws_unserialize(bytes), x)
  Sys.setenv(RWS_COLUMN_PREFIXES = 0)
  expect_lt(length(bytes), 0.5 * length(rws_serialize(x, "compact")))
})

test_that("a periodic pair leaves the column move for a later pair", {
  scope_envvars(compression_switches)
  x <- data.frame(
    code = rep(c("011", "021", "012", "022"), 4096L),
    prefix = rep(c("01", "02"), 8192L),
    stringsAsFactors = FALSE
  )
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "column_order"))
  expect_false(has_feature(bytes, "column_prefixes"))

  # A nonperiodic suffix can also be the ordinary indices themselves.
  set.seed(551)
  code <- paste0("1", c(0:9, sample(0:9, 16374L, TRUE)))
  same <- data.frame(code, prefix = "1", stringsAsFactors = FALSE)
  expect_false(has_feature(rws_serialize(same, "compact"), "column_order"))
  for (pair in list(x, same)) {
    table <- cbind(pair, fixture_column_prefixes())
    bytes <- rws_serialize(table, "compact")
    expect_true(has_feature(bytes, "column_prefixes"))
    expect_identical(rws_unserialize(bytes), table)
  }
})

test_that("suffixes must beat the separate digit planes of ordinary strings", {
  scope_envvars(compression_switches)
  set.seed(551)
  tract <- sprintf("%07d", seq_len(65536L))
  # Each pair of digits repeats often, but their joint period is 63,503.
  pair <- function(n) sprintf("%02d", rep(sample(0:99, n, TRUE), length.out = length(tract)))
  block <- paste0(tract, pair(251L), pair(253L))
  x <- data.frame(tract, block, stringsAsFactors = FALSE)
  bytes <- rws_serialize(x, "compact")
  Sys.setenv(RWS_COLUMN_PREFIXES = 0)
  plain <- rws_serialize(x, "compact")
  expect_true(has_feature(plain, "string_planes"))
  expect_identical(bytes, plain)
  expect_identical(rws_unserialize(bytes), x)
})

test_that("suffixes must beat ordinary text above the context dictionary limit", {
  scope_envvars(compression_switches)
  set.seed(551)
  codes <- function(k) {
    tract <- sprintf("%04d", k %/% 64L)
    block <- paste0(tract, sprintf("%02d", k %% 64L))
    data.frame(tract, block, stringsAsFactors = FALSE)
  }
  check <- function(x) {
    Sys.setenv(RWS_COLUMN_PREFIXES = 0)
    before <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_COLUMN_PREFIXES")
    after <- rws_serialize(x, "compact")
    expect_identical(after, before)
    expect_identical(rws_unserialize(after), x)
  }

  # More than one distinct string per four rows. Repeated stretches
  # compress well as references, both within the column and across vectors.
  shuffled <- sample(0:65535)
  check(codes(c(0:196607, rep(shuffled + 196608L, 11L))))
  repeated <- codes(rep(shuffled, 3L))
  for (table in list(repeated, rev(repeated)))
    check(list(codes(0:65535)$block, codes(shuffled)$block, table))
})
