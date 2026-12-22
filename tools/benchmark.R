# Compare save.image() and rws on the flights analysis. From the repository
# root, with rws installed and R 4.1 or later, run
#
#   Rscript --vanilla tools/benchmark.R [runs] [--qs2]
#
# The default is one run. With more runs we report median elapsed times.
# Add --qs2 to include qs2 with its defaults, with four threads and with
# four threads at compression level 22. The last of these can take a while.

# save.image() always saves the global environment. Keep everything except
# the analysis local so all methods save exactly the same workspace.
local({
  if (length(names(globalenv())))
    stop("Run this script in a fresh session with Rscript --vanilla.", call. = FALSE)

  args <- commandArgs(trailingOnly = TRUE)
  include_qs2 <- "--qs2" %in% args
  args <- args[args != "--qs2"]
  runs <- if (length(args)) suppressWarnings(as.integer(args)) else 1L
  if (length(runs) != 1 || is.na(runs) || runs < 1 || any(!grepl("^[0-9]+$", args)))
    stop("The number of runs must be a positive integer.", call. = FALSE)

  library(rws)
  sys.source("tools/packages.R", envir = environment())
  sys.source("tools/workspaces.R", envir = environment())
  install_missing(c(workspaces$flights$packages, "rlang", if (include_qs2) "qs2"))
  if (include_qs2)
    loadNamespace("qs2")  # Keep package startup out of the first timed save.

  eval(workspaces$flights$code, globalenv())
  variables <- names(globalenv())

  measure <- function(method, write, read, ...) {
    path <- tempfile()
    on.exit(unlink(path))
    saves <- loads <- numeric(runs)
    sharing <- logical(runs)
    for (i in seq_len(runs)) {
      saves[i] <- system.time(write(path, ...))[["elapsed"]]
      restored <- new.env()
      loads[i] <- system.time(read(path, envir = restored))[["elapsed"]]
      stopifnot(
        setequal(names(restored), variables),
        identical(restored$train, train),
        identical(restored$scores, scores)
      )
      sharing[i] <- with(restored, {
        rlang::is_reference(train, delay_plot$data) &&
          rlang::is_reference(train, carrier_plot$data) &&
          rlang::is_reference(train$dep_delay, simple_fit$model$dep_delay) &&
          rlang::is_reference(train$dep_delay, adjusted_fit$model$dep_delay)
      })
      rm(restored)
    }

    data.frame(
      method = method,
      save_s = median(saves),
      load_s = median(loads),
      size_MB = round(file.size(path) / 1e6, 2),
      sharing = all(sharing)
    )
  }

  # Like qs_savem(), save a named list. Include collecting the variables
  # and restoring their bindings in the timings, as in benchmark.Rmd.
  measure_qs2 <- function(method, nthreads = qs2::qopt("nthreads"), ...) {
    write <- function(path) {
      qs2::qs_save(
        as.list(globalenv(), all.names = TRUE),
        path,
        nthreads = nthreads,
        ...
      )
    }
    read <- function(path, envir) {
      qs2::qs_readm(path, env = envir, nthreads = nthreads)
    }
    measure(method, write, read)
  }

  if (runs > 1)
    message("Reporting median times over ", runs, " runs per method.")

  results <- rbind(
    measure("save.image()", save.image, load),
    if (include_qs2) {
      rbind(
        measure_qs2("qs_save()"),
        measure_qs2("qs_save() (4 threads)", 4L),
        measure_qs2("qs_save() (4 threads, level 22)", 4L, compress_level = 22L)
      )
    },
    measure('rws_save(compress = "fast")', rws_save, rws_load, compress = "fast"),
    measure('rws_save(compress = "balanced")', rws_save, rws_load, compress = "balanced"),
    measure('rws_save(compress = "compact")', rws_save, rws_load, compress = "compact")
  )
  print(results, row.names = FALSE)
})
