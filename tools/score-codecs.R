# Score a complete run of tools/measure-codecs.R from the repository root.
#   Rscript --vanilla tools/score-codecs.R build/scorecard
# Recompute after changing thresholds without repeating the measurements.
local({
  sys.source("tools/codec-scorecard.R", envir = environment())
  sys.source("tools/workspaces.R", envir = environment())
  args <- commandArgs(trailingOnly = TRUE)
  if (length(args) != 1)
    stop("usage: Rscript tools/score-codecs.R <measurements directory>")
  directory <- args[1]
  codecs <- read_codecs("tools")
  files <- file.path(directory, paste0(names(workspaces), ".csv"))
  if (any(!file.exists(files)))
    stop("missing workspaces: ", paste(names(workspaces)[!file.exists(files)], collapse = ", "))
  trials <- do.call(rbind, lapply(files, read.csv))
  results <- codec_results(trials, codecs, names(workspaces), unavailable_codecs())
  scores <- codec_scorecard(results)
  scores$encoding <- codecs$encoding[match(scores$switch, codecs$switch)]
  scores$encoding[scores$result == "control"] <- "Defaults vs. defaults"
  counts <- tapply(trials$run, trials$mode, max)
  scores$runs <- as.numeric(counts[scores$mode])
  write.csv(results, file.path(directory, "by-workspace.csv"), row.names = FALSE)
  write.csv(scores, file.path(directory, "scorecard.csv"), row.names = FALSE)
  options(width = max(160, getOption("width")))
  for (mode in codec_modes) {
    group <- scores[scores$mode == mode, ]
    cat("\n", mode, " (", sum(group$result == "pass"), "/", nrow(group) - 1, " passed)\n", sep = "")
    control <- group[group$result == "control", ]
    limits <- codec_limits[codec_limits$mode == mode, ]
    if (control$save_p95 > limits$save_p95 || control$load_pct > limits$load_pct)
      cat("The control exceeds a timing limit. Treat similar differences as inconclusive.\n")
    print(codec_table(group, codecs), row.names = FALSE, right = TRUE)
  }
})
