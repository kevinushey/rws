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

row <- function(name, size, saved, save = 100, load = 100) {
  data.frame(
    workspace = name, mode = "balanced", switch = "RWS_DELTA",
    without = size, saved = saved, save_off = 100, save_on = save,
    load_off = 100, load_on = load
  )
}
score <- function(...) score_codec(rbind(...), codec_limits[2, ])

# Positive net savings are mandatory, including on the specialist route.
big <- row("big", 1e8, 0)
small <- row("small", 32768 * 50, 32768)
tiny <- row("tiny", 1000, 500)
special <- score(big, small, tiny)
stopifnot(
  score(row("a", 1e6, 1000))$general,
  score(row("a", 1e6, 999))$failed == "size",
  special$specialist, !special$general, special$result == "pass",
  special$example == "small", special$example_pct == 2,
  !score(big, row("a", 32767 * 50, 32767), tiny)$specialist,
  !score(big, row("a", 32768 * 50 + 1, 32768))$specialist
)
for (loss in c(32768, 32769)) {
  zero <- score(small, row("b", 1e8, -loss))
  stopifnot(zero$result == "fail", zero$failed == "size", is.na(zero$ms_per_mib))
}

# Charge all work, including the extra time and bytes of a loss. Size
# and load are ratios of sums, not averages of the workspace ratios.
a <- row("a", 2^23, 2^21, 117, 108)
b <- row("b", 2^24, -2^20, 102, 98)
b$load_off <- 200
b$load_on <- 198
total <- score(a, b)
stopifnot(
  total$saved_pct == 100 / 24, total$load_pct == 2,
  total$ms_per_mib == 25, total$result == "pass",
  total$ineffective == 1, total$save_p95 == 2,
  score(a, transform(b, load_on = 199))$failed == "cost",
  is.na(score(a)$save_p95),
  score(transform(a, save_on = 80, load_on = 106))$failed == "load",
  score(transform(a, save_on = 80))$ms_per_mib == -6
)

# Exactly one percent is effective. Use the 95th percentile, not the
# maximum or just the workspaces with byte-identical output.
x <- row("x", 10000, 99, 102)
y <- row("y", 10000, 0, 104)
z <- row("z", 10000, 100, 300)
stopifnot(
  score(x, y, z)$ineffective == 2,
  score(x, y, z)$save_p95 == 3.9,
  score(x, y, z)$failed == "cost, save",
  score(row("q", 1e9, 2^20, 103, 105))$result == "pass"
)

# Equality at every limit passes, even if some rows have no ineffective
# trials. All three limits are independent.
for (i in seq_len(nrow(codec_limits))) {
  limit <- codec_limits[i, ]
  input <- row("q", 1e9, 2^20, 100 + limit$save_p95, 100 + limit$load_pct)
  input$mode <- limit$mode
  stopifnot(score_codec(input, limit)$result == "pass")
  input$save_on <- input$save_on + 1
  stopifnot(grepl("save", score_codec(input, limit)$failed))
}

# Check run coverage and stability before choosing each fastest time.
catalogue <- codecs[codecs$switch == "RWS_TRANSPOSE", ]
trials <- expand.grid(
  mode = codec_modes,
  switch = c("control", "RWS_TRANSPOSE"),
  workspace = "q",
  run = 1:2,
  stringsAsFactors = FALSE
)
trials$changed <- trials$switch != "control"
trials$without <- ifelse(trials$changed, 11000, 10000)
trials$saved <- trials$without - 10000
trials$load_off <- trials$load_on <- 1 + trials$run
trials$save_off <- trials$save_on <- 4 - trials$run
reduce <- function(x) codec_results(x, catalogue, "q")
results <- reduce(trials)
scores <- codec_scorecard(results)
stopifnot(
  nrow(scores) == 6, all(results$save_on == 2), all(results$load_on == 2),
  sum(scores$result == "pass") == 3, sum(scores$result == "control") == 3
)
fails <- function(x) inherits(try(reduce(x), silent = TRUE), "try-error")
stopifnot(
  fails(trials[-1, ]), fails(rbind(trials[-1, ], trials[2, ])),
  fails(transform(trials, save_off = 0)), fails(transform(trials, load_on = NA)),
  fails(transform(trials, saved = saved + run)),
  fails(transform(trials, saved = 0))
)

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

# Number each write so its timings identify which default was paired
# with each switch, even when the order reverses in the second round.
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
  reads <- integer()
  checks <- logical()
  inconsistent <- FALSE
  unavailable_codecs <- function() "unavailable"
  save_trial <- function(envir, mode, path, switch) {
    writes <<- c(writes, switch)
    i <- length(writes)
    bytes <- if (identical(switch, "changed")) raw(3) else raw(1)
    if (inconsistent && i == 7L)
      bytes <- as.raw(1)
    list(bytes = bytes, save = i)
  }
  load_trial <- function(path, original, check, bytes, label, failures) {
    reads <<- c(reads, length(writes))
    checks <<- c(checks, check)
    10 * length(writes)
  }

  measure <- function(modes = "compact") {
    measure_codecs(globalenv(), dir, trials, 2, "sample", dir, modes)
  }
  x <- measure()
  stopifnot(
    identical(writes, c(NA, NA, NA, "changed", "unchanged", NA, NA, "unchanged", "changed", NA)),
    identical(reads, c(1L, 3L, 4L, 6L, 7L, 9L, 10L)),
    identical(checks, c(TRUE, TRUE, TRUE, TRUE, FALSE, FALSE, FALSE)),
    identical(x$switch, rep(c("changed", "unchanged", "control"), 2)),
    identical(x$changed, rep(c(TRUE, FALSE, FALSE), 2)),
    identical(x$saved, rep(c(2, 0, 0), 2)),
    identical(x$save_on, c(3, 3, 3, 10, 10, 10)),
    identical(x$save_off, c(4, 5, 6, 9, 8, 7)),
    identical(x$load_on, c(30, 30, 30, 100, 100, 100)),
    identical(x$load_off, c(40, 30, 60, 90, 100, 70))
  )

  # Only available defaults belong in the measurements. A switch that
  # was tried and saved nothing still needs a row.
  other <- measure(c("fast", "balanced"))
  observed <- cbind(workspace = "sample", rbind(x, other))
  reduce <- function(rows) codec_results(rows, trials, "sample", unavailable_codecs())
  stopifnot(
    identical(other$switch, c(rep(c("changed", "control"), 2), rep(c("unchanged", "control"), 2))),
    nrow(reduce(observed)) == 7
  )
  for (excluded in c("opt_in", "unavailable")) {
    extra <- transform(observed[1, ], switch = excluded)
    error <- tryCatch(reduce(rbind(observed, extra)), error = conditionMessage)
    stopifnot(identical(error, "missing, duplicate or unexpected codec measurements"))
  }

  # A second default can differ without changing the byte count.
  writes <- character()
  inconsistent <- TRUE
  message <- tryCatch(measure(), error = conditionMessage)
  evidence <- readRDS(list.files(dir, full.names = TRUE))
  stopifnot(
    grepl("sample compact control run 2", message, fixed = TRUE),
    identical(evidence$bytes, as.raw(1)), identical(evidence$default, raw(1))
  )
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
