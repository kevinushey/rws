# Equal vectors in separate allocations, too short for a payload slot (#677).
# Copies of one go into the writer's buffer, where they share a block. With
# RWS_DEDUP_PAYLOADS=0 each has blocks of its own.

modes <- c("fast", "balanced", "compact")

copies <- function(x, n) {
  lapply(seq_len(n), function(i) x[seq_along(x)])
}

written_size <- function(x, mode) {
  bytes <- rws_serialize(x, mode)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  length(bytes)
}

without_sharing <- function(x, mode) {
  scope_envvars(RWS_DEDUP_PAYLOADS = "0")
  rws_serialize(x, mode)
}

# What 'n' copies of a vector of 'size' bytes that do not compress may take:
# one in a block of its own, one in each block that the rest share, and a
# little for each.
shared_limit <- function(size, n) {
  per_block <- 2^18 %/% (size + 16)
  size * (1 + ceiling(n / per_block)) + 64 * n
}

test_that("equal vectors of 4 to 16 KiB are written about once for each block", {
  scope_envvars(compression_switches)
  set.seed(677)
  for (size in c(4096, 6328, 8000, 8184, 8192, 12000, 16376)) {
    vectors <- list(random_doubles(size / 8), random_integers(size / 4))
    if (size %% 16 == 0)
      vectors <- c(vectors, list(complex(real = random_doubles(size / 16), imaginary = random_doubles(size / 16))))

    for (x in vectors) {
      repeated <- copies(x, 100)
      expect_false(same_object(repeated[[1]], repeated[[2]]))
      # Derived columns repeat the longer ones in the other modes, if the
      # arithmetic of this build lets them.
      for (mode in if (packs_decimals()) modes else modes[1])
        expect_lt(written_size(repeated, mode), shared_limit(size, 100))
    }
  }
})

test_that("equal vectors share blocks with others that repeat and with what is between them", {
  scope_envvars(compression_switches)
  set.seed(677)
  x <- random_doubles(1000)
  y <- random_doubles(791)
  mixed <- unlist(
    lapply(1:50, function(i) list(structure(x[], id = i), "between", 1:3 + i, y[])),
    recursive = FALSE
  )
  # x goes out alone once more, as the first y comes between two of them
  blocks <- ceiling(50 * (8000 + 6328) / 2^18)
  for (mode in modes)
    expect_lt(written_size(mixed, mode), (1 + blocks) * (8000 + 6328) + 8000 + 50 * 128)
})

test_that("equal vectors go on sharing after shorter ones fill a block", {
  scope_envvars(compression_switches)
  set.seed(677)
  x <- random_doubles(1000)
  filled <- unlist(lapply(copies(x, 90), function(x) list(x, random_raw(3000))), recursive = FALSE)
  blocks <- ceiling(90 * (8000 + 3000) / 2^18)
  for (mode in modes)
    expect_lt(written_size(filled, mode), 90 * 3000 + (1 + blocks) * 8000 + 90 * 64)
})

test_that("equal vectors that pack well share blocks once there are enough of them", {
  scope_envvars(compression_switches)
  set.seed(677)
  vectors <- list(
    round(rnorm(1000), 2),
    as.numeric(rpois(1000, 5)),
    seq_len(1000) / 10,
    sample(c(TRUE, FALSE, NA), 1500, TRUE)
  )
  for (x in vectors)
    expect_lt(written_size(copies(x, 100), "fast"), length(without_sharing(copies(x, 100), "fast")) / 4)

  # also where two alternate, and neither is known to share at first
  alternating <- unlist(Map(list, copies(vectors[[1]], 50), copies(vectors[[2]], 50)), recursive = FALSE)
  for (mode in modes)
    expect_lt(written_size(alternating, mode), length(without_sharing(alternating, mode)) / 3)

  # derived columns repeat integers from 1,024 on in the other modes
  x <- sort(sample(5000L, 1500))
  expect_lt(written_size(copies(x, 100), "fast"), length(without_sharing(copies(x, 100), "fast")) / 4)
  for (mode in modes[-1])
    expect_identical(rws_serialize(copies(x, 100), mode), without_sharing(copies(x, 100), mode))
})

test_that("equal vectors that hardly take anything alone keep blocks of their own", {
  scope_envvars(compression_switches)
  vectors <- list(rep(1, 1000), rep_len(as.numeric(1:7), 1000), as.numeric(1:2047), 3L * seq_len(1500))
  for (x in vectors) {
    for (n in c(5, 20, 100))
      expect_identical(rws_serialize(copies(x, n), "fast"), without_sharing(copies(x, n), "fast"))
  }

  # and end the sharing of others like any vector that does not repeat
  for (x in vectors[c(1, 4)]) {
    alternating <- unlist(Map(list, copies(as.numeric(1:1000), 40), copies(x, 40)), recursive = FALSE)
    for (mode in modes)
      expect_identical(rws_serialize(alternating, mode), without_sharing(alternating, mode))
  }
})

test_that("a copy that others could not join, or too few, has blocks of its own", {
  scope_envvars(compression_switches)
  set.seed(677)
  random <- rnorm(1000)
  decimals <- round(rnorm(1000), 2)
  grid <- seq_len(1000) / 10
  for (mode in modes) {
    # too few to make up for the first in the buffer
    for (x in list(decimals, grid))
      expect_identical(rws_serialize(copies(x, 2), mode), without_sharing(copies(x, 2), mode))

    # a vector with blocks of its own after each, or an index of strings
    for (x in list(random, decimals, grid)) {
      others <- list(lapply(1:20, function(i) rnorm(700)), lapply(1:20, function(i) sample(letters, 6000, TRUE)))
      for (other in others) {
        apart <- unlist(Map(list, copies(x, 20), other), recursive = FALSE)
        expect_identical(rws_serialize(apart, mode), without_sharing(apart, mode))
      }
    }
  }

  # or one that repeats, but does not share, or not yet
  constants <- lapply(1:20, function(i) rep(i + 0, 1000))
  before <- c(constants, unlist(Map(function(x, y) list(x, y[]), copies(as.numeric(1:1000), 20), constants), recursive = FALSE))
  between <- list(constants[[1]], random, constants[[1]][], random[], constants[[1]][])
  # those ahead of such a vector do not count towards the ones after it
  late <- append(copies(as.numeric(1:1000), 4), constants[1], after = 1)
  for (mode in modes) {
    expect_identical(rws_serialize(late, mode), without_sharing(late, mode))
    expect_identical(rws_serialize(before, mode), without_sharing(before, mode))
    expect_identical(rws_serialize(between, mode), without_sharing(between, mode))
  }

  # In runs that end as soon as sharing starts, it is tried less and less.
  runs <- unlist(lapply(1:40, function(i) c(copies(sort(random), 3), list(rnorm(700)))), recursive = FALSE)
  expect_lt(written_size(runs, "fast"), 1.01 * length(without_sharing(runs, "fast")))

  # So it is where more goes out between two copies than a block holds.
  round <- lapply(1:60, function(i) rnorm(1000))
  rounds <- unlist(lapply(1:20, function(i) lapply(round, function(x) x[])), recursive = FALSE)
  expect_lt(written_size(rounds, "fast"), 1.02 * length(without_sharing(rounds, "fast")))
})

test_that("columns that are coded by an equal one keep blocks of their own", {
  scope_envvars(compression_switches)
  set.seed(677)
  for (x in list(sample(c(TRUE, FALSE, NA), 4000, TRUE), runif(4000) < 0.1)) {
    for (n in c(3, 5, 40)) {
      table <- structure(copies(x, n), names = paste0("x", 1:n), class = "data.frame", row.names = seq_along(x))
      expect_identical(rws_serialize(table, "compact"), without_sharing(table, "compact"))
    }
    # which no other mode does
    expect_lt(written_size(table, "fast"), length(without_sharing(table, "fast")) / 2)

    # Copies outside of the table share, before it or after, and change
    # nothing about its columns.
    others <- length(rws_serialize(copies(x, 40), "compact"))
    alone <- length(rws_serialize(table, "compact"))
    expect_lt(written_size(list(copies(x, 40), table), "compact"), others + alone + 100)
    expect_lt(written_size(list(table, copies(x, 40)), "compact"), others + alone + 100)
  }
})

test_that("a run of equal vectors shares blocks after others that were too far apart to", {
  scope_envvars(compression_switches)
  set.seed(677)
  # which no mode has another way to repeat
  x <- complex(real = random_doubles(750), imaginary = random_doubles(750))
  far <- unlist(lapply(copies(x, 18), function(x) list(x, random_raw(251 * 1024))), recursive = FALSE)
  for (mode in modes[c(1, 3)]) {
    apart <- length(rws_serialize(far, mode))
    run <- written_size(c(far, copies(x, 200)), mode) - apart
    # at most as many go out alone again as did before
    expect_lt(run, 18 * 12000 + shared_limit(12000, 200))

    # A run that paid off makes up for those: short ones share at once.
    short <- unlist(lapply(1:10, function(i) c(list(rnorm(700)), copies(x, 10))), recursive = FALSE)
    all <- written_size(c(far, copies(x, 200), short), mode) - apart - run
    expect_lt(all, 10 * (5600 + 3 * 12000 + 10 * 64))
  }
})

test_that("vectors that share a block keep every bit, and only equal ones are taken for copies", {
  scope_envvars(compression_switches)
  set.seed(677)
  x <- random_doubles(1000)
  x[1:6] <- c(0, -0, NA_real_, NaN, -NaN, Inf)
  # the second differs at a value that the search samples, the third not
  others <- list(x, replace(x, 1, -0), replace(x, 100, 1))
  for (mode in modes) {
    size <- written_size(unlist(lapply(others, copies, 5), recursive = FALSE), mode)
    expect_gt(size, 4 * 8000)
    written_size(rep(others, 5), mode)

    # The search looks no further than the last with the same sample.
    alternating <- unlist(Map(list, copies(x, 20), copies(others[[3]], 20)), recursive = FALSE)
    expect_identical(rws_serialize(alternating, mode), without_sharing(alternating, mode))
  }
})

test_that("the columns of a data.table share blocks, and are still separate", {
  scope_envvars(compression_switches)
  set.seed(677)
  x <- random_doubles(1000)
  table <- structure(copies(x, 20), names = paste0("x", 1:20), class = c("data.table", "data.frame"))
  for (mode in modes) {
    size <- written_size(table, mode)
    expect_lt(size, shared_limit(8000, 20) + 500)
    expect_gt(length(without_sharing(table, mode)), 20 * 8000)
    out <- rws_unserialize(rws_serialize(table, mode))
    expect_false(same_object(out[[1]], out[[20]]))
  }
})

test_that("the writer copies the short vectors it compares only before a callback", {
  scope_envvars(compression_switches)
  set.seed(677)
  x <- random_doubles(1000)
  y <- random_doubles(1000)
  for (mode in modes) {
    expect_identical(history_copies(list(x, y), mode), 0)
    expect_identical(history_copies(list(x, y, x[]), mode), 0)
    expect_identical(history_copies(list(x, calls_back(), y), mode), 8000)
    # once, however many callbacks follow, and not again for a copy
    expect_identical(history_copies(list(x, y, calls_back(), x[], calls_back()), mode), 16000)
  }
})

test_that("a vector that R code changes during a write is still compared as it was written", {
  scope_envvars(compression_switches)
  set.seed(677)
  original <- rnorm(1000)
  size <- function(x, changing, mode) {
    bytes <- rws_serialize(c(list(x, changing_when_written(changing)), copies(original, 2)), mode)
    out <- rws_unserialize(bytes)
    for (i in c(1L, 3L, 4L))
      expect_identical(out[[i]], original)
    length(bytes)
  }

  for (mode in modes) {
    x <- original[]
    changed <- size(x, x, mode)
    expect_identical(x[100L], -1)
    # The first copy already finds the original: one alone and one that both
    # copies share, not one more.
    expect_lt(changed, 2 * 8000 + 500)
  }
})
