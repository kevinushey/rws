source("fixtures/values.R", local = TRUE)

test_that("doubles that are floats are written as 32-bit keys without changing bits", {
  # A one-column row dictionary saves more on a series whose values
  # repeat far apart. These tests read the vector's own blocks.
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(380)
  # The floats nearest hundredths of a slowly changing series, as a
  # float32 grid holds them. Two full blocks and a short final one.
  n <- 65536L + 1024L
  x <- as_float32(round(280 + cumsum(rnorm(n, 0, 0.3)), 2))
  x[1:8] <- c(-0, NaN, -NaN, Inf, -Inf, 2^-149, -2^-130, 2^-126)
  x[c(40000, 40001)] <- NA
  x[65537] <- (2 - 2^-23) * 2^127
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_FLOAT32 = 0)
    before <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_FLOAT32")
    after <- rws_serialize(x, mode)
    expect_lt(length(after), length(before))
    expect_false(has_feature(before, "float32"))
    expect_true(has_feature(after, "float32"))
    expect_true(identical(after, written_bytes(x, mode)))
    blocks <- written_blocks(after)
    float32 <- blocks$filter == "float32"
    expect_identical(sum(float32), 3L)
    if (mode == "balanced")
      expect_identical(as.integer(after[blocks$payload[float32]]), rep(1L, 3))
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(after), raw())))
  }
  expect_false(has_feature(rws_serialize(x, "fast"), "float32"))

  bytes <- rws_serialize(x, TRUE)
  blocks <- written_blocks(bytes)
  float32 <- blocks$filter == "float32"
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(stats[["float32_blocks"]], as.double(sum(float32)))
  expect_identical(stats[["float32_bytes"]], as.double(sum(blocks$written[float32])))

  # Two doubles that are not floats leave nothing to stand for one of them.
  y <- x[1:32768]
  y[c(10, 20)] <- c(NA, 0.1)
  expect_false(has_feature(rws_serialize(y, "compact"), "float32"))
  expect_true(identical(writeBin(y, raw()), writeBin(rws_unserialize(rws_serialize(y, "compact")), raw())))

  # The float whose key is reserved is itself the one exception.
  reserved <- readBin(as.raw(c(0, 0, 0, 0xe0, 0xff, 0xff, 0xff, 0x7f)), "double", 1L, endian = "little")
  z <- x[1:32768]
  z[c(10, 20)] <- reserved
  bytes <- rws_serialize(z, "compact")
  expect_true(has_feature(bytes, "float32"))
  expect_true(identical(writeBin(z, raw()), writeBin(rws_unserialize(bytes), raw())))
  z[30] <- NA
  bytes <- rws_serialize(z, "compact")
  expect_false(has_feature(bytes, "float32"))
  expect_true(identical(writeBin(z, raw()), writeBin(rws_unserialize(bytes), raw())))

  # The initial exception pattern is also a possible input. Its first
  # occurrence after the scalar prefix must claim the reserved code
  # before a different exception arrives in the next group.
  z <- x[1:32768]
  z[33L] <- reserved
  z[65L] <- NA_real_
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(z, mode)
    expect_false(has_feature(bytes, "float32"))
    expect_true(identical(writeBin(z, raw()), writeBin(rws_unserialize(bytes), raw())))
  }
})

test_that("a double is a float only when narrowing loses no bit", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(380)
  x <- as_float32(round(280 + cumsum(rnorm(32768, 0, 0.3)), 2))
  x[10] <- NA

  # The smallest double differs from zero in the low word alone.
  subnormal <- readBin(as.raw(c(1, 0, 0, 0, 0, 0, 0, 0)), "double", 1L, endian = "little")

  # Around the ends of the float range and of its subnormals, where
  # narrowing drops different numbers of bits.
  cases <- list(
    list(subnormal, FALSE),
    list(3 * 2^-149, TRUE),
    list(-3 * 2^-149, TRUE),
    list(3 * 2^-150, FALSE),
    list(2^-150, FALSE),
    list(2^-149 * (1 + 2^-52), FALSE),
    list(2^-126 - 2^-149, TRUE),
    list(2^-126 + 2^-149, TRUE),
    list(2^-126 + 2^-150, FALSE),
    list(1 + 2^-23, TRUE),
    list(1 + 2^-24, FALSE),
    list(1 + 2^-52, FALSE),
    list(2^-127 * 3, TRUE),
    list(2^128, FALSE),
    list(-(2 - 2^-24) * 2^127, FALSE),
    list(-Inf, TRUE)
  )
  for (case in cases) {
    value <- case[[1]]
    float <- case[[2]]
    expect_identical(identical(writeBin(as_float32(value), raw()), writeBin(value, raw())), float)

    # NA in the first group has already taken the reserved code.
    # Put the value in the next group to exercise the group check.
    y <- x
    y[52] <- value
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(y, mode)
      expect_identical(has_feature(bytes, "float32"), float)
      expect_true(identical(writeBin(y, raw()), writeBin(rws_unserialize(bytes), raw())))
    }
  }
})

test_that("compact mode alone writes the keys when they are smaller", {
  scope_envvars(compression_switches)
  # Values that jump within a narrow range, as when time is the fastest
  # dimension of a grid.
  x <- fixture_float32()[[2]]
  methods <- list()
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    blocks <- written_blocks(bytes)
    methods[[mode]] <- as.integer(bytes[blocks$payload[blocks$filter == "float32"]])
    expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
  }
  expect_identical(methods$compact, 0L)
  expect_false(0L %in% methods$balanced)
})

test_that("a block that starts at zero takes differences in both modes", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(383)
  x <- as_float32(round(cumsum(rnorm(32768, 0, 2)), 2))
  # After -0 the difference to the missing key would itself use the
  # reserved code. Only differences to real keys can rule out method 1.
  for (start in list(0, c(NA, 0), c(NA, -0), c(-0, NA_real_))) {
    x[seq_along(start)] <- start
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      blocks <- written_blocks(bytes)
      expect_identical(as.integer(bytes[blocks$payload[blocks$filter == "float32"]]), 1L)
      expect_true(identical(writeBin(x, raw()), writeBin(rws_unserialize(bytes), raw())))
    }
  }

  # Each byte plane has its own frame: one frame for all four planes
  # was worse on real grids, though readers accept it.
  expect_identical(zstd_frames(x), 4L)
})

test_that("float32 blocks are rejected when their header or payload is invalid", {
  scope_envvars(compression_switches)
  set.seed(381)
  x <- as_float32(round(280 + cumsum(rnorm(32768, 0, 0.3)), 2))
  x[100] <- NA
  after <- rws_serialize(x, "compact")
  blocks <- written_blocks(after)
  at <- blocks$payload[blocks$filter == "float32"][1L]
  start <- length(file_header(after)) + 1L + sum(blocks$written[blocks$payload < at])
  method <- varint_at(after, start)[2]
  expect_identical(after[method], as.raw(0xb0))

  bad <- after
  bad[at] <- as.raw(2L)
  expect_error(rws_unserialize(redigest(bad)), "invalid float32 block")
  # Only a double that is no other float can stand for the reserved code.
  bad <- after
  bad[at + 1:8] <- writeBin(1, raw(), endian = "little")
  expect_error(rws_unserialize(redigest(bad)), "invalid float32 block")
  bad <- after
  bad[at + 9L] <- as.raw(0L)
  expect_error(rws_unserialize(redigest(bad)), "invalid float32 frame")

  # Development builds wrote XOR blocks with this tag and bit, always
  # compressed with Zstandard (#368).
  bad <- after
  bad[method] <- as.raw(0xb1)
  expect_error(rws_unserialize(redigest(bad)), "invalid stored filter block")
  bad <- set_features(after, "float32", value = FALSE)
  expect_error(rws_unserialize(redigest(bad)), "unknown block filter")
})

test_that("doubles that are not all floats are written as before", {
  scope_envvars(compression_switches)
  set.seed(382)
  # Halves and whole numbers are floats too, but pack better.
  for (x in list(runif(40000), rnorm(40000), as.double(1:40000), (1:40000) / 2)) {
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_FLOAT32 = 0)
      before <- rws_serialize(x, mode)
      Sys.unsetenv("RWS_FLOAT32")
      expect_true(identical(before, rws_serialize(x, mode)))
    }
  }
})

test_that("float32 blocks decode known codes in little-endian planes", {
  # The keys of -1, -0, +0, +1, 2^-149 and Inf are 407fffff, 7fffffff,
  # 80000000, bf800000, 80000001 and ff800000. NA takes ffffffff, and all
  # following elements are +1. Differences start from the key of +0.
  # Construct both methods' codes independently of the writer.
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "float32")
  expected <- c(-1, -0, 0, 1, NA, 2^-149, Inf, rep(1, 121))
  check <- function(method, words, frames) {
    codes <- matrix(raw(512), nrow = 128)
    for (i in seq_along(words)) {
      starts <- seq.int(7L, 1L, -2L)
      codes[i, ] <- as.raw(strtoi(substring(words[i], starts, starts + 1L), 16L))
    }
    planes <- if (frames == 4) lapply(1:4, function(j) zstd_frame(codes[, j])) else list(zstd_frame(as.vector(codes)))
    payload <- c(as.raw(method), writeBin(NA_real_, raw(), endian = "little"), do.call(c, planes))
    bytes <- with_digest(c(
      header,
      as.raw(c(3, 0, 0x8d)), varints(128),
      varints(1024), as.raw(0xb0), varints(length(payload)), payload,
      as.raw(c(1, 0, 31))
    ))
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(expected, raw()))
  }
  keys <- c("407fffff", "7fffffff", "80000000", "bf800000", "ffffffff", "80000001", "ff800000", rep("bf800000", 121))
  check(0, keys, 4)
  check(0, keys, 1)
  check(1, c(
    "7f000001", "7f000000", "00000002", "7f000000", "ffffffff", "7efffffd", "fefffffe", "7fffffff"
  ), 4)
})

# Hundredths as a float32 grid holds them, which jump along the first
# dimension and change by 'steps' along each later one, as when time is
# the fastest dimension of a temperature grid.
float32_grid <- function(dims, steps) {
  hundredths <- 28000 + sample(-500:500, dims[1], TRUE)
  for (j in seq_along(steps))
    hundredths <- outer(hundredths, steps[j] * seq_len(dims[j + 1L]), "+")
  hundredths <- hundredths + sample(-2:2, prod(dims), TRUE)
  array(as_float32(as.vector(hundredths) / 100), dims)
}

float32_strides <- function(bytes) {
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "float32"]
  methods <- as.integer(bytes[at])
  vapply(seq_along(at), function(i) {
    if (methods[i] != 2L)
      return(-methods[i])
    readBin(bytes[at[i] + 9:12], "integer", 1L, endian = "little")
  }, integer(1))
}

# A stream of one double vector of 'n' elements in a stored float32 block.
float32_stream <- function(header, payload, n) {
  with_digest(c(
    header,
    as.raw(c(3, 0, 0x8d)), varints(n),
    varints(8L * n), as.raw(0xb0), varints(length(payload)), payload,
    as.raw(c(1, 0, 31))
  ))
}

test_that("arrays take differences a stride back where a later dimension changes less", {
  scope_envvars(compression_switches)
  set.seed(384)
  # Two blocks, the second short. The element 40 after a missing value
  # differs from the key before that value.
  x <- float32_grid(c(40L, 64L, 16L), c(3, 40))
  x[c(3, 43, 1000)] <- NA
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_FLOAT32_STRIDES = 0)
    before <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_FLOAT32_STRIDES")
    after <- rws_serialize(x, mode)
    expect_lt(length(after), 0.8 * length(before))
    expect_false(has_feature(before, "float32_strides"))
    expect_true(has_feature(after, "float32_strides"))
    expect_true(identical(after, written_bytes(x, mode)))
    expect_identical(float32_strides(after), c(40L, 40L))
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
  }

  # Strides do not need the matrix layouts, which also look up `dim`.
  Sys.setenv(RWS_MATRIX_ROWS = 0, RWS_TRANSPOSE = 0)
  expect_identical(float32_strides(rws_serialize(x, "balanced")), c(40L, 40L))
  Sys.unsetenv(c("RWS_MATRIX_ROWS", "RWS_TRANSPOSE"))

  # Keys 2^31 apart take the reserved code as a difference. Where only
  # the sampled stride meets them, balanced mode takes the differences
  # from the previous key instead. Rows in small steps let those win.
  hundredths <- outer(28000 + cumsum(sample(-20:20, 64L, TRUE)), seq_len(480L), "+")
  y <- matrix(as_float32((as.vector(hundredths) + sample(-2:2, 64L * 480L, TRUE)) / 100), 64L)
  expect_identical(float32_strides(rws_serialize(y, "balanced")), 64L)

  # Both methods must reject a collision before the stride begins.
  # The negative NaN with all float fraction bits set has key zero,
  # exactly 2^31 from the initial key of +0. The pair at 2 and 3
  # collides only when taking differences from the previous key.
  first <- y
  first[1L] <- readBin(as.raw(c(0, 0, 0, 0xe0, 0xff, 0xff, 0xff, 0xff)), "double", 1L, endian = "little")
  prefix <- y
  prefix[2:3] <- c(as_float32(-3.9999998), 1)
  for (z in list(first, prefix)) {
    bytes <- rws_serialize(z, "balanced")
    expect_false(has_feature(bytes, "float32"))
    expect_identical(writeBin(as.vector(rws_unserialize(bytes)), raw()), writeBin(as.vector(z), raw()))
  }

  # Only the strided candidate collides here.
  y[1L, 1L] <- as_float32(-3.9999998)
  y[1L, 2L] <- 1
  bytes <- rws_serialize(y, "balanced")
  expect_identical(float32_strides(bytes), -1L)
  expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))

  # Where the first dimension changes least, the sample declines every
  # stride, and nothing else is encoded. Without dimensions there are
  # no strides.
  for (y in list(aperm(x, c(2L, 1L, 3L)), as.vector(x))) {
    for (mode in c("balanced", "compact")) {
      Sys.setenv(RWS_FLOAT32_STRIDES = 0)
      before <- rws_serialize(y, mode)
      Sys.unsetenv("RWS_FLOAT32_STRIDES")
      expect_true(identical(rws_serialize(y, mode), before))
    }
  }
})

test_that("strides come from each later dimension with a neighbour in the block", {
  scope_envvars(compression_switches)
  set.seed(385)
  # The third dimension changes least; a leading dimension of one adds
  # no stride of its own.
  x <- float32_grid(c(8L, 8L, 600L), c(250, 2))
  expect_identical(float32_strides(rws_serialize(x, "balanced")), c(64L, 64L))
  dim(x) <- c(1L, 8L, 8L, 600L)
  expect_identical(float32_strides(rws_serialize(x, "balanced")), c(64L, 64L))

  # Trying every stride also finds the second where the sample would.
  Sys.setenv(RWS_FLOAT32_STRIDES = 1)
  expect_identical(float32_strides(rws_serialize(x, "balanced")), c(64L, 64L))
  Sys.unsetenv("RWS_FLOAT32_STRIDES")

  # Here the sample takes the stride with the smaller step, and trying
  # each finds a smaller one. Only balanced mode tries each with the
  # switch at 1; compact mode still samples.
  y <- float32_grid(c(8L, 8L, 400L), c(3, 40))
  balanced <- rws_serialize(y, "balanced")
  compact <- rws_serialize(y, "compact")
  Sys.setenv(RWS_FLOAT32_STRIDES = 1)
  expect_lt(length(rws_serialize(y, "balanced")), length(balanced))
  expect_true(identical(rws_serialize(y, "compact"), compact))
  Sys.unsetenv("RWS_FLOAT32_STRIDES")

  # A final block shorter than the stride differs from the previous key,
  # whether strides are sampled or all tried. Its values are a series in
  # small steps, so that a float32 block wins it.
  y <- float32_grid(c(2000L, 17L), 3)
  y[, 17L] <- as_float32(round(280 + cumsum(rnorm(2000L, 0, 0.03)), 2))
  for (strides in c("1", "")) {
    Sys.setenv(RWS_FLOAT32_STRIDES = strides)
    bytes <- rws_serialize(y, "balanced")
    expect_identical(float32_strides(bytes), c(2000L, -1L))
    expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))
  }
  Sys.unsetenv("RWS_FLOAT32_STRIDES")

  # Every later dimension has a stride, however many come before the
  # one that changes least.
  y <- float32_grid(c(2L, 2L, 2L, 2L, 2L, 512L), c(300, 300, 300, 300, 1))
  for (strides in c("", "1")) {
    Sys.setenv(RWS_FLOAT32_STRIDES = strides)
    bytes <- rws_serialize(y, "balanced")
    expect_identical(float32_strides(bytes), 32L)
    expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))
  }
  Sys.unsetenv("RWS_FLOAT32_STRIDES")

  # A stride as long as a block leaves no neighbour in it, and the
  # reader would reject one.
  z <- float32_grid(c(32768L, 2L), 3)
  Sys.setenv(RWS_FLOAT32_STRIDES = 0)
  before <- rws_serialize(z, "balanced")
  Sys.unsetenv("RWS_FLOAT32_STRIDES")
  expect_true(identical(rws_serialize(z, "balanced"), before))
})

test_that("a dim kept as a compact sequence gives the strides a plain one does", {
  scope_envvars(compression_switches)
  set.seed(394)
  # R keeps a range given as dimensions as a compact sequence.
  x <- float32_grid(30:32, c(3, 40))
  skip_if_not(is_altrep(dim(x)))
  y <- x
  dim(y) <- c(30L, 31L, 32L)
  expect_false(is_altrep(dim(y)))
  for (mode in c("balanced", "compact")) {
    strides <- float32_strides(rws_serialize(y, mode))
    expect_identical(strides, 30L)
    bytes <- rws_serialize(x, mode)
    expect_identical(float32_strides(bytes), strides)
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  }

  # Reading the array back makes a sequence that has not been expanded,
  # and the writer reads its extents without expanding it. identical()
  # would expand it, so it comes last.
  z <- rws_unserialize(rws_serialize(x))
  expect_true(unexpanded_sequence(dim(z)))
  bytes <- rws_serialize(z, "balanced")
  expect_true(unexpanded_sequence(dim(z)))
  expect_identical(float32_strides(bytes), 30L)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("float32 stride blocks are rejected when their stride or feature is invalid", {
  scope_envvars(compression_switches)
  set.seed(386)
  x <- float32_grid(c(16L, 64L, 4L), c(3, 40))
  after <- rws_serialize(x, "balanced")
  blocks <- written_blocks(after)
  at <- blocks$payload[blocks$filter == "float32"]
  expect_identical(float32_strides(after), 16L)

  for (stride in c(0L, 1L, length(x), length(x) + 1L)) {
    bad <- after
    bad[at + 9:12] <- writeBin(stride, raw(), endian = "little")
    expect_error(rws_unserialize(redigest(bad)), "invalid float32 block")
  }
  bad <- after
  bad[at + 9:12] <- writeBin(length(x) - 1L, raw(), endian = "little")
  expect_error(rws_unserialize(redigest(bad)), NA)

  # Without bit 20 the method is unknown.
  bad <- set_features(after, "float32_strides", value = FALSE)
  expect_error(rws_unserialize(redigest(bad)), "invalid float32 block")
  bad <- after
  bad[at] <- as.raw(3L)
  expect_error(rws_unserialize(redigest(bad)), "invalid float32 block")
})

test_that("float32 stride blocks decode known codes", {
  # With a stride of 4 the keys of 1, 2, NA, 1 differ from the previous
  # key, starting from the key of +0; NA leaves the key of 2 in its
  # place. The rest differ from the key four back: 2 from 1, 2 from 2,
  # 1 from the key of 2 that NA left, -1 from 1. Then all repeat.
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "float32", "float32_strides")
  expected <- c(1, 2, NA, 1, rep(c(2, 2, 1, -1), 31))
  words <- c("7f000000", "01000000", "ffffffff", "00ffffff", "01000000", "00000000", "00ffffff", "fe000001", rep("00000000", 120))
  codes <- matrix(raw(512), nrow = 128)
  for (i in seq_along(words)) {
    starts <- seq.int(7L, 1L, -2L)
    codes[i, ] <- as.raw(strtoi(substring(words[i], starts, starts + 1L), 16L))
  }
  planes <- lapply(1:4, function(j) zstd_frame(codes[, j]))
  payload <- c(
    as.raw(2), writeBin(NA_real_, raw(), endian = "little"), writeBin(4L, raw(), endian = "little"),
    do.call(c, planes)
  )
  expect_identical(writeBin(rws_unserialize(float32_stream(header, payload, 128L)), raw()), writeBin(expected, raw()))

  # With its stride but no frames, the block is too short.
  expect_error(rws_unserialize(float32_stream(header, payload[1:13], 128L)), "invalid float32 block")
})

test_that("float32 groups match both words of the block's exception", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(543)
  x <- float32_grid(c(73L, 113L), 3)
  # The second group introduces the exception. It recurs in the next
  # group alongside signed zeros and at the end of a short tail.
  x[c(33L, 64L, 65L, 96L, length(x))] <- 0.1
  x[70:74] <- c(0, -0, -1.5, 2^-126, (2 - 2^-23) * 2^127)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(x, mode)
    expect_identical(float32_strides(bytes), 73L)
    expect_identical(writeBin(as.vector(rws_unserialize(bytes)), raw()), writeBin(as.vector(x), raw()))

    # Change just the high word, then just the low word. Neither
    # value may borrow the code for 0.1.
    for (other in c(-0.1, 0.1 + 2^-56)) {
      y <- x
      y[96L] <- other
      expect_false(has_feature(rws_serialize(y, mode), "float32"))
    }
  }
})

test_that("strided float32 groups preserve exceptional values and the preceding key", {
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(542)
  for (stride in c(31L, 32L, 33L, 73L)) {
    x <- float32_grid(c(stride, 200L), 3)
    x[seq(1L, length(x), by = stride)] <- -x[seq(1L, length(x), by = stride)]
    check <- function(y) {
      bytes <- rws_serialize(y, "balanced")
      expect_identical(float32_strides(bytes), stride)
      expect_identical(writeBin(as.vector(rws_unserialize(bytes)), raw()), writeBin(as.vector(y), raw()))
    }
    check(x)

    # A missing first value in the second group leaves the last key
    # of the first group as predictor one stride later. An exception
    # at the other end requires replaying the whole group.
    for (value in list(NA_real_, -0, 2^-149, -Inf, NaN)) {
      y <- x
      y[stride + 33L] <- value
      check(y)
      y <- x
      y[stride + 64L] <- value
      check(y)
    }
  }
})
