test_that("a transposed matrix reuses data but retains its own aliases and attributes", {
  scope_envvars(compression_switches)
  set.seed(277)
  for (a in list(matrix(rnorm(200000L), 1000L), matrix(sample.int(4489L), 67L))) {
    b <- t(a)
    dimnames(b) <- list(paste0("r", seq_len(nrow(b))), NULL)
    attr(a, "units") <- "ms"
    for (mode in c("fast", "balanced", "compact")) {
      for (v in list(list(a, b, b, a), list(b, a, a, b))) {
        bytes <- rws_serialize(v, mode)
        expect_true(has_feature(bytes, "transpose"))
        expect_false(has_feature(bytes, "payloads"))
        expect_identical(written_bytes(v, mode), bytes)
        out <- rws_unserialize(bytes)
        expect_identical(v, out)
        expect_true(same_object(out[[1]], out[[4]]))
        expect_true(same_object(out[[2]], out[[3]]))
        expect_false(same_object(out[[1]], out[[2]]))
        Sys.setenv(RWS_TRANSPOSE = 0)
        expect_lt(length(bytes), 0.65 * length(rws_serialize(v, mode)))
        Sys.unsetenv("RWS_TRANSPOSE")
      }
    }
  }
})

test_that("a matrix whose dim is a compact sequence takes part in transposes", {
  scope_envvars(compression_switches)
  set.seed(394)
  # R keeps a range given as dimensions as a compact sequence.
  a <- rnorm(200L * 201L)
  dim(a) <- 200:201
  skip_if_not(is_altrep(dim(a)))
  b <- t(a)
  for (mode in c("fast", "balanced", "compact")) {
    for (v in list(list(a, b), list(b, a))) {
      bytes <- rws_serialize(v, mode)
      expect_true(has_feature(bytes, "transpose"))
      expect_identical(rws_unserialize(bytes), v)
    }
  }

  # Reading the matrix back makes a sequence that has not been expanded,
  # and the writer reads its extents without expanding it. t() and
  # identical() would expand it, so they come last.
  c <- rws_unserialize(rws_serialize(a))
  expect_true(unexpanded_sequence(dim(c)))
  bytes <- rws_serialize(list(b, c), "balanced")
  expect_true(unexpanded_sequence(dim(c)))
  expect_true(has_feature(bytes, "transpose"))
  expect_identical(rws_unserialize(bytes), list(b, a))
})

test_that("the writer checks every transposed bit and prefers ordinary reuse", {
  scope_envvars(compression_switches)
  set.seed(378)
  # Construct signed zero and NaNs with two different low bytes.
  special <- readBin(as.raw(c(
    0, 0, 0, 0, 0, 0, 0, 128,
    1, 0, 0, 0, 0, 0, 248, 127,
    2, 0, 0, 0, 0, 0, 248, 127
  )), "double", 3, endian = "little")
  a <- matrix(runif(8192), 128)
  a[2:6] <- c(special, NA_real_, Inf)
  b <- t(a)
  for (mode in c("fast", "balanced", "compact")) {
    bytes <- rws_serialize(list(a, b), mode)
    expect_true(has_feature(bytes, "transpose"))
    out <- rws_unserialize(bytes)
    expect_identical(writeBin(as.vector(out[[2]]), raw()), writeBin(as.vector(b), raw()))

    # Neither of these changes is at a sampled position.
    for (changed in list(replace(b, 65L, 0), replace(b, 129L, special[3L]),
                         replace(b, length(b) - 1L, 42), matrix(runif(length(b)), 64))) {
      v <- list(a, changed)
      bytes <- rws_serialize(v, mode)
      expect_false(has_feature(bytes, "transpose"))
      expect_identical(writeBin(as.vector(rws_unserialize(bytes)[[2]]), raw()),
                       writeBin(as.vector(changed), raw()))
    }

    symmetric <- a[, 1:64][1:64, ]
    symmetric <- symmetric + t(symmetric)
    bytes <- rws_serialize(list(symmetric, t(symmetric)), mode)
    expect_false(has_feature(bytes, "transpose"))
    expect_true(has_feature(bytes, "payloads"))
    expect_false(has_feature(rws_serialize(list(a, as.vector(b)), mode), "transpose"))
    expect_false(has_feature(rws_serialize(list(a, matrix(b, 128)), mode), "transpose"))
    expect_false(has_feature(rws_serialize(list(as.vector(a), b), mode), "transpose"))
  }
  Sys.setenv(RWS_TRANSPOSE = 1)
  expect_false(has_feature(rws_serialize(list(a, b), "none"), "transpose"))
  expect_true(has_feature(rws_serialize(list(a, b), "fast"), "transpose"))
  Sys.setenv(RWS_DEDUP_PAYLOADS = 0)
  for (mode in c("fast", "balanced", "compact"))
    expect_false(has_feature(rws_serialize(list(a, b), mode), "transpose"))
})

test_that("slot numbering survives skipped snapshots, callbacks and ring wraparound", {
  scope_envvars(compression_switches)
  set.seed(477)
  prefix <- lapply(seq_len(256L), function(i) rep(as.raw(i - 1L), 16384L))
  a <- matrix(sample.int(4096L), 128L)
  b <- t(a)
  # The raw vectors occupy slots but only the matrix needs to be held.
  bytes <- rws_serialize(list(prefix, a, t(a)), "fast")
  expect_true(has_feature(bytes, "transpose"))
  expect_identical(read_holds(bytes), 1)
  expect_identical(read_copies(bytes), 0)

  small <- a[-1, ]
  earlier <- runif(2048)
  for (mode in c("fast", "balanced", "compact")) {
    expect_false(has_feature(rws_serialize(list(small, t(small)), mode), "transpose"))
    v <- list(earlier, prefix, a, calls_back(), runif(2048), b, b[])
    bytes <- rws_serialize(v, mode)
    expect_true(has_feature(bytes, "transpose"))
    expect_false(has_feature(bytes, "payloads"))
    out <- rws_unserialize(bytes)
    expect_identical(out, v)
    expect_false(same_object(out[[6]], out[[7]]))

    # An ordinary reference after a transpose must still find its
    # original source, including vectors without attributes.
    both <- c(v, list(v[[5]][], a[]))
    bytes <- rws_serialize(both, mode)
    expect_true(has_feature(bytes, "transpose"))
    expect_true(has_feature(bytes, "payloads"))
    expect_identical(rws_unserialize(bytes), both)
    expect_identical(written_bytes(both, mode), bytes)
    expect_false(has_feature(rws_serialize(list(a, prefix, b), mode), "transpose"))
  }
})

test_that("a transpose checks its feature bit, slot, kind and stride", {
  # The wire layout uses a slot and the target row count. The latter
  # has to divide the number of elements in that slot.
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "transpose")
  a <- rep_len(1:17, 4096L)
  stream <- function(rows = 32, slot = 0, kind = 12, first = 248, attributes = TRUE) {
    payload <- c(
      as.raw(c(17, 2, if (attributes) 44 else 12)), varints(length(a)), writeBin(a, raw()),
      if (attributes) as.raw(0), as.raw(c(kind, first, rep(255, 8), 1, slot)), varints(rows), as.raw(31)
    )
    with_digest(c(header, varints(length(payload)), as.raw(0), payload))
  }
  expect_identical(rws_unserialize(stream()), list(a, as.vector(t(matrix(a, 128)))))
  expect_error(rws_unserialize(stream(slot = 16)), "invalid payload reference")
  expect_error(rws_unserialize(stream(slot = 1)), "invalid payload reference")
  expect_error(rws_unserialize(stream(kind = 13)), "invalid payload reference")
  expect_error(rws_unserialize(stream(kind = 15)), "invalid transpose reference")
  expect_error(rws_unserialize(stream(first = 255)), "invalid payload reference")
  expect_error(rws_unserialize(stream(attributes = FALSE)), "invalid payload reference")
  for (rows in c(0, 1, 3, length(a), length(a) + 1))
    expect_error(rws_unserialize(stream(rows)), "invalid transpose dimensions")
  header <- set_features(header, "transpose", value = FALSE)
  header[flags_byte] <- header[flags_byte] | as.raw(32L)
  expect_error(rws_unserialize(stream()), "invalid transpose reference")
})

test_that("a transpose leaves slot one for the next literal", {
  # Build the stream without the writer. Even if both sides advanced
  # the ring for a transpose, the final slot byte here would catch it.
  header <- file_header(rws_serialize(1L, TRUE))
  header[flags_byte] <- header[flags_byte] | as.raw(32)
  header <- set_features(header, "transpose")
  a <- matrix(rep_len(1:17, 4096L), 128L)
  b <- rep_len(31:39, 4096L)
  # The dim symbol is the first object with an ID. Its second use
  # names object zero, independently of the two payload slots.
  shape <- function(d) c(as.raw(c(12, 2)), writeBin(d, raw()), as.raw(0))
  payload <- c(
    as.raw(c(17, 4, 44)), varints(length(a)), writeBin(as.vector(a), raw()),
    as.raw(c(137, 26)), charToRaw("dim"), shape(dim(a)),
    as.raw(c(44, 248, rep(255, 8), 1, 0, 32, 1, 0)), shape(rev(dim(a))),
    as.raw(12), varints(length(b)), writeBin(b, raw()),
    as.raw(c(12, rep(255, 9), 1, 1, 31))
  )
  out <- rws_unserialize(with_digest(c(header, varints(length(payload)), as.raw(0), payload)))
  expect_identical(out, list(a, t(a), b, b))
  expect_false(same_object(out[[3]], out[[4]]))
})

test_that("only the first candidate passing the transpose sample gets a full comparison", {
  scope_envvars(compression_switches)
  set.seed(377)
  a <- matrix(runif(8192L), 128L)
  for (mode in c("fast", "balanced", "compact")) {
    # A change at the first probe rejects the newer matrix cheaply.
    # The matching older matrix can still supply the transpose.
    v <- list(a, replace(a, 1L, -1), t(a))
    bytes <- rws_serialize(v, mode)
    expect_true(has_feature(bytes, "transpose"))
    expect_identical(rws_unserialize(bytes), v)

    # Element two of the source is element 65 of its transpose.
    # The sample misses it, so this comparison spends the budget.
    v <- list(a, replace(a, 2L, -1), t(a))
    bytes <- rws_serialize(v, mode)
    expect_false(has_feature(bytes, "transpose"))
    expect_identical(rws_unserialize(bytes), v)
  }
})
