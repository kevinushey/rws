test_that("a shared selection restores independent columns, their aliases and attributes", {
  scope_envvars(compression_switches)
  set.seed(272)
  n <- 20003L
  d <- data.frame(id = sample.int(n), x = rnorm(n), y = rnorm(n), z = rnorm(n))
  d$x[1:6] <- c(0, -0, NA_real_, NaN, -NaN, Inf)
  d$x[7:100] <- random_doubles(94)
  d$group <- factor(d$id %% 7L)
  for (rows in list(c(1:100, 102:n), order(d$id), sample.int(n, n, TRUE))) {
    sub <- d[rows, ]
    sub$z[3L] <- -100
    sub$extra <- sub$y + 1
    attr(sub$x, "note") <- "independent"
    input <- list(d, sub, sub$x, d$x)
    Sys.setenv(RWS_ROW_MAPS = 0)
    before <- rws_serialize(input, "compact")
    Sys.unsetenv("RWS_ROW_MAPS")
    after <- rws_serialize(input, "compact")
    expect_true(has_row_map(after))
    expect_lt(length(after), length(before))
    expect_identical(after, written_bytes(input, "compact"))
    restored <- rws_unserialize(after)
    expect_true(identical(restored, input, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    expect_identical(writeBin(as.vector(restored[[2]]$x), raw()), writeBin(as.vector(sub$x), raw()))
    expect_true(same_object(restored[[2]]$x, restored[[3]]))
    expect_true(same_object(restored[[1]]$x, restored[[4]]))
    expect_false(same_object(restored[[2]]$x, restored[[4]]))
    # extra is a linear function of a mapped column, which needs bit 30
    # as well as bit 35 where the writer can fit one.
    if (packs_decimals())
      expect_true(has_feature(after, "mapped_keys"))
    after <- set_features(after, "row_maps", "mapped_keys", value = FALSE)
    expect_error(rws_unserialize(redigest(after)), "invalid row map[)]")
  }
})

test_that("a selection that R wrapped maps, whatever its attributes hold", {
  # as in test-contexts.R (#653)
  scope_envvars(compression_switches)
  set.seed(653)
  n <- 4096L
  d <- as.data.frame(replicate(64L, rnorm(n), simplify = FALSE), col.names = sprintf("x%02d", 1:64))
  sub <- d[sample.int(n, 3000L), ]
  names(d) <- toupper(names(d))
  view <- sub
  attr(view, "scope") <- globalenv()
  names(view) <- names(d)
  expect_false(is_altrep(sub))
  skip_if_not(is_altrep(view))

  bytes <- rws_serialize(list(d, view), "compact")
  expect_true(has_row_map(bytes))
  names(sub) <- names(d)
  expect_lt(length(bytes), length(rws_serialize(list(d, sub), "compact")) + 100)
  expect_identical(rws_unserialize(bytes), list(d, view))
})

test_that("unrelated tables, reverse subsets and disabled modes keep the ordinary layout", {
  scope_envvars(compression_switches)
  set.seed(5)
  d <- data.frame(a = rnorm(4096), b = rnorm(4096))
  sub <- d[-1L, ]
  unrelated <- data.frame(a = rnorm(4096), b = rnorm(4096))
  tiny <- data.frame(a = rep(1L, 4096), b = rep(2L, 4096))
  for (input in list(list(sub, d), list(d, unrelated), list(tiny, tiny[-1L, ]))) {
    Sys.setenv(RWS_ROW_MAPS = 0)
    ordinary <- rws_serialize(input, "compact")
    Sys.setenv(RWS_ROW_MAPS = 1)
    expect_identical(rws_serialize(input, "compact"), ordinary)
    expect_identical(rws_unserialize(ordinary), input)
  }
  for (mode in c("fast", "none", "balanced")) {
    Sys.setenv(RWS_ROW_MAPS = 0)
    expect_false(has_row_map(rws_serialize(list(d, sub), mode)))
    Sys.unsetenv("RWS_ROW_MAPS")
    bytes <- rws_serialize(list(d, sub), mode)
    expect_identical(has_row_map(bytes), mode == "balanced")
    expect_identical(rws_unserialize(bytes), list(d, sub))
    Sys.setenv(RWS_ROW_MAPS = 1)
    expect_identical(rws_serialize(list(d, sub), mode), bytes)
  }
})

test_that("a row map leaves older predictor slots alone", {
  scope_compression_test()
  set.seed(227)
  x <- sample.int(1000000L, 8192L, TRUE)
  d <- data.frame(id = sample.int(8192L), a = rnorm(8192L), b = rnorm(8192L))
  sub <- d[4096:1, ]
  before <- integer(2^20)
  gap <- lapply(1:16, function(i) integer(1024 + i))
  row.names(sub) <- NULL
  input <- c(list(before, d), gap, list(x, sub, x %% 10L))
  Sys.setenv(RWS_ROW_MAPS = 1)
  only <- rws_serialize(input, "compact")
  expect_true(has_row_map(only))
  expect_false(has_feature(only, "derived"))
  expect_identical(rws_unserialize(only), input)
  # a row map's keys stay in the vectors read without derived blocks too
  expect_identical(read_copies(only), 0)
  expect_true(read_holds(only) > 0)

  Sys.setenv(RWS_DERIVED = 1)
  both <- rws_serialize(input, "compact")
  expect_true(has_row_map(both))
  expect_true(has_feature(both, "derived"))
  # No derived block names a mapped column.
  expect_false(has_feature(both, "mapped_keys"))
  expect_identical(rws_unserialize(both), input)
  # Neither the map nor any mapped column may shift x out of slot one.
  blocks <- written_blocks(both)
  at <- blocks$payload[blocks$filter == "column"]
  expect_identical(both[at + 1L], as.raw(1L))

  # A row source can survive the gap after the predictor has evicted
  # the same column. A newer key still supports a derived block.
  y <- sample.int(1000000L, 8192L, TRUE)
  for (padding in list(gap, list(numeric(3 * 2^20)))) {
    legacy <- c(list(d, x), padding, list(x %% 10L, y, y %% 10L))
    Sys.setenv(RWS_ROW_MAPS = 1)
    bytes <- rws_serialize(legacy, "compact")
    expect_false(has_row_map(bytes))
    expect_true(has_feature(bytes, "derived"))
    Sys.setenv(RWS_ROW_MAPS = 0)
    expect_identical(bytes, rws_serialize(legacy, "compact"))
    expect_identical(rws_unserialize(bytes), legacy)
  }
})

test_that("mapped columns leave whole-payload references in their original slots", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_DEDUP_PAYLOADS = 1)
  set.seed(131)
  x <- random_raw(16384)
  d <- data.frame(a = rnorm(8192), b = rnorm(8192))
  # x, 253 intervening literals and both source columns fill the payload
  # ring, so one more literal takes x's slot. Even the index is large
  # enough to count if it were mistakenly remembered as one.
  gap <- lapply(1:253, function(i) rep(as.raw(i), 16384))
  prefix <- c(list(x), gap, list(d))
  evicted <- rws_serialize(c(prefix, list(random_raw(16384), x[])), "fast")
  expect_false(has_feature(evicted, "payloads"))
  for (rows in list(1:4096, 4096:1)) {
    sub <- d[rows, ]
    row.names(sub) <- NULL
    input <- c(prefix, list(sub, x[]))
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(out, input)
    expect_false(same_object(out[[1]], out[[length(out)]]))
  }
})

test_that("row maps check the key, prior map, counts and selected positions", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "row_maps")
  marker <- as.raw(c(250, rep(255, 8), 1))
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  item <- c(as.raw(12), marker, as.raw(c(0, 0, 31)))
  expect_error(rws_unserialize(with_digest(c(header, stored(item)))), "invalid row map source")

  # Eight constant-packed blocks of 65,536 zeros and one more integer
  # are a valid source, but there is no previous map to reuse.
  prefix <- stored(c(as.raw(c(17, 2, 12)), varints(524289)))
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  large <- with_digest(c(header, prefix, rep(zeros, 8L), stored(c(raw(4), item))))
  expect_error(rws_unserialize(large), "invalid row map reuse")

  # The last row number is in a second block, after a full piece of
  # 65,536 indices. Only the last source row is nonzero.
  indexed <- function(last) {
    start <- c(writeBin(1L, raw()), as.raw(12), marker, as.raw(c(0, 2)), varints(65537L))
    end <- c(writeBin(last, raw()), as.raw(31))
    with_digest(c(header, prefix, rep(zeros, 8L), stored(start), zeros, stored(end)))
  }
  expect_identical(rws_unserialize(indexed(524288L))[[2L]], c(integer(65536L), 1L))
  expect_error(rws_unserialize(indexed(524289L)), "invalid row map index")

  mask <- as.raw(c(rep(255, 128), 0))
  stream <- function(slot = 0L, mode = 1L, n = 1024L, body = mask, tag = 12L) {
    data <- c(
      as.raw(c(17, 2, 12)), varints(1025), writeBin(1:1025, raw()),
      as.raw(tag), marker, as.raw(c(slot, mode)), varints(n), body, as.raw(31)
    )
    with_digest(c(header, stored(data)))
  }
  expect_identical(rws_unserialize(stream()), list(1:1025, 1:1024))
  expect_error(rws_unserialize(stream(slot = 1)), "invalid row map source")
  expect_error(rws_unserialize(stream(tag = 13)), "invalid row map source")
  # Logical vectors have the same width as the integer source, so this
  # must reject their type before checking the key.
  for (tag in c(11, 14, 15))
    expect_error(rws_unserialize(stream(tag = tag)), "invalid row map[)]")
  expect_error(rws_unserialize(stream(mode = 0)), "invalid row map reuse")
  expect_error(rws_unserialize(stream(mode = 3)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1023)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1026)), "invalid row map dimensions")
  expect_error(rws_unserialize(stream(n = 1025)), "invalid row map bitmap")
  mask[129] <- as.raw(1)
  expect_error(rws_unserialize(stream()), "invalid row map bitmap")
  mask[129] <- as.raw(2)
  expect_error(rws_unserialize(stream(n = 1025)), "invalid row map bitmap")
  expect_error(rws_unserialize(stream(mode = 2, body = writeBin(2:1025, raw()))), "invalid row map index")

  # Shrink an index to a bitmap and grow it again. Each reuse must
  # take both the length and the positions of the most recent map.
  mapped <- c(as.raw(12), marker, as.raw(0))
  reuse <- c(mapped, as.raw(0))
  reverse <- c(mapped, as.raw(2), varints(1025), writeBin(1024:0, raw(), endian = "little"))
  first <- c(mapped, as.raw(1), varints(1024), as.raw(c(rep(255, 128), 0)))
  data <- c(
    as.raw(c(17, 6, 12)), varints(1025), writeBin(1:1025, raw(), endian = "little"),
    reverse, first, reuse, reverse, reuse, as.raw(31)
  )
  out <- rws_unserialize(with_digest(c(header, stored(data))))
  expect_identical(out, list(1:1025, 1025:1, 1:1024, 1:1024, 1025:1, 1025:1))

  # An existing map for 1,025 rows cannot index a shorter key.
  data <- c(
    as.raw(c(17, 4, 12)), varints(1025), writeBin(1:1025, raw()),
    as.raw(12), marker, as.raw(c(0, 1)), varints(1024), as.raw(c(rep(255, 128), 0)),
    as.raw(12), varints(1024), writeBin(1:1024, raw()),
    as.raw(12), marker, as.raw(c(0, 0, 31))
  )
  expect_error(rws_unserialize(with_digest(c(header, stored(data)))), "invalid row map reuse")
})

test_that("the newest matching columns share just one index across a permutation", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(182)
  n <- 4096L
  frame <- function() data.frame(a = rnorm(n), b = rnorm(n), c = rnorm(n))
  d <- frame()
  reordered <- d[sample.int(n), ]
  row.names(reordered) <- NULL
  # The earlier unrelated table has the same names and dimensions.
  # With only double columns, the sole 4-byte payload is the index.
  for (input in list(list(d, reordered), list(frame(), d, reordered))) {
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_identical(sum(written_blocks(bytes)$size == n * 4L), 1L)
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("rows that differ only in the signs of two columns have different keys", {
  scope_envvars(compression_switches)
  set.seed(467)
  z <- matrix(rnorm(4096L), 2048L)
  d <- as.data.frame(rbind(z, -z))
  input <- list(d, d[sample.int(nrow(d)), ])
  Sys.setenv(RWS_ROW_MAPS = 0)
  ordinary <- rws_serialize(input, "compact")
  Sys.unsetenv("RWS_ROW_MAPS")
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_lt(length(bytes), length(ordinary))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("keys of whole-number doubles after a column of zeros spread over the lookup table", {
  scope_envvars(compression_switches)
  set.seed(11190)
  n <- 4096L
  # The key takes b first, which adds nothing, and whole numbers leave
  # the low bits of a zero.
  d <- data.frame(a = sample.int(n) + 0, b = rep(0, n))
  input <- list(d, d[n:1, ])
  Sys.setenv(RWS_ROW_MAPS = 0)
  ordinary <- rws_serialize(input, "compact")
  Sys.unsetenv("RWS_ROW_MAPS")
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_lt(length(bytes), length(ordinary))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a row whose key collides with its source row's is refused column by column", {
  scope_envvars(compression_switches)
  set.seed(4670)
  n <- 4096L
  d <- data.frame(a = rnorm(n), b = rnorm(n), c = rnorm(n))
  d$c[1L] <- 0
  sub <- d[sort(c(1L, sample.int(n - 1L, 3000L) + 1L)), ]
  # The row key takes the newest column first. This double's bits times
  # the key's multiplier are 1 modulo 2^64, so in column c it gives a
  # key of 1 where +0 gives 0. The lowest bit of column b flipped
  # cancels that, and the two rows get one key though they differ in c
  # and b. Only a can use the map, and only from this key.
  inverse <- readBin(as.raw(c(0x3d, 0x73, 0x37, 0x99, 0xe1, 0x83, 0xde, 0xf1)), "double", endian = "little")
  b <- writeBin(sub$b[1L], raw(), endian = "little")
  b[1L] <- xor(b[1L], as.raw(1))
  sub$c[1L] <- inverse
  sub$b[1L] <- readBin(b, "double", endian = "little")
  input <- list(d, sub)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_true(identical(rws_unserialize(bytes), input, num.eq = FALSE))
})

test_that("a nested frame leaves an enclosing selection available until the last column", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(773)
  d <- data.frame(a = rnorm(5000), b = rnorm(5000), c = rnorm(5000))
  sub <- d[-1L, ]
  child <- data.frame(x = rep(TRUE, nrow(sub)), y = rep(FALSE, nrow(sub)))
  for (column in list(child, c(list(child), vector("list", nrow(sub) - 1L)))) {
    sub$nested <- column
    input <- list(d, sub[c("nested", "a", "b", "c")])
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("a new selection replaces the previous map in the same stream", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(285)
  d <- data.frame(a = rnorm(8192), b = rnorm(8192), c = rnorm(8192))
  sub <- d[1:4096, ]
  perm <- d[sample.int(nrow(d), 6144), ]
  row.names(sub) <- row.names(perm) <- NULL
  for (input in list(list(d, sub, perm), list(d, perm, sub))) {
    bytes <- rws_serialize(input, "compact")
    blocks <- written_blocks(bytes)
    # Only the three source columns and one packed index need blocks.
    expect_identical(sum(blocks$size >= 4096), 4L)
    expect_identical(sum(blocks$size == 6144L * 4), 1L)
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("matrix fields do not outweigh the ordinary columns in a frame", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_MATRIX_ROWS = 1)
  set.seed(2725)
  d <- data.frame(a = rnorm(8192), b = rnorm(8192))
  for (field in c("c", "d", "e"))
    d[[field]] <- matrix(rnorm(16384), ncol = 2)
  input <- list(d, d[-1L, ])
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a permutation can first pay off after several short code widths", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(2726)
  d <- as.data.frame(replicate(6, sample.int(4, 8192, TRUE)))
  d$x <- rnorm(nrow(d))
  input <- list(d, d[sample.int(nrow(d)), ])
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a sparse ordered subset can pay for row numbers but not a full bitmap", {
  scope_compression_test()
  set.seed(934)
  d <- data.frame(x = rnorm(131072L), y = rnorm(131072L))
  input <- list(d, d[1:1024, ])
  ordinary <- rws_serialize(input, "compact")
  Sys.setenv(RWS_ROW_MAPS = 1)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_lt(length(bytes), length(ordinary))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("attributes between mapped columns can evict a pending source", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(986)
  d <- data.frame(a = rnorm(8192), b = rnorm(8192))
  sub <- d[1:4096, ]
  attr(sub$a, "padding") <- lapply(1:32, function(i) integer(1024 + i))
  input <- list(d, sub)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  # Only b needs a full 4,096-element double payload.
  expect_identical(sum(written_blocks(bytes)$size == 4096L * 8L), 1L)
  expect_identical(rws_unserialize(bytes), input)
})

test_that("mapped columns never evict the source of a later map", {
  scope_compression_test(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
  set.seed(392)
  d <- data.frame(a = rnorm(4096), b = rnorm(4096))
  # More mapped columns than either history holds keys.
  input <- c(list(d), lapply(1:20, function(i) {
    sub <- d[-i, ]
    row.names(sub) <- NULL
    sub
  }))
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  # Only the columns of d need payloads.
  expect_identical(sum(written_blocks(bytes)$size >= 4095L * 8L), 2L)
  expect_identical(rws_unserialize(bytes), input)
})

test_that("pins keep a selection's sources from its own new columns until it ends", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(377)
  n <- 4096L
  frame <- function(k, prefix) {
    as.data.frame(replicate(k, rnorm(n), simplify = FALSE), col.names = paste0(prefix, seq_len(k)))
  }
  odd <- seq(1L, n, 2L)
  selection <- function(d) {
    d <- d[odd, ]
    row.names(d) <- NULL
    d
  }
  source <- frame(4L, "a")
  later <- frame(4L, "p")
  lead <- cbind(score = rnorm(length(odd)), selection(source))
  # The source and 28 other columns fill the 32 keys. Oldest first,
  # the new column would evict the first source column, that column
  # the next, and so on. With the sources pinned, it evicts x1, the
  # oldest key without a pin, so a selection of the other x columns
  # maps in full. Once the selection ends, so do its pins, and the 28
  # columns after `later` evict all but `later`.
  x <- frame(28L, "x")
  input <- list(source, x, lead, selection(x[-1]), later, frame(28L, "y"), selection(later))
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_true(has_feature(bytes, "row_pins"))
  # Only the new column needs a full payload of 2,048 doubles.
  expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 1L)
  expect_identical(rws_unserialize(bytes), input)

  bytes <- set_features(bytes, "row_pins", value = FALSE)
  expect_error(rws_unserialize(redigest(bytes)), "invalid row pin")

  # Without a source to lose, the stream has no pin.
  trail <- cbind(selection(source), score = lead$score)
  for (input in list(list(source, frame(28L, "x"), trail), list(source, frame(27L, "x"), lead))) {
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_false(has_feature(bytes, "row_pins"))
    expect_identical(rws_unserialize(bytes), input)
  }

  # Nor for a column edited after the selection: the map comes from
  # the other columns, and cannot select it.
  edited <- data.frame(a2 = lead$a2, score = lead$score, a1 = rnorm(length(odd)))
  input <- list(source, frame(28L, "x"), edited)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_false(has_feature(bytes, "row_pins"))
  expect_identical(rws_unserialize(bytes), input)

  # Nor for vectors written already, which come back as references even
  # behind a new first column, whether they are the same vectors or
  # copies of their bytes. That column evicts one of their keys, and a
  # later selection of `other` still finds both of its own.
  Sys.setenv(RWS_DEDUP_PAYLOADS = 1)
  first <- source[1:2]
  other <- frame(2L, "b")
  copies <- as.data.frame(lapply(first, function(x) x + 0))
  for (columns in list(first, copies)) {
    ahead <- cbind(score = rnorm(n), columns)
    input <- list(first, other, frame(28L, "x"), ahead, selection(other))
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_false(has_feature(bytes, "row_pins"))
    expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 0L)
    expect_identical(rws_unserialize(bytes), input)
  }

  # Nor for a selected vector that becomes a payload reference within
  # the table: to a copy that leads it, either as the new column itself
  # or before a separate new column, once the copy is written.
  table_of <- function(columns) {
    structure(columns, class = "data.frame", row.names = c(NA, -length(columns[[1]])))
  }
  sel <- selection(first)
  copy <- sel$a1 + 0
  cases <- list(
    list(table = table_of(list(score = copy, a1 = sel$a1, a2 = sel$a2)), others = 28L, literals = 1L),
    list(
      table = table_of(list(c = copy, score = rnorm(length(odd)), a1 = sel$a1, a2 = sel$a2)),
      others = 27L,
      literals = 2L
    )
  )
  for (case in cases) {
    input <- list(first, other, frame(case$others, "x"), case$table, selection(other))
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_false(has_feature(bytes, "row_pins"))
    expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), case$literals)
    expect_identical(rws_unserialize(bytes), input)
  }

  # Nor for a column that a class wrapper writes, whether or not it
  # wrote the same vector before.
  store <- new.env()
  keep <- function(x) {
    key <- sprintf("k%d", length(store))
    assign(key, x, envir = store)
    key
  }
  kept <- lapply(sel, function(x) {
    x <- x + 0
    class(x) <- "rws_kept"
    x
  })
  # The same class without the object bit chooses the wrapper too (#518).
  unmarked <- lapply(sel, function(x) {
    x <- x + 0
    methods::slot(x, "class", check = FALSE) <- "rws_kept"
    x
  })
  expect_false(any(vapply(c(kept, unmarked), is_altrep, logical(1))))
  score <- rnorm(length(odd))
  set_wrapper("rws_kept", keep, function(key) get(key, envir = store))
  tryCatch(
    for (columns in list(kept, unmarked)) {
      table <- table_of(c(list(score = score), columns))
      for (before in list(columns, NULL)) {
        input <- list(first, other, before, frame(28L, "x"), table, selection(other))
        bytes <- rws_serialize(input, "compact")
        expect_true(has_row_map(bytes))
        expect_false(has_feature(bytes, "row_pins"))
        # The new column, and no column of `other`.
        expect_identical(sum(written_blocks(bytes)$size == length(odd) * 8L), 1L)
        expect_identical(rws_unserialize(bytes), input)
      }
    },
    finally = set_wrapper("rws_kept")
  )

  # A written column frees only its own source. Its name can be that of
  # a later column of another type, here a new integer `b` ahead of the
  # selected double `b`, which still needs its source.
  # Every third row keeps the double `b` apart in size from the source
  # `a`, as odd rows would not.
  a <- sample.int(4L, n, replace = TRUE)
  b <- rnorm(n)
  third <- seq(1L, n, 3L)
  twin <- table_of(list(b = sample.int(1000L, length(third), replace = TRUE), b = b[third], a = a[third]))
  input <- list(data.frame(a = a, b = b), frame(30L, "x"), twin)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "row_pins"))
  expect_identical(sum(written_blocks(bytes)$size == length(third) * 8L), 0L)
  expect_identical(rws_unserialize(bytes), input)

  # Nor for a selected vector that an earlier column of the same table
  # holds, or whose data went out earlier with a wrapper around it, as
  # structure() makes. Below its minimum size, payload dedup cannot
  # stand in for either. The same goes for selected wrappers, which
  # are written as the vectors inside them (#462): one whose data an
  # earlier column holds or wraps, or whose data went out earlier.
  small <- 1024L
  halve <- function(d) lapply(d, function(x) x[seq(1L, 2L * small, 2L)])
  near <- data.frame(a1 = rnorm(2L * small), a2 = rnorm(2L * small))
  wide <- data.frame(b1 = rnorm(2L * small), b2 = rnorm(2L * small))
  picked <- halve(near)
  other <- table_of(halve(wide))
  fill <- function(k) as.data.frame(replicate(k, rnorm(1536L), simplify = FALSE))
  wrappers <- lapply(picked, function(x) structure(x, note = "w"))
  # Comparing a round trip reads the data of the wrappers in it, which
  # from R 4.6.2 on can detach those that share their data. So each case
  # has wrappers of its own.
  wrap <- function(x) .Internal(wrap_meta(x, NA_integer_, 0L))
  views <- function() lapply(picked, wrap)
  expect_true(all(mapply(function(v, x) same_object(altrep_data1(v), x), views(), picked)))
  cases <- list(
    list(
      input = list(near, wide, fill(28L), table_of(c(list(score = picked$a1), picked)), other),
      literals = 1L
    ),
    list(
      input = list(near, wide, fill(28L), table_of(c(list(score = picked$a1), views())), other),
      literals = 1L
    ),
    list(
      input = list(near, wide, fill(28L), table_of(c(list(score = wrap(picked$a1)), picked)), other),
      literals = 1L
    ),
    # The wrappers' data come first, and are the other two literals.
    list(
      input = list(near, wide, wrappers, fill(26L), table_of(c(list(score = rnorm(small)), picked)), other),
      literals = 3L
    ),
    list(
      input = list(near, wide, picked, fill(26L), table_of(c(list(score = rnorm(small)), views())), other),
      literals = 3L
    )
  )
  for (case in cases) {
    bytes <- rws_serialize(case$input, "compact")
    expect_true(has_row_map(bytes))
    expect_false(has_feature(bytes, "row_pins"))
    expect_identical(sum(written_blocks(bytes)$size == small * 8L), case$literals)
    expect_identical(rws_unserialize(bytes), case$input)
  }

  # But a selected wrapper with data of its own needs its source, and so
  # does a selected vector whose data only a column that a registered
  # wrapper writes holds as well: that column writes none of them. A
  # new column ahead of either pins the sources. A class vector that is
  # ALTREP is not looked at before the column is written, so such a
  # column might be written by a class wrapper too.
  kept_view <- wrap(picked$a1)
  class(kept_view) <- "rws_kept"
  altrep_view <- wrap(picked$a1)
  attr(altrep_view, "class") <- wrap("rws_kept")
  expect_true(is_altrep(attr(altrep_view, "class")))
  for (view in list(kept_view, altrep_view))
    expect_true(same_object(altrep_data1(view), picked$a1))
  tables <- list(
    table_of(c(list(score = rnorm(small)), lapply(picked, function(x) wrap(x[seq_along(x)])))),
    table_of(c(list(view = kept_view, score = rnorm(small)), picked)),
    table_of(c(list(view = altrep_view, score = rnorm(small)), picked))
  )
  set_wrapper("rws_kept", keep, function(key) get(key, envir = store))
  tryCatch(
    for (table in tables) {
      input <- list(near, fill(30L), table)
      bytes <- rws_serialize(input, "compact")
      expect_true(has_row_map(bytes))
      expect_true(has_feature(bytes, "row_pins"))
      expect_identical(sum(written_blocks(bytes)$size == small * 8L), 1L)
      expect_identical(rws_unserialize(bytes), input)
    },
    finally = set_wrapper("rws_kept")
  )

  # Nor when the columns before a new one were written as references,
  # to the source's own vectors or to copies of their bytes.
  shared <- source
  shared$score <- rnorm(n)
  copied <- shared
  copied[names(source)] <- lapply(source, function(x) x + 0)
  for (table in list(shared, copied)) {
    input <- list(source, frame(28L, "x"), table)
    bytes <- rws_serialize(input, "compact")
    expect_false(has_feature(bytes, "row_pins"))
    expect_identical(rws_unserialize(bytes), input)
  }

  # Constant columns are cheaper as literals than as a map, so the pin
  # comes without one: bit 36 alone has to keep the whole history.
  constant <- as.data.frame(lapply(1:4, function(i) rep(i * 1.5, n)), col.names = names(source))
  cheap <- cbind(score = lead$score, selection(constant))
  input <- list(constant, frame(28L, "x"), cheap)
  bytes <- rws_serialize(input, "compact")
  expect_false(has_row_map(bytes))
  expect_true(has_feature(bytes, "row_pins"))
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a source that fills every key gives up its oldest column to a new one", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(3771)
  n <- 3072L
  source <- data.frame(a1 = sample.int(1000000L, n))
  source[paste0("a", 2:32)] <- replicate(31, rnorm(n), simplify = FALSE)
  rows <- seq(1L, n, 3L)
  selection <- cbind(score = rnorm(length(rows)), source[rows, ])
  row.names(selection) <- NULL
  input <- list(source, selection)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_true(has_feature(bytes, "row_pins"))
  # With all 32 keys pinned, the new column evicts the oldest, a1.
  # Then a1 evicts the new column, the oldest key without a pin, and
  # the other 31 columns use the map.
  sizes <- written_blocks(bytes)$size
  expect_identical(sum(sizes == length(rows) * 4L), 1L)
  expect_identical(sum(sizes == length(rows) * 8L), 1L)
  expect_identical(rws_unserialize(bytes), input)
})

test_that("a new column that overflows the bytes of the history pins a source behind other keys", {
  skip_if(under_valgrind(), "too slow")
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(3772)
  n <- 65536L
  source <- data.frame(a = rnorm(n), b = rnorm(n))
  rows <- seq(1L, n, 3L)
  selection <- cbind(score = rnorm(length(rows)), source[rows, ])
  row.names(selection) <- NULL
  # The first table only turns on the history of row maps, and holds
  # its oldest keys. The constant vectors fill all but 4 KiB of its
  # 256 MiB, so the new column evicts several keys.
  for (first in c(1024L, 32768L)) {
    starter <- data.frame(s1 = rep(1L, first), s2 = rep(2L, first))
    fill <- (256 * 2^20 - 2 * first * 4 - 2 * n * 8 - 4096) / 8
    lengths <- c(rep(4 * 2^20, 7L), fill - 7 * 4 * 2^20)
    others <- lapply(seq_along(lengths), function(i) rep(i + 0.5, lengths[i]))
    input <- c(list(starter, source), others, list(selection))
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    # Small first columns leave a source among the keys to evict. Large
    # ones free enough space before any source, which needs no pin.
    expect_identical(has_feature(bytes, "row_pins"), first == 1024L)
    expect_identical(sum(written_blocks(bytes)$size == length(rows) * 8L), 1L)
    expect_identical(rws_unserialize(bytes), input)
  }
})

test_that("a list pins existing keys at most once, until it ends", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "row_maps", "row_pins")
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  read <- function(..., start = header) rws_unserialize(with_digest(c(start, stored(c(..., as.raw(31))))))
  pair <- as.raw(c(17, 2))
  pin <- function(mask) c(as.raw(c(251, rep(255, 8), 1)), varints(mask))
  vector <- function(x, before = raw(), tag = 12L) {
    c(as.raw(tag), before, varints(length(x)), writeBin(x, raw()))
  }
  x <- 1:1025
  y <- rev(x)

  expect_identical(read(pair, vector(x), vector(y, pin(1))), list(x, y))
  expect_error(read(pair, vector(x), vector(y, pin(2^32))), "invalid row pin")
  expect_error(read(pair, vector(x), vector(y, pin(2^32 + 1))), "invalid row pin")
  # A writer can pin the sources of a map that no column then uses.
  pins_only <- set_features(header, "row_maps", value = FALSE)
  expect_identical(read(pair, vector(x), vector(y, pin(1)), start = pins_only), list(x, y))
  expect_error(read(pair, vector(x), vector(y, pin(0))), "invalid row pin")
  expect_error(read(pair, vector(x), vector(y, pin(2))), "invalid row pin")
  expect_error(read(pair, vector(x), vector(y, pin(1), tag = 11L)), "invalid row pin")
  expect_error(read(vector(y, pin(1))), "invalid row pin")
  # A pairlist holds a key, but no list, so nothing could end the pin.
  cells <- function(second) c(as.raw(c(19, 2, 0, 0)), vector(x), as.raw(0), second, as.raw(0))
  expect_identical(read(cells(vector(y))), pairlist(x, y))
  expect_error(read(cells(vector(y, pin(1)))), "invalid row pin")

  expect_error(read(as.raw(c(17, 3)), vector(x), vector(y, pin(1)), vector(x, pin(1))), "invalid row pin")
  # Only the end of the list holding a pin ends it.
  empty <- as.raw(c(17, 0))
  expect_identical(read(as.raw(c(17, 4)), vector(x), vector(y, pin(1)), empty, vector(x)), list(x, y, list(), x))
  expect_error(read(as.raw(c(17, 4)), vector(x), vector(y, pin(1)), empty, vector(x, pin(1))), "invalid row pin")
  expect_identical(
    read(pair, pair, vector(x), vector(y, pin(1)), vector(x, pin(1))),
    list(list(x, y), x)
  )

  # A map names the sources by the same slots once the list with the pin
  # has ended.
  map <- function(slot, n = 1024) {
    c(as.raw(c(12, 250, rep(255, 8), 1, slot, 1)), varints(n), as.raw(c(rep(255, 128), 0)))
  }
  expect_identical(read(pair, pair, vector(x), vector(y, pin(1)), map(0)), list(list(x, y), y[1:1024]))
  expect_identical(read(pair, pair, vector(x), vector(y, pin(1)), map(1)), list(list(x, y), x[1:1024]))

  # A literal longer than the 24 MiB that a predictor key keeps, here 96
  # constant blocks of 65,536 zeros and one more integer, is a source, of
  # a map with too few rows.
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  long <- function() {
    first <- stored(c(as.raw(c(17, 3)), pair, vector(x), vector(y, pin(1)), as.raw(12), varints(6291457)))
    last <- stored(c(raw(4), map(0, 1023), as.raw(31)))
    rws_unserialize(with_digest(c(header, first, rep(zeros, 96L), last)))
  }
  expect_error(long(), "invalid row map dimensions")
})

test_that("a selection pays for its bitmap at its compressed size", {
  scope_compression_test()
  set.seed(369)
  n <- 131072L
  d <- data.frame(a = sample.int(16L, n, TRUE), b = sample.int(16L, n, TRUE))
  last <- (n - 8191L):n
  # No column of the selection saves as much as the raw bitmap.
  expect_lt(length(rws_serialize(d$a[last], "compact")), n / 8)
  input <- list(d, d[last, ])
  ordinary <- rws_serialize(input, "compact")
  Sys.setenv(RWS_ROW_MAPS = 1)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_row_map(bytes))
  expect_lt(length(bytes), length(ordinary))
  expect_identical(rws_unserialize(bytes), input)

  # The bitmap of a scattered half hardly compresses from its n / 8
  # bytes, and costs more than either column saves. No selected row
  # has the value of an excluded one, so the selection is found where
  # it was made.
  picked <- sort(sample.int(n, n / 2))
  d <- data.frame(a = rep(2L, n), b = rep(2L, n))
  d$a[picked] <- sample(0:1, length(picked), TRUE)
  d$b[picked] <- sample(0:1, length(picked), TRUE)
  expect_lt(length(rws_serialize(d$a[picked], "compact")), n / 10)
  input <- list(d, d[picked, ])
  Sys.setenv(RWS_ROW_MAPS = 0)
  ordinary <- rws_serialize(input, "compact")
  Sys.setenv(RWS_ROW_MAPS = 1)
  expect_identical(rws_serialize(input, "compact"), ordinary)
})

test_that("a workspace writes its tables first, longer before shorter", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(3691)
  d <- data.frame(a = rnorm(8192), b = rnorm(8192))
  # The selection sorts before its source, and a plain list holding its
  # columns before both. The source's shadowed binding has to stay right
  # behind it.
  workspace <- evalq(environment(), list(source = d, source = 1L), baseenv())
  workspace$held <- list(model = d[1:4096, ])
  workspace$early <- workspace$held$model
  workspace$columns <- list(workspace$early$a, workspace$early$b)
  workspace$.hidden <- "a"
  rws_save(file, workspace, "compact")
  expect_true(has_row_map(readBin(file, "raw", file.size(file))))

  target <- new.env(hash = FALSE, parent = baseenv())
  expect_identical(rws_load(file, target), ls(workspace, all.names = TRUE))
  expect_identical(target$source, d)
  expect_identical(target$early, d[1:4096, ])
  expect_true(same_object(target$held$model, target$early))
  expect_true(same_object(target$columns[[1]], target$early$a))
  expect_true(same_object(target$columns[[2]], target$early$b))
  rm(source, envir = target)
  expect_identical(target$source, 1L)

  # A forced promise ranks by its value, without being evaluated again.
  workspace <- new.env(parent = baseenv())
  delayedAssign("a", d, eval.env = environment(), assign.env = workspace)
  force(workspace$a)
  workspace$z <- d[1:4096, ]
  rws_save(file, workspace, "compact")
  expect_true(has_row_map(readBin(file, "raw", file.size(file))))
  target <- new.env(parent = baseenv())
  expect_identical(rws_load(file, target), c("a", "z"))
  expect_identical(substitute(a, target), quote(d))
  expect_identical(target$a, d)
  expect_identical(target$z, d[1:4096, ])
})

test_that("ranking workspace tables skips non-vector row names", {
  x <- data.frame(a = 1, b = 2)
  methods::slot(x, "row.names", check = FALSE) <- quote(rows)
  workspace <- list2env(list(table = x), parent = baseenv())

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace, compress = FALSE)
  target <- new.env(parent = baseenv())
  rws_load(file, target)
  expect_identical(target$table, x)
})

test_that("a wrapper that knows nothing about its vector maps and is mapped as that vector", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(462)
  n <- 4096L
  table_of <- function(columns) {
    structure(columns, class = "data.frame", row.names = c(NA, -length(columns[[1]])))
  }
  # as.POSIXct() of text, as.difftime() and structure() return wrappers
  # like these, with no sortedness or missing values recorded.
  wrap <- function(x) .Internal(wrap_meta(x, NA_integer_, 0L))
  plain <- function(columns) table_of(lapply(columns, function(x) x[seq_along(x)]))
  wrapped <- function(columns) table_of(lapply(columns, function(x) wrap(x[seq_along(x)])))
  columns <- list(id = sample.int(1000000L, n), a = rnorm(n), b = rnorm(n))
  rows <- sort(sample.int(n, n - 512L))
  picked <- lapply(columns, function(x) x[rows])
  skip_if_not(all(vapply(wrapped(columns), is_altrep, NA)))

  # A wrapper with data of its own is written as its vector, so the
  # bytes are those of the plain tables, map included.
  expected <- rws_serialize(list(plain(columns), plain(picked)), "compact")
  expect_true(has_row_map(expected))
  cases <- list(
    list(wrapped(columns), plain(picked)),
    list(plain(columns), wrapped(picked)),
    list(wrapped(columns), wrapped(picked))
  )
  for (input in cases) {
    bytes <- rws_serialize(input, "compact")
    expect_identical(bytes, expected)
    expect_identical(rws_unserialize(bytes), input)
  }

  # A wrapper that records something about its vector is written as a
  # wrapper, and stays out of the plan: the other column alone is too
  # few for a map. The metadata are looked at before any comparison,
  # which reads the data and from R 4.6.2 on clears them.
  for (no_na in 0:1) {
    b <- .Internal(wrap_meta(picked$b[seq_along(rows)], NA_integer_, no_na))
    input <- list(plain(columns[c("a", "b")]), table_of(list(a = picked$a, b = b)))
    bytes <- rws_serialize(input, "compact")
    expect_identical(has_row_map(bytes), no_na == 0L)
    out <- rws_unserialize(bytes)
    header <- capture.output(.Internal(inspect(out[[2]]$b)))[1L]
    expect_identical(grepl("no_na=1", header, fixed = TRUE), no_na == 1L)
    expect_identical(out, input)
  }

  # A wrapper that shares its data with an earlier column refers to that
  # column. As the first column, it has no source of its name: its data
  # are a literal, and the column whose data they are refers to it. Each
  # case has wrappers of its own, as a round trip compared can detach
  # them (see the pins above).
  sharing <- function(columns, first = FALSE) {
    columns$view <- wrap(columns$a)
    table_of(if (first) columns[c("view", "id", "a", "b")] else columns)
  }
  cases <- list(
    list(input = list(sharing(columns), sharing(picked)), literals = 0L),
    list(input = list(sharing(columns), sharing(picked, first = TRUE)), literals = 1L)
  )
  for (case in cases) {
    expect_true(all(vapply(case$input, function(d) same_object(altrep_data1(d$view), d$a), NA)))
    bytes <- rws_serialize(case$input, "compact")
    expect_true(has_row_map(bytes))
    expect_identical(sum(written_blocks(bytes)$size == length(rows) * 8L), case$literals)
    expect_identical(rws_unserialize(bytes), case$input)
  }
})

test_that("a wrapper column detached by a callback is checked as it is written", {
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(4621)
  n <- 4096L
  table_of <- function(columns) {
    structure(columns, class = "data.frame", row.names = c(NA, -length(columns[[1]])))
  }
  wrap <- function(x) .Internal(wrap_meta(x, NA_integer_, 0L))
  rows <- seq(1L, n, 2L)
  a <- rnorm(n)
  b <- rnorm(n)
  source <- table_of(list(a = wrap(a + 0), b = wrap(b + 0)))
  views <- list(source$a, wrap(a[rows]))
  skip_if_not(all(vapply(views, is_altrep, NA)))

  # Between the plan and the column it planned, a callback makes the
  # data of each wrapper shared and then reads them, which detaches the
  # wrapper, and drops the other owner. The source's bytes went out
  # already, and the selected column's new data are checked against the
  # map as the column is written. The address of a wrapper's data is
  # taken from what inspect() prints: holding the new data would give
  # them a second owner, which R 4.6.2 refuses once they are read.
  data_address <- function(view) sub(" .*", "", trimws(capture.output(.Internal(inspect(view)))[2L]))
  seen <- new.env(parent = emptyenv())
  detach <- function(x) {
    seen$detached <- vapply(views, function(view) {
      before <- data_address(view)
      copy <- wrap(view)
      shared <- identical(data_address(copy), before)
      c(view)
      shared && !identical(data_address(view), before)
    }, NA)
    gc()
    unclass(x)
  }
  set_wrapper("rws_detach", detach, identity)
  trigger <- structure(rnorm(length(rows)), class = "rws_detach")
  selection <- table_of(list(trigger = trigger, a = views[[2]], b = b[rows]))
  input <- list(source, selection)
  expected <- input
  expected[[2]]$trigger <- unclass(trigger)

  bytes <- rws_serialize(input, "compact")
  expect_identical(seen$detached, c(TRUE, TRUE))
  expect_true(has_row_map(bytes))
  expect_identical(sum(written_blocks(bytes)$size == length(rows) * 8L), 1L)
  expect_identical(rws_unserialize(bytes), expected)
})
