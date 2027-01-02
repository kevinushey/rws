source("fixtures/values.R", local = TRUE)

has_contexts <- function(bytes) has_feature(bytes, "contexts")
has_steps <- function(bytes) has_feature(bytes, "context_steps")

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

# What compact mode makes of 'x' with and without contexts.
with_and_without_contexts <- function(x) {
  Sys.setenv(RWS_CONTEXTS = 0)
  without <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_CONTEXTS")

  list(with = rws_serialize(x, "compact"), without = without)
}

# How many vectors are coded from their values, and not their steps or
# differences. The diagnostics write in balanced mode, which tries
# contexts only when the switch asks.
coded_columns <- function(x) {
  Sys.setenv(RWS_CONTEXTS = 1)
  on.exit(Sys.unsetenv("RWS_CONTEXTS"))
  diagnostics <- .Call(rws:::r_rws_diagnostics, x)
  diagnostics[["contexts"]] - diagnostics[["context_steps"]] - diagnostics[["context_differences"]]
}

test_that("compact mode codes the columns of a table from the columns before them", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_false(has_contexts(bytes$without))
  expect_false(has_feature(bytes$with, "large_contexts")) # no more labels than a local dictionary holds
  expect_lt(length(bytes$with), 0.8 * length(bytes$without))
  expect_identical(written_bytes(x, "compact"), bytes$with)
  out <- rws_unserialize(bytes$with)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$label), Encoding(x$label))

  # the unit, the flag, the value, the result, the label and the state,
  # each after what it follows from
  for (j in seq_along(x))
    expect_identical(coded_columns(x[seq_len(j)]), max(j - 2, 0))

  for (mode in c("none", "fast", "balanced")) {
    ordinary <- rws_serialize(x, mode)
    expect_false(has_contexts(ordinary))
    Sys.setenv(RWS_CONTEXTS = 1)
    enabled <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_CONTEXTS")
    expect_identical(has_contexts(enabled), mode == "balanced")
    expect_true(same_bits(rws_unserialize(enabled), x))
  }
})

test_that("only columns of enough rows are coded", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()

  # fewer rows than a key has, and one row
  for (rows in c(1023L, 1L)) {
    short <- x[seq_len(rows), ]
    bytes <- rws_serialize(short, "compact")
    expect_false(has_contexts(bytes))
    expect_true(same_bits(rws_unserialize(bytes), short))
  }

  # a column with more distinct values than a quarter of its rows
  many <- data.frame(key = x$test, value = rep_len(seq_len(751L), 3000L) + x$test * 1000L)
  expect_identical(coded_columns(many), 0)
})

test_that("the values of a column are told apart by all of their bits", {
  scope_envvars(compression_switches)
  # Each has a neighbour that differs from it in the sign, the payload of
  # a NaN, or one half of its bits. The first has no bits set.
  other_nan <- readBin(as.raw(c(1, 0, 0, 0, 0, 0, 248, 127)), "double", 1L, endian = "little")
  doubles <- c(0, fixture_negative_zero, NA_real_, fixture_nan, other_nan, 5e-324, 1, 1 + 2^-52, 1 + 2^-20, -1)
  integers <- c(0L, NA_integer_, 1L, 65537L, 65536L, 16777216L, -1L, .Machine$integer.max, 256L, 2L)

  # Each value for three rows, and then runs of one row to seven. All but
  # a fifth of the rows follow from the column before.
  n <- 6000L
  key <- rep(c(1:10, fixture_keys(n) %% 10L + 1L), c(rep(3L, 10L), seq_len(n) %% 7L + 1L))
  drawn <- ifelse(seq_along(key) %% 5L == 0L, fixture_keys(length(key)) %% 10L + 1L, key)
  for (values in list(doubles, integers)) {
    x <- data.frame(key = key, value = values[drawn])
    expect_identical(coded_columns(x), 1)
    expect_true(same_bits(rws_unserialize(rws_serialize(x, "compact")), x))
  }
})

test_that("a column keeps its first uses when its values outgrow the small table", {
  scope_compression_test("RWS_CONTEXTS")
  set.seed(742)
  # The repeats put the 32,768th distinct value in row 49,151.
  # At the limit, look up both a value added after the switch and
  # one carried over from the small table.
  first <- sample.int(32767L)
  rows <- c(first, sample(first, 16383L, TRUE), 32768:49152, 32768L, first[1L])
  doubles <- runif(49152L)
  # A different low byte from fixture_nan, even when NaN has its bits.
  other_nan <- readBin(as.raw(c(1, 0, 0, 0, 0, 0, 248, 127)), "double", 1L, endian = "little")
  doubles[c(1:4, 32768:32771)] <- c(0, fixture_negative_zero, NA_real_, other_nan, fixture_nan, Inf, -Inf, 1.125)
  # The 32,768th distinct value of this column is in row 52,768.
  late <- c(1:32767, rep(1L, 20000L), 32768:45537)
  for (values in list(doubles, sample.int(10000000L, 49152L))) {
    # The switch is in the row of each column, not in that of the one before.
    x <- data.frame(late = late, key = rows, value = values[rows])
    bytes <- rws_serialize(x, "compact")
    expect_true(has_contexts(bytes))
    expect_true(same_bits(rws_unserialize(bytes), x))

    x$late <- NULL
    bytes <- rws_serialize(x, "compact")
    expect_true(has_contexts(bytes))
    expect_true(identical(written_bytes(x, "compact"), bytes))
    expect_true(same_bits(rws_unserialize(bytes), x))

    # One more distinct value in the same 65,537 rows exceeds the limit.
    x$key[length(rows)] <- 49153L
    x$value[length(rows)] <- -1L
    bytes <- rws_serialize(x, "compact")
    expect_false(has_contexts(bytes))
    expect_true(same_bits(rws_unserialize(bytes), x))
  }
})

test_that("a long numeric column is coded with up to three quarters as many values as rows", {
  scope_envvars(compression_switches)
  set.seed(651)
  rows <- 16384L
  stop <- sample.int(2000L, rows, TRUE)
  near <- sample.int(10L, rows, TRUE)
  spot <- sample.int(1e6L, 2000L)[stop] * 64L + near
  distinct <- length(unique(spot))
  expect_true(distinct > 0.6 * rows && distinct < 0.75 * rows)

  for (values in list(spot, stats::runif(2000L)[stop] + near / 1024)) {
    x <- data.frame(stop = stop, spot = values)
    expect_identical(coded_columns(x), 1)
    bytes <- with_and_without_contexts(x)
    expect_true(has_contexts(bytes$with))
    expect_lt(length(bytes$with), 0.95 * length(bytes$without))
    expect_true(same_bits(rws_unserialize(bytes$with), x))

    # one row fewer has the lower limit
    expect_identical(coded_columns(x[-1L, ]), 0)
  }

  # as many doubles as three quarters of the rows, and one more
  most <- rows - rows %/% 4L
  value <- stats::runif(most + 1L)
  row <- c(sample.int(most), sample.int(most, rows - most, TRUE))
  expect_identical(coded_columns(data.frame(row = row, value = value[row])), 1)
  more <- c(row, 1L) # three quarters of these rows round down to as many
  expect_identical(coded_columns(data.frame(row = more, value = value[more])), 1)
  for (last in c(rows, rows + 1L)) {
    over <- more[seq_len(last)]
    over[last] <- most + 1L
    expect_identical(coded_columns(data.frame(row = over, value = value[over])), 0)
  }

  # labels keep the lower limit; as.character() can give an ALTREP vector,
  # which has no dictionary
  x <- data.frame(stop = stop, spot = sprintf("%d", spot), stringsAsFactors = FALSE)
  expect_identical(coded_columns(x), 1) # as the numbers that they spell
  Sys.setenv(RWS_DIGITS = "0")
  expect_identical(coded_columns(x), 0)
})

test_that("the columns of a table that R wrapped are coded, whatever its attributes hold", {
  # R wraps a list of 64 elements or more, rather than copying it, to
  # change the attributes of a shared one. An attribute that can lead back
  # to the list, as an environment can, has the list written inside the
  # wrapper, without the class that makes it a table (#653).
  scope_envvars(compression_switches)
  wide <- fixture_contexts()
  coded <- coded_columns(wide)
  wide[sprintf("fill%02d", 1:60)] <- 0L
  attr(wide, "scope") <- new.env(parent = emptyenv())
  renamed <- wide
  names(renamed) <- toupper(names(wide))

  # around a list with no attributes, which is written as it is
  bare <- lapply(seq_along(wide), function(i) wide[[i]])
  framed <- bare
  names(framed) <- names(wide)
  attributes(framed) <- attributes(wide)
  skip_if_not(is_altrep(framed))
  expect_true(same_object(altrep_data1(framed), bare))

  for (view in list(renamed, framed)) {
    skip_if_not(is_altrep(view))
    expect_identical(coded_columns(view), coded)
    bytes <- with_and_without_contexts(view)
    expect_true(has_contexts(bytes$with))
    expect_lt(length(bytes$with), 0.8 * length(bytes$without))

    out <- rws_unserialize(bytes$with)
    expect_true(is.environment(attr(out, "scope")))
    attr(out, "scope") <- attr(view, "scope")
    expect_true(same_bits(out, view))
  }

  # A list in the wrapper's attributes is not its data, but a list of its
  # own. Without names it has no attributes either, and more rows make its
  # columns new payloads.
  other <- unname(as.list(fixture_contexts(4096L)))
  expect_null(attributes(other))
  attr(renamed, "scope") <- list(new.env(parent = emptyenv()), other)
  expect_identical(coded_columns(renamed), coded + coded_columns(other))
})

test_that("a coded column is a key for the columns after it, and a mask for the vectors after it", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()

  # The value follows from the coded unit, which is a key for the
  # value in a table written after it.
  pair <- list(x[c("test", "unit")], data.frame(value = x$value, other = x$value * 2))
  expect_identical(coded_columns(pair), 3)
  bytes <- rws_serialize(pair, "compact")
  expect_true(same_bits(rws_unserialize(bytes), pair))

  # A vector with the missing values of a coded flag refers to the
  # flag's mask, which the reader has from the coded column.
  k <- fixture_keys(4096L)
  missing <- k %% 4L == 1L
  visit <- k %% 9L
  flag <- replace(ifelse(k %% 13L == 0L, visit < 3L, visit >= 5L), missing, NA)
  masked <- list(data.frame(visit, flag), replace(k %% 1000L, missing, NA))
  expect_identical(coded_columns(masked[1L]), 1)
  bytes <- rws_serialize(masked, "compact")
  expect_true(has_contexts(bytes))
  expect_true(has_feature(bytes, "missing_masks"))
  expect_true(same_bits(rws_unserialize(bytes), masked))
})

test_that("the elements of a list and the variables of an environment are coded", {
  scope_envvars(compression_switches)
  x <- fixture_contexts()
  coded <- coded_columns(x)
  expect_gt(coded, 0)

  loose <- as.list(x)
  expect_identical(coded_columns(loose), coded)
  bytes <- with_and_without_contexts(loose)
  expect_true(has_contexts(bytes$with))
  expect_lt(length(bytes$with), 0.8 * length(bytes$without))
  expect_true(same_bits(rws_unserialize(bytes$with), loose))

  # An environment gives its variables in an order of its own, which can
  # leave a variable to be coded without the one it follows from.
  env <- list2env(loose, envir = new.env(parent = emptyenv()))
  bytes <- with_and_without_contexts(env)
  expect_true(has_contexts(bytes$with))
  expect_lt(length(bytes$with), length(bytes$without))
  expect_true(same_bits(as.list(rws_unserialize(bytes$with))[names(loose)], loose))

  # as in a saved workspace
  path <- tempfile(fileext = ".rws")
  on.exit(unlink(path), add = TRUE)
  rws_save(path, envir = env, compress = "compact")
  expect_true(has_contexts(readBin(path, "raw", file.size(path))))
  back <- new.env()
  rws_load(path, envir = back)
  expect_true(same_bits(mget(names(loose), envir = back), loose))
})

test_that("trials of vectors outside a table are passed over once they keep losing", {
  # The diagnostics write in balanced mode, which has to be asked.
  scope_compression_test(RWS_CONTEXTS = "1")
  set.seed(842)
  n <- 4096L
  noise <- function(n) sample.int(50L, n, TRUE)
  key <- sample.int(40L, n, TRUE)
  follows <- function(i) replace(key * i, sample.int(n, 40L), 0L)
  trials <- function(x) {
    expect_true(identical(rws_unserialize(rws_serialize(x, "compact")), x))
    stats <- .Call(rws:::r_rws_diagnostics, x)
    unname(stats[c("context_lost", "context_waited", "contexts")])
  }

  # Three losses, and then 1, 2 and 4 vectors passed over between tries.
  unrelated <- lapply(1:13, function(i) noise(n))
  expect_identical(trials(unrelated[1:3]), c(3, 0, 0))
  expect_identical(trials(unrelated[1:4]), c(3, 1, 0))
  expect_identical(trials(unrelated), c(6, 7, 0))

  # A win starts the count over. The key is the first to lose.
  won <- c(list(key), unrelated[1L], list(follows(2L)), unrelated[2:3], list(follows(3L)), unrelated[4:6])
  expect_identical(trials(won), c(7, 0, 2))

  # Vectors of another length count by themselves, also in between.
  other <- lapply(1:3, function(i) noise(n + 1L))
  expect_identical(trials(c(rbind(unrelated[1:3], other))), c(6, 0, 0))

  # A vector whose blocks leave nothing to save does not count, nor does one
  # of as many values as rows. The third loss has the next one passed over.
  cheap <- list(rep(1:2, each = n / 2), runif(n))
  expect_identical(trials(c(unrelated[1:2], cheap)), c(2, 0, 0))
  others <- list(rep(3:4, each = n / 2), runif(n))
  expect_identical(trials(c(unrelated[1:2], cheap, unrelated[3L], others)), c(3, 1, 0))

  # Every column of a data frame is tried, and none counts.
  frame <- as.data.frame(unrelated, col.names = sprintf("x%02d", 1:13))
  expect_identical(trials(frame), c(0, 0, 0))
  expect_identical(trials(list(frame, noise(n)))[1:2], c(1, 0))
})

test_that("a column that no contexts were chosen for is coded only if it can win", {
  scope_compression_test(RWS_CONTEXTS = "1")
  set.seed(842)
  n <- 200000L
  group <- sample.int(50L, n, TRUE)

  # What numbers take with no context follows from how often each comes up.
  # The group is ruled out, and so is the column unless it has a context.
  ruled_out <- function(x) .Call(rws:::r_rws_diagnostics, data.frame(group, x))[["context_ruled_out"]]
  expect_identical(ruled_out(sample.int(50L, n, TRUE)), 2)
  expect_identical(ruled_out(7L * group), 1)

  # A column that saves enough with none is still coded.
  drawn <- data.frame(group, value = runif(3000L)[sample.int(3000L, n, TRUE)])
  bytes <- with_and_without_contexts(drawn)
  expect_true(has_contexts(bytes$with))
  expect_lt(length(bytes$with), 0.9 * length(bytes$without))
  expect_true(same_bits(rws_unserialize(bytes$with), drawn))
})

# The columns of 'x' that follow the visit have the same missing values. The
# bytes of 'x' in compact mode, with and without masks, and how many blocks
# the masks have it measure.
masks_of_coded <- function(x) {
  blocks <- compact_trials(x)[["measured_blocks"]]
  bytes <- with_and_without_contexts(x)
  Sys.setenv(RWS_MISSING_MASKS = 0)
  on.exit(Sys.unsetenv("RWS_MISSING_MASKS"))

  list(
    with = bytes$with,
    uncoded = bytes$without,
    without = rws_serialize(x, "compact"),
    blocks = blocks - compact_trials(x)[["measured_blocks"]]
  )
}

test_that("a coded column is given a mask only if that takes less than its coding", {
  scope_envvars(compression_switches)
  # The scores are missing at some visits, so contexts have the gaps for
  # next to nothing. A mask then has to beat what coding takes, and not that
  # with the margin on top, which chose masks that made this larger (#826).
  set.seed(826)
  n <- 20000L
  visit <- sample.int(9L, n, TRUE)
  score <- function() replace(sample.int(300L, n, TRUE), visit <= 3L, NA)
  bytes <- masks_of_coded(data.frame(visit, a = score(), b = score(), c = score()))
  expect_identical(bytes$with, bytes$without)
  expect_lt(length(bytes$with), length(bytes$uncoded))
  # b and c were tried
  expect_identical(bytes$blocks, 2)

  # Flags take under a byte for each that is present, and no trial.
  flag <- function() replace(runif(n) < 0.1, visit <= 3L, NA)
  bytes <- masks_of_coded(data.frame(visit, a = flag(), b = flag(), c = flag()))
  expect_identical(bytes$with, bytes$without)
  expect_lt(length(bytes$with), length(bytes$uncoded))
  expect_identical(bytes$blocks, 0)

  # Nearly every time is new, and where the gaps are is not free.
  missing <- runif(n) < 0.7
  x <- data.frame(
    flag = replace(runif(n) < 0.3, missing, NA),
    time = replace(cumsum(sample.int(4L, n, TRUE)), missing, NA)
  )
  bytes <- masks_of_coded(x)
  expect_true(has_feature(bytes$with, "missing_masks"))
  expect_true(has_contexts(bytes$without))
  expect_false(has_contexts(rws_serialize(x["flag"], "compact")))
  expect_lt(length(bytes$with), 0.9 * length(bytes$without))
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("indices that prediction leaves nothing of are not coded", {
  scope_envvars(compression_switches)
  # The labels' first uses number them as the key does, so that linear
  # prediction makes their indices zeros, which take less than coding.
  set.seed(127)
  n <- 131072L
  key <- c(0:511, sample(0:511, n - 512L, TRUE))
  x <- data.frame(key = key, labels = sprintf("code%04d", key), stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_identical(bytes$with, bytes$without)
})

test_that("contexts are not chosen for indices whose blocks take next to nothing", {
  scope_envvars(compression_switches)
  set.seed(1)
  n <- 40000L
  samples <- function(rare) {
    labels <- rep("usual", n)
    labels[sample.int(n, rare)] <- "rare"
    x <- data.frame(key = sample.int(16L, n, TRUE), labels = labels, stringsAsFactors = FALSE)
    compact_trials(x)[["context_samples"]]
  }

  # A coded column has to save a byte for 64 rows, or 625 bytes. The
  # integers have a sample of their own.
  expect_identical(samples(200L), 1)
  expect_identical(samples(4000L), 2)
})

test_that("indices are measured piece by piece, as they are written", {
  scope_envvars(compression_switches)
  # First uses give the labels the same indices as the integer key.
  # Eight vectors and the column before the labels push that key to
  # the last slot for linear prediction. The first piece of the labels
  # uses it and pushes it out, leaving the second piece to be packed.
  set.seed(1)
  n <- 131072L
  key <- c(0:31, sample.int(32L, n - 32L, TRUE) - 1L)
  others <- lapply(1:9, function(i) sample.int(1000L, n, TRUE))
  table <- data.frame(other = others[[9]], labels = sprintf("lab%02d", key), stringsAsFactors = FALSE)
  x <- c(list(key), others[1:8], list(table))
  bytes <- with_and_without_contexts(x)
  blocks <- written_blocks(bytes$without)
  at <- blocks$payload[blocks$filter == "column"]
  expect_identical(bytes$without[at + 1L], as.raw(10))
  expect_true(has_contexts(bytes$with))
  expect_lt(length(bytes$with), length(bytes$without) - 40000)
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("a writer's key is the vector it was made of until a callback", {
  scope_envvars(compression_switches)
  # What a save copies with contexts, less what it copies without them.
  key_copies <- function(x) {
    Sys.setenv(RWS_CONTEXTS = 0)
    without <- history_copies(x, "compact")
    Sys.unsetenv("RWS_CONTEXTS")
    history_copies(x, "compact") - without
  }

  x <- fixture_contexts(4096L)
  whole <- as.double(x$test)
  numbers <- data.frame(test = x$test, flag = x$flag, whole)
  follows <- x[c("unit", "visit")]

  # Three keys, and none of them copied. The unit that follows from the
  # doubles is coded with their ids, which are made for it.
  expect_identical(key_copies(list(numbers)), 0)
  expect_identical(coded_columns(list(numbers["whole"], follows)), 1)
  expect_identical(key_copies(list(numbers["whole"], follows)), 4 * 4096)
  expect_identical(key_copies(list(numbers["test"], follows)), 0)

  # Doubles that a sample is taken of, and nothing is coded with, are
  # never folded.
  set.seed(729)
  unrelated <- data.frame(test = x$test, noise = rnorm(4096L))
  expect_identical(coded_columns(list(unrelated, follows)), 1)
  expect_identical(key_copies(list(unrelated, follows)), 0)

  # A vector written as a reference to an earlier one may be gone once it
  # is: see write_integers(). Its key is a copy from the start.
  again <- x$test + 0L
  alone <- length(rws_serialize(list(x$test), "compact"))
  expect_lt(length(rws_serialize(list(x$test, again), "compact")), alone + 32)
  expect_identical(key_copies(list(x$test, again)), 4 * 4096)

  # Before a callback the key of integers or of logicals is the copy that
  # the payloads have of them, and only the ids of the doubles are made:
  # once, however many callbacks follow.
  expect_identical(key_copies(list(numbers, calls_back())), 4 * 4096)
  expect_identical(key_copies(list(numbers, calls_back(), follows, calls_back())), 4 * 4096)

  # The column key of integers is a copy of all of them too, which their
  # context key shares. Logicals have no column key.
  Sys.setenv(RWS_DEDUP_PAYLOADS = 0, RWS_DERIVED = 0, RWS_ROW_MAPS = 0)
  expect_identical(key_copies(list(numbers, calls_back())), 2 * 4 * 4096)
  expect_identical(key_copies(list(numbers, calls_back(), follows, calls_back())), 2 * 4 * 4096)

  # Without payloads or other keys to share it with, each key is a copy of
  # its own.
  Sys.setenv(RWS_LINEAR = 0, RWS_RADIX = 0)
  expect_identical(key_copies(list(numbers, calls_back())), 3 * 4 * 4096)
  expect_identical(key_copies(list(numbers, calls_back(), follows, calls_back())), 5 * 4 * 4096)
  Sys.unsetenv(c("RWS_DEDUP_PAYLOADS", "RWS_DERIVED", "RWS_ROW_MAPS", "RWS_LINEAR", "RWS_RADIX"))

  # The numbers that strings of digits are written as are a key as well,
  # which the writer holds, and which shares their copy.
  digits <- sprintf("%05d", fixture_keys(4096L) * 37L)
  expect_true(has_feature(rws_serialize(digits, "compact"), "digits"))
  expect_identical(key_copies(list(digits)), 0)
  expect_identical(key_copies(list(digits, calls_back())), 0)
})

test_that("a reader holds context keys until it converts or evicts them", {
  scope_compression_test("RWS_CONTEXTS")
  x <- fixture_contexts(8192L)
  follows <- x[c("unit", "visit")]

  for (key in list(x$test, as.double(x$test))) {
    object <- list(data.frame(key), follows, x$flag, as.double(x$visit))
    bytes <- rws_serialize(object, "compact")
    expect_true(has_contexts(bytes))
    expect_identical(rws_unserialize(bytes), object)

    # Of the five vectors only a double key used for 'unit' needs ids.
    expect_identical(read_holds(bytes), 5 - is.double(key))
    expect_identical(read_copies(bytes), 4 * 8192 * is.double(key))
  }

  set.seed(742)
  more <- replicate(25L, runif(8192L), simplify = FALSE)
  bytes <- rws_serialize(c(object, more), "compact")
  expect_identical(read_holds(bytes), 24)
  expect_identical(read_copies(bytes), 4 * 8192)
})

test_that("an unwrap method cannot change a later context or payload reference", {
  scope_compression_test(c("RWS_CONTEXTS", "RWS_DEDUP_PAYLOADS"))
  x <- fixture_contexts(8192L)
  follows <- x[c("unit", "visit")]
  trigger <- structure(1L, class = "rws_edit_read_key")
  unwrap <- function(value) {
    gc()
    serialize(changing_when_written(value[[1L]]$key), NULL)
    NULL
  }
  set_wrapper("rws_edit_read_key", function(value) list(first), unwrap)

  for (key in list(x$test, as.double(x$test))) {
    first <- data.frame(key)
    bytes <- rws_serialize(list(first, trigger, follows, key[]), "compact")
    expect_true(has_contexts(bytes))
    expect_true(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]]$key[100L], as.vector(-1, typeof(key)))
    expect_identical(out[[3L]], follows)
    expect_identical(out[[4L]], key)
    expect_identical(read_holds(bytes), 0)
    # Four context keys and the three literals, including the two
    # columns read after the handover. At the handover a key of integers
    # is the copy that the payloads take of them.
    width <- if (is.double(key)) 8 else 4
    shared <- if (is.double(key)) 0 else 4
    expect_identical(read_copies(bytes), (4 * 4 + 2 * 4 + width - shared) * 8192)
  }
})

test_that("a key that R code changes during a write is still what the reader has", {
  scope_envvars(compression_switches)
  x <- fixture_contexts(4096L)
  for (key in list(x$test + 0L, as.double(x$test))) {
    # R's serialization of the vector in between changes the key, which
    # has gone out, where it is: the unit that follows from it is coded
    # with what went out.
    written <- key[]
    object <- list(data.frame(key), changing_when_written(key), x[c("unit", "visit")])
    bytes <- rws_serialize(object, "compact")
    expect_identical(key[100L], as.vector(-1, typeof(key)))
    expect_true(has_contexts(bytes))

    out <- rws_unserialize(bytes)
    expect_true(same_bits(out[[1L]]$key, written))
    expect_true(same_bits(out[[3L]], object[[3L]]))
  }
})

test_that("a vector that R code changes during a write is in every history as it was written", {
  scope_envvars(compression_switches)
  x <- fixture_contexts(8192L)
  follows <- x[c("unit", "visit")]
  for (mode in c("balanced", "compact")) {
    for (key in list(x$test + 0L, as.double(x$test))) {
      # The payloads, the derived keys and the context keys have the key,
      # and share one copy of what went out before R's serialization of
      # the vector in between changes it where it is. An equal vector,
      # twice the key and the unit that follows from it come after that.
      written <- key[]
      object <- list(data.frame(key), changing_when_written(key), written[], 2 * written, follows)
      bytes <- rws_serialize(object, mode)
      expect_identical(key[100L], as.vector(-1, typeof(key)))
      expect_true(has_feature(bytes, "payloads"))
      expect_identical(has_contexts(bytes), mode == "compact")

      out <- rws_unserialize(bytes)
      expect_true(same_bits(out[[1L]]$key, written))
      expect_true(same_bits(out[[3L]], written))
      expect_true(same_bits(out[[4L]], 2 * written))
      expect_true(same_bits(out[[5L]], follows))
    }
  }
})

test_that("a copy that histories share is there for as long as one of them has the vector", {
  scope_compression_test(c("RWS_DEDUP_PAYLOADS", "RWS_DERIVED", "RWS_CONTEXTS"))
  n <- 16384L
  x <- fixture_contexts(n)
  key <- x$test + 0L
  follows <- x[c("unit", "visit")]
  first <- list(data.frame(key), calls_back())
  for (mode in c("balanced", "compact"))
    expect_identical(history_copies(first, mode), 4 * n)

  written <- function(object, mode) {
    bytes <- rws_serialize(object, mode)
    expect_identical(rws_unserialize(bytes), object)
    bytes
  }

  # 300 raw vectors push the key out of the 256 payloads, which let go of
  # the copy. The key is still a derived key, which an equal vector
  # follows from, and a context key for the unit.
  set.seed(748)
  raws <- replicate(300L, as.raw(sample.int(256L, n, replace = TRUE) - 1L), simplify = FALSE)
  for (mode in c("balanced", "compact")) {
    bytes <- written(c(first, raws, list(calls_back(), key[])), mode)
    expect_false(has_feature(bytes, "payloads"))
    expect_true(has_feature(bytes, "derived"))
  }
  expect_true(has_contexts(written(c(first, raws, list(calls_back(), follows)), "compact")))

  # 40 vectors of integers push it out of the keys of both kinds, and an
  # equal vector still refers to the payload.
  ints <- replicate(40L, sample.int(1000000000L, n, replace = TRUE), simplify = FALSE)
  for (mode in c("balanced", "compact")) {
    bytes <- written(c(first, ints, list(calls_back(), key[])), mode)
    expect_true(has_feature(bytes, "payloads"))
    expect_false(has_feature(bytes, "derived"))
  }
  expect_false(has_contexts(written(c(first, ints, list(calls_back(), follows)), "compact")))
})

test_that("a vector written as a reference to an earlier one is a key again", {
  scope_envvars(compression_switches)
  # The 24 vectors after the key push it out of the keys, but not out of
  # the payloads that a vector can refer to. Its copy in the table is
  # written as such a reference, and is the newest key again for the
  # values that follow from it.
  set.seed(4)
  n <- 8192L
  key <- sample.int(40L, n, TRUE) - 1L
  step <- sample(0:2, n, TRUE, prob = c(0.7, 0.2, 0.1))
  others <- lapply(1:24, function(k) seq_len(2048L) + 2048L * k)
  x <- c(list(key), others, list(data.frame(key = key + 0L, value = 10L * key + step)))
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_true(has_feature(bytes$with, "payloads"))
  expect_lt(length(bytes$with), length(bytes$without) - 400)
  expect_identical(rws_unserialize(bytes$with), x)
})

# Count steps and differences with just contexts enabled on top of
# the balanced defaults. Differences use the derived keys.
coded_transforms <- function(x) {
  scope_envvars(RWS_CONTEXTS = "1")
  diagnostics <- .Call(rws:::r_rws_diagnostics, x)
  c(steps = diagnostics[["context_steps"]], differences = diagnostics[["context_differences"]])
}

test_that("compact mode codes the steps of a column, and its differences from an earlier one", {
  scope_envvars(compression_switches)
  x <- fixture_context_steps()
  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  without <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_CONTEXT_STEPS")
  bytes <- rws_serialize(x, "compact")
  expect_true(has_steps(bytes))
  expect_true(has_feature(bytes, "derived"))
  expect_false(has_steps(without))
  expect_lt(length(bytes), 0.8 * length(without))
  expect_identical(written_bytes(x, "compact"), bytes)
  expect_true(same_bits(rws_unserialize(bytes), x))

  # the start from its steps, the end from the start, the minutes from
  # the integers planned, the total, with NA, from the visits, and the
  # admissions from their steps
  expect_identical(coded_transforms(x), c(steps = 2, differences = 3))
  expect_identical(coded_transforms(x[c("start", "end")]), c(steps = 1, differences = 1))
  expect_identical(coded_transforms(x[c("planned", "minutes")]), c(steps = 0, differences = 1))
  expect_identical(coded_transforms(x[c("visits", "total")]), c(steps = 0, differences = 1))
  expect_identical(coded_transforms(x[c("visits", "admitted")]), c(steps = 1, differences = 0))

  for (mode in c("none", "fast", "balanced")) {
    ordinary <- rws_serialize(x, mode)
    expect_false(has_steps(ordinary))
    Sys.setenv(RWS_CONTEXTS = 1)
    enabled <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_CONTEXTS")
    expect_identical(has_steps(enabled), mode == "balanced")
    expect_true(same_bits(rws_unserialize(enabled), x))
  }
})

test_that("only doubles that are whole numbers of at most 2^52 are coded from steps or differences", {
  scope_envvars(compression_switches)
  # Only the start and the end can be coded from steps or differences,
  # in a table of more than one column.
  x <- fixture_context_steps()
  group <- c("a", "b", "c")[fixture_keys(nrow(x)) %% 3L + 1L]
  start <- unclass(x$start) - 1.6e9
  end <- unclass(x$end) - 1.6e9
  expect_identical(coded_transforms(data.frame(group, start)), c(steps = 1, differences = 0))
  expect_identical(coded_transforms(data.frame(group, start, end)), c(steps = 1, differences = 1))

  # The ends of that range are in it, and the step of 2^53 between them
  # is exact.
  table <- data.frame(group, start = replace(start, 1:2, c(-2^52, 2^52)), end)
  expect_identical(coded_transforms(table), c(steps = 1, differences = 1))
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))

  # A fraction, NA, -0 or a magnitude past 2^52 in the start takes it
  # out, as a column and as a key.
  for (value in list(0.5, NA_real_, fixture_negative_zero, 2^52 + 1, -2^52 - 1)) {
    broken <- replace(start, 1L, value)
    expect_identical(coded_transforms(data.frame(group, start = broken)), c(steps = 0, differences = 0))
    table <- data.frame(group, start = broken, end)
    expect_identical(coded_transforms(table)[["differences"]], 0)
    bytes <- rws_serialize(table, "compact")
    expect_true(same_bits(rws_unserialize(bytes), table))
  }
})

test_that("a key that is whole on the sample but not on every row is not taken", {
  scope_envvars(compression_switches)
  # 50,000 rows, of which the sample takes eight runs: row 3,001 is in
  # none of them.
  n <- 50000L
  k <- fixture_keys(n)
  start <- 1.6e9 + cumsum(c(0, 60, 60, 120, 300, 3600)[k %% 6L + 1L])
  end <- start + c(300, 600, 900, 1800)[k %/% 7L %% 4L + 1L] + k %% 13L
  expect_identical(coded_transforms(data.frame(start, end))[["differences"]], 1)

  near <- replace(start, 3001L, start[3001L] + 0.5)
  table <- data.frame(start = near, end)
  expect_identical(coded_transforms(table)[["differences"]], 0)
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))

  # The newer key ties with 'start' on the sample, and gives way to it.
  table <- data.frame(start, near, end)
  expect_identical(coded_transforms(table)[["differences"]], 1)
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("steps and differences are tried in full only if a sample says that they save enough", {
  scope_envvars(compression_switches)
  trials <- function(...) {
    x <- data.frame(..., stringsAsFactors = FALSE)
    compact_trials(x)[c("transform_rows", "transform_trials")]
  }
  counts <- function(rows, trials) c(transform_rows = rows, transform_trials = trials)

  n <- 50000L
  k <- fixture_keys(n)
  group <- c("a", "b", "c")[k %% 3L + 1L]
  start <- 1.6e9 + cumsum(c(0, 60, 60, 120, 300, 3600)[k %% 6L + 1L])
  end <- start + c(300, 600, 900, 1800)[k %/% 7L %% 4L + 1L] + k %% 13L

  # 2,048 rows choose among the candidates, and 16,384 decide on the best
  expect_identical(trials(group, start), counts(2048 + 16384, 1))
  expect_identical(trials(group, start, end), counts(3 * 2048 + 2 * 16384, 2))

  # The row before says as much of a value in a small range as of its
  # step. The steps only save what the contexts of each value take, which
  # is less than a byte for 96 rows of the narrow range.
  walk <- function(range) cumsum(c(0L, 0L, 0L, 1L, 1L, 5L)[k %/% 3L %% 6L + 1L]) %% range
  expect_identical(trials(group, x = walk(16L)), counts(2048 + 16384, 0))
  expect_identical(trials(group, x = walk(1024L)), counts(2048 + 16384, 1))

  # On fewer rows random steps already take far more than the values,
  # and blocks of fewer bytes than that leave nothing to save.
  expect_identical(trials(group, x = k %% 1000L), counts(2048, 0))
  expect_identical(trials(group, x = rep(1:5, each = n / 5)), counts(0, 0))

  # A column of no more rows than choose among the candidates is tried
  # for any saving, and one of a row more only for a byte for 96 rows.
  x <- cumsum((k %/% 3L) %% 4L) %% 12L
  short <- function(n) trials(group = group[seq_len(n)], x = x[seq_len(n)])
  expect_identical(short(2048L), counts(2048, 1))
  expect_identical(short(2049L), counts(2048 + 2049, 0))
})

test_that("a difference is tried for any saving where the values are not coded", {
  # With no context the actual time less the planned one takes within 1%
  # of what the actual time does. It is the delay, and takes next to
  # nothing with that as its context.
  scope_envvars(compression_switches)
  set.seed(44)
  n <- 65536L
  flight <- sample.int(300L, n, TRUE)
  slot <- sample.int(1200L, 300L)[flight] + 100L
  delay <- sample(-18L:18L, n, TRUE)
  clock <- function(x) x %/% 60L * 100L + x %% 60L
  x <- data.frame(planned = clock(slot), delay = as.double(delay), actual = clock(slot + delay))
  expect_identical(compact_trials(x)[["transform_trials"]], 1)

  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  without <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_CONTEXT_STEPS")
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), 0.8 * length(without))
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("a column is coded from its steps though a sample sees few of them", {
  # The neighbours of each of 5,000 nodes, ten in order for each. Most
  # sizes of a step are rare, so the sample puts the steps far under what
  # they take. That is no reason to pass them over: they still save 7%.
  scope_envvars(compression_switches)
  n <- 50000L
  from <- (seq_len(n) - 1L) %/% 10L
  to <- fixture_keys(n) %% 10000L
  x <- data.frame(from, to = to[order(from, to)])
  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  without <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_CONTEXT_STEPS")
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), 0.95 * length(without))
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("a double column takes its differences from an integer key with negatives and NA as -2^31", {
  scope_envvars(compression_switches)
  k <- fixture_keys(3000L)
  group <- c("a", "b", "c")[k %% 3L + 1L]
  key <- replace(k %% 2000L - 1000L, k %% 97L == 0L, NA)
  value <- ifelse(is.na(key), -2^31, key) + c(0, 0, 1, 2)[k %/% 5L %% 4L + 1L]
  table <- data.frame(group, key, value)
  expect_identical(coded_transforms(table), c(steps = 0, differences = 1))
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("differences are taken only where derived columns are", {
  # Row maps keep the derived history without them, so that its keys
  # are there to take.
  scope_envvars(compression_switches, RWS_DERIVED = "0")
  x <- fixture_context_steps()
  expect_identical(coded_transforms(x)[["differences"]], 0)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_steps(bytes))
  expect_false(has_feature(bytes, "derived"))
  expect_true(same_bits(rws_unserialize(bytes), x))
})

test_that("a coded column of doubles takes no fewer bytes than the reader allows for its length", {
  # Steps of 1 but for 58 of 2^21 rows code into 128 to 255 bytes, few
  # enough for integers and too few for doubles: a reader takes no
  # vector of more than 65,536 times the bytes of its stream.
  scope_envvars(compression_switches, RWS_DELTA = "0", RWS_PREDICT = "0")
  steps <- rep(1, 2^21)
  steps[round(seq(3000, 2^21 - 3000, length.out = 58))] <- 2
  x <- cumsum(steps)
  table <- data.frame(a = x, b = x)
  bytes <- rws_serialize(table, "compact")
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("a column is not coded into blocks of fewer bytes than the reader allows for its length", {
  # The steps code into more than the 256 bytes that 2^21 doubles take,
  # and their blocks into fewer: the coder writes zeros for the long run
  # of steps of 1 after the last of 2 or 3, and zstd takes them out.
  scope_envvars(compression_switches, RWS_DELTA = "0", RWS_PREDICT = "0")
  steps <- rep(1, 2^21)
  steps[round(seq(40, 8000, length.out = 200))] <- rep(c(2, 3, 2, 2, 3), length.out = 200)
  x <- cumsum(steps)
  table <- data.frame(a = x, b = x)
  bytes <- rws_serialize(table, "compact")
  expect_false(has_contexts(bytes))
  expect_true(same_bits(rws_unserialize(bytes), table))
})

test_that("a column is not coded with more contexts than a reader allows for its coded bytes", {
  # Every row has an id of its own but those of ten ids of 64 rows each,
  # scattered over the column, which alone have the flag set. The ids
  # predict the flag, and the flag codes from them into 27 bytes, but the
  # other rows make a context each, over 15,000, and a reader allows 256
  # for each coded byte.
  scope_envvars(compression_switches)
  set.seed(557)
  n <- 16384L
  id <- sample.int(1e8, n)
  hits <- matrix(sample.int(n, 640L), ncol = 10L)
  id[hits] <- id[hits[1L, ]][col(hits)]
  flag <- integer(n)
  flag[hits] <- 1L
  table <- data.frame(id = id, flag = flag)
  bytes <- rws_serialize(table, "compact")
  expect_false(has_contexts(bytes))
  expect_identical(rws_unserialize(bytes), table)
})

test_that("a column can be coded from its differences from a column written through a row map", {
  scope_envvars(compression_switches)
  tables <- fixture_mapped_steps()
  bytes <- rws_serialize(tables, "compact")
  expect_true(has_steps(bytes))
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(same_bits(rws_unserialize(bytes), tables))

  Sys.setenv(RWS_CONTEXT_STEPS = 0)
  expect_false(has_feature(rws_serialize(tables, "compact"), "mapped_keys"))
})

has_large_contexts <- function(bytes) has_feature(bytes, "large_contexts")

test_that("a column of more labels than a local dictionary holds is coded from the columns before it", {
  scope_envvars(compression_switches)
  x <- fixture_large_contexts()
  expect_gt(length(unique(x$id)), 4096L)
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_true(has_large_contexts(bytes$with))
  expect_false(has_large_contexts(bytes$without))
  expect_lt(length(bytes$with), 0.7 * length(bytes$without))
  expect_identical(written_bytes(x, "compact"), bytes$with)
  out <- rws_unserialize(bytes$with)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$id), Encoding(x$id))

  for (mode in c("none", "fast", "balanced")) {
    expect_false(has_large_contexts(rws_serialize(x, mode)))
    Sys.setenv(RWS_CONTEXTS = 1)
    enabled <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_CONTEXTS")
    expect_identical(has_large_contexts(enabled), mode == "balanced")
    expect_true(same_bits(rws_unserialize(enabled), x))
  }

  # Labels more than a quarter of the rows are not coded, and the column
  # is written as with no contexts.
  fewer <- fixture_large_contexts(16000L)
  expect_gt(length(unique(fewer$id)), 4000L)
  bytes <- with_and_without_contexts(fewer)
  expect_identical(bytes$with, bytes$without)

  # The same vectors are coded outside a data frame.
  bytes <- with_and_without_contexts(as.list(x))
  expect_true(has_large_contexts(bytes$with))
  expect_lt(length(bytes$with), 0.7 * length(bytes$without))
  out <- rws_unserialize(bytes$with)
  expect_true(same_bits(out, as.list(x)))
  expect_identical(Encoding(out$id), Encoding(x$id))
})

test_that("a column of many labels that chunks write in fewer bytes is left to them", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  # Players in runs of their seasons, as in a table of batting lines.
  # The labels' first uses number them in order, so that their indices
  # take far less as blocks than coded, and chunks write them so. Coded,
  # they still beat the strings written one by one, which is what the
  # column is written as without chunks.
  lengths <- 1L + fixture_keys(6000L) %% 10L
  x <- data.frame(
    season = sequence(lengths),
    player = rep(sprintf("player-%05d", seq_along(lengths)), lengths),
    stringsAsFactors = FALSE
  )
  bytes <- rws_serialize(x, "compact")
  expect_false(has_large_contexts(bytes))
  expect_true(has_feature(bytes, "dictionaries") && has_feature(bytes, "chunks")) # chunked dictionaries
  expect_identical(rws_unserialize(bytes), x)

  # Every layout writes a label once, so a long one among the rows that the
  # trial of chunks compresses says nothing about them.
  long <- x
  long$player[x$player == x$player[0.6 * nrow(x)]] <- strrep("a", 300000)
  bytes <- rws_serialize(long, "compact")
  expect_false(has_large_contexts(bytes))
  expect_true(has_feature(bytes, "chunks"))
  expect_identical(rws_unserialize(bytes), long)

  # The same goes for one in a later region, where the other labels come
  # back as references.
  lengths <- 6L + fixture_keys(5958L) %% 11L
  player <- rep(sprintf("player-%05d", seq_along(lengths)), lengths)[1:65536]
  twice <- data.frame(season = rep(sequence(lengths)[1:65536], 2), player = rep(player, 2), stringsAsFactors = FALSE)
  twice$player[105536 + 0:5] <- strrep("a", 2^20)
  bytes <- rws_serialize(twice, "compact")
  expect_false(has_large_contexts(bytes))
  expect_true(has_feature(bytes, "chunks"))
  expect_identical(rws_unserialize(bytes), twice)

  # And for strings used once, which follow the indices of their region, and
  # which an earlier vector has so that they are references too.
  set.seed(827)
  once <- which(fixture_keys(nrow(x)) %% 20L == 0L)
  others <- sprintf("only-%06d", sample(seq_along(once)))
  mixed <- x
  moved <- which(runif(nrow(x)) < 0.01)
  mixed$player[moved] <- sample(x$player, length(moved))
  mixed$player[once] <- others
  mixed <- list(sample(others), mixed)
  bytes <- rws_serialize(mixed, "compact")
  expect_false(has_large_contexts(bytes))
  expect_true(has_feature(bytes, "chunks"))
  expect_identical(rws_unserialize(bytes), mixed)

  # Each of them would be coded if there were no chunks to compare with.
  scope_envvars(RWS_LARGE_DICTIONARIES = "0")
  for (value in list(long, twice, mixed))
    expect_true(has_large_contexts(rws_serialize(value, "compact")))
  bytes <- with_and_without_contexts(x)
  expect_true(has_large_contexts(bytes$with))
  expect_lt(length(bytes$with), 0.7 * length(bytes$without))
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("indices that blocks would take nothing for are weighed against chunks", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  # Labels that the key numbers as their first uses do, so that indices as
  # blocks take next to nothing and the coded ones do not beat them. More
  # labels than a region of chunks holds make chunks write the rest as
  # strings, and save little. Chunks were kept while they saved anything,
  # at twice the bytes of the table coded.
  set.seed(485)
  key <- c(0:17219, sample(0:17219, 72000L - 17220L, TRUE))
  x <- data.frame(key = key, labels = sprintf("code%05d", key), stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_true(has_large_contexts(bytes$with))
  expect_true(has_feature(bytes$without, "chunks")) # chunks
  expect_lt(length(bytes$with), 0.6 * length(bytes$without))
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("a column of earlier strings in small steps is left to the steps", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  # Labels that walk through 6,000 strings written before them, nearly
  # always one at a time. Written as steps from one reference to the next,
  # the column takes less than its labels alone do in a dictionary, which
  # coding its indices would add. Measured with every reference written
  # in full, coding them won and wrote 2.75 times the bytes.
  earlier <- sprintf("name-%05d", 0:29999)
  walk <- cumsum(1L + (fixture_keys(24000L) %% 10L == 0L)) %% 6000L
  x <- list(earlier, data.frame(block = walk %/% 2L, label = earlier[walk + 1L], stringsAsFactors = FALSE))
  bytes <- with_and_without_contexts(x)
  expect_true(has_feature(bytes$without, "string_deltas")) # string deltas
  expect_identical(bytes$with, bytes$without)
})

test_that("a column that repeats itself further apart than a block is weighed with the blocks before it", {
  scope_envvars(compression_switches)
  # 38,100 labels in a sequence of 100,000 rows, four times over. Compact
  # mode matches each block of the strings against the blocks before it,
  # so that the sequence takes little after its first time. Weighed block
  # by block, the coded indices won, and wrote 51% more bytes.
  ids <- rep(1L + fixture_keys(100000L) %% 50000L, 4L)
  x <- data.frame(key = (ids - 1L) %/% 64L, label = sprintf("label-%06d", ids), stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_identical(bytes$with, bytes$without)
})

test_that("a column whose strings an earlier vector has in the same order keeps them", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  scope_envvars(RWS_LARGE_DICTIONARIES = "0")
  # The strings match the earlier vector's in the writer's text prefix.
  # Coded, the list took 12% more. That vector is an attribute, where it is
  # not coded: an element of the list would be, and leave no text to match.
  ids <- 1L + fixture_keys(50000L) %% 5000L
  labels <- sprintf("label-%05d", ids)
  x <- data.frame(key = (ids - 1L) %/% 16L, label = labels, stringsAsFactors = FALSE)
  alone <- with_and_without_contexts(x)
  expect_true(has_large_contexts(alone$with))

  y <- list(structure(1L, labels = paste0(labels, "")), x)
  bytes <- with_and_without_contexts(y)
  expect_false(has_large_contexts(bytes$with))
  expect_identical(bytes$with, bytes$without)
  expect_identical(rws_unserialize(bytes$with), y)
})

test_that("a coded dictionary can have more labels than a region of chunks", {
  scope_envvars(compression_switches)
  # More labels than RWS_CHUNK_LABELS, which take the dictionary's table
  # past its first size, then a column of seven labels that takes a local
  # dictionary from the table again.
  group <- fixture_keys(72000L) %% 17500L
  x <- data.frame(
    group = group,
    id = sprintf("id-%05d", group),
    kind = sprintf("k%d", group %% 7L),
    stringsAsFactors = FALSE
  )
  x$id[group == 5L] <- NA
  x$id[group == 9L] <- iconv("caf\u00e9", "UTF-8", "latin1")
  expect_gt(length(unique(x$id)), 16384L)

  bytes <- rws_serialize(x, "compact")
  expect_true(has_large_contexts(bytes))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, x))
  expect_identical(Encoding(out$id), Encoding(x$id))
})

# The bytes of 'symbols' coded as a writer codes them, with 'levels'
# contexts that are each the row before, or with a list of them, each
# NULL for the row before or the ids of a key.
context_bytes <- function(symbols, distinct, model = 1L, levels = 1L) {
  .Call(rws:::r_rws_context_bytes, as.integer(symbols), distinct, model, levels)
}

test_that("the numbers of a coded vector are its values in order of first use", {
  expect_error(context_bytes(c(0, 2, 1), 3L), "order of first use")
  expect_error(context_bytes(c(0, 1, 2), 2L), "order of first use")
  expect_error(context_bytes(c(1, 0), 2L), "order of first use")

  # Besides the eight bytes the coder ends with, 1,024 rows of one value
  # cost a byte, and of two that the row before gives, a few.
  expect_length(context_bytes(integer(1024L), 1L), 9L)
  expect_lt(length(context_bytes(rep(0:1, 512L), 2L)), 24L)
})

test_that("the levels of a coded vector are the row before or keys as long as it", {
  symbols <- rep(0:1, 512L)
  key <- rep(0:3, 256L)
  expect_identical(context_bytes(symbols, 2L, levels = list(NULL)), context_bytes(symbols, 2L))
  expect_false(identical(context_bytes(symbols, 2L, levels = list(key)), context_bytes(symbols, 2L)))

  invalid_key <- "a key of 'levels' must be an integer vector as long as 'symbols'"
  expect_error(context_bytes(symbols, 2L, levels = list(as.double(key))), invalid_key)
  expect_error(context_bytes(symbols, 2L, levels = list(key[-1])), invalid_key)
  expect_error(context_bytes(symbols, 2L, levels = list(key, NULL, key, NULL)), "invalid 'distinct', 'model' or 'levels'")
})

test_that("a sample's bits are counted as those of a column are", {
  # The sample's counts are numbered by row in tables of its own. Contexts
  # are chosen by comparing the sums, so not even a rounding may differ.
  counted <- function(symbols, distinct, model, levels, limit = Inf) {
    .Call(rws:::r_rws_context_bits, as.integer(symbols), distinct, model, levels, limit)
  }
  set.seed(1)
  n <- 16384L
  few <- sample.int(12L, n, TRUE)
  many <- sample.int(3000L, n, TRUE)
  # pairs of few numbers have a place each, and those of more are hashed
  columns <- list(few %/% 2L + sample.int(3L, n, TRUE), many %/% 3L + few, seq_len(n), rep(1L, n))
  levels <- list(
    list(), list(NULL), list(few), list(many), list(NULL, few), list(few, NULL),
    list(many, few), list(few, many, NULL), list(NULL, many, few), list(many, NULL, seq_len(n) * 7L)
  )
  for (column in columns) {
    for (rows in list(seq_len(n), 1:3000)) {
      values <- column[rows]
      symbols <- match(values, unique(values)) - 1L
      distinct <- length(unique(values))
      for (keys in levels) {
        keys <- lapply(keys, function(key) key[rows])
        for (model in c(0:2, 4:6)) {
          bits <- counted(symbols, distinct, model, keys)
          expect_true(is.finite(bits[1L]))
          expect_identical(bits, rep(bits[1L], 3L))

          # what is counted is what the column is coded to, but for the
          # eight bytes at the end and what the coder's divisions round off
          coded <- 8 * length(context_bytes(symbols, distinct, model, keys))
          expect_lt(abs(coded - 64 - bits[1L]), 16)

          # a limit is what may be reached and not passed
          expect_identical(counted(symbols, distinct, model, keys, bits[1L]), bits)
          if (bits[1L] > 0) {
            for (limit in bits[1L] * c(0.5, 1 - 1e-9))
              expect_identical(counted(symbols, distinct, model, keys, limit), rep(Inf, 3L))
          }
        }
      }
    }
  }
})

# A stream of one vector of the kind 'tag' says, or of a list of the
# items in 'before' and then it, in blocks that are stored as they are.
# The vector is coded from 'symbols' with the row before as each of
# 'levels' contexts. Its distinct values are 'payload', which for a
# dictionary are its strings. What is given in place of what the coder
# gives goes into the stream as it is. 'transform' goes into the model
# byte, with 'key' after the contexts if it is not NULL, as a number or
# as the bytes of one; 'derived' sets bit 25.
context_stream <- function(symbols, values, levels = 1L, model = 1L, tag = 12L, features = "contexts",
                           rows = varints(length(symbols)), distinct = varints(length(values)),
                           picks = rep(0L, levels), coded = NULL, size = NULL, before = list(),
                           payload = writeBin(as.integer(values), raw(), endian = "little"), transform = 0L,
                           key = NULL, derived = FALSE, steps = FALSE) {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, features)
  if (steps)
    header <- set_features(header, "context_steps")
  if (derived)
    header <- set_features(header, "derived")
  if (tag == 29L)
    header <- set_features(header, "dictionaries")
  if (is.null(coded))
    coded <- context_bytes(symbols, length(values), model, levels)
  if (is.null(size))
    size <- varints(length(coded))

  marker <- as.raw(c(244, rep(255, 8), 1))
  byte <- as.raw(model + 8L * transform)
  key <- if (is.raw(key)) key else varints(key)
  item <- c(as.raw(tag), marker, rows, distinct, byte, as.raw(length(picks)), varints(picks), key, size, payload, coded)
  data <- item
  if (length(before))
    data <- c(as.raw(17), varints(length(before) + 1L), unlist(before), item)
  data <- c(data, as.raw(31))

  block <- 2^18
  starts <- seq(1, length(data), by = block)
  blocks <- lapply(starts, function(at) {
    part <- data[at:min(at + block - 1, length(data))]
    c(varints(length(part)), as.raw(0), part)
  })
  with_digest(c(header, unlist(blocks)))
}

# An integer vector as an item, written as it is.
plain_item <- function(x) {
  c(as.raw(12), varints(length(x)), writeBin(as.integer(x), raw(), endian = "little"))
}

read_context_stream <- function(...) {
  rws_unserialize(context_stream(...))
}

# The strings of a dictionary, each its length and native encoding, then
# its bytes.
dictionary_strings <- function(strings) {
  bytes <- lapply(strings, charToRaw)
  unlist(Map(c, lapply(lengths(bytes), function(n) varints((4 * n + 1) * 2)), bytes))
}

test_that("a reader decodes a coded vector as its stream says", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels) * 10L - 7L
  expected <- values[symbols + 1L]

  for (levels in 0:3) {
    for (model in c(0L, 1L, 2L, 4L, 5L, 6L))
      expect_identical(rws_unserialize(context_stream(symbols, values, levels, model)), expected)
  }

  # A key whose values part the rows as the row before does: the number
  # before each row, one up, and nothing before the first. The newest key
  # is of other rows, so the vector names the one before it.
  key <- c(0L, symbols[-length(symbols)] + 1L)
  stream <- context_stream(symbols, values, picks = 2L, before = list(plain_item(key), plain_item(1:2048)))
  expect_identical(rws_unserialize(stream), list(key, 1:2048, expected))

  # Only the first batch or only the last one uses the last value.
  for (at in c(2L, 1025L)) {
    symbols <- replace(integer(1025), at, 1L)
    expect_identical(read_context_stream(symbols, c(5L, 9L)), 5L + 4L * symbols)
  }
})

# Every number once, and then 60,000 rows of which a third have one number,
# which first comes up neither among the first of them nor the last.
frequent_symbols <- function(distinct) {
  draws <- fixture_keys(60000L)
  labels <- draws %/% 3L %% distinct
  labels[draws %% 3L == 0L] <- labels[[max(12L, distinct %/% 2L)]]
  labels <- c(seq_len(distinct) - 1L, labels)
  match(labels, unique(labels)) - 1L
}

test_that("the counts of any number of values are coded as they always were", {
  # With no context, both sides sum counts in a tree with 16 entries to a
  # node. A mistake that both make alike would still read back, so the
  # hashes are those of the tree that wrote the first files with contexts.
  digests <- c(
    "15" = "394fd96e9322c4a7b68b9ee11131aa3b",
    "16" = "77370c42d8217414118d9ea055651387",
    "17" = "10d90cd42c03e521a7f635312a02d21d",
    "256" = "8f4276835e2b44527b37db6954dbdfc4",
    "257" = "44d801456c236ba1ee71da07b6a8442d",
    "4096" = "764a861d555dee8b6b073de489d74510",
    "4097" = "9682d73647ccd1f6288e359222d341dd",
    "20000" = "5d59857d06d6fdbe856722634d8967b8"
  )
  path <- tempfile()
  on.exit(unlink(path))
  for (distinct in as.integer(names(digests))) {
    symbols <- frequent_symbols(distinct)
    for (model in c(0L, 2L)) {
      stream <- context_stream(symbols, seq_len(distinct), levels = 0L, model = model)
      expect_true(identical(rws_unserialize(stream), symbols + 1L))
    }
    writeBin(context_bytes(symbols, distinct, 2L, 0L), path)
    expect_identical(tools::md5sum(path)[[1L]], digests[[as.character(distinct)]])
  }
})

test_that("the counts of a context of any number of values are coded as they always were", {
  # The rows after the frequent number share a context, which comes to have
  # most of the numbers. The hashes are those of the binary trees that
  # contexts had before nodes.
  digests <- c(
    "17" = "230adf4280a1247c3a2c19939431595b",
    "32" = "42841f5226ac3160f49ead2d754dbb00",
    "33" = "c06770cced28a69c63748e1d9af0bf86",
    "256" = "99cf297ab0fe333d4b89bb4f410bc014",
    "257" = "87db90c7df2625ea3bb57b54a520503b",
    "512" = "094c84e5928871029620e0b39e1dcb7c",
    "513" = "27cc47fce59f90cab0f9ba990e3ea7db",
    "4096" = "11453b7c85bbdae7cf6cce54516b88b7",
    "4097" = "4e3559c1991dcbc311a987843f1b46dd",
    "20000" = "65a3198eb5f209c75c1f1e0fe4f6eda6"
  )
  path <- tempfile()
  on.exit(unlink(path))
  for (distinct in as.integer(names(digests))) {
    symbols <- frequent_symbols(distinct)
    for (model in c(0L, 5L)) {
      stream <- context_stream(symbols, seq_len(distinct), levels = 1L, model = model)
      expect_true(identical(rws_unserialize(stream), symbols + 1L))
    }
    writeBin(context_bytes(symbols, distinct, 2L, 1L), path)
    expect_identical(tools::md5sum(path)[[1L]], digests[[as.character(distinct)]])
  }
})

test_that("a reader keeps the newest 24 vectors as keys", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  expected <- values[symbols + 1L]

  # Of 25 vectors, the second parts the rows as the row before does, and
  # each of the others has a value of its own in every row. The second is
  # then the oldest key, the 24th.
  key <- c(0L, symbols[-length(symbols)] + 1L)
  others <- lapply(1:24, function(k) seq_len(1500L) + 1500L * k)
  vectors <- c(others[1], list(key), others[-1])
  before <- lapply(vectors, plain_item)
  expect_identical(read_context_stream(symbols, values, picks = 24L, before = before), c(vectors, list(expected)))
  expect_error(read_context_stream(symbols, values, picks = 25L, before = before), "invalid context key")
})

# Numbers below five that follow no simple pattern, and a key that parts
# their rows as the row before does: the number before each row, one up,
# and nothing before the first.
long_numbers <- function(n) {
  k <- seq_len(n) %% 1009L
  (k * k) %% 5L
}

key_of_row_before <- function(symbols) {
  c(0L, symbols[-length(symbols)] + 1L)
}

test_that("a reader keeps longer vectors as keys among the shorter ones", {
  skip_if(under_valgrind(), "too slow")
  n <- 524289L
  labels <- long_numbers(n)
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  expected <- values[symbols + 1L]
  key <- key_of_row_before(symbols)
  coded <- context_bytes(symbols, length(values))
  read <- function(pick, before) {
    read_context_stream(symbols, values, picks = pick, coded = coded, before = lapply(before, plain_item))
  }

  expect_identical(read(1L, list(key)), list(key, expected))
  for (pick in c(2L, 25L, 49L))
    expect_error(read(pick, list(key)), "invalid context key")

  # 23 shorter vectors after it leave it the oldest key, and one more
  # pushes it out.
  short <- lapply(1:24, function(k) seq_len(1500L) + 1500L * k)
  before <- c(list(key), short[-1L])
  expect_identical(read(24L, before), c(before, list(expected)))
  for (pick in c(1L, 25L))
    expect_error(read(pick, before), "invalid context key")
  for (pick in 24:26)
    expect_error(read(pick, c(list(key), short)), "invalid context key")

  # The column then takes the place of the key. Each of the 24 is a
  # vector that the reader holds, and none a copy.
  bytes <- context_stream(symbols, values, picks = 24L, coded = coded, before = lapply(before, plain_item))
  expect_identical(read_holds(bytes), 24)
  expect_identical(read_copies(bytes), 0)

  # A vector of as many rows after it, and one of a row less. The one of
  # as many rows is not what the column was coded with.
  others <- list(seq_len(n), seq_len(n - 1L))
  expect_identical(read(3L, c(list(key), others)), c(list(key), others, list(expected)))
  expect_error(read(2L, c(list(key), others)), "invalid coded column")
  for (pick in c(1L, 4L))
    expect_error(read(pick, c(list(key), others)), "invalid context key")
})

test_that("a vector of more than 2,097,152 rows is a key like any other", {
  skip_if(under_valgrind(), "too slow")
  n <- 2097153L
  labels <- long_numbers(n)
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  expected <- values[symbols + 1L]
  key <- key_of_row_before(symbols)
  coded <- context_bytes(symbols, length(values))
  before <- list(plain_item(key))
  expect_identical(read_context_stream(symbols, values, picks = 1L, coded = coded, before = before), list(key, expected))
  expect_error(read_context_stream(symbols, values, picks = 25L, coded = coded, before = before), "invalid context key")

  # Between a shorter key and the column coded with it, it takes a number.
  short <- long_numbers(1500L)
  symbols <- match(short, unique(short)) - 1L
  values <- unique(short)
  before <- list(plain_item(key_of_row_before(symbols)), plain_item(seq_len(n)))
  out <- read_context_stream(symbols, values, picks = 2L, before = before)
  expect_identical(out[[3L]], values[symbols + 1L])
  expect_error(read_context_stream(symbols, values, picks = 1L, before = before), "invalid context key")
})

# A table of 'columns' columns: a column of 64 values, columns that have
# nothing to do with it, and one that is mostly what the first gives.
fixture_distant_context <- function(n, columns) {
  set.seed(769)
  a <- sample.int(64L, n, replace = TRUE)
  y <- ifelse(sample.int(10L, n, replace = TRUE) == 1L, sample.int(8L, n, replace = TRUE), a %% 8L)
  between <- lapply(seq_len(columns - 2L), function(k) sample.int(64L, n, replace = TRUE))
  x <- c(list(a = a), between, list(y = y))
  names(x) <- c("a", paste0("x", seq_len(columns - 2L)), "y")
  as.data.frame(x)
}

# How many columns are coded.
coded_columns <- function(x) {
  Sys.setenv(RWS_CONTEXTS = 1)
  on.exit(Sys.unsetenv("RWS_CONTEXTS"))
  .Call(rws:::r_rws_diagnostics, x)[["contexts"]]
}

test_that("short columns try the best three remaining keys at each level", {
  scope_compression_test("RWS_CONTEXTS")
  for (n in c(32767L, 32768L)) {
    # Only 'a' predicts 'y' over the column. Make it rank third, fourth
    # or sixth by copying 'y' into other keys on just the eight runs of
    # the 2,048-row screen. Only starting with 'a' gets 'y' under one
    # bit a row, even when it joins the trial at the second level.
    screen <- as.vector(outer(1:256, ((n - 256L) * 0:7) %/% 7L, "+"))
    for (rank in c(3L, 4L, 6L)) {
      x <- fixture_distant_context(n, 7L)
      for (j in 2:rank)
        x[[j]][screen] <- x$y[screen]

      bytes <- rws_serialize(x, "compact")
      size <- length(bytes) - length(rws_serialize(x[-7L], "compact"))
      expect_identical(size < n / 8, rank <= 3L || n >= 32768L)
      expect_identical(rws_unserialize(bytes), x)
    }

    # With 'a' chosen, the fourth key can supply the last bit per row.
    x <- fixture_distant_context(n, 7L)
    x$x1 <- x$x1 %% 2L
    x$y <- 2L * x$a + x$x1
    for (j in 3:4)
      x[[j]][screen] <- x$y[screen]
    bytes <- rws_serialize(x, "compact")
    expect_lt(length(bytes) - length(rws_serialize(x[-7L], "compact")), n / 16)
    expect_identical(rws_unserialize(bytes), x)
  }
})

test_that("a table of more than 524,288 rows keeps 24 of its columns as keys", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)

  # The first column is the oldest of 24 keys when the last, which follows
  # from it, is written. The last takes 3 bits a row by itself, and under
  # one from the first.
  n <- 524289L
  x <- fixture_distant_context(n, 25L)
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes) - length(rws_serialize(x[-25L], "compact")), n / 8)
  expect_gt(length(rws_serialize(x[c(1L, 25L)], "compact")) - length(rws_serialize(x[1L], "compact")), n / 16)
  expect_identical(rws_unserialize(bytes), x)
  expect_identical(coded_columns(x), 1)
})

test_that("a table of more than 2,097,152 rows is coded from the columns before", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)
  n <- 2097153L
  x <- fixture_distant_context(n, 3L)
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_false(has_contexts(bytes$without))
  # Without contexts a lookup of the first column predicts the last, whose
  # key keeps all its rows (#770), for nearly two bits a row.
  expect_lt(length(bytes$with) - length(rws_serialize(x[-3L], "compact")), n / 8)
  expect_gt(length(bytes$without) - length(rws_serialize(x[-3L], "compact")), n / 5)
  expect_identical(rws_unserialize(bytes$with), x)
  expect_identical(coded_columns(x), 1)

  # balanced mode codes no column
  expect_false(has_contexts(rws_serialize(x, "balanced")))

  # The indices of a dictionary are a key of that length as well.
  x <- data.frame(s = sprintf("label %02d", x$a), y = x$y, stringsAsFactors = FALSE)
  bytes <- with_and_without_contexts(x)
  expect_lt(length(bytes$with), length(bytes$without) - n / 8)
  expect_identical(rws_unserialize(bytes$with), x)
})

test_that("the history keeps 24 keys, however long they are", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)

  # A shorter vector between the key and the column takes a number. A
  # sequence that R keeps as its ends would be no key.
  table <- fixture_distant_context(524289L, 3L)
  x <- list(table$a, rev(seq_len(2048L)), table[-1L])
  bytes <- with_and_without_contexts(x)
  expect_true(has_contexts(bytes$with))
  expect_lt(length(bytes$with), length(bytes$without) - 524289L / 8)
  expect_identical(rws_unserialize(bytes$with), x)
  expect_identical(coded_columns(x), 1)

  # With the column before the one that follows from the key, the longer
  # vectors between are the 23 after it, and then the 24.
  between <- function(count) lapply(seq_len(count), function(k) rep(k, 2097153L))
  x <- c(list(table$a), between(22L), list(table[-1L]))
  expect_identical(coded_columns(x), 1)
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)

  x <- c(list(table$a), between(23L), list(table[-1L]))
  expect_identical(coded_columns(x), 0)
  expect_identical(rws_unserialize(rws_serialize(x, "compact")), x)
})

test_that("the history keeps a key while the keys after it fit in 256 MiB", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)

  # The key and the column before the one that follows from it take
  # 8,388,612 bytes each, and the four vectors between them the rest of
  # 268,435,456, to the byte. One more row pushes the key out.
  n <- 2097153L
  table <- fixture_distant_context(n, 3L)
  long <- lapply(1:3, function(k) rep(k, 16777216L))
  x <- c(list(table$a), long, list(rep(4L, 12582910L)), list(table[-1L]))
  expect_identical(coded_columns(x), 1)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_contexts(bytes))
  expect_identical(rws_unserialize(bytes), x)

  x[[5L]] <- rep(4L, 12582911L)
  expect_identical(coded_columns(x), 0)
})

test_that("differences from a key of more than 24 MiB have a reader keep all of it", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)

  # A column of doubles counts 24 MiB as a derived key, however long it
  # is, and a reader keeps no more of it than a file says it uses.
  fixture <- function(n) {
    set.seed(769)
    a <- cumsum(sample(c(1, 2, 5), n, replace = TRUE))
    data.frame(a = a, b = a + sample(0:3, n, replace = TRUE))
  }
  x <- fixture(3145729L)
  expect_identical(coded_transforms(x)[["differences"]], 1)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "long_keys"))
  expect_identical(rws_unserialize(bytes), x)

  x <- fixture(3145728L)
  expect_identical(coded_transforms(x)[["differences"]], 1)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "long_keys"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("a longer column's coded dictionary has no more labels than one of 2,097,152 rows can", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)

  # A quarter of 2,097,152 rows. The writer keeps its table of a column's
  # labels for the next column, and tries them all as text.
  set.seed(769)
  words <- unique(do.call(paste0, replicate(8L, sample(letters, 600000L, replace = TRUE), simplify = FALSE)))
  fixture <- function(count, n) {
    labels <- words[c(seq_len(count), sample.int(count, n - count, replace = TRUE))]
    data.frame(a = sample.int(64L, n, replace = TRUE), s = labels, stringsAsFactors = FALSE)
  }
  x <- fixture(524288L, 2097153L)
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "large_contexts"))
  expect_identical(rws_unserialize(bytes), x)

  x <- fixture(524289L, 2097156L)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "large_contexts"))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("the keys of a dictionary's indices share one copy of them", {
  set.seed(781)
  n <- 40000L
  id <- sample.int(300L, n, TRUE)
  labels <- sprintf("item%03d", id)
  values <- runif(300L)[id]
  alike <- function(x) {
    bytes <- rws_serialize(x, TRUE)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
    bytes
  }
  # The rows that the prediction and column keys have numbers of their own
  # for, and the blocks that are coded with a prediction key.
  own <- function(x) {
    alike(x)
    .Call(rws:::r_rws_diagnostics, x)[c("predict_key_rows", "column_key_rows", "lookup")]
  }

  # The values would be coded from the labels as another element of the same
  # list. In a list of their own they are not, and blocks are predicted.

  # without context keys each has to make its own
  scope_compression_test(RWS_PREDICT = "1", RWS_LINEAR = "1")
  apart <- own(list(labels, list(values)))
  expect_identical(unname(apart[1:2]), as.double(c(n, n)))
  expect_gt(apart[["lookup"]], 0)
  without <- alike(list(list(labels), list(values)))

  Sys.setenv(RWS_CONTEXTS = 1)
  shared <- own(list(labels, list(values)))
  expect_identical(unname(shared[1:2]), c(0, 0))
  expect_identical(shared[["lookup"]], apart[["lookup"]])
  # which is no part of what is written
  expect_identical(length(alike(list(list(labels), list(values)))), length(without))

  # A callback can change no copy, so none is made of it.
  expect_identical(unname(own(list(labels, list(calls_back())))[1:2]), c(0, 0))

  # Logical vectors are context keys alone, of which there are 24 with the
  # values. Once they push the dictionary out of that history, its
  # prediction key makes the codes that it would have had, and the column
  # key keeps the copy.
  flags <- lapply(1:24, function(i) sample(c(TRUE, FALSE, NA), 1024L + i, TRUE))
  expect_identical(unname(own(c(list(labels), flags[1:22], list(list(values))))[1:2]), c(0, 0))
  pushed <- own(c(list(labels), flags, list(list(values))))
  expect_identical(unname(pushed[1:2]), c(n, 0))
  expect_identical(pushed[["lookup"]], apart[["lookup"]])

  # Two dictionaries, of which only the older has left.
  other <- sample(state.name, n, TRUE)
  expect_identical(unname(own(c(list(labels, other), flags[1:22], list(list(values))))[1:2]), c(n, 0))

  # A column key is the first 524,288 rows, and of a longer dictionary a
  # copy of its own.
  long <- rep_len(labels, 600000L)
  expect_identical(unname(own(list(long, list(rep_len(values, 600000L))))[1:2]), c(0, 524288))

  # The reader of a file with coded columns shares it as well. It holds the
  # vectors of the two numeric columns, each for a prediction key and a
  # context key, and none for either dictionary.
  code <- sample.int(200L, n, TRUE)
  sizes <- runif(200L)[code]
  x <- list(data.frame(id = id, label = labels, stringsAsFactors = FALSE), sprintf("word%03d", code), list(sizes))
  bytes <- alike(x)
  expect_true(has_feature(bytes, "contexts"))
  expect_true(has_feature(bytes, "predict"))
  expect_identical(read_holds(bytes), 2 * 2)

  # The sampled search of balanced mode passes over a short column.
  Sys.unsetenv("RWS_PREDICT")
  expect_identical(unname(own(list(labels[1:1024], list(values[1:1024])))[1:2]), c(0, 0))
})

test_that("a coded column is decoded in the vector that it is read into", {
  scope_compression_test(c("RWS_CONTEXTS", "RWS_CONTEXT_STEPS", "RWS_DERIVED"))
  set.seed(781)

  # the numbers of a dictionary have an array, which the reader keeps
  n <- 2^17
  key <- sample.int(200L, n, TRUE)
  numbers <- data.frame(key = key, integer = (key * 7L) %% 31L, double = (key %% 13L) / 4, logical = key %% 3L == 0L)
  bytes <- rws_serialize(numbers, "compact")
  expect_identical(coded_columns(numbers), 3)
  expect_identical(rws_unserialize(bytes), numbers)
  expect_lt(read_arrays(bytes), n)
  strings <- data.frame(key = key, label = sprintf("label%02d", key %% 40L), stringsAsFactors = FALSE)
  bytes <- rws_serialize(strings, "compact")
  expect_identical(coded_columns(strings), 1)
  expect_identical(rws_unserialize(bytes), strings)
  expect_gt(read_arrays(bytes), 4 * n)

  # Values replace the numbers 256 at a time, and the last ones of a column
  # of doubles overlap: end at each side of that.
  for (n in c(1024L, 1025L, 1279L, 1280L, 1281L, 5000L)) {
    key <- sample.int(6L, n, TRUE)
    x <- data.frame(
      key = key,
      integer = key * 1000L,
      double = c(0.5, NA, NaN, -0.0, Inf, 1e300)[key],
      logical = c(TRUE, NA, FALSE)[key %% 3L + 1L],
      steps = cumsum(key) + 0,
      walk = cumsum(key)
    )
    expect_gt(coded_columns(x), 1)
    expect_true(same_bits(rws_unserialize(rws_serialize(x, "compact")), x))
  }
})

test_that("a context with more numbers than it searches one at a time keeps a tree of them", {
  # The first number is followed by 40 others in turn, then by one of
  # them, early or late, a thousand times.
  x <- c(as.vector(rbind(0L, 1:40)), as.vector(rbind(0L, fixture_keys(1000L) %% 40L + 1L)))
  values <- x[!duplicated(x)] * 7L
  for (model in c(1L, 4L, 5L)) {
    for (levels in 1:2)
      expect_identical(read_context_stream(x, values, levels, model), values[x + 1L])
  }
})

test_that("a reader refuses coded bytes that decode to a column but are not its own", {
  # The numbers of a column are any in a range, and the writer gives the
  # lowest. One more in the last digit still decodes to the same column.
  symbols <- rep(0:1, 512L)
  coded <- context_bytes(symbols, 2L)
  expect_identical(read_context_stream(symbols, c(5L, 9L), coded = coded), c(5L, 9L)[symbols + 1L])

  last <- length(coded)
  expect_lt(as.integer(coded[last]), 255L)
  coded[last] <- as.raw(as.integer(coded[last]) + 1L)
  expect_error(read_context_stream(symbols, c(5L, 9L), coded = coded), "invalid coded column")
})

test_that("a reader refuses coded bytes that differ from the encoder's in a digit it has passed", {
  # The first 300 values are new. A new value is the last part of what
  # the coder divides, so a number past the encoder's range still falls
  # in it, and what it is over by leaves with the digits the decoder has
  # used: the same column, were it read.
  symbols <- c(0:299, fixture_keys(1700L) %% 300L)
  values <- 300:1 * 3L
  for (model in c(0L, 1L, 6L)) {
    coded <- context_bytes(symbols, 300L, model)
    expect_identical(read_context_stream(symbols, values, model = model, coded = coded), values[symbols + 1L])

    # each of the first 32 bytes with one bit the other way
    refused <- 0L
    for (at in 1:32) {
      for (bit in 0:7) {
        altered <- coded
        altered[at] <- xor(altered[at], as.raw(bitwShiftL(1L, bit)))
        read <- tryCatch(read_context_stream(symbols, values, model = model, coded = altered), error = conditionMessage)
        refused <- refused + (is.character(read) && grepl("invalid coded column", read))
      }
    }
    expect_identical(refused, 256L)
  }
})

test_that("a model that has made as many contexts as it can makes no more", {
  # Every value of the first 760,000 rows is new, so each row makes three
  # contexts until there are 2^21. Then every other value is one of the
  # first thousand, whose contexts exist, and the others are 500 values
  # first seen after that, whose contexts the model never makes.
  i <- seq_len(2^20) - 1L
  late <- i >= 760000L
  x <- ifelse(!late, i, ifelse(i %% 2L == 0L, i %% 1000L, 800000L + i %/% 2L %% 500L))
  values <- unique(x)
  symbols <- match(x, values) - 1L
  expect_identical(read_context_stream(symbols, values, levels = 3L), x)

  # The bytes are the format's: a model that made more contexts codes
  # them in about 154 kB, and one that stopped using those it has in
  # about 620 kB, each other bytes.
  coded <- context_bytes(symbols, length(values), 1L, 3L)
  expect_length(coded, 385034L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "a2b4501178a59832")
})

test_that("a reader refuses a model of more contexts than its coded bytes allow", {
  # A key of distinct ids makes a context on every row, each new when the
  # row is coded, so the bytes are those of no context. With the second
  # of two values only in the last row, 2,560 and 2,561 rows code into 10
  # bytes, which allow 2,560 contexts.
  for (n in c(2560L, 2561L)) {
    symbols <- c(integer(n - 1L), 1L)
    key <- seq_len(n) * 3L
    coded <- context_bytes(symbols, 2L, levels = list(key))
    expect_identical(coded, context_bytes(symbols, 2L, levels = 0L))
    expect_length(coded, 10L)

    before <- list(plain_item(key))
    expected <- list(key, c(5L, 9L)[symbols + 1L])
    without <- context_stream(symbols, c(5L, 9L), levels = 0L, coded = coded, before = before)
    expect_identical(rws_unserialize(without), expected)
    with_key <- context_stream(symbols, c(5L, 9L), picks = 1L, coded = coded, before = before)
    if (n == 2560L)
      expect_identical(rws_unserialize(with_key), expected)
    else
      expect_error(rws_unserialize(with_key), "invalid coded column")
  }
})

test_that("a model with keys makes its last contexts in the order of the rows", {
  # Each of the first 760,000 rows makes a context at each of three levels
  # until there are 2^21, part way through the 699,051st. The later rows
  # come back to the keys of the 512 rows from the 698,881st. The contexts
  # of levels with keys are found a run of rows ahead of the rest: had
  # that made the last of them in another order, the model would have
  # other ones for those rows, and code them in other bytes.
  i <- seq_len(2^20) - 1L
  k1 <- ifelse(i < 760000L, i, 698880L + (i - 760000L) %% 512L)
  k2 <- k1 %% 3L
  x <- k1 %% 5L
  values <- unique(x)
  symbols <- match(x, values) - 1L

  coded <- context_bytes(symbols, length(values), 1L, list(k1, k2, k1 %% 7L))
  expect_length(coded, 276554L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "ce2c2b07e593675c")
  before <- lapply(list(k1, k2, k1 %% 7L), plain_item)
  stream <- context_stream(symbols, values, picks = 3:1, coded = coded, before = before)
  expect_identical(rws_unserialize(stream), list(k1, k2, k1 %% 7L, x))

  coded <- context_bytes(symbols, length(values), 1L, list(k1, k2, NULL))
  expect_length(coded, 276554L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "b2ad94caf01f3733")
  stream <- context_stream(symbols, values, picks = c(2L, 1L, 0L), coded = coded, before = before[1:2])
  expect_identical(rws_unserialize(stream), list(k1, k2, x))
})

test_that("the contexts of keys found ahead lead on to the row before", {
  # Each number follows from its key and the number before it, so only a
  # model whose level of the row before extends the contexts of the keys
  # codes it in so few bytes. Those contexts are found a run of rows
  # ahead, and the last run of the 3,000 rows is cut short.
  n <- 3000L
  i <- seq_len(n) - 1L
  k1 <- (i * 7L) %% 13L
  k2 <- i %% 5L
  x <- integer(n)
  for (t in 2:n)
    x[t] <- (k1[t] + x[t - 1L]) %% 4L
  values <- unique(x)
  symbols <- match(x, values) - 1L
  before <- list(plain_item(k1), plain_item(k2))

  coded <- context_bytes(symbols, length(values), 1L, list(k1, NULL))
  expect_length(coded, 38L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "b016d12cfb1e05d2")
  stream <- context_stream(symbols, values, picks = c(1L, 0L), coded = coded, before = before[1])
  expect_identical(rws_unserialize(stream), list(k1, x))

  coded <- context_bytes(symbols, length(values), 1L, list(k1, k2, NULL))
  expect_length(coded, 118L)
  expect_identical(paste(.Call(rws:::r_rws_digest, coded), collapse = ""), "3731a3e4cf0224ef")
  stream <- context_stream(symbols, values, picks = c(2L, 1L, 0L), coded = coded, before = before)
  expect_identical(rws_unserialize(stream), list(k1, k2, x))
})

test_that("a reader rejects a coded vector that its stream cannot have", {
  labels <- fixture_keys(1500L) %% 5L
  symbols <- match(labels, unique(labels)) - 1L
  values <- unique(labels)
  coded <- context_bytes(symbols, 5L)
  invalid <- "invalid coded column"

  # the feature, and a vector of a kind that has no coded layout
  expect_error(read_context_stream(symbols, values, features = NULL), invalid)
  expect_error(read_context_stream(symbols, values, tag = 14), invalid)
  expect_error(read_context_stream(symbols, values, tag = 15), invalid)

  # rows outside 1,024 to 2^26, which stop a reader before it looks for
  # a key that is not there
  expect_error(read_context_stream(symbols, values, rows = varints(1023), picks = 1L), invalid)
  expect_error(read_context_stream(symbols, values, rows = varints(1024), picks = 1L), "invalid context key")
  expect_error(read_context_stream(symbols, values, rows = varints(2^26), picks = 1L), "invalid context key")
  expect_error(read_context_stream(symbols, values, rows = varints(2^26 + 1), picks = 1L), invalid)

  # no distinct values, more than the rows, more than the numbers or
  # fewer, the last of which is a number outside the dictionary
  expect_error(read_context_stream(symbols, values, distinct = varints(0)), invalid)
  expect_error(read_context_stream(symbols, values, distinct = varints(1501)), invalid)
  expect_error(rws_unserialize(context_stream(symbols, c(values, 99L), coded = coded)), invalid)
  expect_error(rws_unserialize(context_stream(symbols, values[-5L], coded = coded)), "invalid coded column|corrupt")

  # a model byte with a bit no model has, or a weight of eight
  expect_error(read_context_stream(symbols, values, model = 32L), invalid)
  expect_error(read_context_stream(symbols, values, model = 3L), invalid)

  # more contexts than three, and keys that are not there or are of
  # another length
  expect_error(read_context_stream(symbols, values, picks = integer(4L)), invalid)
  expect_error(read_context_stream(symbols, values, picks = 1L), "invalid context key")
  expect_error(read_context_stream(symbols, values, picks = 2L, before = list(plain_item(1:1500))), "invalid context key")
  expect_error(read_context_stream(symbols, values, picks = 1L, before = list(plain_item(1:2048))), "invalid context key")

  # fewer coded bytes than the coder flushes, fewer than the rows need,
  # and a stream that ends early or late
  expect_error(read_context_stream(symbols, values, size = varints(7), coded = coded[1:7]), invalid)
  huge <- as.raw(c(0x80, 0x80, 0x80, 0x01))
  expect_error(read_context_stream(symbols, values, rows = huge, size = varints(100), coded = coded[1:100]), invalid)
  expect_error(read_context_stream(symbols, values, size = varints(length(coded) - 1L), coded = coded[-length(coded)]), invalid)
  expect_error(read_context_stream(symbols, values, size = varints(length(coded) + 1L), coded = c(coded, as.raw(0))), invalid)
  expect_error(read_context_stream(symbols, values, size = varints(length(coded) + 100L)), "corrupt or truncated")
})

# A double vector as an item, written as it is.
plain_doubles <- function(x) {
  c(as.raw(13), varints(length(x)), writeBin(as.double(x), raw(), endian = "little"))
}

# The numbers and distinct values of 't', in order of first use.
numbered <- function(t) {
  values <- unique(t)
  list(symbols = match(t, values) - 1L, values = values)
}

test_that("a reader adds up steps, and adds back the key of differences", {
  k <- fixture_keys(1500L)
  steps <- k %% 5L
  x <- cumsum(steps)
  s <- numbered(steps)
  expect_identical(read_context_stream(s$symbols, s$values, steps = TRUE, transform = 1L), x)

  # integers modulo 2^32: a step past the largest is NA, and one more the
  # smallest after it
  wrapped <- c(.Machine$integer.max - 1L, 1L, 1L, 1L, k[-(1:4)] %% 3L)
  expected <- c(.Machine$integer.max - 1L, .Machine$integer.max, NA, -.Machine$integer.max,
                -.Machine$integer.max + cumsum(k[-(1:4)] %% 3L))
  s <- numbered(wrapped)
  expect_identical(read_context_stream(s$symbols, s$values, steps = TRUE, transform = 1L), expected)

  doubles <- (k %% 7L) * 60
  s <- numbered(doubles)
  payload <- writeBin(s$values, raw(), endian = "little")
  out <- read_context_stream(s$symbols, s$values, tag = 13L, payload = payload, steps = TRUE, transform = 1L)
  expect_identical(out, cumsum(doubles))

  # Differences from the newest key, an integer one for integers and for
  # doubles, and a double one for doubles. The key is an earlier vector of
  # as many rows, in a file with bit 25.
  key <- k %% 1000L
  d <- k %% 4L
  s <- numbered(d)
  stream <- context_stream(s$symbols, s$values, steps = TRUE, transform = 2L, key = 1L, derived = TRUE,
                           before = list(plain_item(key)))
  expect_identical(rws_unserialize(stream), list(key, key + d))

  # An integer key of doubles is signed, and counts NA as -2^31.
  doubles <- d * 1.0
  payload <- writeBin(doubles[!duplicated(doubles)], raw(), endian = "little")
  signed <- replace(key - 500L, k %% 97L == 0L, NA)
  for (before in list(signed, key * 60)) {
    item <- if (is.integer(before)) plain_item(before) else plain_doubles(before)
    stream <- context_stream(s$symbols, s$values, tag = 13L, payload = payload, steps = TRUE, transform = 2L,
                             key = 1L, derived = TRUE, before = list(item))
    expect_identical(rws_unserialize(stream), list(before, ifelse(is.na(before), -2^31, before) + doubles))
  }
})

test_that("a reader rejects steps and differences that its stream cannot have", {
  k <- fixture_keys(1500L)
  s <- numbered(k %% 4L)
  invalid <- "invalid coded column"

  # without bit 45, of a kind other than integer or double, as the
  # indices of a dictionary, or a transform that is none of the two
  expect_error(read_context_stream(s$symbols, s$values, transform = 1L), invalid)
  expect_error(read_context_stream(s$symbols, s$values, tag = 11L, steps = TRUE, transform = 1L,
                                   payload = writeBin(c(TRUE, FALSE, NA, FALSE), raw(), endian = "little")), invalid)
  strings <- sprintf("lab%d", s$values)
  expect_error(read_context_stream(s$symbols, strings, tag = 29L, payload = dictionary_strings(strings),
                                   steps = TRUE, transform = 1L), invalid)
  expect_error(read_context_stream(s$symbols, s$values, steps = TRUE, transform = 3L), invalid)

  # a key in a file without bit 25, none, one that is not there, one that
  # is there only modulo 2^32, one of other rows, and a double key for
  # integers
  key <- list(plain_item(k))
  bad_key <- "invalid derived key"
  differences <- function(..., features = "contexts") {
    read_context_stream(s$symbols, s$values, features = features, steps = TRUE, transform = 2L, ...)
  }
  expect_identical(differences(key = 1L, derived = TRUE, before = key), list(k, k + k %% 4L))
  expect_error(differences(key = 1L, before = key), bad_key)
  # Matrix selections, bit 41, keep the derived history as well, which
  # does not stand in for bit 25.
  selected <- c("contexts", "matrix_selections")
  expect_identical(differences(key = 1L, derived = TRUE, before = key, features = selected), list(k, k + k %% 4L))
  expect_error(differences(key = 1L, before = key, features = selected), bad_key)
  expect_error(differences(key = 0L, derived = TRUE, before = key), bad_key)
  expect_error(differences(key = 2L, derived = TRUE, before = key), bad_key)
  expect_error(differences(key = 17L, derived = TRUE, before = key), bad_key)
  expect_error(differences(key = as.raw(c(0x81, 0x80, 0x80, 0x80, 0x10)), derived = TRUE, before = key), bad_key)
  expect_error(differences(key = 1L, derived = TRUE, before = list(plain_item(1:2048))), bad_key)
  expect_error(differences(key = 1L, derived = TRUE, before = list(plain_doubles(k))), bad_key)
})

test_that("a reader takes a coded dictionary of more strings than any other dictionary only with its feature", {
  labels <- sprintf("lab%d", fixture_keys(1500L) %% 5L)
  strings <- unique(labels)
  symbols <- match(labels, strings) - 1L
  payload <- dictionary_strings(strings)
  expect_identical(read_context_stream(symbols, strings, tag = 29L, payload = payload), labels)

  # A valid coding with no use of the last label still has the wrong size.
  extra <- c(strings, "unused")
  expect_error(
    read_context_stream(symbols, extra, tag = 29L, payload = dictionary_strings(extra)),
    "invalid coded column"
  )

  # 4,097 strings, in a stream long enough for as many rows
  expect_error(
    read_context_stream(
      symbols,
      strings,
      tag = 29L,
      payload = payload,
      rows = varints(5000),
      distinct = varints(4097),
      before = list(plain_item(seq_len(4096L)))
    ),
    "invalid string dictionary size"
  )

  # and with the feature for large dictionaries
  large <- c("contexts", "large_contexts")
  strings <- sprintf("s%04d", 0:4096)
  symbols <- c(0:4096, fixture_keys(903L) %% 4097L)
  payload <- dictionary_strings(strings)
  labels <- strings[symbols + 1L]
  expect_identical(read_context_stream(symbols, strings, tag = 29L, payload = payload, features = large), labels)
  expect_error(
    read_context_stream(symbols, strings, tag = 29L, payload = payload),
    "invalid string dictionary size"
  )

  # A dictionary that is not coded keeps its limit with bit 44.
  most <- c(
    as.raw(29),
    varints(4096),
    varints(4096),
    dictionary_strings(strings[1:4096]),
    writeBin(0:4095, raw(), endian = "little")
  )
  more <- c(
    as.raw(29),
    varints(4097),
    varints(4097),
    dictionary_strings(strings),
    writeBin(0:4096, raw(), endian = "little")
  )
  expect_identical(
    read_context_stream(symbols, strings, tag = 29L, payload = payload, features = large, before = list(most)),
    list(strings[1:4096], labels)
  )
  expect_error(
    read_context_stream(symbols, strings, tag = 29L, payload = payload, features = large, before = list(more)),
    "invalid string dictionary size"
  )
})

test_that("numbering doubles that a fixed hash puts in one slot takes as long as numbering others", {
  scope_envvars(compression_switches)
  set.seed(555)
  n <- 262144L
  ids <- sample.int(n / 4L, n, TRUE)
  g <- rep_len(1:8, n)
  crafted <- data.frame(g, v = limbs_as_doubles(hash_multiples(n / 4L))[ids])
  control <- data.frame(g, v = random_doubles(n / 4L)[ids])

  # Without a seed, each value walked one growing run of slots: 4.4 s,
  # against 0.03 s for the control.
  times <- replicate(3, c(
    system.time(rws_serialize(crafted, "compact"))[["elapsed"]],
    system.time(rws_serialize(control, "compact"))[["elapsed"]]
  ))
  expect_lt(min(times[1, ]), max(20 * min(times[2, ]), 1))
  expect_true(same_bits(rws_unserialize(rws_serialize(crafted, "compact")), crafted))
})

# The seed of the tables of values that a new R process chooses.
seed_of_new_process <- function() {
  script <- tempfile(fileext = ".R")
  file <- tempfile()
  on.exit(unlink(c(script, file)))
  writeLines(c(
    "args <- commandArgs(TRUE)",
    ".libPaths(args[-1])",
    "writeBin(.Call(rws:::r_rws_hash_seed, NULL), args[[1]])"
  ), script)
  args <- c("--vanilla", shQuote(c(script, file, .libPaths())))
  stopifnot(system2(file.path(R.home("bin"), "Rscript"), args) == 0L)
  readBin(file, "raw", 8L)
}

test_that("each process chooses a seed of its own for the tables of values", {
  # Over a second apart, so that the time differs where the system puts
  # everything at the same addresses each run.
  first <- seed_of_new_process()
  Sys.sleep(1.1)
  second <- seed_of_new_process()
  expect_false(identical(first, second))
  expect_false(identical(first, as.raw(rep(0, 8))))
  expect_identical(.Call(rws:::r_rws_hash_seed, NULL), .Call(rws:::r_rws_hash_seed, NULL))
})

# 'n' ids whose contexts at the first level of a key all start in the
# first 1/256 of a table without a seed.
clustered_ids <- function(n) {
  scope_hash_seed(as.raw(rep(0, 8)))
  .Call(rws:::r_rws_clustered_context_ids, n)
}

test_that("a reader finds contexts that a fixed hash puts in one slot as fast as others", {
  # Without a seed, these took 2.7 s to read, against 3 ms for
  # consecutive ids.
  n <- 65536L
  clustered <- clustered_ids(n)
  expect_identical(length(unique(clustered)), n)

  symbols <- integer(n)
  symbols[seq(98L, n, by = 97L)] <- 1L
  values <- c(10L, 20L)
  stream <- function(key) {
    context_stream(symbols, values, picks = 1L, coded = context_bytes(symbols, 2L, levels = list(key)),
                   before = list(plain_item(key)))
  }
  crafted <- stream(clustered)
  control <- stream(seq_len(n) - 1L)

  times <- replicate(3, c(
    system.time(rws_unserialize(crafted))[["elapsed"]],
    system.time(rws_unserialize(control))[["elapsed"]]
  ))
  expect_lt(min(times[1, ]), max(20 * min(times[2, ]), 1))
  expect_identical(rws_unserialize(crafted), list(clustered, values[symbols + 1L]))
})

test_that("what is written does not depend on the seed of the tables of values", {
  scope_envvars(compression_switches)
  set.seed(555)
  n <- 65536L
  ids <- sample.int(n / 4L, n, TRUE)
  x <- list(
    table = fixture_contexts(),
    numbers = data.frame(g = rep_len(1:8, n), v = limbs_as_doubles(hash_multiples(n / 4L))[ids]),
    palette = sample(rnorm(64), 32768L, TRUE)
  )
  # All writes come first: what else is done with 'x' can change which
  # of its parts are referenced from elsewhere, and a writer records that.
  seeds <- replicate(2L, as.raw(sample.int(256L, 8L, TRUE) - 1L), simplify = FALSE)
  bytes <- rws_serialize(x, "compact")
  for (seed in seeds) {
    scope_hash_seed(seed)
    expect_identical(rws_serialize(x, "compact"), bytes)
  }

  expect_true(has_contexts(bytes))
  expect_true(any(written_blocks(bytes)$filter == "palette"))
  for (seed in seeds) {
    scope_hash_seed(seed)
    expect_true(same_bits(rws_unserialize(bytes), x))
  }
  expect_gt(coded_columns(x), 0)
})
