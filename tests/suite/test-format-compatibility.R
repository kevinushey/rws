# Read the frozen inputs even if a later writer chooses a different
# encoding. See tools/write-format-fixtures.R for how they were captured.
source("fixtures/values.R", local = TRUE)

fixture_dir <- file.path("fixtures", "v2")
fixture_path <- function(name) file.path(fixture_dir, paste0(name, ".rws"))

# Read the bitmap independently of the current writer.
fixture_header <- function(file) {
  bytes <- readBin(file, "raw", 11L + 255L)
  expect_identical(bytes[10], as.raw(2))
  bytes[seq_len(bitmap_end(bytes))]
}

read_fixture <- function(name) {
  file <- fixture_path(name)
  bytes <- readBin(file, "raw", file.size(file))
  list(rws_read(file), rws_unserialize(bytes))
}

test_that("version 2 fixtures match their manifest and cover all features", {
  manifest <- read.delim(file.path(fixture_dir, "manifest.tsv"), stringsAsFactors = FALSE)
  expect_setequal(list.files(fixture_dir, pattern = "[.]rws$"), manifest$file)
  files <- file.path(fixture_dir, manifest$file)
  changed <- manifest$file[tools::md5sum(files) != manifest$md5]
  if (length(changed))
    stop("changed fixtures: ", paste(changed, collapse = ", "))

  # New features need permanent examples. Earlier bitmaps can be shorter.
  known <- .Call(rws:::r_rws_format_features)
  covered <- raw(length(known))
  for (file in files) {
    header <- fixture_header(file)
    bits <- header[flags_byte:bitmap_end(header)]
    i <- seq_along(bits)
    covered[i] <- covered[i] | bits
  }
  expect_identical(covered, known)
  # a new feature takes the next bit, so that none are skipped
  expect_identical(sort(unname(feature_bits)), seq_along(feature_bits) - 1L)
  expect_identical(which(as.logical(rawToBits(known))) - 1L, sort(unname(feature_bits)))
})

# The first byte of each prediction, column or float32 payload selects a
# method. The header alone cannot tell us which of a family's methods we
# decoded.
test_that("version 2 fixtures cover every block codec, filter and payload method", {
  methods <- predictions <- columns <- float32 <- integer()
  for (file in list.files(fixture_dir, pattern = "[.]rws$", full.names = TRUE)) {
    bytes <- readBin(file, "raw", file.size(file))
    if (!has_feature(bytes, "blocks"))
      next

    blocks <- written_blocks(bytes)
    methods <- c(methods, blocks$method)
    payload_methods <- function(filter) as.integer(bytes[blocks$payload[blocks$filter == filter]])
    predictions <- c(predictions, payload_methods("predict"))
    columns <- c(columns, payload_methods("column"))
    float32 <- c(float32, payload_methods("float32"))
  }
  expect_setequal(methods %% 16L, 0:6)  # Codecs, including the extended filter escape
  expect_setequal(methods %/% 16L, 0:15)
  expect_setequal(methods[methods %% 16L == 2L], c(0x02L, 0x12L, 0x22L, 0x32L, 0x42L))
  expect_setequal(predictions, 0:6) # Predictors, ordered differences and decimal prediction
  # The high nibble is what a derived block predicts for a missing term.
  expect_setequal(columns %% 16L, 0:13)  # Column transforms 0..3 and derived columns 4..13
  expect_setequal(columns %/% 16L, 0:3)
  expect_setequal(float32, 0:3)     # Keys, their differences, those a stride back, and a lattice
})

test_that("numeric runs retain every bit at both widths", {
  expected <- lapply(fixture_runs(), writeBin, raw())
  for (out in read_fixture("runs"))
    expect_identical(lapply(out, writeBin, raw()), expected)
})

test_that("objects retain their values, sharing and cycles", {
  for (out in read_fixture("objects")) {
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
    expected <- c(0, fixture_negative_zero, NA_real_, fixture_nan, -Inf, Inf)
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

test_that("workspace references resolve to the load environment", {
  e <- new.env(parent = baseenv())
  loaded <- rws_load(fixture_path("workspace"), e)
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

test_that("restores attribute order, sharing and the object bit", {
  for (out in read_fixture("attributes")) {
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

test_that("keeps shadowed bindings, frame cells and promise state", {
  e <- new.env(parent = baseenv())
  loaded <- rws_load(fixture_path("bindings"), e)
  expect_identical(loaded, c("frame", "lazy", "ready", "x", "x"))
  expect_identical(e$x, 1L)
  rm(x, envir = e)
  expect_identical(e$x, 2L)
  expect_identical(as.list(e$frame), list(y = 3L, y = 4L))
  expect_warning(value <- e$lazy, "restarting interrupted promise evaluation")
  expect_identical(value, 42L)
  expect_silent(e$lazy)
})

test_that("wrapper reconstructs one object for both references", {
  unwrap <- function(x) list(value = x, square = x^2)
  set_wrapper(fixture_wrapper_class, identity, unwrap)
  for (out in read_fixture("wrapper")) {
    expect_identical(out[[1L]], list(value = 7L, square = 49))
    expect_true(same_object(out[[1L]], out[[2L]]))
  }
})

test_that("a wrapper reached from inside the list it wraps wraps a twin of the list", {
  # The twin is complete when the wrapper is read, so an R before 4.4.0,
  # which has no wrappers for lists, reads the wrapper as a copy of it.
  for (out in read_fixture("list-wrapper")) {
    wrapped <- out[[1L]]$wrapped
    # before anything reads the data, which from R 4.6.2 on can detach it
    expect_identical(is_altrep(wrapped), getRversion() >= "4.4.0")
    if (is_altrep(wrapped))
      expect_false(same_object(altrep_data1(wrapped), out))

    expect_length(wrapped, 3L)
    expect_true(same_object(wrapped[[1L]], out[[1L]]))
    expect_identical(unclass(wrapped)[2:3], list(1, 2))
  }
})

test_that("reads slot 16 and a payload over 1 MiB", {
  header <- fixture_header(fixture_path("payload-window"))
  expect_true(has_feature(header, "payloads"))
  expected <- fixture_payload_window()
  for (out in read_fixture("payload-window")) {
    expect_identical(out, expected)
    expect_false(same_object(out[[2L]], out[[3L]]))
    expect_true(same_object(out[[2L]], out[[4L]]))
  }
})

test_that("payload references keep separate vectors distinct", {
  expected <- fixture_payloads()
  for (out in read_fixture("payloads")) {
    expect_identical(out, expected)
    expect_true(same_object(out[[3L]], out[[4L]]))
    expect_false(same_object(out[[3L]], out[[5L]]))
    expect_false(same_object(out[[1L]][[17L]], out[[6L]]))
  }
})

test_that("hex blocks keep the original digits, punctuation, references and exceptions", {
  header <- fixture_header(fixture_path("hex"))
  expect_true(has_feature(header, "hex"))
  for (out in read_fixture("hex"))
    expect_identical(out, fixture_hex())
})

# The values expected of the fixtures below must not depend on the C
# library, whose sqrt() is a place off under R before 4.6 on Windows for
# the first argument here (#627). The stand-ins are off for every one.
test_that("the square roots of expected values are the nearest doubles, whatever sqrt() gives", {
  x <- c(53898.25, fixture_keys() + 0.5)
  expected <- fixture_sqrt(x)
  expect_identical(
    writeBin(expected[1L], raw(), endian = "big"),
    as.raw(c(0x40, 0x6d, 0x05, 0x1e, 0x71, 0xdc, 0x63, 0x57))
  )

  for (scale in c(1 + 2^-52, 1 - 2^-53)) {
    stand_in <- function(x) base::sqrt(x) * scale
    expect_false(any(stand_in(x) == base::sqrt(x)))

    off <- fixture_sqrt
    environment(off) <- list2env(list(sqrt = stand_in), parent = environment(off))
    expect_identical(off(x), expected)
  }
})

check_fixture <- function(name, expected) {
  test_that(paste("restores", name), {
    for (out in read_fixture(name))
      expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
  })
}

check_fixture("filters", fixture_filters())
check_fixture("records", fixture_records())

test_that("adjacent columns preserve missing values and changes across the signed range", {
  expect_true(has_feature(fixture_header(fixture_path("adjacent")), "adjacent"))
  for (out in read_fixture("adjacent"))
    expect_identical(out, fixture_adjacent())
})
check_fixture("columns", fixture_columns())
check_fixture("radix", fixture_radix())

test_that("lookup uses the oldest slot and shifts keys between dictionary blocks", {
  file <- fixture_path("lookup")
  bytes <- readBin(file, "raw", file.size(file))
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "predict"]
  lookup <- at[bytes[at] == as.raw(3)]
  expect_identical(bytes[lookup + 1L], as.raw(c(20, 1, 2)))

  expected <- fixture_lookup()
  for (out in read_fixture("lookup")) {
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out[[3L]], out[[4L]]))
  }
})

test_that("restores row selections and independent columns", {
  header <- fixture_header(fixture_path("row-maps"))
  expect_true(has_feature(header, "row_maps"))
  for (out in read_fixture("row-maps")) {
    expect_identical(out, fixture_row_maps())
    expect_true(same_object(out[[2]]$id, out[[4]]))
    expect_true(same_object(out[[3]]$value, out[[5]]))
    expect_false(same_object(out[[1]]$id, out[[2]]$id))
    expect_false(same_object(out[[2]]$value, out[[3]]$value))
  }
})

test_that("restores character columns by the rows of their table", {
  header <- fixture_header(fixture_path("string-rows"))
  expect_true(has_feature(header, "string_rows"))
  expect_true(has_feature(header, "dictionaries"))
  expected <- fixture_string_rows()
  for (out in read_fixture("string-rows")) {
    expect_identical(out, expected)
    for (i in 1:4)
      expect_identical(Encoding(out[[i]]$region), Encoding(expected[[i]]$region))
    expect_true(same_object(out[[2]]$code, out[[5]]))
    expect_true(same_object(out[[4]]$region, out[[6]]))
  }
})

test_that("pins the sources of a selection in a full history", {
  header <- fixture_header(fixture_path("row-pins"))
  expect_true(has_feature(header, "row_maps"))
  expect_true(has_feature(header, "row_pins"))
  for (out in read_fixture("row-pins"))
    expect_identical(out, fixture_row_pins())
})

check_fixture("ordered", fixture_ordered())
check_fixture("float32", fixture_float32())
check_fixture("float32-strides", fixture_float32_strides())

test_that("floats on a lattice come back from whole numbers, strides and runs of offsets", {
  bytes <- readBin(fixture_path("float32-lattice"), "raw", file.size(fixture_path("float32-lattice")))
  expect_true(has_feature(bytes, "float32") && has_feature(bytes, "float32_lattice"))
  if (!packs_decimals()) {
    expect_error(rws_read(fixture_path("float32-lattice")), "cannot be read exactly")
    return()
  }

  # The method, the special double, a place, three strides and five runs:
  # the hundredth is a run of its own.
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "float32"]
  expect_identical(as.integer(bytes[at + c(0L, 9L, 10L, 23L)]), c(3L, 1L, 3L, 4L))
  expect_identical(readBin(bytes[at + 11:22], "integer", 3L, endian = "little"), c(1L, 16L, 384L))
  for (out in read_fixture("float32-lattice"))
    expect_true(identical(out, fixture_float32_lattice(), num.eq = FALSE, single.NA = FALSE))
})
check_fixture("text", fixture_text())
check_fixture("strings", fixture_strings())

test_that("a prefix reaches back past a block with a filter", {
  file <- fixture_path("prefix-runs")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "prefix"))

  # The text, the integers and the text again, which names the first.
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter, c("none", "pack", "none"))
  expect_identical(blocks$method[3], 3L)
  expect_identical(readBin(bytes[blocks$payload[3] + 0:3], integer(), 1L), as.integer(blocks$size[1]))

  for (out in read_fixture("prefix-runs"))
    expect_identical(out, fixture_prefix_runs())
})
check_fixture("wide", fixture_wide())
check_fixture("wide-rows", fixture_wide_rows())

test_that("a payload reference is the key of the column after it", {
  file <- fixture_path("reference-columns")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "payloads"))
  expect_true(has_feature(bytes, "columns"))

  # One linear block, from the newest key.
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  expect_identical(bytes[c(at, at + 1L)], as.raw(c(0, 1)))

  expected <- fixture_reference_columns()
  for (out in read_fixture("reference-columns")) {
    expect_identical(out, expected)
    expect_false(same_object(out[[1L]], out[[12L]]))
  }
})

test_that("a payload reference is the newest key of the context history", {
  file <- fixture_path("reference-contexts")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "payloads"))
  expect_true(has_feature(bytes, "contexts"))

  # The table's key, an integer that refers to payload slot 0, and then
  # its value, an integer coded from 4,096 rows of 120 values, a model
  # byte and one context, whose key is 1: that reference. Only the
  # reference has those rows among the newest 24 vectors.
  reference <- as.raw(c(0x8c, rep(255, 9), 1, 0))
  coded <- c(as.raw(c(0x8c, 244, rep(255, 8), 1)), varints(c(4096, 120)), as.raw(c(2, 1, 1)))
  expect_length(grepRaw(c(reference, coded), bytes, fixed = TRUE, all = TRUE), 1L)

  expected <- fixture_reference_contexts()
  for (out in read_fixture("reference-contexts")) {
    expect_identical(out, expected)
    expect_false(same_object(out[[1L]], out[[26L]]$key))
  }
})

test_that("a row dictionary restores vectors as single columns", {
  file <- fixture_path("vector-dictionary")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "matrix_rows"))
  expect_true(has_feature(bytes, "matrix_column"))
  # The matrix marker, then 4,096 rows and one column, for both widths.
  layout <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(4096, 1)))
  expect_length(grepRaw(layout, bytes, fixed = TRUE, all = TRUE), 2L)

  expected <- fixture_vector_dictionary()
  for (out in read_fixture("vector-dictionary")) {
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE))
    expect_true(same_object(out[[1L]], out[[2L]]))
  }
})

test_that("a dictionary reference can add values for just one vector", {
  file <- fixture_path("shared-dictionaries")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "shared_dictionaries"))
  # A single column with zero distinct count, slot zero, then the
  # extension count. The second vector adds nothing, the third adds -pi.
  marker <- c(as.raw(c(254, rep(255, 8), 1)), varints(c(1024, 1, 0, 0)))
  at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE)
  expect_identical(bytes[at + length(marker)], as.raw(0:1))
  for (out in read_fixture("shared-dictionaries"))
    expect_true(identical(out, fixture_shared_dictionaries(), num.eq = FALSE, single.NA = FALSE))
})

test_that("reuses a mask across widths and preserves sharing", {
  header <- fixture_header(fixture_path("masks"))
  expect_true(has_feature(header, "missing_masks"))
  expected <- fixture_masks()
  for (out in read_fixture("masks")) {
    expect_true(same_object(out[[2L]], out[[3L]]))
    expect_false(same_object(out[[2L]], out[[4L]]))
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("changed integer and double blocks restore exact values", {
  expected <- lapply(fixture_changes(), writeBin, raw())
  for (out in read_fixture("changes"))
    expect_identical(lapply(out, writeBin, raw()), expected)
})

test_that("the derived keys past the sixteenth are numbered after the mapped columns", {
  file <- fixture_path("derived-history")
  bytes <- readBin(file, "raw", file.size(file))
  expect_false(has_feature(bytes, "mapped_keys"))
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  expect_identical(bytes[at + 1L], as.raw(c(49, 64)))
})

test_that("quotients divide the older key by the newer and the newer by the older", {
  file <- fixture_path("quotients")
  bytes <- readBin(file, "raw", file.size(file))
  blocks <- written_blocks(bytes)
  at <- blocks$payload[blocks$filter == "column"]
  expect_identical(bytes[at], as.raw(c(10, 10)))
  expect_identical(bytes[at + 1L], as.raw(c(2, 1)))
  expect_identical(bytes[at + 2L], as.raw(c(1, 2)))
})

if (packs_decimals()) {
  check_fixture("derived", fixture_derived())
  check_fixture("sums", fixture_sums())
  check_fixture("decimal-prediction", fixture_decimal_prediction())
  check_fixture("quotients", fixture_quotients())
  check_fixture("missing-terms", fixture_missing_terms())
  check_fixture("mapped-keys", fixture_mapped_keys())
  check_fixture("recycled", fixture_recycled())
  check_fixture("long-keys", fixture_long_keys())
  check_fixture("derived-history", fixture_derived_history())
  check_fixture("decimals", fixture_decimals())
  test_that("dominant integers and doubles retain every bit", {
    expected <- fixture_dominant()
    for (out in read_fixture("dominant")) {
      expect_identical(out[[1L]], expected[[1L]])
      expect_identical(writeBin(out[[2L]], raw()), writeBin(expected[[2L]], raw()))
    }
  })
} else {
  test_that("affine prediction requires exact arithmetic", {
    expect_error(rws_read(fixture_path("derived")), "cannot be read exactly")
  })
  test_that("sums, differences and quotients require exact arithmetic", {
    expect_error(rws_read(fixture_path("sums")), "cannot be read exactly")
    expect_error(rws_read(fixture_path("quotients")), "cannot be read exactly")
    expect_error(rws_read(fixture_path("missing-terms")), "cannot be read exactly")
    expect_error(rws_read(fixture_path("mapped-keys")), "cannot be read exactly")
  })
  test_that("recycled tables require exact arithmetic", {
    expect_error(rws_read(fixture_path("recycled")), "cannot be read exactly")
    expect_error(rws_read(fixture_path("long-keys")), "cannot be read exactly")
  })
  test_that("decimals require exact arithmetic", {
    expect_error(rws_read(fixture_path("decimal-prediction")), "cannot be read exactly")
    expect_error(rws_read(fixture_path("decimals")), "cannot be read exactly")
    # The double replacements use a decimal scale.
    expect_error(rws_read(fixture_path("dominant")), "cannot be read exactly")
  })
}

test_that("places columns back in their original positions", {
  expect_true(has_feature(fixture_header(fixture_path("column-order")), "column_order"))
  for (out in read_fixture("column-order"))
    expect_identical(out, fixture_column_order())
})

test_that("decodes timestamp strings from whole seconds", {
  expect_true(has_feature(fixture_header(fixture_path("timestamps")), "timestamps"))
  for (out in read_fixture("timestamps"))
    expect_identical(out, fixture_timestamps())
})

test_that("decodes date strings from years and days", {
  expect_true(has_feature(fixture_header(fixture_path("dates")), "dates"))
  for (out in read_fixture("dates"))
    expect_identical(out, fixture_dates())
})

test_that("decodes strings of digits from their numbers", {
  expect_true(has_feature(fixture_header(fixture_path("digits")), "digits"))
  for (out in read_fixture("digits"))
    expect_identical(out, fixture_digits())
})

test_that("decodes lists of row numbers from the group of each row", {
  expect_true(has_feature(fixture_header(fixture_path("partitions")), "partitions"))
  for (out in read_fixture("partitions")) {
    expect_identical(out, fixture_partitions())
    expect_true(same_object(out$held[[2L]], out$second))
  }
})

test_that("decodes columns coded from their contexts", {
  header <- fixture_header(fixture_path("contexts"))
  expect_true(has_feature(header, "contexts"))
  expected <- fixture_contexts()
  for (out in read_fixture("contexts")) {
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    expect_identical(Encoding(out$label), Encoding(expected$label))
  }
})

test_that("decodes a coded dictionary of more strings than any other dictionary", {
  header <- fixture_header(fixture_path("large-contexts"))
  expect_true(has_feature(header, "contexts"))
  expect_true(has_feature(header, "large_contexts"))
  expected <- fixture_large_contexts()
  for (out in read_fixture("large-contexts")) {
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    expect_identical(Encoding(out$id), Encoding(expected$id))
  }
})

test_that("decodes columns coded from their steps and differences", {
  header <- fixture_header(fixture_path("context-steps"))
  expect_true(has_feature(header, "derived"))
  expect_true(has_feature(header, "mapped_keys"))
  expect_true(has_feature(header, "contexts"))
  expect_true(has_feature(header, "context_steps"))
  expected <- list(events = fixture_context_steps(), mapped = fixture_mapped_steps())
  for (out in read_fixture("context-steps"))
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
})

test_that("restores rows and columns selected from an earlier matrix", {
  header <- fixture_header(fixture_path("matrix-selections"))
  expect_true(has_feature(header, "matrix_selections"))
  for (out in read_fixture("matrix-selections"))
    expect_true(identical(out, fixture_matrix_selections(), num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
})

test_that("replayed QR matrices require exact arithmetic", {
  skip_if(replays_qr())
  expect_error(rws_read(fixture_path("qr")), "numbers in a form that cannot be read exactly")
})

# What a reader makes of a fixture of replayed matrices: the 'expected'
# ones to the bit, and the one that this platform's BLAS gave where the
# fixture was written, which has the checksum 'md5' and is 'near', this
# platform's, to within rounding.
expect_replayed_fixture <- function(out, expected, near, md5) {
  expect_identical(names(out), c(names(expected), "native"))
  expect_true(identical(out[names(expected)], expected, num.eq = FALSE, single.NA = FALSE))

  scratch <- tempfile()
  writeBin(as.vector(out$native), scratch)
  expect_identical(unname(tools::md5sum(scratch)), md5)
  unlink(scratch)
  expect_identical(dim(out$native), dim(near))
  expect_lt(max(abs(out$native - near)), 1e-9)
}

expect_qr_fixture <- function(out, expected, near) {
  expect_replayed_fixture(out, expected, near, "211b826db139ba809a45cce4a6c26a4b")
}

expect_products_fixture <- function(out) {
  expect_replayed_fixture(out, fixture_products(), fixture_product_native(), "cf2dd8253ce3d638b35f9ed2d1b17cbf")
}

test_that("QR matrices whose steps were fused are read without an fma() that rounds once", {
  skip_if_not(packs_decimals())
  expected <- fixture_qr()
  near <- fixture_qr_native()
  for (machine in c("without_fma", "rounds_twice")) {
    scope_fused_steps(machine)
    for (out in read_fixture("qr"))
      expect_qr_fixture(out, expected, near)
  }

  # where no steps round once, the matrix whose steps were fused is refused,
  # and with it the file
  scope_fused_steps("never_once")
  expect_error(rws_read(fixture_path("qr")), "numbers in a form that cannot be read exactly")
})

test_that("QR matrices are replayed with either rounding, with scales and with a correction", {
  skip_if_not(replays_qr())
  file <- fixture_path("qr")
  bytes <- readBin(file, "raw", file.size(file))

  # The scales of one replay use a one-column dictionary.
  expect_true(has_feature(bytes, "qr"))
  expect_true(has_feature(bytes, "matrix_rows"))
  expect_true(has_feature(bytes, "matrix_column"))

  # The marker, the rows, the columns, the flags and a byte per column:
  # the plain matrix, the one whose last column is written as it is, the
  # two of 1,100 rows with scales, the one of 4,100 rows with scales, and
  # the one that qr() computed, whose steps are fused.
  marker <- c(245, rep(255, 8), 1)
  layouts <- list(
    c(0xcc, 0x08, 5, 0, rep(1, 5)),
    c(0xcc, 0x08, 6, 0, c(1, 1, 1, 1, 1, 0)),
    c(0xcc, 0x08, 5, 2, rep(1, 5)),
    c(0x84, 0x20, 3, 2, rep(1, 3)),
    c(0xcc, 0x08, 4, 1, rep(1, 4))
  )
  counts <- integer()
  for (layout in layouts)
    counts <- c(counts, length(grepRaw(as.raw(c(marker, layout)), bytes, fixed = TRUE, all = TRUE)))
  expect_identical(counts, c(1L, 1L, 2L, 1L, 1L))

  expected <- fixture_qr()
  near <- fixture_qr_native()
  for (out in read_fixture("qr"))
    expect_qr_fixture(out, expected, near)
})

# What reading the fit fixture gave: the fits whose steps values.R takes,
# to the bit, and the one that lm.fit() gave where the fixture was written,
# which is 'near', this platform's, to within rounding.
expect_fit_fixture <- function(out, expected, near) {
  expect_identical(names(out), c(names(expected), "native"))
  expect_true(identical(out[names(expected)], expected, num.eq = FALSE, single.NA = FALSE))

  sums <- c(effects = "3db6b12b952dd73d6bd730fd7fbc52b5", residuals = "6ee68979261a47e45d3b256c3f0dd63e")
  for (name in names(sums)) {
    scratch <- tempfile()
    writeBin(as.vector(out$native[[name]]), scratch)
    expect_identical(unname(tools::md5sum(scratch)), sums[[name]])
    unlink(scratch)
    expect_lt(max(abs(out$native[[name]] - near[[name]])), 1e-9)
  }

  # what no BLAS rounds
  rest <- c("rank", "assign", "df.residual", "y")
  expect_identical(names(out$native), names(near))
  expect_identical(out$native[rest], near[rest])
}

test_that("columns of a model matrix are looked up in the model frame of its fit", {
  header <- fixture_header(fixture_path("qr-lookups"))
  expect_true(has_feature(header, "qr"))
  expect_true(has_feature(header, "qr_lookups"))
  skip_if_not(qr_roundings()[["twice"]])

  expected <- fixture_qr_lookups()
  for (out in read_fixture("qr-lookups")) {
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE))
    expect_identical(Encoding(out$plain$model$shop), Encoding(expected$plain$model$shop))
  }
})

test_that("replayed fit vectors require exact arithmetic", {
  skip_if(replays_qr())
  expect_error(rws_read(fixture_path("fit")), "numbers in a form that cannot be read exactly")
})

test_that("the effects and residuals of fits are replayed with either rounding", {
  skip_if_not(replays_qr())
  header <- fixture_header(fixture_path("fit"))
  expect_true(has_feature(header, "fit"))
  expect_true(has_feature(header, "column_order"))
  expect_true(has_feature(header, "qr"))

  expected <- fixture_fit()
  near <- fixture_fit_native()
  for (out in read_fixture("fit"))
    expect_fit_fixture(out, expected, near)
})

test_that("rows of a replayed fit vector are corrected", {
  skip_if_not(replays_qr())
  header <- fixture_header(fixture_path("fit-corrections"))
  expect_true(has_feature(header, "fit"))
  expect_true(has_feature(header, "fit_corrections"))
  expect_false(has_feature(fixture_header(fixture_path("fit")), "fit_corrections"))

  expected <- fixture_fit_corrected()
  for (out in read_fixture("fit-corrections"))
    expect_true(identical(out, expected, num.eq = FALSE, single.NA = FALSE))
})

test_that("a fit whose steps were fused is read without an fma() that rounds once", {
  skip_if_not(packs_decimals())
  expected <- fixture_fit()
  near <- fixture_fit_native()
  for (machine in c("without_fma", "rounds_twice")) {
    scope_fused_steps(machine)
    for (out in read_fixture("fit"))
      expect_fit_fixture(out, expected, near)
  }

  # where no steps round once, what was fused is refused, and with it the file
  scope_fused_steps("never_once")
  expect_error(rws_read(fixture_path("fit")), "numbers in a form that cannot be read exactly")
})

# What a reader makes of the glm fixture: the fits of fixture_glm() to the
# bit, and the two that glm.fit() computed where the fixture was written,
# whose four vectors are 'near', this platform's, to within what a BLAS
# and a C library round otherwise.
expect_glm_fixture <- function(out, expected, near) {
  expect_identical(names(out), c(names(expected), names(near)))
  expect_true(identical(out[names(expected)], expected, num.eq = FALSE, single.NA = FALSE))

  elements <- c("linear.predictors", "weights", "fitted.values", "residuals")
  checksums <- list(
    logit = c(
      "896a38f6040028cf257cf40eef314e11", "abd0509da5af670903d065d825944f7f",
      "7b7d732752f3e326f959550954bfec0c", "10a146189e6652c4c239aa8a5c6d6f80"
    ),
    counts = c(
      "2b4e575eb39463b91abfea368a970d8a", "f1679520944319d4503a0bb952bbc4b5",
      "f975115a09f0c8e7390a37d7c5784512", "977f76d54e6eb3f18fa5960aef77e23e"
    )
  )
  scratch <- tempfile()
  for (name in names(near)) {
    fit <- out[[name]]
    expect_identical(names(fit), names(near[[name]]))
    expect_identical(fit$y, near[[name]]$y)
    for (i in seq_along(elements)) {
      writeBin(as.vector(fit[[elements[i]]]), scratch)
      expect_identical(unname(tools::md5sum(scratch)), checksums[[name]][i])
      theirs <- near[[name]][[elements[i]]]
      expect_lt(max(abs(fit[[elements[i]]] - theirs) / (1 + abs(theirs))), 1e-6)
    }
  }
  unlink(scratch)
}

test_that("logarithms are read as the C library of the fixture's writer gave them", {
  header <- fixture_header(fixture_path("logarithms"))
  expect_true(has_feature(header, "logarithms"))
  expect_true(has_feature(header, "missing_terms"))
  if (!computes_logarithms()) {
    expect_error(rws_read(fixture_path("logarithms")), "numbers in a form that cannot be read exactly")
    skip("no exact logarithms")
  }

  bytes <- readBin(fixture_path("logarithms"), "raw", file.size(fixture_path("logarithms")))
  blocks <- written_blocks(bytes)
  methods <- as.integer(bytes[blocks$payload[blocks$filter == "column"]])
  expect_identical(bitwAnd(methods, 15L), c(12L, 12L, 12L, 12L, 13L, 13L, 13L))

  sums <- c(
    log = "02e3aa54f9b9b095e6c5f1494cde9285",
    log1p = "a727a4173ad943a8a4cea90be810d56f",
    log2 = "b923f7df252e344cab8a3f19848073a2",
    log10 = "a93d58e88a287928b93fc3c8a3dcf5f4",
    change = "a20130a44dd18480fc793e4eb620c9a8",
    returns = "1890f375e607b620cd0900611077eebf",
    weekly = "4a0ca8bf6c92b7ad926f385a786d9d75"
  )
  keys <- fixture_logarithm_keys()
  near <- fixture_logarithms_native()
  scratch <- tempfile()
  for (out in read_fixture("logarithms")) {
    expect_identical(names(out), c(names(keys), names(sums)))
    expect_true(identical(out[names(keys)], keys, num.eq = FALSE, single.NA = FALSE))
    for (name in names(sums)) {
      writeBin(as.vector(out[[name]]), scratch)
      expect_identical(unname(tools::md5sum(scratch)), sums[[name]])
      expect_identical(dim(out[[name]]), dim(near[[name]]))
      finite <- is.finite(near[[name]])
      expect_identical(is.finite(out[[name]]), finite)
      expect_lt(max(abs(out[[name]] - near[[name]])[finite]), 1e-12)
    }
  }
  unlink(scratch)
})

test_that("the vectors of glm() fits require exact arithmetic", {
  skip_if(computes_glm() && replays_qr())
  expect_error(rws_read(fixture_path("glm")), "numbers in a form that cannot be read exactly")
})

test_that("four vectors of glm() fits are computed from the rest of each fit", {
  skip_if_not(computes_glm() && replays_qr())
  file <- fixture_path("glm")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "glm"))
  expect_true(has_feature(bytes, "qr"))
  expect_true(has_feature(bytes, "column_order"))

  # the first replayed matrix keeps something for a vector of its fit
  expect_error(rws_unserialize(redigest(set_features(bytes, "glm", value = FALSE))), "invalid QR matrix flags")

  expected <- fixture_glm()
  near <- fixture_glm_native()
  expect_identical(typeof(near$counts$y), "integer")
  for (out in read_fixture("glm"))
    expect_glm_fixture(out, expected, near)
})

test_that("the vectors of glm() fits are read without an fma() that rounds once", {
  skip_if_not(packs_decimals())
  expected <- fixture_glm()
  near <- fixture_glm_native()
  for (machine in c("without_fma", "rounds_twice")) {
    scope_fused_steps(machine)
    for (out in read_fixture("glm"))
      expect_glm_fixture(out, expected, near)
  }

  # where no steps round once, the exponential is not the one that the
  # vectors were written against, and the file is refused
  scope_fused_steps("never_once")
  expect_error(rws_read(fixture_path("glm")), "numbers in a form that cannot be read exactly")
})

test_that("linear predictions replay numbers, strings and factors on selected rows", {
  header <- fixture_header(fixture_path("predictions"))
  for (feature in c("predictions", "mapped_keys", "string_rows"))
    expect_true(has_feature(header, feature))
  if (!qr_roundings()[["twice"]]) {
    expect_error(rws_read(fixture_path("predictions")), "numbers in a form that cannot be read exactly")
    return(invisible(NULL))
  }
  for (out in read_fixture("predictions"))
    expect_true(identical(out, fixture_predictions(), num.eq = FALSE, single.NA = FALSE))
})

test_that("matrix products require exact arithmetic", {
  skip_if(replays_qr())
  expect_error(rws_read(fixture_path("products")), "numbers in a form that cannot be read exactly")
})

test_that("matrix products are replayed with either rounding, a center, a scale and either kind of factor", {
  skip_if_not(replays_qr())
  expect_true(has_feature(fixture_header(fixture_path("products")), "products"))
  for (out in read_fixture("products"))
    expect_products_fixture(out)

  # The steps of the product that %*% computed where the fixture was
  # written are fused. They are computed all the same without FMA
  # instructions, and where fma() rounds twice. Where no steps round once
  # the product is refused, and with it the file.
  for (machine in c("without_fma", "rounds_twice")) {
    scope_fused_steps(machine)
    for (out in read_fixture("products"))
      expect_products_fixture(out)
  }
  scope_fused_steps("never_once")
  expect_error(rws_read(fixture_path("products")), "numbers in a form that cannot be read exactly")
})

test_that("a transpose has its own dimensions, attributes and aliases", {
  header <- fixture_header(fixture_path("transpose"))
  expect_true(has_feature(header, "transpose"))
  for (out in read_fixture("transpose")) {
    expect_identical(out, fixture_transpose())
    expect_true(same_object(out[[2]], out[[3]]))
    expect_false(same_object(out[[1]], out[[2]]))
  }
})
