# From the repository root, with the working tree installed:
#   Rscript --vanilla tools/measure-codecs.R build/scorecard 5 [--modes=fast,balanced] [workspace ...]
# Write one CSV per workspace so individual measurements can be repeated.
# Keep every helper out of the global environment the benchmark saves.
local({
  sys.source("tools/compare-builds.R", envir = environment())
  sys.source("tools/round-trip.R", envir = environment())
  sys.source("tools/codec-scorecard.R", envir = environment())
  args <- commandArgs(trailingOnly = TRUE)
  modes <- codec_modes
  subset <- startsWith(args, "--modes=")
  if (any(subset)) {
    modes <- strsplit(sub("^--modes=", "", args[subset]), ",", fixed = TRUE)[[1]]
    if (sum(subset) != 1 || !length(modes) || anyDuplicated(modes) || !all(modes %in% codec_modes))
      stop("expected a comma-separated list of compression modes")
    args <- args[!subset]
  }
  if (length(args) < 2)
    stop("usage: Rscript tools/measure-codecs.R <directory> <runs> [--modes=a,b] [workspace ...]")
  runs <- as.integer(args[2])
  if (is.na(runs) || runs < 1 || !grepl("^[0-9]+$", args[2]))
    stop("runs must be a positive integer")
  if (any(startsWith(names(Sys.getenv()), "RWS_")))
    stop("unset the RWS_ environment variables before measuring")
  dir.create(args[1], recursive = TRUE, showWarnings = FALSE)
  output <- normalizePath(args[1], mustWork = TRUE)
  codecs <- read_codecs("tools")
  data <- file.path(tools::R_user_dir("rws", "cache"), "workspaces")
  selected <- if (length(args) > 2) args[-(1:2)]
  workspaces <- compare_builds$read_definitions("tools/workspaces.R", selected)
  compare_builds$install_missing("bench")
  compare_builds$prepare(workspaces, data)
  setwd(data)
  for (name in names(workspaces)) {
    message(Sys.time(), " building ", name)
    before <- ls(globalenv(), all.names = TRUE)
    eval(workspaces[[name]]$code, globalenv())
    message(Sys.time(), " measuring ", name)
    path <- file.path(output, paste0(name, ".csv"))
    results <- measure_codecs(globalenv(), tempdir(), codecs, runs, name, output, modes)
    results <- cbind(workspace = name, results)
    # Rerunning selected modes replaces their complete set of trials.
    if (length(modes) < length(codec_modes) && file.exists(path)) {
      old <- read.csv(path)
      results <- rbind(old[!old$mode %in% modes, ], results)
    }
    write.csv(results, path, row.names = FALSE)
    message(Sys.time(), " finished ", name)
    compare_builds$remove_workspace(before)
    gc()
  }
})
