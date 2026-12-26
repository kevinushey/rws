# From the repository root, with the benchmark dependencies and cached data:
# Rscript --vanilla tools/panel/benchmark.R results.csv [workspace ...]
local({
  args <- commandArgs(TRUE)
  if (!length(args))
    stop("Supply a new output CSV path, optionally followed by workspace names.")
  out <- args[1L]
  if (file.exists(out))
    stop("Choose a new output path.")
  sys.source("tools/workspaces.R", envir = environment())
  selected <- if (length(args) > 1L) args[-1L] else names(workspaces)
  stopifnot(all(selected %in% names(workspaces)), !anyDuplicated(selected))
  cache <- file.path(tools::R_user_dir("rws", "cache"), "workspaces")
  exe <- tempfile("panel-")
  on.exit(unlink(exe))
  flags <- c("-std=c++17", "-O3", "-ffp-contract=off", "-fno-math-errno")
  compile <- c(flags, "tools/panel/panel.cpp", "-o", exe)
  stopifnot(system2(Sys.getenv("CXX", "clang++"), shQuote(compile)) == 0L)

  # One fresh process per workspace, following tools/benchmark.Rmd. Build
  # the analysis in the global environment with the data directory as cwd.
  worker <- function(name, cache, exe) {
    definitions <- new.env(parent = baseenv())
    sys.source("tools/workspaces.R", envir = definitions)
    workspace <- definitions$workspaces[[name]]
    stopifnot(all(file.exists(file.path(cache, names(workspace$downloads)))))
    helper <- new.env(parent = parent.env(globalenv()))
    sys.source("tools/panel/codec.R", envir = helper)
    codec <- helper$panel_codec(exe)
    loadNamespace("rws")
    loadNamespace("bench")
    old <- setwd(cache)
    eval(workspace$code, globalenv())
    setwd(old)
    bindings <- ls(globalenv(), all.names = TRUE)
    input <- tempfile()
    compact <- tempfile()
    panel <- tempfile()
    control <- tempfile()
    on.exit(unlink(c(input, compact, panel, control)))
    stage <- function() rws::rws_save(input, envir = globalenv(), compress = "none")
    # Populate namespace caches and force any delayed workspace bindings.
    stage()
    reason <- character()
    pack <- function() {
      start <- bench::hires_time()
      stage()
      staged <- bench::hires_time()
      withCallingHandlers(codec$save(input, panel), message = function(m) {
        text <- trimws(conditionMessage(m))
        if (startsWith(text, "Panel trial skipped."))
          reason <<- sub("^Panel trial skipped[.] ", "", text)
        invokeRestart("muffleMessage")
      })
      c(stage = as.numeric(staged - start), pack = as.numeric(bench::hires_time() - staged))
    }
    # Repeat short operations. The one-run convention of benchmark.Rmd
    # applies above the time budget. Keep GC and output cleanup off-clock.
    measure <- function(f, remove = NULL) {
      elapsed <- numeric()
      for (i in 1:3) {
        if (!is.null(remove)) unlink(remove)
        gc(FALSE)
        start <- bench::hires_time()
        value <- f()
        elapsed[i] <- as.numeric(bench::hires_time() - start)
        if (i == 1L && elapsed[i] > 1.5) break
        if (i < 3L) value <- NULL
      }
      list(time = median(elapsed), runs = length(elapsed), value = value)
    }
    direct <- measure(function() {
      rws::rws_save(compact, envir = globalenv(), compress = "compact")
    }, compact)
    zipped <- measure(pack, panel)
    method <- if (identical(readBin(panel, "raw", 9L), charToRaw("RWSPanel1"))) {
      "panel"
    } else if (!length(reason)) {
      "trial lost"
    } else {
      "skipped"
    }
    read_compact <- measure(function() {
      env <- new.env(parent = globalenv())
      rws::rws_load(compact, envir = env)
      env
    })
    read_panel <- measure(function() codec$load(panel))
    # Same-snapshot control: the codec also tries a normal compact write
    # after reloading the uncompressed file, which can change sharing.
    reference <- new.env(parent = globalenv())
    rws::rws_load(input, envir = reference)
    rws::rws_save(control, envir = reference, compress = "compact")

    # Compare each binding with the input, mapping the enclosing workspace
    # environment to the same sentinel on both sides for model objects.
    bytes <- function(x, root) {
      serialize(x, NULL, refhook = function(y) if (identical(y, root)) "workspace" else NULL)
    }
    check <- function(env) {
      stopifnot(setequal(bindings, ls(env, all.names = TRUE)))
      bad <- character()
      for (key in bindings) {
        a <- reference[[key]]
        b <- env[[key]]
        ok <- identical(a, b, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
        if (!ok)
          ok <- identical(bytes(a, reference), bytes(b, env))
        if (!ok) bad <- c(bad, key)
      }
      paste(bad, collapse = " ")
    }
    direct_diff <- check(read_compact$value)
    panel_diff <- check(read_panel$value)
    data.frame(
      workspace = name, method = method, reason = if (length(reason)) reason else "",
      bindings = length(bindings), raw_bytes = file.size(input),
      compact_bytes = file.size(compact), panel_bytes = file.size(panel),
      reloaded_compact_bytes = file.size(control),
      compact_save_s = direct$time, panel_save_s = zipped$time,
      compact_load_s = read_compact$time, panel_load_s = read_panel$time,
      stage_last_s = unname(zipped$value["stage"]), pack_last_s = unname(zipped$value["pack"]),
      compact_save_runs = direct$runs, panel_save_runs = zipped$runs,
      compact_load_runs = read_compact$runs, panel_load_runs = read_panel$runs,
      compact_diff = direct_diff, panel_diff = panel_diff
    )
  }

  failed <- character()
  for (name in selected) {
    message(format(Sys.time(), "%H:%M:%S"), " ", name)
    row <- tryCatch(
      callr::r(worker, list(name, cache, exe), show = TRUE),
      error = function(e) {
        message(conditionMessage(e))
        NULL
      }
    )
    if (is.null(row)) {
      failed <- c(failed, name)
      next
    }
    message(sprintf("  %s  %d -> %d  save %.4f -> %.4f  load %.4f -> %.4f  diff [%s] [%s]",
      row$method, row$compact_bytes, row$panel_bytes, row$compact_save_s, row$panel_save_s,
      row$compact_load_s, row$panel_load_s, row$compact_diff, row$panel_diff))
    write.table(row, out, sep = ",", row.names = FALSE, col.names = !file.exists(out), append = file.exists(out))
  }
  if (length(failed)) stop("Failed workspaces: ", paste(failed, collapse = ", "))
})
