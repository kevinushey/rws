# The parts of tools/compare-builds.R that need no build of rws.
source("tools/compare-builds.R")
tool <- compare_builds

# A build that counts nothing as ALTREP.
plain <- list(is_altrep = function(x) FALSE)
data <- tempfile()
dir.create(data)

errors <- function(expr) {
  tryCatch({
    expr
    ""
  }, error = conditionMessage)
}

definitions <- function(code) {
  path <- tempfile(fileext = ".R")
  writeLines(code, path)
  path
}

# Options and definitions --------------------------------------------------

settings <- tool$parse_options(c("--runs=3", "--modes=compact", "before", "after"))
stopifnot(
  identical(settings$runs, 3L),
  identical(settings$modes, "compact"),
  identical(settings$libraries, c("before", "after")),
  identical(settings$definitions, file.path("tools", "workspaces.R")),
  grepl("unknown option", errors(tool$parse_options(c("--run=3", "a", "b")))),
  grepl("usage", errors(tool$parse_options("a"))),
  grepl("unknown mode", errors(tool$parse_options(c("--modes=small", "a", "b")))),
  grepl("positive", errors(tool$parse_options(c("--runs=0", "a", "b"))))
)

two <- definitions(c(
  "fields <- list(description = '', data = '', packages = character(), downloads = character())",
  "workspaces <- list(",
  "  first = c(fields, code = list(quote({ set.seed(1); x <- runif(3); shared <- 'first' }))),",
  "  second = c(fields, code = list(quote({ y <- 1:3; shared <- 'second' })))",
  ")"
))
stopifnot(
  identical(names(tool$read_definitions(two, NULL)), c("first", "second")),
  identical(names(tool$read_definitions(two, "second")), "second"),
  grepl("unknown workspace", errors(tool$read_definitions(two, "third"))),
  grepl("exactly these fields", errors(tool$read_definitions(definitions("workspaces <- list(a = list(code = 1))"), NULL))),
  grepl("no named list", errors(tool$read_definitions(definitions("x <- 1"), NULL)))
)

# Every bundled workspace has the fields, so the file parses under this R.
stopifnot(length(tool$read_definitions(file.path("tools", "workspaces.R"), NULL)) > 0)

# Packages -----------------------------------------------------------------

# Each specification installs the package it is named by.
specs <- tool$package_specs
stopifnot(identical(sub("^[a-z]+::", "", unname(specs)), names(specs)))

stopifnot(
  identical(tool$missing_packages(c("stats", "rws.no.such.package")), "rws.no.such.package"),
  identical(tool$install_specs(c("dplyr", "DESeq2")), c("dplyr", "bioc::DESeq2"))
)

# Downloads ----------------------------------------------------------------

source_file <- file.path(data, "source.txt")
writeLines("downloaded", source_file)
url <- paste0("file://", normalizePath(source_file))
folder <- file.path(data, "downloads")
dir.create(folder)
suppressMessages(tool$download(url, file.path(folder, "copy.txt")))
stopifnot(
  identical(readLines(file.path(folder, "copy.txt")), "downloaded"),
  identical(list.files(folder), "copy.txt")
)

# A failed download leaves nothing behind, even when it stopped partway.
missing_url <- paste0("file://", normalizePath(data), "/missing.txt")
stopifnot(
  nzchar(errors(suppressMessages(suppressWarnings(tool$download(missing_url, file.path(folder, "missing.txt")))))),
  identical(list.files(folder), "copy.txt")
)
tool$download.file <- function(url, destfile, ...) {
  writeLines("part", destfile)
  stop("connection lost")
}
stopifnot(
  grepl("connection lost", errors(suppressMessages(tool$download(url, file.path(folder, "partial.txt"))))),
  identical(list.files(folder), "copy.txt")
)
rm("download.file", envir = tool)

# Workspaces ---------------------------------------------------------------

# Each workspace sees only its own variables and random state, and none of
# them is left behind. 'before' is what was there before a workspace.
before <- NULL
workspaces <- tool$read_definitions(two, NULL)
before <- ls(globalenv(), all.names = TRUE)
first <- tool$build_workspace(workspaces$first, data, plain)
stopifnot(
  identical(names(first), c(".Random.seed", "shared", "x")),
  identical(first$shared, "first")
)
tool$remove_workspace(before)
stopifnot(identical(ls(globalenv(), all.names = TRUE), before))

second <- tool$build_workspace(workspaces$second, data, plain)
stopifnot(identical(names(second), c("shared", "y")), identical(second$shared, "second"))
tool$remove_workspace(before)
stopifnot(identical(ls(globalenv(), all.names = TRUE), before))

# A delayed binding is measured as its value, and what reading it created
# goes too.
delayed <- list(code = quote(delayedAssign("lazy", {
  assign("cache", 1, envir = globalenv())
  2
})))
measured <- tool$build_workspace(delayed, data, plain)
stopifnot(identical(measured, list(lazy = 2)), exists("cache", envir = globalenv()))
tool$remove_workspace(before)
stopifnot(identical(ls(globalenv(), all.names = TRUE), before))

# The code runs in the folder of the downloads, and the working directory
# comes back afterwards.
writeLines("text", file.path(data, "file.txt"))
reader <- list(code = quote(lines <- readLines("file.txt")))
directory <- getwd()
before <- ls(globalenv(), all.names = TRUE)
read <- tool$build_workspace(reader, data, plain)
stopifnot(identical(read$lines, "text"), identical(getwd(), directory))
tool$remove_workspace(before)

# A workspace cannot replace a variable that was there before it, and
# functions it defines do not mask the ones the script calls.
kept <- data
clash <- list(code = quote(data <- 1))
stopifnot(grepl("replaced 'data'", errors(tool$build_workspace(clash, data, plain))))
data <- kept

masking <- list(code = quote({
  serialize <- function(...) stop("the workspace's serialize()")
  order <- function(...) stop("the workspace's order()")
  values <- data.frame(x = seq_len(2000), y = 1)
}))
before <- ls(globalenv(), all.names = TRUE)
masked <- tool$build_workspace(masking, data, plain)
stopifnot(
  identical(names(masked), c("values", "order", "serialize")),
  tool$same_as_original(masked, masked)
)
tool$remove_workspace(before)

# Tables of at least 1,024 rows come first, longest first, then the rest
# by name, as rws_save() writes them.
tables <- list(code = quote({
  a_fit <- list(1)
  b_table <- structure(data.frame(x = seq_len(2000), z = 1), class = c("b_frame", "data.frame"))
  c_longer <- data.frame(x = seq_len(3000), y = 1)
  d_short <- data.frame(x = seq_len(1023), y = 1)
  e_column <- data.frame(x = seq_len(4000))
  f_named <- data.frame(x = seq_len(2000), y = 1, row.names = paste0("r", seq_len(2000)))
}))
before <- ls(globalenv(), all.names = TRUE)
ordered <- tool$build_workspace(tables, data, plain)
stopifnot(identical(names(ordered), c("c_longer", "b_table", "f_named", "a_fit", "d_short", "e_column")))
tool$remove_workspace(before)

# rws_save() leaves a table in name order when it or its row names, names
# or class are ALTREP. Only b_table has these values.
altrep_parts <- list(
  table = function(x) identical(class(x), c("b_frame", "data.frame")) && is.list(x),
  row.names = function(x) identical(x, .row_names_info(get("b_table", envir = globalenv()), 0L)),
  names = function(x) identical(x, c("x", "z")),
  class = function(x) identical(x, c("b_frame", "data.frame"))
)
for (altrep_part in altrep_parts) {
  before <- ls(globalenv(), all.names = TRUE)
  ordered <- tool$build_workspace(tables, data, list(is_altrep = altrep_part))
  stopifnot(identical(names(ordered), c("c_longer", "f_named", "a_fit", "b_table", "d_short", "e_column")))
  tool$remove_workspace(before)
}

# What a build is given answers from the data directory, which
# build_workspace() is in when it asks and the suite's sources are not
# under. None of these tables has an ALTREP part.
before <- ls(globalenv(), all.names = TRUE)
ordered <- tool$build_workspace(tables, data, list(is_altrep = tool$is_altrep))
stopifnot(identical(names(ordered), c("c_longer", "b_table", "f_named", "a_fit", "d_short", "e_column")))
tool$remove_workspace(before)

# Where there was no make to build the suite's library with, a test is
# skipped. There is no test here to skip, and the reason is an error.
loaded <- mget(ls(tool$native_library), envir = tool$native_library)
rm(list = names(loaded), envir = tool$native_library)
tool$native_library$skip <- "there is no make"
stopifnot(identical(errors(tool$is_altrep(1)), "there is no make"))
rm("skip", envir = tool$native_library)
invisible(list2env(loaded, envir = tool$native_library))
stopifnot(!tool$is_altrep(1))

# In compact mode a list that may hold a product of a later matrix goes
# right behind that matrix, as rws_save() writes it there. One without a
# vector before its scores that could be their factor stays, and so does
# every list in the other modes.
fits <- list(code = quote({
  a_fit <- list(rotation = matrix(0.5, 3, 2), x = matrix(0.5, 1024, 2))
  b_other <- 1:10
  c_late <- list(x = matrix(0.5, 1024, 2), rotation = matrix(0.5, 3, 2))
  d_data <- matrix(1L, 1024, 3)
  e_table <- data.frame(x = seq_len(2000), y = 1)
  f_last <- 1
}))
before <- ls(globalenv(), all.names = TRUE)
ordered <- tool$build_workspace(fits, data, plain)
by_name <- c("e_table", "a_fit", "b_other", "c_late", "d_data", "f_last")
stopifnot(
  identical(names(ordered), by_name),
  identical(names(tool$write_order(ordered, "balanced", plain)), by_name),
  identical(names(tool$write_order(ordered, "fast", plain)), by_name),
  identical(
    names(tool$write_order(ordered, "compact", plain)),
    c("e_table", "b_other", "c_late", "d_data", "a_fit", "f_last")
  )
)
tool$remove_workspace(before)

# Round trips --------------------------------------------------------------

original <- list(x = c(1, NA, NaN), f = local(y ~ x))
copy <- list(x = c(1, NA, NaN), f = local(y ~ x))
changed <- copy
changed$x[[1]] <- 1 + .Machine$double.eps
stopifnot(
  # environments differ by identity, not by what serialize() writes
  !identical(original, copy),
  tool$same_as_original(copy, original),
  !suppressMessages(tool$same_as_original(changed, original)),
  !tool$same_as_original(rev(copy), original),
  !tool$same_as_original(copy["x"], original)
)

# Measurements -------------------------------------------------------------

# A build that writes 'size' bytes and reads back 'restored'. It notes each
# call in 'calls'.
calls <- character()
stand_in <- function(label, size, restored) {
  list(
    serialize = function(x, mode) {
      calls <<- c(calls, paste(label, "save"))
      raw(size)
    },
    unserialize = function(bytes) {
      calls <<- c(calls, paste(label, "load"))
      restored
    }
  )
}

# Each timed call takes the next of these milliseconds. Every build's
# fastest write and read is in the second run, which the after build starts.
durations <- c(
  50, 40, 30, 25,
  5, 10, 2, 3,
  70, 60, 20, 35
)
timed <- 0
elapsed_ms <- tool$elapsed_ms
tool$elapsed_ms <- function(start) {
  timed <<- timed + 1
  durations[[timed]]
}

variables <- list(x = 1:3)
builds <- list(
  before = stand_in("before", 3 * 2^20, variables),
  after = stand_in("after", 2^20, list(x = 4:6))
)
failures <- file.path(data, "failures")
dir.create(failures)
said <- character()
row <- withCallingHandlers(
  tool$measure(builds, variables, "compact", runs = 3, failures = failures),
  message = function(cnd) {
    said <<- c(said, conditionMessage(cnd))
    invokeRestart("muffleMessage")
  }
)
tool$elapsed_ms <- elapsed_ms
kept <- list.files(failures, full.names = TRUE)
stopifnot(
  # one write of each build before anything reads the variables, which
  # can change what the next write makes of them; then a read of each to
  # check, and a second read and write of the build that did not read back
  # what it was given; then the runs, alternating
  identical(calls, c(
    "before save", "after save", "before load", "after load", "after load", "after save",
    "before save", "after save", "before load", "after load",
    "after save", "before save", "after load", "before load",
    "before save", "after save", "before load", "after load"
  )),
  row$bytes_before == 3 * 2^20,
  row$bytes_after == 2^20,
  isTRUE(all.equal(row$saved, 2 / 3)),
  timed == length(durations),
  identical(c(row$save_before, row$save_after, row$load_before, row$load_after), c(10, 5, 3, 2)),
  # 5 ms less for 2 MiB saved
  identical(row$ms_per_mib, -2.5),
  isTRUE(row$identical_before),
  identical(row$identical_after, FALSE),
  # what the after build was given and gave back is kept: see tools/round-trip.R
  length(kept) == 1,
  identical(
    readRDS(kept),
    list(label = "compact after", x = variables, bytes = raw(2^20), result = list(x = 4:6))
  ),
  any(grepl("'compact after' did not come back as it was written: it happens every time", said, fixed = TRUE)),
  # the comparison names the variable that differs the first time only
  sum(grepl("'x' differs after the round trip", said, fixed = TRUE)) == 1
)

calls <- character()
builds$after <- stand_in("after", 3 * 2^20, variables)
row <- tool$measure(builds, variables, "balanced", runs = 1)
stopifnot(identical(row$saved, 0), is.na(row$ms_per_mib), isTRUE(row$identical_after))

# The whole run ---------------------------------------------------------------

# Builds that write as many bytes as the first variable has elements, times
# 'factor', plus the letters of the mode, and read back what they last wrote.
sized_build <- function(factor) {
  last <- NULL
  list(
    serialize = function(x, mode) {
      last <<- x
      raw(factor * length(x[[1]]) + nchar(mode))
    },
    unserialize = function(bytes) last,
    is_altrep = function(x) FALSE
  )
}
load_build <- tool$load_build
tool$load_build <- function(library) sized_build(if (basename(library) == "before") 2 else 1)
for (library in c("before", "after"))
  dir.create(file.path(data, library))
libraries <- file.path(data, c("before", "after"))
pair <- definitions(c(
  "fields <- list(description = '', data = '', packages = character(), downloads = character())",
  "workspaces <- list(",
  "  w_one = c(fields, code = list(quote(a <- 1:10))),",
  "  w_two = c(fields, code = list(quote(b <- 1:20)))",
  ")"
))
csv <- file.path(data, "results.csv")

# CI sets RWS_BUILD, and the script refuses any RWS_ variable.
switches <- Sys.getenv()
switches <- switches[startsWith(names(switches), "RWS_")]
Sys.unsetenv(names(switches))

Sys.setenv(RWS_ROW_MAPS = "0")
stopifnot(grepl("unset the RWS_", errors(tool$main(c(paste0("--definitions=", pair), libraries)))))
Sys.unsetenv("RWS_ROW_MAPS")

run <- function(...) {
  args <- c(paste0("--definitions=", pair), paste0("--data=", data), paste0("--output=", csv), "--runs=1", ...)
  invisible(capture.output(suppressMessages(tool$main(c(args, libraries)))))
  read.csv(csv)
}

results <- run()
stopifnot(
  identical(results$workspace, c("w_one", "w_one", "w_two", "w_two")),
  identical(results$mode, c("balanced", "compact", "balanced", "compact")),
  identical(results$bytes_before, c(28L, 27L, 48L, 47L)),
  identical(results$bytes_after, c(18L, 17L, 28L, 27L)),
  all(results$identical_before),
  all(results$identical_after)
)

results <- run("--workspaces=w_two", "--modes=compact")
stopifnot(
  identical(results$workspace, "w_two"),
  identical(results$mode, "compact"),
  identical(results$bytes_before, 47L),
  identical(results$bytes_after, 27L)
)

tool$load_build <- load_build
if (length(switches) > 0)
  do.call(Sys.setenv, as.list(switches))
unlink(data, recursive = TRUE)
