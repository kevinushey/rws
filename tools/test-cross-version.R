# Failure cases for the driver, independent of the versions installed.
source("tools/cross-version.R")
rs <- data.frame(label = c("first", "second"), stringsAsFactors = FALSE)

# One writer failing must stop the driver before any readers can run.
if (.Platform$OS.type != "windows") {
  Sys.setenv(MC_CORES = "2")
  writer <- function(k) {
    if (k == 2L)
      stop("writing failed")
  }
  error <- tryCatch(suppressWarnings(for_each_r(rs, writer)), error = identity)
  stopifnot(
    inherits(error, "error"),
    grepl("worker for R second", conditionMessage(error), fixed = TRUE),
    grepl("writing failed", conditionMessage(error), fixed = TRUE)
  )
}

# An empty report must leave the other reader's results intact.
files <- tempfile()
dir.create(files)
results <- file.path(files, paste0(rs$label, ".tsv"))
stopifnot(file.create(file.path(files, "first__object__plain.rws")))
writeLines("first\tfirst\tobject\tplain\t", results[[1]])
stopifnot(file.create(results[[2]]))
rows <- collect_results(rs, files, results)
stopifnot(
  identical(rows$problem[rows$reader == "first"], ""),
  identical(rows$problem[rows$reader == "second"], "not read: the reader stopped before it")
)
