# The name of the session's native encoding goes into every header, and
# says how the strings without a mark are to be read. R is the one that
# knows it, and what the library keeps of it between calls has to stay
# what R says.

test_that("a header names the encoding that R's serialization names, as the locale changes", {
  initial <- Sys.getlocale("LC_CTYPE")
  on.exit(Sys.setlocale("LC_CTYPE", initial))

  locales <- usable_locales()
  skip_if(length(locales) < 2L, "fewer than two locales to change between")

  # twice around, so that each locale is come back to, and then the one
  # that the session started in
  seen <- character()
  for (locale in c(locales, locales, initial)) {
    Sys.setlocale("LC_CTYPE", locale)
    expect_encoding_as_r()
    seen <- c(seen, r_encoding())
  }

  # or the same name would have been compared with itself throughout
  expect_gt(length(unique(seen)), 1)
})

test_that("strings without a mark are read as R reads them, each time the locale changes", {
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  initial <- Sys.getlocale("LC_CTYPE")
  on.exit(Sys.setlocale("LC_CTYPE", initial))

  # as readLines() would give them: UTF-8 text with no mark; the second
  # string has a character that Latin-1 lacks
  utf8 <- c("caf\xc3\xa9", "\xe4\xb8\xad", "ascii")
  from_utf8 <- rws_serialize(utf8)
  from_utf8_r <- serialize(utf8, NULL)

  skip_if_not(set_latin1_locale())
  latin1_locale <- Sys.getlocale("LC_CTYPE")
  latin1 <- c("caf\xe9", "ascii")
  from_latin1 <- rws_serialize(latin1)
  from_latin1_r <- serialize(latin1, NULL)

  for (locale in c(latin1_locale, initial, "C", latin1_locale, initial)) {
    Sys.setlocale("LC_CTYPE", locale)
    expect_read_as_r(from_utf8, from_utf8_r)
    expect_read_as_r(from_latin1, from_latin1_r)
  }
})

test_that("the encoding is the one R goes by when C code changes the locale without R", {
  initial <- Sys.getlocale("LC_CTYPE")
  other <- locale_of_another_encoding()
  skip_if(is.null(other), "no locale with another encoding")

  on.exit({
    c_setlocale(initial)
    Sys.setlocale("LC_CTYPE", initial)
  })

  strings <- c("caf\xc3\xa9", "ascii")
  Encoding(strings) <- "unknown"
  bytes <- rws_serialize(strings)
  r_bytes <- serialize(strings, NULL)

  before <- r_encoding()
  expect_encoding_as_r()

  # R goes by the locale before
  expect_true(c_setlocale(other))
  expect_identical(r_encoding(), before)
  expect_encoding_as_r()
  expect_read_as_r(bytes, r_bytes)

  # until it looks, and nothing but its answer says that it did
  r_checks_locale()
  expect_false(identical(r_encoding(), before))
  expect_encoding_as_r()
  expect_read_as_r(bytes, r_bytes)

  # and the same on the way back
  expect_true(c_setlocale(initial))
  expect_false(identical(r_encoding(), before))
  expect_encoding_as_r()
  expect_read_as_r(bytes, r_bytes)

  r_checks_locale()
  expect_identical(r_encoding(), before)
  expect_encoding_as_r()
  expect_read_as_r(bytes, r_bytes)
})

test_that("the encoding is the one R goes by when a thread is given a locale of its own", {
  initial <- Sys.getlocale("LC_CTYPE")
  other <- locale_of_another_encoding()
  skip_if(is.null(other), "no locale with another encoding")
  skip_if_not(c_uselocale(other), "a thread cannot be given a locale here")

  on.exit({
    c_uselocale(NULL)
    Sys.setlocale("LC_CTYPE", initial)
  })

  # the locale that setlocale() reports stays what it was all along
  before <- r_encoding()
  expect_identical(Sys.getlocale("LC_CTYPE"), initial)
  expect_encoding_as_r()

  r_checks_locale()
  expect_false(identical(r_encoding(), before))
  expect_identical(Sys.getlocale("LC_CTYPE"), initial)
  expect_encoding_as_r()

  expect_true(c_uselocale(NULL))
  expect_false(identical(r_encoding(), before))
  expect_encoding_as_r()

  r_checks_locale()
  expect_identical(r_encoding(), before)
  expect_encoding_as_r()
})

test_that("a name that a caller has no room for is not kept in place of the name", {
  name <- r_encoding()
  skip_if(name == "", "R has no name for the encoding of this locale")

  expect_identical(native_encoding(), name)
  expect_identical(native_encoding(nchar(name)), "")
  expect_identical(native_encoding(), name)

  # nor when that caller is the first to ask after a change of locale
  initial <- Sys.getlocale("LC_CTYPE")
  other <- locale_of_another_encoding()
  skip_if(is.null(other), "no locale with another encoding")
  on.exit(Sys.setlocale("LC_CTYPE", initial))

  Sys.setlocale("LC_CTYPE", other)
  expect_identical(native_encoding(1L), "")
  expect_identical(native_encoding(), r_encoding())
  expect_encoding_as_r()
})

test_that("R is asked for the encoding once for as long as the locale stays as it is", {
  skip_if_not(keeps_native_encoding(), "this build asks R for the encoding every time")
  skip_if_not(capabilities("profmem"), "R was built without memory profiling")

  # asking takes the serialization of an object, for which R allocates a
  # table of the objects it has seen
  x <- 1
  bytes <- rws_serialize(x)

  # often enough for R to have compiled what is called, which allocates
  for (i in 1:10)
    rws_unserialize(rws_serialize(x))

  expect_identical(large_allocations(rws_serialize(x)), numeric())
  expect_identical(large_allocations(rws_unserialize(bytes)), numeric())

  initial <- Sys.getlocale("LC_CTYPE")
  other <- locale_of_another_encoding()
  skip_if(is.null(other), "no locale with another encoding")
  on.exit(Sys.setlocale("LC_CTYPE", initial))

  # once more in another locale, and once more after coming back
  for (locale in c(other, initial)) {
    Sys.setlocale("LC_CTYPE", locale)
    expect_length(large_allocations(rws_serialize(x)), 1L)
    expect_identical(large_allocations(rws_serialize(x)), numeric())
    expect_identical(large_allocations(rws_unserialize(bytes)), numeric())
  }
})
