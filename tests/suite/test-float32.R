source("fixtures/values.R", local = TRUE)

test_that("doubles that are floats are written as 32-bit keys without changing bits", {
  # A one-column row dictionary saves more on a series whose values
  # repeat far apart. These tests read the vector's own blocks.
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_FLOAT32_LATTICE = 0)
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
  # Nor is a method past the last, with every float32 bit set.
  for (method in c(4L, 255L)) {
    bad <- set_features(after, "float32_lattice")
    bad[at] <- as.raw(method)
    expect_error(rws_unserialize(redigest(bad)), "invalid float32 block")
  }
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
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0, RWS_FLOAT32_LATTICE = 0)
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
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0, RWS_FLOAT32_LATTICE = 0)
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

# What each float32 block of 'bytes' has ahead of its frames: for a block
# on a lattice its places, strides and runs, and NULL for any other.
float32_lattices <- function(bytes) {
  blocks <- written_blocks(bytes)
  lapply(blocks$payload[blocks$filter == "float32"], function(at) {
    if (bytes[at] != as.raw(3L))
      return(NULL)

    n <- as.integer(bytes[at + 10L])
    runs <- at + 11L + 4L * n
    fields <- matrix(bytes[runs + seq_len(12L * as.integer(bytes[runs]))], 12L)
    list(
      places = as.integer(bytes[at + 9L]),
      strides = readBin(bytes[at + 10L + seq_len(4L * n)], "integer", n, endian = "little"),
      lengths = apply(fields[1:4, , drop = FALSE], 2L, readBin, what = "integer", endian = "little"),
      offsets = apply(fields[5:12, , drop = FALSE], 2L, readBin, what = "double", endian = "little")
    )
  })
}

# The strides of each float32 block of 'x', which comes back as it was.
lattice_strides <- function(x, mode = "balanced") {
  bytes <- rws_serialize(x, mode)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  lapply(float32_lattices(bytes), function(lattice) lattice$strides)
}

# Whether 'x' is written as it is without the lattice, in both modes.
lattice_unused <- function(x) {
  on.exit(Sys.unsetenv("RWS_FLOAT32_LATTICE"))
  for (mode in c("balanced", "compact")) {
    Sys.unsetenv("RWS_FLOAT32_LATTICE")
    bytes <- rws_serialize(x, mode)
    Sys.setenv(RWS_FLOAT32_LATTICE = 0)
    if (!identical(bytes, rws_serialize(x, mode)))
      return(FALSE)
    if (!identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
      stop("not read as it was written")
  }
  TRUE
}

# Tenths in an array of three or more dimensions that are the sum of a
# table over each pair of its first three, and of a number for each place
# along the later ones: the corners of a cell of the first three give an
# element exactly, and those of two do not.
lattice_grid <- function(dims) {
  index <- arrayInd(seq_len(prod(dims)), dims)
  k <- 2800L
  for (pair in list(1:2, 2:3, c(1L, 3L))) {
    table <- matrix(sample(-30:30, prod(dims[pair]), TRUE), dims[pair[1]])
    k <- k + table[index[, pair]]
  }
  if (length(dims) > 3L)
    k <- k + rep(sample(-300:300, prod(dims[-(1:3)]), TRUE), each = prod(dims[1:3]))
  array(as_float32(k / 10), dims)
}

# The whole numbers that differences from their predictions stand for, by
# the rule of tools/float32.md. A difference of NA is the reserved code.
lattice_numbers <- function(differences, strides) {
  k <- numeric(length(differences))
  for (i in seq_along(differences)) {
    before <- if (i > 1L) k[i - 1L] else 0
    s <- strides[cumsum(strides) < i]
    prediction <- before
    if (length(s) == 1L)
      prediction <- k[i - s]
    if (length(s) == 2L)
      prediction <- k[i - s[1]] + k[i - s[2]] - k[i - s[1] - s[2]]
    if (length(s) == 3L) {
      prediction <- k[i - s[1]] + k[i - s[2]] + k[i - s[3]] -
        k[i - s[1] - s[2]] - k[i - s[1] - s[3]] - k[i - s[2] - s[3]] + k[i - sum(s)]
    }
    k[i] <- if (is.na(differences[i])) before else prediction + differences[i]
  }
  k
}

# The payload of a lattice block. 'runs' has a row of length and offset
# for each run.
lattice_payload <- function(differences, places, strides, runs, special = NA_real_) {
  codes <- ifelse(differences >= 0, 2 * differences, -2 * differences - 1)
  codes[is.na(codes)] <- 2^32 - 1
  planes <- vapply(codes, function(code) as.raw((code %/% 256^(0:3)) %% 256), raw(4))
  c(
    as.raw(3L), writeBin(special, raw(), endian = "little"),
    as.raw(c(places, length(strides))), writeBin(as.integer(strides), raw(), endian = "little"),
    as.raw(nrow(runs)),
    unlist(lapply(seq_len(nrow(runs)), function(i) {
      c(writeBin(as.integer(runs[i, 1L]), raw(), endian = "little"), writeBin(runs[i, 2L], raw(), endian = "little"))
    })),
    unlist(lapply(1:4, function(j) zstd_frame(planes[j, ])))
  )
}

# Reads a lattice block of 128 differences, cut to 'keep' bytes if given.
read_lattice <- function(header, places = 1L, strides = c(1L, 4L), runs = rbind(c(100, 0), c(28, 2^-12)),
                         n = 128L, keep = NULL, differences = c(250, rep(0, 127)), special = NA_real_) {
  payload <- lattice_payload(differences, places, strides, runs, special)
  if (!is.null(keep))
    payload <- payload[seq_len(keep)]
  rws_unserialize(float32_stream(header, payload, n))
}

test_that("floats nearest to decimals are written as whole numbers", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches, RWS_MATRIX_ROWS = 0)
  set.seed(776)
  # Tenths of a slowly changing series, as a float32 file keeps them: two
  # full blocks and a short one, with missing values in two of them.
  n <- 65536L + 1024L
  x <- as_float32((2800L + cumsum(sample(-8:8, n, TRUE))) / 10)
  x[c(1, 5, 40000, 40001)] <- NA
  for (mode in c("balanced", "compact")) {
    Sys.setenv(RWS_FLOAT32_LATTICE = 0)
    before <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_FLOAT32_LATTICE")
    after <- rws_serialize(x, mode)
    expect_lt(length(after), 0.75 * length(before))
    expect_false(has_feature(before, "float32_lattice"))
    expect_true(has_feature(after, "float32") && has_feature(after, "float32_lattice"))
    expect_false(has_feature(after, "float32_strides"))
    expect_true(identical(after, written_bytes(x, mode)))
    expect_identical(
      float32_lattices(after),
      lapply(c(32768L, 32768L, 1024L), function(length) {
        list(places = 1L, strides = integer(), lengths = length, offsets = 0)
      })
    )
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
  }
  expect_false(has_feature(rws_serialize(x, "fast"), "float32"))

  # The counters of float32 blocks include these.
  bytes <- rws_serialize(x, TRUE)
  blocks <- written_blocks(bytes)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_identical(stats[["float32_blocks"]], 3)
  expect_identical(stats[["float32_bytes"]], as.double(sum(blocks$written[blocks$filter == "float32"])))

  # A double that is not a float takes the reserved code, whatever it is,
  # and the element after it is predicted from the one before it.
  y <- x
  y[c(1, 5, 40000, 40001)] <- 0.1
  bytes <- rws_serialize(y, "balanced")
  expect_identical(lengths(float32_lattices(bytes)), rep(4L, 3L))
  expect_identical(rws_unserialize(bytes), y)
  y[c(1, 5, 40000, 40001)] <- x[c(2, 6, 39999, 39999)]
  expect_lt(length(bytes), length(rws_serialize(y, "balanced")) + 64L)

  # Each number of places that a float of this size can tell apart, with
  # negative values, zero and powers of two among them.
  k <- cumsum(sample(-8:8, 40000L, TRUE))
  k[1:8] <- c(0L, 5L, -5L, 10L, 640L, -1280L, 1L, -1L)
  for (places in 1:5) {
    y <- as_float32(k / 10^places)
    bytes <- rws_serialize(y, "balanced")
    expect_identical(vapply(float32_lattices(bytes), function(lattice) lattice$places, 0L), rep(places, 2L))
    expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))
  }

  # Tenths with the odd hundredth among them, where the sample finds
  # none, are hundredths once there are too many to be runs of their own.
  y <- as_float32((2800L + cumsum(sample(-8:8, 32768L, TRUE))) / 10)
  odd <- 37L + 100L * 0:299
  y[odd] <- as_float32((28000L + sample(c(-7L, -3L, 3L, 7L), 300L, TRUE)) / 100)
  bytes <- rws_serialize(y, "balanced")
  lattice <- float32_lattices(bytes)[[1L]]
  expect_identical(lattice[c("places", "lengths", "offsets")], list(places = 2L, lengths = 32768L, offsets = 0))
  expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))
})

test_that("an offset holds over a run of elements", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  set.seed(777)
  # Slices of 40 by 16 that were each chopped to 2^-12 or not, as the
  # steps of #776 were, and some that are 2^-5 over.
  offsets <- rep(c(0, 0, 2^-12, 0, 2^-12, 2^-12, -2^-5, 0)[rep_len(1:8, 64L)], each = 640L)
  tenths <- 280L + sample(-40:40, 640L * 64L, TRUE)
  x <- array(as_float32((tenths - offsets) / 10), c(40L, 16L, 64L))
  for (mode in c("balanced", "compact")) {
    after <- rws_serialize(x, mode)
    Sys.setenv(RWS_FLOAT32_LATTICE = 0)
    before <- rws_serialize(x, mode)
    Sys.unsetenv("RWS_FLOAT32_LATTICE")
    expect_lt(length(after), 0.9 * length(before))
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))

    # The second block starts 128 elements into a slice.
    lattices <- float32_lattices(after)
    expect_length(lattices, 2L)
    for (i in 1:2) {
      runs <- rle(offsets[if (i == 1L) 1:32768 else 32769:40960])
      expect_identical(lattices[[i]]$places, 1L)
      expect_identical(lattices[[i]]$lengths, runs$lengths)
      expect_identical(lattices[[i]]$offsets, runs$values)
    }
  }

  # More runs than a block has room for leave it as it was.
  offsets <- rep(rep_len(c(0, 2^-12), 400L), each = 100L)
  y <- as_float32((280L + sample(-40:40, 40000L, TRUE) - offsets) / 10)
  expect_true(lattice_unused(y[1:32768]))
  bytes <- rws_serialize(y, "balanced")
  lattices <- Filter(length, float32_lattices(bytes))
  expect_length(lattices, 1L)
  expect_identical(lattices[[1L]]$lengths, c(32L, rep(100L, 72L)))
  expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))

  # An element off the lattice is a run of its own, with an offset of
  # 32 binary places at most.
  z <- as_float32((2800L + cumsum(sample(-8:8, 32768L, TRUE))) / 10)
  z[c(100, 20000)] <- as_float32(c(pi, 280.07))
  bytes <- rws_serialize(z, "balanced")
  lattice <- float32_lattices(bytes)[[1L]]
  expect_identical(lattice$lengths, c(99L, 1L, 19899L, 1L, 12768L))
  expect_identical(lattice$offsets[c(1, 3, 5)], c(0, 0, 0))
  # 280.07 is 0.3 short of 2801 tenths, to within what a float tells apart.
  expect_lt(abs(lattice$offsets[4] - 0.3), 5e-4)
  expect_identical(lattice$offsets[c(2, 4)] * 2^32, round(lattice$offsets[c(2, 4)] * 2^32))
  expect_true(identical(rws_unserialize(bytes), z, num.eq = FALSE, single.NA = FALSE))
})

test_that("an array predicts a whole number from its neighbours along each dimension", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  set.seed(778)

  # A cell of three dimensions, of two, and no neighbours without `dim`.
  x <- lattice_grid(c(40L, 16L, 64L))
  x[c(1, 2, 700, 40000)] <- NA
  for (mode in c("balanced", "compact"))
    expect_identical(lattice_strides(x, mode), list(c(1L, 40L, 640L), c(1L, 40L, 640L)))
  rows <- outer(cumsum(sample(-30:30, 40L, TRUE)), cumsum(sample(-30:30, 1024L, TRUE)), "+")
  y <- matrix(as_float32((2800L + as.vector(rows)) / 10), 40L)
  expect_identical(lattice_strides(y), list(c(1L, 40L), c(1L, 40L)))
  expect_identical(lattice_strides(as.vector(x)), list(integer(), integer()))

  # The first three distances are the ones looked at, and of those the
  # ones that leave a neighbour in the block.
  expect_identical(lattice_strides(lattice_grid(c(4L, 4L, 4L, 4L, 160L))), list(c(1L, 4L, 16L), c(1L, 4L, 16L)))
  # The last block is shorter than the distance between two slices.
  y <- lattice_grid(c(40L, 500L, 4L))
  expect_identical(vapply(lattice_strides(y), function(strides) 20000L %in% strides, NA), c(TRUE, TRUE, FALSE))

  # Rows that jump and columns that change little take the one distance.
  jumps <- sample(2000:3000, 64L) + sample(-3:3, 64L * 640L, TRUE)
  expect_identical(lattice_strides(matrix(as_float32(jumps / 10), 64L)), list(64L, 64L))

  # Without the strides of float32 blocks, there are no distances.
  Sys.setenv(RWS_FLOAT32_STRIDES = 0)
  expect_identical(lattice_strides(x), list(integer(), integer()))
})

test_that("blocks that are not on a lattice are written as before", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  set.seed(779)
  x <- as_float32((2800L + cumsum(sample(-8:8, 40000L, TRUE))) / 10)
  expect_false(lattice_unused(x))

  # The floats that no whole number and offset give, one in each block.
  for (value in list(-0, NaN, Inf, -Inf, 2^-149, 2^-126)) {
    y <- x
    y[c(100, 39000)] <- value
    expect_true(lattice_unused(y))
  }
  # More floats off every lattice than a block has runs for.
  y <- x[1:32768]
  y[37L + 100L * 0:299] <- as_float32(pi * 1:300)
  expect_true(lattice_unused(y))

  # Floats too large to tell tenths apart, and too large for a fraction.
  expect_true(lattice_unused(as_float32(2^20 + cumsum(sample(-8:8, 40000L, TRUE)) / 8)))
  expect_true(lattice_unused(as_float32(2^26 * (1 + sample.int(1000L, 40000L, TRUE)))))
  # Thirds, and a second double that is not a float.
  expect_true(lattice_unused(as_float32(cumsum(sample(-8:8, 40000L, TRUE)) / 3)))
  y <- x
  y[c(10, 20, 39000, 39001)] <- c(NA, 0.1, NA, 0.1)
  expect_true(lattice_unused(y))

  # A vector too short for a float32 block, and an array of which only
  # one block is off the lattice.
  expect_true(lattice_unused(x[1:500]))
  expect_false(lattice_unused(x[1:512]))
  y <- x
  y[100] <- -0
  bytes <- rws_serialize(y, "balanced")
  expect_identical(lengths(float32_lattices(bytes)), c(0L, 4L))
  expect_true(identical(rws_unserialize(bytes), y, num.eq = FALSE, single.NA = FALSE))

  # A lattice that is larger than the differences of the floats is not
  # kept: one number under 250 runs of two offsets is two floats in
  # turn, and the runs are most of what the lattice would store. The
  # same runs under numbers that change are worth their bytes.
  short <- rep(rep(c(0, 2^-12), 125L), each = 131L)
  y <- as_float32((2831 - short) / 10)
  expect_identical(length(unique(y)), 2L)
  expect_true(lattice_unused(y))
  y <- as_float32((2800L + cumsum(sample(-8:8, length(short), TRUE)) - short) / 10)
  expect_identical(lengths(float32_lattices(rws_serialize(y, "balanced"))[[1]][c("lengths", "offsets")]), c(lengths = 250L, offsets = 250L))

  # Near ties: steady steps of tenths are a few bytes either way, and
  # the differences have room to end their frames in.
  for (n in c(512L, 842L, 991L, 1840L)) {
    for (first in c(2557L, 12000L)) {
      y <- as_float32((first + seq_len(n) - 1L) / 10)
      for (mode in c("balanced", "compact")) {
        Sys.setenv(RWS_FLOAT32_LATTICE = 0)
        before <- length(rws_serialize(y, mode))
        Sys.unsetenv("RWS_FLOAT32_LATTICE")
        after <- rws_serialize(y, mode)
        expect_lte(length(after), before)
        expect_identical(rws_unserialize(after), y)
      }
    }
  }
})

test_that("a table's column that is smaller coded than as a lattice stays coded", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  set.seed(779)
  # Hundredths that repeat the row before them now and then. A column of
  # a table is coded from its contexts if that saves a margin on its
  # blocks. A lattice makes the blocks smaller, and where the coding is
  # smaller still but not by the margin, the column stays coded, as it
  # is without lattices.
  n <- 6000L
  sizes <- NULL
  for (levels in c(40L, 100L, 300L)) {
    for (keep in c(0, 0.3, 0.5, 0.7)) {
      k <- sample(100L + seq_len(levels), n, TRUE)
      same <- which(runif(n) < keep & seq_len(n) > 1L)
      for (i in same)
        k[i] <- k[i - 1L]
      x <- data.frame(id = seq_len(n), value = as_float32(k / 100))
      for (mode in c("balanced", "compact")) {
        Sys.setenv(RWS_FLOAT32_LATTICE = 0)
        before <- rws_serialize(x, mode)
        Sys.unsetenv("RWS_FLOAT32_LATTICE")
        after <- rws_serialize(x, mode)
        expect_lte(length(after), length(before))
        expect_identical(rws_unserialize(after), x)
        sizes <- rbind(sizes, data.frame(
          mode = mode,
          coded = has_feature(before, "contexts"),
          same = identical(before, after),
          lattice = has_feature(after, "float32_lattice")
        ))
      }
    }
  }

  # Both outcomes occur: columns that stay coded, to the byte, and coded
  # columns that a lattice takes because it is smaller.
  compact <- sizes[sizes$mode == "compact", ]
  expect_true(all(compact$coded))
  expect_true(sum(compact$same & !compact$lattice) >= 4L)
  expect_true(sum(!compact$same & compact$lattice) >= 2L)
})

test_that("a lattice that a palette beats has no say in whether a column is coded", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  set.seed(829)
  # A hundred numbers of one decimal, one draw in ten by a key. The margin
  # that the coding of a column has to save on its blocks allows for what
  # a lattice took off them, which is nothing where they are palettes.
  n <- 20000L
  for (keys in c(100L, 400L, 1500L)) {
    key <- sample(keys, n, TRUE)
    numbers <- sample(5000L, 100L)
    k <- ifelse(runif(n) < 0.9, sample(numbers, n, TRUE), numbers[1L + key %% 100L])
    x <- data.frame(key = key, value = as_float32(k / 10))
    after <- rws_serialize(x, "compact")
    expect_true("palette" %in% written_blocks(after)$filter)
    Sys.setenv(RWS_FLOAT32_LATTICE = 0)
    expect_identical(after, rws_serialize(x, "compact"))
    Sys.unsetenv("RWS_FLOAT32_LATTICE")
  }
})

test_that("lattice blocks decode known codes", {
  skip_if_not(packs_decimals())
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "float32", "float32_lattice")
  set.seed(780)
  differences <- c(250, sample(-3:3, 127L, TRUE))
  differences[c(3, 40, 41, 128)] <- NA

  # With strides of 1 and 4 and differences of zero, the first element is
  # 250, the next four repeat it, and each one after is the one before
  # plus the one four back less the one five back: 250 again.
  expect_identical(read_lattice(header), as_float32((250 - rep(c(0, 2^-12), c(100L, 28L))) / 10))

  # No strides, one, two and three, with the reserved code at the first
  # element too, against the rule written out in R.
  for (strides in list(integer(), 4L, c(1L, 4L), c(4L, 16L), c(1L, 2L, 4L), c(1L, 4L, 16L), c(2L, 30L, 95L))) {
    for (first in list(250, NA)) {
      differences[1] <- first
      k <- lattice_numbers(differences, strides)
      expected <- as_float32((k - rep(c(0, 2^-12), c(100L, 28L))) / 10)
      expected[is.na(differences)] <- NA
      read <- read_lattice(header, strides = strides, differences = differences)
      expect_true(identical(read, expected, num.eq = FALSE, single.NA = FALSE))
    }
  }

  # Every place, offsets of either sign, and numbers on both sides of zero.
  differences <- c(-40, sample(-3:3, 127L, TRUE))
  k <- lattice_numbers(differences, c(1L, 4L))
  for (places in 1:9) {
    runs <- rbind(c(1, -1), c(63, 0.5), c(63, -2^-32), c(1, 1))
    expected <- as_float32((k - rep(runs[, 2L], runs[, 1L])) / 10^places)
    read <- read_lattice(header, places = places, runs = runs, differences = differences)
    expect_true(identical(read, expected, num.eq = FALSE, single.NA = FALSE))
  }

  # A quotient halfway between two floats rounds to the even one, 1.5,
  # in a group of elements and after one. The product with the rounded
  # reciprocal of 10^5 is above halfway.
  runs <- rbind(c(161, -100000 * 2^-24))
  read <- read_lattice(header, places = 5L, strides = integer(), runs = runs, n = 161L, differences = c(150000, rep(0, 160)))
  expect_identical(read, rep(1.5, 161L))

  # A special double other than NA, which repeats the number before it
  # for the element a stride on.
  differences <- c(250, sample(-3:3, 127L, TRUE))
  differences[c(2, 3, 60, 128)] <- NA
  expected <- as_float32(lattice_numbers(differences, c(1L, 4L)) / 10)
  expected[is.na(differences)] <- 0.1
  read <- read_lattice(header, runs = rbind(c(128, 0)), differences = differences, special = 0.1)
  expect_identical(read, expected)

  # The floats nearest zero that the limits on an offset allow, and zero
  # itself, which is positive whichever side the offset is on.
  k <- c(0, 1, -1, rep(0, 125))
  runs <- rbind(c(1, 2^-32), c(1, 1), c(1, -1), c(62, -2^-32), c(63, 0))
  expected <- as_float32((k - rep(runs[, 2L], runs[, 1L])) / 1e9)
  expect_true(expected[1] < 0 && expected[4] > 0)
  expect_identical(1 / expected[2:3], c(Inf, Inf))
  read <- read_lattice(header, places = 9L, strides = integer(), runs = runs, differences = c(0, 1, -2, 1, rep(0, 124)))
  expect_true(identical(read, expected, num.eq = FALSE, single.NA = FALSE))

  # A number past 32 bits wraps, as a difference does.
  differences <- c(2^31 - 1, 1, rep(0, 126))
  read <- read_lattice(header, strides = integer(), runs = rbind(c(128, 0)), differences = differences)
  expect_identical(read, as_float32(c(2^31 - 1, rep(-2^31, 127L)) / 10))
})

test_that("a subnormal offset is rejected where subnormals are flushed to zero", {
  skip_if_not(packs_decimals())
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "float32", "float32_lattice")
  streams <- lapply(c(2^-1074, -2^-1023, 0), function(offset) {
    float32_stream(header, lattice_payload(c(250, rep(0, 127)), 1L, c(1L, 4L), rbind(c(128, offset))), 128L)
  })

  scope_flushed_subnormals()
  expect_error(rws_unserialize(streams[[1]]), "invalid float32 lattice")
  expect_error(rws_unserialize(streams[[2]]), "invalid float32 lattice")
  expect_identical(rws_unserialize(streams[[3]]), rep(25, 128L))
})

test_that("lattice blocks are rejected when their header, runs or feature is invalid", {
  skip_if_not(packs_decimals())
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "float32", "float32_lattice")
  expect_error(read_lattice(header), NA)

  for (places in c(0L, 10L, 255L))
    expect_error(read_lattice(header, places = places), "invalid float32 lattice")

  # Strides ascend from 1 to less than the number of elements, there are
  # three at most, and 1 alone is what no strides say.
  expect_error(read_lattice(header, strides = integer()), NA)
  expect_error(read_lattice(header, strides = c(4L, 127L)), NA)
  for (strides in list(0L, 1L, 128L, c(4L, 4L), c(4L, 1L), c(1L, 4L, 128L), c(1L, 2L, 4L, 8L), c(0L, 4L)))
    expect_error(read_lattice(header, strides = strides), "invalid float32 lattice")

  # Runs cover the elements exactly, none is empty, and each offset is
  # zero or from 2^-32 to 1 in size.
  expect_error(read_lattice(header, runs = rbind(c(128, 0))), NA)
  for (lengths in list(127, 129, c(100, 27), c(100, 29), c(0, 128), c(128, 0), c(2^31 - 1, 2^31 - 1)))
    expect_error(read_lattice(header, runs = cbind(lengths, 0)), "invalid float32 lattice")
  for (offset in c(NaN, NA, Inf, -Inf, 1 + 2^-52, -2, 2^-33, -2^-33, 2^-1074, -2^-1023, 2^-32 - 2^-85))
    expect_error(read_lattice(header, runs = rbind(c(128, offset))), "invalid float32 lattice")
  expect_error(read_lattice(header, runs = matrix(0, 0L, 2L)), "invalid float32 lattice")

  # A payload that ends in its header, or has no whole frame after it.
  full <- 9L + 2L + 8L + 1L + 24L
  for (keep in c(9L, 10L, 11L, 18L, 19L, 20L, 43L, full))
    expect_error(read_lattice(header, keep = keep), "invalid float32")
  expect_error(read_lattice(header, keep = full + 3L), "invalid float32 frame")
  # Fewer codes than elements.
  expect_error(read_lattice(header, n = 129L, runs = rbind(c(129, 0))), "invalid float32 frame")

  # Without bit 63 the method is unknown, and the bit needs that of
  # float32 blocks.
  bad <- set_features(header, "float32_lattice", value = FALSE)
  expect_error(read_lattice(bad), "invalid float32 block")
  bad <- set_features(header, "float32", value = FALSE)
  expect_error(read_lattice(bad), "float32 lattices require float32 blocks")

  # A special double that is a float cannot take the reserved code.
  expect_error(read_lattice(header, special = 1), "invalid float32 block")
})
