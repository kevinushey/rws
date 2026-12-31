# Score a complete run of tools/measure-codecs.R from the repository root.
#   Rscript --vanilla tools/score-codecs.R build/scorecard
# Recompute after changing thresholds without repeating the measurements.
# Results reused from an earlier run keep the verdict they had there.
local({
  sys.source("tools/codec-scorecard.R", envir = environment())
  sys.source("tools/codec-reuse.R", envir = environment())
  sys.source("tools/workspaces.R", envir = environment())
  args <- commandArgs(trailingOnly = TRUE)
  if (length(args) != 1)
    stop("usage: Rscript tools/score-codecs.R <measurements directory>")
  directory <- args[1]
  codecs <- read_codecs("tools")
  unavailable <- unavailable_codecs()
  files <- file.path(directory, paste0(names(workspaces), ".csv"))
  if (any(!file.exists(files)))
    stop("missing workspaces: ", paste(names(workspaces)[!file.exists(files)], collapse = ", "))
  trials <- do.call(rbind, lapply(files, read.csv))
  reused <- read_reused(directory)
  trials <- check_trials(trials, without_reused(codecs, reused), names(workspaces), unavailable)
  results <- codec_results(trials)
  scores <- add_source(codec_scorecard(trials), trials)
  scores$encoding <- codecs$encoding[match(scores$switch, codecs$switch)]
  scores$encoding[scores$result == "control"] <- "Defaults vs. defaults"
  counts <- tapply(trials$run, trials$mode, max)
  scores$runs <- as.numeric(counts[scores$mode])
  if (!is.null(reused)) {
    sizes <- check_sizes(read_sizes(directory, names(workspaces)), codecs, names(workspaces), unavailable, trials)
    scores <- sort_scores(rbind(scores, reuse_scores(reused, sizes)))
    # their times by workspace are in the folder of the earlier run
    held <- sizes[paste(sizes$mode, sizes$switch) %in% paste(reused$mode, reused$switch), ]
    held[setdiff(names(results), names(held))] <- rep(NA_real_, nrow(held))
    results <- rbind(results, held[names(results)])
  }
  write.csv(results, file.path(directory, "by-workspace.csv"), row.names = FALSE)
  write.csv(scores, file.path(directory, "scorecard.csv"), row.names = FALSE)
  options(width = max(200, getOption("width")))
  cat("Work counted in ", trials$counter[1], ".\n", sep = "")
  if (any(scores$reused))
    cat(sum(scores$reused), " results are from an earlier run. What they save is up to date, their times are not.\n", sep = "")
  for (mode in codec_modes) {
    group <- scores[scores$mode == mode, ]
    tally <- table(factor(group$result, c("pass", "unclear", "fail")))
    cat("\n", mode, " (", paste(tally, names(tally), collapse = ", "), ")\n", sep = "")
    cat(control_note(group), "\n", sep = "")
    print(codec_table(group, codecs), row.names = FALSE, right = TRUE)
  }
  little <- little_codecs(scores)
  if (length(little))
    cat("\nToo little saved in every mode: ", paste(little, collapse = ", "), "\n", sep = "")
})
