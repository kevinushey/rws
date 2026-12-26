# rws reaches some of what R's serialization keeps through R's internals,
# which a later version of R may stop exporting. These tests act that out
# by taking internals away from rws while it reads or writes.

optional_internals <- function() {
  .Call(rws:::r_rws_optional_internals)
}

# Take 'names' away from rws, as if this R did not export them. Returns
# which of them rws can do without under this R; the others stay.
hide_internals <- function(names) {
  .Call(rws:::r_rws_hide_internals, names)
}

# Give back to rws what hide_internals() took away.
restore_internals <- function(names) {
  invisible(.Call(rws:::r_rws_restore_internals, names))
}

# Write 'x' with every internal, then read it as an R without R_tryWrap
# would: the writer makes its twins with R_tryWrap when it is there.
read_without_wrap <- function(x) {
  restore_internals("R_tryWrap")
  bytes <- rws_serialize(x)
  hide_internals("R_tryWrap")
  rws_unserialize(bytes)
}

# Skip unless every one of 'names' can be taken away under this R.
skip_unless_optional <- function(names) {
  optional <- hide_internals(names)
  restore_internals(names)
  skip_if_not(all(optional), paste("R", getRversion(), "needs", paste(names, collapse = ", ")))
}

# The internals that rws needs to start under this R: as every object may
# need them, or a stand-in for a newer R's API is made of them.
required_internals <- function() {
  c(
    if (getRversion() < "4.6.0") c("LEVELS", "SET_PRCODE", "SET_PRENV", "SET_PRVALUE", "Rf_allocSExp"),
    if (getRversion() < "4.5.0") c("SET_ATTRIB", "SET_OBJECT"),
    if (getRversion() < "4.2.0") "R_findVarLocInFrame",
    if (getRversion() < "4.1.0") "Rf_NewEnvironment"
  )
}

lacks_internal <- function(name) {
  sprintf("R %s does not have %s, which rws needs for", getRversion(), name)
}

plain_values <- function() {
  point <- methods::setClass("RwsInternalsPoint", representation(x = "numeric"), where = environment())
  on.exit(methods::removeClass("RwsInternalsPoint", where = environment()))

  list(
    frame = data.frame(a = 1:3, b = c("x", "y", NA), c = c(0.5, NA, 2), stringsAsFactors = TRUE),
    factor = factor(c("low", "high", NA), levels = c("low", "high")),
    matrix = matrix(1:6, 2, dimnames = list(c("a", "b"), NULL)),
    list = list(1L, "a", NULL, list(TRUE, NA)),
    date = as.Date("2026-12-17") + 0:2,
    time = as.POSIXct("2026-12-17 12:00:00", tz = "UTC"),
    named = c(a = 1, b = 2),
    complex = complex(real = 1, imaginary = -1),
    raw = as.raw(0:3),
    s4 = point(x = c(1, 2))
  )
}

test_that("an internal that the running R needs cannot be taken away", {
  expect_false(hide_internals("not an entry point of R"))

  names <- optional_internals()
  hidden <- hide_internals(names)
  restore_internals(names)
  expect_setequal(names[!hidden], required_internals())
})

test_that("plain data needs none of the internals that rws can do without", {
  values <- plain_values()
  names <- optional_internals()
  hide_internals(names)
  on.exit(restore_internals(names))

  for (compress in c(FALSE, TRUE)) {
    for (name in names(values)) {
      bytes <- rws_serialize(values[[name]], compress = compress)
      expect_identical(rws_unserialize(bytes), values[[name]])
    }

    file <- tempfile(fileext = ".rws")
    rws_save(file, list2env(values), compress = compress)

    loaded <- new.env()
    expect_setequal(rws_load(file, loaded), names(values))
    expect_identical(mget(names(values), loaded), values)

    # over bindings of the same names, as loading a second time does
    assign("frame", "in the way", envir = loaded)
    rws_load(file, loaded)
    expect_identical(mget(names(values), loaded), values)
    unlink(file)
  }
})

# Objects whose attributes R's setters would check or rewrite, which the
# reader attaches as they are without SET_ATTRIB: the dim of a pairlist,
# which the reader attaches before the rest of the list, names of a
# pairlist besides its tags, an attribute named .Data, which a slot
# setter takes for the data part, and row names, axis labels and a time
# base that two objects share, which the setters would copy.
rewritten_attributes <- function() {
  frame <- data.frame(a = 1:3)
  framed <- frame
  framed$b <- 4:6
  m <- matrix(1:4, 2, dimnames = list(c("a", "b"), NULL))
  labelled <- m
  attr(labelled, "note") <- "copy"
  series <- ts(1:10, start = 2000)
  lagged <- series
  attr(lagged, "note") <- "copy"
  cells <- pairlist(1, 2, 3)
  dim(cells) <- 3L
  tagged <- asS4(pairlist(a = 1, b = 2))
  methods::slot(tagged, "names", check = FALSE) <- c("left", "right")
  data_part <- 1
  attr(data_part, ".Data") <- 2

  list(
    frames = list(frame, framed),
    matrices = list(m, labelled),
    series = list(series, lagged),
    cells = cells,
    tagged = asS3(tagged),
    data_part = data_part
  )
}

# What the values of rewritten_attributes() share.
shared_attributes <- function(values) {
  c(
    same_object(.row_names_info(values$frames[[1]], 0L), .row_names_info(values$frames[[2]], 0L)),
    same_object(attr(values$matrices[[1]], "dimnames"), attr(values$matrices[[2]], "dimnames")),
    same_object(attr(values$series[[1]], "tsp"), attr(values$series[[2]], "tsp"))
  )
}

test_that("attributes are attached as they were written without SET_ATTRIB and SET_OBJECT", {
  internals <- c("SET_ATTRIB", "SET_OBJECT")
  skip_if(any(internals %in% required_internals()), paste("R", getRversion(), "needs them"))
  values <- rewritten_attributes()
  expect_identical(shared_attributes(values), rep(TRUE, 3L))
  bytes <- lapply(values, rws_serialize)

  expect_identical(hide_internals(internals), c(TRUE, TRUE))
  on.exit(restore_internals(internals))
  out <- lapply(bytes, rws_unserialize)
  for (name in names(values))
    expect_serialized_alike(out[[name]], values[[name]])
  expect_identical(shared_attributes(out), rep(TRUE, 3L))

  # dimnames ahead of dim, a comment that is not text, and an object bit
  # at odds with the class either way, which needs one of the two one way
  file <- file.path("fixtures", "v1", "attributes.rws")
  restore_internals(internals)
  expected <- rws_read(file)
  for (internal in internals) {
    hide_internals(internal)
    expect_serialized_alike(rws_read(file), expected)
    restore_internals(internal)
  }
  hide_internals(internals)
  expect_error(rws_read(file), paste(lacks_internal("SET_OBJECT"), "an object bit without a class$"))
})

test_that("attributes read without SET_ATTRIB are held only by the object", {
  skip_unless_optional("SET_ATTRIB")
  # extracting an attribute would mark it as shared, so the writer's
  # view of the values read is compared instead
  bytes <- rws_serialize(structure(1:3, note = c(1, 2), other = list("a")), compress = FALSE)
  expected <- rws_serialize(rws_unserialize(bytes), compress = FALSE)

  hide_internals("SET_ATTRIB")
  on.exit(restore_internals("SET_ATTRIB"))
  expect_identical(rws_serialize(rws_unserialize(bytes), compress = FALSE), expected)
})

test_that("repeated or NULL attributes need SET_ATTRIB", {
  skip_unless_optional("SET_ATTRIB")
  # R's setters replace the value of a name the object has already, and
  # drop an attribute set to NULL, which a wrapper can read back
  repeated <- unserialize(rename_tag(serialize(structure(1L, NOTE = 1, note = 2), NULL), "NOTE", "note"))
  set_wrapper("rws_gone", function(x) 0, function(x) NULL)
  gone <- structure(1L, note = structure(1, class = "rws_gone"), last = 2)
  bytes <- list(rws_serialize(repeated), rws_serialize(gone))
  expect_serialized_alike(rws_unserialize(bytes[[1]]), repeated)
  expect_identical(attributes(rws_unserialize(bytes[[2]])), list(note = NULL, last = 2))

  hide_internals("SET_ATTRIB")
  on.exit(restore_internals("SET_ATTRIB"), add = TRUE)
  for (b in bytes)
    expect_error(rws_unserialize(b), paste(lacks_internal("SET_ATTRIB"), "repeated or NULL attributes$"))
})

test_that("writing repeated ALTREP attributes needs SET_ATTRIB", {
  internals <- c("SET_ATTRIB", "SET_OBJECT")
  skip_unless_optional(internals)
  x <- as.character(1:10)
  attr(x, "CLASS") <- "first"
  class(x) <- "second"
  bytes <- serialize(x, NULL)
  repeated <- unserialize(rename_tag(bytes, "CLASS", "class"))
  bare <- unserialize(rename_tag(bytes, "class", "other"))
  expect_true(is.object(bare) && is.null(attr(bare, "class")))

  hide_internals(internals)
  on.exit(restore_internals(internals))
  expect_error(rws_serialize(repeated), paste(lacks_internal("SET_ATTRIB"), "repeated or NULL attributes$"))
  # R can still write the original vector when its object bit has no class.
  expect_serialized_alike(roundtrip(bare), bare)
})

test_that("an object bit without a class needs SET_OBJECT or SET_ATTRIB", {
  internals <- c("SET_ATTRIB", "SET_OBJECT")
  skip_unless_optional(internals)
  # a list that kept the bit of the class it lost
  bare <- I(1:3)
  bare[1] <- list(4L)
  expect_true(is.object(bare) && is.null(attr(bare, "class")))
  # R gives the bit with a class, whatever the class is, and S4 code can
  # give a class without it
  marked <- unserialize(rename_tag(serialize(structure(1L, CLASS = 7L, class = "last"), NULL), "CLASS", "class"))
  unmarked <- asS4(list(1L))
  methods::slot(unmarked, "class", check = FALSE) <- "rws_test"
  values <- list(bare = bare, marked = marked, unmarked = unmarked, factor = factor(c("a", NA)))
  expect_identical(vapply(values, is.object, NA), c(bare = TRUE, marked = TRUE, unmarked = FALSE, factor = TRUE))
  bytes <- lapply(values, rws_serialize)

  hide_internals("SET_OBJECT")
  on.exit(restore_internals(internals))
  for (name in names(values))
    expect_serialized_alike(rws_unserialize(bytes[[name]]), values[[name]])

  # the class of 'marked' is repeated, which needs SET_ATTRIB of its own
  hide_internals("SET_ATTRIB")
  expect_error(rws_unserialize(bytes$bare), paste(lacks_internal("SET_OBJECT"), "an object bit without a class$"))
  for (name in c("unmarked", "factor"))
    expect_serialized_alike(rws_unserialize(bytes[[name]]), values[[name]])
})

test_that("without R's interrupt flags, a write looks for an interrupt as R does", {
  flags <- c("R_interrupts_pending", "R_interrupts_suspended", "UserBreak")
  hide_internals(flags)
  on.exit(restore_internals(flags))

  # Each look runs R's event handlers, which can run R code, so the writer
  # copies what it borrows first.
  x <- random_raw(2^24 + 2^20)
  for (mode in c("fast", "balanced"))
    expect_identical(borrowed_size(x, mode), 0)

  # and balanced makes the prediction keys it put off; local(), as what
  # follows writes with the switches as they were
  local({
    scope_compression_test(on = "RWS_PREDICT")
    set.seed(253)
    keys <- sample.int(5000L, 131072L, TRUE)
    expect_identical(.Call(rws:::r_rws_diagnostics, list(keys, x))[["predict_key_rows"]], 131072)
  })

  # They include R's look at a time limit.
  workspace <- long_workspace()
  file <- tempfile(fileext = ".rws")
  on.exit({
    setTimeLimit()
    unlink(file)
  }, add = TRUE)
  expect_error(
    {
      setTimeLimit(elapsed = 0.005, transient = TRUE)
      rws_save(file, workspace, compress = TRUE)
    },
    "time limit"
  )
  setTimeLimit()
  expect_false(any(grepl(basename(file), list.files(dirname(file)), fixed = TRUE)))
})

# Frames whose parent is the base environment, so that what is written
# holds no more than the frame: a function's own frame, with an argument
# left to its default, and one with a '...' list.
missing_frame <- function() {
  f <- function(a, b = 2) {
    a
    environment()
  }
  environment(f) <- baseenv()
  f(1)
}

dots_frame <- function() {
  f <- function(...) {
    list(...)
    environment()
  }
  environment(f) <- baseenv()
  f(1 + 1)
}

test_that("objects that need an internal say which one the running R lacks", {
  delayed <- new.env(parent = emptyenv())
  delayedAssign("x", 1 + 1, eval.env = baseenv(), assign.env = delayed)
  written <- list(
    HASHTAB = new.env(parent = emptyenv()),
    FRAME = list2env(list(a = 1), envir = new.env(hash = FALSE, parent = emptyenv())),
    PRCODE = delayed,
    PRENV = delayed,
    PRVALUE = delayed,
    R_findVarLocInFrame = delayed,
    LEVELS = quote(f(x))
  )
  for (name in names(written)) {
    if (!hide_internals(name)) {
      restore_internals(name)
      next
    }

    expect_error(rws_serialize(written[[name]]), lacks_internal(name))
    restore_internals(name)
    expect_silent(rws_serialize(written[[name]]))
  }

  read <- list(
    SETLEVELS = missing_frame(),
    LEVELS = missing_frame(),
    R_findVarLocInFrame = missing_frame(),
    Rf_allocSExp = dots_frame(),
    SET_PRCODE = dots_frame(),
    SET_PRENV = dots_frame(),
    SET_PRVALUE = dots_frame(),
    # more bindings than the table has chains in use
    HASHTAB = list2env(as.list(setNames(1:100, paste0("v", 1:100))), envir = new.env(parent = emptyenv()))
  )
  for (name in names(read)) {
    bytes <- rws_serialize(read[[name]])
    if (!hide_internals(name)) {
      restore_internals(name)
      next
    }

    expect_error(rws_unserialize(bytes), lacks_internal(name))
    restore_internals(name)
    expect_identical(
      sort(ls(rws_unserialize(bytes), all.names = TRUE)),
      sort(ls(read[[name]], all.names = TRUE))
    )
  }
})

test_that("an environment saved cell by cell needs three internals to be read", {
  cells <- rws_serialize(eval(quote(environment()), list(x = 1, x = 2), baseenv()))
  for (name in c("Rf_NewEnvironment", "SETLEVELS", "FRAME")) {
    if (!hide_internals(name)) {
      restore_internals(name)
      next
    }

    expect_error(rws_unserialize(cells), paste0(lacks_internal(name), " environments saved cell by cell$"))
    restore_internals(name)
    expect_identical(as.list(rws_unserialize(cells)), list(x = 1, x = 2))
  }
})

test_that("a binding in base needs no cell lookup", {
  skip_unless_optional("R_findVarLocInFrame")
  hide_internals("R_findVarLocInFrame")
  on.exit(restore_internals("R_findVarLocInFrame"))

  # It is in its symbol, which is what a promise there is found through.
  # Saving the whole of base still needs the lookup: the frames that its
  # lazy-load promises are evaluated in are bound to promises themselves.
  expect_false(same_promise("paste", baseenv(), baseenv()))
  expect_false(same_promise("paste", .BaseNamespaceEnv, .BaseNamespaceEnv))
})

test_that("the error names what needed the internal", {
  skip_unless_optional("SETLEVELS")
  bytes <- rws_serialize(missing_frame())

  hide_internals("SETLEVELS")
  on.exit(restore_internals("SETLEVELS"))
  expect_error(
    rws_unserialize(bytes),
    sprintf("^rws: R %s does not have SETLEVELS, which rws needs for missing arguments$", getRversion())
  )

  # a promise that no argument was left out for
  skip_unless_optional("LEVELS")
  delayed <- new.env(parent = emptyenv())
  delayedAssign("x", 1 + 1, eval.env = baseenv(), assign.env = delayed)
  hide_internals("LEVELS")
  on.exit(restore_internals("LEVELS"), add = TRUE)
  expect_error(
    rws_serialize(delayed),
    sprintf("^rws: R %s does not have LEVELS, which rws needs for promises$", getRversion())
  )
})

test_that("what R notes on promises and closures needs SETLEVELS to be read", {
  skip_unless_optional("SETLEVELS")
  # a promise whose evaluation failed, which R restarts with a warning
  interrupted <- new.env(parent = baseenv())
  interrupted$ready <- FALSE
  delayedAssign("x", if (ready) 42 else stop("boom"), eval.env = interrupted, assign.env = interrupted)
  try(interrupted$x, silent = TRUE)
  delayed <- new.env(parent = baseenv())
  delayedAssign("x", 42, eval.env = delayed, assign.env = delayed)

  # a closure that R's JIT compiler has decided to leave alone
  level <- compiler::enableJIT(3)
  on.exit(compiler::enableJIT(level))
  noted <- function(x) {
    if (x < 0)
      browser()
    x + 1
  }
  environment(noted) <- baseenv()
  for (i in 1:5)
    noted(1)
  plain <- eval(quote(function(x) {
    if (x < 0)
      browser()
    x + 1
  }), baseenv())

  bytes <- lapply(list(interrupted = interrupted, delayed = delayed, noted = noted, plain = plain), rws_serialize)
  hide_internals("SETLEVELS")
  on.exit(restore_internals("SETLEVELS"), add = TRUE)
  expect_error(rws_unserialize(bytes$interrupted), "does not have SETLEVELS, which rws needs for promises$")
  expect_error(rws_unserialize(bytes$noted), "does not have SETLEVELS, which rws needs for closures$")
  expect_identical(get("x", rws_unserialize(bytes$delayed)), 42)
  expect_identical(rws_unserialize(bytes$plain)(1), 2)
})

test_that("what R notes on the arguments of a call needs SETLEVELS to be read", {
  skip_unless_optional("SETLEVELS")
  # on.exit() leaves a note on its argument of how it was matched
  level <- compiler::enableJIT(0)
  on.exit(compiler::enableJIT(level))
  call <- quote(on.exit(NULL))
  eval(call, new.env())
  noted <- rws_serialize(call)
  plain <- rws_serialize(quote(on.exit(NULL)))

  hide_internals("SETLEVELS")
  on.exit(restore_internals("SETLEVELS"), add = TRUE)
  expect_error(rws_unserialize(noted), "does not have SETLEVELS, which rws needs for calls and pairlists$")
  expect_identical(rws_unserialize(plain), quote(on.exit(NULL)))
})

test_that("the growable bit needs SETLEVELS only where R serializes it", {
  skip_unless_optional("SETLEVELS")
  x <- structure(integer(20L), note = 1L)
  bytes <- rws_serialize(x, compress = FALSE)
  body <- without_digest(bytes)
  expect_identical(tail(body, 2L), as.raw(c(0x00, 0x1f)))
  # the marker of an R that wrote the bit, on the end of the attributes
  body[length(body) - 1L] <- as.raw(0x20)
  marked <- with_digest(body)

  hide_internals("SETLEVELS")
  on.exit(restore_internals("SETLEVELS"))
  expect_identical(rws_unserialize(bytes), x)
  if (getRversion() < "4.6.0") {
    expect_error(
      rws_unserialize(marked),
      sprintf("^rws: R %s does not have SETLEVELS, which rws needs for the growable bit of vectors$", getRversion())
    )
  } else {
    expect_identical(rws_unserialize(marked), x)
  }
})

test_that("a prediction can precede a copy of its coefficients without R_tryWrap", {
  skip_if_not(qr_roundings()[["twice"]])
  scope_envvars(compression_switches)
  source("fixtures/values.R", local = TRUE)
  x <- fixture_predictions()
  beta <- x$fit$coefficients
  view <- .Internal(wrap_meta(beta, NA_integer_, 0L))
  attr(view, "scope") <- new.env(parent = emptyenv())
  skip_if_not(is_altrep(view) && same_object(altrep_data1(view), beta))

  hide_internals("R_tryWrap")
  on.exit(restore_internals("R_tryWrap"), add = TRUE)
  # The environment keeps the view separate. Its attribute-free copy
  # supplies the data that the fit later refers to.
  obj <- list(x$data, x$held, view, x$fit)
  bytes <- rws_serialize(obj, "compact", wrap = FALSE)
  expect_true(has_feature(bytes, "predictions"))
  out <- rws_unserialize(bytes)
  expect_true(identical(out[[2L]], x$held, num.eq = FALSE, single.NA = FALSE))
  expect_true(is.environment(attr(out[[3L]], "scope")))
  expect_identical(as.numeric(out[[3L]]), unname(beta))
  expect_identical(out[[4L]], x$fit)

  changed <- list(x$data, x$held, changing_when_written(beta, 8), view, x$fit)
  expect_error(rws_serialize(changed, "compact", wrap = FALSE), "prediction coefficients changed while writing")
})

test_that("a wrapper is read as a copy under an R without R_tryWrap", {
  data <- rep(c(1, 2, 3), 100L)
  labelled <- structure(data, note = "shared data")
  skip_if_not(is_altrep(labelled) && same_object(altrep_data1(labelled), data))
  bytes <- rws_serialize(list(data = data, labelled = labelled))

  out <- rws_unserialize(bytes)
  skip_if_not(same_object(altrep_data1(out$labelled), out$data))

  hide_internals("R_tryWrap")
  on.exit(restore_internals("R_tryWrap"))
  out <- rws_unserialize(bytes)
  expect_false(is_altrep(out$labelled))
  expect_identical(out, list(data = data, labelled = labelled))

  # a wrapper with metadata, around data that is reachable as well
  wrapped <- .Internal(wrap_meta(data, 1L, 1L))
  attr(wrapped, "note") <- "sorted"
  skip_if_not(is_altrep(wrapped) && same_object(altrep_data1(wrapped), data))
  value <- list(wrapped = wrapped, data = data)
  out <- rws_unserialize(rws_serialize(value))
  expect_false(is_altrep(out$wrapped))
  expect_identical(out, value)

  # a wrapper of a list that holds it, written around a twin of the list:
  # a copy of the list itself, made while it is still being read, would
  # be without the elements that come after
  scope <- new.env(parent = emptyenv())
  list <- list(scope, 1, 2)
  scope$wrapped <- .Internal(wrap_meta(list, NA_integer_, 1L))
  skip_if_not(is_altrep(scope$wrapped))
  out <- read_without_wrap(list)
  wrapped <- out[[1]]$wrapped
  expect_false(is_altrep(wrapped))
  expect_length(wrapped, 3L)
  expect_true(same_object(wrapped[[1]], out[[1]]))
  expect_identical(wrapped[2:3], list(1, 2))

  # held by many environments in the list, which reach it again while the
  # twin is written: see "a wrapper with metadata, reached again inside its
  # list, is written once" in test-sharing.R
  envs <- lapply(1:3, function(i) new.env(parent = emptyenv()))
  held <- c(envs, list(1, 2))
  wrapped <- .Internal(wrap_meta(held, NA_integer_, 1L))
  for (e in envs)
    e$wrapped <- wrapped
  out <- read_without_wrap(held)
  wrapped <- out[[1]]$wrapped
  expect_true(same_object(out[[3]]$wrapped, wrapped))
  expect_true(same_object(wrapped[[3]], out[[3]]))
  expect_identical(wrapped[4:5], list(1, 2))

  # reached again from the attribute of its list, which is complete by then
  scope <- new.env(parent = emptyenv())
  attributed <- structure(list(1, 2), scope = scope)
  wrapped <- .Internal(wrap_meta(attributed, NA_integer_, 1L))
  scope$wrapped <- wrapped
  out <- read_without_wrap(list(wrapped, attributed))
  expect_identical(unclass(out[[1]])[1:2], list(1, 2))
  expect_true(same_object(attr(out[[2]], "scope")$wrapped, out[[1]]))

  # a wrapper reached from the attributes of the vector it wraps, which is
  # all there to be copied
  scope <- new.env(parent = emptyenv())
  vector <- rep(c(4, 5, 6), 100L)
  attr(vector, "scope") <- scope
  scope$labelled <- structure(vector, note = "a note")
  skip_if_not(is_altrep(scope$labelled) && same_object(altrep_data1(scope$labelled), vector))
  out <- rws_unserialize(rws_serialize(vector))
  labelled <- attr(out, "scope")$labelled
  expect_false(is_altrep(labelled))
  expect_identical(as.vector(labelled), as.vector(vector))
  expect_identical(attr(labelled, "note"), "a note")
  expect_true(same_object(attr(labelled, "scope"), attr(out, "scope")))
})

# What writers before #419 wrote for a wrapper reached from inside the
# list it wraps: a list of three, an environment that binds 'wrapped' to
# a wrapper of the list itself (id zero), then the doubles 1 and 2. A
# copy of the list, made while it is still being read, would be without
# the doubles.
wrapper_of_list_being_read <- function() {
  header <- file_header(rws_serialize(NULL, "none"))
  scope <- c(as.raw(c(0x95, 0x05, 0, 0x02, 0x1d, 1, 1, 0, 0x89, 0x3a)), charToRaw("wrapped"))
  around_list <- as.raw(c(0x19, 0x08, 0x01, 0))
  doubles <- lapply(c(1, 2), function(x) c(as.raw(c(0x8d, 1)), writeBin(x, raw(), endian = "little")))
  with_digest(c(header, as.raw(c(0x91, 3)), scope, around_list, unlist(doubles), as.raw(0x1f)))
}

test_that("a wrapper of a list still being read needs R_tryWrap and an R that wraps lists", {
  bytes <- wrapper_of_list_being_read()
  if (getRversion() < "4.4.0") {
    expect_error(
      rws_unserialize(bytes),
      sprintf("^rws: R %s does not have wrappers for lists, which rws needs for ALTREP wrappers$", getRversion())
    )
  } else {
    out <- rws_unserialize(bytes)
    wrapped <- out[[1]]$wrapped
    expect_true(is_altrep(wrapped))
    expect_true(same_object(altrep_data1(wrapped), out))
    expect_identical(unclass(wrapped)[2:3], list(1, 2))

    hide_internals("R_tryWrap")
    on.exit(restore_internals("R_tryWrap"))
    expect_error(
      rws_unserialize(bytes),
      sprintf("^rws: R %s does not have R_tryWrap, which rws needs for ALTREP wrappers$", getRversion())
    )
  }
})

test_that("a view whose attributes lead back is read without R_tryWrap when its list holds it", {
  # The view of a list whose class has a wrapper is written first, around
  # the list's elements, and reached again from one of them. It must not
  # be written then as a wrapper around the elements written so far.
  set_wrapper("rws_held", function(x) NULL, function(x) new.env(parent = emptyenv()))
  scope <- new.env(parent = emptyenv())
  data <- c(list(scope), lapply(1:99, function(i) runif(3)))
  class(data) <- "rws_held"
  view <- unclass(data)
  attr(view, "scope") <- new.env(parent = emptyenv())
  scope$view <- view
  skip_if_not(is_altrep(view) && same_object(altrep_data1(view), data))
  bytes <- rws_serialize(view)

  hide_internals("R_tryWrap")
  on.exit(restore_internals("R_tryWrap"), add = TRUE)
  out <- rws_unserialize(bytes)
  expect_true(same_object(out[[1]]$view, out))
  expect_true(is.environment(attr(out, "scope")))
  expect_identical(unclass(out)[2:100], unclass(data)[2:100])
})

test_that("a view whose attributes lead back is read without R_tryWrap when its list gains a wrapper mid-write", {
  # An element adds a wrapper for the class of the list it is in, and
  # a later one holds a view of the list. The view is written around a twin,
  # not the list, whose elements are still being written.
  trigger <- function(x) {
    set_wrapper("rws_late_list", function(x) NULL, function(x) new.env(parent = emptyenv()))
    NULL
  }
  set_wrapper("rws_trigger", trigger, identity)
  holder <- new.env(parent = emptyenv())
  data <- c(list(structure(1, class = "rws_trigger"), holder), lapply(1:98, function(i) runif(3)))
  class(data) <- "rws_late_list"
  view <- unclass(data)
  attr(view, "back") <- new.env(parent = emptyenv())
  skip_if_not(is_altrep(view) && same_object(altrep_data1(view), data))
  holder$view <- view
  bytes <- rws_serialize(data)
  set_wrapper("rws_late_list")

  hide_internals("R_tryWrap")
  on.exit(restore_internals("R_tryWrap"), add = TRUE)
  out <- rws_unserialize(bytes)
  view <- out[[2]]$view
  expect_identical(unclass(view)[3:100], unclass(data)[3:100])
  expect_true(same_object(view[[2]], out[[2]]))
  expect_true(is.environment(attr(view, "back")))
})

test_that("a view whose attributes lead back is read without R_tryWrap when its list's attributes hold it", {
  # It is written around the list, whose elements are all read by then.
  l <- lapply(1:100, function(i) runif(3))
  scope <- new.env(parent = emptyenv())
  attr(l, "scope") <- scope
  view <- l
  attr(view, "back") <- new.env(parent = emptyenv())
  skip_if_not(is_altrep(view) && same_object(altrep_data1(view), l))
  scope$view <- view
  bytes <- rws_serialize(l)

  hide_internals("R_tryWrap")
  on.exit(restore_internals("R_tryWrap"))
  out <- rws_unserialize(bytes)
  expect_identical(unclass(attr(out, "scope")$view)[1:100], unclass(l)[1:100])
  expect_true(is.environment(attr(attr(out, "scope")$view, "back")))
})

test_that("ALTREP wrappers need LEVELS from R 4.6.2 on", {
  skip_unless_optional("LEVELS")
  data <- rep(c(1, 2, 3), 100L)
  wrapped <- .Internal(wrap_meta(data, 1L, 1L))
  skip_if_not(is_altrep(wrapped))
  value <- list(wrapped = wrapped, data = data)

  hide_internals("LEVELS")
  on.exit(restore_internals("LEVELS"))
  if (getRversion() >= "4.6.2") {
    expect_error(
      rws_serialize(value),
      sprintf("^rws: R %s does not have LEVELS, which rws needs for ALTREP wrappers$", getRversion())
    )
  } else {
    out <- rws_unserialize(rws_serialize(value))
    expect_true(is_altrep(out$wrapped))
    expect_identical(out, value)
  }
})

test_that("a workspace stops at a target's shadowed binding without the cell lookup", {
  skip_unless_optional("R_findVarLocInFrame")
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(x = 3, y = 4), parent = emptyenv()))

  hide_internals("R_findVarLocInFrame")
  on.exit(restore_internals("R_findVarLocInFrame"), add = TRUE)
  into <- evalq(environment(), list(x = 1, x = 2), baseenv())
  expect_error(rws_load(file, into), "^rws: target already has shadowed bindings for 'x'$")
  expect_identical(as.list(into), list(x = 1, x = 2))

  # a name that is bound once is replaced, beside a cell without a name
  into <- list2env(list(x = 0), parent = emptyenv())
  expect_identical(rws_load(file, into), c("x", "y"))
  expect_identical(mget(c("x", "y"), into), list(x = 3, y = 4))
  into <- evalq(environment(), pairlist(1, x = 2), baseenv())
  expect_identical(rws_load(file, into), c("x", "y"))
  expect_identical(mget(c("x", "y"), into), list(x = 3, y = 4))
})

test_that("a workspace binding that needs an internal changes nothing without it", {
  skip_unless_optional("SETLEVELS")
  file <- tempfile()
  on.exit(unlink(file))
  # 'a' is given and 'b' is left to its default, which R notes
  rws_save(file, missing_frame())

  hide_internals("SETLEVELS")
  on.exit(restore_internals("SETLEVELS"), add = TRUE)
  into <- list2env(list(a = "old"), parent = emptyenv())
  expect_error(rws_load(file, into), lacks_internal("SETLEVELS"))
  expect_identical(as.list(into), list(a = "old"))
})

test_that("the twin of an S4 ALTREP vector keeps the S4 bit without LEVELS", {
  x <- as.character(1:10)
  attr(x, "last") <- list(2)
  # R's serialization of the vector, with the S4 bit set in its flags
  bytes <- serialize(x, NULL)
  flags <- 18L + readBin(bytes[15:18], "integer", endian = "big")
  expect_identical(bytes[flags + 1:4], as.raw(c(0, 0, 0, 0xee)))
  bytes[flags + 2L] <- as.raw(1)
  x <- unserialize(bytes)
  skip_if_not(is_altrep(x) && isS4(x))

  internals <- c("LEVELS", "SETLEVELS")
  hide_internals(internals)
  on.exit(restore_internals(internals))
  pair <- list(x, attr(x, "last"))
  out <- rws_unserialize(rws_serialize(pair))
  expect_true(is_altrep(out[[1]]))
  expect_true(isS4(out[[1]]))
  expect_identical(out, pair)
  # which R's serialization of the vector itself would not keep
  expect_true(same_object(attr(out[[1]], "last"), out[[2]]))
})

test_that("a workspace binds a name twice without HASHTAB", {
  skip_unless_optional("HASHTAB")
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, evalq(environment(), list(x = 1, x = 2), baseenv()))

  hide_internals("HASHTAB")
  on.exit(restore_internals("HASHTAB"), add = TRUE)
  for (hash in c(FALSE, TRUE)) {
    into <- new.env(parent = emptyenv(), hash = hash)
    expect_identical(rws_load(file, into), c("x", "x"))
    expect_identical(as.list(into), list(x = 1, x = 2))
  }
})

test_that("a workspace with shadowed bindings changes nothing without the cell lookup", {
  skip_unless_optional("R_findVarLocInFrame")
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, evalq(environment(), list(w = 0, x = 1, x = 2), baseenv()))

  hide_internals("R_findVarLocInFrame")
  on.exit(restore_internals("R_findVarLocInFrame"), add = TRUE)
  into <- new.env(parent = emptyenv())
  expect_error(rws_load(file, into), lacks_internal("R_findVarLocInFrame"))
  expect_identical(ls(into), character())
})
