# Tests tools/round-trip.R, and the use that tools/encodings.R makes of it.
# Run from the repository root:
#
#   Rscript tools/test-round-trip.R
#
# Needs no build of rws.

source(file.path("tools", "round-trip.R"))

directory <- tempfile()
dir.create(directory)

x <- c(1, 2, 3)
bytes <- as.raw(1:3)
wrong <- c(1, 2, 4)

# A reader that gives each of 'results' in turn, then the last of them.
reads <- 0
reader <- function(...) {
  results <- list(...)
  reads <<- 0
  function(bytes) {
    reads <<- reads + 1
    results[[min(reads, length(results))]]
  }
}

# The report, and the one file that a failure left since the last call.
seen <- character()
failure <- function(label, write, read, same = identical) {
  report <- check_round_trip(label, x, bytes, write, read, same, directory)
  path <- setdiff(list.files(directory, full.names = TRUE), seen)
  stopifnot(length(path) == 1, endsWith(report, paste("saved as", path)))
  seen <<- c(seen, path)
  list(report = report, path = path, saved = readRDS(path))
}

says <- function(failure, text) {
  grepl(text, failure$report, fixed = TRUE)
}

# An object that comes back is read once, and nothing is written or saved.
stopifnot(
  is.null(check_round_trip("same", x, bytes, function() stop("written again"), reader(x), identical, directory)),
  reads == 1,
  length(list.files(directory)) == 0
)

# A read that goes wrong once: the second gives the original.
once <- failure("first read", write = function() bytes, read = reader(wrong, x))
stopifnot(
  says(once, "'first read' did not come back as it was written: the first read went wrong"),
  says(once, "a second read of the same bytes gives the original: TRUE"),
  says(once, "a second read gives what the first did: FALSE"),
  says(once, "a second write gives the same bytes: TRUE"),
  identical(once$saved, list(label = "first read", x = x, bytes = bytes, result = wrong)),
  grepl("^round-trip-first-read-.*\\.rds$", basename(once$path)),
  reads == 2
)

# A write that gives other bytes the second time.
other <- failure("a/b: write", write = function() as.raw(3:1), read = reader(wrong))
stopifnot(
  says(other, "the first write went wrong, or the object has changed since"),
  says(other, "a second read of the same bytes gives the original: FALSE"),
  says(other, "a second write gives the same bytes: FALSE"),
  # nothing of a label names a directory
  grepl("^round-trip-a-b-write-.*\\.rds$", basename(other$path))
)

# The same wrong answer each time.
every <- failure("every time", write = function() bytes, read = reader(wrong))
stopifnot(
  says(every, "it happens every time"),
  says(every, "a second read of the same bytes gives the original: FALSE"),
  says(every, "a second read gives what the first did: TRUE"),
  says(every, "a second write gives the same bytes: TRUE")
)

# Two wrong answers: no more is known than that they differ.
twice <- failure("two answers", write = function() bytes, read = reader(wrong, c(1, 2, 5)))
stopifnot(
  says(twice, "the bytes do not read the same twice"),
  says(twice, "a second read gives what the first did: FALSE"),
  identical(twice$saved$result, wrong)
)

# The file is there before anything is read or written a second time, which
# may not return.
saved_first <- NA
late <- failure(
  "saved first",
  write = function() bytes,
  read = function(bytes) {
    saved_first <<- length(list.files(directory)) == length(seen) + 1
    wrong
  }
)
stopifnot(saved_first)

# A comparison that says what differs says it of the first read only.
said <- character()
noisy <- withCallingHandlers(
  failure(
    "noisy",
    write = function() bytes,
    read = reader(wrong),
    same = function(result, x) {
      message("comparing")
      identical(result, x)
    }
  ),
  message = function(cnd) {
    said <<- c(said, conditionMessage(cnd))
    invokeRestart("muffleMessage")
  }
)
stopifnot(identical(said, "comparing\n"))

# A read or a comparison that raises an error: what there is of the round
# trip is saved, and the error raised again with the file's path. Nothing
# is read or written a second time.
raised <- function(label, read, same = identical) {
  error <- tryCatch(
    check_round_trip(label, x, bytes, function() stop("written again"), read, same, directory),
    error = identity
  )
  stopifnot(inherits(error, "error"))
  report <- conditionMessage(error)
  path <- setdiff(list.files(directory, full.names = TRUE), seen)
  stopifnot(length(path) == 1, endsWith(report, paste("saved as", path)))
  seen <<- c(seen, path)
  list(report = report, path = path, saved = readRDS(path))
}

reads <- 0
unread <- raised("read error", read = function(bytes) {
  reads <<- reads + 1
  stop("test failure")
})
stopifnot(
  startsWith(unread$report, "'read error' could not be checked: the read raised an error: test failure\n"),
  identical(unread$saved, list(label = "read error", x = x, bytes = bytes, stage = "read", error = "test failure")),
  grepl("^round-trip-read-error-.*\\.rds$", basename(unread$path)),
  reads == 1
)

uncompared <- raised("comparison error", read = reader(wrong), same = function(result, x) stop("test failure"))
stopifnot(
  startsWith(uncompared$report, "'comparison error' could not be checked: the comparison raised an error: test failure\n"),
  identical(
    uncompared$saved,
    list(label = "comparison error", x = x, bytes = bytes, result = wrong, stage = "comparison", error = "test failure")
  ),
  reads == 1
)

# tools/encodings.R ----------------------------------------------------------

# Its functions, without its inputs and its run. A build that notes how
# each write was asked for stands in for rws, and reads 'wrong' from the
# bytes of 'broken' and 'x' from any other.
encodings <- new.env()
sys.source(file.path("tools", "round-trip.R"), envir = encodings)
for (expr in parse(file.path("tools", "encodings.R"))) {
  defines <- is.call(expr) && identical(expr[[1]], as.name("<-")) &&
    is.call(expr[[3]]) && identical(expr[[3]][[1]], as.name("function"))
  if (defines)
    eval(expr, encodings)
}

writes <- character()
broken <- ""
encodings$rws_serialize <- function(x, compress) {
  how <- paste(compress, Sys.getenv("RWS_TEST_SWITCH", "unset"), Sys.getenv("RWS_TEST_EXTRA", "unset"))
  writes <<- c(writes, how)
  charToRaw(how)
}
encodings$rws_unserialize <- function(bytes) {
  if (identical(rawToChar(bytes), broken)) wrong else x
}

case <- encodings$case("shared name", "compact", "input", "RWS_TEST_SWITCH", "balanced", c(RWS_TEST_EXTRA = "2"))
measured <- function() {
  writes <<- character()
  directory <- setwd(directory)
  on.exit(setwd(directory))
  tryCatch(encodings$measure(case, x), error = conditionMessage)
}

# The write with the encoding off: the baseline mode, with the switch set.
broken <- "balanced 0 2"
off <- measured()
stopifnot(
  grepl("'shared name off balanced RWS_TEST_EXTRA=2 RWS_TEST_SWITCH=0' did not come back", off, fixed = TRUE),
  grepl("it happens every time", off, fixed = TRUE),
  # both writes, then the first again as it was written, and no timed run
  identical(writes, c("balanced 0 2", "compact unset 2", "balanced 0 2")),
  identical(Sys.getenv(c("RWS_TEST_SWITCH", "RWS_TEST_EXTRA"), "unset"), c(RWS_TEST_SWITCH = "unset", RWS_TEST_EXTRA = "unset"))
)

# The write with it on: the case's mode, with its extra switches alone.
broken <- "compact unset 2"
on <- measured()
stopifnot(
  grepl("'shared name on compact RWS_TEST_EXTRA=2' did not come back", on, fixed = TRUE),
  identical(writes, c("balanced 0 2", "compact unset 2", "compact unset 2"))
)

saved <- list.files(directory, "^round-trip-shared-name-")
stopifnot(
  length(saved) == 2,
  any(startsWith(saved, "round-trip-shared-name-off-balanced-RWS-TEST-EXTRA-2-RWS-TEST-SWITCH-0-")),
  any(startsWith(saved, "round-trip-shared-name-on-compact-RWS-TEST-EXTRA-2-"))
)

unlink(directory, recursive = TRUE)
cat("round-trip.R tests passed\n")
