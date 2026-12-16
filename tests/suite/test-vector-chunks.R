test_that("partial copies reuse exact chunks without sharing objects", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(271)
    x <- runif(200000)
    x[1:6] <- c(-0, NA_real_, NaN, -NaN, Inf, -Inf)
    y <- x
    y[c(32768L, 32769L, 65537L)] <- c(42, 43, 44)
    attr(y, "note") <- "edited"
    z <- y
    z[1] <- 0
    v <- list(x, y, z, x, y)
    bytes <- rws_serialize(v)
    expect_true(uses_vector_chunks(bytes))
    expect_lt(length(bytes), 1.08 * length(rws_serialize(x)))
    expect_identical(written_bytes(v, TRUE), bytes)
    out <- rws_unserialize(bytes)
    expect_true(identical(v, out, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out[[1]], out[[4]]))
    expect_true(same_object(out[[2]], out[[5]]))
    expect_false(same_object(out[[1]], out[[2]]))
    expect_false(same_object(out[[2]], out[[3]]))

    Sys.setenv(RWS_VECTOR_CHUNKS = 0)
    ordinary <- rws_serialize(v)
    expect_false(uses_vector_chunks(ordinary))
    expect_lt(length(bytes), 0.4 * length(ordinary))
  })
})

test_that("matching from either end recovers an insertion or deletion", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(272)
    x <- runif(150001)
    for (y in list(x[-1], x[-65537], append(x, 42, after = 50000))) {
      pair <- list(x, y)
      for (mode in c("balanced", "compact")) {
        bytes <- rws_serialize(pair, mode)
        expect_true(uses_vector_chunks(bytes))
        expect_lt(length(bytes), 1.05 * length(rws_serialize(x, mode)))
        expect_identical(written_bytes(pair, mode), bytes)
        expect_identical(rws_unserialize(bytes), pair)
      }
      for (mode in c("none", "fast"))
        expect_false(uses_vector_chunks(rws_serialize(pair, mode)))
    }
  })
})

test_that("a literal run can span several blocks and end in a short chunk", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(277)
    x <- random_raw(2^20 + 17L)
    y <- c(x[seq_len(2^19)], random_raw(2^19 + 17L))
    v <- list(x, y)
    bytes <- rws_serialize(v)
    expect_true(uses_vector_chunks(bytes))
    # The two literal blocks and tail precede the one-byte end marker.
    expect_identical(utils::tail(written_blocks(bytes)$size, 4L), c(2^18, 2^18, 17, 1))
    expect_identical(rws_unserialize(bytes), v)
    expect_identical(written_bytes(v, TRUE), bytes)

    # Only y can supply the second half of z. Each link must save a
    # half-vector, leaving about two full vectors in the stream.
    z <- c(random_raw(2^19), y[-seq_len(2^19)])
    chain <- list(x, y, z)
    bytes <- rws_serialize(chain)
    expect_lt(length(bytes), 2.01 * length(x))
    expect_identical(rws_unserialize(bytes), chain)
    expect_identical(written_bytes(chain, TRUE), bytes)
  })
})

test_that("at least one quarter of the bytes must match", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(279)
    x <- random_raw(2^18)
    y <- c(x[seq_len(2^16)], random_raw(3 * 2^16))
    expect_true(uses_vector_chunks(rws_serialize(list(x, y))))
    pair <- list(c(x, as.raw(0)), c(y, as.raw(1)))
    expect_false(uses_vector_chunks(rws_serialize(pair)))
  })
})

test_that("a growing chunk layout respects the reader's expansion limit", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(1)
    m <- matrix(sample(c(0, 109), 128L, TRUE), 131072L, 8L)
    # The row dictionary can make m smaller than 256 bytes. Both halves
    # of the next vector match, so its map can cost very little too.
    v <- list(m, c(m, m))
    bytes <- rws_serialize(v, "compact")
    expect_true(length(bytes) * 65536 >= 8 * length(v[[2]]))
    expect_identical(written_bytes(v, "compact"), bytes)
    expect_identical(rws_unserialize(bytes), v)

    # With enough earlier bytes the growing layout can still win.
    padded <- c(list(random_raw(500L)), v)
    bytes <- rws_serialize(padded, "compact")
    expect_true(uses_vector_chunks(bytes))
    expect_identical(written_bytes(padded, "compact"), bytes)
    expect_identical(rws_unserialize(bytes), padded)
  })
})

test_that("chunk references compose with the payload and prediction histories", {
  compression_test({
    Sys.unsetenv(compression_switches)
    Sys.setenv(RWS_PREDICT = 1)
    set.seed(273)
    # A whole-payload reference leaves the last literal in place.
    # Only b can supply the final shifted vector.
    a <- random_raw(262145L)
    b <- random_raw(262145L)
    items <- list(a, b, a[], b[-1L])
    bytes <- rws_serialize(items)
    expect_true(bitwAnd(as.integer(bytes[14]), 32L) != 0L)
    expect_true(uses_vector_chunks(bytes))
    expect_identical(rws_unserialize(bytes), items)

    # The literal enters the history before its attributes, so b
    # replaces a and supplies the shifted vector.
    shifted <- b[-1L]
    items <- list(structure(a, note = b), shifted)
    bytes <- rws_serialize(items)
    expect_true(uses_vector_chunks(bytes))
    # Compare both writers before identical() can make the wrapper
    # created by structure() copy its backing data.
    expect_identical(written_bytes(items, TRUE), bytes)
    expect_identical(rws_unserialize(bytes), items)

    # A vector rebuilt from chunks can supply a whole-payload reference.
    items <- list(b, shifted, shifted[])
    bytes <- rws_serialize(items)
    expect_true(uses_vector_chunks(bytes))
    expect_true(bitwAnd(as.integer(bytes[14]), 32L) != 0L)
    out <- rws_unserialize(bytes)
    expect_identical(out, items)
    expect_false(same_object(out[[2]], out[[3]]))

    x <- sample.int(20L, 100000L, replace = TRUE)
    y <- x[-1L]
    lookup <- runif(20L)[y]
    v <- list(x, y, x[], y[-1L], lookup)
    bytes <- rws_serialize(v)
    expect_true(uses_vector_chunks(bytes))
    expect_true(bitwAnd(as.integer(bytes[14]), 32L) != 0L)
    expect_true("predict" %in% written_blocks(bytes)$filter)
    expect_identical(rws_unserialize(bytes), v)
    expect_identical(written_bytes(v, TRUE), bytes)
  })
})

test_that("the chunk layout preserves all atomic kinds and short final chunks", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(274)
    for (x in list(
      random_raw(262146),
      sample(c(TRUE, FALSE, NA), 65538L, TRUE),
      random_integers(65538L),
      random_doubles(32770L),
      complex(real = rnorm(16386L), imaginary = rnorm(16386L))
    )) {
      # Deleting one element leaves a single element after 64 chunks.
      v <- list(x, x[-1L])
      for (mode in c("balanced", "compact")) {
        bytes <- rws_serialize(v, mode)
        expect_true(uses_vector_chunks(bytes))
        expect_true(identical(rws_unserialize(bytes), v, num.eq = FALSE, single.NA = FALSE))
        expect_identical(written_bytes(v, mode), bytes)
      }
    }
  })
})

test_that("a partial match needs an eligible source and a smaller encoding", {
  compression_test({
    Sys.unsetenv(compression_switches)
    set.seed(275)
    x <- random_raw(2^18 + 1)
    other <- random_raw(length(x))
    copied <- x[-1L]
    table <- structure(list(a = x), class = "data.table")
    ints <- random_integers(65536L)
    for (v in list(
      list(ints, writeBin(ints, raw())),
      list(x, other),
      list(x, other, copied),
      list(x, x[-(1:2)]),
      list(integer(65537), integer(65536)),
      list(table, copied),
      list(x, structure(list(a = other), class = "data.table"), copied),
      list(x, structure(list(a = copied), class = "data.table"))
    )) {
      bytes <- rws_serialize(v)
      expect_false(uses_vector_chunks(bytes))
      expect_identical(rws_unserialize(bytes), v)
      Sys.setenv(RWS_VECTOR_CHUNKS = 0)
      expect_identical(rws_serialize(v), bytes)
      Sys.unsetenv("RWS_VECTOR_CHUNKS")
    }

    # Oversized literals cannot displace the last eligible source.
    large <- raw(2^24 + 1)
    large[seq_along(x)] <- x
    expect_false(uses_vector_chunks(rws_serialize(list(large, x))))
    v <- list(x, large, copied)
    bytes <- rws_serialize(v)
    expect_true(uses_vector_chunks(bytes))
    expect_identical(rws_unserialize(bytes), v)
  })
})

test_that("the reader checks the vector chunk marker and both source bounds", {
  header <- file_header(rws_serialize(1L, TRUE))
  header[10:13] <- writeBin(1L + bitwShiftL(1L, 29L), raw())
  stored <- function(bytes) c(varints(length(bytes)), as.raw(0), bytes)
  marker <- as.raw(c(250, rep(255, 8), 1))
  x <- rep(as.raw(0:255), 1024)
  items <- c(as.raw(c(0x91, 2, 15)), varints(length(x)))
  fixture <- function(n, map, tail = raw(), kind = 15L) {
    record <- c(as.raw(kind), marker, varints(n), as.raw(map), tail, as.raw(31))
    c(header, stored(items), stored(x), stored(record))
  }
  n <- length(x)
  first <- fixture(n + 1, c(rep(1, 64), 0), as.raw(42))
  expect_identical(rws_unserialize(first), list(x, c(x, as.raw(42))))
  last <- fixture(n + 1, c(0, rep(2, 64)), raw(4096))
  expect_identical(rws_unserialize(last), list(x, c(raw(4096), x[-seq_len(4095)])))
  first[13] <- as.raw(0)
  expect_error(rws_unserialize(first), "invalid vector chunk reference")
  expect_error(rws_unserialize(fixture(n - 1, 1)), "invalid vector chunk reference")
  # 16 MiB plus one needs a fourth byte in its varint.
  oversized <- stored(c(as.raw(15), marker, as.raw(c(129, 128, 128, 8))))
  expect_error(rws_unserialize(c(header, stored(items), stored(x), oversized)), "invalid vector chunk reference")
  expect_error(rws_unserialize(fixture(n / 4, 1, kind = 12L)), "invalid vector chunk reference")
  expect_error(rws_unserialize(fixture(n, rep(3, 64))), "invalid vector chunk offset")
  expect_error(rws_unserialize(fixture(n + 1, rep(1, 65))), "invalid vector chunk offset")
  expect_error(rws_unserialize(fixture(n + 1, rep(2, 65))), "invalid vector chunk offset")
})
