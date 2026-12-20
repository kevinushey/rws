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
stopifnot(all(file.create(file.path(files, sprintf("first__object__%s.rws", modes)))))
writeLines(sprintf("first\tfirst\tobject\t%s\t", modes), results[[1]])
stopifnot(file.create(results[[2]]))
rows <- collect_results(rs, files, results)
stopifnot(
  nrow(rows) == 2L * length(modes),
  setequal(rows$mode[rows$reader == "first"], modes),
  all(rows$problem[rows$reader == "first"] == ""),
  all(rows$problem[rows$reader == "second"] == "not read: the reader stopped before it")
)

# Each object and the workspace must be written in every mode, and a
# failure says which mode it was written in.
files <- tempfile()
dir.create(files)
results <- file.path(files, paste0(rs$label, ".tsv"))
written <- c(sprintf("first__object__%s.rws", setdiff(modes, "fast")), sprintf("first__workspace__%s.rwsw", modes))
stopifnot(all(file.create(file.path(files, written))))
writeLines(
  c(
    sprintf("first\tfirst\tobject\t%s\t", setdiff(modes, "fast")),
    sprintf("first\tfirst\tworkspace\t%s\t", setdiff(modes, "compact")),
    "first\tfirst\tworkspace\tcompact\tdiffers from readRDS()"
  ),
  results[[1]]
)
rows <- collect_results(rs[1L, , drop = FALSE], files, results[[1]])
stopifnot(
  nrow(rows) == 2L * length(modes),
  identical(rows$problem[rows$name == "object" & rows$mode == "fast"], "not written"),
  identical(sum(rows$problem == ""), 6L)
)

output <- utils::capture.output(ok <- report(rs[1L, , drop = FALSE], rows))
stopifnot(
  identical(ok, FALSE),
  any(grepl("8 files for each writer, in the modes none, fast, balanced, compact;", output, fixed = TRUE)),
  any(output == 'read by first, written by first: object (compress = "fast"): not written'),
  any(output == 'read by first, written by first: workspace (compress = "compact"): differs from readRDS()')
)
