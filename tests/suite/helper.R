# The standalone build in tools/test-fast-math.sh uses written_blocks()
# without installing the R package. Read the catalogue on first use.
delayedAssign("compression_switches", {
  utils::read.csv(
    system.file("codecs.csv", package = "rws", mustWork = TRUE),
    stringsAsFactors = FALSE
  )$switch
})

compact_trials <- function(x) .Call(rws:::r_rws_compact_trials, x)

# How many rows balanced mode numbers for the row dictionaries that it tries.
numbered_rows <- function(x) .Call(rws:::r_rws_diagnostics, x)[["numbered_rows"]]

# The rows of 'n' that contexts are chosen on: 16,384 in eight runs.
sampled_rows <- function(n) {
  as.vector(outer(seq_len(2048L), ((n - 2048L) * 0:7) %/% 7L, "+"))
}

set_compression_switches <- function(value, switches = compression_switches) {
  do.call(Sys.setenv, as.list(setNames(rep(value, length(switches)), switches)))
}

# Unsets the environment variables in 'unset', sets those named in '...',
# and puts every one of them back as it was when 'frame' ends: one that was
# unset is unset again, whatever was done to it in between.
scope_envvars <- function(unset = character(), ..., frame = parent.frame()) {
  set <- list(...)
  stopifnot(
    is.character(unset),
    length(set) == 0L || all(nzchar(names(set)))
  )

  # Sys.getenv() of no names at all gives every variable
  vars <- union(unset, names(set))
  stopifnot(length(vars) > 0L)

  old <- Sys.getenv(vars, unset = NA_character_, names = TRUE)

  # after = FALSE, so that the scopes of a frame end in the reverse order
  # of their start, and the first one puts back what was there before it
  do.call(on.exit, list(call("restore_envvars", old), TRUE, FALSE), envir = frame)

  Sys.unsetenv(unset)
  if (length(set))
    do.call(Sys.setenv, set)

  invisible(old)
}

restore_envvars <- function(old) {
  Sys.unsetenv(names(old)[is.na(old)])
  if (any(!is.na(old)))
    do.call(Sys.setenv, as.list(old[!is.na(old)]))
}

# Turns off every compression switch but those in 'on', to isolate methods
# even when compact would try all of them, and sets the variables in '...',
# until 'frame' ends. A switch in 'on' is left unset, so that its method
# works as it does by default; RWS_DELTA = 1 in '...', for one, forces a
# full search even in balanced mode, unlike leaving it unset.
scope_compression_test <- function(on = character(), ..., frame = parent.frame()) {
  stopifnot(all(on %in% compression_switches))

  set <- list(...)
  off <- setdiff(compression_switches, c(on, names(set)))
  switches <- as.list(setNames(rep("0", length(off)), off))
  do.call(scope_envvars, c(list(on), switches, set, list(frame = frame)))
}

hex_keys <- function(n) {
  b <- as.raw(sample.int(256L, n * 16L, replace = TRUE) - 1L)
  id <- do.call(paste0, as.data.frame(matrix(format(b), ncol = 16L, byrow = TRUE)))
  uuid <- sub("^(.{8})(.{4})(.{4})(.{4})(.{12})$", "\\1-\\2-\\3-\\4-\\5", id)
  ifelse(sample(c(TRUE, FALSE), n, replace = TRUE), id, uuid)
}

# Set one session wrapper, or remove it when only the class is given.
# Match names as R strings, even when the native locale can't encode them.
set_wrapper <- function(class, wrap, unwrap) {
  config <- getOption("rws", list())
  wrappers <- config$wrappers
  wrappers <- wrappers[!names(wrappers) %in% class]
  if (!missing(wrap)) {
    pair <- list(wrap = wrap, unwrap = unwrap)
    wrappers <- c(wrappers, setNames(list(pair), class))
  }
  config$wrappers <- wrappers
  options(rws = config)
}

has_row_map <- function(bytes) has_feature(bytes, "row_maps")

roundtrip <- function(x) {
  rws_unserialize(rws_serialize(x, compress = FALSE))
}

expect_roundtrip <- function(x) {
  expect_identical(roundtrip(x), x)
}

same_object <- function(x, y) {
  .Call(native_routines()$same_object, x, y)
}

# Whether two environments hold one promise under 'name', which is asked
# without evaluating it.
same_promise <- function(name, x, y) {
  .Call(rws:::r_rws_same_promise, name, x, y)
}

is_altrep <- function(x) {
  .Call(native_routines()$is_altrep, x)
}

altrep_data1 <- function(x) {
  .Call(native_routines()$altrep_data1, x)
}

# The strings that R has made so far of the numbers behind 'x', which it
# converts one at a time as they are asked for: NULL before the first.
altrep_data2 <- function(x) {
  .Call(native_routines()$altrep_data2, x)
}

# Whether 'x' is one of R's compact integer sequences that nothing has
# expanded into memory yet.
unexpanded_sequence <- function(x) {
  is_altrep(x) && grepl("(compact)", capture.output(.Internal(inspect(x)))[1L], fixed = TRUE)
}

# An environment that is a user-defined database with no variables: what
# attach() makes of a table of functions that C code gives it.
database_env <- function() {
  attach(.Call(native_routines()$database), name = "rws:database", warn.conflicts = FALSE)
  on.exit(detach("rws:database"))

  as.environment("rws:database")
}

# How often a database of database_env() has been asked for its variables.
database_listings <- function() {
  .Call(native_routines()$database_listings)
}

# Assigning 'b' fails after earlier assignments, as a database backend can.
database_assignments <- function() {
  .Call(native_routines()$database_assignments)
}

# Leave the variable 'name' of 'env' with a cell that holds no value, which
# R code cannot do: ls() still lists it, and get() finds no such object.
unbind_cell <- function(env, name) {
  invisible(.Call(rws:::r_rws_unbind_cell, env, name))
}

# What the tests need of C that takes nothing of rws is in a library of its
# own, which the package knows nothing of: see suite/helper.c. What is kept
# of it here is its routines once it is loaded, or else why it is not:
# 'skip' where there is nothing to build it with, 'error' where the build
# failed.
native_library <- new.env(parent = emptyenv())

# Where suite/helper.c is, found as this file is sourced: from tests/, as
# the suite runs, or from the directory above, as the scripts in tools/ do.
# A caller can be in another directory by the time it asks for a routine.
native_source <- file.path(c("suite", file.path("tests", "suite")), "helper.c")
native_source <- normalizePath(native_source[file.exists(native_source)], winslash = "/")

# The routines of the library, which is built and loaded the first time
# that a test in this process asks for them.
native_routines <- function() {
  if (length(ls(native_library)) == 0L)
    load_native_library()

  # skip() is the harness's: a script in tools/ has none, and stops
  if (!is.null(native_library$skip) && exists("skip", mode = "function"))
    skip(native_library$skip)

  if (!is.null(native_library$skip))
    stop(native_library$skip)

  if (!is.null(native_library$error))
    stop(native_library$error)

  native_library$routines
}

# Builds the library in a directory of its own under the session's
# temporary one, so that nothing is left where the tests are, and loads it.
load_native_library <- function() {
  if (length(native_source) != 1L)
    stop("suite/helper.c was not found from where suite/helper.R was sourced")

  dir <- tempfile("rws-native-")
  dir.create(dir)
  stopifnot(file.copy(native_source, dir))

  # make is given these paths, and takes a backslash for an escape
  dir <- normalizePath(dir, winslash = "/")

  path <- file.path(dir, paste0("rwstests", .Platform$dynlib.ext))
  args <- c("CMD", "SHLIB", "-o", shQuote(path), shQuote(file.path(dir, "helper.c")))
  output <- suppressWarnings(system2(file.path(R.home("bin"), "R"), args, stdout = TRUE, stderr = TRUE))

  if (is.null(attr(output, "status")) && file.exists(path)) {
    native_library$routines <- getDLLRegisteredRoutines(dyn.load(path))$.Call
    return(invisible())
  }

  # An R whose packages were installed from binaries may have nothing to
  # build with, and the tests that need the library are skipped. Where
  # there is a make to run, the build itself failed, and so do they.
  if (nzchar(Sys.which("make")))
    native_library$error <- paste(c("the suite's own library was not built:", output), collapse = "\n")
  else
    native_library$skip <- "there is no make to build the suite's own library with"

  invisible()
}

# An object whose writing is a callback: a compiled function with one that
# is not compiled among its constants. R's serialization writes compiled
# code, and runs the compiler on a function that is not while a package
# that asks for that is being built, which this turns on until 'frame'
# ends: see runs_code() in src/rws-write.c. A builtin or a function whose
# constants are plain values is no callback, and neither is this once
# 'frame' has ended.
calls_back <- function(frame = parent.frame()) {
  if (!compiler::compilePKGS(TRUE))
    do.call(on.exit, list(quote(compiler::compilePKGS(FALSE)), TRUE, FALSE), envir = frame)

  compiler::cmpfun(holds_constant(as.function(alist(NULL), envir = baseenv())))
}

# A function with 'value' among the constants of its compiled code.
holds_constant <- function(value) {
  as.function(list(as.call(list(as.name("identity"), value))), envir = baseenv())
}

# An ALTREP vector of the integers in 'x'. What R's serialization writes of
# it is an environment with a copy of 'x' in it, both of which are made for
# the occasion: nothing holds them once they have been written.
fresh_state <- function(x) {
  .Call(native_routines()$fresh_state, x)
}

# An ALTREP vector whose state is 'env', which R's serialization writes as
# an object that the vector refers to. When R reads the vector back, its
# class sets element 100 of the doubles in 'env$value' to -1, or that of
# strings to the first of them. The class also comes under the package that
# R's own classes are of, "base", or under the name of one of those,
# "deferred_string".
changing_state <- function(env, name = "changing_state", package = "rws tests") {
  .Call(native_routines()$changing_state, env, name, package)
}

# An ALTREP vector that holds the doubles or strings 'value', and sets
# element 100 (the last element if shorter) to 'to' when R's serialization
# writes it. Nothing that it writes is an object a reader hands to other code.
changing_when_written <- function(value, to = -1) {
  .Call(native_routines()$changing_when_written, value, as.vector(to, typeof(value)))
}

# An ALTREP vector that holds 'list', and puts 'value' in its position
# 'at' when R's serialization writes it: the list itself is changed, and
# every list that has it as an element with it. A list that has the
# vector in it is given as an environment, which is assigned the list as
# 'value' once it has all its elements.
replacing_when_written <- function(list, at, value) {
  .Call(native_routines()$replacing_when_written, list, as.integer(at), value)
}

# An ALTREP list of the elements of 'x', of class 'class', that counts how
# often its Length method is called. R 4.3 has the first such lists.
counting_list <- function(x, class) {
  out <- .Call(native_routines()$counting_list, x, class)
  if (is.null(out))
    skip("this R has no ALTREP lists")
  out
}

# An ALTREP list of an external pointer and a cell with 'value' that, once
# start_forgetting() is called, drops the one when it is asked for the other.
forgetful_list <- function(value) {
  out <- .Call(native_routines()$forgetful_list, value)
  if (is.null(out))
    skip("this R has no ALTREP lists")
  out
}

start_forgetting <- function(x) {
  invisible(.Call(native_routines()$start_forgetting, x))
}

length_calls <- function(x) {
  altrep_data2(x)[[1L]]
}

# An ALTREP vector of the integers in 'x', of class "hexmode" and with names,
# and with the S4 bit if 's4' says so. R's serialization writes the strings
# that format() makes of it, which are in base 16 only if format() finds that
# class, and it is read back from those. It is an error to write it if the
# class does not find the names. 'class' can put another before "hexmode",
# whose format() method then runs in R's serialization.
formatted_state <- function(x, s4 = FALSE, class = "hexmode") {
  .Call(native_routines()$formatted_state, x, s4, class)
}

# One of R's wrappers around 'x' that has none of its attributes, which 'x'
# keeps, as unclass() can leave.
hiding_view <- function(x) {
  view <- .Internal(wrap_meta(x, 1L, 1L))
  attributes(view) <- NULL

  view
}

# What rws_serialize() makes of 'x' when R collects at every allocation, so
# that an object is gone as soon as nothing holds it, and the next one is
# made where it was. The setting is put back to what it was.
serialize_collecting <- function(x, compress = FALSE) {
  old <- gctorture(TRUE)
  on.exit(gctorture(old))

  rws_serialize(x, compress = compress)
}

# The value of 'expr', and the message of each warning it gives, in order.
with_warnings <- function(expr) {
  messages <- character()
  value <- withCallingHandlers(expr, warning = function(cnd) {
    messages <<- c(messages, conditionMessage(cnd))
    invokeRestart("muffleWarning")
  })
  list(value = value, warnings = messages)
}

# Runs 'code' in a new R process that has 'file' and the libraries 'libs',
# to keep the other packages and hooks of the test process out of it.
in_fresh_session <- function(code, file = tempfile(), libs = .libPaths()) {
  script <- tempfile(fileext = ".R")
  on.exit(unlink(script))
  setup <- c("args <- commandArgs(TRUE)", ".libPaths(args[-1])", "file <- args[[1]]")
  writeLines(c(setup, deparse(substitute(code))), script)
  args <- c("--vanilla", shQuote(c(script, file, libs)))
  expect_identical(system2(file.path(R.home("bin"), "Rscript"), args), 0L)
}

# A function whose environment is the global environment rather than the
# environment of the test defining it, which would otherwise be serialized.
global_fn <- function(fn) {
  environment(fn) <- globalenv()
  fn
}

# Call 'fn' from the global environment. The promises for its arguments
# then refer to that, and not to the environment of the test, which would
# be serialized along with a frame of the call and changes as the test runs.
global_call <- function(fn, ...) {
  eval(as.call(list(fn, ...)), globalenv())
}

# A pairlist cell built directly, for shapes R code cannot otherwise produce.
cons <- function(car, cdr, call = FALSE) {
  .Call(native_routines()$cons, car, cdr, call)
}

# The pairlist cell 'x' with 'tag' as its tag, which need be no symbol.
set_tag <- function(x, tag) {
  .Call(native_routines()$set_tag, x, tag)
}

# The first value of a pairlist, or NULL for anything else.
car <- function(x) {
  .Call(native_routines()$car, x)
}

cdr <- function(x) {
  .Call(native_routines()$cdr, x)
}

# An external pointer that is not NULL, with the tag and the protected
# value given.
new_extptr <- function(tag, prot) {
  .Call(native_routines()$new_extptr, tag, prot)
}

extptr_is_null <- function(x) {
  .Call(native_routines()$extptr_is_null, x)
}

new_weakref <- function(key, value) {
  .Call(native_routines()$new_weakref, key, value)
}

# Has the character vector 'x' hand out its elements as C code asks for
# them, all at once: an ALTREP one makes them all.
force_strings <- function(x) {
  invisible(.Call(native_routines()$force_strings, x))
}

# An object of type "object" without the S4 bit, as S7 creates.
bare_object <- function() {
  .Call(native_routines()$bare_object)
}

# A closure whose environment holds 'value' as a forced promise.
capture <- function(value) {
  force(value)
  function() value
}
environment(capture) <- globalenv()

# An environment, a closure, or a promise of 'code' that is yet to be
# evaluated, with NULL where its environment goes. Only C code makes these:
# igraph 1.5.0 kept such an environment in every graph. A promise comes in
# a list, since R evaluates one that a variable is bound to.
without_environment <- function(type, code = NULL) {
  made <- list(.Call(rws:::r_rws_without_environment, type, code))
  if (type == "promise") made else made[[1L]]
}

# A copy of an environment that holds the promises of the original, and
# not promises like them: attach() makes one.
attached_copy <- function(env) {
  name <- "rws:attached_copy"
  copy <- attach(env, name = name, warn.conflicts = FALSE)
  detach(name, character.only = TRUE)
  copy
}

# A function without source references. Those hold the text of the whole
# file a function was defined in, which makes its serialization large.
sourceless_fn <- function() {
  as.function(alist(x = , x + 1), envir = globalenv())
}

# Compares bit for bit: unlike expect_identical(), this tells 0 from -0, and
# one NA or NaN from another.
expect_compressed_roundtrip <- function(x) {
  out <- rws_unserialize(rws_serialize(x, compress = TRUE))
  expect_true(identical(out, x, num.eq = FALSE, single.NA = FALSE))
}

compression_ratio <- function(x) {
  length(rws_serialize(x, compress = TRUE)) / length(rws_serialize(x, compress = FALSE))
}

# The number of Zstandard frames that 'x' is compressed into. Each starts
# with the same four bytes, which the objects of the tests that count do
# not produce anywhere else.
zstd_frames <- function(x) {
  length(frame_starts(rws_serialize(x, compress = TRUE)))
}

# Where those frames start in 'bytes'.
frame_starts <- function(bytes) {
  magic <- as.raw(c(0x28, 0xb5, 0x2f, 0xfd))
  starts <- seq_len(length(bytes) - 3L)

  which(
    bytes[starts] == magic[[1]] &
      bytes[starts + 1L] == magic[[2]] &
      bytes[starts + 2L] == magic[[3]] &
      bytes[starts + 3L] == magic[[4]]
  )
}

# A frame that a Zstandard decoder skips, whatever it holds.
skippable_frame <- function(held) {
  c(as.raw(c(0x50, 0x2a, 0x4d, 0x18)), writeBin(length(held), raw(), size = 4L), held)
}

# Frames that add nothing to what a Zstandard decoder gives: some of the kind
# that it skips, one with no data, and another that does not say so.
empty_frames <- function() {
  c(
    lapply(list(raw(), as.raw(1:4), raw(60)), skippable_frame),
    list(
      as.raw(c(0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x00, 0x01, 0x00, 0x00)),
      as.raw(c(0x28, 0xb5, 0x2f, 0xfd, 0x00, 0x58, 0x01, 0x00, 0x00))
    )
  )
}

# 'bytes' with 'extra' ahead of the byte at 'at', which is in what block
# number 'block' stores, or just after it. The size that the block gives
# for that grows by as much. See written_blocks().
grown_block <- function(bytes, block, at, extra) {
  blocks <- written_blocks(bytes)
  payload <- blocks$payload[[block]]
  start <- length(file_header(bytes)) + 1L + sum(blocks$written[seq_len(block - 1L)])
  stored <- start + blocks$written[[block]] - payload
  stream <- without_digest(bytes)

  with_digest(c(
    stream[seq_len(payload - length(varints(stored)) - 1L)],
    varints(stored + length(extra)),
    stream[payload - 1L + seq_len(at - payload)],
    extra,
    stream[at - 1L + seq_len(length(stream) - at + 1L)]
  ))
}

# Check the wire assignments independently of the C reader and writer.
feature_bits <- c(
  blocks = 0L, encoding = 1L, dictionaries = 2L, custom = 3L,
  chunks = 4L, payloads = 5L, shadowed = 6L, frame_cells = 7L,
  promise_state = 8L,
  prefix = 9L, adjacent = 10L, records = 11L, string_planes = 12L, hex = 13L, string_deltas = 14L,
  grid = 15L, patches = 16L, palette = 17L, delta = 18L, float32 = 19L,
  float32_strides = 20L, scales = 21L, predict = 22L, ordered = 23L,
  columns = 24L, derived = 25L, sums = 26L, ratios = 27L,
  shared_dictionaries = 28L, decimal_prediction = 29L, mapped_keys = 30L, long_keys = 31L,
  recycled = 32L, transpose = 33L, missing_masks = 34L, row_maps = 35L, row_pins = 36L,
  matrix_rows = 37L, matrix_column = 38L, wide = 39L, wide_rows = 40L, matrix_selections = 41L, qr = 42L,
  contexts = 43L, large_contexts = 44L, context_steps = 45L, dominant = 46L, changes = 47L, rle = 48L,
  column_order = 49L, timestamps = 50L, fit = 51L, glm = 52L, products = 53L, digits = 54L, dates = 55L,
  missing_terms = 56L, fit_corrections = 57L, string_rows = 58L, qr_lookups = 59L, logarithms = 60L,
  predictions = 61L, partitions = 62L, float32_lattice = 63L
)

# The bitmap follows the magic, content, version and bitmap length.
flags_byte <- 12L

has_feature <- function(bytes, name) {
  bit <- feature_bits[[name]]
  i <- bit %/% 8L
  i < as.integer(bytes[11]) && bitwAnd(as.integer(bytes[flags_byte + i]), 2^(bit %% 8L)) != 0L
}

set_features <- function(bytes, ..., value = TRUE) {
  for (name in c(...)) {
    bit <- feature_bits[[name]]
    at <- flags_byte + bit %/% 8L
    stopifnot(at <= bitmap_end(bytes))
    mask <- as.raw(2^(bit %% 8L))
    bytes[at] <- if (value) bytes[at] | mask else bytes[at] & !mask
  }
  bytes
}

bitmap_end <- function(bytes) {
  11L + as.integer(bytes[11])
}

# Every stream ends with a digest of the bytes before it; see
# RWS_DIGEST_SIZE in src/rws-format.h. A test that changes a stream, or
# makes one, gives it the digest that it would have been written with,
# so that the reader decodes it.
digest_size <- 8L

without_digest <- function(bytes) {
  bytes[seq_len(length(bytes) - digest_size)]
}

with_digest <- function(stream) {
  c(stream, .Call(rws:::r_rws_digest, stream))
}

redigest <- function(bytes) {
  with_digest(without_digest(bytes))
}

# Replace just the length-prefixed bitmap. The versions of the writer
# begin immediately after it, even when the bitmap exceeds a machine word.
# The digest covers the bitmap, so the stream gets a new one.
with_bitmap <- function(bytes, bits) {
  redigest(c(bytes[1:10], as.raw(length(bits)), bits, bytes[-seq_len(bitmap_end(bytes))]))
}

# The versions of rws and R that wrote a stream follow its bitmap, after
# their length.
writer_end <- function(bytes) {
  end <- bitmap_end(bytes)
  end + 1L + as.integer(bytes[end + 1L])
}

file_header <- function(bytes) {
  size <- writer_end(bytes)
  if (has_feature(bytes, "encoding"))
    size <- size + 1L + as.integer(bytes[size + 1L])

  bytes[seq_len(size)]
}

# Whether this build packs doubles as whole numbers divided by a power of
# ten; see RWS_EXACT_DIVISION.
packs_decimals <- function() {
  .Call(rws:::r_rws_exact_division)
}

# Whether a writer predicts the logarithms of an earlier column.
computes_logarithms <- function() {
  .Call(rws:::r_rws_logarithms_exact)
}

# Whether 'bytes' has one replayed matrix of 'rows' rows whose columns are
# of 'kinds': 1 for one that is replayed, 0 for one written as it is. The
# marker, the dimensions, the flags and a byte per column are in a block
# that is stored as it is.
replayed_as <- function(bytes, rows, kinds) {
  marker <- as.raw(c(245, rep(255, 8), 1))
  found <- 0L
  for (flags in 0:3) {
    layout <- c(marker, varints(c(rows, length(kinds))), as.raw(c(flags, kinds)))
    found <- found + length(grepRaw(layout, bytes, fixed = TRUE, all = TRUE))
  }
  found == 1L
}

all_replayed <- function(bytes, rows, columns) {
  replayed_as(bytes, rows, rep(1, columns))
}

# Whether this build replays QR matrices whose steps round twice, and
# those whose steps round once: its arithmetic is exact, and so is the loop
# that rounds that way.
qr_roundings <- function() {
  setNames(.Call(rws:::r_rws_qr_exact), c("twice", "once"))
}

# Whether this build replays every QR matrix, whichever way its steps round.
replays_qr <- function() {
  all(qr_roundings())
}

# Whether this build computes the vectors of a glm() fit from the rest of
# it, whatever its link function: its arithmetic is exact, and so is the
# exponential that it has for the C library's.
computes_glm <- function() {
  packs_decimals() && .Call(rws:::r_rws_exp_exact)
}

# Computes the fused steps of a replay, until 'frame' ends, as on a
# processor without FMA instructions ("without_fma"), as on one whose C
# library's fma() rounds twice ("rounds_twice"), as on one whose loops of
# four steps round the other way ("four_otherwise"), or as on one that has
# no steps that round once ("never_once"), which refuses fused ones.
fused_machines <- c("without_fma", "rounds_twice", "four_otherwise", "never_once")
scope_fused_steps <- function(machine = fused_machines, frame = parent.frame()) {
  value <- match(match.arg(machine, fused_machines), fused_machines)
  before <- .Call(rws:::r_rws_qr_test_machine, value)
  do.call(on.exit, list(call(".Call", rws:::r_rws_qr_test_machine, before), TRUE, FALSE), envir = frame)
}

# Whether arithmetic treats subnormals as zero.
flushes_subnormals <- function() {
  .Machine$double.xmin / 2 == 0
}

# Has it do so until 'frame' ends, as after a shared library that was linked
# with -ffast-math is loaded. Valgrind does not follow that setting.
scope_flushed_subnormals <- function(frame = parent.frame()) {
  flush <- native_routines()$flush_subnormals
  do.call(on.exit, list(call(".Call", flush, FALSE), TRUE, FALSE), envir = frame)
  .Call(flush, TRUE)
  skip_if_not(flushes_subnormals())
}

# Whether arithmetic rounds down, and not to nearest.
rounds_down <- function() {
  1 - .Machine$double.eps / 64 < 1
}

# Has it do so until 'frame' ends. Valgrind does not follow that mode either.
scope_rounding_down <- function(frame = parent.frame()) {
  down <- native_routines()$round_down
  do.call(on.exit, list(call(".Call", down, FALSE), TRUE, FALSE), envir = frame)
  .Call(down, TRUE)
  skip_if_not(rounds_down())
}

# Whether the fits of this session are computed by R's own BLAS, which
# rounds a step of a QR matrix in one of the two ways that a replay knows.
# Another BLAS may round some rows in neither way. Its matrices come back
# to the bit all the same, but the tests do not count on how many bytes
# they take (tools/qr-replay.md).
own_blas <- function() {
  # R names no BLAS on Windows, where it loads the Rblas.dll it came with.
  if (.Platform$OS.type == "windows")
    return(TRUE)

  grepl("Rblas", extSoftVersion()[["BLAS"]], fixed = TRUE)
}

# Whether the body of a closure is bytecode.
is_compiled <- function(fn) {
  typeof(.Internal(bodyCode(fn))) == "bytecode"
}

# What R's own serialization makes of an object says everything about it
# that R keeps, down to the order of its attributes, and nothing about what
# it shares with other objects.
expect_serialized_alike <- function(x, y) {
  # not expect_identical(), which would print megabytes of bytes that differ
  expect_true(identical(serialize(x, NULL), serialize(y, NULL)))
}

# The same for a fit that R computed. Before R 4.1.1, R writes the ALTREP
# wrappers that it puts around the matrices of a fit even when they carry
# no useful metadata (R's PR#18142), and rws does not keep those. Version 2
# has what is in them without the wrappers.
expect_model_alike <- function(x, y) {
  if (getRversion() >= "4.1.1")
    return(expect_serialized_alike(x, y))

  expect_true(identical(serialize(x, NULL, version = 2L), serialize(y, NULL, version = 2L)))
}

# Change a tag in either serializer's output to make attributes that
# R's setters would replace or reject.
rename_tag <- function(bytes, from, to) {
  at <- grepRaw(from, bytes, fixed = TRUE, all = TRUE)
  expect_length(at, 1L)
  tag <- charToRaw(to)
  expect_length(tag, nchar(from, "bytes"))
  bytes[at + seq_along(tag) - 1L] <- tag
  bytes
}

# An object comes back from rws, compressed or not, as what R's own
# serialization has of the original. For an object that holds environments,
# which are never identical() to the ones they were read from.
expect_kept <- function(x) {
  expect_serialized_alike(roundtrip(x), x)
  expect_serialized_alike(rws_unserialize(rws_serialize(x, compress = TRUE)), x)
}

# Attributes can outlive their original class and shape.
check_stored_attribute <- function(x, name) {
  value <- attr(x, name, exact = TRUE)
  expect_false(is.null(value))
  if (isS4(x))
    expect_true(methods::validObject(x))

  # Read the name and value as new items and again as references.
  for (mode in c("none", "fast", "balanced", "compact")) {
    pair <- list(x, value)
    for (items in list(pair, list(as.name(name), value, x))) {
      out <- rws_unserialize(rws_serialize(items, compress = mode))
      expect_identical(out, items)
      expect_serialized_alike(out, items)
      y <- if (length(out) == 2L) out[[1L]] else out[[3L]]
      expect_true(same_object(attr(y, name, exact = TRUE), out[[2L]]))
      if (isS4(y))
        expect_true(methods::validObject(y))
    }
  }
}

# Switch the session to a Latin-1 locale, under whichever name this
# platform has for one. Returns whether that worked.
set_latin1_locale <- function() {
  for (name in c("en_US.ISO8859-1", "en_US.ISO-8859-1", "en_US.iso88591", "English_United States.1252")) {
    suppressWarnings(Sys.setlocale("LC_CTYPE", name))
    if (isTRUE(l10n_info()[["Latin-1"]]))
      return(TRUE)
  }

  FALSE
}

# The name of the native encoding in the header of what rws wrote, and ""
# where the header has none.
written_encoding <- function(bytes) {
  rawToChar(file_header(bytes)[-seq_len(writer_end(bytes) + 1L)])
}

# The name that R's own serialization puts in its header: two bytes for the
# format, three integers, and then the name with its length before it.
r_encoding <- function() {
  bytes <- serialize(NULL, NULL, version = 3L)
  size <- readBin(bytes[15:18], "integer", endian = "big")
  rawToChar(bytes[18L + seq_len(size)])
}

# Twice, as the second call may go by what the first one left behind.
expect_encoding_as_r <- function() {
  expect_identical(written_encoding(rws_serialize(1)), r_encoding())
  expect_identical(written_encoding(rws_serialize(1)), r_encoding())
}

# What rws_unserialize() makes of 'bytes' against what unserialize() makes
# of 'r_bytes', down to the bytes and the marks of their strings. As above,
# twice.
expect_read_as_r <- function(bytes, r_bytes) {
  expected <- suppressWarnings(unserialize(r_bytes))

  for (pass in 1:2) {
    out <- suppressWarnings(rws_unserialize(bytes))
    expect_identical(lapply(out, charToRaw), lapply(expected, charToRaw))
    expect_identical(Encoding(out), Encoding(expected))
  }
}

# The locales that this platform has of those that the tests change
# between. The session is left in the last of them.
usable_locales <- function() {
  candidates <- c(
    "C",
    "C.UTF-8",
    "en_US.UTF-8",
    "en_US.ISO8859-1",
    "en_US.ISO-8859-1",
    "en_US.iso88591",
    "en_US.ISO8859-15",
    "en_US.ISO-8859-15",
    "en_US.iso885915",
    "English_United States.1252",
    "English_United States.utf8",
    # a second code page, for Windows before R had UTF-8 there
    "Russian_Russia.1251"
  )

  Filter(function(name) suppressWarnings(Sys.setlocale("LC_CTYPE", name)) != "", candidates)
}

# A locale whose encoding R has another name for than it has for that of
# the locale the session is in, or NULL. The session stays in its locale.
locale_of_another_encoding <- function() {
  initial <- Sys.getlocale("LC_CTYPE")
  name <- r_encoding()

  # On Windows, R before 4.2 keeps the code page of the locale before in a
  # locale that names none. A session in such a locale cannot be brought
  # back to the encoding it has, so it is left where it is.
  old_windows <- .Platform$OS.type == "windows" && getRversion() < "4.2.0"
  if (old_windows && !grepl(".", initial, fixed = TRUE))
    return(NULL)

  # for the same reason, each is gone to from the locale the session is in
  found <- NULL
  for (locale in usable_locales()) {
    Sys.setlocale("LC_CTYPE", initial)
    Sys.setlocale("LC_CTYPE", locale)
    if (r_encoding() != name) {
      found <- locale
      break
    }
  }

  Sys.setlocale("LC_CTYPE", initial)
  found
}

# Change the locale as C code does, without R: see c_setlocale() in
# suite/helper.c. Returns whether there is such a locale.
c_setlocale <- function(name) {
  .Call(native_routines()$c_setlocale, name)
}

# Whether the locale that c_setlocale() sets is the one that R reads, shown
# by going to the locale 'other' and back. It is not where the package and
# R are linked against different C libraries, each with a locale of its own:
# on Windows, a package built with a toolchain for R 4.2 or later (UCRT),
# under an R before that (msvcrt).
c_locale_is_r_locale <- function(other) {
  initial <- Sys.getlocale("LC_CTYPE")
  reached <- c_setlocale(other) && !identical(Sys.getlocale("LC_CTYPE"), initial)
  c_setlocale(initial)

  reached
}

# Have R look at the locale again, which every call of Sys.setlocale() does
# whatever it sets.
r_checks_locale <- function() {
  suppressWarnings(Sys.setlocale("LC_COLLATE", Sys.getlocale("LC_COLLATE")))
}

# The name of the native encoding as the library gives it to a caller with
# room for 'size' bytes, which is "" if that is not enough.
native_encoding <- function(size = 64L) {
  .Call(rws:::r_rws_native_encoding, size)
}

# The sizes of the allocations of 4096 bytes and more that R made for
# 'expr', as Rprofmem() saw them.
large_allocations <- function(expr) {
  log <- tempfile()
  Rprofmem(log, threshold = 4096)
  tryCatch(expr, finally = Rprofmem(NULL))

  lines <- readLines(log)
  unlink(log)
  as.numeric(sub(" .*$", "", grep("^[0-9]", lines, value = TRUE)))
}

# A workspace of 160 MB in vectors that are each well short of what goes
# by between two looks for an interrupt.
long_workspace <- function() {
  workspace <- new.env(parent = emptyenv())
  for (i in 1:40)
    assign(paste0("v", i), runif(5e5), envir = workspace)
  workspace
}

# Bytes that no compressor can make smaller.
random_raw <- function(n) {
  as.raw(sample.int(256L, n, replace = TRUE) - 1L)
}

# Integers and doubles made of such bytes, which do not pack either. A
# double of them can be a NaN, so what is made of these is compared bit for
# bit.
random_integers <- function(n) {
  readBin(random_raw(4L * n), "integer", n)
}

random_doubles <- function(n) {
  readBin(random_raw(8L * n), "double", n)
}

# Sets the seed of the tables of values to the eight bytes 'seed' until
# 'frame' ends, and returns what it was.
scope_hash_seed <- function(seed, frame = parent.frame()) {
  old <- .Call(rws:::r_rws_hash_seed, seed)
  do.call(on.exit, list(call(".Call", rws:::r_rws_hash_seed, old), TRUE, FALSE), envir = frame)
  invisible(old)
}

# 'count' words h that the multiplier C of the dictionaries' hashes and
# of rws_value_slot() takes to consecutive numbers, so that the top bits
# of h * C, which pick a slot, are the same for all of them:
# h = h0 + j * C^-1 modulo 2^64. Words are rows of four 16-bit limbs,
# least significant first, which keeps every product exact.
hash_multiples <- function(count) {
  inverse <- c(0x733d, 0x9937, 0x83e1, 0xf1de)
  start <- c(0xdef1, 0x9abc, 0x5678, 0x1234)
  j <- seq_len(count) - 1
  h <- matrix(0, count, 4L)
  carry <- 0
  for (i in 1:4) {
    sum <- start[i] + j * inverse[i] + carry
    h[, i] <- sum %% 65536
    carry <- sum %/% 65536
  }
  h
}

# Some 16,000 whole numbers that a table slotted by the top bits of their
# products with C, and no seed, has start in 1/256 of its slots. One more
# is one more in the bits of an integer, and 8 in those of a double from
# 2^49. The double nearest to C / 2^64 is close enough to tell them apart.
clustered_numbers <- function(real = FALSE) {
  apart <- ((if (real) 8 else 1) * (0x9e3779b97f4a7c15 / 2^64)) %% 1
  steps <- seq_len(2^22)
  steps <- steps[(steps * apart) %% 1 < 2^-8]
  if (real) 2^49 + steps else steps
}

limbs_as_doubles <- function(limbs) {
  limbs <- as.vector(t(limbs))
  readBin(as.raw(rbind(limbs %% 256, limbs %/% 256)), "double", length(limbs) / 4, endian = "little")
}

# What a float32 array holds of 'x': the nearest float to each element.
as_float32 <- function(x) {
  readBin(writeBin(x, raw(), size = 4L), "double", length(x), size = 4L)
}

# The frame that Zstandard makes of 'bytes'.
zstd_frame <- function(bytes) {
  .Call(rws:::r_rws_zstd_frame, bytes, FALSE)
}

# The frame that the library writes to hold 'bytes' as they are, without
# asking Zstandard, or no bytes if it writes no such frame for that many.
raw_frame <- function(bytes) {
  .Call(rws:::r_rws_zstd_frame, bytes, TRUE)
}

# Elements with the bytes of 'planes', which has a vector for each byte of
# an element, starting with the byte that comes first in memory: integers
# if there are four of them, and doubles if there are eight.
from_planes <- function(planes) {
  bytes <- as.vector(do.call(rbind, planes))
  readBin(bytes, if (length(planes) == 4L) "integer" else "double", n = length(planes[[1]]))
}

# Elements for the tests of what one block's planes say about the next. The
# highest byte of each element counts up from one element to the next, or
# the highest two of a double are those of a number from 1 to 2. Each byte
# below those is noise where 'noisy' says so, and counts up where it does
# not, which compresses to next to nothing. No such elements can be packed.
plane_elements <- function(count, noisy) {
  counting <- as.raw(seq_len(count) %% 256L)
  planes <- lapply(noisy, function(noise) if (noise) random_raw(count) else counting)

  high <- list(counting)
  if (length(noisy) == 6L)
    high <- list(rep(as.raw(0xf0), count), rep(as.raw(0x3f), count))

  from_planes(c(planes, high))
}

# What a writer gives when it writes to a file.
written_bytes <- function(x, compress = FALSE) {
  file <- tempfile()
  on.exit(unlink(file))
  rws_write(x, file, compress = compress)

  readBin(file, "raw", file.size(file))
}

# The varints that 'values' are written as, one after another.
varints <- function(values) {
  bytes <- NULL
  repeat {
    more <- values >= 128
    bytes <- rbind(bytes, values %% 128 + 128 * more)
    if (!any(more, na.rm = TRUE))
      break
    values <- ifelse(more, values %/% 128, NA)
  }

  as.raw(bytes[!is.na(bytes)])
}

# What the elements of a character vector are written as, where each is NA
# or one of 'distinct', the strings written before them and no others.
reference_bytes <- function(x, distinct) {
  ids <- match(x, distinct) - 1
  varints(ifelse(is.na(x), 0, ids * 2 + 1))
}

# How many times this process has asked the system to write, where Linux
# keeps count of that, and NA anywhere else.
write_calls <- function() {
  io <- tryCatch(suppressWarnings(readLines("/proc/self/io")), error = function(cnd) character())

  count <- sub("^syscw: ", "", grep("^syscw: ", io, value = TRUE))
  if (length(count) != 1L)
    return(NA_real_)

  as.numeric(count)
}

# Whether this process runs under valgrind, which preloads libraries of its
# own into the program it runs.
under_valgrind <- function() {
  grepl("vgpreload", Sys.getenv("LD_PRELOAD"), fixed = TRUE)
}

# Whether SIGINT interrupts this process. One that a script starts with '&'
# ignores it from the start, which R leaves as it is.
takes_sigint <- function() {
  tryCatch(
    {
      tools::pskill(Sys.getpid(), tools::SIGINT)
      # far longer than a signal to oneself takes, and cut short by it
      Sys.sleep(1)
      FALSE
    },
    interrupt = function(condition) TRUE
  )
}

# Writing to memory and writing to a file take different ways through a
# writer, and have to come to the same bytes.
expect_serialized_as_written <- function(x, compress = FALSE) {
  # not expect_identical(), which would print megabytes of bytes that differ
  expect_true(identical(rws_serialize(x, compress = compress), written_bytes(x, compress)))
}

# How many of the bytes that rws_serialize() makes of 'x' are left in the
# vectors of 'x' until the end, rather than copied into the writer's buffer
# or among the blocks it has written.
borrowed_size <- function(x, compress = FALSE) {
  .Call(rws:::r_rws_borrowed_size, x, compress)
}

# How many bytes of the vectors of 'x' rws_serialize() copies to compare
# later vectors with, rather than leave them where they are until it is
# done: the payloads that an equal vector can refer to, the shorter vectors
# whose copies can share a block, and the keys of derived columns and of row
# maps. A vector that several of them hold counts once where they share
# a copy of it, and once for each otherwise.
history_copies <- function(x, compress = TRUE) {
  .Call(rws:::r_rws_history_copies, x, compress)
}

# How many bytes the copies take that the keys of derived columns hold once
# 'x' is written, whichever other history shares them.
key_copies <- function(x, compress = TRUE) {
  .Call(rws:::r_rws_key_copies, x, compress)
}

# How many bytes of working space rws_serialize() gave back between two
# objects of 'x', and how many it still holds once 'x' is written: of the
# space of its trials, of the one that a trial puts aside for another, and
# of the plan that a trial keeps for the write.
work_space <- function(x, compress = TRUE) {
  out <- .Call(rws:::r_rws_work_space, x, compress)
  matrix(out, 2L, byrow = TRUE, dimnames = list(c("released", "held"), c("scratch", "aside", "plan")))
}

# The same for the arrays that the trials of the context model take, which
# are apart from that space: the bytes given back while 'x' was written, and
# those still held once it is.
context_space <- function(x, compress = "compact") {
  out <- .Call(rws:::r_rws_context_space, x, compress)
  c(released = out[[1L]], held = out[[2L]])
}

# Whether the writer still has the counts of a sample, which those trials
# take apart from their arrays, once 'x' is written.
holds_counts <- function(x) {
  .Call(rws:::r_rws_context_space, x, "compact")[[3L]] != 0
}

# How many bytes of the vectors it makes rws_unserialize() copies to decode
# later vectors with, rather than leave them where they are: the payloads
# that an equal vector refers to, and the keys of derived columns, row
# maps, contexts and column blocks once it copies those.
read_copies <- function(bytes) {
  .Call(rws:::r_rws_read_copies, bytes)[[1L]]
}

# How many of the vectors it has made rws_unserialize() holds once it has
# read everything, because a key points into them: until then nothing else
# may be keeping them alive. An error if a key that is not a copy points
# anywhere but into a vector held for it alone, or a vector is held for
# no key.
read_holds <- function(bytes) {
  .Call(rws:::r_rws_read_copies, bytes)[[2L]]
}

# How many bytes rws_unserialize() still has, once it has read everything,
# of the arrays that it decodes columns coded from their contexts in.
read_arrays <- function(bytes) {
  .Call(rws:::r_rws_read_copies, bytes)[[3L]]
}

# What the library's shuffle makes of 'bytes' as elements of 'width' bytes,
# or what its unshuffle does. The bytes are read 'source_offset' bytes into
# one vector and written 'dest_offset' bytes into another, which is what
# comes back: the bytes before and after them are 0xa5 if nothing but the
# result was written.
shuffle_bytes <- function(bytes, width, unshuffle = FALSE, source_offset = 0L, dest_offset = 0L) {
  .Call(rws:::r_rws_shuffle, c(raw(source_offset), bytes), source_offset, dest_offset, width, unshuffle)
}

# What the library packs the integers of 'x' into. The bytes are written
# 'dest_offset' bytes into what comes back, and as with shuffle_bytes() the
# bytes before and after them are 0xa5 if nothing else was written.
pack_integers <- function(x, dest_offset = 0L) {
  .Call(rws:::r_rws_pack, x, dest_offset)
}

# What the library unpacks 'packed' into if those are the bytes that the
# integers of 'like' pack into, when it reads them 'source_offset' bytes
# into an allocation.
unpack_integers <- function(packed, like, source_offset = 0L) {
  .Call(rws:::r_rws_unpack, packed, like, source_offset)
}

# The bytes that whole numbers below 2^32 pack into at 'bits' bits each: the
# bits of each number from its lowest, one number after another, in bytes
# that fill from their lowest bit.
packed_codes <- function(codes, bits) {
  # intToBits() takes numbers below 2^31, so it is given each half of a
  # number, and the sixteen bits of each make a column of 32 again
  halves <- rbind(codes %% 65536, codes %/% 65536)
  ones <- matrix(intToBits(halves) == 1, nrow = 32L)[1:16, , drop = FALSE]
  dim(ones) <- c(32L, length(codes))

  stream <- as.vector(ones[seq_len(bits), , drop = FALSE])
  packBits(c(stream, logical(-length(stream) %% 8L)), "raw")
}

# The integer that is written at 'at' in 'bytes' seven bits to a byte, and
# the place of the byte after it.
varint_at <- function(bytes, at) {
  value <- 0
  scale <- 1

  repeat {
    byte <- as.integer(bytes[[at]])
    at <- at + 1L
    value <- value + (byte %% 128L) * scale
    scale <- scale * 128

    if (byte < 128L)
      return(c(value, at))
  }
}

# Whether the prefix of a block of text reaches back past a block with a
# filter: it is longer than the text since the last one.
passes_filter <- function(bytes) {
  blocks <- written_blocks(bytes)
  since <- 0
  for (i in seq_len(nrow(blocks))) {
    if (blocks$filter[i] != "none") {
      since <- 0
      next
    }
    if (blocks$method[i] == 3L && readBin(bytes[blocks$payload[i] + 0:3], integer(), 1L) > since)
      return(TRUE)
    since <- if (blocks$size[i] >= 4096) since + blocks$size[i] else 0
  }
  FALSE
}

# The blocks of what was written with 'compress = TRUE', one to a row: the
# size that each decodes to, how it was written, and what that came to
# with its header. A block that was packed also has how: the bits of an
# element, the number of its special elements, the scale code of its
# elements, and its base. See the layout of a block in src/rws-format.h.
written_blocks <- function(bytes) {
  filters <- c(
    "none", "shuffle", "shuffle", "pack", "pack", "patches", "patches",
    "palette", "palette", "delta", "delta", "float32", "predict", "predict", "column", "column", "scales",
    "dominant", "dominant", "rle", "rle"
  )
  widths <- c(1, 4, 8, 4, 8)

  blocks <- list()
  at <- length(file_header(bytes)) + 1L

  while (at <= length(bytes) - digest_size) {
    start <- at

    size <- varint_at(bytes, at)
    at <- size[[2]]
    size <- size[[1]]

    method <- as.integer(bytes[[at]])
    at <- at + 1L
    codec <- method %% 16L
    filter <- if (codec == 2L) 17L + method %/% 16L else method %/% 16L + 1L

    data <- size
    bits <- special <- exponent <- base <- NA_real_
    if (filters[[filter]] == "pack") {
      packing <- as.integer(bytes[[at]])
      at <- at + 1L
      bits <- as.numeric(packing %% 64L)
      special <- as.numeric(packing %/% 64L)
      data <- ceiling(size / widths[[filter]] * bits / 8)

      # doubles have a power of ten ahead of the base, and their special
      # elements after it
      exponent <- 0
      if (widths[[filter]] == 8) {
        exponent <- as.numeric(bytes[[at]])
        at <- at + 1L
      }

      # the sign of a base is in its lowest bit
      base <- varint_at(bytes, at)
      at <- base[[2]]
      base <- if (base[[1]] %% 2 == 0) base[[1]] / 2 else -(base[[1]] + 1) / 2

      if (widths[[filter]] == 8)
        at <- at + 8L * as.integer(special)
    }

    if (codec != 0L || filters[[filter]] %in% c("patches", "palette", "delta", "float32", "predict", "column")) {
      data <- varint_at(bytes, at)
      at <- data[[2]]
      data <- data[[1]]
    }

    at <- at + data
    blocks[[length(blocks) + 1L]] <- data.frame(
      size = size,
      filter = filters[[filter]],
      method = method,
      compressed = codec != 0L && codec != 2L, # extended filters are stored
      written = at - start,
      payload = at - data,
      bits = bits,
      special = special,
      exponent = exponent,
      base = base,
      stringsAsFactors = FALSE
    )
  }

  do.call(rbind, blocks)
}

# How each block of 'x' that was packed was: see written_blocks().
packings <- function(x) {
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  blocks <- blocks[blocks$filter == "pack", c("bits", "special", "exponent", "base")]

  rownames(blocks) <- NULL
  blocks
}

# How the doubles of one block are packed if 'regular' are those that are
# whole numbers over ten to the power of 'exponent', and 'special' is the
# number of different elements among the rest.
packing_of <- function(regular, exponent, special) {
  wholes <- round(regular * 10^exponent)
  highest <- max(wholes) - min(wholes) + special

  bits <- 0
  while (highest >= 2^bits)
    bits <- bits + 1

  data.frame(bits = bits, special = as.numeric(special), exponent = as.numeric(exponent), base = min(wholes))
}

# The number of elements of the type of 'x' that fill a block.
block_length <- function(x) {
  2^18 / (if (is.double(x)) 8 else 4)
}

# How each full block of the data of a vector was written, which leaves
# out the few bytes around the data and a last block that is shorter.
payload_blocks <- function(x) {
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  blocks <- blocks[blocks$size == 2^18, c("filter", "compressed", "written")]

  rownames(blocks) <- NULL
  blocks
}

# The same for each block of 'x' as a vector of its own. The first block of
# a vector is tried every way, so this is what trying them all every way
# comes to.
payload_blocks_alone <- function(x) {
  size <- block_length(x)

  blocks <- list()
  for (start in seq(1, length(x) - size + 1, by = size))
    blocks[[length(blocks) + 1L]] <- payload_blocks(x[start:(start + size - 1)])

  do.call(rbind, blocks)
}
