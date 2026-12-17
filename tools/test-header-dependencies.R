# Checks that an install from a checkout, which keeps the objects in src/,
# rebuilds every object whose source includes a header that changed. Run
# from the repository root:
#
#   Rscript tools/test-header-dependencies.R
#
# Nothing is compiled. The objects are empty files dated after the sources,
# and R CMD SHLIB --dry-run shows what make would rebuild after one header
# is dated after them.

# The headers that a file includes with quotes, as paths relative to src/,
# looked for as the compiler does: next to the file, then in the directory
# that src/Makevars adds with -I. Zstandard's own sources, which rws-zstd.c
# includes, change only when a new release is bundled, and are left out.
direct_includes <- function(path) {
  lines <- grep('^\\s*#\\s*include\\s*"', readLines(path), value = TRUE)
  names <- sub('^\\s*#\\s*include\\s*"([^"]+)".*$', "\\1", lines)
  names <- names[!startsWith(names, "zstd/")]

  beside <- file.path(dirname(path), names)
  found <- file.path("../inst/include", names)
  found[file.exists(beside)] <- beside[file.exists(beside)]
  if (!all(file.exists(found)))
    stop(path, " includes a header that cannot be found: ", paste(names[!file.exists(found)], collapse = ", "))

  sub("^\\./", "", found)
}

all_includes <- function(path) {
  seen <- character()
  todo <- path
  while (length(todo)) {
    found <- direct_includes(todo[[1L]])
    todo <- c(todo[-1L], setdiff(found, seen))
    seen <- union(seen, found)
  }
  seen
}

# The objects that make would build, as R CMD INSTALL runs it in src/.
rebuilt <- function(sources) {
  output <- system2(
    file.path(R.home("bin"), "R"),
    c("CMD", "SHLIB", "--dry-run", "-o", "rws.so", sources),
    stdout = TRUE,
    stderr = TRUE
  )
  if (any(grepl("***", output, fixed = TRUE)))
    stop("make failed:\n", paste(output, collapse = "\n"))

  compiled <- regmatches(output, regexpr("-c \\S+\\.c -o \\S+\\.o", output))
  sub("^-c \\S+\\.c -o ", "", compiled)
}

root <- tempfile("rws-headers-")
dir.create(file.path(root, "src"), recursive = TRUE)
dir.create(file.path(root, "inst", "include"), recursive = TRUE)
stopifnot(
  file.copy(Sys.glob(c("src/*.c", "src/*.h", "src/Makevars")), file.path(root, "src")),
  file.copy(Sys.glob("inst/include/*.h"), file.path(root, "inst", "include"))
)
setwd(file.path(root, "src"))

sources <- list.files(pattern = "\\.c$")
objects <- sub("\\.c$", ".o", sources)
includes <- lapply(sources, all_includes)
headers <- sort(unique(unlist(includes)))
stopifnot("rws-internal.h" %in% headers, "../inst/include/rws.h" %in% headers)

written <- as.POSIXct("2000-01-01", tz = "UTC")
built <- written + 3600
changed <- built + 3600
stopifnot(
  file.create(c(objects, "rws.so")),
  Sys.setFileTime(c(sources, headers), written),
  Sys.setFileTime(c(objects, "rws.so"), built)
)

# Otherwise every header would pass by rebuilding everything.
up_to_date <- rebuilt(sources)
if (length(up_to_date))
  stop("make would rebuild objects that are up to date: ", paste(up_to_date, collapse = ", "))

missing <- character()
for (header in headers) {
  stopifnot(Sys.setFileTime(header, changed))
  expected <- objects[vapply(includes, function(x) header %in% x, logical(1L))]
  stale <- setdiff(expected, rebuilt(sources))
  if (length(stale))
    missing <- c(missing, sprintf("%s: %s", header, paste(stale, collapse = ", ")))
  stopifnot(Sys.setFileTime(header, written))
}

# R cuts an error message short at 1000 bytes.
if (length(missing)) {
  message(paste(missing, collapse = "\n"))
  stop("a change to the headers above would leave objects that include them as they were")
}

cat(sprintf("%d headers, %d objects: each header change rebuilds what includes it\n", length(headers), length(objects)))
