# The name of the session's native encoding goes into every header, and
# says how the strings without a mark are to be read. R is the one that
# knows it, and the library has to say what R says without asking R for it
# each time.

test_that("an unsupported native encoding warns once for all strings", {
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  strings <- c("caf\u00e9", "na\u00efve", "\u00e0 la", "r\u00e9sum\u00e9")
  Encoding(strings) <- "unknown"

  bytes <- rws_serialize(strings, "none")
  at <- grepRaw("UTF-8", bytes, fixed = TRUE)
  skip_if(length(at) != 1L, "header does not name UTF-8")
  bytes[at:(at + 4L)] <- charToRaw("XXXXX")

  warnings <- character()
  restored <- withCallingHandlers(rws_unserialize(redigest(bytes)), warning = function(w) {
    warnings <<- c(warnings, conditionMessage(w))
    invokeRestart("muffleWarning")
  })

  expect_identical(restored, strings)
  expect_length(warnings, 3L)
  expect_identical(warnings[3L], "rws: strings not representable in native encoding will not be translated")
})

test_that("a header names the encoding that R's serialization names, as the locale changes", {
  initial <- Sys.getlocale("LC_CTYPE")
  on.exit(Sys.setlocale("LC_CTYPE", initial))

  # or the same name would be compared with itself throughout
  skip_if(is.null(locale_of_another_encoding()), "no locale with another encoding")

  # twice around, so that each locale is come back to, and then the one
  # that the session started in
  locales <- usable_locales()
  for (locale in c(locales, locales, initial)) {
    Sys.setlocale("LC_CTYPE", locale)
    expect_encoding_as_r()
  }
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
  skip_if_not(c_locale_is_r_locale(other), "C code of the package does not set the locale that R reads")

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

  # R looks while the locale is another one, and the locale is back to
  # what it was before anything is written or read
  c_setlocale(other)
  r_checks_locale()
  c_setlocale(initial)
  expect_false(identical(r_encoding(), before))
  expect_encoding_as_r()
  expect_read_as_r(bytes, r_bytes)
})

test_that("a caller without room for the name gets none, and the next one gets the name", {
  name <- r_encoding()
  skip_if(name == "", "R has no name for the encoding of this locale")

  expect_identical(native_encoding(), name)
  expect_identical(native_encoding(nchar(name)), "")
  expect_identical(native_encoding(), name)

  # and when that caller is the first to ask after a change of locale
  initial <- Sys.getlocale("LC_CTYPE")
  other <- locale_of_another_encoding()
  skip_if(is.null(other), "no locale with another encoding")
  on.exit(Sys.setlocale("LC_CTYPE", initial))

  Sys.setlocale("LC_CTYPE", other)
  expect_identical(native_encoding(1L), "")
  expect_identical(native_encoding(), r_encoding())
  expect_encoding_as_r()
})

test_that("R is not asked for the encoding of a session that it takes to be in UTF-8", {
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  skip_if_not(capabilities("profmem"), "R was built without memory profiling")

  # The library does without the variable of R's that says so, and asks R
  # instead. Every version of R that it runs under has the variable, and
  # this failing is how one that no longer does is found out.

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

  # nor after the session has been in another encoding
  Sys.setlocale("LC_CTYPE", other)
  expect_encoding_as_r()
  Sys.setlocale("LC_CTYPE", initial)

  expect_identical(large_allocations(rws_serialize(x)), numeric())
  expect_identical(large_allocations(rws_unserialize(bytes)), numeric())
})

test_that("a change of locale on Windows never selects a different file", {
  skip_if_not(.Platform$OS.type == "windows")
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  skip_if_not(isTRUE(l10n_info()[["system.codepage"]] == 65001))
  initial <- Sys.getlocale("LC_CTYPE")
  dir <- tempfile()
  dir.create(dir)
  old <- setwd(dir)
  on.exit({
    Sys.setlocale("LC_CTYPE", initial)
    setwd(old)
    unlink(dir, recursive = TRUE)
  })

  # c3 a9 spells the first name in UTF-8 and the second in Windows-1252.
  first <- "\u00e9.rws"
  second <- "\u00c3\u00a9.rws"
  rws_write("first", first)
  rws_write("second", second)
  expect_identical(rws_read(second), "second")

  suppressWarnings(Sys.setlocale("LC_CTYPE", "English_United States.1252"))
  skip_if_not(isTRUE(l10n_info()[["codepage"]] == 1252))
  native <- iconv(second, from = "UTF-8", mark = FALSE)
  expect_identical(charToRaw(native), charToRaw(first))
  expect_error(rws_read(second), "code page")
  expect_s3_class(tryCatch(rws_read(second), error = identity), "rws_io_error")
  expect_error(rws_info(native), "code page")
  expect_error(rws_write("new", native), "code page")
  expect_error(rws_save(second, new.env()), "code page")
  expect_error(rws_load(second, new.env()), "code page")
  rws_write("ascii", "ascii.rws")
  expect_identical(rws_read("ascii.rws"), "ascii")

  Sys.setlocale("LC_CTYPE", initial)
  expect_identical(rws_read(first), "first")
  expect_identical(rws_read(second), "second")
})

test_that("an unrepresentable path never opens its escaped spelling", {
  skip_if(.Platform$OS.type == "windows")
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  initial <- Sys.getlocale("LC_CTYPE")
  dir <- tempfile()
  dir.create(dir)
  old <- setwd(dir)
  on.exit({
    Sys.setlocale("LC_CTYPE", initial)
    setwd(old)
    unlink(dir, recursive = TRUE)
  })

  path <- "\u00e9.rws"
  escaped <- "<U+00E9>.rws"
  rws_write("first", path)
  rws_write("second", escaped)
  accented <- iconv(path, "UTF-8", "latin1")
  expect_identical(rws_read(accented), "first")

  # R interprets the Latin-1 mark as Windows-1252.
  euro <- "\u20ac.rws"
  latin1 <- iconv(euro, "UTF-8", "CP1252")
  Encoding(latin1) <- "latin1"
  if (identical(enc2utf8(latin1), euro)) {
    rws_write("euro", euro)
    expect_identical(rws_read(latin1), "euro")
  }

  skip_if_not(nzchar(Sys.setlocale("LC_CTYPE", "C")))
  native <- iconv(path, "UTF-8", "")
  skip_if(!is.na(native) && identical(iconv(native, to = "UTF-8"), path))
  expect_error(rws_read(path), "native encoding")
  expect_s3_class(tryCatch(rws_read(path), error = identity), "rws_error")
  expect_error(rws_write("new", path), "native encoding")
  expect_error(rws_write("new", accented), "native encoding")
  expect_error(rws_load(path, new.env()), "native encoding")
  expect_error(rws_save(path, new.env()), "native encoding")

  Sys.setlocale("LC_CTYPE", initial)
  expect_identical(rws_read(path), "first")
  expect_identical(rws_read(escaped), "second")
})

test_that("a converter that silently substitutes a character cannot redirect a write", {
  # Some converters substitute a similar character instead of returning
  # NA. Simulate this locally, independent of the installed locales.
  dir <- tempfile()
  dir.create(dir)
  old <- setwd(dir)
  on.exit({
    setwd(old)
    unlink(dir, recursive = TRUE)
  })

  other <- "e.rws"
  rws_write("first", other)
  convert <- function(x, from = "", ...) {
    if (from %in% c("UTF-8", "CP1252"))
      return(other)
    iconv(x, from, ...)
  }

  path <- rws:::rws_path
  write <- rws_write
  env <- new.env(parent = environment(path))
  environment(path) <- env
  environment(write) <- env
  env$iconv <- convert
  env$rws_path <- path
  filename <- "\u00e9.rws"
  for (file in list(filename, iconv(filename, "UTF-8", "latin1"))) {
    expect_error(write("second", file), "native encoding")
    expect_identical(rws_read(other), "first")
  }
})
