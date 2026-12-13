# Each experiment is independent. Leave the calling environment intact.
column_test <- function(code) {
  switches <- c(
    "RWS_GROUP", "RWS_LINEAR", "RWS_RADIX", "RWS_ALIGN", "RWS_PREDICT",
    "RWS_DELTA", "RWS_PATCHES", "RWS_PALETTE", "RWS_XOR64",
    "RWS_LARGE_DICTIONARIES", "RWS_DEDUP_PAYLOADS"
  )
  old <- Sys.getenv(switches, unset = NA_character_)
  on.exit({
    Sys.unsetenv(switches)
    if (any(!is.na(old)))
      do.call(Sys.setenv, as.list(old[!is.na(old)]))
  })
  Sys.unsetenv(switches)
  force(code)
}

column_headers <- function(bytes) {
  blocks <- written_blocks(bytes)
  blocks$payload[blocks$filter == "column"]
}

check_column <- function(x, option, stat, methods = NULL) {
  if (is.null(methods))
    methods <- switch(stat, grouped = 0:1, linear = 2L, radix = 3:5)
  enable <- function() do.call(Sys.setenv, as.list(setNames("1", option)))
  compare <- function(mode) {
    Sys.unsetenv(option)
    before <- rws_serialize(x, mode)
    enable()
    bytes <- rws_serialize(x, mode)
    expect_lt(length(bytes), length(before))
    expect_true(bitwAnd(as.integer(bytes[11]), 32L) != 0L)
    expect_true(any(as.integer(bytes[column_headers(bytes)]) %in% methods))
    expect_true(identical(bytes, written_bytes(x, mode)))
    Sys.unsetenv(option)
    y <- rws_unserialize(bytes)
    expect_true(identical(y, x, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    unmarked <- bytes
    unmarked[10:13] <- before[10:13]
    expect_error(rws_unserialize(unmarked), "unknown block filter")
    bytes
  }
  bytes <- compare(TRUE)
  compare("compact")
  enable()
  stats <- .Call(rws:::r_rws_diagnostics, x)
  Sys.unsetenv(option)
  blocks <- written_blocks(bytes)
  expect_gt(stats[[stat]], 0)
  expect_identical(sum(stats[c("grouped", "linear", "radix")]), stats[["column_blocks"]])
  expect_identical(sum(blocks$written[blocks$filter == "column"]), stats[["column_bytes"]])
  expect_identical(sum(stats[1:6]), as.numeric(length(bytes)))
  bytes
}

test_that("two earlier columns group numeric data and dictionary indices", {
  column_test({
    set.seed(117)
    n <- 131075L
    a <- sample.int(15L, n, TRUE)
    b <- sample.int(20L, n, TRUE)
    key <- a + 15L * (b - 1L)
    z <- runif(300L)[key]
    z[c(10, 15, 123, 32768, 65537, n)] <- c(pi, NA_real_, -0, NaN, Inf, -Inf)
    attr(z, "key") <- a
    text <- sprintf("item%d", key)
    bytes <- check_column(list(a, b, text), "RWS_GROUP", "grouped")
    at <- column_headers(bytes)
    expect_true(any(as.integer(bytes[at + 2L]) != 0L))
    # A dictionary enters the history one block at a time. Further
    # columns must see its original indices, even if they were grouped.
    check_column(list(letters[a], letters[b], z), "RWS_GROUP", "grouped")
    check_column(list(a, b, as.integer((key * 109L) %% 301L)), "RWS_GROUP", "grouped")

    Sys.setenv(RWS_GROUP = 1, RWS_PREDICT = 1, RWS_ALIGN = 1, RWS_DEDUP_PAYLOADS = 1)
    x <- list(a, b, text, a[], z, z, z[])
    path <- tempfile()
    on.exit(unlink(path), add = TRUE)
    rws_save(path, envir = list2env(list(x = x, z = z)), compress = TRUE)
    Sys.unsetenv(c("RWS_GROUP", "RWS_PREDICT", "RWS_ALIGN", "RWS_DEDUP_PAYLOADS"))
    out <- new.env()
    rws_load(path, envir = out)
    expect_true(identical(out$x, x, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out$x[[1]], attr(out$z, "key")))
    expect_true(same_object(out$x[[5]], out$z))
    expect_true(same_object(out$x[[5]], out$x[[6]]))
    expect_false(same_object(out$x[[5]], out$x[[7]]))
    expect_false(same_object(out$x[[1]], out$x[[4]]))
  })
})

test_that("grouped decimal differences consume exceptions in sorted order", {
  column_test({
    skip_if_not(packs_decimals())
    set.seed(121)
    key <- sample.int(32768L)
    key[2:6] <- c(233L, 111L, 115L, 45L, 1001L)
    y <- key / 100
    y[2:6] <- c(NA_real_, -0, NaN, pi, Inf)
    bytes <- check_column(list(key, y), "RWS_GROUP", "grouped", 1L)
    at <- column_headers(bytes)
    expect_length(at, 1L)
    expect_identical(bytes[at + 0:3], as.raw(c(1, 1, 0, 2)))
    expect_identical(readBin(bytes[at + 12:15], integer(), 1L), 5L)
  })
})

test_that("linear selection handles large offsets and ignores slopes that round to zero", {
  column_test({
    set.seed(122)
    b <- sample(0:1, 65536, TRUE)
    # The residual is zero modulo 2^32, even with a large key offset.
    bytes <- check_column(list(1073741824L + b, 4L * b), "RWS_LINEAR", "linear")
    at <- column_headers(bytes)
    expect_identical(readBin(bytes[at + 8:11], integer(), 1L), 4L * 65536L)

    # Both keys are perfectly correlated. Only the older one has a
    # nonzero coefficient at the precision of the header.
    y <- sample.int(4096L, 65536, TRUE)
    bytes <- check_column(list(y + 1L, y * 262144L, y), "RWS_LINEAR", "linear")
    expect_identical(bytes[column_headers(bytes) + 1L], as.raw(2))
  })
})

test_that("a reserved double residual discards an otherwise winning linear trial", {
  column_test({
    set.seed(123)
    key <- sample.int(32768L)
    key[2] <- 1L
    y <- as.double(key)
    bytes <- check_column(list(key, y), "RWS_LINEAR", "linear")
    expect_identical(readBin(bytes[column_headers(bytes) + 8:11], integer(), 1L), 65536L)

    # Row two is outside the sample. Its residual is now INT32_MIN,
    # whose zigzag code would be mistaken for a verbatim exception.
    y[2] <- -2147483647
    x <- list(key, y)
    before <- rws_serialize(x, TRUE)
    Sys.setenv(RWS_LINEAR = 1)
    after <- rws_serialize(x, TRUE)
    expect_true(identical(after, before))
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
  })
})

test_that("linear residuals preserve decimal exceptions and negative slopes", {
  column_test({
    set.seed(118)
    n <- 65536L
    a <- sample.int(50000L, n, TRUE)
    b <- -3L * a + sample(-2:2, n, TRUE)
    b[1:3] <- c(NA_integer_, -2147483647L, 2147483647L)
    bytes <- check_column(list(a, b), "RWS_LINEAR", "linear")
    expect_lt(readBin(bytes[column_headers(bytes)[1] + 8:11], integer(), 1L), 0)

    if (packs_decimals()) {
      x <- sample.int(30000L, n, TRUE) / 100
      y <- (round(x * 100) * 3 + sample(-2:2, n, TRUE)) / 100
      y[c(1L, 102L, 222L, 32768L, 32770L, 41111L)] <- c(NA_real_, NaN, pi, Inf, -Inf, -0)
      bytes <- check_column(list(x, y), "RWS_LINEAR", "linear")
      expect_true(any(bytes[column_headers(bytes) + 3L] == as.raw(2)))
    }
  })
})

test_that("mixed-radix transforms preserve large values, missing rows and differences", {
  column_test({
    set.seed(119)
    m <- 0:1439
    codes <- m %/% 60L * 100L + m %% 60L
    x <- rep_len(c(codes, 2400L), 65536L)
    x[100:102] <- c(NA_integer_, 2147483647L, 0L)
    check_column(x, "RWS_RADIX", "radix")
    i <- sample.int(1440L, 65536L, TRUE)
    j <- sample.int(1440L, 65536L, TRUE)
    bytes <- check_column(list(codes[i], codes[j], as.double(i - j)), "RWS_RADIX", "radix")
    expect_true(any(bytes[column_headers(bytes)] == as.raw(5)))

    for (bad in c(60L, 199L, -1L)) {
      z <- replace(x, length(x), bad)
      before <- rws_serialize(z, TRUE)
      Sys.setenv(RWS_RADIX = 1)
      expect_true(identical(rws_serialize(z, TRUE), before))
      Sys.unsetenv("RWS_RADIX")
    }
  })
})

test_that("column history is bounded and only emitted trials change the format", {
  column_test({
    set.seed(120)
    key <- sample.int(50000L, 524288L + 65536L, TRUE)
    x <- list(key, as.double(2L * key))
    bytes <- check_column(x, "RWS_LINEAR", "linear")
    starts <- vapply(column_headers(bytes), function(i) {
      readBin(bytes[i + 4:7], integer(), n = 1L)
    }, integer(1))
    expect_identical(starts, seq.int(0L, 524287L, by = 32768L))
    key <- key[1:4096]
    gap <- lapply(1:10, function(i) integer(1024 + i))
    kept <- c(list(key), gap[1:9], list(-key))
    lost <- c(list(key), gap, list(-key))
    bytes <- check_column(kept, "RWS_LINEAR", "linear")
    expect_identical(bytes[column_headers(bytes) + 1L], as.raw(10))
    base <- rws_serialize(lost, TRUE)
    old <- rws_serialize(x)
    noise <- runif(32768)
    plain <- rws_serialize(noise, TRUE)
    Sys.setenv(RWS_LINEAR = 1)
    expect_true(identical(rws_serialize(lost, TRUE), base))
    Sys.setenv(RWS_GROUP = 1, RWS_RADIX = 1)
    expect_true(identical(rws_serialize(x), old))
    expect_true(identical(rws_serialize(noise, TRUE), plain))
  })
})

test_that("column blocks have independent decoding examples and validate their headers", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[10:13] <- writeBin(8193L, raw())
  block <- function(method, keys = c(0, 0), columns = list(), real = FALSE,
                    exponent = 0, start = 0L, slope = 0L, exceptions = 0L,
                    frame = zstd_frame(raw(64))) {
    items <- raw()
    if (length(columns)) {
      items <- as.raw(c(0x91, length(columns) + 1L))
      for (x in columns) {
        tag <- if (is.integer(x)) 0x0c else 0x0d
        items <- c(items, as.raw(tag), varints(length(x)), writeBin(x, raw()))
      }
    }
    items <- c(items, as.raw(c(if (real) 0x8d else 0x8c, 16)))
    prefix <- c(varints(length(items)), as.raw(0), items)
    params <- writeBin(as.integer(c(start, slope, exceptions)), raw())
    payload <- c(as.raw(c(method, keys, exponent)), params, frame)
    tag <- if (real) c(varints(128), as.raw(0xf0)) else as.raw(c(64, 0xe0))
    c(header, prefix, tag, varints(length(payload)), payload, as.raw(c(1, 0, 31)))
  }

  # Stable signed order by (a, b) visits the fourth, second, third
  # and first positions in each quartet, in four runs.
  a <- rep(c(1L, -1L, 1L, -1L), 256)
  b <- rep(c(3L, 3L, 1L, 1L), 256)
  keys <- c(2, 1)
  frame <- zstd_frame(c(as.raw(1:16), raw(48)))
  bytes <- block(0, keys, list(a, b), frame = frame)
  expected <- c(13L, 5L, 9L, 1L) + rep(0:3, each = 4)
  expect_identical(rws_unserialize(bytes), list(a, b, expected))

  # A coefficient of 6400/65536 converts units of 1/1024 to hundredths.
  # The first residual is the marker for a verbatim negative zero.
  if (packs_decimals()) {
    x <- rep(c(0.25, -1.5), 512)
    planes <- rep(c(as.raw(255), raw(15)), 4)
    frame <- zstd_frame(c(planes, writeBin(-0, raw())))
    bytes <- block(2, c(1, 0), list(x), TRUE, 2, slope = 6400L, exceptions = 1L, frame = frame)
    expect_true(identical(rws_unserialize(bytes), list(x, replace(x[1:16], 1, -0)), num.eq = FALSE))
  }

  expect_identical(rws_unserialize(block(3)), integer(16))
  expect_error(rws_unserialize(block(6)), "invalid column transform")
  expect_error(rws_unserialize(block(0)), "invalid column keys")
  expect_error(rws_unserialize(block(1, c(11, 0), list(a))), "invalid column keys")
  expect_error(rws_unserialize(block(1, c(1, 1), list(a))), "invalid column keys")
  expect_error(rws_unserialize(block(1, keys, list(a, integer(1025)))), "unavailable column key")
  expect_error(rws_unserialize(block(1, keys, list(a, b), start = 1009L)), "unavailable column key")
  expect_error(rws_unserialize(block(1, keys, list(a, b), start = 524273L)), "invalid column offset")
  expect_error(rws_unserialize(block(2, c(1, 0), list(a))), "invalid column transform")
  expect_error(rws_unserialize(block(3, start = 1L)), "invalid mixed-radix block")
  expect_error(rws_unserialize(block(4, real = TRUE)), "invalid mixed-radix block")
  expect_error(rws_unserialize(block(5, keys, list(a, b))), "invalid mixed-radix key")
  expect_error(rws_unserialize(block(5, keys, list(as.double(a), b))), "unavailable column key")
  expect_error(rws_unserialize(block(3, frame = raw())), "short column header")
  expect_error(rws_unserialize(block(3, frame = raw(6))), "invalid column frame")
  frame <- zstd_frame(c(as.raw(1), raw(63)))
  expect_error(rws_unserialize(block(3, frame = frame)), "mixed-radix value out of range")
  frame <- zstd_frame(rep(as.raw(255), 64))
  expect_error(rws_unserialize(block(1, keys, list(a, b), TRUE, frame = frame)), "missing column exception")
  frame <- zstd_frame(raw(72))
  bytes <- block(1, keys, list(a, b), TRUE, exceptions = 1L, frame = frame)
  expect_error(rws_unserialize(bytes), "unused column exception")
})
