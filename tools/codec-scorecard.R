# Shared by benchmark.Rmd and measure-codecs.R. Times are in milliseconds.
codec_modes <- c("fast", "balanced", "compact")

unavailable_codecs <- function() {
  c(
    if (!.Call(rws:::r_rws_exact_division)) c("RWS_GRID", "RWS_SCALES", "RWS_DECIMAL_PREDICTION", "RWS_GLM", "RWS_FLOAT32_LATTICE"),
    if (!any(.Call(rws:::r_rws_qr_exact))) c("RWS_QR", "RWS_QR_LOOKUPS", "RWS_FIT", "RWS_PRODUCTS", "RWS_PREDICTIONS"),
    if (!.Call(rws:::r_rws_logarithms_exact)) "RWS_LOG"
  )
}

# Builds tools/cpu-work.c and returns a function that reads its counter.
# What it counts is in the attribute "kind".
work_counter <- function(directory) {
  build <- tempfile("cpu-work-")
  dir.create(build)
  stopifnot(file.copy(file.path(directory, "cpu-work.c"), build))
  build <- normalizePath(build, winslash = "/")
  library <- file.path(build, paste0("cpu-work", .Platform$dynlib.ext))
  args <- c("CMD", "SHLIB", "-o", shQuote(library), shQuote(file.path(build, "cpu-work.c")))
  # On Windows, R CMD SHLIB leaves a tmp.def in the working directory for a
  # moment. Processes that start together would remove each other's.
  owd <- setwd(build)
  on.exit(setwd(owd))
  output <- suppressWarnings(system2(file.path(R.home("bin"), "R"), args, stdout = TRUE, stderr = TRUE))
  if (!is.null(attr(output, "status")) || !file.exists(library))
    stop(paste(c("could not build tools/cpu-work.c:", output), collapse = "\n"))

  symbol <- getNativeSymbolInfo("cpu_work", dyn.load(library))
  read <- function() .C(symbol, work = 0, kind = 0L)
  kind <- read()$kind
  if (kind == 0)
    stop("this system does not say how much the process has computed")
  structure(function() read()$work, kind = c("instructions", "cycles", "cpu time")[kind])
}

# The elapsed milliseconds and the work of evaluating 'code'. Start after a
# collection, so that no trial pays for what an earlier one left behind.
measure_call <- function(code, work) {
  gc(FALSE)
  before <- work()
  start <- bench::hires_time()
  force(code)
  elapsed <- as.numeric(bench::hires_time() - start) * 1000
  list(ms = elapsed, work = work() - before)
}

# Each trial starts from the defaults. In particular, setting a switch to
# 1 can force a full search, which is not what we want to time.
save_trial <- function(envir, mode, path, switch, work) {
  if (!is.na(switch)) {
    do.call(Sys.setenv, stats::setNames(list("0"), switch))
    on.exit(Sys.unsetenv(switch))
  }
  used <- measure_call(rws::rws_save(path, envir = envir, compress = mode), work)
  c(list(bytes = readBin(path, "raw", file.size(path))), used)
}

check_workspace <- function(loaded, original) {
  variables <- ls(original, all.names = TRUE)
  if (!setequal(ls(loaded, all.names = TRUE), variables))
    stop("different bindings after loading")
  # A model's formula can point back at the workspace. rws restores
  # that reference to the destination of the load. Translate it back
  # before comparing R's serialization of the two values.
  hook <- function(x) if (identical(x, loaded)) "workspace"
  for (name in variables) {
    restored <- serialize(loaded[[name]], NULL, refhook = hook)
    expected <- serialize(original[[name]], NULL)
    if (!identical(restored, expected)) {
      # R's own round trip can change the layout of an environment
      # (for example, in a ggplot). Give both sides the same trip.
      restored <- serialize(unserialize(restored, refhook = function(key) original), NULL)
      expected <- serialize(unserialize(expected), NULL)
    }
    if (!identical(restored, expected))
      stop("'", name, "' differs after loading")
  }
}

load_trial <- function(path, original, check, bytes, label, failures, work) {
  loaded <- new.env()
  stage <- "read"
  tryCatch({
    used <- measure_call(rws::rws_load(path, envir = loaded), work)
    if (check) {
      stage <- "comparison"
      check_workspace(loaded, original)
    }
    used
  }, error = function(error) {
    # saveRDS records the global environment by name. Keep its bindings.
    saved <- list(label = label, bytes = bytes, x = as.list(original, all.names = TRUE))
    if (stage == "comparison")
      saved$result <- loaded
    stop_round_trip(saved, stage, error, failures)
  })
}

# Follow or precede each trial with a default save of its own. A single
# default for all of them would pass its noise on to every codec at once,
# and drift between the two would count as a difference. The control is one
# more pair, with the defaults on both sides. Reverse the order of
# everything on alternate rounds. Reading an identical file is the very same
# operation, so such a pair takes the control's load for both sides.
measure_codecs <- function(envir, dir, codecs, runs, workspace, failures, work, modes = codec_modes) {
  paths <- c(on = file.path(dir, "default.rws"), off = file.path(dir, "trial.rws"))
  unavailable <- unavailable_codecs()
  rows <- list()
  for (mode in modes) {
    switches <- setdiff(codecs$switch[codecs[[mode]]], unavailable)
    # Comparing the objects can change R's reference counts and so the
    # sharing markers. Do this once before collecting any sizes.
    default <- save_trial(envir, mode, paths[["on"]], NA_character_, work)$bytes
    load_trial(paths[["on"]], envir, TRUE, default, paste(workspace, mode, "defaults warmup"), failures, work)
    default <- save_trial(envir, mode, paths[["on"]], NA_character_, work)$bytes

    variants <- c(control = NA_character_, stats::setNames(switches, switches))
    for (run in seq_len(runs)) {
      sides <- if (run %% 2 == 1) c("on", "off") else c("off", "on")
      pairs <- list()
      for (name in if (run %% 2 == 1) names(variants) else rev(names(variants))) {
        save <- load <- list()
        for (side in sides) {
          switch <- if (side == "on") NA_character_ else variants[[name]]
          save[[side]] <- save_trial(envir, mode, paths[[side]], switch, work)
          if (is.na(switch) && !identical(save[[side]]$bytes, default)) {
            label <- paste(workspace, mode, "defaults", side, "for", name, "run", run)
            saved <- list(label = label, bytes = save[[side]]$bytes, default = default)
            stop(label, " differ from the default save. Saved as ", save_round_trip(saved, failures))
          }
        }

        changed <- !identical(save$off$bytes, default)
        if (changed || name == "control") {
          for (side in sides) {
            label <- paste0(workspace, " ", mode, " ", name, if (side == "off" && changed) "=0", " run ", run)
            check <- run == 1 && side == "off"
            load[[side]] <- load_trial(paths[[side]], envir, check, save[[side]]$bytes, label, failures, work)
          }
        }

        without <- length(save$off$bytes)
        size <- list(changed = changed, without = without, saved = without - length(default))
        pairs[[name]] <- list(size = size, save = lapply(save, `[`, c("ms", "work")), load = load)
      }

      for (name in c(switches, "control")) {
        pair <- pairs[[name]]
        if (!length(pair$load))
          pair$load <- list(on = pairs$control$load$on, off = pairs$control$load$on)
        rows[[length(rows) + 1]] <- data.frame(
          mode = mode,
          switch = name,
          run = run,
          pair$size,
          save_off = pair$save$off$ms,
          save_on = pair$save$on$ms,
          load_off = pair$load$off$ms,
          load_on = pair$load$on$ms,
          save_off_work = pair$save$off$work,
          save_on_work = pair$save$on$work,
          load_off_work = pair$load$off$work,
          load_on_work = pair$load$on$work,
          counter = attr(work, "kind")
        )
      }
    }
  }
  do.call(rbind, rows)
}

# Only the sizes, from one save for each switch. Unlike times they are exact,
# so this can run while the machine is busy. Nothing but the default is
# loaded: measure_codecs() checks the files it times.
size_codecs <- function(envir, dir, codecs, workspace, failures, modes = codec_modes) {
  path <- file.path(dir, "sizes.rws")
  save <- function(mode, switch) save_trial(envir, mode, path, switch, function() 0)$bytes
  rows <- list()
  for (mode in modes) {
    # as in measure_codecs(), before collecting any sizes
    default <- save(mode, NA_character_)
    load_trial(path, envir, TRUE, default, paste(workspace, mode, "defaults warmup"), failures, function() 0)
    default <- save(mode, NA_character_)
    for (switch in setdiff(codecs$switch[codecs[[mode]]], unavailable_codecs())) {
      bytes <- save(mode, switch)
      rows[[length(rows) + 1]] <- data.frame(
        mode = mode,
        switch = switch,
        changed = !identical(bytes, default),
        without = length(bytes),
        saved = length(bytes) - length(default)
      )
    }
  }
  do.call(rbind, rows)
}

# A partial rerun replaces only the selected modes. Finish writing the
# new file before replacing the measurements from the previous run.
write_measurements <- function(path, results) {
  modes <- unique(results$mode)
  if (length(modes) < length(codec_modes) && file.exists(path)) {
    old <- utils::read.csv(path, stringsAsFactors = FALSE)
    results <- rbind(old[!old$mode %in% modes, ], results)
  }
  partial <- tempfile(tmpdir = dirname(path))
  on.exit(unlink(partial))
  utils::write.csv(results, partial, row.names = FALSE)
  if (!file.rename(partial, path))
    stop("could not save measurements to ", path)
}

# What decides whether a trial belongs in a mode is the price of a MiB, in
# milliseconds of one save and one load, and how much longer it may take to
# load everything. The overhead of a trial on files it does little for is a
# question of its own: see score_codec(). Percentages are as printed (1
# means 1%).
codec_limits <- data.frame(
  mode = codec_modes,
  ms_per_mib = c(2, 25, 250),
  load_pct = c(1, 5, 25),
  overhead_pct = c(1, 3, 5),
  overhead_ms = c(1, 1, 1)
)

# Trials that a mode keeps at a price above its limits, because of how much
# they save. Each has limits of its own for cost and load, a little above
# what it was measured at, so that a slower search still fails. The reasons
# are in codec-scorecard.md.
codec_exceptions <- data.frame(
  mode = "compact",
  switch = "RWS_CONTEXTS",
  ms_per_mib = 450,
  load_pct = 90
)

is_exception <- function(mode, switch) {
  paste(mode, switch) %in% paste(codec_exceptions$mode, codec_exceptions$switch)
}

# The row of 'limits' for one trial.
limits_for <- function(mode, switch, limits = codec_limits) {
  limit <- limits[limits$mode == mode, ]
  if (is_exception(mode, switch)) {
    own <- codec_exceptions[codec_exceptions$mode == mode & codec_exceptions$switch == switch, ]
    limit[c("ms_per_mib", "load_pct")] <- own[c("ms_per_mib", "load_pct")]
  }
  limit
}

# Check the coverage before reducing the measurements. A missing result
# must never look like a trial that cost nothing or never won. Returns the
# trials with what compare_pairs() adds.
check_trials <- function(trials, codecs, workspaces, unavailable = character()) {
  timing <- c("save_off", "save_on", "load_off", "load_on")
  counts <- paste0(timing, "_work")
  absent <- setdiff(c(counts, "counter"), names(trials))
  if (length(absent) > 0)
    stop("the measurements have no counts of work. Measure again with this checkout.")

  if (anyNA(trials) || any(!is.finite(trials$run) | trials$run < 1) ||
      any(!is.finite(trials$without) | !is.finite(trials$saved)) ||
      any(trials$without <= 0 | trials$without <= trials$saved))
    stop("invalid codec measurements")
  times <- as.matrix(trials[c(timing, counts)])
  if (any(!is.finite(times) | times <= 0))
    stop("invalid codec timings")
  if (length(unique(trials$counter)) != 1)
    stop("the measurements count different kinds of work: ", paste(unique(trials$counter), collapse = ", "))
  if (length(unique(trials$machine)) > 1)
    stop("the measurements are from different machines: ", paste(unique(trials$machine), collapse = ", "))

  keys <- c("mode", "switch", "workspace")
  expected <- lapply(codec_modes, function(mode) {
    switches <- setdiff(codecs$switch[codecs[[mode]]], unavailable)
    runs <- trials$run[trials$mode == mode]
    if (!length(runs))
      stop("missing mode: ", mode)
    expand.grid(
      mode = mode,
      switch = c(switches, "control"),
      workspace = workspaces,
      run = seq_len(max(runs)),
      stringsAsFactors = FALSE
    )
  })
  expected <- do.call(rbind, expected)
  key <- function(x) paste(x$mode, x$switch, x$workspace, x$run)
  if (nrow(trials) != nrow(expected) || !setequal(key(trials), key(expected)))
    stop("missing, duplicate or unexpected codec measurements")

  # Keep file sizes exact. Even a one-byte disagreement needs investigation.
  sizes <- unique(trials[c(keys, "changed", "without", "saved")])
  if (anyDuplicated(sizes[keys]))
    stop("the same switch gave inconsistent sizes")
  defaults <- unique(data.frame(
    workspace = sizes$workspace,
    mode = sizes$mode,
    bytes = sizes$without - sizes$saved
  ))
  if (anyDuplicated(defaults[c("workspace", "mode")]))
    stop("inconsistent default sizes")
  if (any(!sizes$changed & sizes$saved != 0) || any(sizes$changed & sizes$switch == "control"))
    stop("inconsistent byte comparisons")

  compare_pairs(trials)
}

# How much more each default takes than the trial it is paired with, in
# percent and in milliseconds. Counts of work repeat far better than times,
# so the percentage comes from those. Only the scale comes from the timer:
# the fastest default save or load of the workspace in that mode.
compare_pairs <- function(trials) {
  for (direction in c("save", "load")) {
    on <- trials[[paste0(direction, "_on")]]
    fastest <- stats::ave(on, trials$mode, trials$workspace, FUN = min)
    ratio <- trials[[paste0(direction, "_on_work")]] / trials[[paste0(direction, "_off_work")]]
    trials[[paste0(direction, "_ms")]] <- fastest
    trials[[paste0(direction, "_pct")]] <- 100 * (ratio - 1)
    trials[[paste0(direction, "_extra")]] <- fastest * (1 - 1 / ratio)
  }
  trials
}

# One row for each workspace, mode and switch: its sizes, the fastest
# default save and load, and the median change in each with the switch on.
codec_results <- function(trials) {
  keys <- c("mode", "switch", "workspace")
  fixed <- unique(trials[c(keys, "changed", "without", "saved", "save_ms", "load_ms")])
  change <- stats::aggregate(trials[c("save_pct", "load_pct")], trials[keys], stats::median)
  merge(fixed, change, by = keys)
}

# The median over the rounds, and bounds that hold it with at least 90%
# confidence whatever the noise looks like: two of the sorted values, which
# with five rounds are the smallest and the largest. Fewer rounds than that
# cannot give such bounds.
estimate <- function(x) {
  x <- sort(x)
  below <- stats::qbinom(0.05, length(x), 0.5)
  bounds <- if (below > 0) x[c(below, length(x) + 1 - below)] else c(-Inf, Inf)
  c(middle = stats::median(x), low = bounds[[1]], high = bounds[[2]])
}

# What one switch saves in one mode. 'files' has a row for each workspace.
score_sizes <- function(files) {
  saved <- sum(files$saved)
  without <- sum(files$without)
  share <- files$saved / files$without
  general <- saved / without >= 0.001
  specialty <- share >= 0.02 & files$saved >= 32 * 1024
  # The strongest percentage saving need not be the one that cleared
  # the absolute threshold. Show a qualifying example when one exists.
  candidates <- if (any(specialty)) which(specialty) else seq_along(share)
  example <- candidates[which.max(share[candidates])]
  data.frame(
    workspaces = nrow(files),
    smaller = sum(files$saved > 0),
    larger = sum(files$saved < 0),
    saved_bytes = saved,
    saved_pct = 100 * saved / without,
    # Too little to earn a place in the format, whatever it costs a mode.
    little = saved <= 0 || !(general || any(specialty)),
    example = if (share[example] > 0) files$workspace[example] else NA_character_,
    example_pct = max(0, share[example]) * 100,
    example_bytes = max(0, files$saved[example])
  )
}

# 'x' has every round of one switch in one mode. Two separate questions:
#
# - result: are the bytes saved worth more than the time they take? Charge
#   the extra time of one save and one load of every workspace, including
#   losses and unchanged files. A trial fails only if it misses a limit at
#   both bounds, and is unclear if a limit lies between them.
# - overhead: does the search give up soon enough where it saves less than
#   1%? A workspace is slow if every bound is over both limits. This calls
#   for a cheaper way out of the search, whatever the result is.
score_codec <- function(x, limits) {
  x <- x[order(x$workspace, x$run), ]
  files <- x[!duplicated(x$workspace), ]
  rounds <- function(column) matrix(x[[column]], nrow(files), byrow = TRUE)

  saved <- sum(files$saved)
  save_extra <- rounds("save_extra")
  load_extra <- rounds("load_extra")
  extra <- estimate(colSums(save_extra) + colSums(load_extra))
  cost <- if (saved > 0) extra / (saved / 2^20) else c(middle = NA, low = NA, high = NA)
  load <- estimate(100 * colSums(load_extra) / colSums(files$load_ms - load_extra))
  # The timer's own answer. One far from 'extra' says that the work counted
  # is not what takes the time.
  timed <- stats::median(colSums(rounds("save_on") - rounds("save_off") + rounds("load_on") - rounds("load_off")))

  low <- c(cost = cost[["low"]], load = load[["low"]])
  high <- c(cost = cost[["high"]], load = load[["high"]])
  limit <- c(cost = limits$ms_per_mib, load = limits$load_pct)
  failed <- names(limit)[!is.na(low) & low > limit]
  unclear <- names(limit)[!is.na(low) & low <= limit & high > limit]
  if (saved <= 0)
    failed <- c("size", failed)

  idle <- which(files$saved / files$without < 0.01)
  named <- c(middle = 0, low = 0, high = 0)
  save_pct <- rounds("save_pct")
  pct <- vapply(idle, function(i) estimate(save_pct[i, ]), named)
  ms <- vapply(idle, function(i) estimate(save_extra[i, ]), named)
  slow <- pct["low", ] > limits$overhead_pct & ms["low", ] > limits$overhead_ms
  # Without bounds nothing is known to be fast either.
  suspect <- !slow & (pct["middle", ] > limits$overhead_pct & ms["middle", ] > limits$overhead_ms | !is.finite(pct["low", ]))
  shown <- if (any(slow)) which(slow) else if (any(suspect)) which(suspect) else seq_along(idle)
  worst <- shown[which.max(ms["middle", shown])]
  control <- x$switch[1] == "control"

  data.frame(
    mode = x$mode[1],
    switch = x$switch[1],
    score_sizes(files),
    extra_ms = extra[["middle"]],
    extra_low = extra[["low"]],
    extra_high = extra[["high"]],
    timed_ms = timed,
    ms_per_mib = cost[["middle"]],
    ms_per_mib_low = cost[["low"]],
    ms_per_mib_high = cost[["high"]],
    load_pct = load[["middle"]],
    load_low = load[["low"]],
    load_high = load[["high"]],
    result = if (control) "control" else if (length(failed)) "fail" else if (length(unclear)) "unclear" else "pass",
    reasons = if (control) "" else paste(if (length(failed)) failed else unclear, collapse = ", "),
    idle = length(idle),
    overhead = if (!length(idle)) "none" else if (any(slow)) "slow" else if (any(suspect)) "unclear" else "ok",
    slow = sum(slow),
    worst = if (length(idle)) files$workspace[idle[worst]] else NA_character_,
    worst_pct = if (length(idle)) pct["middle", worst] else NA_real_,
    worst_ms = if (length(idle)) ms["middle", worst] else NA_real_
  )
}

codec_scorecard <- function(trials, limits = codec_limits) {
  groups <- split(trials, list(trials$mode, trials$switch), drop = TRUE)
  scores <- lapply(groups, function(x) {
    score_codec(x, limits_for(x$mode[1], x$switch[1], limits))
  })
  sort_scores(do.call(rbind, scores))
}

sort_scores <- function(scores) {
  outcome <- match(scores$result, c("control", "pass", "unclear", "fail"))
  scores <- scores[order(match(scores$mode, codec_modes), outcome, -scores$saved_pct), ]
  rownames(scores) <- NULL
  scores
}

# What the defaults cost against themselves is noise, and so is any saving
# worth less than that. 'scores' are those of one mode.
control_note <- function(scores, limits = codec_limits) {
  control <- scores[scores$result == "control", ]
  if (!is.finite(control$extra_low))
    return("Fewer than five rounds cannot tell a difference from noise, so no codec can pass.")
  noise <- max(abs(c(control$extra_low, control$extra_high)))
  kib <- 1024 * noise / limits$ms_per_mib[limits$mode == control$mode]
  note <- sprintf(
    "The defaults differed from themselves by %.1f to %.1f ms over all workspaces. Expect no clear result for a codec that saves less than %s KiB.",
    control$extra_low, control$extra_high, format(ceiling(kib), big.mark = ",")
  )
  if (control$overhead != "ok")
    note <- paste(note, "They also differed on", control$worst, "alone. Measure again on a quieter machine.")
  note
}

# Switches that save too little in every mode that tries them. A mode can
# drop one at any time, but a release has to read what it wrote for good.
little_codecs <- function(scores) {
  scores <- scores[scores$result != "control", ]
  little <- tapply(scores$little, scores$switch, all)
  names(little)[little]
}

# Both the report and the standalone runner use the same catalogue.
read_codecs <- function(directory, installed = system.file("codecs.csv", package = "rws")) {
  codecs <- utils::read.csv(file.path(directory, "../inst/codecs.csv"))
  # The installed writer may come from another checkout. Never attribute
  # a trial to a mode that doesn't try it, or silently miss one it does.
  if (!file.exists(installed) || !identical(utils::read.csv(installed), codecs))
    stop("the installed rws codec catalogue is missing or differs. Reinstall rws from this checkout.")
  sources <- unlist(lapply(Sys.glob(file.path(directory, "../src/*.c")), readLines))
  read <- gsub('"', "", unique(unlist(regmatches(sources, gregexpr('"RWS_[A-Z0-9_]+"', sources)))))
  unmatched <- sort(union(setdiff(read, codecs$switch), setdiff(codecs$switch, read)))
  if (length(unmatched) > 0)
    stop("the switches in src/ differ from the encodings table: ", paste(unmatched, collapse = ", "))
  # An opt-in trial still belongs in the catalogue even if no mode enables it.
  stopifnot(
    !anyDuplicated(codecs$switch),
    !anyNA(codecs),
    all(vapply(codecs[codec_modes], is.logical, TRUE))
  )
  codecs
}

codec_table <- function(scores, codecs) {
  pct <- function(x, sign = "") {
    x[abs(x) < 0.005] <- 0
    ifelse(is.na(x), "—", sprintf(paste0("%", sign, ".2f%%"), x))
  }
  number <- function(x) {
    ifelse(abs(x) < 100, sprintf("%.2f", x), format(round(x), big.mark = ",", trim = TRUE))
  }
  bounds <- function(show, middle, low, high) {
    ifelse(is.finite(low), paste0(show(middle), " (", show(low), " to ", show(high), ")"), show(middle))
  }
  cost <- bounds(number, scores$ms_per_mib, scores$ms_per_mib_low, scores$ms_per_mib_high)
  load <- bounds(pct, scores$load_pct, scores$load_low, scores$load_high)
  labels <- codecs$encoding[match(scores$switch, codecs$switch)]
  bytes <- format(scores$example_bytes, big.mark = ",", scientific = FALSE, trim = TRUE)
  example <- paste0(scores$example, " ", pct(scores$example_pct), " (", bytes, " B)")
  own <- ifelse(is_exception(scores$mode, scores$switch), " (own limits)", "")
  # see tools/codec-reuse.R
  source <- if (is.null(scores$reused)) "" else ifelse(scores$reused, paste0(", from ", scores$timed), "")
  worst <- sprintf("%s %s (%.1f ms)", scores$worst, pct(scores$worst_pct, "+"), scores$worst_ms)
  data.frame(
    Encoding = ifelse(scores$result == "control", "Defaults vs. defaults", labels),
    Saved = ifelse(scores$saved_pct == 0, "0%", sprintf("%.3g%%", scores$saved_pct)),
    Example = ifelse(is.na(scores$example), "—", example),
    `ms/MiB` = ifelse(is.na(scores$ms_per_mib), "—", cost),
    Load = load,
    Result = paste0(trimws(paste(scores$result, scores$reasons)), own, source),
    Overhead = ifelse(
      scores$overhead == "slow",
      paste0(scores$slow, " slow: ", worst),
      ifelse(scores$overhead == "unclear", paste0("unclear: ", worst), ifelse(scores$overhead == "none", "—", "ok"))
    ),
    check.names = FALSE
  )
}

# The share of the file each switch saved on each workspace, as an HTML table
# with coloured cells. As an image, the hundreds of small labels take about
# seventy times the space, and every refresh of the article commits it again.
# The switches of a mode are sorted by their mean over the workspaces, where
# one that left a file unchanged saved nothing.
encoding_map <- function(results, codecs, workspaces) {
  share <- ifelse(results$changed, results$saved / results$without, NA)
  # the floor only avoids dividing by zero
  depth <- pmax(share, 0) / max(share, 0.01, na.rm = TRUE)
  cells <- ifelse(
    is.na(share),
    "<td></td>",
    sprintf(
      '<td%s style="--saved:%.2f">%s</td>',
      ifelse(depth > 0.6, ' class="deep"', ""),
      depth,
      # not sprintf(), which would write a tiny loss as -0.0
      format(round(100 * share, 1), nsmall = 1, trim = TRUE)
    )
  )

  key <- paste(results$mode, results$switch, results$workspace)
  names <- paste0('<th scope="col">', workspaces, "</th>", collapse = "")
  rows <- lapply(intersect(codec_modes, results$mode), function(mode) {
    used <- codecs[codecs$switch %in% results$switch[results$mode == mode], ]
    shown <- match(paste(mode, used$switch, rep(workspaces, each = nrow(used))), key)
    stopifnot(!anyNA(shown), length(shown) == sum(results$mode == mode))
    saved <- matrix(share[shown], nrow(used))
    sorted <- order(rowMeans(replace(saved, is.na(saved), 0)), decreasing = TRUE)
    grid <- matrix(cells[shown], nrow(used))[sorted, , drop = FALSE]
    c(
      "<tbody>",
      paste0('<tr><th scope="rowgroup">', mode, "</th>", names, "</tr>"),
      paste0('<tr><th scope="row">', used$encoding[sorted], "</th>", apply(grid, 1, paste, collapse = ""), "</tr>"),
      "</tbody>"
    )
  })
  c("<style>", encoding_map_css, "</style>", '<table class="encoding-map">', unlist(rows), "</table>")
}

# The cells are narrow so that 29 workspaces fit the text column of the
# website. The --bs- variable is the background of its light or dark theme.
encoding_map_css <- trimws(r"(
.encoding-map { display: block; overflow-x: auto; width: auto; border-collapse: separate; border-spacing: 1px; font-size: 9px; line-height: 1; font-variant-numeric: tabular-nums; }
.encoding-map th, .encoding-map td { border: 0; padding: 0; vertical-align: middle; }
.encoding-map td { min-width: 21px; height: 16px; text-align: center; background-color: rgb(58 58 152 / var(--saved)); }
.encoding-map td:empty { background-color: rgb(128 128 128 / 0.08); }
.encoding-map td.deep { color: #fff; }
.encoding-map th { position: sticky; left: 0; z-index: 1; padding-right: 4px; text-align: right; font-weight: 400; white-space: nowrap; background-color: var(--bs-body-bg, #fff); }
.encoding-map th[scope="col"] { position: static; padding: 4px 0; text-align: left; writing-mode: vertical-rl; transform: rotate(180deg); }
.encoding-map th[scope="rowgroup"] { padding-top: 16px; text-align: left; vertical-align: bottom; font-size: 14px; font-weight: 600; }
)")
