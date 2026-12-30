# The same row maps and slots on both sides of the former size limit.
test_that("a filter and a permutation use the existing numeric and character maps", {
  scope_envvars(compression_switches)
  set.seed(762)
  n <- 524289L
  id <- sample.int(n)
  d <- data.frame(word = state.name[id %% 50L + 1L], id = id, x = rnorm(n), stringsAsFactors = FALSE)
  for (rows in list(which(id %% 7L != 0L), order(id))) {
    sub <- d[rows, ]
    row.names(sub) <- NULL
    input <- list(d, sub, sub$word, d$x)
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_ROW_MAPS = "0")
      ordinary <- rws_serialize(input, mode)
      Sys.unsetenv("RWS_ROW_MAPS")
      bytes <- rws_serialize(input, mode)
      expect_true(has_row_map(bytes))
      expect_true(has_feature(bytes, "string_rows"))
      expect_lt(length(bytes), length(ordinary))
      expect_identical(written_bytes(input, mode), bytes)
      out <- rws_unserialize(bytes)
      expect_true(identical(out, input, attrib.as.set = FALSE))
      expect_true(same_object(out[[2]]$word, out[[3]]))
      expect_true(same_object(out[[1]]$x, out[[4]]))
      expect_identical(read_copies(bytes), 0)
    }
  }
  expect_false(has_row_map(rws_serialize(input, "fast")))
})

test_that("a large literal takes a slot between a smaller source and its selection", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_STRING_ROW_MAPS = 1)
  set.seed(762)
  d <- data.frame(a = sample.int(4096L), b = rnorm(4096L), word = sample(letters, 4096L, TRUE),
                  stringsAsFactors = FALSE)
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  input <- list(d, rep(1:2, length.out = 4194305L), rep("other", 524289L), sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_row_map(bytes))
  expect_true(has_feature(bytes, "string_rows"))
  expect_identical(rws_unserialize(bytes), input)

  # One before the first table is in the reader's history alone, behind
  # the source. Neither side counts back that far for the slot.
  input <- list(rep("other", 524289L), d, sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_feature(bytes, "string_rows"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a character slot cannot silently select another column across builds", {
  # An older writer skipped the long vector. Its slot 1 means the
  # first vector below, while an unguarded reader would take the second.
  input <- list(rep("first", 1024L), rep("second", 1024L), rep("gap", 524289L))
  plain <- rws_serialize(input, "none")
  data <- without_digest(plain)[-seq_along(file_header(plain))]
  data <- data[-length(data)]
  data[2] <- as.raw(4L)
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "string_rows")
  stored <- function(x) c(varints(length(x)), as.raw(0), x)
  blocks <- lapply(seq(1L, length(data), by = 2^18), function(i) {
    stored(data[i:min(i + 2^18 - 1L, length(data))])
  })
  prefix <- c(header, do.call(c, blocks))
  read <- function(slot) {
    marker <- as.raw(c(250, rep(255, 8), 1))
    last <- c(data[3], marker, as.raw(c(slot, 1)), varints(1024), as.raw(c(rep(255, 128), 31)))
    rws_unserialize(with_digest(c(prefix, stored(last))))
  }
  expect_error(read(1), "invalid row map source")
  expect_identical(read(128 + 2)[[4]], input[[1]])
})

test_that("a larger unrelated table with more matching names leaves a usable source", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  d <- data.frame(a = sample.int(4096L), b = rnorm(4096L))
  other <- data.frame(a = -sample.int(524289L), b = rnorm(524289L), c = rnorm(524289L))
  sub <- cbind(d[-7L, ], c = rnorm(4095L))
  input <- list(d, other, sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_row_map(bytes))
  expect_identical(rws_unserialize(bytes), input)
  # The first row of the selection is nowhere in the larger table, which
  # so needs neither its 4 MiB of fingerprints nor a lookup table of 8 MiB.
  expect_lt(sum(work_space(input, "balanced")[, "scratch"]), 4 * 2^20)
})

test_that("a column shared with a larger unrelated table leaves the source its map", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  n <- 524289L
  d <- data.frame(a = sample.int(4096L), b = rnorm(4096L))
  check <- function(...) {
    input <- list(...)
    bytes <- rws_serialize(input, "balanced")
    expect_true(has_row_map(bytes))
    expect_identical(rws_unserialize(bytes), input)
  }
  # The larger table matches three names, and its middle column alone
  # has every row of the selection. A constant costs less than a map.
  other <- data.frame(a = -sample.int(n), c = numeric(n), b = rnorm(n))
  check(d, other, cbind(d[-7L, ], c = 0))
  # A column written already is a reference, and needs no map either.
  other <- data.frame(a = -sample.int(n), b = c(d$b, rnorm(n - 4096L)), c = rnorm(n))
  sub <- cbind(d[-7L, ], c = rnorm(4095L))
  check(d, other, sub$b, sub)
})

test_that("tables without the first row of a selection leave the source its turn", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  signed <- function(n, sign) data.frame(a = sign * sample.int(n), b = sign * abs(rnorm(n)))
  d <- signed(200000L, 1)
  sub <- d[-(1:50000), ]
  row.names(sub) <- NULL
  # Two newer tables have the same names and as many of them. Each is
  # large enough for the first row to be looked for before a search.
  input <- list(d, signed(200001L, -1), signed(200002L, -1), sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_row_map(bytes))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a table too large for a lookup table can lack the first row and lose its turn", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  d <- data.frame(a = sample.int(4096L), b = sample.int(4096L))
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  # The smaller of the two newer tables is searched without a look at
  # its first row, and so is one of the two that are. The larger would
  # need 64 MiB for its lookup table, and is scanned in order instead,
  # by both columns at once: having one of them is not enough.
  other <- data.frame(a = -sample.int(8192L), b = -sample.int(8192L))
  large <- data.frame(a = -sample.int(4194305L), b = rep_len(d$b, 4194305L))
  input <- list(d, other, large, sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_row_map(bytes))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a join can change columns in both sets of keys and keep the row order", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  # The larger table is first looked through for the first row, which
  # is in neither set of keys.
  for (n in c(65536L, 131072L)) {
    d <- data.frame(year = rep(2013L, n), month = rep(1:8, n / 8L), id = sample.int(n), value = rnorm(n))
    joined <- d[seq_len(nrow(d)), ]
    joined[1, c("year", "month")] <- NA_integer_
    input <- list(d, joined)
    bytes <- rws_serialize(input, "balanced")
    expect_true(has_row_map(bytes))
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("the reader bounds an index even when its source has enough rows", {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "row_maps")
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  # 128 constant blocks of 65,536 zeros and one last integer. The
  # proposed index would take 32 MiB plus four bytes. No body follows.
  n <- 2^23 + 1
  prefix <- stored(c(as.raw(c(17, 2, 12)), varints(n)))
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  marker <- as.raw(c(12, 250, rep(255, 8), 1))
  for (mode in 1:2) {
    tail <- stored(c(raw(4), marker, as.raw(c(0, mode)), varints(n), as.raw(31)))
    bytes <- with_digest(c(header, prefix, rep(zeros, 128L), tail))
    expect_error(rws_unserialize(bytes), "invalid row map dimensions")
  }
})

test_that("a filter too large for the permutation table needs only the output index", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  n <- 4194306L
  id <- sample.int(n)
  d <- data.frame(id = id, group = id %% 7L)
  # Both source and target exceed 2^22. The lookup alone would take
  # 64 MiB and the two fingerprints together more than another 64 MiB.
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  check <- function(x, mapped) {
    input <- list(d, x)
    bytes <- rws_serialize(input, "balanced")
    expect_identical(has_row_map(bytes), mapped)
    expect_identical(rws_unserialize(bytes), input)
    expect_lt(sum(work_space(input, "balanced")[, "scratch"]), 2^20)
  }
  check(sub, TRUE)
  sub$id[1:2] <- rev(sub$id[1:2])
  check(sub, FALSE)
})

test_that("a whole column and a shorter prediction key share a callback copy", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  set.seed(762)
  # The derived history keeps at most 24 MiB of the 25 MiB column.
  n <- 25L * 131072L
  id <- sample.int(n)
  d <- data.frame(id = id + 0, group = id %% 7L)
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  trigger <- changing_when_written(runif(100L), -1)
  expect_lte(history_copies(list(d, trigger), "balanced"), n * 12 + 800)
  expected <- d$id + 0
  # The other column of the subset is written first, so that only the
  # one that the callback changes is left to pay for a map.
  input <- list(d, changing_when_written(d$id, -1), sub$group, sub)
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_row_map(bytes))
  expect_identical(d$id[100L], -1)
  out <- rws_unserialize(bytes)
  expect_identical(out[[1L]]$id, expected)
  expect_identical(out[[4L]], sub)
})

test_that("a reader copies a whole column once for its map and its prediction key", {
  skip_if(under_valgrind(), "too slow")
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  set.seed(762)
  # The derived history keeps at most 24 MiB of the 25 MiB column.
  n <- 25L * 131072L
  id <- sample.int(n)
  d <- data.frame(id = id + 0, group = id %% 7L)
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  x <- rnorm(8192L)
  set_wrapper("rws_row_budget_handover", function(value) list(1L), function(value) "unwrapped")
  trigger <- structure(1L, class = "rws_row_budget_handover")
  # The method runs before the reader has the table, so that each column
  # is copied as it is read, or after, so that all of them are at once.
  for (input in list(list(trigger, d, sub, x, 2.5 * x + 1), list(d, trigger, sub, x, 2.5 * x + 1))) {
    bytes <- rws_serialize(input, "balanced")
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, "derived"))
    expect_false(has_feature(bytes, "long_keys"))
    at <- which(vapply(input, inherits, NA, "rws_row_budget_handover"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[at]], "unwrapped")
    expect_identical(out[-at], input[-at])
    expect_identical(read_holds(bytes), 0)
    expect_identical(read_copies(bytes), n * 12 + 2 * 8192 * 8)
  }
})

test_that("a prediction key gives up the rest of a shared copy once the whole column leaves", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  # The derived history keeps 24 MiB of the 25 MiB column. At the
  # callback its key shares the copy of all of it.
  n <- 25L * 131072L
  d <- data.frame(id = seq_len(n) + 0, flag = rep(TRUE, n))
  trigger <- changing_when_written(runif(100L), -1)
  expect_identical(key_copies(list(d, trigger), "balanced"), n * 8)
  # A vector of 232 MiB leaves the column no room among 256 MiB of
  # whole columns. The derived history counts 24 MiB of each and so
  # still has both keys. An R whose interrupt flags rws cannot find
  # has the long vector's key copied once it is written, so a second
  # callback has it copied everywhere.
  again <- changing_when_written(runif(100L), -1)
  expect_identical(key_copies(list(d, trigger, numeric(232L * 131072L), again), "balanced"), 48 * 2^20)
})

test_that("a prediction key gives up the rest of a copy once the context key that shared it leaves", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  # In compact mode the 25 MiB integer column is a context key as well,
  # which is all of it, and shares the copy.
  n <- 25L * 262144L
  d <- data.frame(id = rev(seq_len(n)), flag = rep(TRUE, n))
  trigger <- changing_when_written(runif(100L), -1)
  expect_identical(key_copies(list(d, trigger), "compact"), n * 4)
  # 232 MiB of doubles push the column out of the whole columns, and
  # count 116 MiB among the context keys, where the table's two columns
  # count 50: the context key stays, and all of the copy with it. The
  # second callback has the long vector's key copied everywhere, as
  # above: 24 MiB.
  long <- numeric(232L * 131072L)
  again <- changing_when_written(runif(100L), -1)
  expect_identical(key_copies(list(d, trigger, long, again), "compact"), n * 4 + 24 * 2^20)
  # A logical vector is no key of a derived column. One of 88 MiB fits
  # in the 256 MiB of context keys, and one of 96 MiB pushes the column
  # out of them.
  expect_identical(key_copies(list(d, trigger, long, logical(22L * 1048576L), again), "compact"), n * 4 + 24 * 2^20)
  expect_identical(key_copies(list(d, trigger, long, logical(24L * 1048576L), again), "compact"), 48 * 2^20)
})

test_that("a literal larger than the entire budget leaves no earlier source", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  table <- function() data.frame(a = sample.int(4096L), b = rnorm(4096L))
  selection <- function(d) {
    sub <- d[-7L, ]
    row.names(sub) <- NULL
    sub
  }
  d <- table()
  # four bytes more than 256 MiB
  large <- integer(2^26 + 1)
  expect_false(has_row_map(rws_serialize(list(d, large, selection(d)), "balanced")))
  # A table after it is a source as usual.
  other <- table()
  input <- list(d, large, selection(d), other, selection(other))
  bytes <- rws_serialize(input, "balanced")
  expect_true(has_row_map(bytes))
  expect_identical(rws_unserialize(bytes), input)

  # A source of 1,025 integers, then 1,024 constant blocks of 65,536
  # zeros and one last integer. A reader that skipped the large vector
  # would find the source in slot 0.
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "row_maps")
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  first <- stored(c(as.raw(c(17, 3, 12)), varints(1025), writeBin(1:1025, raw()), as.raw(12), varints(2^26 + 1)))
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  marker <- as.raw(c(12, 250, rep(255, 8), 1))
  last <- stored(c(raw(4), marker, as.raw(c(0, 1)), varints(1024), as.raw(c(rep(255, 128), 0, 31))))
  expect_error(rws_unserialize(with_digest(c(header, first, rep(zeros, 1024L), last))), "invalid row map source")
})

test_that("a selection with more rows than the index holds keeps its ordinary columns", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  # The row numbers of 8,388,608 rows take 32 MiB.
  n <- 8388610L
  id <- sample.int(n)
  d <- data.frame(id = id, group = id %% 7L)
  for (dropped in 1:2) {
    sub <- d[-seq_len(dropped), ]
    row.names(sub) <- NULL
    input <- list(d, sub)
    bytes <- rws_serialize(input, "balanced")
    expect_identical(has_row_map(bytes), dropped == 2L)
    expect_identical(rws_unserialize(bytes), input)
  }
})
