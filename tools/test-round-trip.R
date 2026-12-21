# Tests tools/round-trip.R, its use in tools/encodings.R and the
# snapshot made from three successful measurements.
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

# tools/encoding-snapshot.R --------------------------------------------------

# Run the script away from the checked-in snapshot. Vary which run
# supplies the median across inputs and operations.
test_snapshot <- function() {
  script <- normalizePath(file.path("tools", "encoding-snapshot.R"))
  previous <- setwd(directory)
  on.exit(setwd(previous))
  dir.create("vignettes")
  output <- file.path("vignettes", "encodings.csv")
  files <- paste0(1:3, ".csv")
  generate <- function() {
    system2(
      file.path(R.home("bin"), "Rscript"),
      c("--vanilla", shQuote(script), "abc1234", files),
      stderr = "snapshot.log"
    )
  }

  cases <- data.frame(
    input = c("meter", "thirds", "partitions"),
    switch = c("RWS_DELTA", "RWS_GRID", "RWS_PARTITIONS"),
    bytes_off = c(100, 200, 300),
    bytes_on = c(90, 120, 240)
  )
  write_run <- function(i, save_off, save_on, load_off, load_on) {
    run <- data.frame(
      cases,
      save_off = c(save_off, 3),
      save_on = c(save_on, 4),
      load_off = c(load_off, 0.3),
      load_on = c(load_on, 0.2)
    )
    write.csv(run, files[i], row.names = FALSE)
  }
  write_run(1, c(1, 8), c(7, 9), c(0.2, 0.6), c(0.05, 0.09))
  write_run(2, c(2, 9), c(4, 7), c(0.1, 0.9), c(0.02, 0.08))
  write_run(3, c(5, 6), c(5, 3), c(0.4, 0.8), c(0.01, 0.12))

  stopifnot(generate() == 0)
  snapshot <- read.csv(output, stringsAsFactors = FALSE)
  stopifnot(
    identical(snapshot$writer, rep("abc1234", 3)),
    identical(snapshot$input, c("meter", "thirds", "partitions")),
    all(snapshot$save_off == c(2, 8, 3)),
    all(snapshot$save_on == c(5, 7, 4)),
    all(snapshot$load_off == c(0.2, 0.8, 0.3)),
    all(snapshot$load_on == c(0.02, 0.09, 0.2))
  )

  before <- readLines(output)
  run <- read.csv(files[1])
  run$bytes_on[1] <- 89
  write.csv(run, files[1], row.names = FALSE)
  stopifnot(
    generate() != 0,
    any(grepl("differ across runs", readLines("snapshot.log"))),
    identical(readLines(output), before)
  )
}
test_snapshot()

unlink(directory, recursive = TRUE)
cat("round-trip.R tests passed\n")
