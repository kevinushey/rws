source("fixtures/values.R", local = TRUE)

has_glm <- function(bytes) has_feature(bytes, "glm")

# How many vectors of each kind a mode computes from the rest of the fits
# in 'x', and how many of their elements it writes as they are.
glm_records <- function(x, mode = "compact") {
  counts <- if (mode == "compact") compact_trials(x) else .Call(rws:::r_rws_diagnostics, x)
  kinds <- c("product", "weights", "fitted", "residuals", "corrections")
  setNames(counts[paste0("glm_", kinds)], kinds)
}

# What a mode makes of 'x' with and without those vectors computed.
with_and_without_glm <- function(x, mode = "compact") {
  scope_envvars(RWS_GLM = 1)
  with <- rws_serialize(x, mode)

  Sys.setenv(RWS_GLM = 0)
  list(with = with, without = rws_serialize(x, mode))
}

# Whether 'out' is 'x' as R serializes the two, with the vectors that R
# wraps written as the vectors that they are.
same_fit <- function(out, x) {
  identical(serialize(out, NULL, version = 2L), serialize(x, NULL, version = 2L))
}

# 'x' without its names, as a vector that is no wrapper: unname() wraps a
# long vector, and arithmetic on a wrapper that nothing else refers to
# gives the wrapper back.
plain <- function(x) {
  c(x, use.names = FALSE)
}

# Records to fit: indicators, whole numbers and decimals, which a QR matrix
# is replayed from, a predictor that is none of those, and a response for
# each family.
glm_data <- function(n = 4000L) {
  set.seed(643)
  d <- data.frame(
    group = factor(sample(letters[1:4], n, TRUE)),
    count = sample.int(30L, n, TRUE),
    price = round(runif(n, 1, 40), 2),
    noise = rnorm(n),
    exposure = sample(c(0.5, 1, 2), n, TRUE),
    times = sample.int(4L, n, TRUE)
  )
  rate <- d$count / 30 + d$price / 80
  d$late <- as.double(runif(n) < plogis(rate - 0.6))
  d$events <- rpois(n, exp(rate))
  d$cost <- rgamma(n, shape = 5, rate = 5 / (1 + rate))
  d$successes <- rbinom(n, 12L, plogis(rate - 0.6))
  d$failures <- 12L - d$successes
  d
}

# The value of 'expr' where 'd' is 'data' and nothing else is defined: a
# fit made there keeps that environment, and none of a test's, which
# changes while the test runs.
with_data <- function(data, expr) {
  eval(substitute(expr), list2env(list(d = data), parent = globalenv()))
}

# What the tests of one fit expect of it in both modes: the round trip,
# the feature, and the vectors that are computed. Those that come from the
# QR matrix are computed only where R's own BLAS made it, and are not
# counted for a fit whose matrix is 'small' enough to be written as it is.
#
# R's own serializer copies the vectors of a fit whose data R counts as
# shared, as summary() does, and same_fit() uses it: both modes write the fit
# as glm() returned it before anything is compared.
#
# A 'small' fit saves little, and can be larger where another BLAS rounded
# its linear predictors: see "Limits" in tools/glm-vectors.md.
expect_computed <- function(fit, product = 1, weights = 1, fitted = 1, residuals = 1, small = FALSE) {
  modes <- c("balanced", "compact")
  written <- lapply(modes, with_and_without_glm, x = fit)
  counted <- lapply(modes, glm_records, x = fit)
  for (i in seq_along(modes)) {
    bytes <- written[[i]]
    expect_true(has_glm(bytes$with))
    expect_false(has_glm(bytes$without))
    if (own_blas() || !small)
      expect_lt(length(bytes$with), length(bytes$without))
    expect_true(same_fit(rws_unserialize(bytes$with), fit))

    records <- counted[[i]]
    expect_identical(records[c("fitted", "residuals")], c(fitted = fitted, residuals = residuals))
    if (own_blas() && replays_qr() && !small)
      expect_identical(records[c("product", "weights")], c(product = product, weights = weights))
  }
}

test_that("four vectors of a glm() fit are computed from the rest of it", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  fits <- with_data(glm_data(), list(
    logit = glm(late ~ group + count + price, binomial, d),
    log = glm(events ~ group + count + price, poisson, d),
    inverse = glm(cost ~ group + count + price, Gamma, d),
    gamma_log = glm(cost ~ group + count + price, Gamma("log"), d),
    gaussian_log = glm(cost ~ group + count + price, gaussian("log"), d),
    quasibinomial = glm(late ~ group + count + price, quasibinomial, d),
    quasipoisson = glm(events ~ group + count + price, quasipoisson, d),
    weighted = glm(late ~ group + count + price, binomial, d, weights = times),
    proportions = glm(cbind(successes, failures) ~ group + count + price, binomial, d),
    # every fitted probability is zero or one by the last iteration
    separated = suppressWarnings(glm(count > 15 ~ count, binomial, d))
  ))

  # the response of a fit to counts is the integers that it was given
  expect_identical(typeof(fits$log$y), "integer")
  expect_identical(typeof(fits$logit$y), "double")
  expect_gt(max(abs(fits$separated$linear.predictors)), 30)
  for (name in setdiff(names(fits), c("gamma_log", "separated")))
    expect_computed(fits[[name]])
  # the weights of this one are all one, so its QR matrix has no scales
  expect_computed(fits$gamma_log, weights = 0)
  expect_computed(fits$separated, small = TRUE)

  # in a fit as large as its vectors, they are most of what is written
  bytes <- with_and_without_glm(fits$logit)
  if (own_blas() && replays_qr())
    expect_lt(length(bytes$with), 0.8 * length(bytes$without))

  # The fits together, each from its own elements. The two with a
  # dispersion have the vectors of the two without, which are written once.
  records <- glm_records(fits)
  expect_identical(records[c("fitted", "residuals")], c(fitted = 8, residuals = 8))
  expect_true(same_fit(rws_unserialize(rws_serialize(fits, "compact")), fits))
})

test_that("a fit with the identity link has the linear predictors as its fitted values", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  d <- glm_data()
  fit <- with_data(d, glm(cost ~ group + count + price, gaussian, d))
  # Before R 4.0 the two share their data until something copies them, as
  # this does there: see "Limits" in tools/glm-vectors.md.
  expect_identical(fit$fitted.values, fit$linear.predictors)
  expect_false(same_object(fit$fitted.values, fit$linear.predictors))

  # The fitted values are the bytes of the vector written before them,
  # which takes less than computing them. The weights are all one, so the
  # QR matrix has no scales to take.
  expect_computed(fit, weights = 0, fitted = 0)

  # mgcv keeps the same names in another order, without a QR matrix, and
  # one vector for the two: the position says which is being written
  skip_if_not_installed("mgcv")
  gam <- with_data(d, mgcv::gam(cost ~ s(price) + count, data = d))
  expect_true(same_object(gam$fitted.values, gam$linear.predictors))
  out <- rws_unserialize(rws_serialize(gam, "compact"))
  expect_true(same_fit(out, gam))
  expect_true(same_object(out$fitted.values, out$linear.predictors))
  expect_identical(glm_records(gam)[c("product", "fitted")], c(product = 0, fitted = 0))
})

test_that("a link function that is not computed leaves the fit as it was", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  fits <- with_data(glm_data(), list(
    glm(late ~ noise, binomial("probit"), d),
    glm(late ~ noise, binomial("cloglog"), d),
    glm(late ~ noise, binomial("cauchit"), d),
    glm(events ~ noise, poisson("sqrt"), d),
    glm(cost ~ noise, inverse.gaussian, d),
    glm(cost ~ noise, Gamma(power(0.5)), d)
  ))
  for (fit in fits) {
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_glm(fit, mode)
      expect_identical(bytes$with, bytes$without)
      expect_true(same_fit(rws_unserialize(bytes$with), fit))
    }
  }

  # with predictors that the QR matrix is replayed from, the two vectors
  # that it has are computed, and the order of the list is left alone, but
  # for lookups, which have a marker of their own for it
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial("probit"), d))
  for (lookups in 1:0) {
    scope_envvars(RWS_QR_LOOKUPS = lookups)
    bytes <- rws_serialize(fit, "balanced")
    expect_true(same_fit(rws_unserialize(bytes), fit))
  }
  expect_false(has_feature(bytes, "column_order"))
  expect_identical(glm_records(fit)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  if (own_blas() && replays_qr()) {
    expect_true(has_glm(bytes))
    expect_identical(glm_records(fit)[c("product", "weights")], c(product = 1, weights = 1))
  }
})

test_that("an offset, rows of no weight and a fit of less than full rank", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  d <- glm_data()
  d$none <- replace(d$times, d$count == 7L, 0L)
  d$twice <- 2L * d$count
  fits <- with_data(d, list(
    offset = glm(events ~ group + count + offset(log(exposure)), poisson, d),
    none = glm(late ~ group + count + price, binomial, d, weights = none),
    aliased = glm(late ~ group + count + twice + price, binomial, d)
  ))

  # the linear predictors have the offset, which the product has not
  expect_computed(fits$offset, product = 0)

  # the QR matrix has only the rows that weigh something
  expect_lt(nrow(fits$none$qr$qr), nrow(d))
  expect_computed(fits$none, product = 0, weights = 0)

  # a coefficient that is NA multiplies by zero, as in glm.fit()
  expect_identical(unname(which(is.na(coef(fits$aliased)))), 6L)
  expect_computed(fits$aliased)
})

test_that("a fit takes its linear predictors from predictors written before it", {
  skip_if_not(computes_glm())
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1)
  d <- glm_data()
  fit <- with_data(d, glm(late ~ noise + price, binomial, d))

  # a column of the model matrix that is no decimal is not replayed, and
  # the product needs every column
  expect_computed(fit, product = 0)

  # after the data frame it is the vector that the stream has
  x <- list(d, fit)
  records <- glm_records(x)
  expect_identical(records[1:4], c(product = 1, weights = 1, fitted = 1, residuals = 1))
  bytes <- with_and_without_glm(x)
  expect_lt(length(bytes$with), 0.75 * length(bytes$without))
  expect_true(same_fit(rws_unserialize(bytes$with), x))
})

test_that("balanced and compact modes compute the vectors, unless the switch is off", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  none <- c(product = 0, weights = 0, fitted = 0, residuals = 0, corrections = 0)

  for (mode in c("none", "fast"))
    expect_false(has_glm(rws_serialize(fit, mode)))

  for (mode in c("balanced", "compact")) {
    scope_envvars(RWS_GLM = 0)
    expect_identical(glm_records(fit, mode), none)
    without <- rws_serialize(fit, mode)
    expect_false(has_glm(without))

    scope_envvars("RWS_GLM")
    with <- rws_serialize(fit, mode)
    expect_true(has_glm(with))
    expect_lt(length(with), length(without))

    scope_envvars(RWS_GLM = 1)
    expect_identical(rws_serialize(fit, mode), with)
  }

  # The two that are written after the others need the order of the
  # list, which is the fit's to choose as it is for one of lm(): the
  # switch for the order of a data frame's columns leaves it alone.
  scope_envvars(RWS_COLUMN_ORDER = 0)
  for (mode in c("balanced", "compact")) {
    records <- glm_records(fit, mode)
    expect_identical(records[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
    bytes <- rws_serialize(fit, mode)
    expect_true(has_feature(bytes, if (any(qr_roundings())) "qr_lookups" else "column_order"))
    expect_true(same_fit(rws_unserialize(bytes), fit))
  }

  # and the two that the QR matrix has need its replay
  scope_envvars("RWS_COLUMN_ORDER", RWS_QR = 0)
  for (mode in c("balanced", "compact")) {
    expect_identical(glm_records(fit, mode)[1:4], c(product = 0, weights = 0, fitted = 1, residuals = 1))
    expect_true(same_fit(rws_unserialize(rws_serialize(fit, mode)), fit))
  }
})

test_that("elements that a reader computes otherwise are written as they are", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_QR = 0)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  n <- length(fit$y)
  usual <- glm_records(fit)[["corrections"]]
  # the C library's exp() is the correctly rounded one for most arguments
  expect_lt(usual, n / 100)

  at <- c(1L, 2L, 257L, n)
  changed <- fit
  changed$fitted.values[at] <- changed$fitted.values[at] * (1 + 2^-52)
  changed$residuals[at] <- c(NA, fixture_nan, -Inf, fixture_negative_zero)
  expect_false(any(changed$fitted.values[at] == fit$fitted.values[at]))
  records <- glm_records(changed)
  expect_identical(records[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  expect_gt(records[["corrections"]], 7)
  expect_lte(records[["corrections"]], usual + 8)
  out <- rws_unserialize(rws_serialize(changed, "compact"))
  expect_true(identical(out$residuals, changed$residuals, num.eq = FALSE, single.NA = FALSE))
  expect_true(same_fit(out, changed))

  # Linear predictors that the link functions do not take: what is
  # computed of a NaN is no stored NaN, and the others are past where R's
  # functions and the reader's exp() stop.
  odd <- fit
  odd$linear.predictors[at] <- c(NA, fixture_nan, 800, -800)
  odd$linear.predictors[3:6] <- c(Inf, -Inf, 30.5, -30.5)
  odd$fitted.values <- binomial()$linkinv(odd$linear.predictors)
  odd$residuals <- (odd$y - odd$fitted.values) / binomial()$mu.eta(odd$linear.predictors)
  expect_identical(glm_records(odd)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  out <- rws_unserialize(rws_serialize(odd, "compact"))
  expect_true(identical(out$fitted.values, odd$fitted.values, num.eq = FALSE, single.NA = FALSE))
  expect_true(same_fit(out, odd))

  # More than one element in eight, after the 64 that choose the link: the
  # vector is no function of the others, and is written as any vector is.
  # One in nine is written with its corrections.
  many <- fit
  many$fitted.values[seq(65L, n, by = 7L)] <- 0.5
  expect_gt(sum(many$fitted.values != fit$fitted.values), n / 8)
  expect_identical(glm_records(many)[c("fitted", "residuals")], c(fitted = 0, residuals = 1))
  expect_true(same_fit(rws_unserialize(rws_serialize(many, "compact")), many))
  fewer <- fit
  fewer$fitted.values[seq(65L, n, by = 9L)] <- 0.5
  expect_identical(glm_records(fewer)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  expect_true(same_fit(rws_unserialize(rws_serialize(fewer, "compact")), fewer))

  # A vector of two values takes less as it is than the corrections of a
  # tenth of it do: the link gives one half for every element, and 400 of
  # them after the first 64 are a quarter.
  flat <- fit
  flat$linear.predictors[] <- 0
  flat$fitted.values[] <- 0.5
  expect_identical(glm_records(flat)[["fitted"]], 1)
  flat$fitted.values[101:500] <- 0.25
  expect_identical(glm_records(flat)[["fitted"]], 0)
  expect_true(same_fit(rws_unserialize(rws_serialize(flat, "compact")), flat))
})

test_that("vectors that fits share, and copies of them, come back as they were", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches)
  fit <- with_data(glm_data(), glm(events ~ group + count + price, poisson, d))
  alone <- length(rws_serialize(fit, "compact"))

  # a fit a second time is a reference, and one with an element more
  # has the same vectors
  other <- fit
  other$note <- "again"
  x <- list(fit, fit, other)
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), alone + 2000L)
  out <- rws_unserialize(bytes)
  expect_true(same_fit(out, x))
  expect_true(same_object(out[[1L]], out[[2L]]))
  expect_true(same_object(out[[1L]]$fitted.values, out[[3L]]$fitted.values))
  expect_identical(glm_records(x)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))

  # the vectors of a fit after it, and copies of them
  x <- list(fit, fit$fitted.values, fit$residuals + 0, fit$weights + 0)
  bytes <- rws_serialize(x, "compact")
  expect_lt(length(bytes), alone + 2000L)
  expect_true(same_fit(rws_unserialize(bytes), x))

  # Copies of the linear predictors and of the response before the fit:
  # a reader has the fit's as vectors that share the data of the copies,
  # and computes the other two from them.
  copies <- list(fit$linear.predictors + 0, fit$y + 0L, fit)
  records <- glm_records(copies)
  expect_identical(records[c("product", "fitted", "residuals")], c(product = 0, fitted = 1, residuals = 1))
  if (own_blas() && replays_qr())
    expect_identical(records[["weights"]], 1)
  bytes <- rws_serialize(copies, "compact")
  first <- length(rws_serialize(copies[1:2], "compact"))
  expect_lt(length(bytes), alone + first + 2000L)
  expect_true(same_fit(rws_unserialize(bytes), copies))

  # The same two vectors before the fit, which then refers to them: what
  # goes out of their places in the fit is a reference each, and a vector
  # is computed only from bytes that went out of a place.
  same <- list(fit$linear.predictors, fit$y, fit)
  expect_identical(glm_records(same)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  out <- rws_unserialize(rws_serialize(same, "compact"))
  expect_true(same_fit(out, same))
  expect_true(same_object(out[[1L]], out[[3L]]$linear.predictors))

  # and so for one that the fit itself has a second time, ahead of its place
  twice <- c(list(again = fit$linear.predictors), unclass(fit))
  expect_identical(glm_records(twice)[c("product", "fitted", "residuals")], c(product = 0, fitted = 0, residuals = 0))
  out <- rws_unserialize(rws_serialize(twice, "compact"))
  expect_true(same_fit(out, twice))
  expect_true(same_object(out$again, out$linear.predictors))

  # fits in a workspace, with the data they were made from
  env <- new.env(parent = emptyenv())
  env$records <- fit$data
  env$fit <- fit
  env$summary <- summary(fit)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, env, "compact")
  into <- new.env(parent = emptyenv())
  rws_load(file, into)
  expect_true(same_fit(mget(sort(names(into)), into), mget(sort(names(env)), env)))
})

test_that("a fit that follows an object that a reader hands to other code keeps two vectors", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  set_wrapper("rws_handed", unclass, function(x) structure(x, class = "rws_handed"))
  on.exit(set_wrapper("rws_handed"), add = TRUE)
  handed <- structure(list(1), class = "rws_handed")

  # the writer of the counts has no wrappers, so what it counts is what
  # the size says
  alone <- length(rws_serialize(fit, "compact"))
  Sys.setenv(RWS_QR = 0)
  from_list <- alone - length(rws_serialize(fit, "compact"))
  Sys.unsetenv("RWS_QR")

  after <- list(fit, handed)
  bytes <- rws_serialize(after, "compact")
  expect_lt(length(bytes), alone + 200L)
  expect_true(same_fit(rws_unserialize(bytes), after))

  # The fitted values and the residuals are computed from vectors that a
  # reader has made, which the unwrap method could have changed by then.
  # The linear predictors and the weights are computed from the stream.
  before <- list(handed, fit)
  bytes <- rws_serialize(before, "compact")
  expect_true(same_fit(rws_unserialize(bytes), before))
  expect_gt(length(bytes), alone + 40000L)
  Sys.setenv(RWS_QR = 0)
  expect_false(has_glm(rws_serialize(before, "compact")))
  Sys.unsetenv("RWS_QR")
  if (own_blas() && replays_qr()) {
    expect_true(has_glm(bytes))
    expect_lt(from_list, 0)
  }

  # from inside the fit, ahead of the vectors
  inside <- fit
  inside$aic <- handed
  Sys.setenv(RWS_QR = 0)
  bytes <- rws_serialize(inside, "compact")
  Sys.unsetenv("RWS_QR")
  expect_false(has_glm(bytes))
  expect_true(same_fit(rws_unserialize(bytes), inside))

  # linear predictors that a class wrapper writes are no vector to compute
  # from, as a reader gets whatever its unwrap method returns
  wrapped <- fit
  class(wrapped$linear.predictors) <- "rws_handed"
  Sys.setenv(RWS_QR = 0)
  bytes <- rws_serialize(wrapped, "compact")
  Sys.unsetenv("RWS_QR")
  expect_false(has_glm(bytes))
  expect_true(same_fit(rws_unserialize(bytes), wrapped))
})

test_that("a vector that other code changes while the fit is written is not computed from", {
  skip_if_not(computes_glm())
  # without the QR matrix, the feature says whether the fitted values or
  # the residuals were computed in the write that the code ran in
  scope_envvars(compression_switches, RWS_QR = 0)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  expect_identical(match(c("linear.predictors", "aic", "y"), names(fit)), c(9L, 11L, 18L))
  fit$y <- plain(fit$y)
  expect_false(is_altrep(fit$y))

  # R's serialization of an element between the linear predictors and the
  # response runs code. Where it changes nothing of the fit, what the
  # other vectors are computed from is compared again.
  input <- fit
  input$aic <- changing_when_written(numeric(100L))
  expect_identical(glm_records(input)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  expect_true(same_fit(rws_unserialize(rws_serialize(input, "compact")), input))

  # Where it changes the response, which has not gone out yet, the
  # residuals are no longer computed from it, and the fitted values still
  # are from the linear predictors.
  input <- fit
  input$y <- fit$y + 0
  input$aic <- changing_when_written(input$y)
  residuals <- input$residuals + 0
  bytes <- rws_serialize(input, "compact")
  expect_identical(input$y[[100L]], -1)
  expect_true(has_glm(bytes))
  out <- rws_unserialize(bytes)
  expect_identical(out$y, input$y)
  expect_identical(out$residuals, residuals)
  expect_identical(out$fitted.values, fit$fitted.values)
  # written again, the residuals are computed from the response as it is
  # now, but for the one that it no longer gives
  expect_identical(glm_records(input)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))

  # The linear predictors have gone out by then: a reader has them as
  # they were, and what they are now is not what went out, so neither of
  # the two is computed.
  input$y[100L] <- fit$y[100L]
  input$linear.predictors <- fit$linear.predictors + 0
  input$aic <- changing_when_written(input$linear.predictors)
  bytes <- rws_serialize(input, "compact")
  expect_identical(input$linear.predictors[[100L]], -1)
  expect_false(has_glm(bytes))
  out <- rws_unserialize(bytes)
  expect_identical(out$linear.predictors, fit$linear.predictors)
  expect_identical(out$residuals, residuals)
  expect_identical(out$fitted.values, fit$fitted.values)
})

test_that("a vector that other code takes out of the fit and puts back is not computed from", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_QR = 0)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  expect_identical(match(c("rank", "linear.predictors", "deviance"), names(fit)), c(6L, 9L, 10L))

  # The element before the linear predictors takes them out of the list
  # when it is written, and the one after them puts them back: the list
  # is as the plan found it by the time the fitted values go out, and a
  # reader has NULL where they would be computed from.
  input <- unclass(fit)
  eta <- input$linear.predictors
  state <- new.env(parent = emptyenv())
  input[[6L]] <- replacing_when_written(state, 9L, NULL)
  input[[10L]] <- replacing_when_written(state, 9L, eta)
  state$value <- input
  bytes <- rws_serialize(input, "compact")
  expect_true(same_object(input$linear.predictors, eta))
  expect_false(has_glm(bytes))
  out <- rws_unserialize(bytes)
  expect_null(out[[9L]])
  expect_identical(out$fitted.values, fit$fitted.values)
  expect_identical(out$residuals, fit$residuals)
  expect_identical(out$y, fit$y)
})

test_that("a fit of lm() and one of glm() are each written in their own way", {
  skip_if_not(computes_glm() && replays_qr())
  scope_envvars(compression_switches)
  fits <- with_data(glm_data(), list(
    lm = lm(cost ~ group + count + price, d),
    glm = glm(late ~ group + count + price, binomial, d)
  ))
  bytes <- rws_serialize(fits, "compact")
  expect_true(has_glm(bytes))
  # R before 4.0 keeps both vectors of the lm() as wrappers, which are not
  # replayed: see "Limits" in tools/fit-replay.md
  if (own_blas() && getRversion() >= "4.0.0")
    expect_true(has_feature(bytes, "fit"))
  expect_true(same_fit(rws_unserialize(bytes), fits))
  expect_identical(glm_records(fits)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))

  # the list of a fit takes one order, whichever of the two chose it
  Sys.setenv(RWS_FIT = 0)
  without_fit <- rws_serialize(fits, "compact")
  Sys.unsetenv("RWS_FIT")
  expect_true(has_glm(without_fit))
  expect_false(has_feature(without_fit, "fit"))
  expect_true(same_fit(rws_unserialize(without_fit), fits))
})

test_that("a list that only looks like a fit is written as any list is", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  fit <- with_data(glm_data(), glm(events ~ group + count + price, poisson, d))
  n <- length(fit$y)
  bare <- unclass(fit)

  cases <- list(
    integers = replace(bare, "linear.predictors", list(seq_len(n))),
    strings = replace(bare, "y", list(as.character(fit$y))),
    logicals = replace(bare, "y", list(fit$y > 1L)),
    short = replace(bare, "linear.predictors", list(fit$linear.predictors[-1L])),
    long = replace(bare, "y", list(c(fit$y, 1L))),
    missing = bare[setdiff(names(bare), "linear.predictors")],
    no_response = bare[setdiff(names(bare), "y")],
    no_qr = replace(bare, "qr", list(1)),
    no_matrix = replace(bare, "qr", list(replace(unclass(fit$qr), "qr", list(fit$weights)))),
    no_pivot = replace(bare, "qr", list(replace(unclass(fit$qr), "pivot", list(NULL)))),
    wide_pivot = replace(bare, "qr", list(replace(unclass(fit$qr), "pivot", list(c(1L, 2L, 3L, 4L, 5L, 99L))))),
    coefficients = replace(bare, "coefficients", list(c(coef(fit)[-1L], Inf))),
    twice = setNames(bare, replace(names(bare), 1L, "linear.predictors")),
    unnamed = unname(bare),
    reversed = rev(bare),
    few = bare[c("residuals", "fitted.values", "linear.predictors", "y")],
    nothing = replace(bare, c("residuals", "fitted.values"), list(NULL, NULL)),
    unrelated = replace(bare, c("residuals", "fitted.values"), list(fit$weights, as.double(fit$y)))
  )
  for (name in names(cases)) {
    x <- cases[[name]]
    for (mode in c("balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(x, mode))
      expect_true(same_fit(out, x))
    }
  }
  none <- c(product = 0, weights = 0, fitted = 0, residuals = 0)
  for (name in c("integers", "short", "missing", "unnamed"))
    expect_identical(glm_records(cases[[name]])[1:4], none)
  expect_identical(glm_records(cases$unrelated)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  # No product of columns that the pivot does not name, or with a
  # coefficient that is no number: without the other three vectors, the
  # QR matrix then keeps nothing, and the fit is written as it was.
  if (own_blas() && replays_qr()) {
    others <- c("weights", "fitted.values", "residuals")
    expect_identical(glm_records(bare[setdiff(names(bare), others)])[1:4], replace(none, "product", 1))
    for (name in c("wide_pivot", "coefficients")) {
      bytes <- with_and_without_glm(cases[[name]][setdiff(names(bare), others)])
      expect_false(has_glm(bytes$with))
      expect_identical(bytes$with, bytes$without)
    }
  }

  # without a response, the fitted values are still what the link gives
  expect_identical(glm_records(cases$no_response)[c("fitted", "residuals")], c(fitted = 1, residuals = 0))
  # reversed, the two vectors come after what they are computed from
  expect_identical(glm_records(cases$reversed)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  expect_false(has_feature(rws_serialize(cases$reversed, "balanced"), "column_order"))

  # a fit of few rows, and a data frame of the names of one
  small <- with_data(glm_data(24L), glm(events ~ count, poisson, d))
  expect_false(has_glm(rws_serialize(small, "compact")))
  expect_true(same_fit(rws_unserialize(rws_serialize(small, "compact")), small))
  # The same columns in a list are a fit to the writer. A data frame keeps
  # the order of its columns in every mode, with the table's own codings
  # and without them.
  columns <- bare[c("residuals", "fitted.values", "linear.predictors", "weights", "prior.weights", "y")]
  columns <- c(lapply(columns, plain), setNames(rep(list(plain(fit$y)), 12L), sprintf("x%d", 1:12)))
  expect_identical(glm_records(columns)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  expect_true(has_feature(rws_serialize(columns, "balanced"), "column_order"))
  frame <- as.data.frame(columns)
  for (contexts in c("", "0")) {
    Sys.setenv(RWS_CONTEXTS = contexts)
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(frame, mode)
      expect_false(has_glm(bytes))
      expect_false(has_feature(bytes, "column_order"))
      expect_true(same_fit(rws_unserialize(bytes), frame))
    }
    expect_identical(glm_records(frame)[1:4], none)
  }
  Sys.unsetenv("RWS_CONTEXTS")
})

test_that("a fit whose vectors come before its QR matrix asks nothing of the matrix", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  none <- c(product = 0, weights = 0, fitted = 0, residuals = 0)

  # No vector of a reversed fit with a link that is not computed has
  # anything to take, and the file is what it is without the switch.
  probit <- with_data(glm_data(), glm(late ~ group + count + price, binomial("probit"), d))
  reversed <- rev(unclass(probit))
  expect_lt(match("linear.predictors", names(reversed)), match("qr", names(reversed)))
  expect_identical(glm_records(reversed)[1:4], none)
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_glm(reversed, mode)
    expect_false(has_glm(bytes$with))
    expect_identical(bytes$with, bytes$without)
    expect_true(same_fit(rws_unserialize(bytes$with), reversed))
  }

  # One vector that is both the fitted values and the linear predictors,
  # as mgcv has it, goes out as the first of them, ahead of the matrix.
  # The second is a reference to it, and has nothing to take.
  identity <- fixture_glm()$identity
  identity$fitted.values <- identity$linear.predictors
  expect_true(same_object(identity$fitted.values, identity$linear.predictors))
  shared <- identity[names(identity) != "residuals"]
  expect_identical(glm_records(shared)[1:4], none)
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_glm(shared, mode)
    expect_false(has_glm(bytes$with))
    expect_identical(bytes$with, bytes$without)
    out <- rws_unserialize(bytes$with)
    expect_true(same_fit(out, shared))
    expect_true(same_object(out$fitted.values, out$linear.predictors))
  }

  # in its own order the two of the matrix are computed
  skip_if_not(own_blas() && replays_qr())
  expect_identical(glm_records(probit)[1:4], c(product = 1, weights = 1, fitted = 0, residuals = 0))
  expect_true(has_glm(rws_serialize(probit, "balanced")))

  # The two have gone out before the fit, which refers to them: the
  # matrix keeps nothing for a reference.
  before <- list(probit$linear.predictors, probit$weights, probit)
  expect_identical(glm_records(before)[1:4], none)
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_glm(before, mode)
    expect_false(has_glm(bytes$with))
    expect_identical(bytes$with, bytes$without)
    expect_true(same_fit(rws_unserialize(bytes$with), before))
  }

  # nor is the list written in another order for vectors that are
  # references, but for lookups, which have a marker of their own for it
  logit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  before <- list(logit$fitted.values, logit$residuals, logit)
  expect_identical(glm_records(before)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  for (mode in c("balanced", "compact")) {
    for (lookups in 1:0) {
      scope_envvars(RWS_QR_LOOKUPS = lookups)
      bytes <- rws_serialize(before, mode)
      expect_true(same_fit(rws_unserialize(bytes), before))
    }
    expect_false(has_feature(bytes, "column_order"))
  }
})

test_that("a list that is a fit of lm() and one of glm() is written as the first", {
  skip_if_not(computes_glm() && replays_qr())
  # balanced mode tries each only where it is asked to
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_FIT = 1)
  fit <- fixture_fit()$plain
  n <- length(fit$y)
  eta <- (fixture_keys(n) %% 97L + 3) / 8
  both <- c(
    list(fitted.values = 1 / eta),
    fit[c("effects", "residuals", "qr", "y", "rank", "df.residual")],
    list(linear.predictors = eta),
    setNames(as.list(seq_len(8L)), sprintf("x%d", 1:8))
  )
  replays <- function(x) as.integer(compact_trials(x)[c("fit_effects", "fit_residuals")])

  # The effects and the residuals go behind the matrix. The fitted values
  # would go behind the linear predictors, which is another order: they
  # stay ahead, and are written as they are.
  expect_identical(replays(both), c(1L, 1L))
  expect_identical(glm_records(both)[1:4], c(product = 0, weights = 0, fitted = 0, residuals = 0))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(both, mode)
    expect_true(has_feature(bytes, "column_order"))
    expect_true(has_feature(bytes, "fit"))
    expect_false(has_glm(bytes))
    expect_true(same_fit(rws_unserialize(bytes), both))
  }

  # The effects follow the matrix and the response already, so the list
  # keeps its order for them. The residuals are those of the other kind,
  # in a wrapper as R makes for a fit's vectors, which is no vector to
  # replay. Moving them and the fitted values behind the linear predictors
  # would take the matrix along, behind the effects.
  mu <- 1 / eta
  ahead <- c(
    list(fitted.values = mu),
    fit["qr"],
    list(residuals = .Internal(wrap_meta((fit$y - mu) / -(1 / (eta * eta)), NA_integer_, 0L))),
    fit[c("y", "effects")],
    list(linear.predictors = eta),
    fit[c("rank", "df.residual")],
    setNames(as.list(seq_len(8L)), sprintf("x%d", 1:8))
  )
  skip_if_not(is_altrep(ahead$residuals))
  expect_identical(replays(ahead), c(1L, 0L))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(ahead, mode)
    expect_true(has_feature(bytes, "fit"))
    expect_false(has_feature(bytes, "column_order"))
    expect_false(has_glm(bytes))
    expect_true(same_fit(rws_unserialize(bytes), ahead))
  }

  # without the first of the two, each list is the second's
  scope_envvars(RWS_FIT = 0)
  expect_identical(replays(both), c(0L, 0L))
  expect_identical(glm_records(both)[c("fitted", "residuals")], c(fitted = 1, residuals = 0))
  expect_identical(glm_records(ahead)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  for (x in list(both, ahead)) {
    for (mode in c("balanced", "compact")) {
      bytes <- rws_serialize(x, mode)
      expect_true(has_feature(bytes, "column_order"))
      expect_true(has_glm(bytes))
      expect_true(same_fit(rws_unserialize(bytes), x))
    }
  }
})

test_that("a write looks for an interrupt after computed vectors as after written ones", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  # The linear predictors' 5.6 MiB and the counts' 2.8 MiB are written.
  # The fitted values and the residuals are computed, and their 11.2 MiB
  # take the write past the 16 MiB that a look comes after.
  n <- 733184L
  keys <- as.integer((seq_len(n) * 7919) %% 1021)
  eta <- (keys %% 97L + 3) / 8
  y <- keys %% 13L
  fitted <- 1 / eta
  x <- c(
    list(linear.predictors = eta, y = y, fitted.values = fitted, residuals = (y - fitted) / -(1 / (eta * eta))),
    setNames(as.list(seq_len(12L)), sprintf("x%d", 1:12))
  )
  expect_identical(glm_records(x)[c("fitted", "residuals", "corrections")], c(fitted = 1, residuals = 1, corrections = 0))

  for (mode in c("balanced", "compact")) {
    taken <- 0
    result <- withCallingHandlers(
      .Call(rws:::r_rws_serialize_interrupted, x, mode, FALSE),
      interrupt = function(condition) {
        taken <<- taken + 1
        invokeRestart("resume")
      }
    )
    expect_identical(taken, 1)
    expect_false(result[[2L]])
    expect_true(same_fit(rws_unserialize(result[[1L]]), x))
  }
})

test_that("the fits of glm() come back as they were under every R, whatever is computed", {
  scope_envvars(compression_switches, RWS_GLM = 1)
  fits <- with_data(glm_data(), list(
    glm(late ~ group + count + price, binomial, d),
    glm(events ~ group + count + price, poisson, d),
    glm(cost ~ noise, Gamma, d, weights = times)
  ))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(fits, mode)
    expect_true(same_fit(rws_unserialize(bytes), fits))
    if (computes_glm())
      expect_true(has_glm(bytes))
  }

  # and so do vectors that R did not wrap: those of the fixture are made
  # without glm()
  skip_if_not(computes_glm())
  made <- fixture_glm()
  expect_identical(names(made), c("inverse", "identity"))
  expect_false(any(vapply(made$inverse, is_altrep, TRUE)))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(made, mode)
    expect_true(has_glm(bytes))
    expect_true(same_fit(rws_unserialize(bytes), made))
  }
  expect_identical(glm_records(made)[c("fitted", "residuals")], c(fitted = 2, residuals = 2))
})

test_that("a vector whose data a wrapper lent before it is not computed from", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_QR = 0, RWS_GLM = 1)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  fit$linear.predictors <- plain(fit$linear.predictors)
  fit$y <- plain(fit$y)
  expect_false(is_altrep(fit$linear.predictors) || is_altrep(fit$y))
  expect_identical(glm_records(fit)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))

  # The wrapper comes before the response in the list, so the response
  # goes out as a reference to the data that the wrapper went out with,
  # and a reader has it as a wrapper of that data.
  lent <- fit
  lent$rank <- .Internal(wrap_meta(lent$y, NA_integer_, 0L))
  skip_if_not(is_altrep(lent$rank))
  expect_true(same_object(altrep_data1(lent$rank), lent$y))
  expect_identical(glm_records(lent)[c("fitted", "residuals")], c(fitted = 1, residuals = 0))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(lent, mode))
    expect_true(same_fit(out, lent))
  }

  # the same of the linear predictors, which both vectors need
  lent <- fit
  lent$rank <- .Internal(wrap_meta(lent$linear.predictors, NA_integer_, 0L))
  expect_true(same_object(altrep_data1(lent$rank), lent$linear.predictors))
  expect_identical(glm_records(lent)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(lent, mode))
    expect_true(same_fit(out, lent))
  }
})

test_that("a vector is computed whatever else has its data, unless that went out first", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_QR = 0, RWS_GLM = 1)
  made <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  computed <- function(x) glm_records(x)[c("fitted", "residuals")]
  shares <- function(x, data) is_altrep(x) && same_object(altrep_data1(x), data)
  modes <- c("balanced", "compact")

  # Each of the four is a wrapper, with its data in 'data' as well. R's
  # serializer and, in some versions, identical() copy such data for the
  # wrapper, so only what was read is compared with 'data'.
  parts <- c("fitted.values", "residuals", "linear.predictors", "y")
  data <- lapply(made[parts], plain)
  fit <- made
  for (part in parts)
    fit[[part]] <- .Internal(wrap_meta(data[[part]], NA_integer_, 0L))
  skip_if_not(all(mapply(shares, fit[parts], data)))
  expect_identical(computed(fit), c(fitted = 1, residuals = 1))

  # what comes after the fit has the data that the fit went out with
  expect_identical(computed(list(fit, data)), c(fitted = 1, residuals = 1))
  for (mode in modes) {
    out <- rws_unserialize(rws_serialize(list(fit, data), mode))
    expect_true(all(mapply(shares, out[[2L]], out[[1L]][parts])))
    expect_identical(lapply(out[[1L]][parts], plain), data)
  }

  # and what comes before it lends the fit its data
  expect_identical(computed(list(data, fit)), c(fitted = 0, residuals = 0))
  for (mode in modes) {
    out <- rws_unserialize(rws_serialize(list(data, fit), mode))
    expect_true(all(mapply(shares, out[[2L]][parts], out[[1L]])))
    expect_identical(out[[1L]], data)
  }

  # The vectors that are not computed where one of the four goes out ahead
  # of its place, before the fit or in it, or is written as a wrapper.
  # That is one whose attributes can lead back to it, and a reader computes
  # from no wrapper.
  lost <- list(
    fitted.values = "fitted",
    residuals = "residuals",
    linear.predictors = c("fitted", "residuals"),
    y = "residuals"
  )
  for (part in parts) {
    scope <- new.env(parent = emptyenv())
    view <- .Internal(wrap_meta(data[[part]], NA_integer_, 0L))
    attr(view, "scope") <- scope
    expect_true(shares(view, data[[part]]))
    scope$held <- list(view, data[[part]])

    expected <- replace(c(fitted = 1, residuals = 1), lost[[part]], 0)
    cases <- list(
      list(data[[part]], fit),
      list(NULL, replace(fit, "coefficients", list(data[[part]]))),
      list(NULL, replace(fit, part, list(view)))
    )
    for (case in cases) {
      expect_identical(computed(case), expected)
      for (mode in modes) {
        bytes <- with_and_without_glm(case, mode)
        # nothing is left of the plan of a fit that computes nothing
        expect_identical(identical(bytes$with, bytes$without), !any(expected > 0))
        out <- rws_unserialize(bytes$with)[[2L]]
        expect_identical(lapply(out[parts], plain), data)
      }
    }
  }
})

test_that("the vectors that a QR matrix keeps are taken whatever else has their data", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  parts <- c("linear.predictors", "weights")
  data <- lapply(fit[parts], plain)
  for (part in parts)
    fit[[part]] <- .Internal(wrap_meta(data[[part]], NA_integer_, 0L))
  taken <- function(x) glm_records(x)[c("product", "weights")]

  expect_identical(taken(list(fit, data)), c(product = 1, weights = 1))
  expect_identical(taken(list(data$weights, fit)), c(product = 1, weights = 0))
  # a fit is told by its linear predictors, which are a reference here
  expect_identical(taken(list(data$linear.predictors, fit)), c(product = 0, weights = 0))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(list(fit, data), mode))
    expect_identical(lapply(out[[1L]][parts], plain), data)

    # with both gone out, the matrix keeps nothing for them
    bytes <- with_and_without_glm(list(data, fit), mode)
    expect_identical(bytes$with, bytes$without)
    out <- rws_unserialize(bytes$with)
    expect_identical(lapply(out[[2L]][parts], plain), data)
  }
})

test_that("a QR matrix is replayed where that costs less than the vectors it gives", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  # looked up in the model frame, the columns of a factor cost the replay
  # so little that it always wins
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  taken <- function(x, mode) glm_records(x, mode)[c("product", "weights")]
  fits <- with_data(glm_data(), list(
    # not on every machine does the replay give the linear predictors of this
    binomial = glm(late ~ group + count, binomial, d),
    poisson = glm(events ~ group + count, poisson, d),
    # so few different rows that the vectors take less than the replay
    few = glm(late ~ group, binomial, d)
  ))
  parts <- c("linear.predictors", "weights")
  others <- replicate(40L, rnorm(4000L), simplify = FALSE)
  for (name in c("binomial", "poisson")) {
    # The vectors are references in the fit, and cost nothing: to the same
    # data, and to copies that are too far back to predict anything from.
    fit <- fits[[name]]
    sent <- lapply(fit[parts], plain)
    after <- fit
    for (part in parts)
      after[[part]] <- .Internal(wrap_meta(sent[[part]], NA_integer_, 0L))
    fits[[paste(name, "after")]] <- list(sent, after)
    copies <- lapply(sent, function(x) x + 0)
    fits[[paste(name, "copied")]] <- list(copies, others, fit)
    # nor is anything spared by a replay that computes neither
    changed <- fit
    for (part in parts)
      changed[[part]] <- changed[[part]] * (1 + 1e-10)
    fits[[paste(name, "changed")]] <- changed
  }

  # R's serializer, which same_fit() uses, can copy what the fits share
  modes <- c("balanced", "compact")
  written <- lapply(modes, function(mode) lapply(fits, rws_serialize, mode))
  counts <- lapply(modes, function(mode) lapply(fits, taken, mode))
  scope_envvars(RWS_QR = 0)
  unreplayed <- lapply(modes, function(mode) lapply(fits, rws_serialize, mode))
  for (i in seq_along(modes)) {
    for (name in c("binomial", "poisson")) {
      if (name == "poisson" || counts[[i]][[name]][["product"]] == 1) {
        expect_identical(counts[[i]][[name]], c(product = 1, weights = 1))
        expect_lt(length(written[[i]][[name]]), length(unreplayed[[i]][[name]]))
      } else {
        expect_identical(written[[i]][[name]], unreplayed[[i]][[name]])
      }
      expect_true(same_fit(rws_unserialize(written[[i]][[name]]), fits[[name]]))
    }
    same <- c("few", "binomial after", "binomial copied", "binomial changed", "poisson copied")
    # in compact mode these two are replayed for the bytes of the matrix alone
    if (modes[[i]] == "balanced")
      same <- c(same, "poisson after", "poisson changed")
    for (name in same)
      expect_identical(written[[i]][[name]], unreplayed[[i]][[name]])
  }

  # The two in an element before the matrix. An equal payload is found
  # without this switch, and here only the object is.
  inside <- fits$poisson
  inside$rank <- list(inside[parts], others)
  scope_envvars(RWS_DEDUP_PAYLOADS = 0)
  unreplayed <- lapply(modes, rws_serialize, x = inside)
  scope_envvars("RWS_QR")
  expect_identical(lapply(modes, rws_serialize, x = inside), unreplayed)
})

test_that("the vectors that a replay gives count before the scalars of its matrix are searched for", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1)
  # A dictionary of the few rows of this matrix takes less than its replay
  # by itself. It must not end the trial, as the fit is smaller with that.
  data <- glm_data(8000L)
  data$region <- factor(sample.int(10L, nrow(data), TRUE))
  fit <- with_data(data, glm(cost ~ region, Gamma("log"), d))
  expect_true(has_feature(rws_serialize(fit$qr), "matrix_rows"))
  expect_identical(glm_records(fit, "balanced")[c("product", "weights")], c(product = 1, weights = 0))

  bytes <- rws_serialize(fit)
  scope_envvars(RWS_QR = 0)
  expect_lt(length(bytes), length(rws_serialize(fit)))
  expect_true(same_fit(rws_unserialize(bytes), fit))
})

test_that("the vectors of a fit do not count for its matrix in another shape", {
  skip_if_not(computes_glm() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1)
  data <- glm_data(4000L)
  data$region <- factor(sample.int(16L, nrow(data), TRUE))
  fit <- with_data(data, glm(late ~ region, binomial, d))
  # Few different rows, short enough columns for a QR matrix, and twice as
  # many rows as the fit in the shape that goes out first. Measuring the
  # linear predictors for that one read past their end, which only a
  # memory checker is sure to see.
  few <- matrix(round(runif(64L), 6) / 1000, 8L)
  view <- few[sample.int(8L, 8000L, TRUE), ]
  fit$qr$qr <- matrix(view, 4000L)
  view <- .Internal(wrap_meta(fit$qr$qr, NA_integer_, 0L))
  dim(view) <- c(8000L, 8L)
  skip_if_not(is_altrep(view))
  expect_true(same_object(altrep_data1(view), fit$qr$qr))
  fit$rank <- view
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(fit, mode)
    expect_true(has_feature(bytes, "matrix_rows"))
    expect_true(same_fit(rws_unserialize(bytes), fit))
  }
})

test_that("the weights of a fit count for what they take after its linear predictors", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  # with an offset the replay gives the weights only
  fit <- with_data(glm_data(24000L), glm(events ~ group + count, poisson, d, offset = log(exposure)))
  modes <- c("balanced", "compact")
  written <- lapply(modes, rws_serialize, x = fit)
  counts <- lapply(modes, glm_records, x = fit)
  # by its own bytes the matrix is a dictionary in both modes
  for (mode in modes)
    expect_false(has_feature(rws_serialize(fit$qr, mode), "qr"))

  scope_envvars(RWS_QR = 0)
  unreplayed <- lapply(modes, rws_serialize, x = fit)
  # compact mode has the weights follow from the linear predictors
  expect_identical(counts[[1L]][["weights"]], 1)
  expect_lt(length(written[[1L]]), length(unreplayed[[1L]]))
  expect_identical(counts[[2L]][["weights"]], 0)
  expect_identical(written[[2L]], unreplayed[[2L]])
  for (bytes in written)
    expect_true(same_fit(rws_unserialize(bytes), fit))
})

test_that("tables found along a QR matrix are not tried along the vectors of its fit", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  fit <- with_data(glm_data(24000L), glm(events ~ group + count, poisson, d, offset = log(exposure)))
  qr <- fit$qr$qr
  set.seed(666)
  # the matrix is 'scaled' by a table of its rows, and no longer the newest key
  scaled <- array(as.vector(qr) / (sample(10:90, nrow(qr), TRUE) / 10), dim(qr))
  x <- list(scaled = scaled, newer = array(rnorm(length(qr)), dim(qr)), fit = fit)

  expect_identical(glm_records(x, "compact")[["weights"]], 0)
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(x, mode))
    expect_identical(out[1:2], x[1:2])
    expect_true(same_fit(out$fit, fit))
  }
})

test_that("a fit whose matrix is not replayed leaves a later one what an earlier matrix kept", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  scope_envvars(compression_switches, RWS_GLM = 1)
  # with fewer rows balanced mode does not get as far as a trial of 'between'
  fits <- with_data(glm_data(24000L), list(
    first = glm(late ~ group + count + price, binomial, d),
    # the vectors of this one take less than the replay
    between = glm(late ~ group, binomial, d)
  ))
  # the first does not take the product, and the last has the same matrix
  fits$last <- fits$first
  fits$first$linear.predictors <- fits$first$linear.predictors + rnorm(24000L)

  for (mode in c("balanced", "compact")) {
    expect_identical(glm_records(fits, mode)[["product"]], 1)
    out <- rws_unserialize(rws_serialize(fits, mode))
    for (name in names(fits))
      expect_true(same_fit(out[[name]], fits[[name]]))
  }
})

test_that("a fit inside another leaves it what its QR matrix kept", {
  skip_if_not(computes_glm() && own_blas() && replays_qr())
  # The inner matrix is not replayed for its own bytes, which would end what
  # the outer one kept.
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  fits <- with_data(glm_data(), list(
    outer = glm(late ~ group + count + price, binomial, d),
    # a matrix that goes out as a dictionary anywhere, and one that is
    # replayed for its vectors
    few = glm(events ~ group, poisson, d),
    vectors = glm(events ~ group + count, poisson, d)
  ))

  for (name in c("few", "vectors")) {
    # between the matrix and the linear predictors
    nested <- fits$outer
    nested$family <- list(nested$family, fits[[name]])
    for (mode in c("balanced", "compact")) {
      apart <- rws_serialize(fits[c("outer", name)], mode)
      expect_lt(length(rws_serialize(nested, mode)), 1.1 * length(apart))
      expect_identical(glm_records(nested, mode)[c("product", "weights")], c(product = 1, weights = 1))
    }
    for (mode in c("balanced", "compact"))
      expect_true(same_fit(rws_unserialize(rws_serialize(nested, mode)), nested))
  }
})

test_that("a list keeps its order where the linear predictors are a reference in it", {
  skip_if_not(computes_glm())
  # which puts the QR matrix, and what follows from it, behind the model frame
  scope_envvars(compression_switches, RWS_GLM = 1, RWS_QR_LOOKUPS = 0)
  fit <- with_data(glm_data(), glm(cost ~ group + count + price, gaussian, d))
  data <- plain(fit$linear.predictors)
  response <- plain(fit$y)

  # one vector for the two, as R before 4.0 has them, or one object
  view <- .Internal(wrap_meta(data, NA_integer_, 0L))
  other <- .Internal(wrap_meta(data, NA_integer_, 0L))
  expect_true(same_object(altrep_data1(view), altrep_data1(other)))
  expect_false(same_object(view, other))
  fit$y <- response
  for (fitted in list(view, other, data)) {
    fit$fitted.values <- fitted
    fit$linear.predictors <- view
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_glm(fit, mode)
      expect_identical(bytes$with, bytes$without)
      expect_identical(plain(rws_unserialize(bytes$with)$linear.predictors), data)
    }
  }
})

test_that("a fit is written as glm() returned it, with data that the model frame shares", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches, RWS_GLM = 1)
  fit <- with_data(glm_data(), glm(cost ~ group + count + price, gaussian("log"), d))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(fit, mode))
    expect_identical(out$residuals, fit$residuals)
    expect_identical(out$model$cost, fit$model$cost)
  }
  expect_identical(glm_records(fit)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
})

test_that("a fit that follows what R reads through a package's ALTREP class keeps two vectors", {
  skip_if_not(computes_glm())
  # only this trial counts what is handed over
  scope_envvars(compression_switches, RWS_FIT = 0, RWS_QR = 0)
  fit <- with_data(glm_data(), glm(late ~ group + count + price, binomial, d))
  fit$linear.predictors <- plain(fit$linear.predictors)
  expect_false(is_altrep(fit$linear.predictors))
  expect_identical(glm_records(fit)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))

  # The linear predictors go out before the fit, which refers to them,
  # and nothing is computed from a reference.
  shared <- list(fit$linear.predictors, fit)
  expect_identical(glm_records(shared)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  expect_true(same_fit(rws_unserialize(rws_serialize(shared, "compact")), shared))

  # An element of the fit after its linear predictors, and before the
  # two vectors in the order that they are written in, is of such a
  # class. Its Unserialize method is given the linear predictors that
  # the reader has made by then, and changes them: see test-packages.R.
  # The fitted values and the residuals do not follow from what it left.
  state <- new.env(parent = emptyenv())
  state$value <- fit$linear.predictors
  input <- fit
  input$aic <- changing_state(state)
  expect_true(same_object(input$linear.predictors, state$value))
  expect_lt(match("linear.predictors", names(input)), match("aic", names(input)))
  bytes <- rws_serialize(input, "compact")
  expect_false(has_glm(bytes))
  out <- rws_unserialize(bytes)
  expect_identical(out$linear.predictors[[100L]], -1)
  expect_identical(out$fitted.values, fit$fitted.values)
  expect_identical(out$residuals, fit$residuals)
  expect_false(fit$linear.predictors[[100L]] == -1)

  # What a reader hands over before the fit, with a state of its own,
  # leaves the two vectors that are computed from the stream.
  Sys.unsetenv("RWS_QR")
  if (own_blas() && replays_qr()) {
    other <- new.env(parent = emptyenv())
    other$value <- as.double(1:200)
    before <- list(changing_state(other), fit)
    expect_identical(glm_records(fit)[1:4], c(product = 1, weights = 1, fitted = 1, residuals = 1))
    expect_identical(glm_records(before)[1:4], c(product = 1, weights = 1, fitted = 0, residuals = 0))
    out <- rws_unserialize(rws_serialize(before, "compact"))[[2L]]
    expect_true(same_fit(out, fit))
  }
})

# The bytes of doubles or integers as a stream has them.
as_bytes <- function(x) {
  writeBin(x, raw())
}

# A vector of doubles or integers as an item of a stream.
stored_vector <- function(x) {
  c(as.raw(if (is.integer(x)) 12 else 13), varints(length(x)), as_bytes(x))
}

# A vector that a reader computes as an item of a stream: the marker, the
# length, the kind, for the two kinds that have them the link and the
# positions of what it is computed from, the corrections, and the hash of
# 'result'.
glm_record <- function(kind, result, link = NULL, positions = NULL, corrections = as.raw(0), n = length(result),
                       tag = 13, hash = .Call(rws:::r_rws_qr_hash, as.double(result))) {
  marker <- as.raw(c(240, rep(255, 8), 1))
  # each is a place: how many positions lead to the element, and those
  places <- unlist(lapply(positions, function(place) c(as.raw(length(place)), varints(place))))
  c(as.raw(tag), marker, varints(n), as.raw(c(kind, link)), places, corrections, hash)
}

# A stream of these items in one block that is stored as it is.
stored_stream <- function(items, features = "glm") {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), features)
  data <- c(items, as.raw(31))
  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

# A stream of a list of the linear predictors 'eta', the response 'y' and
# the items in '...'.
glm_stream <- function(..., eta = c(0.5, 1, 2, 4), y = c(3, 5, 7, 9), features = "glm") {
  items <- c(...)
  stored_stream(c(as.raw(c(17, 2L + ...length())), stored_vector(eta), stored_vector(y), items), features)
}

# The fitted values and the residuals that a link function gives, by R's
# arithmetic and the exp() of the reader.
link_vectors <- function(link, eta, y) {
  eps <- .Machine$double.eps
  e <- .Call(rws:::r_rws_exp, pmin(pmax(eta, -700), 700))
  values <- switch(
    link,
    identity = list(eta, 1),
    log = list(ifelse(eta < -700, eps, pmax(e, eps)), ifelse(eta < -700, eps, pmax(e, eps))),
    logit = {
      odds <- ifelse(eta < -30, eps, ifelse(eta > 30, 1 / eps, e))
      list(odds / (1 + odds), ifelse(abs(eta) > 30, eps, e / ((1 + e) * (1 + e))))
    },
    inverse = list(1 / eta, -(1 / (eta * eta)))
  )
  list(fitted = values[[1L]] + 0 * eta, residuals = (y - values[[1L]]) / values[[2L]])
}

test_that("a reader computes each link function as R does", {
  skip_if_not(computes_glm())
  links <- c(identity = 0, log = 1, logit = 2, inverse = 3)
  eta <- c(0.5, -0.5, 1, 30, -30, 30.5, -30.5, 36.5, -36.5, 700, -700, -800, fixture_negative_zero, 1e-300)
  y <- c(0, 1, 0.25, 3, 5, 7, 9, 0, 1, 2, 3, 4, 5, 6)
  for (name in names(links)) {
    expected <- link_vectors(name, eta, y)
    bytes <- glm_stream(
      glm_record(2, expected$fitted, links[[name]], 0),
      glm_record(3, expected$residuals, links[[name]], c(0, 1)),
      eta = eta,
      y = y
    )
    out <- rws_unserialize(bytes)
    expect_true(identical(out, list(eta, y, expected$fitted, expected$residuals), num.eq = FALSE))

    # R's own functions give these but for the last place of exp()
    family <- switch(name, identity = gaussian(), log = poisson(), logit = binomial(), inverse = Gamma())
    ours <- out[[3L]][abs(eta) <= 700]
    theirs <- family$linkinv(eta)[abs(eta) <= 700]
    expect_true(all(ours == theirs | abs(ours / theirs - 1) < 1e-15))
  }
  expect_identical(link_vectors("logit", c(-31, 31), 0)$fitted, binomial()$linkinv(c(-31, 31)))
  expect_identical(link_vectors("log", -800, 0)$fitted, poisson()$linkinv(-800))

  # a response of integers is subtracted from as the doubles that they are
  counts <- c(0L, 3L, NA, 2147483647L)
  expected <- link_vectors("log", c(0.5, 1, 2, 4), as.double(replace(counts, 3L, -2147483648)))
  bytes <- glm_stream(glm_record(3, expected$residuals, 1, c(0, 1)), y = counts)
  expect_identical(rws_unserialize(bytes)[[3L]], expected$residuals)

  # corrections go over what is computed, and the hash is of the result
  result <- replace(link_vectors("inverse", c(0.5, 1, 2, 4), 0)$fitted, c(1L, 4L), c(NA, -7))
  corrected <- c(as.raw(c(2, 0)), as_bytes(NA_real_), as.raw(3), as_bytes(-7))
  bytes <- glm_stream(glm_record(2, result, 3, 0, corrected))
  expect_true(identical(rws_unserialize(bytes)[[3L]], result, num.eq = FALSE, single.NA = FALSE))

  # the linear predictors can be behind the vector, and the vector of
  # another list than the one that the stream began
  after <- stored_stream(c(as.raw(c(17, 2)), glm_record(2, c(2, 1, 0.5, 0.25), 3, 1), stored_vector(c(0.5, 1, 2, 4))))
  expect_error(rws_unserialize(after), "invalid glm vector")
  inner <- c(as.raw(c(17, 2)), stored_vector(c(0.5, 1, 2, 4)), glm_record(2, c(2, 1, 0.5, 0.25), 3, 0))
  expect_identical(
    rws_unserialize(glm_stream(inner)),
    list(c(0.5, 1, 2, 4), c(3, 5, 7, 9), list(c(0.5, 1, 2, 4), c(2, 1, 0.5, 0.25)))
  )
})

test_that("a computed vector is read where subnormals are flushed to zero", {
  skip_if_not(computes_glm())
  eta <- c(0.5, 1, 2, 4)
  expected <- link_vectors("log", eta, c(3, 5, 7, 9))
  fitted <- glm_stream(glm_record(2, expected$fitted, 1, 0))
  residuals <- glm_stream(glm_record(3, expected$residuals, 1, c(0, 1)))

  # no QR matrix is in these streams, which would have the reader leave that mode
  scope_flushed_subnormals()
  expect_identical(rws_unserialize(fitted)[[3L]], expected$fitted)
  expect_true(flushes_subnormals())
  expect_identical(rws_unserialize(residuals)[[3L]], expected$residuals)
  expect_true(flushes_subnormals())
})

test_that("the kind, link, positions, corrections and hash of a computed vector are checked", {
  skip_if_not(computes_glm())
  fitted <- c(2, 1, 0.5, 0.25)
  bytes <- glm_stream(glm_record(2, fitted, 3, 0))
  expect_identical(rws_unserialize(bytes)[[3L]], fitted)
  expect_error(rws_unserialize(redigest(set_features(bytes, "glm", value = FALSE))), "invalid glm vector")

  # an integer vector, one with attributes, and one that is no element of
  # a list
  for (tag in c(12, 14))
    expect_error(rws_unserialize(glm_stream(glm_record(2, fitted, 3, 0, tag = tag))), "invalid")
  expect_error(rws_unserialize(stored_stream(glm_record(2, fitted, 3, 0))), "invalid fit element")
  expect_error(rws_unserialize(glm_stream(glm_record(2, numeric(), 3, 0))), "invalid glm vector")

  expect_error(rws_unserialize(glm_stream(glm_record(4, fitted, 3, 0))), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(255, fitted, 3, 0))), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(2, fitted, 4, 0))), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(3, fitted, 255, c(0, 1)))), "invalid glm vector")

  # Itself, an element that the list has not, and one past its end; then
  # vectors of another length and of other types. Only the response can
  # be integers.
  expect_error(rws_unserialize(glm_stream(glm_record(2, fitted, 3, 2))), "invalid glm vector")
  for (at in c(3, 2000000))
    expect_error(rws_unserialize(glm_stream(glm_record(2, fitted, 3, at))), "invalid fit element")
  expect_error(rws_unserialize(glm_stream(glm_record(3, fitted, 3, c(0, 2)))), "invalid glm vector")

  # A place is one to four positions, each in the list that the one before
  # it led to: the linear predictors can be inside an element.
  nested <- function(place) {
    inner <- c(as.raw(c(17, 1)), stored_vector(c(0.5, 1, 2, 4)))
    stored_stream(c(as.raw(c(17, 2)), inner, glm_record(2, fitted, 3, list(place))))
  }
  expect_identical(rws_unserialize(nested(c(0, 0)))[[2L]], fitted)
  expect_error(rws_unserialize(nested(c(0, 1))), "invalid fit element")
  expect_error(rws_unserialize(nested(c(0, 0, 0))), "invalid fit element")
  expect_error(rws_unserialize(nested(integer())), "invalid fit element")
  expect_error(rws_unserialize(nested(c(0, 0, 0, 0, 0))), "invalid fit element")
  expect_error(rws_unserialize(nested(0)), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(2, fitted, 3, 1), y = 1:4)), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(2, fitted, 3, 1), y = c(1, 2, 3))), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(3, fitted, 3, c(0, 1)), y = 1:5)), "invalid glm vector")
  strings <- c(as.raw(c(17, 3)), stored_vector(c(0.5, 1, 2, 4)), as.raw(c(16, 0)), glm_record(3, fitted, 3, c(0, 1)))
  expect_error(rws_unserialize(stored_stream(strings)), "invalid glm vector")

  # the two kinds that a QR matrix keeps, without one
  expect_error(rws_unserialize(glm_stream(glm_record(0, fitted))), "invalid glm vector")
  expect_error(rws_unserialize(glm_stream(glm_record(1, fitted))), "invalid glm vector")

  # more corrections than elements, an element past the end, and one twice
  record <- function(corrections) glm_stream(glm_record(2, fitted, 3, 0, corrections))
  expect_error(rws_unserialize(record(as.raw(5))), "invalid glm vector corrections")
  expect_error(rws_unserialize(record(c(as.raw(c(1, 4)), as_bytes(1)))), "invalid glm vector correction")
  beyond <- c(as.raw(c(2, 3)), as_bytes(1), as.raw(1), as_bytes(1))
  expect_error(rws_unserialize(record(beyond)), "invalid glm vector correction")
  twice <- c(as.raw(c(2, 1)), as_bytes(1), as.raw(0), as_bytes(1))
  expect_error(rws_unserialize(record(twice)), "invalid glm vector correction")

  # A vector that the arithmetic does not give. The digest of the stream
  # is right, so the error does not say that the input is corrupt, and
  # its class does not either.
  off <- glm_stream(glm_record(2, replace(fitted, 2L, 1 + 2^-52), 3, 0))
  expect_error(rws_unserialize(off), "a vector of a model was not restored as it was saved")
  refused <- tryCatch(rws_unserialize(off), error = identity)
  expect_identical(class(refused), c("rws_error", "error", "condition"))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  writeBin(off, file)
  expect_error(rws_read(file), "not restored as it was saved")

  # a stream that ends in the hash, and in a correction
  whole <- without_digest(glm_stream(glm_record(2, fitted, 3, 0, c(as.raw(c(1, 0)), as_bytes(2)))))
  at <- length(file_header(whole)) + 1L
  for (missing in c(5L, 12L)) {
    short <- whole[seq_len(length(whole) - missing)]
    short[at] <- as.raw(as.integer(short[at]) - missing)
    expect_error(rws_unserialize(with_digest(short)), "unexpected end")
  }
})

# A column of glm_matrix() as its record has it: every row of the model
# matrix and no corrections, or the rows of the matrix below the first two.
glm_matrix_column <- function(replayed, model, lower) {
  if (replayed)
    c(as_bytes(model), as.raw(0))
  else
    as_bytes(lower)
}

# A replayed QR matrix of five rows and two columns as an item of a
# stream, as qr_stream() of test-qr.R writes one: the first two rows of
# each column are those of the matrix, and the rest those of the model
# matrix, times their scales if 'flags' has them. Returns the item, the
# matrix, and what a reader keeps of it for the vectors of a fit.
glm_matrix <- function(flags = 2 + 4 + 8, kinds = c(1, 1), multipliers = c(3, 0.5), scales = c(2, 0.5, 4)) {
  first <- c(9, 10, 1.5, 2, 4)
  second <- c(11, 12, 0.25, 0.5, -1)
  scalar <- 1.5
  scaled <- bitwAnd(flags, 2) != 0
  lower <- cbind(first, second)[3:5, ] * if (scaled) scales else 1
  lower[, 2L] <- lower[, 2L] + scalar * lower[, 1L]
  matrix <- c(-1, 0.5, lower[, 1L], 7, -1, lower[, 2L])
  item <- c(
    as.raw(13), as.raw(c(245, rep(255, 8), 1)), varints(c(5, 2)), as.raw(c(flags, kinds)),
    as_bytes(c(-1, 0.5, 7, -1)),
    if (kinds[2L] == 1) as_bytes(scalar),
    if (scaled) c(as.raw(3), as_bytes(scales)),
    if (bitwAnd(flags, 4) != 0) as_bytes(multipliers),
    glm_matrix_column(kinds[1L] == 1, first, lower[, 1L]),
    glm_matrix_column(kinds[2L] == 1, second, lower[, 2L]),
    .Call(rws:::r_rws_qr_hash, matrix)
  )
  list(
    item = item,
    matrix = matrix,
    product = multipliers[1L] * first + multipliers[2L] * second,
    weights = c(0, 0, scales * scales)
  )
}

test_that("a reader keeps the product and the scales of a QR matrix for one vector each", {
  skip_if_not(computes_glm() && replays_qr())
  qr <- glm_matrix()
  stream <- function(..., matrix = qr, features = c("qr", "glm")) {
    stored_stream(c(as.raw(c(17, 1L + ...length())), matrix$item, ...), features)
  }
  out <- rws_unserialize(stream(glm_record(0, qr$product), glm_record(1, qr$weights)))
  expect_identical(out, list(qr$matrix, qr$product, qr$weights))

  # in either order, and with the weights that the first rows have
  weights <- replace(qr$weights, 1:2, c(0.5, 0.25))
  corrected <- c(as.raw(c(2, 0)), as_bytes(0.5), as.raw(1), as_bytes(0.25))
  out <- rws_unserialize(stream(glm_record(1, weights, corrections = corrected), glm_record(0, qr$product)))
  expect_identical(out, list(qr$matrix, weights, qr$product))

  # only as elements of a list, which an expression vector is not
  for (record in list(glm_record(0, qr$product), glm_record(1, qr$weights))) {
    expression <- stored_stream(c(as.raw(c(18, 2)), qr$item, record), c("qr", "glm"))
    expect_error(rws_unserialize(expression), "invalid glm vector")
  }
  expect_identical(
    rws_unserialize(stored_stream(c(as.raw(c(18, 1)), qr$item), c("qr", "glm"))),
    as.expression(list(qr$matrix))
  )

  # each once, of the length of the matrix's rows, and only if it was kept
  expect_error(
    rws_unserialize(stream(glm_record(0, qr$product), glm_record(0, qr$product))),
    "invalid glm vector"
  )
  expect_error(
    rws_unserialize(stream(glm_record(1, qr$weights), glm_record(1, qr$weights))),
    "invalid glm vector"
  )
  expect_error(rws_unserialize(stream(glm_record(0, qr$product[-1L]))), "invalid glm vector")
  expect_error(rws_unserialize(stream(glm_record(1, c(qr$weights, 1)))), "invalid glm vector")
  only_scales <- glm_matrix(2 + 8)
  expect_identical(
    rws_unserialize(stream(glm_record(1, qr$weights), matrix = only_scales)),
    list(qr$matrix, qr$weights)
  )
  expect_error(rws_unserialize(stream(glm_record(0, qr$product), matrix = only_scales)), "invalid glm vector")
  only_product <- glm_matrix(4)
  expect_identical(
    rws_unserialize(stream(glm_record(0, qr$product), matrix = only_product)),
    list(only_product$matrix, qr$product)
  )
  expect_error(rws_unserialize(stream(glm_record(1, qr$weights), matrix = only_product)), "invalid glm vector")

  # the next matrix takes the place of what the last one kept
  second <- glm_matrix(4, multipliers = c(-1, 2))
  out <- rws_unserialize(stream(second$item, glm_record(0, second$product)))
  expect_identical(out, list(qr$matrix, second$matrix, second$product))
  expect_error(rws_unserialize(stream(second$item, glm_record(1, qr$weights))), "invalid glm vector")

  # A column that is written as it is has no rows of the model matrix to
  # multiply: its multiplier is zero.
  raw_column <- glm_matrix(4, kinds = c(1, 0), multipliers = c(3, 0))
  out <- rws_unserialize(stream(glm_record(0, raw_column$product), matrix = raw_column))
  expect_identical(out, list(raw_column$matrix, raw_column$product))
  expect_error(
    rws_unserialize(stream(matrix = glm_matrix(4, kinds = c(1, 0), multipliers = c(3, 0.5)))),
    "invalid QR matrix product"
  )

  # the flags need the feature, and scales to keep
  expect_error(rws_unserialize(stream(features = "qr")), "invalid QR matrix flags")
  expect_error(rws_unserialize(stream(matrix = glm_matrix(8))), "invalid QR matrix flags")
  expect_error(rws_unserialize(stream(matrix = glm_matrix(16))), "invalid QR matrix flags")
})

# The MD5 of the bytes of rws_exp() for 2.2 million arguments, which are
# the same doubles wherever they are made: integers times powers of two,
# and for the first of them one product more. They cover the range of the
# function evenly, the arguments from -32 to 32 where the logit link has
# its cutoffs more closely, every exponent from -60 to 8, and what is
# around the logarithm of .Machine$double.eps, where the log link has its
# floor.
exp_digest <- function() {
  k <- seq_len(2^20) - 2^19
  mantissas <- 1 + (0:1023) / 1024
  small <- as.vector(outer(mantissas, 2^(-60:8)))
  x <- c(k * (700 / 2^19), k / 2^14, small, -small, -36 - (45000:46100) / 2^20)
  stopifnot(length(x) == 2239565L, !anyNA(x), abs(x) <= 700)

  file <- tempfile()
  on.exit(unlink(file))
  writeBin(.Call(rws:::r_rws_exp, x), file, endian = "little")
  unname(tools::md5sum(file))
}

test_that("the exponential is the same doubles from every compiler and processor", {
  # a build that computes otherwise finds that out, and computes no vector
  skip_if_not(packs_decimals() && .Call(rws:::r_rws_exp_exact))
  expect_identical(exp_digest(), "016b147f300286bd47efffc7bea5328b")

  # with the fused step in software, as on a processor that has none
  scope_fused_steps("without_fma")
  expect_identical(exp_digest(), "016b147f300286bd47efffc7bea5328b")
})

test_that("the exponential that a reader computes is the correctly rounded one", {
  # its steps are those of doubles, which a build that computes in more
  # places does not take, and such a build computes no vector with it
  skip_if_not(packs_decimals())
  # arguments for which the C library of macOS 26 on arm64 is a place off,
  # then others, each with the nearest double to its exponential
  cases <- c(
    "-0x1.07f762b96b170p+5", "0x1.511f87cc8d375p-48",
    "-0x1.b31240e1df392p+4", "0x1.b4a3c034f1025p-40",
    "-0x1.b446547688584p+7", "0x1.39ee92c354487p-315",
    "-0x1.11b078b221d10p+7", "0x1.7d52d7781dd02p-198",
    "0x1.32b66ec96cc14p+3", "0x1.c66ce5c08869ap+13",
    "-0x1.9e3ca29155550p+8", "0x1.4dbb2eed1e6e4p-598",
    "0x1.002ab5aa5cd10p+2", "0x1.b5ecdff774e63p+5",
    "0x1.36e8461acc852p+9", "0x1.10453ccf7500fp+897",
    "0x1.3901bbf06f096p+8", "0x1.7ce9ebe477b1ep+451",
    "0x1.1b374f4ee8d00p+5", "0x1.0d878f8d4d5a5p+51",
    "-0x1.8e2420601e0f8p+1", "0x1.6d3254c48aacap-5",
    "0x1.b365fe9897280p+1", "0x1.e02b5a5283532p+4",
    "-0x1.7119569b0b020p-1", "0x1.f1fcd979a598cp-2",
    "0x1.2314b97e1b66ep+9", "0x1.d7d2aab3a3a37p+839",
    "0x0p+0", "0x1p+0",
    "0x1p+0", "0x1.5bf0a8b145769p+1",
    "-0x1p+0", "0x1.78b56362cef38p-2",
    "0x1.5ep+9", "0x1.d945df4f8ec8ep+1009",
    "-0x1.5ep+9", "0x1.14f2b0fb9307fp-1010",
    "0x1p-60", "0x1p+0",
    "-0x1p-60", "0x1p+0",
    "0x1p-1", "0x1.a61298e1e069cp+0",
    "0x1.205966f2b4f12p+5", "0x1.fffffffffffe9p+51",
    "-0x1.205966f2b4f12p+5", "0x1.000000000000bp-52",
    "0x1.5798ee2308c3ap-27", "0x1.0000002af31dcp+0"
  )
  cases <- matrix(as.numeric(cases), 2L)
  expect_false(anyNA(cases))
  expect_identical(.Call(rws:::r_rws_exp, cases[1L, ]), cases[2L, ])
  expect_identical(.Call(rws:::r_rws_exp, c(fixture_negative_zero, 2^-1074, -2^-1074)), c(1, 1, 1))

  # nothing past the arguments that the link functions give it
  expect_identical(.Call(rws:::r_rws_exp, c(700.0000001, -700.0000001, Inf, -Inf, NA, NaN)), rep(NaN, 6L))

  # the C library's is within a place of it everywhere, and the same for
  # all but a few arguments in a thousand
  set.seed(643)
  x <- c(runif(20000, -700, 700), runif(20000, -40, 40), rnorm(20000))
  ours <- .Call(rws:::r_rws_exp, x)
  expect_lt(max(abs(ours / exp(x) - 1)), 2.5e-16)
  expect_lt(mean(ours != exp(x)), 0.02)
  expect_true(.Call(rws:::r_rws_exp_exact) || !replays_qr())
})

test_that("a processor without FMA instructions writes and reads the same vectors", {
  skip_if_not(computes_glm())
  scope_envvars(compression_switches)
  fits <- c(fixture_glm(), fixture_glm_native())
  expected <- rws_serialize(fits, "compact")
  both <- replays_qr()

  scope_fused_steps("without_fma")
  expect_true(computes_glm())
  x <- c(runif(2000, -700, 700), -36.5, 0, 36.5)
  expect_lt(max(abs(.Call(rws:::r_rws_exp, x) / exp(x) - 1)), 2.5e-16)
  bytes <- rws_serialize(fits, "compact")
  if (both)
    expect_identical(bytes, expected)
  expect_true(same_fit(rws_unserialize(bytes), fits))
  expect_true(same_fit(rws_unserialize(expected), fits))
})

test_that("a machine that has no steps that round once computes no exponential", {
  skip_if_not(computes_glm())
  # without the QR matrices, whose replay such a machine refuses first
  scope_envvars(compression_switches, RWS_QR = 0)
  fits <- fixture_glm_native()
  written <- rws_serialize(fits, "compact")
  expect_identical(glm_records(fits)[c("fitted", "residuals")], c(fitted = 2, residuals = 2))

  scope_fused_steps("rounds_twice")
  expect_true(computes_glm())
  expect_identical(rws_serialize(fits, "compact"), written)
  expect_true(same_fit(rws_unserialize(written), fits))

  scope_fused_steps("never_once")
  expect_false(computes_glm())
  expect_error(rws_unserialize(written), "numbers in a form that cannot be read exactly")
  refused <- tryCatch(rws_unserialize(written), error = identity)
  expect_identical(class(refused)[1:2], c("rws_unsupported_error", "rws_error"))

  # it writes those vectors as they are, and still computes the links
  # that only divide
  expect_identical(glm_records(fits)[c("fitted", "residuals")], c(fitted = 0, residuals = 0))
  expect_true(same_fit(rws_unserialize(rws_serialize(fits, "compact")), fits))
  inverse <- fixture_glm()$inverse
  expect_identical(glm_records(inverse)[c("fitted", "residuals")], c(fitted = 1, residuals = 1))
  expect_true(same_fit(rws_unserialize(rws_serialize(inverse, "compact")), inverse))
})

test_that("the vectors of a fit require exact arithmetic", {
  skip_if(computes_glm())
  # the exponential may be all that is missing, and the QR matrix still
  # gives the linear predictors and the weights
  scope_envvars(compression_switches, RWS_QR = 0)
  fit <- fixture_glm_native()$logit
  expect_false(has_glm(rws_serialize(fit, "compact")))
  expect_true(same_fit(rws_unserialize(rws_serialize(fit, "compact")), fit))
  expect_error(
    rws_unserialize(glm_stream(glm_record(2, c(2, 1, 0.5, 0.25), 2, 0))),
    "numbers in a form that cannot be read exactly"
  )
})
