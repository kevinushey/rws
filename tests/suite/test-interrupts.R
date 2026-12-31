source("fixtures/values.R", local = TRUE)

# A write ends when it finds an interrupt, wherever that is: see
# rws_writer_poll(). The interrupts here are noted by the writer's own looks
# for one, as a front end notes them from outside of R, so that they come
# where a test wants them on every platform.

modes <- c("fast", "balanced", "compact")

ended <- "the write was interrupted, and cannot be resumed"

# What the writer makes of 'x', with an interrupt noted at the 'at'-th time
# that it looks for one: see r_rws_polled(). A write that is ended by it
# returns nothing.
polled <- function(x, compress, at = NA, path = NULL, suspend = FALSE) {
  result <- .Call(rws:::r_rws_polled, x, path, compress, at, suspend)
  setNames(result, c("bytes", "polls", "held", "counted", "left", "kept"))
}

suspended <- function() .Call(rws:::r_rws_interrupts_suspended)

# How a write ends that is interrupted at the 'at'-th look, where nothing
# handles the interrupt but the code around the write.
ending <- function(x, compress, at, path = NULL) {
  tryCatch(
    {
      polled(x, compress, at, path)
      "written"
    },
    interrupt = function(condition) "interrupted"
  )
}

# 'n' of the numbers up to 'last', with both ends, or all of them if there
# are no more than that.
spread <- function(last, n) unique(round(seq(1, last, length.out = min(last, n))))

test_that("an interrupt ends a write before R code handles it, and there is no resuming it", {
  directory <- tempfile()
  dir.create(directory)
  on.exit(unlink(directory, recursive = TRUE))
  path <- file.path(directory, "object.rws")
  files <- function() list.files(directory, all.files = TRUE, no.. = TRUE)

  for (mode in modes) {
    for (to_file in c(FALSE, TRUE)) {
      rws_write("before", path)
      x <- list(random_integers(50000L), letters)
      last <- polled(x, mode)$polls

      for (at in c(0, 1, last)) {
        seen <- NULL
        error <- tryCatch(
          withCallingHandlers(
            polled(x, mode, at, if (to_file) path),
            interrupt = function(condition) {
              seen <<- list(files = files(), suspended = suspended())
              x[[1L]][1L] <<- 0L
              invokeRestart("resume")
            }
          ),
          rws_error = identity
        )
        expect_true(inherits(error, "rws_error"))
        expect_match(conditionMessage(error), ended)
        expect_identical(seen, list(files = "object.rws", suspended = FALSE))
        expect_false(suspended())
        expect_identical(files(), "object.rws")
        expect_identical(rws_read(path), "before")
      }
    }
  }
})

test_that("a write can end wherever it looks for an interrupt", {
  scope_envvars(compression_switches, RWS_PRODUCTS = "1")
  set.seed(701)
  n <- 5000L
  table <- data.frame(
    key = sample.int(40L, n, TRUE),
    value = rnorm(n),
    word = sample(letters, n, TRUE),
    digits = sprintf("%d", sample.int(1000000L, n)),
    date = format(as.Date("1900-01-01") + sample.int(40000L, n, TRUE)),
    stringsAsFactors = FALSE
  )
  times <- as.POSIXct("2024-01-01", tz = "UTC") + cumsum(sample.int(5000L, n, TRUE))
  grid <- matrix(rnorm(9000L, 280, 15), 1000L)
  factor <- matrix(rnorm(18L), 9L)
  # rows that are each mostly one value, measured one after another
  wide <- matrix(as.integer(rnorm(12L, 10000, 3000)), 12L, 8192L)
  other <- sample.int(length(wide), length(wide) / 10L)
  wide[other] <- wide[other] + sample.int(1000L, length(other), TRUE)
  objects <- list(
    list(table, table[sort(sample.int(n, 3000L)), ]),
    list(sample(rep(sprintf("%s-%d", sample(letters, 1500L, TRUE), 1:1500), 11L)), format(times, "%Y-%m-%d %H:%M:%S")),
    list(grid, sweep(grid, 2, rnorm(9L)), grid %*% factor, factor),
    fixture_qr()$weighted,
    fixture_fit()$plain,
    list(random_raw(200000L), matrix(rep(c(1L, 100L), 20000L), 2L), list2env(list(a = 1, b = letters), parent = globalenv())),
    wide
  )
  expect_true(has_feature(rws_serialize(wide, "compact"), "wide"))

  for (mode in modes) {
    for (x in objects) {
      expected <- polled(x, mode)
      expect_true(identical(expected$bytes, rws_serialize(x, mode)))
      expect_gt(expected$polls, 0)
      expect_false(expected$left)

      # R holds interrupts off for all of the write
      expect_identical(expected$held, expected$polls)

      ways <- vapply(spread(expected$polls, 60L), function(at) ending(x, mode, at), "")
      expect_identical(unique(ways), "interrupted")
      expect_false(suspended())
      expect_true(identical(rws_serialize(x, mode), expected$bytes))
    }
  }
})

test_that("a write finishes while its caller holds interrupts off, and leaves them noted", {
  path <- tempfile()
  on.exit(unlink(path))
  x <- list(random_integers(50000L), letters)
  handled <- FALSE
  for (mode in modes) {
    expected <- rws_serialize(x, mode)
    for (to_file in c(FALSE, TRUE)) {
      result <- withCallingHandlers(
        polled(x, mode, 1, if (to_file) path, suspend = TRUE),
        interrupt = function(condition) handled <<- TRUE
      )
      expect_true(result$left)
      bytes <- if (to_file) readBin(path, "raw", file.size(path)) else result$bytes
      expect_true(identical(bytes, expected))
    }
  }
  expect_false(handled)
  expect_false(suspended())
})

test_that("handlers of an error of R's own can be interrupted (#867)", {
  skip_if(getRversion() < "4.0.0", "R has no R_withCallingErrorHandler()")
  skip_if_not(exists("mem.maxVSize", baseenv()), "R cannot limit its memory while it runs")

  in_fresh_session({
    library(rws)
    suspended <- function() .Call(rws:::r_rws_interrupts_suspended)

    # Vectors of 15 MiB that leave less room than they take, below the
    # lowest limit that R accepts. It can hold them, but not the result too.
    x <- list()
    repeat {
      x[[length(x) + 1L]] <- runif(2e6)
      memory <- gc()["Vcells", c(2L, 4L)]
      if (15 * length(x) > memory[[2L]] - memory[[1L]] + 16)
        break
    }
    mem.maxVSize(memory[[2L]] + 1)

    seen <- NULL
    error <- tryCatch(
      withCallingHandlers(
        rws_serialize(x, compress = FALSE),
        error = function(condition) seen <<- c(seen, suspended())
      ),
      error = identity
    )
    stopifnot(inherits(error, "error"), !inherits(error, "rws_error"))
    stopifnot(identical(seen, FALSE), !suspended())
  })
})

test_that("R code that a write runs can be interrupted", {
  # A wrapper method, before and after it writes something itself, what R's
  # serialization calls, and what handles an error of the write.
  seen <- list()
  note <- function(name) seen[[name]] <<- suspended()
  set_wrapper("rws_noting", function(x) {
    note("wrapper")
    rws_serialize(random_integers(20000L), "balanced")
    note("nested")
    try(rws_write(1, file.path(tempfile(), "none")), silent = TRUE)
    note("failed")
    1
  }, identity)
  registerS3method("format", "rws_formatted", function(x, ...) {
    note("serialization")
    NextMethod()
  }, baseenv())
  x <- list(
    random_integers(20000L),
    structure(1, class = "rws_noting"),
    formatted_state(1:20, class = c("rws_formatted", "hexmode")),
    random_integers(20001L)
  )
  for (mode in c("none", modes)) {
    seen <- list()
    result <- polled(x, mode)
    expect_identical(seen, list(wrapper = FALSE, nested = FALSE, failed = FALSE, serialization = FALSE))

    # and holds them off again afterwards
    expect_identical(result$held, result$polls)
    expect_false(suspended())
  }

  # an error of the write itself, once a method has returned
  set_wrapper("rws_failing", function(x) list(x), identity)
  for (mode in c("none", modes)) {
    seen <- list()
    error <- tryCatch(
      withCallingHandlers(
        rws_serialize(structure(1, class = "rws_failing"), mode),
        error = function(condition) note("error")
      ),
      rws_error = conditionMessage
    )
    expect_match(error, "refers back to the object being wrapped")
    expect_identical(seen, list(error = FALSE))
    expect_false(suspended())
  }
})

test_that("an interrupt that comes before a wrapper method ends the write without it", {
  called <- FALSE
  set_wrapper("rws_noting", function(x) {
    called <<- TRUE
    1
  }, identity)
  for (mode in c("none", modes)) {
    expect_identical(ending(structure(1, class = "rws_noting"), mode, 0), "interrupted")
    expect_false(called)
  }
})

test_that("a trial that can take long looks for an interrupt", {
  skip_if_not(replays_qr())
  # What looks a mode takes with a trial that it does not take without.
  extra <- function(x, switch) {
    scope_envvars(compression_switches, RWS_MATRIX_ROWS = "0", RWS_PRODUCTS = "1")
    with <- polled(x, "compact")$polls
    do.call(Sys.setenv, setNames(list("0"), switch))
    with - polled(x, "compact")$polls
  }
  expect_gt(extra(fixture_qr()$weighted, "RWS_QR"), 0)
  expect_gt(extra(fixture_fit()$plain, "RWS_FIT"), 0)

  # A product as the reference BLAS adds it up: it is computed 1,024 rows
  # at a time, and takes far fewer blocks than that.
  set.seed(651)
  rows <- 102400L
  source <- matrix(sample.int(100L, 4L * rows, TRUE), rows)
  factor <- matrix(rnorm(8L), 4L)
  product <- matrix(0, rows, 2L)
  for (l in 1:4)
    product <- product + as.double(source[, l]) %o% factor[l, ]
  expect_gt(extra(list(source, factor, product), "RWS_PRODUCTS"), 90)

  # The search for scalars spends all that it may on a wide weighted fit,
  # which takes most of a second: see test-qr.R. It looks every few
  # milliseconds.
  rows <- 8192L
  columns <- 96L
  x <- cbind(1, matrix(sample.int(1000L, rows * (columns - 1L), TRUE) / 10, rows))
  m <- qr(x * sqrt(sample.int(7L, rows, TRUE) / 4))$qr
  local({
    scope_envvars(compression_switches, RWS_MATRIX_ROWS = "0")
    steps <- compact_trials(m)[["qr_steps"]]
    expect_gt(steps, 32 * rows * columns^2)
    # 2^23 if only the rest of the trial looks
    expect_lt(steps / extra(m, "RWS_QR"), 2^21)
  })
})

test_that("the context trial of a long column looks for an interrupt", {
  skip_if(under_valgrind(), "too slow")
  scope_envvars(compression_switches)

  # What looks a write takes with contexts that it does not take without.
  extra <- function(x) {
    with <- polled(x, "compact")
    Sys.setenv(RWS_CONTEXTS = "0")
    without <- polled(x, "compact")
    Sys.unsetenv("RWS_CONTEXTS")
    list(looks = with$polls - without$polls, same = identical(with$bytes, without$bytes))
  }

  # How many more of them a table takes for one row past 'rows'. The
  # trials of these columns lose, so that the blocks are the same.
  past <- function(x, rows) {
    longer <- extra(x[seq_len(rows + 1), ])
    shorter <- extra(x[seq_len(rows), ])
    expect_true(longer$same && shorter$same)
    longer$looks - shorter$looks
  }

  # A pass over a column looks each time it has gone through 2^20 rows.
  # A row past that many is also a block more for a trial to measure, as
  # a row past 15 blocks is. Each of two integer columns is numbered by
  # its values and by its steps, and is not coded.
  set.seed(769)
  n <- 2097153L
  a <- sample.int(64L, n, replace = TRUE)
  plain <- data.frame(a = a, b = sample.int(64L, n, replace = TRUE))
  expect_identical(past(plain, 2^20) - past(plain, 15 * 2^16), 4)
  expect_gt(extra(plain)$looks, extra(plain[seq_len(2^20 + 1), ])$looks)

  # The indices of each of two character columns are numbered, and coded
  # before the blocks turn out smaller.
  labels <- sprintf("label %02d", 1:64)
  strings <- data.frame(a = labels[a], b = labels[plain$b], stringsAsFactors = FALSE)
  expect_identical(past(strings, 2^20) - past(strings, 15 * 2^16), 4)

  # A column that mostly follows from the one before is kept as coded.
  # The write ends at whichever look finds the interrupt.
  x <- data.frame(a = a, y = ifelse(plain$b < 8L, plain$b, a %% 8L))
  last <- polled(x, "compact")
  expect_true(has_feature(last$bytes, "contexts"))
  for (at in spread(last$polls, 12L))
    expect_identical(ending(x, "compact", at), "interrupted")
})

test_that("a prediction trial polls without counting its work as written bytes", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()[c("fit", "data", "held")]
  for (match in c(TRUE, FALSE)) {
    if (!match)
      x$held$value[nrow(x$held)] <- x$held$value[nrow(x$held)] + 1
    Sys.setenv(RWS_PREDICTIONS = "1")
    with <- polled(x, "compact")
    Sys.setenv(RWS_PREDICTIONS = "0")
    without <- polled(x, "compact")
    expect_identical(has_feature(with$bytes, "predictions"), match)
    expect_gt(with$polls, without$polls)
    # Both writes count the bytes fed to the block compressor, including
    # metadata. Only replay accounts for the doubles outside those blocks.
    outside <- function(result) result$counted - sum(written_blocks(result$bytes)$size)
    expect_identical(outside(with) - outside(without), if (match) 8 * nrow(x$held) else 0)
  }
})

test_that("a missing mapped string source is checked once per predictor", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_CONTEXTS = "0")
  set.seed(719)
  n <- 4100L
  d <- data.frame(a = rnorm(n), b = rnorm(n), unit = sample(letters[1:3], n, TRUE), stringsAsFactors = FALSE)
  rows <- sample.int(n)
  d$other <- d$unit
  d$other[rows[n]] <- "x"
  held <- d[rows, ]
  row.names(held) <- NULL
  # Both names have the same data in held. The map for other misses
  # at the last row, but unit matches and supplies a nonzero term.
  held$other <- held$unit
  held$value <- held$a * 0.17 - held$b * 0.27 + (held$unit == "b") * 2.8
  held <- held[c("a", "b", "value", "other", "unit")]
  polls <- function(k) {
    absent <- setNames(rep(1, k), paste0("other", seq_len(k)))
    fit <- list(coefficients = c(a = 0.17, b = -0.27, absent, unitb = 2.8))
    obj <- list(fit, d, held)
    result <- polled(obj, "compact")
    expect_true(has_feature(result$bytes, "row_maps"))
    expect_true(has_feature(result$bytes, "predictions"))
    expect_true(identical(rws_unserialize(result$bytes), obj, num.eq = FALSE, single.NA = FALSE))
    result$polls
  }
  # One poll per additional level for its sample. Rechecking the
  # whole map for each one would add another 59.
  expect_lt(polls(60L) - polls(1L), 90)
})

test_that("absent levels share a sample budget across fits", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_CONTEXTS = "0", RWS_COLUMN_ORDER = "0")
  set.seed(721)
  n <- 1200L
  earlier <- lapply(seq_len(32L), function(i) {
    data.frame(unit = rep(letters[i %% 26L + 1L], n), id = i, stringsAsFactors = FALSE)
  })
  # The candidate precedes its string predictor. Every earlier unit
  # column has shorter labels than any of the 64 absent suffixes.
  held <- data.frame(value = runif(n), unit = rep("z", n), stringsAsFactors = FALSE)
  polls <- function(k) {
    fits <- lapply(seq_len(k), function(i) {
      list(coefficients = setNames(rep(i + 0.5, 64L), paste0("unitabsent", seq_len(64L))))
    })
    obj <- c(earlier, fits, list(held))
    result <- polled(obj, "compact")
    expect_true(identical(rws_unserialize(result$bytes), obj, num.eq = FALSE, single.NA = FALSE))
    result$polls
  }
  # Even on 32-bit R the first fit can exhaust the budget. Each
  # additional fit would otherwise add 32 * 64 sample polls.
  one <- polls(1L)
  expect_gt(one, polls(0L))
  expect_lt(polls(16L) - one, 128)
})

test_that("a losing replay rules out equally costly fits before checking every row", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_DERIVED = "0")
  unused <- paste0("v", 1:63)
  g <- factor(rep("a", 8192L), levels = c("a", unused))
  d <- data.frame(g = g, value = 1.3)
  polls <- function(k) {
    fits <- lapply(seq_len(k), function(i) {
      slopes <- setNames(rep(i + 0.5, 63L), paste0("g", unused))
      list(coefficients = c("(Intercept)" = 1.3, slopes))
    })
    obj <- c(fits, list(d))
    result <- polled(obj, "compact")
    expect_false(has_feature(result$bytes, "predictions"))
    expect_true(identical(rws_unserialize(result$bytes), obj, num.eq = FALSE, single.NA = FALSE))
    result$polls
  }
  # Each additional full verification would poll at least 32 times.
  expect_lt(polls(16L) - polls(1L), 32)
})

test_that("what a write counts as written does not depend on how it is written", {
  # An R whose interrupt flags rws cannot find is asked for an interrupt
  # each time the count has come to 16 MiB: see rws_writer_look().
  counts <- function(x, mode, switch) {
    scope_envvars(compression_switches)
    with <- polled(x, mode)
    do.call(Sys.setenv, setNames(list("0"), switch))
    without <- polled(x, mode)
    expect_lt(length(with$bytes), length(without$bytes))
    c(with$counted, without$counted)
  }

  # columns of labels that a key gives most of
  set.seed(476)
  n <- 2^16
  key <- sample.int(40L, n, TRUE) - 1L
  labels <- c("north", "south", "east", "west", "up")
  other <- ifelse(runif(n) < 0.05, sample.int(5L, n, TRUE), key %% 5L + 1L)
  coded <- counts(data.frame(key = key, label = labels[other], stringsAsFactors = FALSE), "compact", "RWS_CONTEXTS")
  expect_false(min(coded) < 8 * n)
  expect_lt(abs(diff(coded)), n / 8)

  skip_if_not(computes_glm())
  eta <- (key %% 97L + 3) / 8
  y <- key %% 13L
  fitted <- 1 / eta
  fit <- c(
    list(linear.predictors = eta, y = y, fitted.values = fitted, residuals = (y - fitted) / -(1 / (eta * eta))),
    setNames(as.list(seq_len(12L)), sprintf("x%d", 1:12))
  )
  for (mode in c("balanced", "compact")) {
    computed <- counts(fit, mode, "RWS_GLM")
    expect_false(min(computed) < 28 * n)
    expect_lt(abs(diff(computed)), n / 8)
  }
})

test_that("a search for a row map looks for an interrupt", {
  skip_if(under_valgrind(), "too slow")
  # What looks a search takes that finds no map, and so leaves the bytes
  # as they are without it.
  extra <- function(x) {
    scope_compression_test(RWS_ROW_MAPS = 1)
    with <- polled(x, "balanced")
    Sys.setenv(RWS_ROW_MAPS = "0")
    without <- polled(x, "balanced")
    expect_identical(with$bytes, without$bytes)
    with$polls - without$polls
  }
  set.seed(762)
  frame <- function(n) {
    id <- sample.int(n)
    data.frame(id = id, group = id %% 7L)
  }

  # The first row of an unrelated table is looked for in each set of
  # alternate columns, in every row of the source.
  other <- data.frame(a = -sample.int(524289L), b = rnorm(524289L))
  expect_gt(extra(list(other, data.frame(a = sample.int(4096L), b = rnorm(4096L)))), 9)

  # A shuffle with a row edited in each column fails every pass over
  # the fingerprints, which are too few for a look at the first row.
  d <- frame(65536L)
  sub <- d[sample.int(nrow(d)), ]
  row.names(sub) <- NULL
  sub$id[2L] <- 0L
  sub$group[3L] <- 99L
  expect_gt(extra(list(d, sub)), 0)

  # A table too large for a lookup table is gone through in order, here
  # to its last row.
  d <- frame(4194306L)
  sub <- d[seq(1L, nrow(d), 2L), ]
  row.names(sub) <- NULL
  sub$id[nrow(sub)] <- 0L
  expect_gt(extra(list(d, sub)), 32)
})

test_that("a second table is looked at only once the first lacks the rows", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(762)
  # The larger table has fewer of the names, and comes second. Written
  # after the selection it is no source of it, and takes as many looks.
  other <- data.frame(a = -sample.int(524289L), b = rnorm(524289L))
  d <- data.frame(a = sample.int(4096L), b = rnorm(4096L), c = rnorm(4096L))
  sub <- d[-7L, ]
  row.names(sub) <- NULL
  looks <- function(sub) {
    between <- polled(list(d, other, sub), "balanced")
    after <- polled(list(d, sub, other), "balanced")
    expect_true(has_row_map(between$bytes))
    expect_true(has_row_map(after$bytes))
    between$polls - after$polls
  }
  expect_identical(looks(sub), 0)

  # An edit spoils the columns of the first table together, and its
  # alternate columns come after all those of the second.
  sub$c[5L] <- 0
  expect_gt(looks(sub), 9)
})
