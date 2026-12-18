test_that("a shared selection restores independent columns, their aliases and attributes", {
  compression_test({
    Sys.unsetenv(compression_switches)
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
      # extra is a linear function of a mapped column, which needs bit 37
      # as well as bit 30 where the writer can fit one.
      if (packs_decimals())
        expect_true(has_feature(after, 37))
      after[extension_bytes[3]] <- as.raw(bitwAnd(as.integer(after[extension_bytes[3]]), 191L))
      after[flags_byte + 4L] <- as.raw(bitwAnd(as.integer(after[flags_byte + 4L]), 223L))
      expect_error(rws_unserialize(redigest(after)), "invalid row map[)]")
    }
  })
})

test_that("unrelated tables, reverse subsets and disabled modes keep the ordinary layout", {
  compression_test({
    Sys.unsetenv(compression_switches)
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
      Sys.unsetenv("RWS_ROW_MAPS")
      expect_false(has_row_map(rws_serialize(list(d, sub), mode)))
      Sys.setenv(RWS_ROW_MAPS = 1)
      bytes <- rws_serialize(list(d, sub), mode)
      expect_identical(has_row_map(bytes), mode == "balanced")
      expect_identical(rws_unserialize(bytes), list(d, sub))
    }
  })
})

test_that("a row map shares the exact history without changing older predictor slots", {
  compression_test({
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
    expect_false(has_feature(only, 14))
    expect_identical(rws_unserialize(only), input)

    Sys.setenv(RWS_DERIVED = 1)
    both <- rws_serialize(input, "compact")
    expect_true(has_row_map(both))
    expect_true(has_feature(both, 14))
    # No derived block names a mapped column.
    expect_false(has_feature(both, 37))
    expect_identical(rws_unserialize(both), input)
    # Neither the map nor any mapped column may shift x out of slot one.
    blocks <- written_blocks(both)
    at <- blocks$payload[blocks$filter == "column"]
    expect_identical(both[at + 1L], as.raw(1L))

    # The combined cache holds x across the gap, but an older reader
    # would evict it. A newer key still supports a derived block.
    y <- sample.int(1000000L, 8192L, TRUE)
    for (padding in list(gap, list(numeric(3 * 2^20)))) {
      legacy <- c(list(d, x), padding, list(x %% 10L, y, y %% 10L))
      Sys.setenv(RWS_ROW_MAPS = 1)
      bytes <- rws_serialize(legacy, "compact")
      expect_false(has_row_map(bytes))
      expect_true(has_feature(bytes, 14))
      Sys.setenv(RWS_ROW_MAPS = 0)
      expect_identical(bytes, rws_serialize(legacy, "compact"))
      expect_identical(rws_unserialize(bytes), legacy)
    }
  })
})

test_that("mapped columns leave whole-payload references in their original slots", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DEDUP_PAYLOADS = 1)
    set.seed(131)
    x <- random_raw(16384)
    d <- data.frame(a = rnorm(8192), b = rnorm(8192))
    # x, thirteen intervening literals and both source columns fill
    # the original payload ring. Even the index is large enough to count
    # if it were mistakenly remembered as an ordinary literal.
    gap <- lapply(1:13, function(i) random_raw(16384))
    prefix <- c(list(x), gap, list(d))
    plain <- rws_serialize(c(prefix, list(x[])), "compact")
    for (rows in list(1:4096, 4096:1)) {
      sub <- d[rows, ]
      row.names(sub) <- NULL
      input <- c(prefix, list(sub, x[]))
      bytes <- rws_serialize(input, "compact")
      expect_true(has_row_map(bytes))
      expect_true(has_feature(bytes, 5))
      expect_identical(bytes[extension_bytes[3]], plain[extension_bytes[3]] | as.raw(64))
      out <- rws_unserialize(bytes)
      expect_identical(out, input)
      expect_false(same_object(out[[1]], out[[length(out)]]))
    }
  })
})

test_that("row maps check the key, prior map, counts and selected positions", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[extension_bytes[3]] <- as.raw(64)
  marker <- as.raw(c(249, rep(255, 8), 1))
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  item <- c(as.raw(12), marker, as.raw(c(0, 0, 31)))
  expect_error(rws_unserialize(with_digest(c(header, stored(item)))), "invalid row map source")

  # Eight constant-packed blocks of 65,536 zeros and one more integer
  # make a literal just above the source limit.
  prefix <- stored(c(as.raw(c(17, 2, 12)), varints(524289)))
  zeros <- c(varints(2^18), as.raw(c(48, 0, 0)))
  large <- with_digest(c(header, prefix, rep(zeros, 8L), stored(c(raw(4), item))))
  expect_error(rws_unserialize(large), "invalid row map source")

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
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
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
})

test_that("a nested frame leaves an enclosing selection available until the last column", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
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
})

test_that("a new selection replaces the previous map in the same stream", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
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
})

test_that("matrix fields do not outweigh the ordinary columns in a frame", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_MATRIX_ROWS = 1)
    set.seed(2725)
    d <- data.frame(a = rnorm(8192), b = rnorm(8192))
    for (field in c("c", "d", "e"))
      d[[field]] <- matrix(rnorm(16384), ncol = 2)
    input <- list(d, d[-1L, ])
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_identical(rws_unserialize(bytes), input)
  })
})

test_that("a permutation can first pay off after several short code widths", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
    set.seed(2726)
    d <- as.data.frame(replicate(6, sample.int(4, 8192, TRUE)))
    d$x <- rnorm(nrow(d))
    input <- list(d, d[sample.int(nrow(d)), ])
    bytes <- rws_serialize(input, "compact")
    expect_true(has_row_map(bytes))
    expect_identical(rws_unserialize(bytes), input)
  })
})

test_that("a sparse ordered subset can pay for row numbers but not a full bitmap", {
  compression_test({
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
})

test_that("attributes between mapped columns can evict a pending source", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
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
})

test_that("mapped columns never evict the source of a later map", {
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1, RWS_DERIVED = 1)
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
})

test_that("a selection pays for its bitmap at its compressed size", {
  compression_test({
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
})

test_that("a workspace writes its tables first, longer before shorter", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  compression_test({
    Sys.setenv(RWS_ROW_MAPS = 1)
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
})
