# From the repository root. Exercises scoring without a build or downloads.
source("tools/codec-scorecard.R")
codecs <- read_codecs("tools", "inst/codecs.csv")
local({
  path <- tempfile(fileext = ".csv")
  on.exit(unlink(path))
  stopifnot(inherits(try(read_codecs("tools", path), silent = TRUE), "try-error"))
  previous <- codecs
  previous$balanced[previous$switch == "RWS_PALETTE"] <- TRUE
  write.csv(previous, path, row.names = FALSE)
  stopifnot(inherits(try(read_codecs("tools", path), silent = TRUE), "try-error"))
})

# The defaults in the encodings article, including dependencies of other
# switches. In particular, a balanced opt-in is not a zero-saving trial.
stopifnot(
  setequal(
    codecs$switch[codecs$fast],
    c("RWS_STRING_DELTAS", "RWS_DEDUP_PAYLOADS", "RWS_TRANSPOSE", "RWS_MATRIX_SELECTIONS")
  ),
  all(codecs$balanced[codecs$fast]),
  !codecs$balanced[codecs$switch == "RWS_PALETTE"],
  all(codecs$compact)
)

# Five rounds of one workspace. The trial takes 100 ms to save and to load
# and the defaults 'save' and 'load', which can differ between the rounds.
row <- function(name, size, saved, save = 100, load = 100, rounds = 5, scale = 1) {
  data.frame(
    mode = "balanced", switch = "RWS_DELTA", workspace = name, run = seq_len(rounds),
    changed = saved != 0, without = size, saved = saved,
    save_off = 100 * scale, save_on = save * scale, load_off = 100, load_on = load,
    save_off_work = 1e8, save_on_work = 1e6 * save, load_off_work = 1e8, load_on_work = 1e6 * load,
    counter = "cycles"
  )
}
score <- function(..., limits = codec_limits[2, ]) score_codec(compare_pairs(rbind(...)), limits)
near <- function(x, y) isTRUE(all.equal(x, y, check.attributes = FALSE))

# Two of the sorted rounds bound the median. Fewer than five cannot.
stopifnot(
  identical(estimate(c(5, 1, 4, 2, 3)), c(middle = 3, low = 1, high = 5)),
  identical(estimate(9:1), c(middle = 5L, low = 2L, high = 8L)),
  identical(estimate(1:25), c(middle = 13L, low = 8L, high = 18L)),
  identical(estimate(1:4), c(middle = 2.5, low = -Inf, high = Inf))
)

# What a codec has to save to earn a place in the format. This is apart
# from the result, which net savings that cost nothing can pass.
big <- row("big", 1e8, 0)
small <- row("small", 32768 * 50, 32768)
tiny <- row("tiny", 1000, 500)
special <- score(big, small, tiny)
stopifnot(
  !score(row("a", 1e6, 1000))$little,
  score(row("a", 1e6, 999))$little,
  score(row("a", 1e6, 999))$result == "pass",
  !special$little, special$result == "pass",
  special$example == "small", special$example_pct == 2,
  score(big, row("a", 32767 * 50, 32767), tiny)$little,
  score(big, row("a", 32768 * 50 + 1, 32768))$little
)
for (loss in c(32768, 32769)) {
  zero <- score(small, row("b", 1e8, -loss))
  stopifnot(zero$result == "fail", zero$reasons == "size", zero$little, is.na(zero$ms_per_mib))
}

# Charge all work, including the extra time and bytes of a loss. Size
# and load are ratios of sums, not averages of the workspace ratios.
a <- row("a", 2^23, 2^21, 117, 108)
b <- row("b", 2^24, -2^20, 102, 99)
b[c("load_off", "load_on")] <- 2 * b[c("load_off", "load_on")]
total <- score(a, b)
stopifnot(
  near(total$saved_pct, 100 / 24), near(total$load_pct, 2),
  near(total$ms_per_mib, 25), near(total$extra_ms, 25), near(total$timed_ms, 25),
  score(a, transform(b, save_on_work = 1.019e8))$result == "pass",
  score(a, transform(b, save_on_work = 1.021e8))$reasons == "cost",
  score(transform(a, save_on_work = 8e7, load_on_work = 1.06e8))$reasons == "load",
  score(transform(a, save_on = 80, save_on_work = 8e7))$result == "fail",
  near(score(row("a", 2^23, 2^21, 80, 100))$ms_per_mib, -10)
)

# Counts of work decide. A timer that a busy machine throws off does not.
wavering <- transform(a, save_off = c(90, 300, 100, 80, 500), load_off = 400)
stopifnot(
  near(score(wavering)$ms_per_mib, score(a)$ms_per_mib),
  score(wavering)$timed_ms != score(a)$timed_ms
)

# Every limit can be missed on its own. One is missed only at both bounds,
# and a limit between them leaves the result open.
for (i in seq_len(nrow(codec_limits))) {
  limit <- codec_limits[i, ]
  at <- function(save, load) {
    x <- row("q", 1e9, 2^20, save, load)
    x$mode <- limit$mode
    # only the counts of work waver
    x$save_on <- stats::median(x$save_on)
    x$load_on <- stats::median(x$load_on)
    score(x, limits = limit)
  }
  cost <- 100 + limit$ms_per_mib
  spread <- c(-0.2, -0.1, 0, 0.1, 0.2)
  stopifnot(
    at(cost - 0.5 + spread, 100)$result == "pass",
    at(cost + spread, 100)$result == "unclear",
    at(cost + spread, 100)$reasons == "cost",
    at(cost + 0.5 + spread, 100)$result == "fail",
    at(50, 100 + limit$load_pct - 0.5 + spread)$result == "pass",
    at(50, 100 + limit$load_pct + spread)$reasons == "load",
    at(50, 100 + limit$load_pct + spread)$result == "unclear",
    at(50, 100 + limit$load_pct + 0.5 + spread)$result == "fail"
  )
}

# A trial with limits of its own is held to those instead, in that mode
# only. Its overhead is judged like that of any other.
for (i in seq_len(nrow(codec_exceptions))) {
  own <- codec_exceptions[i, ]
  limit <- codec_limits[codec_limits$mode == own$mode, ]
  result <- function(save, load, switch = own$switch) {
    x <- row("q", 1e9, 2^20, save, load)
    x[c("mode", "switch")] <- list(own$mode, switch)
    codec_scorecard(compare_pairs(x))
  }
  cost <- 100 + own$ms_per_mib
  stopifnot(
    codecs[codecs$switch == own$switch, own$mode],
    own$ms_per_mib > limit$ms_per_mib, own$load_pct > limit$load_pct,
    result(cost - 1, 100)$result == "pass", result(cost - 1, 100, "RWS_DELTA")$reasons == "cost",
    result(cost + 1, 100)$result == "fail", result(cost + 1, 100)$reasons == "cost",
    result(50, 99 + own$load_pct)$result == "pass", result(50, 99 + own$load_pct, "RWS_DELTA")$reasons == "load",
    result(50, 101 + own$load_pct)$result == "fail", result(50, 101 + own$load_pct)$reasons == "load",
    result(cost - 1, 100)$overhead == "slow",
    codec_table(result(cost - 1, 100), codecs)$Result == "pass (own limits)",
    codec_table(result(cost + 1, 100), codecs)$Result == "fail cost (own limits)",
    codec_table(result(50, 100, "RWS_DELTA"), codecs)$Result == "pass"
  )
}
stopifnot(!anyDuplicated(codec_exceptions[c("mode", "switch")]))
for (mode in codec_modes) {
  for (switch in codecs$switch[!is_exception(mode, codecs$switch)])
    stopifnot(identical(limits_for(mode, switch), codec_limits[codec_limits$mode == mode, ]))
}

few <- score(row("a", 1e6, 1000, rounds = 4))
stopifnot(
  few$result == "unclear", few$reasons == "cost, load", few$overhead == "unclear",
  score(row("a", 1e6, -1000, rounds = 1))$result == "fail"
)

# Overhead counts where less than 1% is saved, including on files that are
# the same or larger. It has to be over both limits in every round, and
# does not change the result.
x <- row("x", 10000, 99, 105)
y <- row("y", 1e9, 0, 110)
z <- row("z", 1e9, 2^24, 150)
slow <- score(x, y, z)
stopifnot(
  slow$result == "pass", slow$overhead == "slow", slow$slow == 2, slow$idle == 2,
  slow$worst == "y", near(slow$worst_pct, 10), near(slow$worst_ms, 10),
  score(z)$overhead == "none", score(z)$idle == 0, is.na(score(z)$worst),
  # 5% of 10 ms is not worth a look, and neither is 2% of a second
  score(row("x", 10000, 0, 105, scale = 0.1), z)$overhead == "ok",
  score(row("x", 10000, 0, 102, scale = 10), z)$overhead == "ok",
  score(row("x", 10000, -5000, 105), z)$overhead == "slow",
  score(row("x", 10000, 0, c(105, 105, 105, 105, 102)), z)$overhead == "unclear",
  score(row("x", 10000, 0, c(105, 105, 102, 102, 102)), z)$overhead == "ok"
)

# Under noise a wrong answer should be rare. Work wavers by 2% here and
# times by up to half. A codec at half its price or at twice, over ten
# workspaces, may come out unclear, but not the wrong way round.
local({
  set.seed(1)
  draw <- function(price) {
    rows <- lapply(1:10, function(i) {
      x <- row(paste0("w", i), 1e8, if (i == 1) 2^21 else 0, save = if (i == 1) 100 + 2 * price else 100)
      noise <- function() 1 + stats::rnorm(5, sd = 0.02)
      transform(
        x,
        save_on_work = save_on_work * noise(), save_off_work = save_off_work * noise(),
        save_on = save_on * stats::runif(5, 1, 1.5), save_off = save_off * stats::runif(5, 1, 1.5)
      )
    })
    do.call(score, rows)
  }
  half <- do.call(rbind, lapply(1:40, function(i) draw(12.5)))
  twice <- do.call(rbind, lapply(1:40, function(i) draw(50)))
  stopifnot(
    sum(half$result == "fail") <= 2, sum(twice$result == "pass") <= 2,
    sum(twice$result == "fail") > 20, sum(half$overhead == "slow") <= 2
  )
})

# Check run coverage and stability before comparing the two sides.
catalogue <- codecs[codecs$switch == "RWS_TRANSPOSE", ]
trials <- expand.grid(
  mode = codec_modes,
  switch = c("control", "RWS_TRANSPOSE"),
  workspace = "q",
  run = 1:5,
  stringsAsFactors = FALSE
)
trials$changed <- trials$switch != "control"
trials$without <- ifelse(trials$changed, 2^21, 2^20)
trials$saved <- trials$without - 2^20
trials$load_off <- trials$load_on <- 1 + trials$run
trials$save_off <- trials$save_on <- 10 - trials$run
trials$save_off_work <- trials$save_on_work <- 1e6 * trials$save_on
trials$load_off_work <- trials$load_on_work <- 1e6 * trials$load_on
trials$counter <- "cycles"
check <- function(x) check_trials(x, catalogue, "q")
results <- codec_results(check(trials))
scores <- codec_scorecard(check(trials))
stopifnot(
  nrow(results) == 6, all(results$save_ms == 5), all(results$load_ms == 2),
  all(results$save_pct == 0), all(results$load_pct == 0),
  nrow(scores) == 6, sum(scores$result == "pass") == 3, sum(scores$result == "control") == 3,
  identical(scores$mode, rep(codec_modes, each = 2)), !length(little_codecs(scores))
)
fails <- function(x, message) {
  error <- tryCatch({ check(x); "" }, error = conditionMessage)
  grepl(message, error, fixed = TRUE)
}
stopifnot(
  fails(trials[-1, ], "missing, duplicate"), fails(rbind(trials[-1, ], trials[2, ]), "missing, duplicate"),
  fails(transform(trials, save_off = 0), "timings"), fails(transform(trials, load_on = NA), "invalid"),
  fails(transform(trials, save_on_work = 0), "timings"),
  fails(transform(trials, saved = saved + run), "inconsistent"),
  fails(transform(trials, saved = 0), "inconsistent"),
  fails(transform(trials, counter = ifelse(run == 1, "cpu time", counter)), "different kinds of work"),
  fails(transform(trials, machine = paste("machine", run)), "different machines"),
  # as measured before there were any
  fails(trials[setdiff(names(trials), c("save_on_work", "counter"))], "Measure again")
)

# What is said of the control, and the table. A codec that saves little in
# one mode only keeps its place.
local({
  control <- score(transform(row("q", 1e6, 0, c(99, 100, 100, 101, 102)), save_on = 100, switch = "control"))
  busy <- score(transform(row("q", 1e6, 0, 110), switch = "control"))
  short <- score(transform(row("q", 1e6, 0, rounds = 1), switch = "control"))
  stopifnot(
    control$result == "control", control$reasons == "",
    grepl("by -1.0 to 2.0 ms", control_note(control), fixed = TRUE),
    grepl("less than 81 KiB", control_note(control), fixed = TRUE),
    !grepl("quieter", control_note(control)), grepl("quieter", control_note(busy)),
    grepl("Fewer than five rounds", control_note(short))
  )

  both <- rbind(slow, few, score(row("z", 1e9, 2^24, 200)), control)
  table <- codec_table(both, codecs)
  stopifnot(
    identical(table$Encoding, c(rep("Integer differences", 3), "Defaults vs. defaults")),
    identical(table$Result, c("pass", "unclear cost, load", "pass", "control")),
    identical(table$Overhead, c("2 slow: y +10.00% (10.0 ms)", "unclear: a +0.00% (0.0 ms)", "—", "ok")),
    identical(table$`ms/MiB`[c(3, 4)], c("6.25 (6.25 to 6.25)", "—")),
    identical(table$Load, c("0.00% (0.00% to 0.00%)", "0.00%")[c(1, 2, 1, 1)])
  )

  modes <- rbind(few, transform(few, mode = "compact"), transform(control, little = TRUE))
  stopifnot(
    !few$little || identical(little_codecs(modes), "RWS_DELTA"),
    !length(little_codecs(transform(modes, little = mode == "compact")))
  )
})

# The counter only ever goes up, and by more for more work.
local({
  work <- work_counter("tools")
  spend <- function(n) {
    before <- work()
    for (i in seq_len(n)) sqrt(i)
    work() - before
  }
  spend(1e4)
  short <- min(replicate(5, spend(1e5)))
  long <- min(replicate(5, spend(3e6)))
  stopifnot(attr(work, "kind") %in% c("instructions", "cycles", "cpu time"), short > 0, long > 3 * short)
  message("work counted in ", attr(work, "kind"))
})

# A failed replacement must leave every mode from the previous run intact.
local({
  sys.source("tools/codec-scorecard.R", envir = environment())
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  path <- file.path(dir, "q.csv")
  write_measurements(path, trials)
  original <- readLines(path)
  updated <- transform(trials[trials$mode == "compact", ], save_on = 42)
  file.rename <- function(from, to) FALSE
  error <- tryCatch(write_measurements(path, updated), error = conditionMessage)
  stopifnot(
    grepl("could not save measurements", error, fixed = TRUE),
    identical(readLines(path), original), identical(list.files(dir), "q.csv")
  )
  rm(file.rename)
  write_measurements(path, updated)
  saved <- read.csv(path, stringsAsFactors = FALSE)
  expected <- rbind(trials[trials$mode != "compact", ], updated)
  stopifnot(isTRUE(all.equal(saved, expected, check.attributes = FALSE)))
})

# A formula points back to the workspace it was loaded into. The parent
# can differ, so comparing the two formulas directly would fail.
local({
  workspace <- function(parent) {
    x <- new.env(parent = parent)
    x$value <- 1
    x$formula <- as.formula("~ value", env = x)
    x
  }
  original <- workspace(emptyenv())
  loaded <- workspace(globalenv())
  check_workspace(loaded, original)
  loaded$value <- 2
  error <- tryCatch(check_workspace(loaded, original), error = conditionMessage)
  stopifnot(identical(error, "'value' differs after loading"))
  rm("value", envir = loaded)
  error <- tryCatch(check_workspace(loaded, original), error = conditionMessage)
  stopifnot(identical(error, "different bindings after loading"))
})

# Compare the modes with the encodings article. Some switches cover more
# than one row, for example the two kinds of row dictionary.
article <- readLines("vignettes/encodings.Rmd")
rows <- strsplit(grep("^\\|.*`RWS_", article, value = TRUE), "|", fixed = TRUE)
for (i in seq_len(nrow(codecs))) {
  entries <- Filter(function(x) trimws(x[6]) == paste0("`", codecs$switch[i], "`"), rows)
  stopifnot(length(entries) > 0)
  for (j in seq_along(codec_modes)) {
    tried <- vapply(entries, function(x) trimws(x[2 + j]) %in% c("yes", "sampled"), TRUE)
    stopifnot(identical(codecs[[codec_modes[j]]][i], any(tried)))
  }
}

# Number each write so its timings identify which default was paired with
# each switch, even when the order reverses in the second round.
local({
  sys.source("tools/codec-scorecard.R", envir = environment())
  sys.source("tools/round-trip.R", envir = environment())
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  trials <- data.frame(
    switch = c("changed", "unchanged", "opt_in", "unavailable"),
    fast = c(TRUE, FALSE, FALSE, TRUE),
    balanced = c(FALSE, TRUE, FALSE, TRUE),
    compact = c(TRUE, TRUE, FALSE, TRUE)
  )
  writes <- character()
  written <- character()
  reads <- character()
  checks <- logical()
  inconsistent <- FALSE
  work <- structure(function() 0, kind = "cycles")
  unavailable_codecs <- function() "unavailable"
  save_trial <- function(envir, mode, path, switch, work) {
    writes <<- c(writes, switch)
    written <<- c(written, basename(path))
    i <- length(writes)
    bytes <- if (identical(switch, "changed")) raw(3) else raw(1)
    if (inconsistent && i == 9L)
      bytes <- as.raw(1)
    list(bytes = bytes, ms = i, work = 1000 * i)
  }
  load_trial <- function(path, original, check, bytes, label, failures, work) {
    reads <<- c(reads, label)
    checks <<- c(checks, check)
    # what was read is what the pair wrote last to that path
    i <- 10 * max(which(written == basename(path))) + length(bytes) / 10
    list(ms = i, work = 1000 * i)
  }

  measure <- function(modes = "compact") {
    measure_codecs(globalenv(), dir, trials, 2, "sample", dir, work, modes)
  }
  x <- measure()
  stopifnot(
    # two to warm up, then the default first in one round and last in the next
    identical(writes, c(NA, NA, NA, NA, NA, "changed", NA, "unchanged", "unchanged", NA, "changed", NA, NA, NA)),
    identical(written, c(
      rep("default.rws", 2), rep(c("default.rws", "trial.rws"), 3), rep(c("trial.rws", "default.rws"), 3)
    )),
    identical(reads, c(
      "sample compact defaults warmup",
      "sample compact control run 1", "sample compact control run 1",
      "sample compact changed run 1", "sample compact changed=0 run 1",
      "sample compact changed=0 run 2", "sample compact changed run 2",
      "sample compact control run 2", "sample compact control run 2"
    )),
    identical(checks, c(TRUE, FALSE, TRUE, FALSE, TRUE, FALSE, FALSE, FALSE, FALSE)),
    identical(x$switch, rep(c("changed", "unchanged", "control"), 2)),
    identical(x$changed, rep(c(TRUE, FALSE, FALSE), 2)),
    identical(x$saved, rep(c(2L, 0L, 0L), 2)),
    identical(x$save_on, c(5L, 7L, 3L, 12L, 10L, 14L)),
    identical(x$save_off, c(6L, 8L, 4L, 11L, 9L, 13L)),
    identical(x$save_on_work, 1000 * x$save_on),
    identical(x$save_off_work, 1000 * x$save_off),
    # an unchanged file takes the control's load on both sides
    all.equal(x$load_on, c(50.1, 30.1, 30.1, 120.1, 140.1, 140.1)),
    all.equal(x$load_off, c(60.3, 30.1, 40.1, 110.3, 140.1, 130.1)),
    all.equal(x$load_off_work, 1000 * x$load_off),
    all(x$counter == "cycles")
  )

  # Only available defaults belong in the measurements. A switch that
  # was tried and saved nothing still needs a row.
  other <- measure(c("fast", "balanced"))
  observed <- cbind(workspace = "sample", rbind(x, other))
  reduce <- function(rows) codec_results(check_trials(rows, trials, "sample", unavailable_codecs()))
  stopifnot(
    identical(other$switch, c(rep(c("changed", "control"), 2), rep(c("unchanged", "control"), 2))),
    nrow(reduce(observed)) == 7
  )
  for (excluded in c("opt_in", "unavailable")) {
    extra <- transform(observed[1, ], switch = excluded)
    error <- tryCatch(reduce(rbind(observed, extra)), error = conditionMessage)
    stopifnot(identical(error, "missing, duplicate or unexpected codec measurements"))
  }

  # A default can differ without changing the byte count. The ninth write
  # is a trial, which may, and with one switch fewer it is a default.
  writes <- written <- character()
  inconsistent <- TRUE
  message <- tryCatch(measure("fast"), error = conditionMessage)
  evidence <- readRDS(list.files(dir, full.names = TRUE))
  stopifnot(
    grepl("sample fast defaults off for control run 2", message, fixed = TRUE),
    identical(evidence$bytes, as.raw(1)), identical(evidence$default, raw(1))
  )
})

# The size check saves each switch once, after the same warm-up, and loads
# nothing but the default.
local({
  sys.source("tools/codec-scorecard.R", envir = environment())
  writes <- reads <- character()
  unavailable_codecs <- function() "unavailable"
  save_trial <- function(envir, mode, path, switch, work) {
    writes <<- c(writes, switch)
    list(bytes = if (identical(switch, "smaller")) raw(1) else if (identical(switch, "same")) raw(2) else as.raw(2:1))
  }
  load_trial <- function(path, original, check, bytes, label, failures, work) reads <<- c(reads, label)
  trials <- data.frame(switch = c("smaller", "same", "nothing", "unavailable", "off"), fast = FALSE, balanced = FALSE)
  trials$compact <- trials$switch != "off"
  x <- size_codecs(globalenv(), tempdir(), trials, "sample", tempdir())
  stopifnot(
    identical(writes, c(NA, NA, NA, NA, NA, NA, "smaller", "same", "nothing")),
    identical(reads, paste("sample", codec_modes, "defaults warmup")),
    identical(x$switch, c("smaller", "same", "nothing")), all(x$mode == "compact"),
    # the same number of bytes is not the same file
    identical(x$changed, c(TRUE, TRUE, FALSE)), identical(x$without, c(1L, 2L, 2L)), identical(x$saved, c(-1L, 0L, 0L))
  )
})

# Reusing results. Each switch here differs from "held" in one respect.
source("tools/codec-reuse.R")
local({
  dir <- tempfile()
  dir.create(file.path(dir, "sizes"), recursive = TRUE)
  on.exit(unlink(dir, recursive = TRUE))
  workspaces <- c("one", "two")
  # saves 1% of both workspaces together, and all of that on the first
  files <- function(switch, saved = 2e4) {
    data.frame(mode = "balanced", switch = switch, workspace = workspaces, changed = c(TRUE, FALSE), without = 1e6, saved = c(saved, 0))
  }
  measured <- function(switch, saved = 2e4, ms = 0.1, load = 100) {
    x <- merge(files(switch, saved), data.frame(run = 1:5))
    x[c("save_off", "load_off", "load_on")] <- 100
    x$save_on <- 100 + ms * (x$workspace == "one")
    x$load_on <- load
    work <- 1e6 * x[c("save_off", "save_on", "load_off", "load_on")]
    # keep the fastest default at 100 ms, so that the work decides
    x$save_on <- x$load_on <- 100
    cbind(x, stats::setNames(work, paste0(names(work), "_work")), counter = "cycles", timed = "abc on 2026-12-30", machine = "this")
  }
  # 25 ms/MiB is 0.48 ms for the 20,000 bytes
  trials <- rbind(
    measured("held"), measured("asked"), measured("moved"), measured("shrunk"),
    measured("near", ms = 0.3), measured("slow_load", ms = -9, load = 103), measured("failed", ms = 9),
    measured("little", 1900, ms = 0)
  )
  trials <- rbind(trials, transform(measured("held", 0, ms = 0), switch = "control", changed = FALSE))
  previous <- add_source(codec_scorecard(compare_pairs(trials)), trials)
  stopifnot(
    all(previous$result[previous$switch %in% c("held", "near", "slow_load", "little")] == "pass"),
    previous$result[previous$switch == "failed"] == "fail"
  )

  sizes <- rbind(
    files("held", 2.1e4), files("asked"), files("moved", 2.3e4), files("shrunk", 1.7e4), files("near"),
    files("slow_load"), files("failed"), files("little", 1900), files("added")
  )
  reasons <- function(...) {
    plan <- plan_codecs(..., again = "asked")
    stats::setNames(plan$reason, plan$switch)
  }
  expected <- c(
    added = "new", asked = "asked for", failed = "was fail", held = "", little = "saves little",
    moved = "saved 1%, now 1.15%", near = "close to a limit", shrunk = "saved 1%, now 0.85%", slow_load = "close to a limit"
  )
  stopifnot(
    identical(reasons(previous, sizes, "this"), expected),
    reasons(previous, sizes, "that")[["held"]] == "timed on another machine",
    # two that nobody can name may well differ
    reasons(transform(previous, machine = "unknown processor, x"), sizes, "unknown processor, x")[["held"]] ==
      "timed on another machine",
    reasons(previous, transform(sizes, mode = "compact"), "this")[["held"]] == "new",
    reasons(previous, rbind(sizes, transform(sizes, workspace = "three")), "this")[["held"]] == "other workspaces",
    reasons(transform(previous, result = "unclear"), sizes, "this")[["held"]] == "was unclear"
  )

  # A trial with limits of its own is close to those, not to the mode's.
  dear <- transform(previous[previous$switch == "held", ], mode = "compact", ms_per_mib = 200)
  dear <- rbind(transform(dear, switch = "RWS_CONTEXTS"), transform(dear, switch = "RWS_DELTA"))
  dear_sizes <- transform(rbind(files("RWS_CONTEXTS"), files("RWS_DELTA")), mode = "compact")
  stopifnot(identical(reasons(dear, dear_sizes, "this"), c(RWS_CONTEXTS = "", RWS_DELTA = "close to a limit")))

  # The scores that hold survive a trip through the folder, with the sizes
  # of now and everything else as it was.
  plan <- plan_codecs(previous, sizes, "this", "asked")
  write_reused(dir, previous, plan)
  reused <- read_reused(dir)
  stopifnot(identical(reused$switch, "held"), identical(reused$reasons, ""), is.null(read_reused(tempfile())))
  again <- reuse_scores(reused, sizes)
  before <- previous[previous$switch == "held", ]
  now <- c("saved_bytes", "saved_pct", "example_pct", "example_bytes")
  as_before <- setdiff(names(before), c(now, "reused"))
  stopifnot(
    near(again[now], data.frame(2.1e4, 1.05, 2.1, 2.1e4)), again$reused,
    isTRUE(all.equal(again[as_before], before[as_before], check.attributes = FALSE)),
    identical(names(again), names(previous)),
    identical(codec_table(again, codecs)$Result, "pass, from abc on 2026-12-30"),
    identical(codec_table(before, codecs)$Result, "pass")
  )

  # Two steps of 7% or so are too much together, however often it was reused.
  stopifnot(
    reasons(again, files("held", 2.14e4), "this") == "",
    reasons(reuse_scores(again, files("held", 2.14e4)), files("held", 2.3e4), "this") == "saved 1%, now 1.15%"
  )

  # The catalogue without it is what gets timed, even if nothing is left.
  offered <- data.frame(switch = c("held", "near"), fast = FALSE, balanced = TRUE, compact = c(TRUE, FALSE))
  left <- without_reused(offered, reused)
  stopifnot(
    identical(left$balanced, c(FALSE, TRUE)), identical(left$compact, offered$compact),
    identical(without_reused(offered, NULL), offered),
    !any(without_reused(offered, rbind(reused, transform(reused, switch = "near")))$balanced)
  )

  # Every size once, and of the file that was timed.
  offered$compact <- FALSE
  both <- rbind(files("held"), files("near"))
  check <- function(sizes, ...) {
    tryCatch({ check_sizes(sizes, offered, workspaces, ...); "" }, error = conditionMessage)
  }
  other <- both
  other$without[3] <- other$without[3] + 101
  stopifnot(
    check(both) == "", check(both, trials = trials[trials$switch %in% c("near", "control"), ]) == "",
    grepl("unexpected sizes", check(both[-1, ])), grepl("unexpected sizes", check(both[c(1, 1:4), ])),
    grepl("unexpected sizes", check(rbind(both, files("off")))),
    check(both, "near") == "missing, duplicate or unexpected sizes",
    grepl("another file than was timed: balanced near one", check(other, trials = trials[trials$switch == "near", ])),
    # a workspace built again can differ by an id or a time
    check(transform(both, without = without + 100), trials = trials[trials$switch == "near", ]) == ""
  )
  for (name in workspaces)
    write_measurements(file.path(dir, "sizes", paste0(name, ".csv")), both[both$workspace == name, ])
  stopifnot(
    check(read_sizes(dir, workspaces)) == "",
    grepl("no size check of three", tryCatch(read_sizes(dir, c(workspaces, "three")), error = conditionMessage))
  )

  # An earlier run has to be scored, and by scripts that know where.
  fails <- function(message) grepl(message, tryCatch({ read_scorecard(dir); "" }, error = conditionMessage), fixed = TRUE)
  stopifnot(fails("no scorecard.csv"))
  write.csv(previous[setdiff(names(previous), "timed")], file.path(dir, "scorecard.csv"), row.names = FALSE)
  stopifnot(fails("Score that run again"))
  write.csv(previous, file.path(dir, "scorecard.csv"), row.names = FALSE)
  stopifnot(isTRUE(all.equal(read_scorecard(dir), previous, check.attributes = FALSE)))

  run <- describe_run("tools")
  arm <- c("processor\t: 0", "CPU implementer\t: 0x41", "CPU variant\t: 0x3", "CPU part\t: 0xd40", "CPU revision\t: 1")
  stopifnot(
    nrow(run) == 1, grepl(" on [0-9]{4}-", run$timed), nchar(run$machine) > 10,
    # the platform of R on ARM has an "unknown" of its own
    !grepl("^(NA|unknown processor),", run$machine),
    linux_processor(c("processor\t: 0", "model name\t: Some CPU @ 3 GHz", "model name\t: Some CPU @ 3 GHz")) == "Some CPU @ 3 GHz",
    linux_processor(c(arm, arm)) == "0x41 0x3 0xd40", linux_processor("processor\t: 0") == "unknown processor"
  )
  message("measured by ", run$timed, " with ", run$machine)
})

# The map has every switch of a mode, the largest mean saving first, and keeps
# the order of the workspaces whatever the order of the measurements. A file
# that changed without saving anything is not the same as an unchanged one.
local({
  results <- data.frame(
    workspace = rep(c("one", "two"), 4),
    mode = rep(c("fast", "compact"), c(2, 6)),
    switch = rep(c("RWS_TRANSPOSE", "RWS_DELTA", "RWS_ALIGN", "RWS_TRANSPOSE"), each = 2),
    without = 10000,
    saved = c(0, 0, 0, 4000, 8000, -2, 5000, 0),
    changed = c(FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, FALSE)
  )
  map <- encoding_map(results, codecs, c("one", "two"))
  rows <- grep('scope="row"', map, value = TRUE, fixed = TRUE)
  cells <- regmatches(rows, gregexpr("(?<=>)[^<>]*(?=</t[hd]>)", rows, perl = TRUE))
  stopifnot(
    identical(cells, list(
      c("Transposed matrices", "", ""),
      c("Byte alignment", "80.0", "0.0"),
      c("Transposed matrices", "50.0", ""),
      c("Integer differences", "", "40.0")
    )),
    identical(grepl("deep", rows), c(FALSE, TRUE, TRUE, FALSE)),
    identical(map, encoding_map(results[8:1, ], codecs, c("one", "two"))),
    inherits(try(encoding_map(results[-1, ], codecs, c("one", "two")), silent = TRUE), "try-error")
  )
})
