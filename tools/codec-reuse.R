# Which results of an earlier run still hold, so that only the other codecs
# need timing. Used by measure-codecs.R and score-codecs.R, after
# codec-scorecard.R.
#
# What a codec saves depends on the others: it can lose its saving to a new
# one. So a reused result always comes with a new size check of every
# workspace, and holds only if the saving has hardly moved. What this cannot
# notice is a codec that got slower and still writes the same files.
# Name those whose code changed, and time everything before a release.

# Of either limit, and in percent of what the codec saved when it was timed.
reuse_rule <- list(limit = 0.5, saved_pct = 0.1, moved_pct = 10)

# ARM kernels give no name, only the numbers of the maker and the model.
linux_processor <- function(info = readLines("/proc/cpuinfo")) {
  lines <- grep("^model name", info, value = TRUE)[1]
  if (is.na(lines))
    lines <- unique(grep("^CPU (implementer|variant|part)", info, value = TRUE))
  if (length(lines)) paste(sub(".*:\\s*", "", lines), collapse = " ") else "unknown processor"
}

# Added to every measurement: what was timed and when, and where. Times from
# two kinds of machine cannot stand in for each other.
describe_run <- function(directory) {
  git <- function(...) {
    args <- c("-C", shQuote(directory), ...)
    tryCatch(suppressWarnings(system2("git", args, stdout = TRUE, stderr = FALSE)), error = function(e) character())
  }
  commit <- git("rev-parse", "--short", "HEAD")
  if (length(commit) != 1)
    commit <- "unknown commit"
  else if (length(git("status", "--porcelain", "--", "../R", "../inst", "../src")) > 0)
    commit <- paste(commit, "with changes")
  processor <- switch(
    Sys.info()[["sysname"]],
    Darwin = system2("sysctl", c("-n", "machdep.cpu.brand_string"), stdout = TRUE),
    Linux = linux_processor(),
    Windows = Sys.getenv("PROCESSOR_IDENTIFIER"),
    "unknown processor"
  )
  data.frame(timed = paste(commit, "on", Sys.Date()), machine = paste0(processor, ", ", R.version$platform))
}

# Says of each score where it is from. The saving at the time stays with a
# result however often it is reused, or it could creep away a bit at a time.
add_source <- function(scores, trials) {
  only <- function(x) if (is.null(x)) "unknown" else paste(unique(x), collapse = ", ")
  scores$reused <- FALSE
  scores$timed <- only(trials$timed)
  scores$machine <- only(trials$machine)
  scores$timed_saved_pct <- scores$saved_pct
  scores
}

# A column of empty strings comes back as missing values.
read_scores <- function(path) {
  scores <- utils::read.csv(path, stringsAsFactors = FALSE)
  scores$reasons <- ifelse(is.na(scores$reasons), "", scores$reasons)
  scores
}

read_scorecard <- function(directory) {
  path <- file.path(directory, "scorecard.csv")
  if (!file.exists(path))
    stop("no scorecard.csv in ", directory, ". Run tools/score-codecs.R on the earlier run first.")
  scores <- read_scores(path)
  if (!all(c("timed", "machine", "timed_saved_pct") %in% names(scores)))
    stop(path, " does not say where its times are from. Score that run again with this checkout.")
  scores
}

read_sizes <- function(directory, workspaces) {
  files <- file.path(directory, "sizes", paste0(workspaces, ".csv"))
  if (any(!file.exists(files)))
    stop("no size check of ", paste(workspaces[!file.exists(files)], collapse = ", "))
  do.call(rbind, lapply(files, utils::read.csv, stringsAsFactors = FALSE))
}

# Every switch and workspace once, and of the build that was timed. Some
# packages keep a new id or the time in what they return, so building a
# workspace again can move the size of its files by a few bytes.
check_sizes <- function(sizes, codecs, workspaces, unavailable = character(), trials = NULL) {
  key <- function(x) paste(x$mode, x$switch, x$workspace)
  expected <- unlist(lapply(codec_modes, function(mode) {
    switches <- setdiff(codecs$switch[codecs[[mode]]], unavailable)
    if (length(switches)) paste(mode, switches, rep(workspaces, each = length(switches)))
  }))
  if (anyNA(sizes) || nrow(sizes) != length(expected) || !setequal(key(sizes), expected))
    stop("missing, duplicate or unexpected sizes")

  timed <- trials[trials$switch != "control", ]
  same <- sizes[match(key(timed), key(sizes)), ]
  moved <- pmax(abs(timed$without - same$without), abs(timed$saved - same$saved))
  differ <- moved > pmax(100, 1e-4 * timed$without)
  if (any(differ))
    stop("the size check wrote another file than was timed: ", key(timed)[differ][1])
  sizes
}

# One row for each mode and switch in 'sizes', and why it has to be timed.
# An empty reason means that the earlier result holds.
plan_codecs <- function(previous, sizes, machine, again = character(), limits = codec_limits) {
  groups <- split(sizes, list(sizes$switch, sizes$mode), drop = TRUE)
  rows <- lapply(groups, function(files) {
    mode <- files$mode[1]
    old <- previous[previous$mode == mode & previous$switch == files$switch[1], ]
    limit <- limits_for(mode, files$switch[1], limits)
    now <- score_sizes(files)
    reason <- if (files$switch[1] %in% again) {
      "asked for"
    } else if (nrow(old) != 1) {
      "new"
    } else if (old$machine != machine || startsWith(machine, "unknown processor")) {
      "timed on another machine"
    } else if (old$workspaces != now$workspaces) {
      "other workspaces"
    } else if (old$result != "pass") {
      paste("was", old$result)
    } else if (old$ms_per_mib > reuse_rule$limit * limit$ms_per_mib || old$load_pct > reuse_rule$limit * limit$load_pct) {
      "close to a limit"
    } else if (min(old$timed_saved_pct, now$saved_pct) < reuse_rule$saved_pct) {
      "saves little"
    } else if (abs(100 * (now$saved_pct / old$timed_saved_pct - 1)) > reuse_rule$moved_pct) {
      sprintf("saved %.3g%%, now %.3g%%", old$timed_saved_pct, now$saved_pct)
    } else {
      ""
    }
    data.frame(mode = mode, switch = files$switch[1], reason = reason)
  })
  rows <- do.call(rbind, rows)
  rows <- rows[order(match(rows$mode, codec_modes)), ]
  rownames(rows) <- NULL
  rows
}

# The earlier scores that hold. Kept with the new measurements, which are
# then complete without the folder of the earlier run.
write_reused <- function(directory, previous, plan) {
  held <- plan[plan$reason == "", ]
  keep <- paste(previous$mode, previous$switch) %in% paste(held$mode, held$switch)
  utils::write.csv(previous[keep, ], file.path(directory, "reused.csv"), row.names = FALSE)
}

read_reused <- function(directory) {
  path <- file.path(directory, "reused.csv")
  if (file.exists(path))
    read_scores(path)
}

# The catalogue with only the trials that need timing.
without_reused <- function(codecs, reused) {
  for (mode in codec_modes)
    codecs[[mode]] <- codecs[[mode]] & !codecs$switch %in% reused$switch[reused$mode == mode]
  codecs
}

# The earlier scores with what the codecs save now.
reuse_scores <- function(reused, sizes) {
  for (i in seq_len(nrow(reused))) {
    files <- sizes[sizes$mode == reused$mode[i] & sizes$switch == reused$switch[i], ]
    now <- score_sizes(files)
    reused[i, names(now)] <- now
  }
  reused$reused <- rep(TRUE, nrow(reused))
  reused
}
