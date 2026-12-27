# Shared by benchmark.Rmd and measure-codecs.R. Times are in milliseconds.
codec_modes <- c("fast", "balanced", "compact")

unavailable_codecs <- function() {
  c(
    if (!.Call(rws:::r_rws_exact_division)) c("RWS_GRID", "RWS_SCALES", "RWS_DECIMAL_PREDICTION", "RWS_GLM"),
    if (!any(.Call(rws:::r_rws_qr_exact))) c("RWS_QR", "RWS_QR_LOOKUPS", "RWS_FIT", "RWS_PRODUCTS", "RWS_PREDICTIONS"),
    if (!.Call(rws:::r_rws_logarithms_exact)) "RWS_LOG"
  )
}

# Each trial starts from the defaults. In particular, setting a switch to
# 1 can force a full search, which is not what we want to time.
save_trial <- function(envir, mode, path, switch) {
  if (!is.na(switch)) {
    do.call(Sys.setenv, stats::setNames(list("0"), switch))
    on.exit(Sys.unsetenv(switch))
  }
  start <- bench::hires_time()
  rws::rws_save(path, envir = envir, compress = mode)
  elapsed <- as.numeric(bench::hires_time() - start) * 1000
  list(bytes = readBin(path, "raw", file.size(path)), save = elapsed)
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

load_trial <- function(path, original, check, bytes, label, failures) {
  loaded <- new.env()
  stage <- "read"
  tryCatch({
    start <- bench::hires_time()
    rws::rws_load(path, envir = loaded)
    elapsed <- as.numeric(bench::hires_time() - start) * 1000
    if (check) {
      stage <- "comparison"
      check_workspace(loaded, original)
    }
    elapsed
  }, error = function(error) {
    # saveRDS records the global environment by name. Keep its bindings.
    saved <- list(label = label, bytes = bytes, x = as.list(original, all.names = TRUE))
    if (stage == "comparison")
      saved$result <- loaded
    stop_round_trip(saved, stage, error, failures)
  })
}

# One default per round, and a second default as a noise control. Reverse
# the order on alternate rounds. Reading an identical file is the very
# same operation, so reuse its timing and round-trip check.
measure_codecs <- function(envir, dir, codecs, runs, workspace, failures, modes = codec_modes) {
  path <- file.path(dir, "codecs.rws")
  unavailable <- unavailable_codecs()
  rows <- list()
  for (mode in modes) {
    switches <- setdiff(codecs$switch[codecs[[mode]]], unavailable)
    # Comparing the objects can change R's reference counts and so the
    # sharing markers. Do this once before collecting any sizes.
    default <- save_trial(envir, mode, path, NA_character_)$bytes
    load_trial(path, envir, TRUE, default, paste(workspace, mode, "defaults warmup"), failures)
    default <- save_trial(envir, mode, path, NA_character_)$bytes
    variants <- c(NA_character_, switches, NA_character_)
    labels <- c("defaults", paste0(switches, "=0"), "control")
    for (run in seq_len(runs)) {
      order <- seq_along(variants)
      if (run %% 2 == 0)
        order <- rev(order)
      save <- load <- sizes <- numeric(length(variants))
      changed <- logical(length(variants))
      for (i in order) {
        trial <- save_trial(envir, mode, path, variants[i])
        save[i] <- trial$save
        sizes[i] <- length(trial$bytes)
        changed[i] <- !identical(trial$bytes, default)
        label <- paste(workspace, mode, labels[i], "run", run)
        if (is.na(variants[i]) && changed[i]) {
          saved <- list(label = label, bytes = trial$bytes, default = default)
          stop(label, " differs from the default save. Saved as ", save_round_trip(saved, failures))
        }
        if (changed[i] || is.na(variants[i]))
          load[i] <- load_trial(path, envir, run == 1, trial$bytes, label, failures)
      }
      same <- !changed & !is.na(variants)
      load[same] <- load[1]
      rows[[length(rows) + 1]] <- data.frame(
        mode = mode,
        switch = c(switches, "control"),
        run = run,
        changed = changed[-1],
        without = sizes[-1],
        saved = sizes[-1] - sizes[1],
        save_off = save[-1],
        save_on = save[1],
        load_off = load[-1],
        load_on = load[1]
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

# Thresholds use percentages (1 means 1%) and milliseconds per MiB.
codec_limits <- data.frame(
  mode = codec_modes,
  ms_per_mib = c(2, 25, 250),
  save_p95 = c(1, 3, 5),
  load_pct = c(1, 5, 25)
)

# Check the coverage before reducing the measurements. A missing result
# must never look like a trial that cost nothing or never won.
codec_results <- function(trials, codecs, workspaces, unavailable = character()) {
  if (anyNA(trials) || any(!is.finite(trials$run) | trials$run < 1) ||
      any(!is.finite(trials$without) | !is.finite(trials$saved)) ||
      any(trials$without <= 0 | trials$without <= trials$saved))
    stop("invalid codec measurements")
  timing <- c("save_off", "save_on", "load_off", "load_on")
  times <- as.matrix(trials[timing])
  if (any(!is.finite(times) | times <= 0))
    stop("invalid codec timings")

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

  # As in compare-builds.R, take the fastest save and load independently.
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
  best <- stats::aggregate(trials[timing], trials[keys], min)
  merge(sizes, best, by = keys)
}

score_codec <- function(x, limits) {
  saved <- sum(x$saved)
  without <- sum(x$without)
  share <- x$saved / x$without
  general <- saved / without >= 0.001
  specialty <- share >= 0.02 & x$saved >= 32 * 1024
  useful <- saved > 0 && (general || any(specialty))
  # The strongest percentage saving need not be the one that cleared
  # the absolute threshold. Show a qualifying example when one exists.
  candidates <- if (any(specialty)) which(specialty) else seq_along(share)
  example <- candidates[which.max(share[candidates])]

  save_ms <- sum(x$save_on - x$save_off)
  load_ms <- sum(x$load_on - x$load_off)
  extra <- save_ms + load_ms
  cost <- if (saved > 0) extra / (saved / 2^20) else NA_real_
  ineffective <- share < 0.01
  overhead <- 100 * (x$save_on - x$save_off) / x$save_off
  p95 <- if (any(ineffective))
    unname(stats::quantile(overhead[ineffective], 0.95)) else NA_real_
  load <- 100 * load_ms / sum(x$load_off)
  failed <- c(
    if (!useful) "size",
    if (saved > 0 && cost > limits$ms_per_mib) "cost",
    if (any(ineffective) && p95 > limits$save_p95) "save",
    if (load > limits$load_pct) "load"
  )
  control <- x$switch[1] == "control"
  data.frame(
    mode = x$mode[1],
    switch = x$switch[1],
    workspaces = nrow(x),
    smaller = sum(x$saved > 0),
    larger = sum(x$saved < 0),
    saved_bytes = saved,
    saved_pct = 100 * saved / without,
    general = general,
    specialist = any(specialty),
    example = if (share[example] > 0) x$workspace[example] else NA_character_,
    example_pct = max(0, share[example]) * 100,
    example_bytes = max(0, x$saved[example]),
    extra_save_ms = save_ms,
    extra_load_ms = load_ms,
    ineffective = sum(ineffective),
    ms_per_mib = cost,
    save_p95 = p95,
    load_pct = load,
    result = if (control) "control" else if (length(failed)) "fail" else "pass",
    failed = if (control) "" else paste(failed, collapse = ", ")
  )
}

codec_scorecard <- function(results, limits = codec_limits) {
  groups <- split(results, list(results$mode, results$switch), drop = TRUE)
  scores <- lapply(groups, function(x) {
    limit <- limits[limits$mode == x$mode[1], ]
    score_codec(x, limit)
  })
  scores <- do.call(rbind, scores)
  outcome <- match(scores$result, c("control", "pass", "fail"))
  scores <- scores[order(match(scores$mode, limits$mode), outcome, -scores$saved_pct), ]
  rownames(scores) <- NULL
  scores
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
  # The experimental writer isn't one of the scored modes, and nothing
  # holds what it tries to a cost.
  read <- setdiff(read, c("RWS_BYTE_MODEL", "RWS_CODED_ROWS", "RWS_TABLES", "RWS_UNCOMPILED"))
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
  pct <- function(x) {
    x[abs(x) < 0.005] <- 0
    ifelse(is.na(x), "—", sprintf("%.2f%%", x))
  }
  cost <- scores$ms_per_mib
  shown <- ifelse(abs(cost) < 100, sprintf("%.2f", cost), format(round(cost), big.mark = ",", trim = TRUE))
  labels <- codecs$encoding[match(scores$switch, codecs$switch)]
  bytes <- format(scores$example_bytes, big.mark = ",", scientific = FALSE, trim = TRUE)
  example <- paste0(scores$example, " ", pct(scores$example_pct), " (", bytes, " B)")
  data.frame(
    Encoding = ifelse(scores$result == "control", "Defaults vs. defaults", labels),
    Saved = ifelse(scores$saved_pct == 0, "0%", sprintf("%.3g%%", scores$saved_pct)),
    Example = ifelse(is.na(scores$example), "—", example),
    `ms/MiB` = ifelse(is.na(cost), "—", shown),
    `Save p95` = pct(scores$save_p95),
    Load = pct(scores$load_pct),
    Result = ifelse(scores$result == "fail", paste("Fail", scores$failed), scores$result),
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
