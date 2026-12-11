test_that("symbols and calls round-trip", {
  expect_roundtrip(quote(x))
  expect_roundtrip(quote(f(x, y = 2, ...)))
  expect_roundtrip(quote(x[1, ]))
  expect_roundtrip(quote(function(a, b = a + 1) NULL))
  expect_roundtrip(pairlist(a = 1, 2, b = "c"))
  expect_roundtrip(formals(function(x, y = 2, ...) NULL))
})

test_that("calls with attributes round-trip", {
  expect_roundtrip(structure(quote(f(x)), class = "custom", note = "a"))

  formula <- y ~ x + z
  environment(formula) <- globalenv()
  expect_roundtrip(formula)
})

test_that("pairlists with calls past the first cell round-trip", {
  expect_roundtrip(cons(1, cons(2, cons(quote(f), NULL, call = TRUE), call = TRUE)))
})

test_that("dotted pairs round-trip", {
  # identical() cannot compare lists that do not end in NULL
  x <- cons(1, 2)
  expect_identical(serialize(roundtrip(x), NULL), serialize(x, NULL))

  x <- cons(quote(f), cons(1, "tail"), call = TRUE)
  expect_identical(serialize(roundtrip(x), NULL), serialize(x, NULL))
})

test_that("long pairlists do not recurse", {
  x <- as.pairlist(as.list(seq_len(1e5)))
  expect_roundtrip(x)
})

test_that("closures round-trip", {
  f <- global_fn(function(x, y = 2, ...) {
    z <- x + y
    z * 2
  })

  g <- roundtrip(f)
  expect_identical(g, f)
  expect_identical(g(1), 6)
})

test_that("closures keep their attributes and source references", {
  f <- eval(parse(text = "function(x) {\n  x + 1  # comment\n}", keep.source = TRUE))
  environment(f) <- globalenv()
  attr(f, "note") <- "a"

  g <- roundtrip(f)
  expect_identical(attr(g, "note"), "a")
  expect_identical(as.character(attr(g, "srcref")), as.character(attr(f, "srcref")))
  expect_identical(g(1), 2)
})

test_that("compiled closures round-trip", {
  f <- compiler::cmpfun(global_fn(function(x) {
    total <- 0
    for (i in seq_len(x))
      total <- total + i
    total
  }))

  g <- roundtrip(f)
  expect_identical(g, f)
  expect_identical(g(10), 55)
})

test_that("primitives round-trip", {
  expect_roundtrip(sum)
  expect_roundtrip(`if`)
  expect_roundtrip(`[`)
  expect_roundtrip(list(sum, `+`, sum))
})

test_that("functions from packages keep their namespace", {
  expect_roundtrip(stats::sd)
  expect_true(same_object(environment(roundtrip(stats::sd)), asNamespace("stats")))
})
