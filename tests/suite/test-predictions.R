source("fixtures/values.R", local = TRUE)

prediction_bytes <- function(x, mode = "compact") {
  bytes <- rws_serialize(x, mode)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  bytes
}

test_that("only compact tries exact predictions by default", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  x <- fixture_predictions()
  bytes <- prediction_bytes(x)
  expect_true(has_feature(bytes, "predictions"))
  expect_false(has_feature(prediction_bytes(x, "balanced"), "predictions"))
  Sys.setenv(RWS_PREDICTIONS = "1")
  expect_true(has_feature(prediction_bytes(x, "balanced"), "predictions"))
  expect_false(has_feature(prediction_bytes(x, "fast"), "predictions"))
  Sys.setenv(RWS_PREDICTIONS = "0")
  without <- prediction_bytes(x)
  expect_false(has_feature(without, "predictions"))
  expect_gt(length(without) - length(bytes), 4 * nrow(x$held))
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
  on.exit(unlink(file))
  env <- list2env(v, parent = emptyenv())
  delayedAssign("later", stop("forced"), eval.env = baseenv(), assign.env = env)
  makeActiveBinding("active", eval(quote(function() stop("active")), baseenv()), env)
  rws_save(file, env, "compact", force = FALSE)
  if (own_blas() && replays_qr())
    expect_true(has_feature(readBin(file, "raw", file.size(file)), "predictions"))
  restored <- new.env(parent = emptyenv())
  rws_load(file, restored)
  expect_true(identical(restored$held, held, num.eq = FALSE))
  expect_true(identical(predict(restored$fit, restored$held), expected, num.eq = FALSE))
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
  trial <- function(d) has_feature(prediction_bytes(list(d, list(coefficients = beta))), "predictions")

  expect_true(trial(d))
  expect_true(trial(transform(d, y = fused)))
  for (v in c(NA_real_, NaN, Inf, -Inf, d$y[length(x)] + .Machine$double.eps)) {
    changed <- d
    changed$y[length(x)] <- v
    expect_false(trial(changed))
  }
  expect_false(trial(d[1:1023, ]))
  expect_false(has_feature(prediction_bytes(list(d)), "predictions"))
  expect_false(has_feature(prediction_bytes(list(d, list(coefficients = unname(beta)))), "predictions"))
  scope_fused_steps("never_once")
  expect_false(trial(transform(d, y = fused)))
  expect_true(trial(d))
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
    result = 2 * x
  ) {
    data <- c(
      as.raw(c(17, 2, 12)), varints(length(x)), writeBin(x, raw()),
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
  expect_error(stream(kind = 7, value = varints(17)), "invalid prediction contrast")
  expect_error(stream(kind = 7, value = varints(1)), "invalid prediction contrast")
  expect_error(stream(kind = 2), "invalid prediction source")
  expect_error(stream(slot = 1), "invalid prediction source")
  expect_error(stream(kind = 3, value = varints(0)), "invalid prediction level")
  expect_error(stream(kind = 5), "invalid prediction string source")
  expect_error(stream(kind = 6), "invalid prediction string source")
  expect_error(stream(result = 2 * x + 1), "was not restored as it was saved")
  header <- set_features(header, "predictions", value = FALSE)
  expect_error(stream(), "invalid linear prediction")
})
