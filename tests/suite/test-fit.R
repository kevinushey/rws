source("fixtures/values.R", local = TRUE)

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

fit_marker <- as.raw(c(241, rep(255, 8), 1))

# How many vectors of effects and of residuals compact mode writes as
# replays in 'x'.
replays <- function(x) {
  as.integer(compact_trials(x)[c("fit_effects", "fit_residuals")])
}

# How many elements of those vectors the steps get wrong.
corrections <- function(x) compact_trials(x)[["fit_corrections"]]

# lm() takes the environment of its formula with the fit, and that of a
# test would be written with it.
global <- function(formula) {
  environment(formula) <- globalenv()
  formula
}

# What a mode makes of 'x' with and without the replay.
with_and_without_fit <- function(x, mode = "compact") {
  Sys.setenv(RWS_FIT = 0)
  without <- rws_serialize(x, mode)
  Sys.unsetenv("RWS_FIT")

  list(with = rws_serialize(x, mode), without = without)
}

# What a fit that this session computed comes to, whichever BLAS it has:
# both vectors replayed, in less than 'share' of the bytes that the fit
# took. It comes back as R's serialization has it either way.
expect_fit_replayed <- function(fit, share) {
  bytes <- with_and_without_fit(fit)
  expect_false(has_feature(bytes$without, "fit"))
  expect_model_alike(rws_unserialize(bytes$with), fit)
  expect_model_alike(rws_unserialize(bytes$without), fit)

  # R before 4.0 keeps the vectors of an lm() without weights as wrappers
  # of what it computed, and a wrapper is written as it is
  wrapped <- is_altrep(fit[["effects"]]) || is_altrep(fit[["fit"]][["effects"]])
  expect_identical(wrapped && getRversion() >= "4.0.0", FALSE)
  if (!replays_qr() || wrapped) {
    expect_lte(length(bytes$with), length(bytes$without))
    return(invisible(bytes))
  }

  expect_true(has_feature(bytes$with, "fit"))
  expect_identical(replays(fit), c(1L, 1L))
  expect_lt(length(bytes$with), share * length(bytes$without))
  invisible(bytes)
}

# The frame of the fits below: a factor, a count, a price and a response.
fit_frame <- function(n = 3000L) {
  set.seed(642)
  d <- data.frame(
    group = factor(sample.int(6L, n, replace = TRUE)),
    visits = sample.int(60L, n, replace = TRUE),
    price = round(runif(n, 1, 90), 2)
  )
  d$y <- round(10 + as.integer(d$group) + 0.1 * d$visits + rnorm(n), 4)
  d
}

# Whether sqrt() gives the nearest double, as the replay of a weighted fit
# needs it to: see fixture_sqrt().
exact_roots <- function() {
  x <- c(53898.25, fixture_keys() + 0.5)
  identical(sqrt(x), vapply(x, fixture_sqrt, 0))
}

test_that("balanced and compact modes replay the effects and residuals of a fit", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fits <- fixture_fit()
  for (name in names(fits)) {
    fit <- fits[[name]]
    for (mode in c("balanced", "compact")) {
      bytes <- with_and_without_fit(fit, mode)
      expect_true(has_feature(bytes$with, "fit"))
      expect_false(has_feature(bytes$without, "fit"))
      expect_lt(length(bytes$with), 0.5 * length(bytes$without))
      expect_identical(written_bytes(fit, mode), bytes$with)
      expect_true(same_bits(rws_unserialize(bytes$with), fit))
      expect_true(same_bits(rws_unserialize(bytes$without), fit))
    }

    expect_identical(replays(fit), c(1L, 1L))
    counts <- function() .Call(rws:::r_rws_diagnostics, fit)[c("fit_effects", "fit_residuals")]
    expect_identical(counts(), c(fit_effects = 1, fit_residuals = 1))
    Sys.setenv(RWS_FIT = 0)
    expect_identical(counts(), c(fit_effects = 0, fit_residuals = 0))
    Sys.unsetenv("RWS_FIT")

    for (mode in c("none", "fast")) {
      ordinary <- rws_serialize(fit, mode)
      expect_false(has_feature(ordinary, "fit"))
      Sys.setenv(RWS_FIT = 1)
      enabled <- rws_serialize(fit, mode)
      Sys.unsetenv("RWS_FIT")
      expect_false(has_feature(enabled, "fit"))
      expect_true(same_bits(rws_unserialize(enabled), fit))
    }
  }
})

test_that("the fits of lm() are replayed", {
  scope_envvars(compression_switches)
  d <- fit_frame()
  expect_fit_replayed(lm(global(y ~ group + visits + price), d), 0.6)
  # the vectors are found by name, whatever the class
  expect_fit_replayed(aov(global(y ~ group + visits), d), 0.6)
  expect_fit_replayed(lm(global(y ~ 1), d), 0.6)
  expect_fit_replayed(lm(global(log(y) ~ group + visits + price), d), 0.7)
  expect_fit_replayed(lm(global(y ~ group + visits + price), d, model = FALSE, y = TRUE), 0.5)
  expect_fit_replayed(lm(global(y ~ visits + price), d, offset = visits / 8), 0.7)

  # a response in integers
  d$count <- as.integer(round(d$y))
  expect_fit_replayed(lm(global(count ~ group + visits + price), d), 0.6)

  # a fit after the frame it was fitted to
  expect_fit_replayed(list(d = d, fit = lm(global(y ~ group + visits + price), d)), 0.6)
})

test_that("a weighted fit is replayed from its weights", {
  scope_envvars(compression_switches)
  skip_if_not(exact_roots())
  d <- fit_frame()
  d$w <- (as.integer(d$group) + 1) / 4
  expect_fit_replayed(lm(global(y ~ group + visits + price), d, weights = w), 0.6)
  expect_fit_replayed(lm(global(y ~ visits + price), d, weights = w, offset = visits / 8), 0.7)
})

test_that("the square roots of a fit's weights are those that IEEE 754 defines", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # weights whose roots the sqrt() of R for Windows gets wrong before R
  # 4.6, the first of them for one: see fixture_sqrt()
  weights <- fixture_keys(nrow(fixture_model_matrix())) + 0.5
  weights[1L] <- 53898.25
  fit <- fixture_fit(weights)$weighted
  expect_identical(replays(fit), c(1L, 1L))
  expect_true(same_bits(rws_unserialize(rws_serialize(fit, "compact")), fit))
})

test_that("a fit that left a column out is replayed from the columns it kept", {
  scope_envvars(compression_switches)
  d <- fit_frame()
  d$twin <- d$visits * 2
  fit <- lm(global(y ~ group + visits + twin + price), d)
  expect_identical(fit$rank, ncol(fit$qr$qr) - 1L)
  # lm.fit() names the columns of the pivoted matrix, which wraps it under
  # an R that has wrappers; it is read as the matrix it is
  bytes <- expect_fit_replayed(fit, 0.6)
  expect_false(is_altrep(rws_unserialize(bytes$with)$qr$qr))
})

test_that("vectors that are not those of the fit's own QR matrix are written as they are", {
  scope_envvars(compression_switches)
  check <- function(fit) {
    bytes <- with_and_without_fit(fit)
    expect_false(has_feature(bytes$with, "fit"))
    expect_identical(bytes$with, bytes$without)
    expect_model_alike(rws_unserialize(bytes$with), fit)
  }

  # the effects of a glm() are of its working response
  d <- fit_frame()
  d$count <- rpois(nrow(d), exp(0.02 * d$visits))
  check(glm(global(count ~ group + visits), poisson, d))

  # those of several responses are a matrix
  check(lm(global(cbind(y, price) ~ group + visits), d))

  # too few rows to be worth the trial
  check(lm(global(y ~ group + visits + price), d[1:1000, ]))

  # another response, or weights that the fit was not computed with
  fit <- lm(global(y ~ group + visits + price), d, model = FALSE, y = TRUE)
  check(replace(fit, "y", list(rev(fit$y))))
  check(c(fit, list(weights = rep(2, nrow(d)))))

  # a vector that a class wrapper writes
  wrapped <- fit
  class(wrapped$y) <- "rws_response"
  set_wrapper("rws_response", unclass, function(x) structure(x, class = "rws_response"))
  bytes <- rws_serialize(wrapped, "compact")
  set_wrapper("rws_response")
  expect_false(has_feature(bytes, "fit"))
})

test_that("a vector that takes less as it is than as a replay is written as it is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # A response of zeros has effects of zeros, which the steps give and
  # which take a few bytes. The elements are in the order for a replay,
  # so the trial found one.
  zero <- fit[names(fit) != "residuals"]
  zero$y <- integer(length(fit$y))
  zero$effects <- numeric(length(fit$y))
  bytes <- with_and_without_fit(zero)
  expect_true(has_feature(bytes$with, "column_order"))
  expect_false(has_feature(bytes$without, "column_order"))
  expect_false(has_feature(bytes$with, "fit"))
  expect_true(same_bits(rws_unserialize(bytes$with), zero))
})

test_that("one of the two vectors is replayed where the fit has no other, or another's", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # the steps are found from the effects, where the fit has them
  changed <- fit
  changed$effects <- rev(changed$effects)
  expect_identical(replays(changed), c(0L, 0L))
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))

  changed <- fit
  changed$residuals <- rev(changed$residuals)
  expect_identical(replays(changed), c(1L, 0L))
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))

  # without the other
  for (name in c("effects", "residuals")) {
    less <- fit[names(fit) != name]
    expect_identical(replays(less), if (name == "effects") c(0L, 1L) else c(1L, 0L))
    expect_true(same_bits(rws_unserialize(rws_serialize(less, "compact")), less))
  }
})

test_that("the elements of a fit come back in their places, wherever the vectors are among them", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain
  orders <- list(
    # what they follow from is ahead of them already
    c("qr", "y", "rank", "effects", "residuals", "df.residual"),
    # the response is between the two, so that one of them follows it in
    # neither order
    c("residuals", "rank", "y", "effects", "qr", "df.residual"),
    c("effects", "residuals", "qr", "y", "rank", "df.residual")
  )
  replayed <- list(c(1L, 1L), c(0L, 1L), c(1L, 1L))
  for (i in seq_along(orders)) {
    x <- fit[orders[[i]]]
    bytes <- rws_serialize(x, "compact")
    expect_identical(replays(x), replayed[[i]])
    expect_identical(has_feature(bytes, "column_order"), i > 1L)
    expect_true(same_bits(rws_unserialize(bytes), x))
  }

  # a fit in a fit, which is written between what the outer one's vectors
  # follow from and those vectors
  nested <- append(fit, list(inner = fixture_fit()$weighted), after = match("qr", names(fit)))
  expect_lt(match("inner", names(nested)), match("y", names(nested)))
  expect_identical(replays(nested), c(2L, 2L))
  expect_true(same_bits(rws_unserialize(rws_serialize(nested, "compact")), nested))

  # each of which keeps the rows that it corrects
  corrected <- fixture_fit_corrected()
  nested <- append(corrected$plain, list(inner = corrected$weighted), after = match("qr", names(corrected$plain)))
  expect_lt(match("inner", names(nested)), match("y", names(nested)))
  expect_identical(replays(nested), c(2L, 2L))
  expect_identical(corrections(nested), corrections(corrected$plain) + corrections(corrected$weighted))
  expect_true(same_bits(rws_unserialize(rws_serialize(nested, "compact")), nested))

  # the same fit twice
  twice <- list(fit, fit)
  expect_identical(replays(twice), c(1L, 1L))
  out <- rws_unserialize(rws_serialize(twice, "compact"))
  expect_true(same_bits(out, twice))
  expect_true(same_object(out[[1L]], out[[2L]]))
})

test_that("a fit that follows an object that a reader hands to other code is written as it is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain
  set_wrapper("rws_handed", unclass, function(x) structure(x, class = "rws_handed"))
  on.exit(set_wrapper("rws_handed"), add = TRUE)
  handed <- structure(list(1), class = "rws_handed")

  bytes <- rws_serialize(list(fit, handed), "compact")
  expect_true(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes), list(fit, handed)))

  bytes <- rws_serialize(list(handed, fit), "compact")
  expect_false(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes), list(handed, fit)))

  # from inside the fit, among what goes ahead of the vectors
  inside <- append(fit, list(handed = handed), after = match("qr", names(fit)))
  expect_lt(match("handed", names(inside)), match("y", names(inside)))
  bytes <- rws_serialize(inside, "compact")
  expect_false(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes), inside))

  # After the last element that the vectors follow from, it stays where it
  # is: the reader has the vectors when it hands the object over, as it
  # would without a replay.
  inside <- c(fit, list(handed = handed))
  bytes <- rws_serialize(inside, "compact")
  expect_true(has_feature(bytes, "fit"))
  expect_identical(replays(inside), c(1L, 1L))
  expect_true(same_bits(rws_unserialize(bytes), inside))
})

test_that("compiled code that keeps its source is no object that a reader hands to other code", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # R reads the code with the environment of its source file, which the
  # reader has made
  code <- eval(parse(text = "function(x) {\n  x + 1\n}", keep.source = TRUE), globalenv())
  code <- compiler::cmpfun(code)
  expect_true(is.environment(attr(attr(code, "srcref"), "srcfile")))

  input <- list(code, fit)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "fit"))
  expect_identical(replays(input), c(1L, 1L))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out[[2L]], fit))
  expect_identical(out[[1L]](1), 2)
})

test_that("a fit that follows what R reads through a package's ALTREP class is written as it is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # The class's Unserialize method is given the response that the reader
  # has made by then, and changes it: see test-packages.R. The effects and
  # the residuals do not follow from what it left.
  state <- new.env(parent = emptyenv())
  state$value <- fit$y
  changing <- changing_state(state)
  expect_changed_read <- function(input, at) {
    bytes <- rws_serialize(input, "compact")
    expect_false(has_feature(bytes, "fit"))
    out <- rws_unserialize(bytes)[[at]]
    expect_identical(out$y[100L], -1)
    expect_true(same_bits(out[names(out) != "y"], fit[names(fit) != "y"]))
  }
  expect_changed_read(list(state, changing, fit), 3L)

  # the same as the numbers that a string conversion has yet to format,
  # which R's serialization writes in place of the strings
  strings <- as.character(changing)
  expect_changed_read(list(state, strings, fit), 3L)
  state$value <- fit$y
  expect_changed_read(list(state, list(structure(1:3, strings = strings)), fit), 3L)

  # The same as an attribute of strings that R has yet to format, which
  # the writer writes itself, with a stand-in for it in what R is given.
  # An attribute of a package's class that reads nothing of the kind is no
  # reason to leave the fit as it is.
  noted <- as.character(seq_len(1000L) + 0.5)
  attr(noted, "note") <- changing_state(state)
  expect_true(is_altrep(noted))
  state$value <- fit$y
  expect_changed_read(list(state, noted, fit), 3L)

  noted <- as.character(seq_len(1000L) + 0.5)
  attr(noted, "note") <- changing_when_written(numeric(100L))
  expect_true(is_altrep(noted))
  input <- list(noted, fit)
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "fit"))
  expect_identical(lengths(rws_unserialize(bytes)), lengths(input))
  expect_true(same_bits(rws_unserialize(bytes)[[2L]], fit))

  # the same as a constant of compiled code, which R's serialization
  # writes as it does the vector
  code <- function() NULL
  body(code) <- bquote(length(.(changing)))
  environment(code) <- globalenv()
  code <- compiler::cmpfun(code)
  expect_identical(typeof(.Internal(bodyCode(code))), "bytecode")
  expect_changed_read(list(state, code, fit), 3L)

  # the same as the tag of a pairlist among the constants, which R's
  # serialization writes whatever it is
  state$value <- fit$y
  body(code) <- bquote(length(.(set_tag(cons(1, NULL), changing))))
  code <- compiler::cmpfun(code)
  expect_identical(typeof(.Internal(bodyCode(code))), "bytecode")
  expect_changed_read(list(state, code, fit), 3L)

  # The same in a list that the compiled code has as a constant. R's
  # serialization writes the vector, and what it found for it is written
  # next: the environment, in which another vector takes the first out of
  # the list as it is written. The code no longer leads to what a reader
  # is given.
  state <- new.env(parent = emptyenv())
  state$value <- fit$y
  constant <- list(changing_state(state))
  state$removing <- replacing_when_written(constant, 1L, NULL)
  body(code) <- bquote(length(.(constant)))
  code <- compiler::cmpfun(code)
  expect_identical(typeof(.Internal(bodyCode(code))), "bytecode")
  expect_changed_read(list(code, fit), 2L)
  expect_null(constant[[1L]])

  expect_false(fit$y[100L] == -1)
})

test_that("a vector that other code changes while the fit is written is written as it is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # one that changes nothing of the fit leaves the replays as they were
  input <- c(fit, list(changing = changing_when_written(numeric(100L))))
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "fit"))
  expect_identical(replays(input), c(1L, 1L))
  expect_true(same_bits(rws_unserialize(bytes)[names(fit)], fit))

  # R's serialization of the last element changes the response where it
  # is, after the response went out: a reader has it as it was
  response <- fit$y + 0
  input <- c(fit, list(changing = changing_when_written(fit$y)))
  bytes <- rws_serialize(input, "compact")
  expect_identical(fit$y[100L], -1)
  expect_true(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out[c("residuals", "effects", "qr")], fit[c("residuals", "effects", "qr")]))
  expect_true(same_bits(out$y, response))

  # after the trial and before the response goes out: a reader has what
  # the vectors do not follow from
  fit <- fixture_fit()$plain
  input <- c(fit[names(fit) != "y"], list(changing = changing_when_written(fit$y)), fit["y"])
  bytes <- rws_serialize(input, "compact")
  expect_identical(fit$y[100L], -1)
  expect_false(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes)[names(fit)], fit))

  # The same with one more element after the response that puts it back,
  # all of them ahead of the vectors: when those are written the response
  # is what the trial computed from once more, and a reader has what went
  # out in between.
  fit <- fixture_fit()$plain
  response <- fit$y + 0
  input <- c(
    list(changing = changing_when_written(fit$y)),
    fit["y"],
    list(restoring = changing_when_written(fit$y, response[100L])),
    fit[names(fit) != "y"]
  )
  expect_lt(match("restoring", names(input)), match("residuals", names(input)))
  bytes <- rws_serialize(input, "compact")
  expect_true(same_bits(fit$y, response))
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_identical(out$y, replace(response, 100L, -1))
  expect_true(same_bits(out[c("residuals", "effects", "qr")], fit[c("residuals", "effects", "qr")]))
})

test_that("a list of the fit that other code changes while the fit is written is no way to a vector", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain
  vectors <- c("residuals", "effects")
  at <- match("qr", names(fit$qr))
  matrix <- fit$qr$qr
  other <- matrix + 1

  # R's serialization of the first element puts another matrix in the list
  # of the QR matrix, after the trial and before that list goes out, and
  # that of a later one puts the matrix back. A reader has the other one
  # in its place.
  input <- c(
    list(replacing = replacing_when_written(fit$qr, at, other)),
    fit[c(vectors, "rank", "qr")],
    list(restoring = replacing_when_written(fit$qr, at, matrix)),
    fit["y"]
  )
  expect_identical(replays(input[!names(input) %in% c("replacing", "restoring")]), c(1L, 1L))
  bytes <- rws_serialize(input, "compact")
  expect_true(same_object(fit$qr$qr, matrix))
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out$qr$qr, other))
  expect_true(same_bits(out[c(vectors, "y")], fit[c(vectors, "y")]))

  # The same for the list of the fit itself, and its response, with all
  # of it ahead of the vectors. The response goes out as it is too, from
  # another element: what tells is what the fit wrote in its position.
  response <- fit$y
  state <- new.env(parent = emptyenv())
  input <- c(
    list(replacing = replacing_when_written(state, 3L, response + 1)),
    list(alias = response),
    fit["y"],
    list(restoring = replacing_when_written(state, 3L, response)),
    fit[names(fit) != "y"]
  )
  expect_identical(names(input)[3L], "y")
  expect_lt(match("restoring", names(input)), match("residuals", names(input)))
  state$value <- input
  bytes <- rws_serialize(input, "compact")
  expect_true(same_object(input$y, response))
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out$alias, response))
  expect_true(same_bits(out$y, response + 1))
  expect_true(same_bits(out[c(vectors, "qr")], fit[c(vectors, "qr")]))

  # another element in the place of a vector to replay, which is no
  # vector of doubles
  rest <- names(fit) != "effects"
  state <- new.env(parent = emptyenv())
  input <- c(list(replacing = replacing_when_written(state, 1L + match("effects", names(fit)), raw(8))), fit)
  state$value <- input
  bytes <- rws_serialize(input, "compact")
  expect_identical(input$effects, raw(8))
  out <- rws_unserialize(bytes)
  expect_identical(out$effects, raw(8))
  expect_true(same_bits(out[names(fit)[rest]], fit[rest]))
})

test_that("either vector that other code changes after the trial is written as it is, whichever goes out first", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  for (changed in c("effects", "residuals")) {
    for (order in list(c("residuals", "effects"), c("effects", "residuals"))) {
      fit <- fixture_fit()$plain
      fit <- fit[c(order, setdiff(names(fit), order))]
      expect_identical(replays(fit), c(1L, 1L))

      # The other of the two is still what a reader computes. The element
      # that changes one is among those that go ahead of the two.
      input <- append(fit, list(changing = changing_when_written(fit[[changed]])), after = match("qr", names(fit)))
      expect_lt(match("changing", names(input)), match("y", names(input)))
      bytes <- rws_serialize(input, "compact")
      expect_identical(fit[[changed]][100L], -1)
      expect_true(has_feature(bytes, "fit"))
      expect_true(same_bits(rws_unserialize(bytes)[names(fit)], fit))
    }
  }
})

test_that("a vector of the fit that is also in an earlier place goes out there, and is referred to", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # the earlier place comes before what the vector is replayed from
  for (name in c("effects", "residuals")) {
    input <- c(list(alias = fit[[name]]), fit)
    bytes <- rws_serialize(input, "compact")
    expect_true(has_feature(bytes, "fit"))
    out <- rws_unserialize(bytes)
    expect_true(same_bits(out, input))
    expect_true(same_object(out$alias, out[[name]]))
  }

  # Both went out before the fit: nothing is left to replay, and the
  # elements keep their order.
  input <- list(fit$effects, fit$residuals, fit)
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "fit"))
  expect_false(has_feature(bytes, "column_order"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, input))
  expect_true(same_object(out[[1L]], out[[3L]]$effects))
  expect_true(same_object(out[[2L]], out[[3L]]$residuals))
})

test_that("a response whose data went out with a wrapper around it is not replayed from", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # R makes the copy a wrapper around the response. It is written first,
  # with the data, and the response is read as a wrapper around that.
  copy <- fit$y
  attr(copy, "note") <- "a copy"
  skip_if_not(is_altrep(copy))
  input <- c(list(copy = copy), fit)
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out, input))

  # after the response, the copy is the wrapper
  input <- c(fit, list(copy = copy))
  expect_identical(replays(input), c(1L, 1L))
  expect_true(same_bits(rws_unserialize(rws_serialize(input, "compact")), input))

  # The other way around, the response is the wrapper: it is replayed from
  # while its data are still to go out by themselves. Each case has its own
  # wrapper, as comparing one can make R copy the data for it.
  data <- fit$y
  fit$y <- .Internal(wrap_meta(data, NA_integer_, 0L))
  expect_true(same_object(altrep_data1(fit$y), data))
  input <- list(fit, data)
  expect_identical(replays(input), c(1L, 1L))
  bytes <- rws_serialize(input, "compact")
  expect_true(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes), input))

  fit$y <- .Internal(wrap_meta(data, NA_integer_, 0L))
  expect_true(same_object(altrep_data1(fit$y), data))
  input <- list(data, fit)
  expect_identical(replays(input), c(0L, 0L))
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes), input))
})

test_that("a fit inside the list of its QR matrix, which is still being written, is written as it is", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain

  # The list leads to the fit before it leads to the matrix, so a reader
  # of the fit has the list without it.
  scope <- new.env(parent = emptyenv())
  qr <- c(list(scope = scope), fit$qr)
  fit$qr <- qr
  scope$fit <- fit
  bytes <- rws_serialize(qr, "compact")
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_object(out$scope$fit$qr, out))
  vectors <- c("residuals", "effects", "y")
  expect_true(same_bits(out$scope$fit[vectors], fit[vectors]))
  expect_true(same_bits(out[names(out) != "scope"], qr[names(qr) != "scope"]))

  # The same for the model frame of a fit that keeps its response there,
  # whichever of its elements have gone out.
  fit <- fixture_fit()$plain
  scope <- new.env(parent = emptyenv())
  model <- list(y = fit$y, scope = scope)
  fit <- c(fit[names(fit) != "y"], list(model = model))
  scope$fit <- fit
  expect_identical(replays(fit), c(1L, 1L))
  bytes <- rws_serialize(model, "compact")
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_object(out$scope$fit$model, out))
  expect_true(same_bits(out$scope$fit[vectors[1:2]], fit[vectors[1:2]]))
  expect_true(same_bits(out$y, model$y))
})

test_that("a response that went out before the fit is one that it is replayed from while it is the same", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain
  response <- fit$y
  vectors <- c("residuals", "effects")

  input <- list(response, fit)
  expect_identical(replays(input), c(1L, 1L))
  out <- rws_unserialize(rws_serialize(input, "compact"))
  expect_true(same_bits(out, input))
  expect_true(same_object(out[[1L]], out[[2L]]$y))

  # R code that ran in between and left it alone
  input <- list(response, changing_when_written(numeric(100L)), fit)
  expect_identical(replays(input), c(1L, 1L))
  expect_true(same_bits(rws_unserialize(rws_serialize(input, "compact"))[[3L]], fit))

  # no matrix is kept for a fit that comes later
  input <- list(fit$qr$qr, fit)
  expect_identical(replays(input), c(0L, 0L))
  out <- rws_unserialize(rws_serialize(input, "compact"))
  expect_true(same_bits(out, input))
  expect_true(same_object(out[[1L]], out[[2L]]$qr$qr))

  # nor with every other search off, which is what looks for a matrix
  set_compression_switches("0")
  Sys.unsetenv("RWS_FIT")
  expect_true(has_feature(rws_serialize(fit, "compact"), "fit"))
  bytes <- rws_serialize(input, "compact")
  expect_false(has_feature(bytes, "fit"))
  expect_true(same_bits(rws_unserialize(bytes), input))
  Sys.unsetenv(compression_switches)

  # R's serialization of the second element changes the response after it
  # went out, to the one that the vectors of this fit follow from. A
  # reader has the response as it went out, which they do not follow from.
  before <- response + 0
  after <- replace(before, 100L, -1)
  steps <- seq_len(fit$rank)
  other <- fit
  other$effects <- fixture_reflect(after, fit$qr, steps)
  other$residuals <- fixture_reflect(replace(other$effects, steps, 0), fit$qr, rev(steps))
  expect_identical(replays(list(response, other)), c(0L, 0L))

  input <- list(response, changing_when_written(response), other)
  bytes <- rws_serialize(input, "compact")
  expect_identical(response[100L], -1)
  expect_identical(replays(list(response, other)), c(1L, 1L))
  expect_false(has_feature(bytes, "fit"))
  out <- rws_unserialize(bytes)
  expect_true(same_bits(out[[1L]], before))
  expect_true(same_object(out[[1L]], out[[3L]]$y))
  expect_true(same_bits(out[[3L]][vectors], other[vectors]))
})

test_that("a processor without FMA instructions reads a fit whose steps were fused", {
  skip_if_not(replays_qr() && own_blas())
  scope_envvars(compression_switches)
  fit <- fixture_fit_native()
  bytes <- rws_serialize(fit, "compact")
  expect_identical(replays(fit), c(1L, 1L))

  for (machine in c("without_fma", "rounds_twice")) {
    scope_fused_steps(machine)
    expect_true(same_bits(rws_unserialize(bytes), fit))
    expect_identical(replays(fit), c(1L, 1L))
  }

  # Where no steps round once, a fit whose steps were fused is refused, and
  # a writer leaves its vectors as they are. R's own BLAS fuses them on
  # arm64.
  scope_fused_steps("never_once")
  read <- tryCatch(rws_unserialize(bytes), error = conditionMessage)
  if (is.character(read)) {
    expect_match(read, "numbers in a form that cannot be read exactly")
    expect_identical(replays(fit), c(0L, 0L))
  } else {
    expect_true(same_bits(read, fit))
  }
  expect_true(same_bits(rws_unserialize(rws_serialize(fit, "compact")), fit))
})

# The fit 'fit' as a BLAS that sums a dot product as 'dot' does computes it.
summed_as <- function(fit, dot) {
  steps <- seq_len(fit$rank)
  roots <- if (is.null(fit$weights)) 1 else fixture_sqrt(fit$weights)
  y <- if (is.null(fit$y)) fit$model[[1L]] else fit$y
  start <- (if (is.null(fit$offset)) y else y - fit$offset) * roots
  fit$effects <- fixture_reflect(start, fit$qr, steps, dot)
  fit$residuals <- fixture_reflect(replace(fit$effects, steps, 0), fit$qr, rev(steps), dot) / roots
  fit
}

# A fit of 'n' numbers to their mean, as a BLAS that sums in lanes does it.
mean_fit <- function(n, y = (fixture_keys(n) %% 4093) / 16) {
  qr <- c(fixture_householder(matrix(1, n, 1L), aux = TRUE), rank = 1L)
  summed_as(list(residuals = NULL, effects = NULL, rank = 1L, qr = qr, y = y), fixture_dot_lanes)
}

test_that("a fit is replayed whatever order its BLAS summed in", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # The scalars of both loops are found from what the steps left. No BLAS
  # sums as the last of these does, whose scalars are off by more than any
  # order of the sum makes them.
  orders <- list(
    lanes = fixture_dot_lanes,
    backwards = function(x, y) fixture_dot(rev(x), rev(y)),
    halves = function(x, y) {
      half <- seq_len(length(x) %/% 2L)
      fixture_dot(x[half], y[half]) + fixture_dot(x[-half], y[-half])
    },
    off = function(x, y) fixture_dot(x, y) * (1 + 2^-44)
  )
  fits <- fixture_fit()
  for (dot in orders) {
    for (fit in fits) {
      other <- summed_as(fit, dot)
      expect_false(same_bits(other$effects, fit$effects))
      expect_false(same_bits(other$residuals, fit$residuals))

      bytes <- with_and_without_fit(other)
      expect_true(has_feature(bytes$with, "fit"))
      expect_identical(replays(other), c(1L, 1L))
      expect_lt(length(bytes$with), length(bytes$without) - 11 * length(fit$effects))
      expect_true(same_bits(rws_unserialize(bytes$with), other))
    }
  }
})

test_that("a fit that is all but exact is replayed whatever order its BLAS summed in", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # The last scalars are of what the steps before them rounded off, so the
  # search has to start from scalars that are near the right ones.
  fit <- fixture_fit()$plain
  fit$y <- as.vector(fixture_model_matrix()[, 1:5] %*% c(0.1, 0, 0, 0.3, 0))
  backwards <- function(x, y) fixture_dot(rev(x), rev(y))
  for (dot in list(fixture_dot_lanes, backwards)) {
    other <- summed_as(fit, dot)
    expect_lt(max(abs(other$residuals)), 1e-12)
    expect_identical(replays(other), c(1L, 1L))
    expect_true(same_bits(rws_unserialize(rws_serialize(other, "compact")), other))
  }
})

test_that("replayed vectors count towards the next look for an interrupt", {
  skip_if_not(replays_qr() && exact_roots())
  scope_envvars(compression_switches)
  n <- 20000L
  d <- fit_frame(n)
  # without weights, R before 4.0 leaves the vectors in wrappers
  d$times <- d$visits / 4
  fit <- lm(global(y ~ visits + price), d, weights = times)
  without <- fit
  without$effects <- without$residuals <- NULL

  for (mode in c("balanced", "compact")) {
    replayed <- .Call(rws:::r_rws_replayed, fit, mode, 0)
    expect_true(has_feature(replayed[[1L]], "fit"))
    counted <- replayed[[3L]] - .Call(rws:::r_rws_replayed, without, mode, 0)[[3L]]
    expect_gt(counted, 2 * 8 * n)
  }
})

test_that("the trial of a fit gives way to an interrupt", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  # As for a QR matrix, whose test says why the write is tried again. The
  # first of these has its scalars from the dot products, and the other
  # from the search.
  fit <- fixture_fit()$plain
  taken <- 0
  resume <- function(condition) {
    taken <<- taken + 1
    invokeRestart("resume")
  }

  for (x in list(fit, summed_as(fit, fixture_dot_lanes))) {
    # without the QR matrix's own trial, which would take the interrupt
    Sys.setenv(RWS_QR = 0)
    bytes <- with_and_without_fit(x)
    expect_true(has_feature(bytes$with, "fit"))
    for (attempt in 1:5) {
      taken <- 0
      result <- withCallingHandlers(
        .Call(rws:::r_rws_serialize_interrupted, x, "compact", FALSE),
        interrupt = resume
      )
      early <- taken == 1 && !result[[2L]] && identical(result[[1L]], bytes$with)
      if (!early)
        break
    }
    expect_identical(taken, 1)
    expect_false(result[[2L]])
    expect_false(has_feature(result[[1L]], "fit"))
    expect_true(same_bits(rws_unserialize(result[[1L]]), x))

    taken <- 0
    result <- withCallingHandlers(
      .Call(rws:::r_rws_serialize_interrupted, x, "compact", TRUE),
      interrupt = resume
    )
    expect_identical(taken, 0)
    expect_true(result[[2L]])
    expect_true(identical(result[[1L]], bytes$with))
  }
})

test_that("a fit is replayed where the squares of its response are too small for a double", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fit <- fixture_fit()$plain
  for (scale in c(1e-160, 1e-170, 1e-305)) {
    small <- fit
    small$y <- fit$y * scale
    small <- summed_as(small, fixture_dot)
    expect_identical(replays(small), c(1L, 1L))
    expect_true(same_bits(rws_unserialize(rws_serialize(small, "compact")), small))
  }

  # the first scalar is less than what its row can show
  y <- replace(numeric(1024L), 1:3, 2^-600 * c(1, -33, 2^-51))
  qr <- c(fixture_householder(matrix(1, 1024L, 1L), aux = TRUE), rank = 1L)
  small <- summed_as(list(residuals = NULL, effects = NULL, rank = 1L, qr = qr, y = y), fixture_dot)
  expect_identical(small$effects[1L], y[1L])
  expect_false(same_bits(small$effects, y))
  expect_identical(.Call(rws:::r_rws_compact_trials, small)[["fit_effects"]], 1)
  expect_true(same_bits(rws_unserialize(rws_serialize(small, "compact")), small))
})

test_that("rows that the steps get wrong are corrected, unless they are too many", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  fits <- fixture_fit()
  expect_identical(corrections(fits), 0)
  expect_false(has_feature(rws_serialize(fits, "compact"), "fit_corrections"))

  # The first row below those that the scalars are found from, one further
  # down, and the last two, in one of the vectors or in both.
  n <- length(fits$plain$effects)
  rows <- c(fits$plain$rank + 1L, 700L, n - 1L, n)
  off <- function(x, rows) replace(x, rows, x[rows] * (1 + 2^-52))
  for (fit in fits) {
    for (names in list("effects", "residuals", c("effects", "residuals"))) {
      changed <- fit
      changed[names] <- lapply(changed[names], off, rows)
      bytes <- with_and_without_fit(changed)
      expect_true(has_feature(bytes$with, "fit_corrections"))
      expect_identical(replays(changed), c(1L, 1L))
      expect_identical(corrections(changed), 4 * length(names))
      expect_lt(length(bytes$with), length(bytes$without) - 11 * n)
      expect_true(same_bits(rws_unserialize(bytes$with), changed))
    }
  }

  # other numbers altogether, those that a double can be and an lm() has not
  changed <- fits$plain
  changed$effects[c(6L, 90L, 1000L)] <- c(NA, -Inf, fixture_negative_zero)
  changed$residuals[c(6L, 90L, 1000L)] <- c(NaN, 1e300, 0)
  expect_identical(replays(changed), c(1L, 1L))
  expect_identical(corrections(changed), 6)
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))

  # one row in eight is as many as are corrected
  limit <- n %/% 8L
  changed <- fits$plain
  changed$residuals <- off(changed$residuals, n - seq_len(limit) + 1L)
  expect_identical(replays(changed), c(1L, 1L))
  expect_identical(corrections(changed), as.double(limit))
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))
  changed$residuals <- off(fits$plain$residuals, n - seq_len(limit + 1L) + 1L)
  expect_identical(replays(changed), c(1L, 0L))
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))

  # whatever numbers they are: each of these counts for as much as a row
  # can, and together they are no sign of another vector
  n <- 16384L
  changed <- mean_fit(n)
  rows <- n - seq_len(n %/% 8L) + 1L
  changed$residuals[rows] <- 1e10 + sqrt(rows)
  expect_identical(replays(changed), c(1L, 1L))
  expect_identical(corrections(changed), as.double(length(rows)))
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))
})

test_that("a vector is written as it is where its corrections take more than its blocks", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # The residuals of a mean follow from the response, a difference that the
  # blocks can predict: they take more than two scalars, and less than the
  # corrections of one row in nine.
  fit <- mean_fit(1100L, sqrt(fixture_keys(1100L) %% 65521 + 0.5))
  expect_identical(replays(fit), c(1L, 1L))
  changed <- fit
  rows <- 1100L - seq_len(122L) + 1L
  changed$residuals[rows] <- fit$residuals[rows] * (1 + 2^-52)
  bytes <- rws_serialize(changed, "compact")
  expect_identical(replays(changed), c(1L, 0L))
  expect_false(has_feature(bytes, "fit_corrections"))
  expect_true(same_bits(rws_unserialize(bytes), changed))

  # as many rows of a vector that the blocks do not predict are corrected
  changed$residuals[rows] <- 1e10 + sqrt(rows)
  expect_identical(replays(changed), c(1L, 1L))
  expect_identical(corrections(changed), 122)
})

test_that("rows that the search for the scalars did not look at are corrected", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # The search looks at 30,000 rows, spread evenly: at 6 or so of any 20
  # neighbours here.
  n <- 100000L
  fit <- mean_fit(n)
  expect_identical(replays(fit), c(1L, 1L))
  expect_identical(corrections(fit), 0)

  off <- function(x, rows) replace(x, rows, x[rows] * (1 + 2^-52))
  changed <- fit
  changed$effects <- off(fit$effects, 50001:50020)
  changed$residuals <- off(fit$residuals, 70001:70020)
  expect_identical(replays(changed), c(1L, 1L))
  expect_identical(corrections(changed), 40)
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))

  changed$residuals <- off(fit$residuals, n - seq_len(n %/% 8L + 1L) + 1L)
  expect_identical(replays(changed), c(1L, 0L))
  expect_true(same_bits(rws_unserialize(rws_serialize(changed, "compact")), changed))
})

test_that("a fit is replayed where its BLAS fuses the steps of some rows only", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # The kernels of OpenBLAS for processors with AVX2 and AVX-512 fuse the
  # steps of 16 rows at a time, and round those of the rows left over twice.
  fused <- function(x, y, z) .Call(rws:::r_rws_qr_fma, x, y, z)
  reflect <- function(x, qr, steps) {
    n <- length(x)
    for (j in steps) {
      rows <- j:n
      v <- qr$qr[rows, j]
      v[1L] <- qr$qraux[j]
      t <- -fixture_dot_lanes(v, x[rows]) / qr$qraux[j]
      most <- seq_len(length(rows) %/% 16L * 16L)
      sums <- x[rows] + t * v
      sums[most] <- fused(rep(t, length(most)), v[most], x[rows][most])
      x[rows] <- sums
    }
    x
  }

  fit <- fixture_fit()$plain
  n <- length(fit$y)
  steps <- seq_len(fit$rank)
  fit$effects <- reflect(fit$y, fit$qr, steps)
  fit$residuals <- reflect(replace(fit$effects, steps, 0), fit$qr, rev(steps))
  bytes <- with_and_without_fit(fit)
  expect_identical(replays(fit), c(1L, 1L))
  expect_true(corrections(fit) > 0 && corrections(fit) <= 2 * 16)
  expect_lt(length(bytes$with), length(bytes$without) - 11 * n)
  expect_true(same_bits(rws_unserialize(bytes$with), fit))

  # residuals that are no more than what the steps rounded off, of which a
  # row that is rounded otherwise is another number altogether
  exact <- fit
  exact$y <- as.vector(fixture_model_matrix()[, 1:5] %*% c(3, 1, 4, 1.5, 9.2))
  exact$effects <- reflect(exact$y, fit$qr, steps)
  exact$residuals <- reflect(replace(exact$effects, steps, 0), fit$qr, rev(steps))
  expect_lt(max(abs(exact$residuals)), 1e-9)
  expect_identical(replays(exact), c(1L, 1L))
  expect_true(same_bits(rws_unserialize(rws_serialize(exact, "compact")), exact))
})

test_that("the way that a fit's steps round is found where the two are hard to tell apart", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)

  # The mean of numbers around zero: the first row allows its scalar many
  # doubles, and either way of rounding a step gets most rows right.
  x <- matrix(1, 1500L, 1L)
  qr <- c(fixture_householder(x, aux = TRUE), rank = 1L)
  wrong <- 0
  for (i in 1:40) {
    y <- (fixture_keys(1500L) * i) %% 4093 / 256 - 8
    fit <- summed_as(list(residuals = NULL, effects = NULL, rank = 1L, qr = qr, y = y), fixture_dot_lanes)
    expect_identical(replays(fit), c(1L, 1L))
    wrong <- wrong + corrections(fit)
    expect_true(same_bits(rws_unserialize(rws_serialize(fit, "compact")), fit))
  }
  expect_identical(wrong, 0)
})

# A stream of a list of the QR matrix of a fit of two rows and one column,
# what dqrdc2 kept beside it, a response and a replayed vector, in one block
# that is stored as it is. The hash at its end is that of 'result'. Where
# there are 'corrections', they are the bytes between that and the scalars.
fit_stream <- function(result = numeric(), flags = 0, steps = 1, places = list(0, 1, 2), scalars = 1 + 2^-52,
                       length = 2, tag = 13, feature = TRUE, response = c(2^-53, 0.5), extra = raw(),
                       items = 4 + (length(extra) > 0), list_tag = 17, corrections = raw(), corrected = FALSE) {
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "fit", value = feature)
  header <- set_features(header, "fit_corrections", value = corrected)
  doubles <- function(x) writeBin(as.double(x), raw())
  vector <- function(x) {
    if (is.integer(x))
      c(as.raw(12), varints(length(x)), writeBin(x, raw()))
    else
      c(as.raw(13), varints(length(x)), doubles(x))
  }
  place <- function(at) c(as.raw(length(at)), varints(at))
  data <- c(
    as.raw(list_tag), varints(items),
    vector(c(-1, 2)), vector(1 + 2^-52), vector(response), extra,
    as.raw(tag), fit_marker, varints(length), as.raw(flags), varints(steps),
    unlist(lapply(places, place)), doubles(scalars), corrections,
    .Call(rws:::r_rws_qr_hash, as.double(result)), as.raw(31)
  )

  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

# Reads the stream of these arguments, whose last element is 'result'.
expect_fit_read <- function(result, ...) {
  out <- rws_unserialize(fit_stream(result, ...))
  expect_true(same_bits(out[[length(out)]], result))
}

test_that("a reader runs the steps of a fit as the stream says they were rounded", {
  skip_if_not(replays_qr())
  e <- 2^-52

  # the product of the first row is rounded before it is added, or is not
  expect_fit_read(c(1 + 2 * e, 2.5 + 2 * e))
  expect_fit_read(c(1 + 3 * e, 2.5 + 2 * e), flags = 1)

  # a step whose scalar is zero is not taken, as daxpy() takes none: the
  # sum of a negative zero and the zero of the step would be positive
  zero <- c(fixture_negative_zero, 0.5)
  expect_fit_read(zero, scalars = 0, response = zero)
  expect_fit_read(zero, flags = 1, scalars = 0, response = zero)

  # the residuals: the first row is cleared, and the step is taken again
  expect_fit_read(c(-2 * (1 + e), 2.5 + 2 * e - 4), flags = 2, scalars = c(1 + e, -2))

  # a response in integers, an offset, and weights
  expect_fit_read(c(3 + (1 + e) * (1 + e), 4 + (1 + e) * 2), response = 3:4)
  doubles <- function(x) writeBin(as.double(x), raw())
  real <- function(x) c(as.raw(13), varints(length(x)), doubles(x))
  expect_fit_read(c(1 + 2 * e, 2.5 + 2 * e), flags = 8, places = list(0, 1, 2, 3), response = c(e, 1),
                  extra = real(c(e / 2, 0.5)))
  # the rows start as (2, 2.5), and those of the residuals end divided by
  # the roots of the weights
  expect_fit_read(c(2 + 2 * (1 + e), 2.5 + 2 * 2), flags = 4, places = list(0, 1, 2, 3), response = c(1, 5),
                  scalars = 2, extra = real(c(4, 0.25)))
  expect_fit_read(c(-2 * (1 + e) / 2, (6.5 - 2 * 2) / 0.5), flags = 6, places = list(0, 1, 2, 3), response = c(1, 5),
                  scalars = c(2, -2), extra = real(c(4, 0.25)))

  # an element of a list in the list
  inner <- c(as.raw(17), varints(2), real(7), real(c(e / 2, 0.5)))
  expect_fit_read(c(1 + 2 * e, 2.5 + 2 * e), places = list(0, 1, c(3, 1)), extra = inner)

  # corrections of either row, and of both, take the place of what the steps
  # leave, and the residuals do not start from those of the effects
  corrected <- function(result, corrections, ...) {
    expect_fit_read(result, corrections = corrections, corrected = TRUE, ...)
  }
  corrected(c(7, 2.5 + 2 * e), c(as.raw(c(1, 0)), doubles(7)), flags = 16)
  corrected(c(1 + 2 * e, NA), c(as.raw(c(1, 1)), doubles(NA_real_)), flags = 16)
  corrected(c(7, 8), c(as.raw(c(2, 0)), doubles(7), as.raw(1), doubles(8)), flags = 16)
  corrected(c(-2 * (1 + e), 8), c(as.raw(c(1, 1)), doubles(8)), flags = 18, scalars = c(1 + e, -2))
})

test_that("a fit vector whose steps were fused is refused where no steps round once", {
  skip_if_not(replays_qr())
  e <- 2^-52
  separate <- c(1 + 2 * e, 2.5 + 2 * e)
  fused <- c(1 + 3 * e, 2.5 + 2 * e)
  expect_fit_read(fused, flags = 1)
  scope_fused_steps("rounds_twice")
  expect_fit_read(fused, flags = 1)

  # no QR matrix is replayed in these streams, which would be refused first
  scope_fused_steps("never_once")
  expect_error(rws_unserialize(fit_stream(fused, flags = 1)), "numbers in a form that cannot be read exactly")
  expect_fit_read(separate)
})

test_that("a fit vector is read where subnormals are flushed to zero", {
  skip_if_not(replays_qr())
  e <- 2^-52
  # as above, nothing before the vector has the reader leave that mode
  scope_flushed_subnormals()
  expect_fit_read(c(1 + 3 * e, 2.5 + 2 * e), flags = 1)
  expect_true(flushes_subnormals())
  expect_fit_read(c(1 + 2 * e, 2.5 + 2 * e))
  expect_true(flushes_subnormals())
})

test_that("a fit vector that the stream does not say how to replay is refused", {
  skip_if_not(replays_qr())
  e <- 2^-52
  result <- c(1 + 2 * e, 2.5 + 2 * e)
  refused <- function(message, ...) {
    expect_error(rws_unserialize(fit_stream(result, ...)), message)
  }

  refused("invalid fit vector", feature = FALSE)
  refused("invalid fit vector", tag = 12)
  refused("invalid fit vector", length = 0)
  refused("invalid fit vector", length = 1)
  refused("invalid fit flags", flags = 16)
  refused("invalid fit steps", steps = 0)
  refused("invalid fit steps", steps = 2)
  refused("invalid fit steps", steps = 257, length = 300)
  refused("not restored as it was saved", scalars = 2)
  refused("invalid fit element", length = 3)

  # an element that is not there, is not read yet, or is not numbers
  refused("invalid fit element", places = list(0, 1, 4))
  refused("invalid fit element", places = list(0, 1, 3))
  refused("invalid fit element", places = list(0, 1, c(2, 0)))
  refused("invalid fit element", places = list(0, 1, integer()))
  refused("invalid fit element", places = list(0, 1, c(0, 0, 0, 0, 0)))
  refused("invalid fit element", places = list(1, 1, 2))
  refused("invalid fit element", response = 1:3)
  # other numbers than those the vector was computed from
  refused("not restored as it was saved", places = list(2, 1, 0))
  doubles <- function(x) writeBin(as.double(x), raw())
  real <- function(x) c(as.raw(13), varints(length(x)), doubles(x))
  refused("invalid fit element", flags = 4, places = list(0, 1, 2, 3), extra = real(1))
  refused("invalid fit element", flags = 8, places = list(0, 1, 2, 3), extra = c(as.raw(12), varints(2), raw(8)))

  # corrections that the header does not announce, or none, or more than
  # there are rows, and a row past the end, or a row twice
  one <- function(gap, x = 1) c(varints(gap), doubles(x))
  refused("invalid fit flags", flags = 16, corrections = c(as.raw(1), one(0)))
  refused("invalid fit flags", flags = 32, corrected = TRUE)
  wrong <- function(message, ...) refused(message, flags = 16, corrections = c(...), corrected = TRUE)
  wrong("invalid fit corrections", as.raw(0))
  wrong("invalid fit corrections", as.raw(3), one(0), one(1), one(1))
  wrong("invalid fit correction", as.raw(1), one(2))
  wrong("invalid fit correction", as.raw(2), one(1), one(1))
  wrong("invalid fit correction", as.raw(2), one(0), one(0))
  wrong("not restored as it was saved", as.raw(1), one(1, 3))

  # a vector that is in no list, or in an expression vector
  header <- set_features(file_header(rws_serialize(1L, TRUE)), "fit")
  data <- c(as.raw(13), fit_marker, varints(2), as.raw(0), varints(1), as.raw(c(1, 0, 1, 1, 1, 2)), doubles(1), raw(8), as.raw(31))
  expect_error(rws_unserialize(with_digest(c(header, varints(length(data)), as.raw(0), data))), "invalid fit element")
  refused("invalid fit element", list_tag = 18)

  # one of no elements, which has nothing after its length
  data <- c(as.raw(13), fit_marker, varints(0), as.raw(31))
  expect_error(rws_unserialize(with_digest(c(header, varints(length(data)), as.raw(0), data))), "invalid fit vector")
  expect_identical(rws_unserialize(rws_serialize(numeric(), "compact")), numeric())
})
