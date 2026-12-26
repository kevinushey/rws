source("fixtures/values.R", local = TRUE)

# Isolate lookahead from wrappers registered by other tests.
prediction_bytes <- function(x, mode = "compact", wrap = FALSE) {
  bytes <- rws_serialize(x, mode, wrap = wrap)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  bytes
}

test_that("only compact tries exact predictions by default", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  bytes <- prediction_bytes(x)
  expect_true(has_feature(bytes, "predictions"))
  expect_true(has_feature(prediction_bytes(x[c("fit", "data", "held")], wrap = TRUE), "predictions"))
  expect_false(has_feature(prediction_bytes(x, "balanced"), "predictions"))
  Sys.setenv(RWS_PREDICTIONS = "1")
  expect_true(has_feature(prediction_bytes(x, "balanced"), "predictions"))
  expect_false(has_feature(prediction_bytes(x, "fast"), "predictions"))
  Sys.setenv(RWS_PREDICTIONS = "0")
  without <- prediction_bytes(x)
  expect_false(has_feature(without, "predictions"))
  expect_gt(length(without) - length(bytes), 4 * nrow(x$held))
})

test_that("prediction trials require the histories their terms use", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  expect_true(has_feature(prediction_bytes(x), "predictions"))
  for (switch in c("RWS_ROW_MAPS", "RWS_STRING_ROW_MAPS", "RWS_DERIVED")) {
    set_compression_switches("0", switch)
    bytes <- prediction_bytes(x)
    expect_false(has_feature(bytes, "predictions"))
    if (switch == "RWS_DERIVED")
      expect_false(has_feature(bytes, "mapped_keys"))
    Sys.unsetenv(switch)
  }
})

test_that("a numeric prediction skips an aliased coefficient and needs no string history", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_STRING_ROW_MAPS = "0")
  k <- fixture_keys(2300L)
  d <- data.frame(x = k, alias = k, count = k %% 47L)
  d$value <- 1.3 + d$x * 0.17 - d$count * 0.27
  fit <- list(coefficients = c("(Intercept)" = 1.3, x = 0.17, alias = NA_real_, count = -0.27))
  expect_true(has_feature(prediction_bytes(list(d, fit)), "predictions"))
})

test_that("a table can precede its fit in a workspace or follow it in a list", {
  scope_envvars(compression_switches)
  set.seed(712)
  data <- data.frame(
    x = rnorm(6100), count = sample.int(100, 6100, TRUE),
    group = sample(letters[1:4], 6100, TRUE), y = rnorm(6100), stringsAsFactors = FALSE
  )
  fit <- eval(quote(lm(y ~ x + count + group, data = d)), list(d = data[1:2000, ]), globalenv())
  held <- data[2001:6100, ]
  expected <- predict(fit, newdata = held)
  held$value <- expected
  attr(held$value, "note") <- "held out"
  v <- list(fit = fit, held = held, other = held$value)
  bytes <- rws_serialize(v, "compact")
  out <- rws_unserialize(bytes)
  if (own_blas() && replays_qr())
    expect_true(has_feature(bytes, "predictions"))
  expect_true(identical(out$held, held, num.eq = FALSE))
  expect_true(same_object(out$other, out$held$value))
  expect_true(identical(predict(out$fit, out$held), expected, num.eq = FALSE))

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  env <- list2env(v, parent = emptyenv())
  delayedAssign("later", stop("forced"), eval.env = baseenv(), assign.env = env)
  makeActiveBinding("active", eval(quote(function() stop("active")), baseenv()), env)
  # Packages loaded by other tests can have registered wrappers. This
  # test needs the table to use its classed fit before it is written.
  rws_save(file, env, "compact", force = FALSE, wrap = FALSE)
  if (own_blas() && replays_qr())
    expect_true(has_feature(readBin(file, "raw", file.size(file)), "predictions"))
  restored <- new.env(parent = emptyenv())
  rws_load(file, restored)
  expect_true(identical(restored$held, held, num.eq = FALSE))
  expect_true(identical(predict(restored$fit, restored$held), expected, num.eq = FALSE))
})

test_that("a replayed prediction supplies the payload of a distinct copy", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  k <- fixture_keys(4100L)
  d <- data.frame(x = k / 73, count = k %% 47L)
  d$value <- 1.3 + d$x * 0.17 - d$count * 0.27
  fit <- list(coefficients = c("(Intercept)" = 1.3, x = 0.17, count = -0.27))
  expect_false(has_feature(prediction_bytes(list(d, fit)), "payloads"))
  copy <- d$value[]
  expect_false(same_object(copy, d$value))
  bytes <- prediction_bytes(list(d, fit, copy))
  expect_true(has_feature(bytes, "predictions"))
  expect_true(has_feature(bytes, "payloads"))
  out <- rws_unserialize(bytes)
  expect_false(same_object(out[[1]]$value, out[[3]]))
})

test_that("predictions use the column names of a wrapped table", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  wide <- x$held
  wide[sprintf("fill%02d", 1:59)] <- 0L
  bare <- lapply(seq_along(wide), function(i) wide[[i]])
  framed <- bare
  names(framed) <- names(wide)
  attributes(framed) <- attributes(wide)
  skip_if_not(is_altrep(framed))
  expect_true(same_object(altrep_data1(framed), bare))
  expect_true(has_feature(prediction_bytes(list(framed, x$fit)), "predictions"))
})

test_that("both roundings are tried and a last-row mismatch or missing value falls back", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # Ordinary derived blocks already predict a single affine term.
  Sys.setenv(RWS_DERIVED = "0")
  set.seed(713)
  x <- runif(3100L)
  beta <- c("(Intercept)" = 1.31, x = -0.711)
  d <- data.frame(x = x, y = beta[1] + beta[2] * x)
  fused <- .Call(rws:::r_rws_qr_fma, rep(beta[2], length(x)), x, rep(beta[1], length(x)))
  expect_false(identical(fused, d$y))
  value <- function(d) list(d, list(coefficients = beta))
  trial <- function(d) has_feature(prediction_bytes(value(d)), "predictions")

  twice <- prediction_bytes(value(d))
  once <- prediction_bytes(value(transform(d, y = fused)))
  expect_true(has_feature(twice, "predictions"))
  expect_true(has_feature(once, "predictions"))
  for (v in c(NA_real_, NaN, Inf, -Inf, d$y[length(x)] + .Machine$double.eps)) {
    changed <- d
    changed$y[length(x)] <- v
    expect_false(trial(changed))
  }
  # Even a bit-for-bit match is ineligible if the result is infinite.
  infinite <- d
  infinite$x[length(x)] <- Inf
  infinite$y[length(x)] <- -Inf
  expect_false(trial(infinite))
  expect_false(trial(d[1:1023, ]))
  expect_false(has_feature(prediction_bytes(list(d)), "predictions"))
  expect_false(has_feature(prediction_bytes(list(d, list(coefficients = unname(beta)))), "predictions"))
  scope_fused_steps("never_once")
  refused <- tryCatch(rws_unserialize(once), error = identity)
  expect_s3_class(refused, "rws_unsupported_error")
  expect_true(identical(rws_unserialize(twice), value(d), num.eq = FALSE))
  expect_false(trial(transform(d, y = fused)))
  expect_true(trial(d))
})

test_that("prediction replay distinguishes the sign of zero in the final band", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_DERIVED = "0")
  x <- fixture_keys(3100L) / 73
  x[3100L] <- 0
  d <- data.frame(x = x, value = 0.711 * x)
  fit <- list(coefficients = c(x = 0.711))
  expect_true(has_feature(prediction_bytes(list(d, fit)), "predictions"))
  expect_true(has_feature(prediction_bytes(list(d$x, d, fit)), "predictions"))
  d$value[3100L] <- fixture_negative_zero
  bytes <- prediction_bytes(list(d, fit))
  expect_false(has_feature(bytes, "predictions"))
  expect_identical(1 / rws_unserialize(bytes)[[1]]$value[3100L], -Inf)
})

test_that("ineligible coefficients leave room for a later fit", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  ineligible <- list(
    1,
    setNames(numeric(), character()),
    setNames(numeric(65), rep("x", 65)),
    setNames(1, ""),
    setNames(1, NA_character_),
    c("(Intercept)" = 1),
    c(x = NA_real_),
    c("(Intercept)" = 1, x = Inf)
  )
  for (beta in ineligible) {
    before <- lapply(seq_len(16L), function(i) list(coefficients = beta[]))
    expect_true(has_feature(prediction_bytes(c(before, x)), "predictions"))
  }
})

test_that("a prediction must resolve at least one term besides the intercept", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_DERIVED = "0")
  # Eight blocks make even the constant response worth replaying.
  d <- data.frame(x = rep(1:83, length.out = 2^18), value = 1.31)
  missing <- list(coefficients = c("(Intercept)" = 1.31, absent = 0))
  present <- list(coefficients = c("(Intercept)" = 1.31, x = 0))
  expect_false(has_feature(prediction_bytes(list(d, missing)), "predictions"))
  expect_true(has_feature(prediction_bytes(list(d, present)), "predictions"))
})

test_that("a repeated coefficient vector takes one slot", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  repeated <- rep(list(list(coefficients = c(x = 5.25))), 16)
  expect_true(has_feature(prediction_bytes(c(repeated, x)), "predictions"))

  # With wrappers, neither path to the same vector permits early use.
  set_wrapper("unrelated_prediction", identity, identity)
  classed <- structure(x$fit, class = "prediction_fit")
  for (fits in list(list(classed, x$fit), list(x$fit, classed))) {
    tables <- list(x$data, x$held)
    expect_false(has_feature(prediction_bytes(c(tables, fits), wrap = TRUE), "predictions"))
    expect_true(has_feature(prediction_bytes(c(fits, tables), wrap = TRUE), "predictions"))
  }
})

test_that("shared predictors take precedence over newer columns of the same name", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  k <- fixture_keys(4600L)
  data <- data.frame(x = k / 73, count = k %% 47L)
  first <- data[seq_len(nrow(data)) %% 3L != 0L, ]
  shadow <- data.frame(x = first$x + 3000, count = first$count + 300L)
  held <- first
  held$value <- 1.3 + held$x * 0.17 - held$count * 0.27
  fit <- list(coefficients = c("(Intercept)" = 1.3, x = 0.17, count = -0.27))
  expect_true(has_feature(prediction_bytes(list(first, shadow, held, fit)), "predictions"))

  # With the full table first, the shared columns are in the mapped history.
  bytes <- prediction_bytes(list(data, first, shadow, held, fit))
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(has_feature(bytes, "mapped_keys"))
  expect_true(has_feature(bytes, "predictions"))
})

test_that("a callback leaves mapped predictors available by name", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  wrap <- function(x) {
    called <<- TRUE
    unclass(x)
  }
  set_wrapper("prediction_marker", wrap, function(x) structure(x, class = "prediction_marker"))
  k <- fixture_keys(4100L)
  d <- data.frame(x = k / 73, count = k %% 47L)
  fit <- list(coefficients = c("(Intercept)" = 1.3, x = 0.17, count = -0.27))
  set.seed(716)
  # A permutation keeps the original and mapped columns the same length.
  for (rows in list(seq_len(nrow(d)) %% 3L != 0L, sample.int(nrow(d)))) {
    held <- d[rows, ]
    row.names(held) <- NULL
    held$value <- 1.3 + held$x * 0.17 - held$count * 0.27
    # The callback copies both numeric histories before value is written.
    called <- FALSE
    attr(held$count, "note") <- structure(42L, class = "prediction_marker")
    bytes <- prediction_bytes(list(fit, d, held), wrap = TRUE)
    expect_true(called)
    expect_true(has_feature(bytes, "row_maps"))
    expect_true(has_feature(bytes, "mapped_keys"))
    expect_true(has_feature(bytes, "predictions"))
  }
})

test_that("a shared string predictor can be written before the first row map source", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  for (first in list(x$held["unit"], x$held$unit)) {
    bytes <- prediction_bytes(list(x$fit, first, x$held))
    expect_true(has_feature(bytes, "predictions"))
  }
})

test_that("a shared string predictor takes precedence over a newer column of the same name", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  first <- x$held[names(x$held) != "value"]
  shadow <- first
  shadow$unit <- rev(first$unit)
  bytes <- prediction_bytes(list(first, shadow, x$held, x$fit))
  expect_true(has_feature(bytes, "predictions"))
})

test_that("a mapped string predictor takes precedence over a shorter table's column", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  shadow <- data.frame(unit = rev(x$held$unit), other = x$held$x, stringsAsFactors = FALSE)
  bytes <- prediction_bytes(list(x$data, shadow, x$held, x$fit))
  expect_true(has_feature(bytes, "string_rows"))
  expect_true(has_feature(bytes, "predictions"))
})

test_that("a prediction can only select strings through a map already written", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_COLUMN_ORDER = "0")
  x <- fixture_predictions()
  held <- x$held
  held$value <- 2.8 * (held$unit == "b")
  fit <- list(coefficients = c(unitb = 2.8))
  for (order in list(c("value", "x"), c("x", "value"))) {
    bytes <- prediction_bytes(list(x$data, held[c(order, "count", "unit")], fit))
    expect_true(has_feature(bytes, "row_maps"))
    expect_true(has_feature(bytes, "string_rows"))
    expect_identical(has_feature(bytes, "predictions"), order[1L] == "x")
  }
})

test_that("a row map can select strings without changing the number of rows", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set.seed(712)
  n <- 4100L
  d <- data.frame(a = rnorm(n), b = rnorm(n), unit = sample(letters[1:3], n, TRUE), stringsAsFactors = FALSE)
  fit <- list(coefficients = c(a = 0.17, b = -0.27, unitb = 2.8, unitc = 0.1))
  for (replace in c(FALSE, TRUE)) {
    held <- d[sample.int(n, n, replace = replace), ]
    row.names(held) <- NULL
    held$value <- with(held, a * 0.17 - b * 0.27 + (unit == "b") * 2.8 + (unit == "c") * 0.1)
    bytes <- prediction_bytes(list(d, held, fit))
    expect_true(has_feature(bytes, "row_maps"))
    expect_true(has_feature(bytes, "string_rows"))
    expect_true(has_feature(bytes, "predictions"))
  }
})

test_that("a direct term checks strings omitted by a sample of the same column", {
  skip_if_not(qr_roundings()[["twice"]] && isTRUE(l10n_info()[["UTF-8"]]))
  scope_envvars(compression_switches)
  marked <- "caf\u00e9"
  native <- marked
  Encoding(native) <- "unknown"
  skip_if_not(Encoding(native) == "unknown" && Encoding(marked) == "UTF-8")
  set.seed(1421)
  n <- 4100L
  d <- data.frame(a = rnorm(n), b = rnorm(n), unit = sample(letters[1:3], n, TRUE), stringsAsFactors = FALSE)
  d$unit[1] <- marked
  take <- sample.int(n - 1L, n, replace = TRUE)
  beta <- c(a = 0.17, b = -0.27, unitb = 2.8, setNames(0.1, paste0("original", marked)))
  fit <- list(coefficients = beta)
  for (last in list("x", native)) {
    d$unit[n] <- last
    held <- d[take, ]
    row.names(held) <- NULL
    held$original <- d$unit
    held$value <- with(held, a * 0.17 - b * 0.27 + (unit == "b") * 2.8 + (seq_len(n) == 1L) * 0.1)
    bytes <- prediction_bytes(list(d, held, fit))
    expect_true(has_feature(bytes, "row_maps"))
    expect_true(has_feature(bytes, "string_rows"))
    expect_identical(has_feature(bytes, "predictions"), identical(last, "x"))
  }
})

test_that("a nested prediction uses its own columns while the outer table holds a map", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_CONTEXTS = "0", RWS_PREDICTIONS = "1")
  set.seed(716)
  d <- data.frame(
    a = rnorm(4100), b = rnorm(4100), unit = sample(letters[1:3], 4100, TRUE),
    stringsAsFactors = FALSE
  )
  held <- d[-1L, c("a", "b")]
  # The outer map would select unit too, but only the outer table
  # can emit or reuse it. The nested table needs its own string key.
  child <- data.frame(
    x = rnorm(nrow(held)), z = rnorm(nrow(held)), unit = d$unit[-1L],
    stringsAsFactors = FALSE
  )
  child$value <- child$x * 0.17 - child$z * 0.27 + (child$unit == "b") * 2.8
  held$nested <- child
  fit <- list(coefficients = c(x = 0.17, z = -0.27, unitb = 2.8))
  for (mode in c("compact", "balanced")) {
    for (order in list(c("nested", "a", "b"), c("a", "nested", "b"))) {
      bytes <- prediction_bytes(list(d, held[order], fit), mode)
      expect_true(has_feature(bytes, "row_maps"))
      expect_true(has_feature(bytes, "predictions"))
      # A string term itself sets the string_rows bit. Without a
      # matching prediction, only a use of the outer map could set it.
      miss <- list(coefficients = c(unitb = 1))
      bytes <- prediction_bytes(list(d, held[order], miss), mode)
      expect_true(has_feature(bytes, "row_maps"))
      expect_false(has_feature(bytes, "string_rows"))
    }
  }
})

test_that("a nested prediction cannot shadow the outer table's row sources", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches, RWS_CONTEXTS = "0")
  set.seed(716)
  n <- 4100L
  frame <- function() {
    data.frame(a = rnorm(n), b = rnorm(n), unit = sample(letters[1:3], n, TRUE), stringsAsFactors = FALSE)
  }
  d <- frame()
  held <- d[sample.int(n), ]
  row.names(held) <- NULL
  child <- frame()
  child$value <- child$a * 0.17 - child$b * 0.27 + (child$unit == "b") * 2.8
  held$nested <- child
  fit <- list(coefficients = c(a = 0.17, b = -0.27, unitb = 2.8))
  bytes <- prediction_bytes(list(d, held[c("nested", "a", "b", "unit")], fit))
  expect_true(has_feature(bytes, "row_maps"))
  expect_true(has_feature(bytes, "predictions"))
})

test_that("a costly exact fit leaves a cheaper exact fit in the running", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  Sys.setenv(RWS_DERIVED = "0")
  x <- fixture_keys(1200L) %% 32L + 1L
  unused <- paste0("v", 1:63)
  g <- factor(rep("a", length(x)), levels = c("a", unused))
  d <- data.frame(x = x, g = g, y = 0.71 * x)
  cheap <- list(coefficients = c(x = 0.71))
  costly <- list(coefficients = c(x = 0.71, setNames(rep(1, 63), paste0("g", unused))))
  expect_false(has_feature(prediction_bytes(list(d, costly)), "predictions"))
  expect_true(has_feature(prediction_bytes(list(d, costly, cheap)), "predictions"))
  expect_true(has_feature(prediction_bytes(list(d, cheap, costly)), "predictions"))
})

test_that("a prediction between two numeric blocks counts as mixed with its metadata", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  Sys.setenv(RWS_PREDICTIONS = "1", RWS_DERIVED = "0")
  set.seed(715)
  x <- runif(4200)
  d <- data.frame(x = x, y = 1.31 - 0.711 * x)
  metadata <- function(d) {
    obj <- list(list(coefficients = c("(Intercept)" = 1.31, x = -0.711)), d)
    expect_true(has_feature(prediction_bytes(obj, "balanced", wrap = TRUE), "predictions"))
    .Call(rws:::r_rws_diagnostics, obj)[["metadata"]]
  }
  # A following large column flushes the prediction before any names
  # are written. The block still contains both numbers and metadata.
  expect_identical(metadata(cbind(d, z = runif(4200))), metadata(d))
})

test_that("ordered factors use the writer's polynomial contrasts", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set.seed(714)
  d <- data.frame(x = runif(4600), grade = ordered(sample(letters[1:6], 4600, TRUE)))
  weights <- c("(Intercept)" = 0.37, x = -1.3, grade.L = 5.1, grade.Q = 0.7, grade.C = 2, "grade^4" = 0.8)
  fit <- list(coefficients = weights)
  held <- d[1:2300, ]
  contrasts <- contr.poly(6)[as.integer(held$grade), ]
  held$value <- 0.37 + held$x * -1.3 + contrasts[, 1] * 5.1 + contrasts[, 2] * 0.7 +
    contrasts[, 3] * 2 + contrasts[, 4] * 0.8
  for (x in list(list(held, fit), list(d, held, fit))) {
    bytes <- prediction_bytes(x)
    expect_true(has_feature(bytes, "predictions"))
  }
  held$value[2300] <- held$value[2300] + 1
  expect_false(has_feature(prediction_bytes(list(held, fit)), "predictions"))
})

test_that("a repeated wide digit column keeps its string positions for later references", {
  scope_envvars(compression_switches)
  x <- fixture_keys(1200L)
  labels <- sprintf("%.0f", 3e9 + x)
  labels[1200L] <- labels[1L]
  d <- data.frame(x = x, label = labels, stringsAsFactors = FALSE)
  # The synthetic doubles either match these coefficients or lose
  # immediately. Neither trial may borrow the digit encoder's plan.
  for (offset in c(3e9, 1)) {
    fit <- list(coefficients = c("(Intercept)" = offset, x = 1))
    bytes <- prediction_bytes(list(d, fit, labels[c(1:40, 1200L, 40:1)]))
    expect_true(has_feature(bytes, "digits"))
    expect_false(has_feature(bytes, "predictions"))
  }
})

test_that("a class wrapper can keep a fit or its coefficients out of the file", {
  scope_envvars(compression_switches)
  set_wrapper("hidden_prediction", function(x) "hidden", function(x) NULL)
  x <- fixture_predictions()
  class(x$fit$coefficients) <- "hidden_prediction"
  expect_false(has_feature(rws_serialize(x, "compact"), "predictions"))
  x <- fixture_predictions()
  class(x$fit) <- "hidden_prediction"
  expect_false(has_feature(rws_serialize(x, "compact"), "predictions"))
})

test_that("wrapped fits and coefficients leave room for a visible fit", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  set_wrapper("hidden_prediction", function(x) "hidden", identity)
  x <- fixture_predictions()
  for (hide_fit in c(TRUE, FALSE)) {
    hidden <- lapply(seq_len(16L), function(i) {
      fit <- list(coefficients = c(x = i + 0.5))
      if (hide_fit)
        class(fit) <- "hidden_prediction"
      else
        class(fit$coefficients) <- "hidden_prediction"
      fit
    })
    bytes <- rws_serialize(c(hidden, list(x$fit, x$held)), "compact")
    expect_true(has_feature(bytes, "predictions"))
    out <- rws_unserialize(bytes)
    expect_true(identical(out[[18L]], x$held, num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("a wrapper on the whole list can keep a fit out of the file", {
  scope_envvars(compression_switches)
  x <- structure(fixture_predictions(), class = "prediction_bundle")
  set_wrapper("prediction_bundle", function(x) x$held, identity)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "predictions"))
  expect_true(identical(rws_unserialize(bytes), x$held, num.eq = FALSE, single.NA = FALSE))
  plain <- rws_serialize(x, "compact", wrap = FALSE)
  if (qr_roundings()[["twice"]])
    expect_true(has_feature(plain, "predictions"))
  expect_true(identical(rws_unserialize(plain), x, num.eq = FALSE, single.NA = FALSE))

  # Even if the wrapper writes the vector first, the original list
  # must not supply hints about fits absent from its representation.
  pair <- function(x) list(x$fit$coefficients, x$held)
  set_wrapper("prediction_bundle", pair, identity)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "predictions"))
  expect_true(identical(rws_unserialize(bytes), pair(x), num.eq = FALSE, single.NA = FALSE))
})

test_that("lookahead after a callback requires the pending fit to still be present", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  for (remove in c(TRUE, FALSE)) {
    x <- fixture_predictions()
    state <- new.env(parent = emptyenv())
    swap <- replacing_when_written(state, 4L, if (remove) NULL else x$fit)
    input <- list(swap, x$data, x$held, x$fit)
    state$value <- input
    bytes <- rws_serialize(input, "compact", wrap = FALSE)
    out <- rws_unserialize(bytes)
    expect_identical(is.null(out[[4L]]), remove)
    expect_identical(has_feature(bytes, "predictions"), !remove)
    expect_true(identical(out[[3L]], x$held, num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("workspace lookahead rechecks the coefficient vector after a callback", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  for (remove in c(TRUE, FALSE)) {
    x <- fixture_predictions()
    beta <- x$fit$coefficients
    attr(x$data$x, "swap") <- replacing_when_written(x$fit, 1L, if (remove) NULL else beta)
    env <- list2env(x, parent = emptyenv())
    rws_save(file, env, "compact", wrap = FALSE)
    bytes <- readBin(file, "raw", file.size(file))
    restored <- new.env(parent = emptyenv())
    rws_load(file, restored)
    expect_identical(is.null(restored$fit$coefficients), remove)
    expect_identical(has_feature(bytes, "predictions"), !remove)
    expect_true(identical(restored$held, x$held, num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("a prediction uses the coefficient values sent to the reader", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  # Changing the slope of an all-zero column leaves every predicted
  # byte intact. The coefficient itself must still match the fit.
  input <- function(to) {
    x <- fixture_predictions()
    x$held$zero <- 0
    x$held <- x$held[c("x", "count", "unit", "size", "zero", "value")]
    x$fit$coefficients <- c(x$fit$coefficients, zero = 3.8)
    x$swap <- changing_when_written(x$fit$coefficients, to)
    x
  }
  late <- function(to) {
    x <- input(to)
    rws_serialize(x[c("data", "held", "swap", "fit")], "compact", wrap = FALSE)
  }
  expect_error(late(-1), "prediction coefficients changed while writing")
  bytes <- late(3.8)
  expect_true(has_feature(bytes, "predictions"))
  expect_true(identical(rws_unserialize(bytes)$held, input(3.8)$held, num.eq = FALSE))

  for (reference in c(TRUE, FALSE)) {
    x <- input(-1)
    first <- if (reference) x$fit$coefficients else x$fit
    obj <- list(first, x$swap, x$data, x$held, x$fit)
    bytes <- rws_serialize(obj, "compact", wrap = FALSE)
    expect_identical(x$fit$coefficients[["zero"]], -1)
    expect_false(has_feature(bytes, "predictions"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[5L]]$coefficients[["zero"]], 3.8)
    expect_true(identical(out[[4L]], x$held, num.eq = FALSE, single.NA = FALSE))
  }

  # Restoring the original vector after the fit went out cannot
  # change the bytes already sent.
  x <- input(-1)
  undo <- changing_when_written(x$fit$coefficients, 3.8)
  obj <- list(x$swap, x$fit, undo, x$data, x$held)
  bytes <- rws_serialize(obj, "compact", wrap = FALSE)
  expect_identical(x$fit$coefficients[["zero"]], 3.8)
  expect_false(has_feature(bytes, "predictions"))
  expect_identical(rws_unserialize(bytes)[[2L]]$coefficients[["zero"]], -1)
})

test_that("a fit removed after replay prevents committing the stream", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  input <- function() {
    x <- fixture_predictions()
    state <- new.env(parent = emptyenv())
    swap <- replacing_when_written(state, 4L, NULL)
    state$value <- list(x$data, x$held, swap, x$fit)
    state$value
  }
  error <- "prediction coefficients changed while writing"
  expect_error(rws_serialize(input(), "compact", wrap = FALSE), error)

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_write("previous", file)
  expect_error(rws_write(input(), file, "compact", wrap = FALSE), error)
  expect_identical(rws_read(file), "previous")

  x <- fixture_predictions()
  attr(x$held$value, "swap") <- replacing_when_written(x$fit, 1L, NULL)
  env <- list2env(x, parent = emptyenv())
  expect_error(rws_save(file, env, "compact", wrap = FALSE), error)
  expect_identical(rws_read(file), "previous")

  # A trial that never emitted a prediction created no dependency.
  Sys.setenv(RWS_PREDICTIONS = "0")
  expect_null(rws_unserialize(rws_serialize(input(), "compact", wrap = FALSE))[[4L]])
})

test_that("an ALTREP callback can replace a pending fit in a list", {
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  set_wrapper("hidden_fit", function(x) "hidden", identity)
  state <- new.env(parent = emptyenv())
  replacement <- structure(x$fit, class = "hidden_fit")
  swap <- replacing_when_written(state, 4L, replacement)
  input <- list(x$data, x$held, swap, x$fit)
  state$value <- input
  bytes <- rws_serialize(input, "compact")
  expect_identical(input[[4L]], replacement)
  expect_false(has_feature(bytes, "predictions"))
  out <- rws_unserialize(bytes)
  expect_identical(out[[4L]], "hidden")
  expect_true(identical(out[[2L]], x$held, num.eq = FALSE, single.NA = FALSE))
})

test_that("a workspace wrapper can replace a pending fit binding", {
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  attr(x$held$count, "note") <- structure(42L, class = "replace_fit")
  env <- list2env(x, parent = emptyenv())
  replace <- function(x) {
    class(env$fit) <- "hidden_fit"
    unclass(x)
  }
  set_wrapper("replace_fit", replace, function(x) structure(x, class = "replace_fit"))
  set_wrapper("hidden_fit", function(x) "hidden", identity)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  rws_save(file, env, "compact", wrap = FALSE)
  if (qr_roundings()[["twice"]])
    expect_true(has_feature(readBin(file, "raw", file.size(file)), "predictions"))
  expect_identical(env$fit, x$fit)

  rws_save(file, env, "compact")
  expect_false(has_feature(readBin(file, "raw", file.size(file)), "predictions"))
  restored <- new.env(parent = emptyenv())
  rws_load(file, restored)
  expect_identical(restored$fit, "hidden")
  expect_true(identical(restored$held, x$held, num.eq = FALSE, single.NA = FALSE))
})

test_that("a wrapper can hide a fit or its coefficients after a table is written", {
  scope_envvars(compression_switches)
  setter <- function(x) {
    set_wrapper("private_fit", function(x) "hidden", function(x) NULL)
    "set"
  }
  set_wrapper("add_wrapper", setter, function(x) NULL)
  for (hide_fit in c(TRUE, FALSE)) {
    set_wrapper("private_fit")
    x <- fixture_predictions()
    if (hide_fit)
      class(x$fit) <- "private_fit"
    else
      class(x$fit$coefficients) <- "private_fit"
    late <- list(x$data, x$held, structure(list(), class = "add_wrapper"), x$fit)
    bytes <- rws_serialize(late, "compact")
    expect_false(has_feature(bytes, "predictions"))
    expected <- if (hide_fit) NULL else list(coefficients = NULL)
    expect_identical(rws_unserialize(bytes), list(x$data, x$held, NULL, expected))

    # Before registration, a fit that went out first can still be used.
    set_wrapper("private_fit")
    early <- list(x$fit, x$data, x$held)
    bytes <- prediction_bytes(early, wrap = TRUE)
    if (qr_roundings()[["twice"]])
      expect_true(has_feature(bytes, "predictions"))
  }
})

test_that("repeated long labels count once against the prediction trial's text budget", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  x$data <- NULL
  x$held$unit[x$held$unit == "a"] <- strrep("x", 65536L)
  expect_true(has_feature(prediction_bytes(x), "predictions"))
})

test_that("a missing string level is compared once per distinct label in the sample", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_keys(1200L)
  prefix <- strrep("a", 65536L)
  d <- data.frame(x = x, unit = paste0(prefix, "1"), y = 0.71 * x, stringsAsFactors = FALSE)
  absent <- paste0("unit", prefix, "0")
  fit <- list(coefficients = c(x = 0.71, setNames(1, absent)))
  expect_true(has_feature(prediction_bytes(list(d, fit)), "predictions"))

  # Ten absent levels times 26 distinct strings of the same length
  # exhaust the comparison budget for the column.
  d$unit <- paste0(prefix, rep(letters, length.out = nrow(d)))
  names <- paste0("unit", prefix, 0:9)
  fit$coefficients <- c(x = 0.71, setNames(rep(1, 10), names))
  expect_false(has_feature(prediction_bytes(list(d, fit)), "predictions"))
})

test_that("the prediction trial limits distinct strings in a column", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  labels <- c("b", sprintf("level%d", 1:4095), "b")
  d <- data.frame(x = fixture_keys(length(labels)), unit = labels, stringsAsFactors = FALSE)
  d$value <- 0.17 * d$x + (d$unit == "b") * 2.8
  fit <- list(coefficients = c(x = 0.17, unitb = 2.8))
  expect_true(has_feature(prediction_bytes(list(d, fit)), "predictions"))
  d$unit[4097] <- "another"
  d$value[4097] <- 0.17 * d$x[4097]
  expect_false(has_feature(prediction_bytes(list(d, fit)), "predictions"))
})

test_that("strings that may merge in another locale are left out of a prediction", {
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  native <- "caf\u00e9"
  Encoding(native) <- "unknown"
  skip_if_not(Encoding(native) == "unknown")
  x$held$unit[x$held$unit == "a"] <- native
  x$data <- NULL
  expect_false(has_feature(prediction_bytes(x), "predictions"))
})

test_that("a prediction validates its shape, sources and final bytes", {
  skip_if_not(replays_qr())
  marker <- as.raw(c(235, rep(255, 8), 1))
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "predictions")
  x <- fixture_keys()
  stream <- function(
    kind = 1L,
    slot = 0L,
    fused = 0L,
    terms = 1L,
    rows = length(x),
    tag = 13L,
    value = raw(),
    result = 2 * x,
    source = c(as.raw(12), varints(length(x)), writeBin(x, raw())),
    map = raw()
  ) {
    data <- c(
      as.raw(c(17, if (length(map)) 3 else 2)), source, map,
      as.raw(tag), marker, varints(rows), as.raw(c(fused, terms, kind, slot)), value,
      writeBin(2, raw()), .Call(rws:::r_rws_qr_hash, result), as.raw(31)
    )
    rws_unserialize(with_digest(c(header, varints(length(data)), as.raw(0), data)))
  }
  expect_identical(stream(), list(x, 2 * x))
  expect_identical(stream(fused = 1L), list(x, 2 * x))
  expect_identical(stream(kind = 3L, value = varints(7919), result = 2 * (x == 7919))[[2]], 2 * (x == 7919))
  expect_error(stream(tag = 12L), "invalid linear prediction")
  expect_error(stream(rows = 0), "invalid linear prediction length")
  expect_error(stream(rows = 524289), "invalid linear prediction length")
  expect_error(stream(rows = 1025), "invalid prediction source length")
  expect_error(stream(fused = 2), "invalid linear prediction header")
  expect_error(stream(terms = 0), "invalid linear prediction header")
  expect_error(stream(terms = 65), "invalid linear prediction header")
  expect_error(stream(kind = 0), "missing prediction source")
  expect_error(stream(kind = 9), "invalid prediction term")
  # Supply a non-polynomial contrast directly. Out-of-range and
  # missing codes have zero weight, and the stored coefficient is two.
  codes <- rep_len(c(1L, 2L, 3L, 0L, -1L, NA_integer_, 4L), length(x))
  expected <- rep_len(c(2.25, -15, 0.75, 0, 0, 0, 0), length(x))
  contrast <- stream(
    kind = 7,
    source = c(as.raw(12), varints(length(codes)), writeBin(codes, raw())),
    value = c(varints(3), writeBin(c(1.125, -7.5, 0.375), raw())),
    result = expected
  )
  expect_true(identical(contrast, list(codes, expected), num.eq = FALSE))
  # The same double source is valid for a number, but neither an
  # indicator nor a contrast can use it as a column of integer codes.
  doubles <- c(as.raw(13), varints(length(x)), writeBin(as.double(x), raw()))
  expect_identical(stream(source = doubles), list(as.double(x), 2 * x))
  expect_error(stream(kind = 3, source = doubles, value = varints(1)), "invalid prediction level")
  lookup <- c(varints(2), writeBin(c(1.5, -0.75), raw()))
  expect_error(stream(kind = 7, source = doubles, value = lookup), "invalid prediction level")
  expect_error(stream(kind = 7, value = varints(17)), "invalid prediction contrast")
  expect_error(stream(kind = 7, value = varints(1)), "invalid prediction contrast")
  expect_error(stream(kind = 2), "invalid prediction source")
  expect_error(stream(slot = 1), "invalid prediction source")
  expect_error(stream(kind = 3, value = varints(0)), "invalid prediction level")
  # Narrowing to unsigned before checking the level would alias 7919.
  expect_error(
    stream(kind = 3, value = varints(2^32 + 7919), result = 2 * (x == 7919)),
    "invalid prediction level"
  )
  expect_error(stream(kind = 5), "invalid prediction string source")
  expect_error(stream(kind = 6), "invalid prediction string source")
  expect_error(stream(result = 2 * x + 1), "was not restored as it was saved")
  # Put a real character source in the history. The map selects its
  # last 1,024 strings, so its last row is also the last source row.
  header <- set_features(header, "string_rows")
  strings <- sprintf("s%04d", seq_len(1032L))
  bytes <- rws_serialize(strings, "none")
  source <- without_digest(bytes)[-seq_along(file_header(bytes))]
  source <- source[-length(source)]
  map <- c(source[1L], as.raw(c(250, rep(255, 8), 1, 0, 1)), varints(1024L), as.raw(c(0, rep(255, 128))))
  direct <- function(row, rows = 1032L) {
    stream(kind = 5, rows = rows, value = varints(row), result = 2 * (strings == strings[1032]), source = source)
  }
  selected <- function(row, index = map, rows = 1024L) {
    stream(
      kind = 6, rows = rows, value = varints(row),
      result = 2 * (strings[9:1032] == strings[1032]), source = source, map = index
    )
  }
  expect_identical(direct(1031)[[2]], 2 * (seq_along(strings) == 1032L))
  expect_identical(selected(1031)[[3]], 2 * (seq_len(1024L) == 1024L))
  expect_error(direct(1031, 1024L), "invalid prediction string length")
  expect_error(selected(1031, raw()), "invalid prediction string length")
  expect_error(selected(1031, rows = 1025L), "invalid prediction string length")
  # The map selects from the newest source (1,032 rows). The older
  # one has the same prefix but one extra row.
  pair <- rws_serialize(list(c(strings, "extra"), strings), "none")
  both <- without_digest(pair)[-seq_along(file_header(pair))]
  both <- both[-length(both)]
  expect_error(
    stream(kind = 6, slot = 1, source = both, map = map, rows = 1024L, value = varints(1031)),
    "invalid prediction string length"
  )
  expect_error(direct(1032), "invalid prediction string row")
  expect_error(selected(1032), "invalid prediction string row")
  header <- set_features(header, "predictions", value = FALSE)
  expect_error(stream(), "invalid linear prediction")
})
