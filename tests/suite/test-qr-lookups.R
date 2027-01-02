source("fixtures/values.R", local = TRUE)

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

# How many columns each mode looks up.
lookups <- function(x) {
  c(balanced = .Call(rws:::r_rws_diagnostics, x)[["qr_lookups"]], compact = compact_trials(x)[["qr_lookups"]])
}

lookup_data <- function(n = 6000L) {
  set.seed(694)
  d <- data.frame(
    carrier = sample(c("AA", "B6", "DL", "EV", "UA", "WN"), n, TRUE),
    size = factor(sample(c("small", "medium", "large"), n, TRUE)),
    weekend = runif(n) < 2 / 7,
    price = round(runif(n, 1, 90), 2),
    visits = sample.int(60L, n, TRUE),
    weight = sample(c(0.5, 1, 2, 3.25), n, TRUE),
    stringsAsFactors = FALSE
  )
  rate <- d$visits / 40 + d$price / 90 + d$weekend
  d$y <- round(10 + rate + rnorm(n), 3)
  d$late <- runif(n) < plogis(rate - 1.5)
  d$events <- rpois(n, exp(rate / 2))
  d
}

# The value of 'expr' where 'd' is 'data' and nothing else is defined, as
# the formula of a fit keeps the environment that it is made in.
with_data <- function(data, expr) {
  eval(substitute(expr), list2env(list(d = data), parent = globalenv()))
}

# 'x' with and without the lookups, in 'mode'.
with_and_without_lookups <- function(x, mode) {
  with <- rws_serialize(x, mode)
  scope_envvars(RWS_QR_LOOKUPS = 0)
  list(with = with, without = rws_serialize(x, mode))
}

expect_fit_restored <- function(out, fit) {
  expect_identical(names(out), names(fit))
  for (name in setdiff(names(fit), c("terms", "model", "family", "formula")))
    expect_true(same_bits(out[[name]], fit[[name]]))
  expect_identical(names(out$model), names(fit$model))
  for (i in seq_along(fit$model))
    expect_true(same_bits(out$model[[i]], fit$model[[i]]))
}

test_that("the columns that stand for a factor are looked up in the model frame", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  fits <- with_data(lookup_data(), list(
    # how many columns follow from one of the frame, the intercept with them
    list(6, lm(y ~ price + carrier, d)),
    list(3, lm(y ~ price + size, d)),
    list(2, lm(y ~ weekend + price, d)),
    list(9, lm(y ~ carrier + size + weekend + price, d)),
    list(9, lm(y ~ 0 + carrier + size + weekend + price, d)),
    list(8, lm(y ~ price + carrier + size, d, contrasts = list(carrier = "contr.sum", size = "contr.helmert"))),
    list(6, lm(y ~ price + carrier, d, weights = weight)),
    list(8, glm(late ~ price + carrier + size, binomial, d)),
    list(8, glm(events ~ price + carrier + size, poisson, d))
  ))
  for (case in fits) {
    fit <- case[[2L]]
    expect_identical(lookups(fit), c(balanced = case[[1L]], compact = case[[1L]]))
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_lookups(fit, mode)
      expect_true(has_feature(bytes$with, "qr_lookups"))
      expect_false(has_feature(bytes$without, "qr_lookups"))
      expect_lt(length(bytes$with), length(bytes$without))
      expect_identical(written_bytes(fit, mode), bytes$with)
      expect_fit_restored(rws_unserialize(bytes$with), fit)

      unmarked <- set_features(bytes$with, "qr_lookups", value = FALSE)
      expect_error(rws_unserialize(redigest(unmarked)), "unexpected list order")
    }
    for (mode in c("none", "fast"))
      expect_false(has_feature(rws_serialize(fit, mode), "qr_lookups"))
  }
})

test_that("an indicator that replays exactly needs no full column of Q R", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(80000L), lm(y ~ visits + price + carrier, d))
  check <- function(lookups, products) {
    counts <- .Call(rws:::r_rws_diagnostics, fit)
    expect_identical(counts[["qr_lookups"]], lookups)
    expect_identical(counts[["qr_products"]], products)
    expect_fit_restored(rws_unserialize(rws_serialize(fit, "balanced")), fit)
  }

  # The intercept twice (once to check for weights), visits and price.
  check(6, 4)

  # Change one row outside the sample between the reference level and
  # another. The replay must reject just that indicator.
  carrier <- fit$model$carrier
  levels <- fit$xlevels$carrier
  fit$model$carrier[10L] <- if (carrier[10L] == levels[1L]) levels[2L] else levels[1L]
  check(5, 5)
  fit$model$carrier <- carrier

  # A level seen only in the first rows is missing from the sample.
  # The full product still finds all the lookups.
  fit$model$carrier[1L] <- "rare"
  check(6, 9)
})

# lookup_data() with ordered factors of 'levels' levels each, named g and the
# number of levels, whatever contrasts the session has for them.
ordered_data <- function(levels, n = 6000L) {
  d <- lookup_data(n)
  for (count in levels) {
    g <- ordered(sample(rep(seq_len(count), length.out = n)))
    contrasts(g) <- "contr.poly"
    d[[sprintf("g%d", count)]] <- g
  }
  d
}

test_that("the columns of an ordered factor are looked up as those of any other", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  d <- ordered_data(c(2L, 3L, 5L, 8L, 20L))
  fits <- with_data(d, list(
    # with the intercept
    list(2, lm(y ~ price + g2, d)),
    list(7, lm(y ~ g3 + price + g5, d)),
    list(27, lm(y ~ price + g8 + g20, d)),
    list(5, lm(y ~ price + g5 - 1, d)),
    list(10, lm(y ~ carrier + g5 + price, d)),
    list(5, lm(y ~ price + g5, d, weights = weight)),
    list(8, glm(late ~ g8 + price, binomial, d)),
    list(5, glm(events ~ price + g5, poisson, d))
  ))
  for (case in fits) {
    fit <- case[[2L]]
    expect_identical(lookups(fit), c(balanced = case[[1L]], compact = case[[1L]]))
    for (mode in c("balanced", "compact"))
      expect_fit_restored(rws_unserialize(rws_serialize(fit, mode)), fit)
  }
})

test_that("an ordered factor takes little more than one with other contrasts", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  d <- ordered_data(c(5L, 8L))
  fits <- with_data(d, list(
    polynomial = lm(y ~ price + g5 + g8, d),
    treatment = lm(y ~ price + g5 + g8, d, contrasts = list(g5 = "contr.treatment", g8 = "contr.treatment"))
  ))
  for (mode in c("balanced", "compact")) {
    sizes <- vapply(fits, function(fit) length(rws_serialize(fit, mode)), 0L)
    # 11 columns have 72 numbers between them
    expect_lt(sizes[["polynomial"]], sizes[["treatment"]] + 72 * 8 + 512)
  }
})

test_that("contrasts are computed for as many levels as contr.poly() takes", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  expect_error(contr.poly(96L), "95")
  # its steps for the first contrast of 96 levels
  fit <- qr(outer(seq_len(96L) - mean(seq_len(96L)), 0:95, `^`))
  beyond <- qr.qy(fit, diag(diag(fit$qr)))[, 2L, drop = FALSE]
  cases <- list(
    # with the intercept
    list(2, contr.poly(95L)[, 1L, drop = FALSE]),
    list(2, contr.poly(95L)[, 94L, drop = FALSE]),
    list(1, beyond / sqrt(sum(beyond^2)))
  )
  for (case in cases) {
    d <- ordered_data(nrow(case[[2L]]))
    names(d)[ncol(d)] <- "g"
    contrasts(d$g, 1L) <- case[[2L]]
    fit <- with_data(d, lm(y ~ price + g, d))
    expect_identical(ncol(fit$qr$qr), 3L)
    expect_identical(lookups(fit), c(balanced = case[[1L]], compact = case[[1L]]))
    for (mode in c("balanced", "compact"))
      expect_fit_restored(rws_unserialize(rws_serialize(fit, mode)), fit)
  }
})

test_that("contrasts that only look like those of an ordered factor are kept as they are", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  d <- ordered_data(5L)
  polynomial <- contr.poly(5L)
  near <- polynomial
  near[2L, 1L] <- near[2L, 1L] * (1 + 2^-40)
  others <- list(
    # one number is not what R computes, by far less than Q R tells
    near = near,
    scores = contr.poly(5L, scores = c(1, 2, 4, 8, 16)),
    # the levels in another order
    reversed = polynomial[5:1, ]
  )
  for (name in names(others)) {
    contrasts(d$g5) <- others[[name]]
    fit <- with_data(d, lm(y ~ price + g5, d))
    for (mode in c("balanced", "compact"))
      expect_fit_restored(rws_unserialize(rws_serialize(fit, mode)), fit)
  }

  # a frame whose factor lacks a level, or has another in its place
  contrasts(d$g5) <- "contr.poly"
  fit <- with_data(d, lm(y ~ price + g5, d))
  for (value in c(NA, 1L)) {
    changed <- fit
    changed$model$g5 <- replace(fit$model$g5, fit$model$g5 == 5L, value)
    for (mode in c("balanced", "compact"))
      expect_fit_restored(rws_unserialize(rws_serialize(changed, mode)), changed)
  }
})

test_that("the search for scalars ends early for contrasts that were computed elsewhere", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  d <- ordered_data(5L)
  polynomial <- contr.poly(5L)[, 1L, drop = FALSE]
  counts <- list()
  for (name in c("own", "elsewhere")) {
    contrasts(d$g5, 1L) <- if (name == "own") polynomial else polynomial * (1 + 2^-40 * 1:5)
    fit <- with_data(d, lm(y ~ price + g5, d))
    counts[[name]] <- .Call(rws:::r_rws_diagnostics, fit)
    expect_fit_restored(rws_unserialize(rws_serialize(fit, "balanced")), fit)
  }
  expect_identical(counts$own[["qr_lookups"]], 2)
  expect_identical(counts$elsewhere[["qr_lookups"]], 1)
  # moving the scalars one by one takes twice as many again, or more
  expect_lt(counts$elsewhere[["qr_steps"]], 1.5 * counts$own[["qr_steps"]])
})

test_that("a column that is looked up takes a few bytes for each value", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  d <- lookup_data(20000L)
  d$region <- sample(state.name[1:25], nrow(d), TRUE)
  fits <- with_data(d, list(lm(y ~ price, d), lm(y ~ price + region, d)))
  expect_identical(lookups(fits[[2L]])[["balanced"]], 25)
  for (mode in c("balanced", "compact")) {
    size <- function(fit) length(rws_serialize(list(d, fit), mode))
    # and 27 * 27 numbers of the first rows, as many scalars and the names
    expect_lt(size(fits[[2L]]) - size(fits[[1L]]), 24 * (16 + 25 * 4) + 1.5 * 27 * 27 * 8 + 2000)
  }
})

test_that("a factor that went out before the fit serves it as well", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  d <- lookup_data()
  fit <- with_data(d, lm(y ~ price + carrier + weekend, d))
  # as a model without missing values has it, up to what this R copies
  fit$model$carrier <- d$carrier
  fit$model$weekend <- d$weekend
  input <- list(d$carrier, d$weekend, fit)
  expect_identical(lookups(input), c(balanced = 7, compact = 7))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(input, mode))
    expect_true(same_object(out[[1L]], out[[3L]]$model$carrier))
    expect_true(same_object(out[[2L]], out[[3L]]$model$weekend))
    expect_fit_restored(out[[3L]], fit)
  }
})

test_that("labels that R has yet to make of numbers leave a factor to look up in", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), lm(y ~ price + factor(visits %% 12L), d))
  skip_if_not(is_altrep(attr(fit$model[[3L]], "levels")))
  expect_identical(lookups(fit), c(balanced = 12, compact = 12))
  for (mode in c("balanced", "compact"))
    expect_fit_restored(rws_unserialize(rws_serialize(fit, mode)), fit)
})

test_that("the vectors of a fit are replayed as they are without lookups", {
  skip_if_not(own_blas() && replays_qr() && computes_glm())
  scope_envvars(compression_switches)
  # The response of the last three is data that the model frame shares, and
  # goes out before the frame all the same.
  fits <- with_data(lookup_data(), list(
    lm(y ~ price + carrier, d),
    lm(y ~ price + carrier, d, y = TRUE),
    glm(late ~ price + carrier, binomial, d),
    glm(events ~ price + carrier, poisson, d),
    glm(y ~ price + carrier, gaussian, d),
    glm(events ~ price + carrier, poisson, d, offset = log(weight))
  ))
  replays <- c("fit_effects", "fit_residuals", "glm_product", "glm_weights", "glm_fitted", "glm_residuals")
  for (fit in fits) {
    with <- compact_trials(fit)[replays]
    # R before 4.0 keeps the vectors of lm() as wrappers, which are not replayed
    if (getRversion() >= "4.0.0")
      expect_gt(sum(with), 1)
    expect_gt(lookups(fit)[["compact"]], 0)
    scope_envvars(RWS_QR_LOOKUPS = 0)
    expect_identical(compact_trials(fit)[replays], with)
    scope_envvars("RWS_QR_LOOKUPS")
    for (mode in c("balanced", "compact"))
      expect_fit_restored(rws_unserialize(rws_serialize(fit, mode)), fit)
  }
})

test_that("a frame with weights that the matrix gives stays behind it", {
  skip_if_not(own_blas() && replays_qr() && computes_glm())
  scope_envvars(compression_switches)
  d <- lookup_data()
  d$sampled <- runif(nrow(d), 0.5, 4)
  fit <- with_data(d, glm(y ~ price + carrier, gaussian, d, weights = sampled))
  expect_identical(compact_trials(fit)[["glm_weights"]], 1)
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_lookups(fit, mode)
    expect_identical(bytes$with, bytes$without)
  }

  # lm() has them ahead of the matrix by itself
  fit <- with_data(d, lm(y ~ price + carrier, d, weights = sampled))
  expect_identical(lookups(fit), c(balanced = 6, compact = 6))
})

test_that("a frame whose response follows from a glm() fit stays behind its matrix", {
  skip_if_not(own_blas() && replays_qr() && computes_glm())
  scope_envvars(compression_switches)
  fits <- with_data(lookup_data(), list(
    glm(y ~ price + carrier, gaussian, d, y = FALSE),
    # and so does a matrix with few different rows, which a dictionary has
    glm(events ~ carrier + size, poisson, d)
  ))
  for (fit in fits) {
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_lookups(fit, mode)
      expect_identical(bytes$with, bytes$without)
    }
  }
})

test_that("the frame stays behind the call, which can hold the data that it is rows of", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  d <- lookup_data()
  d$price[sample(nrow(d), 40L)] <- NA
  formula <- y ~ price + carrier + size
  environment(formula) <- globalenv()
  fit <- do.call(lm, list(formula, d))
  expect_identical(lookups(fit), c(balanced = 8, compact = 8))
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_lookups(fit, mode)
    expect_lt(length(bytes$with), length(bytes$without))
    expect_fit_restored(rws_unserialize(bytes$with), fit)

    # Ahead of the call, the frame would not be rows of anything. Where the
    # effects are not replayed, as in R before 4.0, it is also what they
    # are predicted from.
    if (getRversion() < "4.0.0")
      next
    first <- fit[c("model", setdiff(names(fit), "model"))]
    expect_lt(length(bytes$with), length(rws_serialize(first, mode)) - 8000)
  }
})

test_that("a matrix with nothing to look up leaves its fit as it was", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fits <- with_data(lookup_data(), list(
    # the response is not a predictor, whatever it is
    lm(y ~ price + visits, d),
    glm(late ~ price + visits, binomial, d),
    lm(y ~ price + carrier, d, model = FALSE),
    lm(y ~ price + carrier, d, qr = FALSE)
  ))
  for (fit in fits) {
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_lookups(fit, mode)
      expect_identical(bytes$with, bytes$without)
    }
  }
})

test_that("strings that a reader can translate are not looked up", {
  skip_if_not(own_blas() && replays_qr() && isTRUE(l10n_info()[["UTF-8"]]))
  scope_envvars(compression_switches)
  d <- lookup_data()
  marked <- "caf\u00e9"
  d$carrier[d$carrier == "AA"] <- marked
  fit <- with_data(d, lm(y ~ price + carrier, d))
  expect_identical(lookups(fit), c(balanced = 6, compact = 6))

  # a reader in Latin-1 makes one string of this one and the other
  native <- marked
  Encoding(native) <- "unknown"
  skip_if_not(Encoding(native) == "unknown")
  fit$model$carrier[fit$model$carrier == marked][1:100] <- native
  expect_identical(lookups(fit), c(balanced = 0, compact = 0))
  for (mode in c("balanced", "compact"))
    expect_fit_restored(rws_unserialize(rws_serialize(fit, mode)), fit)
})

test_that("a factor that other code changes is looked up as a reader has it or not at all", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  shared_fit <- function() {
    fit <- with_data(lookup_data(), lm(y ~ price + carrier, d))
    # one that nothing else has
    fit$model$carrier <- paste0(fit$model$carrier, "")
    fit
  }
  # one more than there are
  to <- "XX"

  # it goes out, changes, and the fit then refers to it
  for (mode in c("balanced", "compact")) {
    fit <- shared_fit()
    carrier <- fit$model$carrier
    before <- paste0(carrier, "")
    bytes <- rws_serialize(list(carrier, changing_when_written(carrier, to), fit), mode)
    expect_identical(carrier[100L], to)
    out <- rws_unserialize(bytes)
    expect_identical(out[[1L]], before)
    expect_true(same_object(out[[3L]]$model$carrier, out[[1L]]))
    expect_true(same_bits(out[[3L]]$qr, fit$qr))

    # as it was again by the time that the fit is reached
    fit <- shared_fit()
    carrier <- fit$model$carrier
    from <- carrier[100L]
    input <- list(carrier, changing_when_written(carrier, to), changing_when_written(carrier, from), fit)
    bytes <- rws_serialize(input, mode)
    expect_identical(carrier[100L], from)
    expect_identical(lookups(input)[[mode]], 6)
    expect_fit_restored(rws_unserialize(bytes)[[4L]], fit)

    # after it went out in the frame, and before the matrix
    fit <- shared_fit()
    fit$model <- c(as.list(fit$model), list(changing = changing_when_written(fit$model$carrier, to)))
    qr <- fit$qr
    before <- paste0(fit$model$carrier, "")
    out <- rws_unserialize(rws_serialize(fit, mode))
    expect_identical(fit$model$carrier[100L], to)
    expect_identical(out$model$carrier, before)
    expect_true(same_bits(out$qr, qr))
  }
})

test_that("a factor that code of a package changes in a load is not looked up", {
  skip_if_not(replays_qr())
  # the other two that ask what a load runs are off
  scope_envvars(compression_switches, RWS_FIT = 0, RWS_GLM = 0)
  fit <- with_data(lookup_data(), lm(y ~ price + carrier, d))
  carrier <- paste0(fit$model$carrier, "")
  carrier[100L] <- setdiff(carrier, carrier[1L])[[1L]]
  fit$model$carrier <- carrier
  state <- new.env(parent = emptyenv())
  state$value <- carrier
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(list(state, changing_state(state), fit), mode))[[3L]]
    expect_identical(out$model$carrier[100L], carrier[1L])
    expect_true(same_bits(out$qr, fit$qr))
  }
})

test_that("a class that is ALTREP is not looked at to find a factor", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), lm(y ~ price + size, d))

  # one that R has yet to make of numbers, as a package's can run code
  size <- fit$model$size
  classes <- as.character(5:6)
  methods::slot(size, "class", check = FALSE) <- classes
  # and not into the data frame, whose methods look at it
  fit$model <- replace(unclass(fit$model), "size", list(size))
  expect_true(is_altrep(attributes(fit$model$size)$class))
  expect_null(altrep_data2(classes))
  for (mode in c("balanced", "compact")) {
    # any wrapper, such as one of a package that another test has loaded, has
    # the writer read every class: see test-wrappers.R (#707)
    bytes <- rws_serialize(fit, mode, wrap = FALSE)
    expect_null(altrep_data2(classes))
    expect_false(has_feature(bytes, "qr_lookups"))
  }
})

test_that("the matrix in an attribute of the model frame has no frame to look up in", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), lm(y ~ price + carrier, d))
  attr(fit$model, "again") <- fit$qr
  expect_identical(lookups(fit), c(balanced = 0, compact = 0))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(fit, mode))
    expect_true(same_object(attr(out$model, "again"), out$qr))
    expect_fit_restored(out, fit)
  }
})

test_that("a matrix with fewer elements than its dimensions say is not looked at", {
  skip_if_not(replays_qr() && computes_glm())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), glm(events ~ price + carrier, poisson, d))
  # as a slot, which R does not hold against the length
  short <- asS4(c(1, 2))
  methods::slot(short, "dim", check = FALSE) <- dim(fit$qr$qr)
  fit$qr$qr <- short
  for (mode in c("balanced", "compact")) {
    bytes <- with_and_without_lookups(fit, mode)
    expect_identical(bytes$with, bytes$without)
    expect_identical(rws_unserialize(bytes$with)$qr, fit$qr)
  }
})

test_that("a matrix that is looked up whole stays within what a reader takes", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # every column has one value below the diagonal, whatever its length
  rows <- 2^19
  columns <- 8L
  qr <- matrix(0, rows, columns)
  diag(qr) <- -1
  fit <- list(model = list(NULL, logical(rows)), qr = list(qr = qr))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(fit, mode))
    expect_true(same_bits(out, fit))
  }
})

test_that("a fit that is gone through again inside itself has no frame there", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), lm(y ~ price + carrier, d))

  # The frame goes out, and then a list with an environment ahead of the
  # matrix. In that is a wrapper around the whole, which has the elements in
  # their own order, and a reader makes a list of its own for it.
  scope <- new.env(parent = emptyenv())
  x <- vector("list", 100L)
  names(x) <- c("qr", "model", rep("", 98L))
  x[[1L]] <- list(scope = scope, qr = fit$qr$qr)
  x[[2L]] <- fit$model
  view <- x
  attr(view, "note") <- "a"
  scope$view <- view

  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(x, mode))
    expect_true(same_bits(out$qr$qr, fit$qr$qr))
    expect_true(same_bits(out$model$carrier, fit$model$carrier))
    inner <- out$qr$scope$view
    expect_true(same_bits(inner$qr$qr, fit$qr$qr))
    expect_true(same_bits(inner$model$carrier, fit$model$carrier))
  }
})

test_that("a factor of as many levels as a byte numbers is looked up, and no larger one", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  for (levels in 256:257) {
    # a number for each level, which the intercept follows from as well
    rows <- 8L * levels
    code <- rep(seq_len(levels), length.out = rows)
    d <- data.frame(id = sprintf("id%03d", code), value = (code * 37) %% 1009 / 4, stringsAsFactors = FALSE)
    d$price <- (seq_len(rows) * 7919) %% 9001 / 100
    d$y <- round(d$price / 3 + d$value, 1)
    fit <- with_data(d, lm(y ~ value + price, d))
    fit$model$value <- d$id
    count <- if (levels == 256L) 2 else 0
    expect_identical(lookups(fit), c(balanced = count, compact = count))
    for (mode in c("balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(fit, mode))
      expect_true(same_bits(out$qr, fit$qr))
      expect_identical(out$model$value, d$id)
    }
  }
})

test_that("a factor behind as many others as are kept is not looked up in", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), lm(y ~ price + carrier, d))
  frame <- as.list(fit$model)
  for (others in 31:32) {
    unrelated <- lapply(seq_len(others), function(i) runif(length(frame$y)) < 0.5)
    names(unrelated) <- sprintf("x%d", seq_len(others))
    fit$model <- c(frame["y"], unrelated, frame["carrier"])

    # the intercept follows from the first of them
    count <- if (others == 31L) 6 else 1
    expect_identical(lookups(fit), c(balanced = count, compact = count))
    for (mode in c("balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(fit, mode))
      expect_true(same_bits(out$qr, fit$qr))
      expect_true(same_bits(out$model, fit$model))
    }
  }
})

test_that("a fit inside the model frame of another leaves it its factors", {
  skip_if_not(own_blas() && replays_qr())
  scope_envvars(compression_switches)
  inner <- with_data(lookup_data(5000L), lm(y ~ price + size + weekend, d))
  outer <- with_data(lookup_data(), lm(y ~ price + carrier + size, d))
  # it goes out with the attributes of the frame, after its columns
  attr(outer$model, "other") <- inner
  expect_identical(lookups(outer), c(balanced = 12, compact = 12))
  for (mode in c("balanced", "compact")) {
    out <- rws_unserialize(rws_serialize(outer, mode))
    expect_fit_restored(out, outer)
    expect_fit_restored(attr(out$model, "other"), inner)
  }
})

test_that("a list with a frame that is not the fit's own is written as any list is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- with_data(lookup_data(), lm(y ~ price + carrier, d))
  modes <- c("balanced", "compact")
  others <- list(
    short = replace(fit, "model", list(fit$model[1:5000, ])),
    vector = replace(fit, "model", list(fit$model$y)),
    none = replace(fit, "model", list(list())),
    # in a list of its own, which a reader is not in when it has the matrix
    apart = list(model = fit$model, inside = fit["qr"]),
    # a reference to a list that went out before
    referred = list(fit$qr, fit)
  )
  expect_identical(length(others$vector$model), nrow(fit$model))
  for (name in names(others)) {
    x <- others[[name]]
    expect_identical(lookups(x), c(balanced = 0, compact = 0))
    for (mode in modes) {
      out <- rws_unserialize(rws_serialize(x, mode))
      if (name == "apart") {
        expect_true(same_bits(out$inside$qr, fit$qr))
      } else if (name == "referred") {
        expect_true(same_bits(out[[1L]], fit$qr))
        expect_true(same_object(out[[2L]]$qr, out[[1L]]))
      } else {
        expect_true(same_bits(out$qr, fit$qr))
        if (name == "vector")
          expect_true(same_bits(out$model, x$model))
      }
    }
  }

  # a frame that comes first by itself is looked up in where it is
  first <- fit[c("model", setdiff(names(fit), "model"))]
  if (own_blas())
    expect_identical(lookups(first), c(balanced = 6, compact = 6))
  for (mode in modes)
    expect_fit_restored(rws_unserialize(rws_serialize(first, mode)), first)
})

# A stream of a list of a model frame, with one column of five elements, and
# of a list that has a replayed matrix of five rows and two columns, both of
# which are looked up in it. See qr_stream() in test-qr.R, whose matrix is
# the same. The last 'missing' bytes are left out.
lookup_stream <- function(codes = c(3L, 3L, 1L, 2L, 7L), kinds = c(2, 2), at = 0, sources = c(0, 0),
                          levels = c(4, 4), values = c(9, 1 + 2^-52, 2, 4, 9, 2^-53, 0.5, -1),
                          frame = c(as.raw(c(17, 1)), stored_codes(codes)), features = c("qr", "qr_lookups"),
                          result = lookup_result(), missing = 0L) {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), features)
  doubles <- function(x) writeBin(as.double(x), raw())
  marker <- as.raw(c(245, rep(255, 8), 1))
  looked_up <- kinds == 2
  data <- c(
    as.raw(c(17, 2)), frame,
    as.raw(c(17, 1, 13)), marker, varints(c(5, 2)), as.raw(c(0, kinds)),
    if (any(looked_up)) varints(at), varints(rbind(sources, levels)[, looked_up]),
    doubles(c(-1, 0.5, 7, -1)), doubles(1 + 2^-52), doubles(values),
    unlist(lapply(seq_along(kinds), function(k) as.raw(0))),
    .Call(rws:::r_rws_qr_hash, result), as.raw(31)
  )
  data <- data[seq_len(length(data) - missing)]
  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

stored_codes <- function(x) {
  tag <- if (is.integer(x)) 12 else 13
  c(as.raw(tag), varints(length(x)), writeBin(x, raw()))
}

# The matrix of the model matrix above, by the steps that round twice.
lookup_result <- function() {
  first <- c(1 + 2^-52, 2, 4)
  second <- c(2^-53, 0.5, -1)
  c(-1, 0.5, first, 7, -1, second + (1 + 2^-52) * first)
}

test_that("a reader looks the columns up as the stream says", {
  skip_if_not(qr_roundings()[[1L]])
  out <- rws_unserialize(lookup_stream())
  expect_true(same_bits(out, list(list(c(3L, 3L, 1L, 2L, 7L)), list(lookup_result()))))

  # other values of the same elements
  out <- rws_unserialize(lookup_stream(codes = c(NA, NA, 0L, -1L, 1L)))
  expect_true(same_bits(out[[2L]][[1L]], lookup_result()))

  # The second lookup starts after the five values of the first and takes four.
  frame <- c(as.raw(c(17, 2)), stored_codes(1:5), stored_codes(c(3L, 3L, 1L, 2L, 7L)))
  stream <- lookup_stream(
    frame = frame,
    sources = c(0, 1),
    levels = c(5, 4),
    values = c(9, 9, 1 + 2^-52, 2, 4, 9, 2^-53, 0.5, -1)
  )
  expect_true(same_bits(rws_unserialize(stream)[[2L]][[1L]], lookup_result()))
})

test_that("the model frame, its columns and their values are checked", {
  expect_error(rws_unserialize(lookup_stream(features = "qr")), "invalid QR matrix column")
  expect_error(rws_unserialize(lookup_stream(at = 1)), "invalid QR matrix model frame")
  expect_error(rws_unserialize(lookup_stream(at = 2)), "invalid QR matrix model frame")
  expect_error(rws_unserialize(lookup_stream(frame = stored_codes(1:5))), "invalid QR matrix model frame")
  expect_error(rws_unserialize(lookup_stream(sources = c(1, 0))), "invalid QR matrix lookup")
  expect_error(rws_unserialize(lookup_stream(codes = c(3L, 3L, 1L, 2L))), "invalid QR matrix lookup")
  expect_error(rws_unserialize(lookup_stream(codes = c(3, 3, 1, 2, 7))), "invalid QR matrix lookup")
  expect_error(rws_unserialize(lookup_stream(codes = c(3L, 3L, 1L, 2L, 2L))), "invalid QR matrix lookup")
  expect_error(rws_unserialize(lookup_stream(codes = 1:5)), "invalid QR matrix lookup")
  # the last is 4 in the bits that an int has
  for (levels in list(c(0, 4), c(257, 4), c(3, 4), c(4, 2^40 + 4)))
    expect_error(rws_unserialize(lookup_stream(levels = levels)), "invalid QR matrix lookup")

  # a stream that ends in the values, before them, or in what says where to
  # look
  for (missing in c(40L, 75L, 83L, 115L, 117L, 119L))
    expect_error(rws_unserialize(lookup_stream(missing = missing)), "unexpected end")

  # These come after a column that has to be computed. The stream ends before
  # the hash of the matrix, or before the corrections of a column.
  skip_if_not(qr_roundings()[[1L]])
  for (missing in c(9L, 11L))
    expect_error(rws_unserialize(lookup_stream(missing = missing)), "unexpected end")
  expect_error(rws_unserialize(lookup_stream(levels = c(4, 3))), "invalid QR matrix lookup")
  wrong <- c(9, 1 + 2^-52, 2, 4, 9, 2^-53, 0.5, -2)
  expect_error(rws_unserialize(lookup_stream(values = wrong)), "not restored as it was saved")
})

test_that("a list is read in the order that the stream gives", {
  # which to R before 4.0 everything has
  skip_if(getRversion() < "4.0.0")
  # nothing else has its items, which then have no ids, and its names come
  # after them
  x <- list(a = as.double("1.5"), b = as.integer("2"), c = as.double(c("3", "4")))
  plain <- rws_serialize(x, FALSE)
  items <- lapply(unname(x), stored_codes)
  start <- grepRaw(do.call(c, items), plain, fixed = TRUE)
  expect_identical(length(start), 1L)
  tag <- plain[start - 2L]
  after <- without_digest(plain)
  after <- after[(start + length(unlist(items))):length(after)]

  ordered_stream <- function(order, n = 3, tagged = tag, features = "qr_lookups") {
    header <- set_features(file_header(rws_serialize(1L, TRUE)), features)
    marker <- as.raw(c(236, rep(255, 8), 1))
    data <- c(tagged, marker, varints(n), as.raw(order), do.call(c, items[order + 1]), after)
    with_digest(c(header, varints(length(data)), as.raw(0), data))
  }
  for (order in list(c(0, 1, 2), c(2, 0, 1), c(1, 2, 0), c(2, 1, 0)))
    expect_identical(rws_unserialize(ordered_stream(order)), x)

  expect_error(rws_unserialize(ordered_stream(0:2, features = "column_order")), "unexpected list order")
  expect_error(rws_unserialize(ordered_stream(0:2, tagged = as.raw(17))), "unexpected list order")
  expect_error(rws_unserialize(ordered_stream(c(0, 0, 1))), "invalid list order")
  expect_error(rws_unserialize(ordered_stream(c(0, 2), n = 2)), "invalid list order")
  expect_error(rws_unserialize(ordered_stream(0:2, n = 0)), "invalid list order")
  expect_error(rws_unserialize(ordered_stream(0:2, n = 257)), "invalid list order")
})
