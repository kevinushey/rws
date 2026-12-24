has_product <- function(bytes) has_feature(bytes, "products")

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

fused_fma <- function(x, y, z) .Call(rws:::r_rws_qr_fma, x, y, z)

# 'x' times 'factor' as the reference BLAS computes it, after what sweep()
# takes from the columns of 'x': each column from zero, a column of 'x' at
# a time, each step fused or its product rounded before it is added.
reference_product <- function(x, factor, center = NULL, scale = NULL, fused = FALSE) {
  out <- matrix(0, nrow(x), ncol(factor))
  for (l in seq_len(ncol(x))) {
    column <- as.double(x[, l])
    if (!is.null(center))
      column <- column - center[l]
    if (!is.null(scale))
      column <- column / scale[l]

    for (j in seq_len(ncol(factor))) {
      if (fused)
        out[, j] <- fused_fma(rep(factor[l, j], nrow(x)), column, out[, j])
      else
        out[, j] <- out[, j] + factor[l, j] * column
    }
  }
  out
}

product_marker <- as.raw(c(239, rep(255, 8), 1))

# What a reader says of steps that it cannot compute exactly. A result
# that does not match its hash is another error, of another class.
inexact <- "numbers in a form that cannot be read exactly"

# Whether 'bytes' has a product whose steps are fused: a machine that has
# no steps that round once refuses to compute those, and reads the others.
steps_fused <- function(bytes) {
  scope_fused_steps("never_once")
  tryCatch(
    {
      rws_unserialize(bytes)
      FALSE
    },
    rws_unsupported_error = function(e) grepl(inexact, conditionMessage(e))
  )
}

# What 'x' is written as with the trial and without it, where the caller
# has scoped the switches. Balanced mode has the trial only where the
# switch asks for it.
with_and_without_products <- function(x, mode = "compact") {
  if (mode == "balanced")
    scope_envvars(RWS_PRODUCTS = "1")
  with <- rws_serialize(x, mode)
  scope_envvars(RWS_PRODUCTS = "0")
  list(with = with, without = rws_serialize(x, mode))
}

# What rws_save() writes of 'env' to 'file'.
saved_bytes <- function(file, env, mode) {
  rws_save(file, env, mode)
  readBin(file, "raw", file.size(file))
}

test_that("a matrix times another is written as the product of the two", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(644)
  n <- 1500L
  sources <- list(
    matrix(round(rnorm(n * 40L, 50, 10), 2), n),
    matrix(sample.int(255L, n * 40L, TRUE), n)
  )
  # 1,200 elements make a key, and 200 are carried by the product
  rotation <- matrix(rnorm(1200L), 40L)
  factors <- list(rotation, rotation[, 1:5])
  center <- runif(40L, 40, 60)
  scale <- runif(40L, 0.5, 2)
  swept <- list(NULL, 1L, 2L, 1:2)

  for (x in sources) {
    for (factor in factors) {
      for (tables in swept) {
        for (fused in c(FALSE, TRUE)) {
          p <- reference_product(
            x,
            factor,
            if (1L %in% tables) center,
            if (2L %in% tables) scale,
            fused
          )
          v <- list(x, factor, center, scale, p)
          # what the product carries: a factor that is no key, and what
          # was swept from the columns
          carried <- (length(factor) < 1024L) * length(factor) + 40L * length(tables)

          for (mode in c("balanced", "compact")) {
            bytes <- with_and_without_products(v, mode)
            expect_true(has_product(bytes$with))
            expect_false(has_product(bytes$without))
            expect_identical(steps_fused(bytes$with), fused)
            expect_true(same_bits(rws_unserialize(bytes$with), v))
            expect_true(same_bits(rws_unserialize(bytes$without), v))
            # the product takes a few bytes where the matrix took nearly
            # all of its own
            expect_lt(length(bytes$with) - length(rws_serialize(v[-5L], mode)), 80 + 8.5 * carried)
            expect_gt(length(bytes$without) - length(bytes$with), 6 * length(p))
          }
          expect_identical(written_bytes(v, "compact"), bytes$with)
        }
      }
    }
  }

  expect_false(has_product(rws_serialize(v, "fast")))
  expect_false(has_product(rws_serialize(v, "none")))
})

test_that("the scores of prcomp() and princomp() are a product of the data they were given", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(645)
  n <- 2000L
  # three components that stand out, for the fit that keeps only those
  x <- round(matrix(rnorm(n * 3L), n) %*% matrix(rnorm(72L, 0, 5), 3L) + rnorm(n * 24L), 1)
  counts <- matrix(rpois(n * 24L, 20), n)
  frame <- as.data.frame(x)
  fits <- list(
    list(x, prcomp(x)),
    list(x, prcomp(x, rank. = 5)),
    list(x, prcomp(x, scale. = TRUE)),
    list(x, prcomp(x, center = FALSE)),
    list(x, prcomp(x, center = FALSE, scale. = TRUE)),
    list(x, prcomp(x, tol = 0.5)),
    list(counts, prcomp(counts, scale. = TRUE, rank. = 8)),
    list(x, princomp(x)),
    list(x, princomp(x, cor = TRUE)),
    list(x, prcomp(~ ., frame[1:6])),
    # where both follow from the data, the model is written after it
    list(prcomp(x, rank. = 5), x)
  )
  found <- c(rep(TRUE, 9L), FALSE, FALSE)

  for (i in seq_along(fits)) {
    v <- fits[[i]]
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_products(v, mode)
      expect_true(same_bits(rws_unserialize(bytes$with), v))

      # Another BLAS may sum a product in another order. Its scores come
      # back to the bit all the same, as the blocks they were.
      if (!own_blas()) {
        expect_lte(length(bytes$with), length(bytes$without))
        next
      }

      expect_identical(has_product(bytes$with), found[i])
      if (found[i]) {
        scores <- if (inherits(v[[2L]], "princomp")) v[[2L]]$scores else v[[2L]]$x
        expect_gt(length(bytes$without) - length(bytes$with), 6 * length(scores))
      } else {
        expect_identical(bytes$with, bytes$without)
      }
    }
  }
})

test_that("only compact mode tries a product unasked", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set.seed(653)
  x <- matrix(rnorm(8192L), 2048L)
  rotation <- matrix(rnorm(16L), 4L)
  v <- list(x, rotation, reference_product(x, rotation))

  expect_true(has_product(rws_serialize(v, "compact")))
  expect_false(has_product(rws_serialize(v, "balanced")))
  expect_false(has_product(rws_serialize(v, "fast")))

  scope_envvars(RWS_PRODUCTS = "1")
  expect_true(has_product(rws_serialize(v, "balanced")))
  expect_false(has_product(rws_serialize(v, "fast")))
})

test_that("a workspace writes a model after the matrix it was fitted to", {
  skip_if_not(qr_roundings()[["twice"]])
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  scope_envvars(compression_switches)
  set.seed(646)
  n <- 1200L
  x <- matrix(round(rnorm(n * 8L), 2), n)
  rotation <- matrix(rnorm(24L), 8L)
  center <- runif(8L)
  fit <- list(sdev = runif(8L), rotation = rotation, center = center, scale = FALSE)
  fit$x <- reference_product(x, rotation, center)
  d <- data.frame(a = rnorm(2048L), b = rnorm(2048L))

  # the model sorts before its data, and the table is written before both
  workspace <- list2env(list(a_fit = fit, data = x, table = d, z = 1:10), parent = baseenv())
  for (mode in c("balanced", "compact")) {
    # Balanced mode neither tries a product nor moves a model for one,
    # unless the switch asks for it.
    Sys.setenv(RWS_PRODUCTS = 0)
    without <- saved_bytes(file, workspace, mode)
    Sys.unsetenv("RWS_PRODUCTS")
    expect_identical(identical(saved_bytes(file, workspace, mode), without), mode == "balanced")
    if (mode == "balanced")
      Sys.setenv(RWS_PRODUCTS = 1)
    expect_true(has_product(saved_bytes(file, workspace, mode)))
    Sys.unsetenv("RWS_PRODUCTS")

    target <- new.env(parent = baseenv())
    expect_identical(rws_load(file, target), c("a_fit", "data", "table", "z"))
    expect_true(same_bits(as.list(target, sorted = TRUE), as.list(workspace, sorted = TRUE)))
  }

  # A matrix of one column is no source, though the model has a vector of
  # the length that its factor would have: a deviation for each column of
  # the scores. The model stays behind its data, which the 32 vectors
  # between that and the column would push out of the history.
  fillers <- lapply(seq_len(32L), function(i) rep(as.double(i), 1024L))
  names(fillers) <- sprintf("f%02d", seq_len(32L))
  column <- matrix(rnorm(n), n)
  ranked <- replace(fit, "sdev", list(runif(3L)))
  far <- list2env(c(list(a_fit = ranked, data = x, z_column = column), fillers), parent = baseenv())
  expect_true(has_product(saved_bytes(file, far, "compact")))

  # Nor is a matrix that a wrapper writes as something else.
  set_wrapper("rws_kept_out", function(x) "elsewhere", function(x) NULL)
  kept_out <- structure(x + 1L, class = "rws_kept_out")
  far <- list2env(c(list(a_fit = fit, data = x, f33 = rep(33, 1024L), z_kept = kept_out), fillers), parent = baseenv())
  expect_true(has_product(saved_bytes(file, far, "compact")))

  # Nor is a matrix of over 64 MiB, for a model with a vector of the
  # length that a factor for its 7,000 columns would have.
  ranked$sdev <- numeric(21000L)
  far <- list2env(c(list(a_fit = ranked, data = x, z_large = matrix(0, n, 7000L)), fillers), parent = baseenv())
  expect_true(has_product(saved_bytes(file, far, "compact")))

  # A workspace of many such lists, and many matrices to hold each against,
  # looks at 2^24 of their vectors, from the last name on, and leaves the
  # lists it has not come to where their names put them.
  held <- rep(list(rep(list(matrix(0.5, n, 2L)), 64L)), 120L)
  sources <- rep(list(matrix(1L, n, 3L)), 120L)
  crowd <- c(setNames(held, sprintf("m%03d", 1:120)), setNames(sources, sprintf("s%03d", 1:120)))
  expect_false(has_product(saved_bytes(file, list2env(c(list(a_fit = fit, data = x), crowd), parent = baseenv()), "compact")))
  expect_true(has_product(saved_bytes(file, list2env(list(a_fit = fit, data = x), parent = baseenv()), "compact")))

  # Nor is one column a product, or more than 4,096 of them: a model
  # whose scores are that narrow or that wide is written in the order it
  # had, as is one whose list has no factor for the matrix, or only one
  # that a wrapper keeps out of the file. Those are the bytes that the
  # workspace is without the trial.
  one <- fit
  one$rotation <- rotation[, 1L, drop = FALSE]
  one$x <- fit$x[, 1L, drop = FALSE]
  narrow <- list2env(list(a_fit = one, data = x, table = d), parent = baseenv())
  broad <- list(rotation = numeric(8L * 4097L), x = matrix(0, n, 4097L))
  wide <- list2env(list(a_fit = broad, data = x), parent = baseenv())
  kept <- fit
  class(kept$rotation) <- "rws_kept_out"
  set_wrapper("rws_kept_out", function(x) "elsewhere", function(x) NULL)
  wrapped <- list2env(list(a_fit = kept, data = x, table = d), parent = baseenv())
  fit$rotation <- NULL
  other <- list2env(list(a_fit = fit, data = x, table = d), parent = baseenv())
  with <- lapply(list(narrow, wide, wrapped, other), saved_bytes, file = file, mode = "compact")
  Sys.setenv(RWS_PRODUCTS = 0)
  expect_false(has_product(saved_bytes(file, workspace, "compact")))
  expect_identical(saved_bytes(file, narrow, "compact"), with[[1L]])
  expect_identical(saved_bytes(file, wide, "compact"), with[[2L]])
  expect_identical(saved_bytes(file, wrapped, "compact"), with[[3L]])
  expect_identical(saved_bytes(file, other, "compact"), with[[4L]])
})

test_that("a product keeps its own attributes and aliases, and is a literal to what follows", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set.seed(647)
  n <- 1400L
  x <- matrix(round(rnorm(n * 30L), 2), n, dimnames = list(NULL, paste0("v", 1:30)))
  rotation <- matrix(rnorm(360L), 30L, dimnames = list(colnames(x), paste0("PC", 1:12)))
  p <- reference_product(x, rotation)
  dimnames(p) <- list(paste0("r", seq_len(n)), colnames(rotation))
  attr(p, "units") <- "ms"

  # A copy and a transpose of a product are references to it, and a
  # selection can be taken from one.
  v <- list(x, rotation, p, p, p[], t(p), p[101:900, ], x)
  bytes <- rws_serialize(v, "compact")
  expect_true(has_product(bytes))
  expect_true(has_feature(bytes, "payloads"))
  expect_true(has_feature(bytes, "transpose"))
  expect_true(has_feature(bytes, "matrix_selections"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, v))
  expect_true(same_object(out[[3]], out[[4]]))
  expect_true(same_object(out[[1]], out[[8]]))
  expect_false(same_object(out[[3]], out[[5]]))
  expect_gt(length(with_and_without_products(v)$without) - length(bytes), 6 * length(p))

  # A product is the source of the next: what predict() makes of scores.
  loadings <- matrix(rnorm(24L), 12L)
  second <- reference_product(unclass(p), loadings)
  v <- list(x, rotation, p, loadings, second)
  bytes <- rws_serialize(v, "compact")
  expect_lt(length(bytes) - length(rws_serialize(v[1:4], "compact")), 300)
  expect_true(same_bits(rws_unserialize(bytes), v))

  # R wraps a vector whose attributes change while it is shared, as
  # princomp() does its loadings, and a factor is seen through the
  # wrapper.
  few <- rotation[, 1:3]
  loadings <- structure(few, class = "loadings")
  expect_true(is_altrep(loadings))
  v <- list(x, list(loadings = loadings, scores = reference_product(x, few)))
  bytes <- rws_serialize(v, "compact")
  expect_true(has_product(bytes))
  expect_true(same_bits(rws_unserialize(bytes), v))

  # A callback makes the writer copy the source and the factor, and the
  # product of the copies is the same. The list of the product has no
  # factor that it could carry.
  long <- matrix(rnorm(1200L), 30L)
  v <- list(x, long, base::sum, list(reference_product(x, long)))
  bytes <- rws_serialize(v, "compact")
  expect_true(has_product(bytes))
  expect_true(same_bits(rws_unserialize(bytes), v))

  # The product alone, with every other trial off, in a history that the
  # source starts.
  scope_compression_test(RWS_PRODUCTS = "1")
  for (factor in list(rotation, rotation[, 1:2])) {
    v <- list(x, factor, reference_product(x, factor))
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(v, mode)
      expect_true(has_product(bytes))
      expect_true(same_bits(rws_unserialize(bytes), v))
    }
  }
})

test_that("a matrix that is not the product is written as before", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set.seed(648)
  n <- 1300L
  x <- matrix(round(rnorm(n * 20L), 2), n)
  rotation <- matrix(rnorm(1200L), 20L)
  p <- reference_product(x, rotation)
  expect_true(has_product(rws_serialize(list(x, rotation, p), "compact")))

  expect_as_before <- function(v) {
    bytes <- with_and_without_products(v)
    expect_identical(bytes$with, bytes$without)
    expect_true(same_bits(rws_unserialize(bytes$with), v))
  }

  # Every bit of every element is compared: the last element moved by its
  # last place, a zero of the other sign, and a product that is not a
  # number, whose bits are the processor's.
  off <- p
  off[n, 60L] <- off[n, 60L] * (1 + 2^-52)
  expect_as_before(list(x, rotation, off))

  nothing <- x
  nothing[700L, ] <- 0
  zero <- reference_product(nothing, rotation)
  expect_identical(zero[700L, ], numeric(60L))
  expect_true(has_product(rws_serialize(list(nothing, rotation, zero), "compact")))
  zero[700L, 3L] <- -0
  expect_as_before(list(nothing, rotation, zero))

  missing <- x
  missing[5L, 2L] <- NA
  expect_as_before(list(missing, rotation, reference_product(missing, rotation)))
  missing[5L, 2L] <- Inf
  sparse <- replace(rotation, 2L, 0)
  expect_as_before(list(missing, sparse, reference_product(missing, sparse)))

  # Neither a result of one column nor a matrix of under 1,024 rows is
  # tried, and a result that takes less as blocks stays blocks.
  expect_as_before(list(x, rotation[, 1L], p[, 1L, drop = FALSE]))
  expect_as_before(list(x[1:1000, ], rotation, p[1:1000, ]))
  expect_as_before(list(x, matrix(0, 20L, 60L), matrix(0, n, 60L)))

  # The source is a matrix written before the product, and so is the
  # factor: as a key, or in the list of the product, which then carries
  # it.
  expect_as_before(list(rotation, p, x))
  expect_as_before(list(as.vector(x), rotation, p))
  expect_as_before(list(x, p, rotation))
  expect_true(has_product(rws_serialize(list(x, list(rotation = rotation[, 1:3], x = p[, 1:3])), "compact")))
  expect_as_before(list(x, list(x = p[, 1:3], rotation = rotation[, 1:3])))
  expect_as_before(list(x, rotation[, 1:3], list(x = p[, 1:3])))

  # A data.table's columns are neither a source nor a product, with no
  # other trial to say that it is one.
  scope_compression_test(RWS_PRODUCTS = "1")
  table <- structure(list(a = x, b = p), class = c("data.table", "data.frame"), row.names = 1:2)
  plain <- structure(list(a = x, b = p), class = "data.frame", row.names = 1:2)
  expect_false(has_product(rws_serialize(list(rotation, table), "compact")))
  expect_false(has_product(rws_serialize(list(table, rotation, p), "compact")))
  expect_true(has_product(rws_serialize(list(rotation, plain), "compact")))

  # each alone: the product in a table, and the source in one
  for (class in list(c("data.table", "data.frame"), "data.frame")) {
    held <- structure(list(b = p), class = class, row.names = 1:2)
    expect_identical(has_product(rws_serialize(list(x, rotation, held), "compact")), length(class) == 1L)
    holds <- structure(list(a = x), class = class, row.names = 1:2)
    expect_identical(has_product(rws_serialize(list(holds, rotation, p), "compact")), length(class) == 1L)
  }
})

test_that("a source has to be whole and in the history", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set.seed(649)
  n <- 1100L
  x <- matrix(sample.int(1000L, n * 4L, TRUE), n)
  rotation <- matrix(rnorm(8L), 4L)
  p <- reference_product(x, rotation)
  filler <- function(count) lapply(seq_len(count), function(i) rep(i, 1024L))

  # The history of row maps holds 32 literals of 1,024 elements or more.
  for (count in c(31L, 32L)) {
    v <- c(list(x), filler(count), list(rotation, p))
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_product(bytes), count == 31L)
    expect_true(same_bits(rws_unserialize(bytes), v))
  }

  # A key keeps all of a literal of up to 64 MiB, and a source over the
  # 24 MiB that it counts needs bit 31 too.
  for (rows in c(2047L, 2049L)) {
    large <- matrix(0, rows, 1536L)
    large[, 1:2] <- rnorm(2L * rows)
    wide <- matrix(rnorm(3072L), 1536L)
    scores <- reference_product(large, wide)
    v <- list(large, wide, scores)
    bytes <- rws_serialize(v, "compact")
    expect_true(has_product(bytes))
    expect_identical(has_feature(bytes, "long_keys"), rows == 2049L)
    expect_true(same_bits(rws_unserialize(bytes), v))

    # A reader that is not told to keep more than 24 MiB of a key has no
    # whole source for the product.
    if (rows == 2049L) {
      short <- redigest(set_features(bytes, "long_keys", value = FALSE))
      expect_error(rws_unserialize(short), "invalid matrix product source")
    }

    # The same holds of a factor, here one with two rows that are not
    # zero. A product this wide is computed a few rows at a time.
    columns <- if (rows == 2049L) 3073L else 3071L
    counts <- matrix(sample.int(1000L, 1024L * 1024L, TRUE), 1024L)
    long <- matrix(0, 1024L, columns)
    long[1:2, ] <- rnorm(2L * columns)
    counted <- matrix(0, 1024L, columns)
    for (l in 1:2)
      counted <- counted + counts[, l] %o% long[l, ]
    w <- list(counts, long, list(counted))
    bytes <- rws_serialize(w, "compact")
    expect_true(has_product(bytes))
    expect_identical(has_feature(bytes, "long_keys"), rows == 2049L)
    expect_true(same_bits(rws_unserialize(bytes), w))
    if (rows == 2049L) {
      short <- redigest(set_features(bytes, "long_keys", value = FALSE))
      expect_error(rws_unserialize(short), "invalid matrix product factor")
    }

    # After a callback the writer has only the first 24 MiB of a key.
    v <- list(large, wide, base::sum, scores)
    bytes <- rws_serialize(v, "compact")
    expect_identical(has_product(bytes), rows == 2047L)
    expect_false(has_feature(bytes, "long_keys"))
    expect_true(same_bits(rws_unserialize(bytes), v))
  }
})

test_that("a product checks its feature bit, type, flags, source, shape, factor and hash", {
  skip_if_not(replays_qr())
  # The wire layout, without the writer: a 32 by 32 integer matrix, which
  # needs no dimensions to be a source, 32 by 32 doubles, and the first
  # times two columns of small whole numbers, which every machine that
  # computes a product at all computes alike.
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "products")
  stored <- function(data) c(varints(length(data)), as.raw(0), data)
  doubles <- function(x) writeBin(as.double(x), raw())
  hash <- function(x) .Call(rws:::r_rws_qr_hash, as.double(x))
  m <- matrix(1:1024, 32L)
  d <- matrix((1:1024) / 8, 32L)
  factor <- matrix(c(1:32, 32:1) - 16, 32L)
  center <- (1:32) / 4
  scale <- rep(c(2, 4), 16L)
  stream <- function(
    result = m %*% factor,
    rows = 32L,
    columns = 2L,
    flags = 0L,
    slot = 0L,
    terms = doubles(factor),
    tag = 13L,
    first = m
  ) {
    data <- c(
      as.raw(c(17, 3, 13)), varints(1024), doubles(d),
      as.raw(12), varints(1024), writeBin(as.vector(first), raw()),
      as.raw(tag), product_marker, varints(rows), varints(columns), as.raw(c(flags, slot)), terms, hash(result),
      as.raw(31)
    )
    with_digest(c(header, stored(data)))
  }
  third <- function(...) rws_unserialize(stream(...))[[3]]

  expect_identical(third(), as.vector(m %*% factor))
  expect_identical(third(flags = 1L), as.vector(m %*% factor))
  swept <- sweep(m, 2L, center)
  expect_identical(
    third(swept %*% factor, flags = 2L, terms = c(doubles(factor), doubles(center))),
    as.vector(swept %*% factor)
  )
  scaled <- sweep(swept, 2L, scale, "/")
  expect_identical(
    third(scaled %*% factor, flags = 7L, terms = c(doubles(factor), doubles(center), doubles(scale))),
    as.vector(scaled %*% factor)
  )
  expect_identical(
    third(sweep(m, 2L, scale, "/") %*% factor, flags = 4L, terms = c(doubles(factor), doubles(scale))),
    as.vector(sweep(m, 2L, scale, "/") %*% factor)
  )
  # a double source, and the shape of the product need not be that of the
  # matrix the source was
  expect_identical(third(d %*% factor, slot = 1L), as.vector(d %*% factor))
  tall <- matrix(1:1024, 512L)
  expect_identical(
    third(tall %*% factor[1:2, ], rows = 512L, terms = doubles(factor[1:2, ])),
    as.vector(tall %*% factor[1:2, ])
  )
  expect_identical(
    third(tall %*% c(3, -2), rows = 512L, columns = 1L, terms = doubles(c(3, -2))),
    as.vector(tall %*% c(3, -2))
  )
  # the factor as a key: the doubles, with a row for each of 32 columns
  expect_identical(third(m %*% d, columns = 32L, flags = 8L, terms = as.raw(1)), as.vector(m %*% d))
  expect_identical(
    third(swept %*% d, columns = 32L, flags = 10L, terms = c(as.raw(1), doubles(center))),
    as.vector(swept %*% d)
  )

  for (tag in c(11, 12, 14, 15))
    expect_error(rws_unserialize(stream(tag = tag)), "invalid matrix product[)]")
  for (flags in c(16, 32, 64, 128, 255))
    expect_error(rws_unserialize(stream(flags = flags)), "invalid matrix product flags")
  for (slot in c(2, 31, 255))
    expect_error(rws_unserialize(stream(slot = slot)), "invalid matrix product source")
  for (rows in c(0, 3, 33, 2048))
    expect_error(rws_unserialize(stream(rows = rows)), "invalid matrix product dimensions")
  expect_error(rws_unserialize(stream(columns = 0L)), "invalid matrix product dimensions")
  # more terms than the input could hold
  expect_error(rws_unserialize(stream(rows = 1L, columns = 2^20)), "invalid matrix product dimensions|exceeds input size")
  # the factor is no key, is the integers, or has another size
  expect_error(rws_unserialize(stream(flags = 8L, terms = as.raw(2))), "invalid matrix product factor")
  expect_error(rws_unserialize(stream(columns = 32L, flags = 8L, terms = as.raw(0))), "invalid matrix product factor")
  expect_error(rws_unserialize(stream(columns = 2L, flags = 8L, terms = as.raw(1))), "invalid matrix product factor")
  # a product that is not what was saved, and one cut short
  expect_error(rws_unserialize(stream(result = m %*% factor + 1)), "was not restored as it was saved")
  # A file is compared with its checksum before the reader says so: damage
  # is the likelier cause. With the checksum of its bytes, it is the
  # arithmetic.
  changed <- stream(result = m %*% factor + 1)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  writeBin(c(changed[seq_len(length(changed) - digest_size)], tail(stream(), digest_size)), file)
  damaged <- tryCatch(rws_read(file), error = identity)
  expect_true(inherits(damaged, "rws_corrupt_error"))
  expect_match(conditionMessage(damaged), "checksum mismatch")
  writeBin(changed, file)
  inexact <- tryCatch(rws_read(file), error = identity)
  expect_true(inherits(inexact, "rws_error"))
  expect_false(inherits(inexact, "rws_corrupt_error"))
  expect_match(conditionMessage(inexact), "was not restored as it was saved")
  expect_error(rws_unserialize(stream(terms = doubles(factor)[-1L])))
  # a product with no literal before it has no history to look in
  alone <- c(as.raw(c(17, 1, 13)), product_marker, varints(c(32, 2)), as.raw(c(0, 0)), doubles(factor), hash(1), as.raw(31))
  expect_error(rws_unserialize(with_digest(c(header, stored(alone)))), "invalid matrix product source")

  header <- set_features(header, "products", value = FALSE)
  expect_error(rws_unserialize(stream()), "invalid matrix product[)]")
})

test_that("a reader computes the steps of a product as the stream says they were rounded", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  e <- 2^-52
  # the product of the second column is rounded before it is added to the
  # first, or is not
  x <- cbind(rep(e / 2, 1100L), 1 + e * seq_len(1100L))
  factor <- matrix(c(1, 1 + e, 2, 1 + 3 * e), 2L)
  twice <- reference_product(x, factor)
  once <- reference_product(x, factor, fused = TRUE)
  expect_identical(twice[1L, 1L], 1 + 2 * e)
  expect_identical(once[1L, 1L], 1 + 3 * e)

  written <- list(
    twice = rws_serialize(list(x, factor, twice), "compact"),
    once = rws_serialize(list(x, factor, once), "compact")
  )
  expect_true(has_product(written$twice))
  expect_true(has_product(written$once))
  expect_false(steps_fused(written$twice))
  expect_true(steps_fused(written$once))
  expect_true(same_bits(rws_unserialize(written$twice)[[3L]], twice))
  expect_true(same_bits(rws_unserialize(written$once)[[3L]], once))

  # Six columns take the loop of four steps at a time, and then two of one.
  wide <- cbind(x, x[, 2:1] / 3, x * 7)
  weights <- rbind(factor, factor / 5, factor[2:1, ] * 3)
  wide_twice <- reference_product(wide, weights)
  wide_once <- reference_product(wide, weights, fused = TRUE)
  expect_false(identical(wide_twice, wide_once))
  written$wide_twice <- rws_serialize(list(wide, weights, wide_twice), "compact")
  written$wide_once <- rws_serialize(list(wide, weights, wide_once), "compact")
  expect_true(has_product(written$wide_twice))
  expect_true(has_product(written$wide_once))
  expect_false(steps_fused(written$wide_twice))
  expect_true(steps_fused(written$wide_once))

  # Fused steps are computed all the same without FMA instructions, and
  # where fma() rounds twice. A machine whose loop of four steps rounds
  # otherwise takes one step at a time.
  for (machine in c("this", "without_fma", "rounds_twice", "four_otherwise")) {
    if (machine != "this")
      scope_fused_steps(machine)
    expect_identical(rws_serialize(list(x, factor, twice), "compact"), written$twice)
    expect_identical(rws_serialize(list(x, factor, once), "compact"), written$once)
    expect_identical(rws_serialize(list(wide, weights, wide_twice), "compact"), written$wide_twice)
    expect_identical(rws_serialize(list(wide, weights, wide_once), "compact"), written$wide_once)
    expect_true(same_bits(rws_unserialize(written$twice)[[3L]], twice))
    expect_true(same_bits(rws_unserialize(written$once)[[3L]], once))
    expect_true(same_bits(rws_unserialize(written$wide_twice)[[3L]], wide_twice))
    expect_true(same_bits(rws_unserialize(written$wide_once)[[3L]], wide_once))
  }

  # Where no steps round once, only steps that round twice are replayed:
  # a reader that has the others would compute other bits from fused ones
  # than this writer did.
  scope_fused_steps("never_once")
  expect_identical(qr_roundings(), c(twice = TRUE, once = FALSE))
  expect_identical(rws_serialize(list(x, factor, twice), "compact"), written$twice)
  expect_true(same_bits(rws_unserialize(written$twice)[[3L]], twice))
  expect_error(rws_unserialize(written$once), inexact)
  bytes <- rws_serialize(list(x, factor, once), "compact")
  expect_false(has_product(bytes))
  expect_true(same_bits(rws_unserialize(bytes)[[3L]], once))
})

test_that("a factor that costs more than the blocks is passed over for one that costs less", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # The first rows of the counts are zeros, as are those of the result,
  # which any factor gives. The draws would take more to carry than the
  # result takes as blocks, and the weights take less.
  set.seed(652)
  n <- 1100L
  counts <- matrix(0L, n, 8L)
  at <- 17:n
  counts[at, ] <- sample(0:3, length(at) * 8L, TRUE, prob = c(0.994, 0.002, 0.002, 0.002))
  draws <- matrix(rnorm(8L * 64L), 8L)
  weights <- matrix(as.double(sample(-2:2, 8L * 64L, TRUE)), 8L)
  v <- list(counts, draws, weights, reference_product(counts, weights))

  bytes <- with_and_without_products(v, "compact")
  expect_true(has_product(bytes$with))
  expect_lt(length(bytes$with), length(bytes$without))
  expect_true(same_bits(rws_unserialize(bytes$with), v))
})

test_that("a matrix of few rows takes a dictionary of them where that is less than a product", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # The rotation is too short for a key, so a product would carry it:
  # 4 KB of draws, against the eight rows that the scores have.
  set.seed(653)
  distinct <- matrix(sample.int(100L, 8L * 16L, TRUE), 8L)
  x <- distinct[sample.int(8L, 2048L, TRUE), ]
  rotation <- matrix(rnorm(16L * 32L), 16L)
  v <- list(x, rotation, reference_product(x, rotation))

  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_products(v, mode)
    expect_false(has_product(bytes$with))
    expect_true(has_feature(bytes$with, "matrix_rows"))
    expect_lte(length(bytes$with), length(bytes$without))
    expect_true(same_bits(rws_unserialize(bytes$with), v))
  }
})

test_that("a matrix of equal columns takes rows where those are less than a product", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # One row of the factor is not zero and is one value, so the columns
  # of the product are all the same, and what the other rows add to them
  # is zero. A product would carry the center: 2,048 draws.
  set.seed(654)
  x <- matrix(0L, 1024L, 2048L)
  x[, 1L] <- sample.int(2^30, 1024L)
  center <- rnorm(2048L)
  factor <- matrix(0, 2048L, 1024L)
  factor[1L, ] <- 1.37
  scores <- matrix((x[, 1L] - center[1L]) * 1.37, 1024L, 1024L)
  v <- list(x, center, factor, scores)

  bytes <- with_and_without_products(v, "compact")
  expect_true(has_feature(bytes$without, "wide"))
  expect_identical(bytes$with, bytes$without)
  expect_true(same_bits(rws_unserialize(bytes$with), v))
})

test_that("a vector whose class has a wrapper is no part of a product", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(655)
  x <- matrix(sample.int(1000L, 1100L * 4L, TRUE), 1100L)
  rotation <- matrix(rnorm(8L), 4L)
  center <- structure(runif(4L), class = "rws_kept_out")
  v <- list(x = x, center = center, rotation = rotation, scores = reference_product(x, rotation, center))
  expect_true(has_product(rws_serialize(v, "compact")))

  # The file is to hold what the wrapper returns, and not the values that
  # a product would carry.
  set_wrapper("rws_kept_out", function(x) "elsewhere", function(x) NULL)
  bytes <- rws_serialize(v, "compact")
  expect_false(has_product(bytes))
  expect_identical(rws_unserialize(bytes), replace(v, "center", list(NULL)))

  kept <- v
  kept$center <- unclass(center)
  class(kept$rotation) <- "rws_kept_out"
  bytes <- rws_serialize(kept, "compact")
  expect_false(has_product(bytes))
  expect_identical(rws_unserialize(bytes), replace(kept, "rotation", list(NULL)))

  # A wrapper can set another as it is called, for the class of a vector
  # that follows the product. A product carries no vector that its list
  # has yet to write, with a class or without one.
  set_wrapper("rws_kept_out")
  setter <- function(x) {
    set_wrapper("rws_kept_out", function(x) "elsewhere", function(x) NULL)
    "set"
  }
  set_wrapper("rws_setter", setter, function(x) NULL)
  late <- list(
    x = x,
    scores = v$scores,
    setter = structure(list(), class = "rws_setter"),
    center = center,
    rotation = rotation
  )
  bytes <- rws_serialize(late, "compact")
  expect_false(has_product(bytes))
  expect_identical(rws_unserialize(bytes), replace(late, c("setter", "center"), list(NULL)))

  # the product is written when it is first met, which can be as an
  # attribute of an element before the one that it is
  met <- c(late[1L], list(holder = structure(1L, scores = late$scores)), late[c(3:5, 2L)])
  set_wrapper("rws_kept_out")
  bytes <- rws_serialize(met, "compact")
  expect_false(has_product(bytes))
  expect_identical(rws_unserialize(bytes), replace(met, c("setter", "center"), list(NULL)))

  # one with a class that has no wrapper counts once it is written
  set_wrapper("rws_kept_out")
  class(late$center) <- "rws_other"
  expect_false(has_product(rws_serialize(late, "compact")))
  set_wrapper("rws_kept_out")
  expect_true(has_product(rws_serialize(late[c(1L, 4L, 5L, 2L, 3L)], "compact")))
  late$center <- unclass(center)
  set_wrapper("rws_kept_out")
  expect_false(has_product(rws_serialize(late, "compact")))
})

test_that("a square matrix times itself refers to it twice", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Eight columns are not zero, and a zero adds nothing to a column of
  # the product.
  set.seed(656)
  s <- matrix(0, 1024L, 1024L)
  s[, sample.int(1024L, 8L)] <- rnorm(8L * 1024L)
  at <- which(s != 0, arr.ind = TRUE)
  squared <- matrix(0, 1024L, 1024L)
  for (k in seq_len(nrow(at))) {
    l <- at[k, 1L]
    j <- at[k, 2L]
    squared[, j] <- squared[, j] + s[l, j] * s[, l]
  }

  # In a list of its own the square has no factor to carry, and beside
  # the matrix it carries none.
  for (v in list(list(s, list(squared)), list(s, squared))) {
    bytes <- with_and_without_products(v, "compact")
    expect_true(has_product(bytes$with))
    expect_lt(length(bytes$with), length(bytes$without))
    expect_true(same_bits(rws_unserialize(bytes$with), v))
  }
  expect_lte(
    length(rws_serialize(list(s, squared), "compact")),
    length(rws_serialize(list(s, list(squared)), "compact"))
  )
})

test_that("a list of more than 64 elements is not searched for a factor", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  set.seed(651)
  x <- matrix(as.double(sample.int(50L, 2200L, TRUE)), 1100L)
  factor <- matrix(c(1, -2, 3, 5, 4, -1), 2L)
  short <- c(list(x, factor, reference_product(x, factor)), rep(list(NULL), 61L))
  long <- c(short, list(NULL))

  expect_true(has_product(rws_serialize(short, "compact")))
  expect_false(has_product(rws_serialize(long, "compact")))
  expect_true(same_bits(rws_unserialize(rws_serialize(short, "compact")), short))
  expect_true(same_bits(rws_unserialize(rws_serialize(long, "compact")), long))
})

test_that("a product that its stream could not expand to is written as blocks", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Constant matrices take a few bytes, and their product would take no
  # more: fewer than a reader lets 32 MiB come from.
  x <- matrix(0, 2048L, 2L)
  factor <- matrix(1, 2L, 2048L)
  v <- list(x, factor, x %*% factor)
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(v, mode)
    expect_false(has_product(bytes))
    expect_true(same_bits(rws_unserialize(bytes), v))
  }
})

test_that("a product requires exact arithmetic", {
  skip_if(any(qr_roundings()))
  set.seed(650)
  x <- matrix(sample.int(100L, 4400L, TRUE), 1100L)
  factor <- matrix(c(1, -2, 3, 5, 4, -1, 2, 7), 4L)
  v <- list(x, factor, x %*% factor)
  bytes <- rws_serialize(v, "compact")
  expect_false(has_product(bytes))
  expect_true(same_bits(rws_unserialize(bytes), v))
})

test_that("the trial of a product gives way to an interrupt", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  # The trial runs inside a literal, where the write takes no interrupt
  # until the literal is written, and a large product takes seconds. So a
  # trial that sees an interrupt ends, and the matrix is written as it is
  # without one. Matrices this small do not bring the write to look by
  # itself.
  set.seed(651)
  x <- matrix(sample.int(100L, 4400L, TRUE), 1100L)
  factor <- matrix(rnorm(8L), 4L)
  v <- list(x, factor, reference_product(x, factor))
  taken <- 0
  resume <- function(condition) {
    taken <<- taken + 1
    invokeRestart("resume")
  }

  mode <- "compact"
  bytes <- with_and_without_products(v, mode)
  expect_true(has_product(bytes$with))

  # R looks for an interrupt too, and where it takes this one before the
  # write comes to the matrix, the trial sees none and the product is
  # written: only then is the write tried again.
  for (attempt in 1:5) {
    taken <- 0
    result <- withCallingHandlers(
      .Call(rws:::r_rws_serialize_interrupted, v, mode, FALSE),
      interrupt = resume
    )
    early <- taken == 1 && !result[[2L]] && identical(result[[1L]], bytes$with)
    if (!early)
      break
  }
  expect_identical(taken, 1)
  expect_false(result[[2L]])
  expect_true(identical(result[[1L]], bytes$without))

  # While R holds interrupts off there is none to take, and the trial
  # runs.
  taken <- 0
  result <- withCallingHandlers(
    .Call(rws:::r_rws_serialize_interrupted, v, mode, TRUE),
    interrupt = resume
  )
  expect_identical(taken, 0)
  expect_true(result[[2L]])
  expect_true(identical(result[[1L]], bytes$with))
})
