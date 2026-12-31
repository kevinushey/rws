# From the repository root, with the working tree installed:
#   Rscript --vanilla tools/measure-codecs.R build/scorecard 5 [--modes=fast,balanced] [workspace ...]
# Write one CSV per workspace so individual measurements can be repeated.
#
# To time only what an earlier, scored run has not settled:
#   Rscript --vanilla tools/measure-codecs.R build/scorecard 5 --previous=build/earlier [--again=RWS_GRID,RWS_QR]
# This checks the size of every file first, --jobs=n workspaces at a time.
# See tools/codec-reuse.R for the rule, and name the codecs whose code has
# changed with --again. What it reuses is in reused.csv of the new folder,
# which later commands for that folder go by too.
#
# The size check of single workspaces, which --previous runs by itself:
#   Rscript --vanilla tools/measure-codecs.R build/scorecard sizes [workspace ...]
#
# Keep every helper out of the global environment the benchmark saves.
local({
  sys.source("tools/compare-builds.R", envir = environment())
  sys.source("tools/round-trip.R", envir = environment())
  sys.source("tools/codec-scorecard.R", envir = environment())
  sys.source("tools/codec-reuse.R", envir = environment())
  usage <- paste(
    "usage: Rscript tools/measure-codecs.R <directory> <runs> [--modes=a,b] [workspace ...]",
    "       Rscript tools/measure-codecs.R <directory> <runs> --previous=<directory> [--again=A,B] [--jobs=n]",
    "       Rscript tools/measure-codecs.R <directory> sizes [workspace ...]",
    sep = "\n"
  )
  args <- commandArgs(trailingOnly = TRUE)
  options <- list()
  for (arg in args[startsWith(args, "--")]) {
    parts <- regmatches(arg, regexec("^--(modes|previous|again|jobs)=(.+)$", arg))[[1]]
    if (length(parts) != 3 || !is.null(options[[parts[2]]]))
      stop("unknown, empty or repeated option '", arg, "'\n", usage)
    options[[parts[2]]] <- parts[3]
  }
  args <- args[!startsWith(args, "--")]
  if (length(args) < 2)
    stop(usage)
  several <- function(x) if (!is.null(x)) strsplit(x, ",", fixed = TRUE)[[1]]

  sizes_only <- args[2] == "sizes"
  runs <- if (sizes_only) 0L else suppressWarnings(as.integer(args[2]))
  if (!sizes_only && (is.na(runs) || runs < 1 || !grepl("^[0-9]+$", args[2])))
    stop("runs must be a positive integer, or 'sizes'")
  modes <- if (is.null(options$modes)) codec_modes else several(options$modes)
  if (!length(modes) || anyDuplicated(modes) || !all(modes %in% codec_modes))
    stop("expected a comma-separated list of compression modes")
  selected <- if (length(args) > 2) args[-(1:2)]
  # A result is about every workspace, and so is the choice to reuse it.
  if (!is.null(options$previous) && (sizes_only || !is.null(options$modes) || !is.null(selected)))
    stop("--previous needs every mode and workspace\n", usage)
  if (is.null(options$previous) && !(is.null(options$again) && is.null(options$jobs)))
    stop("--again and --jobs need --previous\n", usage)
  cores <- parallel::detectCores(logical = FALSE)
  jobs <- if (is.null(options$jobs)) max(1, min(8, cores %/% 2), na.rm = TRUE) else as.integer(options$jobs)
  if (is.na(jobs) || jobs < 1)
    stop("--jobs must be a positive integer")
  if (any(startsWith(names(Sys.getenv()), "RWS_")))
    stop("unset the RWS_ environment variables before measuring")

  dir.create(args[1], recursive = TRUE, showWarnings = FALSE)
  output <- normalizePath(args[1], winslash = "/", mustWork = TRUE)
  size_dir <- file.path(output, "sizes")
  codecs <- read_codecs("tools")
  again <- several(options$again)
  if (!all(again %in% codecs$switch))
    stop("unknown switch: ", paste(setdiff(again, codecs$switch), collapse = ", "))
  source <- describe_run("tools")
  if (!is.null(options$previous)) {
    if (normalizePath(options$previous, winslash = "/", mustWork = TRUE) == output)
      stop("measure into another folder than that of the earlier run")
    previous <- read_scorecard(options$previous)
  }

  data <- file.path(tools::R_user_dir("rws", "cache"), "workspaces")
  workspaces <- compare_builds$read_definitions("tools/workspaces.R", selected)
  compare_builds$install_missing("bench")
  if (!sizes_only)
    work <- work_counter("tools")
  compare_builds$prepare(workspaces, data)

  if (!is.null(options$previous)) {
    message(Sys.time(), " checking the sizes of ", length(workspaces), " workspaces, ", jobs, " at a time")
    dir.create(size_dir, showWarnings = FALSE)
    unlink(file.path(size_dir, paste0(names(workspaces), rep(c(".csv", ".log"), each = length(workspaces)))))
    cluster <- parallel::makePSOCKcluster(min(jobs, length(workspaces)))
    status <- tryCatch({
      check <- function(name, root, rscript, output) {
        setwd(root)
        log <- file.path(output, "sizes", paste0(name, ".log"))
        system2(rscript, c("--vanilla", "tools/measure-codecs.R", shQuote(output), "sizes", name), stdout = log, stderr = log)
      }
      environment(check) <- baseenv()
      rscript <- file.path(R.home("bin"), "Rscript")
      unlist(parallel::clusterApplyLB(cluster, names(workspaces), check, getwd(), rscript, output))
    }, finally = parallel::stopCluster(cluster))
    if (any(status != 0))
      stop("the size check failed for ", paste(names(workspaces)[status != 0], collapse = ", "), ". See the logs in ", size_dir)

    unavailable <- unavailable_codecs()
    sizes <- check_sizes(read_sizes(output, names(workspaces)), codecs, names(workspaces), unavailable)
    plan <- plan_codecs(previous, sizes, source$machine, again)
    write_reused(output, previous, plan)
    rows <- plan[plan$reason != "", ]
    message(sum(plan$reason == ""), " of ", nrow(plan), " results of the earlier run hold. Timing the others:")
    for (mode in unique(rows$mode))
      message("  ", mode, ": ", with(rows[rows$mode == mode, ], paste0(switch, " (", reason, ")", collapse = ", ")))
  }

  reused <- if (!sizes_only) read_reused(output)
  if (!is.null(reused)) {
    message("reusing ", nrow(reused), " results, see ", file.path(output, "reused.csv"))
    codecs <- without_reused(codecs, reused)
  }
  if (sizes_only)
    dir.create(size_dir, showWarnings = FALSE)

  setwd(data)
  for (name in names(workspaces)) {
    message(Sys.time(), " building ", name)
    before <- ls(globalenv(), all.names = TRUE)
    eval(workspaces[[name]]$code, globalenv())
    message(Sys.time(), " measuring ", name)
    if (sizes_only) {
      results <- size_codecs(globalenv(), tempdir(), codecs, name, output, modes)
      write_measurements(file.path(size_dir, paste0(name, ".csv")), cbind(workspace = name, results))
    } else {
      results <- measure_codecs(globalenv(), tempdir(), codecs, runs, name, output, work, modes)
      write_measurements(file.path(output, paste0(name, ".csv")), cbind(workspace = name, results, source))
    }
    message(Sys.time(), " finished ", name)
    compare_builds$remove_workspace(before)
    gc()
  }
})
