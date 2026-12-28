# Objects as other packages make them. One of them holds more kinds of
# things at once than a test written for one kind does: classes from a
# namespace, environments that close over data, compiled code, external
# pointers with data kept in their tags.
#
# This file is not part of the built package (see .Rbuildignore), since the
# packages it needs are more than a check of this one should have to
# install. Each test is skipped where its packages are missing; the
# 'packages' workflow installs all of them and fails on a skip.

expect_model_kept <- function(x) {
  if (getRversion() >= "4.1.1")
    return(expect_kept(x))

  # Before R 4.1.1, R writes ALTREP wrappers even when they carry no
  # useful metadata (R's PR#18142). Version 2 compares the values and
  # attributes of the matrices in a fit without recording the wrappers.
  bytes <- function(value) serialize(value, NULL, version = 2L)
  expected <- bytes(x)
  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(x, compress = compress))
    expect_true(identical(bytes(out), expected))
  }
}

test_that("model fits from stats round-trip", {
  fits <- list(
    lm = lm(mpg ~ wt + factor(cyl), data = mtcars),
    glm = glm(am ~ wt, data = mtcars, family = binomial),
    nls = nls(mpg ~ a * exp(b * wt), data = mtcars, start = list(a = 40, b = -0.3)),
    loess = loess(mpg ~ wt, data = mtcars),
    aov = aov(mpg ~ factor(cyl), data = mtcars),
    arima = arima(lh, order = c(1, 0, 0)),
    prcomp = prcomp(mtcars, scale. = TRUE)
  )

  for (name in names(fits))
    expect_model_kept(fits[[name]])

  newdata <- data.frame(wt = c(2, 3, 4), cyl = c(4, 6, 8))
  for (name in c("lm", "glm", "nls", "loess")) {
    out <- roundtrip(fits[[name]])
    expect_identical(predict(out, newdata), predict(fits[[name]], newdata))
  }
})

test_that("model fits from the recommended packages round-trip", {
  skip_if_not_installed("mgcv")
  skip_if_not_installed("nlme")
  skip_if_not_installed("survival")

  gam <- mgcv::gam(mpg ~ s(wt) + cyl, data = mtcars)
  expect_model_kept(gam)
  newdata <- data.frame(wt = c(2, 3, 4), cyl = c(4, 6, 8))
  expect_identical(predict(roundtrip(gam), newdata), predict(gam, newdata))

  lme <- nlme::lme(distance ~ age, random = ~ 1 | Subject, data = nlme::Orthodont)
  expect_model_kept(lme)
  expect_identical(nlme::fixef(roundtrip(lme)), nlme::fixef(lme))

  cox <- survival::coxph(survival::Surv(time, status) ~ age + sex, data = survival::lung)
  expect_model_kept(cox)
  expect_model_kept(survival::survfit(cox))
})

test_that("mixed models round-trip, and rebuild what they kept in C++", {
  skip_if_not_installed("lme4")

  fit <- lme4::lmer(Reaction ~ Days + (Days | Subject), data = lme4::sleepstudy)
  expect_kept(fit)

  # the fit holds external pointers to C++ objects, which come back null and
  # which lme4 makes again from the fields beside them
  out <- roundtrip(fit)
  expect_true(methods::validObject(out))
  expect_identical(lme4::fixef(out), lme4::fixef(fit))
  newdata <- data.frame(Days = c(1, 5), Subject = c("308", "309"))
  expect_identical(predict(out, newdata), predict(fit, newdata))
})

test_that("penalized regressions and random forests round-trip", {
  skip_if_not_installed("glmnet")
  skip_if_not_installed("ranger")

  x <- as.matrix(mtcars[, -1])
  net <- glmnet::glmnet(x, mtcars$mpg)
  expect_kept(net)
  expect_identical(predict(roundtrip(net), x[1:3, ], s = 0.5), predict(net, x[1:3, ], s = 0.5))

  forest <- ranger::ranger(mpg ~ ., data = mtcars, num.trees = 20, seed = 1)
  expect_kept(forest)
  expect_identical(
    predict(roundtrip(forest), mtcars[1:3, ])$predictions,
    predict(forest, mtcars[1:3, ])$predictions
  )
})

test_that("experimental mode can use the plot dictionary across a ggplot's blocks", {
  skip_if_not_installed("ggplot2")
  scope_envvars(c(compression_switches, "RWS_TABLES", "RWS_BYTE_MODEL"))

  # The mapping captures its environment. Keep it free of the test harness.
  plot <- eval(quote(
    ggplot2::ggplot(iris, ggplot2::aes(Sepal.Length, Sepal.Width, colour = Species)) +
      ggplot2::geom_point()
  ), globalenv())
  bytes <- rws_serialize(plot, "experimental")
  blocks <- written_blocks(bytes)
  model <- blocks$method %% 16L %in% 7:9
  expect_identical(sum(bitwAnd(blocks$method[model], 128L) != 0L), 1L)
  out <- rws_unserialize(bytes)
  expect_identical(ggplot2::layer_data(out), ggplot2::layer_data(plot))
})

test_that("ggplot2 plots round-trip, and still build", {
  skip_if_not_installed("ggplot2")

  plot <- ggplot2::ggplot(mtcars, ggplot2::aes(mpg, wt)) +
    ggplot2::geom_point(ggplot2::aes(colour = factor(cyl))) +
    ggplot2::geom_smooth(method = "lm", formula = y ~ x) +
    ggplot2::facet_wrap(~am) +
    ggplot2::scale_x_log10() +
    ggplot2::theme_minimal()

  expect_kept(plot)

  built <- ggplot2::ggplot_build(plot)
  expect_kept(built)

  # what is drawn, layer by layer: computed again from the plot that was read
  out <- roundtrip(plot)
  for (i in seq_along(plot$layers))
    expect_identical(ggplot2::layer_data(out, i), ggplot2::layer_data(plot, i))
})

# Whether the S7 objects in 'objects' have one definition of their class
# between them. Before S7 1.0 each object holds a copy of its own, as it
# is made and before anything is written (#627): there, the tests of what
# a round trip keeps shared have nothing to keep, and are skipped.
share_class <- function(objects) {
  classes <- lapply(objects, S7::S7_class)
  all(vapply(classes, same_object, NA, classes[[1L]]))
}

# The elements of a theme that are text, which have one class.
theme_texts <- function(theme) {
  Filter(function(element) inherits(element, "ggplot2::element_text"), unclass(theme))
}

# The pairs of objects that have a class in common in two plots with one
# theme: the plots, their themes, and the text elements of those.
plot_pairs <- function(first, second) {
  list(list(first, second), list(first$theme, second$theme), list(first$theme$text, second$theme$text))
}

# https://github.com/tidyverse/ggplot2/issues/6784 is about plots saved with
# S7 before 1.0, where every object held its class directly. test-sharing.R
# has a test of that layout, which needs no package.
test_that("ggplot2 themes and plots share the definitions of their classes", {
  skip_if_not_installed("ggplot2")
  skip_if_not_installed("S7")

  theme <- ggplot2::theme_grey()
  skip_if_not(S7::S7_inherits(theme), "the themes of this ggplot2 are not S7 objects")
  skip_if_not(share_class(theme_texts(theme)), "each object of this S7 holds a class of its own")

  texts <- theme_texts(roundtrip(theme))
  expect_gt(length(texts), 10)
  expect_true(share_class(texts))

  # Made by a function of the global environment, so that a plot holds the
  # frame of a call and not the frame of this test, with the other plots.
  make_plot <- global_fn(function(size) {
    ggplot2::ggplot(mtcars, ggplot2::aes(wt, mpg)) +
      ggplot2::geom_point(size = size) +
      ggplot2::theme_bw() +
      ggplot2::theme(panel.grid.major = ggplot2::element_blank())
  })
  plots <- lapply(1:8, function(size) global_call(make_plot, size))
  for (pair in plot_pairs(plots[[1]], plots[[8]]))
    skip_if_not(share_class(pair), "each object of this S7 holds a class of its own")

  # what the plots are made of is written once, whichever plot it is met in
  one <- length(rws_serialize(plots[1], compress = FALSE))
  expect_lt(length(rws_serialize(plots, compress = FALSE)), 1.5 * one)

  out <- roundtrip(plots)
  for (pair in plot_pairs(out[[1]], out[[8]]))
    expect_true(share_class(pair))
})

test_that("the data frames of other packages round-trip", {
  skip_if_not_installed("tibble")
  skip_if_not_installed("dplyr")
  skip_if_not_installed("data.table")

  tbl <- tibble::tibble(a = 1:5, b = letters[1:5], c = list(1, "a", TRUE, NULL, 2i))
  expect_kept(tbl)

  grouped <- dplyr::group_by(tibble::as_tibble(mtcars), cyl, gear)
  expect_kept(grouped)
  expect_identical(dplyr::summarise(roundtrip(grouped), n = dplyr::n()), dplyr::summarise(grouped, n = dplyr::n()))

  # holds an external pointer to itself, and an index as an attribute
  dt <- data.table::data.table(a = 5:1, b = letters[1:5], key = "a")
  expect_kept(dt)

  out <- roundtrip(dt)
  expect_identical(data.table::key(out), "a")
  # J() as `[` knows it: the package exports none, and data.table 1.14.8
  # does not take the name with the package's before it
  expect_identical(out[J(3L), b], "c")
})

test_that("a callback can change a column after a row map is planned", {
  skip_if_not_installed("data.table")
  scope_compression_test(RWS_ROW_MAPS = 1)
  set.seed(917)
  d <- data.frame(id = sample.int(4096L), x = rnorm(4096L), y = rnorm(4096L))
  sub <- d[4096:100, ]
  dt <- data.table::data.table(x = sub$x)
  sub$x <- dt$x
  attr(sub$id, "trigger") <- structure(1L, class = "rws_edit_subset")
  set_wrapper("rws_edit_subset", function(x) {
    data.table::set(dt, i = 100L, j = "x", value = 42)
    1L
  }, identity)
  bytes <- rws_serialize(list(d, sub), "compact")
  expect_true(has_row_map(bytes))
  expect_identical(sub$x[100L], 42)
  restored <- rws_unserialize(bytes)
  expect_identical(restored[[2]]$x, sub$x)
  expect_identical(restored[[2]]$y, sub$y)

  # The columns of a data.table are a source and a selection too (#692),
  # and separate ones once they are read.
  mutable <- data.table::as.data.table(d)
  for (v in list(list(d, mutable[-1L]), list(mutable, d[-1L, ]))) {
    bytes <- rws_serialize(v, "compact")
    expect_true(has_row_map(bytes))
    restored <- rws_unserialize(bytes)
    expect_identical(lapply(restored, as.list), lapply(v, as.list))
    data.table::set(restored[[1L]], i = 100L, j = "x", value = 42)
    expect_identical(restored[[1L]]$x[100L], 42)
    expect_identical(as.list(restored[[2L]]), as.list(v[[2L]]))
  }
})

test_that("a wrapper changing a column by reference cannot change an independent copy", {
  skip_if_not_installed("data.table")
  set.seed(244)
  trigger <- structure(1L, class = "rws_update_column")
  wrap <- function(x) {
    data.table::set(dt, i = 100L, j = "a", value = -1L)
    NULL
  }
  set_wrapper("rws_update_column", wrap, identity)

  scope_envvars("RWS_DEDUP_PAYLOADS")

  # An extracted column has no data.table class. Test both a block
  # borrowed until commit and a compressed block already written.
  for (x in list(random_integers(65536L), rep(1:11, length.out = 65536L))) {
    updated <- replace(x, 100L, -1L)
    for (mode in c("balanced", "compact")) {
      dt <- data.table::data.table(a = x[])
      input <- list(dt$a, x[], trigger, updated, updated[])
      bytes <- rws_serialize(input, mode)
      expect_identical(dt$a, updated)
      out <- rws_unserialize(bytes)
      expect_identical(out, list(x, x, NULL, updated, updated))
      expect_false(same_object(out[[1]], out[[2]]))
      expect_false(same_object(out[[4]], out[[5]]))

      dt <- data.table::data.table(a = x[])
      input <- list(dt$a, x[], trigger, updated, updated[])
      expect_true(identical(written_bytes(input, mode), bytes))

      # The callback changes a byte between the sampled words. The
      # original bytes must still match a copy that follows the callback.
      # Fill and snapshot all 256 slots first so the column replaces one.
      history <- lapply(seq_len(256L), function(i) random_raw(16384L))
      # Leave two pending entries so the callback must snapshot both.
      other <- raw(16384L)
      for (write in list(rws_serialize, written_bytes)) {
        dt <- data.table::data.table(a = x[])
        input <- c(history, list(calls_back(), dt$a, other, trigger, x[], updated))
        bytes <- write(input, mode)
        expect_true(has_feature(bytes, "payloads"))
        expect_identical(dt$a, updated)
        out <- tail(rws_unserialize(bytes), 5L)
        expect_identical(out, list(x, other, NULL, x, updated))
        expect_false(same_object(out[[1]], out[[4]]))
      }
    }
  }
})

test_that("a callback cannot change deferred prediction keys", {
  skip_if_not_installed("data.table")
  # Make an extracted column the only predictor, without payload reuse.
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(254)
  id <- sample.int(20L, 65536L, TRUE)
  values <- rnorm(20L)[id]
  trigger <- structure(1L, class = "rws_edit_key")
  wrap <- function(x) {
    data.table::set(dt, i = 100L, j = "a", value = -1L)
    NULL
  }
  set_wrapper("rws_edit_key", wrap, identity)

  for (key in list(id, id + 0.125)) {
    for (write in list(rws_serialize, written_bytes)) {
      dt <- data.table::data.table(a = key[])
      bytes <- write(list(dt$a, trigger, values), "balanced")
      expect_true(dt$a[100L] == -1L)
      expect_true("predict" %in% written_blocks(bytes)$filter)
      expect_identical(rws_unserialize(bytes), list(key, NULL, values))
    }
  }
})

test_that("a callback cannot change the key of a later derived column", {
  skip_if_not_installed("data.table")
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv("RWS_DERIVED")
  set.seed(431)
  x <- rnorm(65536L)
  y <- x * 1.8 + 32
  trigger <- structure(1L, class = "rws_edit_derived_key")
  wrap <- function(value) {
    data.table::set(dt, i = 100L, j = "a", value = -1)
    NULL
  }
  set_wrapper("rws_edit_derived_key", wrap, identity)

  # The writer leaves the key in the column until the callback.
  for (write in list(rws_serialize, written_bytes)) {
    dt <- data.table::data.table(a = x[])
    bytes <- write(list(dt$a, trigger, y), "compact")
    expect_identical(dt$a[100L], -1)
    expect_true("column" %in% written_blocks(bytes)$filter)
    expect_true(identical(rws_unserialize(bytes), list(x, NULL, y), num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("a callback cannot change a column written through a row map that is a later key", {
  skip_if_not_installed("data.table")
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv(c("RWS_ROW_MAPS", "RWS_DERIVED"))
  set.seed(431)
  d <- data.frame(x = rnorm(40000L), y = round(50 * rnorm(40000L)))
  rows <- d$x > -1
  fit <- lm.fit(cbind(1, d$x[rows]), d$y[rows])
  r <- fit$residuals
  fitted <- fit$fitted.values
  trigger <- structure(1L, class = "rws_edit_mapped_key")
  wrap <- function(value) {
    data.table::set(train, i = 100L, j = "y", value = -1)
    NULL
  }
  set_wrapper("rws_edit_mapped_key", wrap, identity)

  # The fitted values are the response less the residuals, and the
  # response was written as rows of d$y.
  for (write in list(rws_serialize, written_bytes)) {
    train <- d[rows, ]
    row.names(train) <- NULL
    response <- train$y[]
    bytes <- write(list(d, train, r, trigger, fitted), "compact")
    expect_identical(train$y[100L], -1)
    expect_true(has_row_map(bytes))
    expect_true(has_feature(bytes, "mapped_keys"))
    out <- rws_unserialize(bytes)
    expect_identical(out[[2]]$y, response)
    expect_true(identical(out[[5]], fitted, num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("an unwrap method cannot change the key of a later derived column", {
  skip_if_not_installed("data.table")
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv("RWS_DERIVED")
  set.seed(441)
  d <- data.frame(a = rnorm(65536L))
  y <- d$a * 1.8 + 32
  trigger <- structure(1L, class = "rws_edit_read_key")

  # What is written for the trigger refers to the table, so its unwrap
  # method is given the table that the reader has made by then.
  wrap <- function(value) list(d)
  unwrap <- function(value) {
    data.table::set(value[[1L]], i = 100L, j = "a", value = -1)
    NULL
  }
  set_wrapper("rws_edit_read_key", wrap, unwrap)

  bytes <- rws_serialize(list(d, trigger, y), "compact")
  expect_true("column" %in% written_blocks(bytes)$filter)
  out <- rws_unserialize(bytes)
  expect_identical(out[[1]]$a[100L], -1)
  expect_identical(out[[1]]$a[-100L], d$a[-100L])
  expect_true(identical(out[[3]], y, num.eq = FALSE, single.NA = FALSE))
})

test_that("R's unserialization cannot change the key of a later derived column", {
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv("RWS_DERIVED")
  set.seed(441)
  x <- rnorm(65536L)
  y <- x * 1.8 + 32

  # What R writes of the vector refers to the environment, and so to
  # 'x': the class's Unserialize method is given the 'x' that the reader
  # has made by then, and changes it. The environment has no parent, or
  # this one would be read with it, and 'y' before the method runs.
  state <- new.env(parent = emptyenv())
  state$value <- x
  changing <- changing_state(state)

  bytes <- rws_serialize(list(x, changing, y), "compact")
  expect_true("column" %in% written_blocks(bytes)$filter)
  out <- rws_unserialize(bytes)
  expect_identical(out[[1]][100L], -1)
  expect_identical(out[[1]][-100L], x[-100L])
  expect_true(identical(out[[3]], y, num.eq = FALSE, single.NA = FALSE))

  # the vector in memory was not changed, only the one that was read
  expect_false(x[100L] == -1)
})

test_that("R's unserialization cannot change the key of a later predicted column", {
  scope_compression_test()
  set.seed(537)
  x <- as.double(sample.int(10L, 4096L, TRUE))
  y <- runif(10L)[x]

  # as above
  state <- new.env(parent = emptyenv())
  state$value <- x
  changing <- changing_state(state)

  Sys.setenv(RWS_PREDICT = 1)
  bytes <- rws_serialize(list(x, changing, y), TRUE)
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  expect_length(at, 1L)
  expect_identical(bytes[at + 0:3], as.raw(c(3, 1, 0, 0)))

  out <- rws_unserialize(bytes)
  expect_identical(out[[1]][100L], -1)
  expect_identical(out[[1]][-100L], x[-100L])
  expect_true(identical(out[[3]], y, num.eq = FALSE, single.NA = FALSE))
})

test_that("an unwrap method cannot change a column read through a row map that is a later key", {
  skip_if_not_installed("data.table")
  scope_compression_test()
  skip_if_not(packs_decimals())
  Sys.unsetenv(c("RWS_ROW_MAPS", "RWS_DERIVED"))
  set.seed(431)
  d <- data.frame(x = rnorm(40000L), y = round(50 * rnorm(40000L)))
  rows <- d$x > -1
  fit <- lm.fit(cbind(1, d$x[rows]), d$y[rows])
  r <- fit$residuals
  fitted <- fit$fitted.values
  train <- d[rows, ]
  row.names(train) <- NULL
  trigger <- structure(1L, class = "rws_edit_read_mapped_key")
  wrap <- function(value) list(train)
  unwrap <- function(value) {
    data.table::set(value[[1L]], i = 100L, j = "y", value = -1)
    NULL
  }
  set_wrapper("rws_edit_read_mapped_key", wrap, unwrap)

  # The fitted values are the response less the residuals, and the
  # response was read as rows of d$y.
  bytes <- rws_serialize(list(d, train, r, trigger, fitted), "compact")
  expect_true(has_row_map(bytes))
  expect_true(has_feature(bytes, "mapped_keys"))
  out <- rws_unserialize(bytes)
  expect_identical(out[[2]]$y[100L], -1)
  expect_identical(out[[2]]$y[-100L], train$y[-100L])
  expect_true(identical(out[[5]], fitted, num.eq = FALSE, single.NA = FALSE))
})

test_that("vectors of classes from other packages round-trip", {
  skip_if_not_installed("lubridate")
  skip_if_not_installed("bit64")
  skip_if_not_installed("vctrs")

  expect_kept(lubridate::ymd_hms("2024-01-01 12:00:00", tz = "America/Vancouver") + lubridate::days(0:3))
  expect_kept(lubridate::interval(lubridate::ymd("2024-01-01"), lubridate::ymd("2024-03-01")))
  expect_kept(lubridate::period(3, "months"))
  expect_kept(bit64::as.integer64(2)^60 + bit64::as.integer64(1:3))
  expect_kept(vctrs::new_rcrd(list(x = 1:3, y = letters[1:3]), class = "rws_test_rcrd"))
  expect_kept(vctrs::list_of(1:2, 3L))
})

test_that("time series round-trip", {
  skip_if_not_installed("zoo")
  skip_if_not_installed("xts")

  expect_kept(zoo::zoo(c(1.5, 2.5, 3.5), as.Date("2024-01-01") + 0:2))
  expect_kept(xts::xts(matrix(1:10, 5), as.POSIXct("2024-01-01", tz = "UTC") + 0:4))
  expect_kept(ts(1:24, start = c(2020, 1), frequency = 12))
})

test_that("Matrix classes round-trip", {
  skip_if_not_installed("Matrix")

  set.seed(1)
  sparse <- Matrix::rsparsematrix(50, 50, 0.1)
  objects <- list(
    sparse,
    Matrix::Matrix(diag(3)),
    Matrix::Diagonal(4, x = 1:4),
    methods::as(sparse, "TsparseMatrix"),
    Matrix::crossprod(sparse),
    Matrix::lu(sparse + Matrix::Diagonal(50, 10)),
    Matrix::sparseVector(c(1, 2), c(3, 7), 10)
  )

  for (object in objects) {
    expect_kept(object)
    expect_true(methods::validObject(roundtrip(object), complete = TRUE))
  }

  expect_identical(roundtrip(sparse) %*% rep(1, 50), sparse %*% rep(1, 50))
})

test_that("R6 and S7 objects from classes with parents round-trip", {
  skip_if_not_installed("R6")
  skip_if_not_installed("S7")

  Base <- R6::R6Class(
    "RwsTestBase",
    public = list(n = 0, add = function() { self$n <- self$n + 1; invisible(self) }),
    active = list(double = function() self$n * 2),
    private = list(secret = "kept")
  )
  Child <- R6::R6Class(
    "RwsTestChild",
    inherit = Base,
    public = list(add = function() { super$add(); super$add() }, reveal = function() private$secret)
  )

  out <- roundtrip(Child$new()$add())
  expect_identical(out$n, 2)
  expect_identical(out$add()$double, 8)
  expect_identical(out$reveal(), "kept")

  Shape <- S7::new_class("RwsTestShape", properties = list(name = S7::class_character))
  Circle <- S7::new_class(
    "RwsTestCircle",
    parent = Shape,
    properties = list(
      r = S7::class_double,
      area = S7::new_property(S7::class_double, getter = function(self) pi * self@r^2)
    ),
    validator = function(self) if (self@r < 0) "@r must not be negative"
  )

  circle <- Circle(name = "c", r = 2)
  expect_kept(circle)

  out <- roundtrip(list(Circle, circle))
  expect_true(S7::S7_inherits(out[[2]], out[[1]]))
  expect_identical(out[[2]]@area, circle@area)
  expect_error(out[[1]](name = "c", r = -1), "must not be negative")
})

test_that("S7 objects share the definition of their class", {
  skip_if_not_installed("S7")

  # Made in an environment of its own, which the constructors of the classes
  # hold in place of the frame of this test and what it has read.
  scope <- new.env(parent = globalenv())
  objects <- evalq(envir = scope, {
    Shape <- S7::new_class("RwsTestShape", properties = list(name = S7::class_character))
    Circle <- S7::new_class("RwsTestCircle", parent = Shape, properties = list(r = S7::class_double))

    list(Shape(name = "s"), Circle(name = "a", r = 1), Circle(name = "b", r = 2), Circle(name = "c", r = 3))
  })
  skip_if_not(share_class(objects[2:4]), "each object of this S7 holds a class of its own")
  skip_if_not(
    same_object(attr(S7::S7_class(objects[[2]]), "parent"), S7::S7_class(objects[[1]])),
    "an object of this S7 does not hold the class that another inherits from"
  )

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(objects, compress = compress))
    expect_identical(out[[4]]@r, 3)
    expect_true(share_class(out[2:4]))

    # the class that the other inherits from is the one its own object has
    expect_true(same_object(attr(S7::S7_class(out[[2]]), "parent"), S7::S7_class(out[[1]])))
  }
})

test_that("graphs round-trip, and are rebuilt from what they kept", {
  skip_if_not_installed("igraph")

  graph <- igraph::make_ring(10)
  igraph::V(graph)$name <- letters[1:10]
  igraph::E(graph)$weight <- seq_len(igraph::ecount(graph))
  expect_kept(graph)

  # the graph itself is behind an external pointer, which comes back null
  out <- roundtrip(graph)
  expect_identical(igraph::vcount(out), 10)
  expect_identical(igraph::degree(out), igraph::degree(graph))
  expect_identical(igraph::distances(out, "a", "f"), igraph::distances(graph, "a", "f"))
  expect_true(igraph::identical_graphs(out, graph))
})

test_that("the geographies of s2 round-trip, and do not keep a workspace from being saved", {
  skip_if_not_installed("s2")

  # an ALTREP list whose state is made by R code that dispatches on its class
  shapes <- s2::as_s2_geography(c("POINT (1 2)", "LINESTRING (0 0, 1 1)"))
  skip_if_not(is_altrep(shapes), "this s2 makes a list that is not ALTREP")
  text <- s2::s2_as_text(shapes)

  for (compress in list(FALSE, "fast", TRUE, "compact")) {
    out <- rws_unserialize(rws_serialize(shapes, compress = compress))
    expect_identical(class(out), class(shapes))
    expect_identical(s2::s2_as_text(out), text)
  }

  envir <- new.env()
  envir$shapes <- shapes
  envir$other <- 42
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, envir)
  target <- new.env()
  rws_load(file, target)
  expect_identical(target$other, 42)
  expect_identical(s2::s2_as_text(target$shapes), text)
})

test_that("Bioconductor's vectors and ranges round-trip", {
  skip_if_not_installed("S4Vectors")
  skip_if_not_installed("IRanges")
  skip_if_not_installed("GenomicRanges")

  rle <- S4Vectors::Rle(c("a", "a", "b", "c", "c", "c"))
  frame <- S4Vectors::DataFrame(id = 1:3, score = c(0.5, 1.5, 2.5), rle = S4Vectors::Rle(c(TRUE, FALSE, FALSE)))
  S4Vectors::metadata(frame)$note <- "kept"
  ranges <- IRanges::IRanges(start = c(1, 10, 20), width = c(5, 5, 10), names = c("a", "b", "c"))

  genomic <- GenomicRanges::GRanges(
    seqnames = S4Vectors::Rle(c("chr1", "chr2"), c(2, 1)),
    ranges = ranges,
    strand = c("+", "-", "*"),
    score = c(1.5, 2.5, 3.5),
    seqlengths = c(chr1 = 1000, chr2 = 2000)
  )

  objects <- list(
    rle,
    frame,
    ranges,
    IRanges::IRangesList(a = ranges, b = ranges[1]),
    genomic,
    GenomicRanges::GRangesList(first = genomic, second = genomic[1]),
    S4Vectors::Hits(c(1L, 2L), c(3L, 1L), 3L, 3L),
    S4Vectors::SimpleList(a = 1, b = "x")
  )

  for (object in objects) {
    expect_kept(object)
    expect_true(methods::validObject(roundtrip(object), complete = TRUE))
  }

  out <- roundtrip(genomic)
  expect_identical(IRanges::width(out), IRanges::width(genomic))
  expect_identical(as.character(GenomicRanges::seqnames(out)), c("chr1", "chr1", "chr2"))
  expect_identical(
    S4Vectors::queryHits(IRanges::findOverlaps(out, genomic)),
    S4Vectors::queryHits(IRanges::findOverlaps(genomic, genomic))
  )
})

test_that("Bioconductor's sequences round-trip, with the bytes kept behind an external pointer", {
  skip_if_not_installed("Biostrings")

  # the letters are a raw vector in the tag of an external pointer
  dna <- Biostrings::DNAStringSet(c(first = "ACGTACGTNN", second = "GGGCCC", third = ""))
  expect_kept(dna)

  out <- roundtrip(dna)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(as.character(out), as.character(dna))
  expect_identical(as.character(Biostrings::reverseComplement(out)), as.character(Biostrings::reverseComplement(dna)))

  protein <- Biostrings::AAString("MKVLAAGIVGLLLAQ")
  expect_kept(protein)
  expect_identical(as.character(roundtrip(protein)), as.character(protein))

  expect_kept(Biostrings::matchPattern("CGT", dna[[1]]))
})

test_that("Bioconductor's experiment containers round-trip", {
  skip_if_not_installed("Biobase")
  skip_if_not_installed("SummarizedExperiment")
  skip_if_not_installed("SingleCellExperiment")
  skip_if_not_installed("DelayedArray")

  set.seed(1)
  counts <- matrix(rpois(60, 10), 10, dimnames = list(paste0("gene", 1:10), paste0("cell", 1:6)))
  samples <- S4Vectors::DataFrame(group = rep(c("a", "b"), 3), row.names = colnames(counts))
  rows <- GenomicRanges::GRanges("chr1", IRanges::IRanges(seq(1, 100, 10), width = 5), names = rownames(counts))

  # the assay data of an ExpressionSet is in a locked environment
  eset <- Biobase::ExpressionSet(
    assayData = counts + 0,
    phenoData = Biobase::AnnotatedDataFrame(as.data.frame(samples))
  )
  expect_kept(eset)
  out <- roundtrip(eset)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(Biobase::exprs(out), Biobase::exprs(eset))
  expect_true(environmentIsLocked(Biobase::assayData(out)))

  se <- SummarizedExperiment::SummarizedExperiment(
    assays = list(counts = counts, logged = log1p(counts)),
    rowRanges = rows,
    colData = samples,
    metadata = list(note = "kept")
  )
  expect_kept(se)
  out <- roundtrip(se)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(SummarizedExperiment::assay(out, "logged"), log1p(counts))
  expect_identical(dim(out[1:3, out$group == "a"]), c(3L, 3L))

  sce <- SingleCellExperiment::SingleCellExperiment(
    assays = list(counts = counts),
    colData = samples,
    reducedDims = list(PCA = prcomp(t(counts))$x[, 1:2])
  )
  expect_kept(sce)
  out <- roundtrip(sce)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(SingleCellExperiment::reducedDim(out, "PCA"), SingleCellExperiment::reducedDim(sce, "PCA"))

  # operations that have not been carried out yet
  delayed <- log1p(DelayedArray::DelayedArray(counts)) * 2
  expect_kept(delayed)
  expect_identical(as.matrix(roundtrip(delayed)), log1p(counts) * 2)
})

test_that("limma's fits round-trip", {
  skip_if_not_installed("limma")

  set.seed(1)
  expression <- matrix(rnorm(120), 20, dimnames = list(paste0("gene", 1:20), paste0("s", 1:6)))
  design <- model.matrix(~ factor(rep(c("a", "b"), 3)))

  fit <- limma::eBayes(limma::lmFit(expression, design))
  expect_kept(fit)
  expect_identical(limma::topTable(roundtrip(fit), coef = 2), limma::topTable(fit, coef = 2))

  expect_kept(methods::new("EList", list(E = expression, design = design)))
})

test_that("simple features and their geometries round-trip", {
  skip_if_not_installed("sf")

  points <- sf::st_sf(
    id = 1:3,
    name = c("a", "b", "c"),
    geometry = sf::st_sfc(sf::st_point(c(0, 0)), sf::st_point(c(1, 1)), sf::st_point(c(2, 0)), crs = 4326)
  )
  square <- sf::st_polygon(list(rbind(c(0, 0), c(1, 0), c(1, 1), c(0, 1), c(0, 0))))
  hole <- sf::st_polygon(list(
    rbind(c(0, 0), c(4, 0), c(4, 4), c(0, 4), c(0, 0)),
    rbind(c(1, 1), c(2, 1), c(2, 2), c(1, 2), c(1, 1))
  ))
  shapes <- sf::st_sf(
    kind = c("square", "hole", "many", "line"),
    geometry = sf::st_sfc(
      square,
      hole,
      sf::st_multipolygon(list(square, hole + 10)),
      sf::st_linestring(rbind(c(0, 0), c(1, 1), c(2, 0))),
      crs = 3857
    )
  )

  for (object in list(points, shapes, sf::st_geometry(shapes), sf::st_crs(4326), sf::st_bbox(shapes))) {
    expect_kept(object)
  }

  out <- roundtrip(shapes)
  expect_identical(sf::st_is_valid(out), rep(TRUE, 4))
  expect_identical(sf::st_area(out), sf::st_area(shapes))
  expect_identical(sf::st_crs(out), sf::st_crs(shapes))
  expect_identical(sf::st_as_text(sf::st_geometry(out)), sf::st_as_text(sf::st_geometry(shapes)))

  # the data frame that ships with the package, read from a file
  counties <- sf::st_read(system.file("shape/nc.shp", package = "sf"), quiet = TRUE)
  expect_kept(counties)
  expect_identical(sf::st_area(roundtrip(counties)), sf::st_area(counties))
})

test_that("the classes of sp and stars round-trip", {
  skip_if_not_installed("sp")
  skip_if_not_installed("stars")

  points <- sp::SpatialPointsDataFrame(
    cbind(x = c(1, 2, 3), y = c(3, 2, 1)),
    data.frame(value = c(10, 20, 30)),
    proj4string = sp::CRS("+proj=longlat +datum=WGS84")
  )
  expect_kept(points)
  out <- roundtrip(points)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(sp::bbox(out), sp::bbox(points))

  grid <- sp::SpatialGridDataFrame(
    sp::GridTopology(c(0.5, 0.5), c(1, 1), c(4, 3)),
    data.frame(value = 1:12)
  )
  expect_kept(grid)

  cube <- stars::st_as_stars(array(1:24, c(x = 4, y = 3, band = 2)))
  expect_kept(cube)
  out <- roundtrip(cube)
  expect_identical(dim(out), dim(cube))
  expect_identical(out[[1]], cube[[1]])
})

test_that("terra's packed rasters and vectors round-trip", {
  skip_if_not_installed("terra")

  # A raster or vector is a C++ object behind an external pointer, which no
  # serialization keeps. terra::wrap() makes what does serialize of one.
  raster <- terra::rast(nrows = 6, ncols = 8, nlyrs = 2, vals = 1:96, crs = "EPSG:4326")
  names(raster) <- c("first", "second")
  packed <- terra::wrap(raster)
  expect_kept(packed)

  out <- terra::unwrap(roundtrip(packed))
  expect_identical(terra::values(out), terra::values(raster))
  expect_identical(names(out), names(raster))
  expect_identical(terra::crs(out), terra::crs(raster))

  vector <- terra::vect(cbind(x = c(1, 2, 3), y = c(3, 2, 1)), atts = data.frame(id = 1:3), crs = "EPSG:4326")
  packed <- terra::wrap(vector)
  expect_kept(packed)
  expect_identical(terra::geom(terra::unwrap(roundtrip(packed))), terra::geom(vector))
})

test_that("terra objects in a workspace are packed and restored automatically", {
  skip_if_not_installed("terra")

  env <- new.env(parent = emptyenv())
  env$raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6, crs = "EPSG:4326")
  env$other <- env$raster
  env$vector <- terra::vect(cbind(x = 1:3, y = 3:1), atts = data.frame(id = 1:3), crs = "EPSG:4326")

  has_wrap <- function(class) methods::hasMethod("wrap", class, where = asNamespace("terra"))
  if (has_wrap("SpatExtent"))
    env$extent <- terra::ext(env$raster)
  if (has_wrap("SpatRasterDataset"))
    env$dataset <- terra::sds(list(env$raster, env$raster + 1))
  if (has_wrap("SpatRasterCollection"))
    env$collection <- terra::sprc(list(env$raster, env$raster + 2))

  file <- tempfile()
  on.exit(unlink(file))
  for (compress in c(FALSE, TRUE)) {
    rws_save(file, env, compress)
    out <- new.env(parent = emptyenv())
    rws_load(file, out)
    expect_true(same_object(out$raster, out$other))
    expect_identical(terra::values(out$raster), terra::values(env$raster))
    expect_identical(terra::crs(out$raster), terra::crs(env$raster))
    expect_identical(terra::geom(out$vector), terra::geom(env$vector))
    expect_identical(as.data.frame(out$vector), as.data.frame(env$vector))
    if (has_wrap("SpatExtent"))
      expect_identical(as.vector(out$extent), as.vector(env$extent))
    if (has_wrap("SpatRasterDataset"))
      expect_identical(terra::values(out$dataset[[2]]), terra::values(env$dataset[[2]]))
    if (has_wrap("SpatRasterCollection")) {
      restored <- terra::as.list(out$collection)
      expect_identical(terra::values(restored[[2]]), terra::values(env$raster + 2))
    }
  }
})

test_that("a caller can temporarily override a terra default", {
  skip_if_not_installed("terra")

  raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6)
  bytes <- rws_serialize(raster)

  set_wrapper("SpatRaster", terra::values, identity)
  expect_identical(roundtrip(raster), terra::values(raster))
  expect_identical(terra::values(rws_unserialize(bytes)), terra::values(raster))

  set_wrapper("SpatRaster")
  expect_identical(terra::values(roundtrip(raster)), terra::values(raster))
})

test_that("the first wrap can load the package that wraps its result", {
  skip_if_not_installed("terra")

  in_fresh_session({
    grid <- list(
      wrap = function(x) terra::rast(nrows = 2, ncols = 3, vals = x$values),
      unwrap = function(x) as.vector(terra::values(x))
    )
    options(rws = list(wrappers = list(rws_grid = grid)))
    stopifnot(!isNamespaceLoaded("terra"))
    x <- structure(list(values = as.double(1:6)), class = "rws_grid")
    stopifnot(identical(rws::rws_unserialize(rws::rws_serialize(x)), x$values))
  })
})

test_that("unloading and reloading terra removes and restores its defaults", {
  skip_if_not_installed("terra")

  in_fresh_session({
    methods <- function() rws:::wrapper_registry$methods
    stopifnot(!isNamespaceLoaded("terra"), is.null(methods()$SpatRaster))
    loadNamespace("terra")
    stopifnot(!is.null(methods()$SpatRaster))
    unloadNamespace("terra")
    stopifnot(!isNamespaceLoaded("terra"), is.null(methods()$SpatRaster))
    loadNamespace("terra")
    stopifnot(!is.null(methods()$SpatRaster))
  })
})

test_that("default wrappers work in a fresh session and with terra already loaded", {
  skip_if_not_installed("terra")

  file <- tempfile()
  on.exit(unlink(file))
  raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6)
  rws_write(raster, file)

  in_fresh_session({
    event <- packageEvent("terra", "onLoad")
    setHook(event, function(...) invisible())
    before <- getHook(event)

    loadNamespace("rws")
    stopifnot(!isNamespaceLoaded("terra"))
    packed <- rws::rws_read(file, unwrap = FALSE)
    stopifnot(!isNamespaceLoaded("terra"))
    x <- rws::rws_read(file)
    stopifnot(isNamespaceLoaded("terra"))
    stopifnot(identical(terra::values(terra::unwrap(packed)), terra::values(x)))

    unloadNamespace("rws")
    stopifnot(identical(getHook(event), before))
    y <- rws::rws_unserialize(rws::rws_serialize(x))
    stopifnot(sum(terra::values(y)) == 21)
  }, file)
})

test_that("a workspace of objects from many packages is saved and loaded whole", {
  skip_if_not_installed("ggplot2")
  skip_if_not_installed("sf")
  skip_if_not_installed("SummarizedExperiment")

  # Made in the workspace, as a session's objects are made in the global
  # environment, so that the plot and the formula of the fit hold it and
  # not this test's frame. Its parent is one that is written by name.
  workspace <- new.env(parent = globalenv())
  evalq(envir = workspace, {
    data <- sf::st_read(system.file("shape/nc.shp", package = "sf"), quiet = TRUE)
    plot <- ggplot2::ggplot(data) + ggplot2::geom_sf(ggplot2::aes(fill = AREA))
    fit <- lm(BIR74 ~ AREA + PERIMETER, data = data)
    experiment <- SummarizedExperiment::SummarizedExperiment(
      assays = list(births = as.matrix(sf::st_drop_geometry(data)[c("BIR74", "BIR79")]))
    )
  })

  for (compress in c(FALSE, TRUE)) {
    path <- tempfile()
    rws_save(path, workspace, compress = compress)

    out <- new.env(parent = globalenv())
    rws_load(path, out)
    unlink(path)

    expect_setequal(names(out), names(workspace))
    for (name in names(workspace))
      expect_serialized_alike(out[[name]], workspace[[name]])

    # what was made in the workspace holds the one that was loaded into
    expect_true(same_object(out$plot$plot_env, out))
    expect_true(same_object(environment(formula(out$fit)), out))

    # the plot and the fit each hold the data, which is written once
    expect_true(same_object(out$plot$data$AREA, out$data$AREA))
    expect_true(same_object(out$fit$model$AREA, out$data$AREA))
  }
})
