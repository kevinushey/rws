# Read the frozen inputs even if a later writer chooses a different
# encoding. See tools/write-format-fixtures.R for how they were captured.
source("fixtures/v1/values.R", local = TRUE)

v1_path <- function(name) {
  file.path("fixtures", "v1", paste0(name, ".rws"))
}

v1_objects <- function(name) {
  file <- v1_path(name)
  bytes <- readBin(file, "raw", file.size(file))
  list(rws_read(file), rws_unserialize(bytes))
}

test_that("the version 1 baseline matches its manifest", {
  dir <- "fixtures/v1"
  manifest <- read.delim(file.path(dir, "manifest.tsv"), stringsAsFactors = FALSE)
  expect_setequal(list.files(dir, pattern = "[.]rws$"), manifest$file)
  files <- file.path(dir, manifest$file)
  changed <- manifest$file[tools::md5sum(files) != manifest$md5]
  if (length(changed))
    stop("changed fixtures: ", paste(changed, collapse = ", "))

  # All 19 extension bits and seven header flags in the initial snapshot.
  # Bytes 10-13 contain the little-endian version word, byte 14 the flags.
  initial <- files[manifest$writer == "afe854b"]
  headers <- lapply(initial, function(file) readBin(file, "raw", 14L)[10:14])
  expect_identical(Reduce(`|`, headers), as.raw(c(1, 0xff, 0xef, 0x0f, 0x7f)))
})

test_that("version 1 objects retain their values, sharing and cycles", {
  for (out in v1_objects("objects")) {
    expect_identical(out$v, c(1L, NA_integer_, -3L))
    expect_true(same_object(out$v, out$again))
    expect_identical(out$copy, out$v)
    expect_false(same_object(out$v, out$copy))
    expect_true(same_object(out$v, out$env$v))
    expect_identical(out$env$self, out$env)
    expect_identical(parent.env(out$env), baseenv())

    # Inspect sharing before identical() can make a private copy.
    expect_true(same_object(altrep_data1(out$labelled), out$data))
    expect_identical(out$data, rep(c(1, 2, 3), 100L))
    expect_identical(out$labelled, structure(out$data, note = "shared data"))
    expect_identical(out$logical, c(TRUE, NA, FALSE))
    expected <- c(0, -0, NA_real_, v1_nan, -Inf, Inf)
    expect_identical(writeBin(out$real, raw()), writeBin(expected, raw()))
    expect_identical(out$complex, c(1+2i, NA_complex_))
    expect_identical(out$raw, as.raw(0:255))
    expect_identical(out$strings, c("", NA_character_, intToUtf8(233), "abc", "abc"))
    expect_identical(Encoding(out$strings[3]), "UTF-8")
    expect_identical(out$call, quote(f(, x = 2L)))
    expect_identical(out$expr, expression(x + 1))
    expect_identical(out$builtin, sum)
    expect_identical(out$sequence, 1:10000)
    expect_identical(out$factor, factor(c("b", NA, "a"), levels = c("a", "b")))
  }
})

test_that("version 1 workspace references resolve to the load environment", {
  e <- new.env(parent = baseenv())
  loaded <- rws_load(v1_path("workspace"), e)
  expect_identical(loaded, c("active", "add", "lazy", "offset", "self", "x", "y"))
  expect_identical(e$self, e)
  expect_identical(environment(e$add), e)
  expect_true(bindingIsLocked("x", e))
  expect_true(bindingIsActive("active", e))
  expect_true(same_object(e$x, e$y))
  expect_identical(e$x, rep(c(3L, 1L, NA_integer_), 4096L))
  expect_identical(substitute(lazy, e), quote(add(10L)))
  e$offset <- 8L
  expect_identical(e$add(1L), 9L)
  expect_identical(e$active, 16L)
  expect_identical(e$lazy, 18L)
  e$offset <- 9L
  expect_identical(e$lazy, 18L)
  expect_identical(e$active, 18L)
})

test_that("version 1 restores attribute order, sharing and the object bit", {
  for (out in v1_objects("attributes")) {
    m <- out[[1L]]
    expect_identical(names(attributes(m)), c("dimnames", "comment", "dim"))
    expect_identical(as.vector(m), c(1L, 2L))
    expect_identical(dim(m), 2L)
    expect_identical(attr(m, "comment"), 7L)
    expect_identical(dimnames(m), list(c("a", "b")))
    expect_true(same_object(dimnames(m), out[[2L]]))

    # The object bit can be set without a class, or clear despite one.
    expect_null(attr(out[[3L]], "class"))
    expect_true(is.object(out[[3L]]))
    expect_identical(attr(out[[4L]], "class"), "rws_test")
    expect_false(is.object(out[[4L]]))
    expect_true(isS4(out[[4L]]))
  }
})

test_that("version 1 keeps shadowed bindings, frame cells and promise state", {
  e <- new.env(parent = baseenv())
  loaded <- rws_load(v1_path("bindings"), e)
  expect_identical(loaded, c("frame", "lazy", "ready", "x", "x"))
  expect_identical(e$x, 1L)
  rm(x, envir = e)
  expect_identical(e$x, 2L)
  expect_identical(as.list(e$frame), list(y = 3L, y = 4L))
  expect_warning(value <- e$lazy, "restarting interrupted promise evaluation")
  expect_identical(value, 42L)
  expect_silent(e$lazy)
})

test_that("a version 1 wrapper reconstructs one object for both references", {
  unwrap <- function(x) list(value = x, square = x^2)
  rws_register_wrapper("v1_square", identity, unwrap)
  on.exit(rws_unregister_wrapper("v1_square"))
  for (out in v1_objects("wrapper")) {
    expect_identical(out[[1L]], list(value = 7L, square = 49))
    expect_true(same_object(out[[1L]], out[[2L]]))
  }
})

test_that("version 1 reads a large payload from the extended history", {
  header <- readBin(v1_path("payload-window"), "raw", 14L)
  expect_identical(header[13L] & as.raw(0x10), as.raw(0x10))
  expect_identical(header[14L] & as.raw(0xa0), as.raw(0xa0))
  expected <- v1_payload_window()
  for (out in v1_objects("payload-window")) {
    expect_identical(out, expected)
    expect_false(same_object(out[[2L]], out[[3L]]))
    expect_true(same_object(out[[2L]], out[[4L]]))
  }
})

test_that("version 1 payload references keep separate vectors distinct", {
  expected <- v1_payloads()
  for (out in v1_objects("payloads")) {
    expect_identical(out, expected)
    expect_true(same_object(out[[3L]], out[[4L]]))
    expect_false(same_object(out[[3L]], out[[5L]]))
    expect_false(same_object(out[[1L]][[17L]], out[[6L]]))
  }
})

check_v1 <- function(name, expected) {
  test_that(paste("version 1 restores", name), {
    for (out in v1_objects(name))
      expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  })
}

test_that("version 1 vector chunks preserve shifted data and aliases", {
  header <- readBin(v1_path("vector-chunks"), "raw", 14L)
  expect_identical(header[13L] & as.raw(32), as.raw(32))
  for (out in v1_objects("vector-chunks")) {
    expect_identical(out, v1_vector_chunks())
    expect_true(same_object(out[[1L]], out[[4L]]))
    expect_true(same_object(out[[2L]], out[[3L]]))
    expect_false(same_object(out[[1L]], out[[2L]]))
  }
})

check_v1("filters", v1_filters())
check_v1("records", v1_records())
check_v1("columns", v1_columns())

test_that("version 1 restores row selections and independent columns", {
  header <- readBin(v1_path("row-maps"), "raw", 14L)
  expect_identical(header[13L] & as.raw(64), as.raw(64))
  for (out in v1_objects("row-maps")) {
    expect_identical(out, v1_row_maps())
    expect_true(same_object(out[[2]]$id, out[[4]]))
    expect_true(same_object(out[[3]]$value, out[[5]]))
    expect_false(same_object(out[[1]]$id, out[[2]]$id))
    expect_false(same_object(out[[2]]$value, out[[3]]$value))
  }
})

check_v1("ordered", v1_ordered())
check_v1("text", v1_text())
check_v1("strings", v1_strings())
check_v1("wide", v1_wide())
check_v1("doubles", v1_doubles())

test_that("version 1 reuses a mask across widths and preserves sharing", {
  header <- readBin(v1_path("masks"), "raw", 14L)
  expect_identical(header[12] & as.raw(0x10), as.raw(0x10))
  expected <- v1_masks()
  for (out in v1_objects("masks")) {
    expect_true(same_object(out[[2L]], out[[3L]]))
    expect_false(same_object(out[[2L]], out[[4L]]))
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE))
  }
})

if (packs_decimals()) {
  check_v1("decimals", v1_decimals())
} else {
  test_that("version 1 decimals require exact arithmetic", {
    expect_error(rws_read(v1_path("decimals")), "cannot be read exactly")
  })
}
