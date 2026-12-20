# Compare save.image() and rws on the flights analysis. From the repository
# root, with rws installed and R 4.1 or later, run
#
#   Rscript --vanilla tools/benchmark.R [runs]
#
# The default is one run. With more runs we report median elapsed times.
# As in benchmark.Rmd, install any missing packages for the analysis.

# save.image() always saves the global environment. Keep everything except
# the analysis local so both methods save exactly the same workspace.
local({
  if (length(names(globalenv())))
    stop("Run this script in a fresh session with Rscript --vanilla.", call. = FALSE)

  args <- commandArgs(trailingOnly = TRUE)
  runs <- if (length(args)) suppressWarnings(as.integer(args)) else 1L
  if (length(runs) != 1 || is.na(runs) || runs < 1 || any(!grepl("^[0-9]+$", args)))
    stop("The number of runs must be a positive integer.", call. = FALSE)

  library(rws)
  sys.source("tools/packages.R", envir = environment())
  sys.source("tools/workspaces.R", envir = environment())
  install_missing(workspaces$flights$packages)
  eval(workspaces$flights$code, globalenv())
  variables <- names(globalenv())

  measure <- function(method, write, read, ...) {
    path <- tempfile()
    on.exit(unlink(path))
    saves <- loads <- numeric(runs)
    for (i in seq_len(runs)) {
      saves[i] <- system.time(write(path, ...))[["elapsed"]]
      restored <- new.env()
      loads[i] <- system.time(read(path, envir = restored))[["elapsed"]]
      stopifnot(setequal(names(restored), variables))
      rm(restored)
    }

    data.frame(
      method = method,
      save_s = median(saves),
      load_s = median(loads),
      size_MB = round(file.size(path) / 1e6, 2)
    )
  }

  if (runs > 1)
    message("Reporting median times over ", runs, " runs per method.")

  results <- rbind(
    measure("save.image()", save.image, load),
    measure('rws_save(compress = "fast")', rws_save, rws_load, compress = "fast"),
    measure("rws_save()", rws_save, rws_load),
    measure('rws_save(compress = "compact")', rws_save, rws_load, compress = "compact")
  )
  print(results, row.names = FALSE)
})
