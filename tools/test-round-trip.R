# Tests tools/round-trip.R. Run from the repository root:
#
#   Rscript tools/test-round-trip.R

source(file.path("tools", "round-trip.R"))

directory <- tempfile()
dir.create(directory)

x <- c(1, 2, 3)
bytes <- as.raw(1:3)
wrong <- c(1, 2, 4)

# The report and the one file that a failure left since the last call.
seen <- character()
failure <- function(label, write, read) {
  report <- failed_round_trip(label, x, bytes, wrong, write, read, identical, directory)
  path <- setdiff(list.files(directory, full.names = TRUE), seen)
  stopifnot(length(path) == 1, endsWith(report, paste("saved as", path)))
  seen <<- c(seen, path)
  list(report = report, path = path, saved = readRDS(path))
}

# A read that goes wrong once: the second gives the original.
once <- failure("first read", write = function() bytes, read = function(bytes) x)
stopifnot(
  grepl("'first read' did not come back as it was written: the first read went wrong", once$report, fixed = TRUE),
  grepl("a second read of the same bytes gives the original: TRUE", once$report, fixed = TRUE),
  grepl("a second write gives the same bytes: TRUE", once$report, fixed = TRUE),
  identical(once$saved, list(label = "first read", x = x, bytes = bytes, result = wrong)),
  grepl("^round-trip-first-read-.*\\.rds$", basename(once$path))
)

# A write that gives other bytes the second time.
other <- failure("a/b: write", write = function() as.raw(3:1), read = function(bytes) wrong)
stopifnot(
  grepl("the first write went wrong, or the object has changed since", other$report, fixed = TRUE),
  grepl("a second read of the same bytes gives the original: FALSE", other$report, fixed = TRUE),
  grepl("a second write gives the same bytes: FALSE", other$report, fixed = TRUE),
  # nothing of a label names a directory
  grepl("^round-trip-a-b-write-.*\\.rds$", basename(other$path))
)

# The same wrong answer each time.
every <- failure("every time", write = function() bytes, read = function(bytes) wrong)
stopifnot(
  grepl("it happens every time", every$report, fixed = TRUE),
  grepl("a second read of the same bytes gives the original: FALSE", every$report, fixed = TRUE),
  grepl("a second write gives the same bytes: TRUE", every$report, fixed = TRUE)
)

# The file is there before anything is read or written a second time, which
# may not return.
saved_first <- FALSE
late <- failure(
  "saved first",
  write = function() bytes,
  read = function(bytes) {
    saved_first <<- length(list.files(directory)) == length(seen) + 1
    wrong
  }
)
stopifnot(saved_first)

unlink(directory, recursive = TRUE)
cat("round-trip.R tests passed\n")
