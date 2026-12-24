# Compare two builds of rws on the workspaces of tools/workspaces.R.
#
# Install each build into a library of its own, then from the repository
# root run
#
#   Rscript tools/compare-builds.R [options] <before library> <after library>
#
# with these options:
#
#   --workspaces=a,b  the workspaces to measure (default: all of them)
#   --modes=a,b       compression modes (default: balanced,compact)
#   --runs=n          timed runs of each build (default: 9)
#   --definitions=f   where the workspaces are defined (default:
#                     tools/workspaces.R). Pass a file of the same form to
#                     measure other inputs the same way.
#   --data=d          where downloads are kept (default: a folder in
#                     tools::R_user_dir("rws", "cache"))
#   --output=f        also write the results to a CSV file
#
# For example, to compare the working tree with the commit it is based on:
#
#   git worktree add ../rws-base "$(git merge-base origin/main HEAD)"
#   mkdir -p ../lib-base ../lib-change
#   R CMD INSTALL --preclean -l ../lib-base ../rws-base
#   R CMD INSTALL --preclean -l ../lib-change .
#   Rscript tools/compare-builds.R ../lib-base ../lib-change
#
# Both builds are loaded into this process with dyn.load(), and every write
# and read calls a build's entry point directly, so the two share one heap
# and one set of objects. Timed in separate processes, one build has
# differed from itself by 10% or more, with where its objects landed in
# memory. The order of the two builds alternates from run to run, and the
# fastest run counts. To see how much noise is left, compare two copies of
# one build, installed in two libraries.
#
# A workspace is built in the global environment. Each build writes it to
# memory as a named list of its variables, in the order rws_save() writes
# them, and reads it back. This leaves out file I/O and the few bytes in
# which a workspace's bindings differ from a list's names. The order is
# that of the working tree's rws_save() in the mode measured, for both
# builds: the two write the same list, so the comparison is of what they
# make of it. Where a build orders a workspace otherwise, as one from
# before matrix products does in compact mode, what the order itself
# changes is not measured: compare the files that each build's
# rws_save() writes for that. mget() reads the
# variables, so a delayed binding, such as data() leaves, or an active one
# is measured as its value. The rws package
# itself is not loaded, so no class-specific methods run, not even its
# defaults for terra's objects. Keep objects that need them out of the
# workspaces: a SpatRaster would come back with an empty pointer, which R's
# serialize() cannot tell from the original.
#
# For each workspace and mode the script reports the bytes of each build,
# the share saved, the save and load times in milliseconds, the extra save
# time per MiB saved, and whether the round trip is identical, meaning
# that R's serialize() gives the same bytes for each variable read back as
# for the original. A workspace that does not come back so is saved in the
# working directory, and what a second read and write of it give is
# reported: see tools/round-trip.R.
#
# Needs R 4.1 or later. The packages that the selected workspaces declare
# are installed with renv::install() where missing (see tools/packages.R),
# and downloads are kept between runs. Not run in CI;
# tools/test-compare-builds.R tests the parts that need no build.

# The functions live apart from the global environment, where workspaces are
# built, so that no variable of a workspace can mask them or what they call.
compare_builds <- new.env(parent = parent.env(globalenv()))
# is_altrep(), which R has no function for and no build answers
sys.source(file.path("tests", "suite", "helper.R"), envir = compare_builds)
sys.source(file.path("tools", "round-trip.R"), envir = compare_builds)
sys.source(file.path("tools", "packages.R"), envir = compare_builds)

local(envir = compare_builds, {
  usage <- "usage: Rscript tools/compare-builds.R [options] <before library> <after library>"

  # Options ----------------------------------------------------------------

  parse_options <- function(args) {
    settings <- list(
      workspaces = NULL,
      modes = c("balanced", "compact"),
      runs = 9L,
      definitions = file.path("tools", "workspaces.R"),
      data = file.path(tools::R_user_dir("rws", "cache"), "workspaces"),
      output = NULL,
      libraries = character()
    )

    for (arg in args) {
      if (!startsWith(arg, "--")) {
        settings$libraries <- c(settings$libraries, arg)
        next
      }

      parts <- regmatches(arg, regexec("^--([a-z]+)=(.*)$", arg))[[1]]
      if (length(parts) != 3 || !(parts[[2]] %in% c("workspaces", "modes", "runs", "definitions", "data", "output")))
        stop("unknown option '", arg, "'\n", usage)

      value <- parts[[3]]
      settings[[parts[[2]]]] <- switch(
        parts[[2]],
        workspaces = ,
        modes = strsplit(value, ",", fixed = TRUE)[[1]],
        runs = as.integer(value),
        value
      )
    }

    if (length(settings$libraries) != 2)
      stop(usage)
    if (is.na(settings$runs) || settings$runs < 1)
      stop("--runs must be a positive integer")
    unknown <- setdiff(settings$modes, c("none", "fast", "balanced", "compact"))
    if (length(unknown) > 0)
      stop("unknown mode: ", paste(unknown, collapse = ", "))

    settings
  }

  # Workspaces -------------------------------------------------------------

  read_definitions <- function(path, selected) {
    definitions <- new.env(parent = baseenv())
    sys.source(path, envir = definitions)
    workspaces <- definitions$workspaces
    if (!is.list(workspaces) || length(workspaces) == 0 || is.null(names(workspaces)))
      stop(path, " defines no named list 'workspaces'")
    fields <- c("description", "data", "packages", "downloads", "code")
    for (name in names(workspaces))
      if (!setequal(names(workspaces[[name]]), fields))
        stop("workspace '", name, "' needs exactly these fields: ", paste(fields, collapse = ", "))

    if (is.null(selected))
      return(workspaces)

    unknown <- setdiff(selected, names(workspaces))
    if (length(unknown) > 0)
      stop("unknown workspace: ", paste(unknown, collapse = ", "))
    workspaces[selected]
  }

  # Install and download what every selected workspace needs before
  # measuring any, so that a missing package or download does not stop a
  # run halfway.
  prepare <- function(workspaces, data) {
    install_missing(unique(unlist(lapply(workspaces, `[[`, "packages"))))

    dir.create(data, recursive = TRUE, showWarnings = FALSE)
    options(timeout = max(600, getOption("timeout")))
    downloads <- unlist(unname(lapply(workspaces, `[[`, "downloads")))
    for (file in names(downloads))
      download(downloads[[file]], file.path(data, file))
  }

  # Into a file of its own first, so that a run alongside this one never
  # reads a download that is still arriving.
  download <- function(url, path) {
    if (file.exists(path))
      return(invisible())

    message("downloading ", url)
    partial <- tempfile(paste0(basename(path), "-"), tmpdir = dirname(path))
    on.exit(unlink(partial))
    if (download.file(url, partial, mode = "wb", quiet = TRUE) != 0)
      stop("could not download ", url)
    if (!file.rename(partial, path) && !file.exists(path))
      stop("could not save ", url, " as ", path)
  }

  # The rows of a data frame that rws_save() moves ahead of other variables,
  # or 0, as table_rows() in src/rws-write.c counts them.
  table_rows <- function(x, build) {
    if (typeof(x) != "list" || !inherits(x, "data.frame") || length(x) < 2 || length(x) > 256)
      return(0)

    # attr() and .row_names_info(type = 0) give the attributes themselves
    parts <- list(x, attr(x, "class", exact = TRUE), attr(x, "names", exact = TRUE), .row_names_info(x, 0L))
    if (length(parts[[3]]) != length(x) || is.null(parts[[4]]) || any(vapply(parts, build$is_altrep, TRUE)))
      return(0)

    rows <- .row_names_info(x, 2L)
    if (rows >= 1024) rows else 0
  }

  # The rows and columns of a matrix long enough to be the source of a matrix
  # product, or NULL, as long_matrix() in src/rws-write.c finds them.
  long_matrix <- function(x, build, types = c("integer", "double")) {
    if (!typeof(x) %in% types || build$is_altrep(x))
      return(NULL)

    dim <- attr(x, "dim", exact = TRUE)
    if (typeof(dim) != "integer" || length(dim) != 2 || build$is_altrep(dim) || dim[[1]] < 1024 || dim[[2]] < 2)
      return(NULL)

    dim
  }

  # Whether a list holds a double matrix of that many rows after a double
  # vector with an element for each of its columns and each of 'terms', as
  # holds_product() in src/rws-write.c asks. That also counts a vector in
  # one of R's wrappers, which nothing here can see into.
  holds_product <- function(x, rows, terms, build) {
    if (typeof(x) != "list" || build$is_altrep(x) || length(x) > 64)
      return(FALSE)

    items <- unclass(x)
    for (i in seq_along(items)) {
      dim <- long_matrix(items[[i]], build, "double")
      if (is.null(dim) || dim[[1]] != rows || dim[[2]] > 4096)
        next

      for (j in seq_len(i - 1L))
        if (typeof(items[[j]]) == "double" && !build$is_altrep(items[[j]]) &&
            length(items[[j]]) == as.double(terms) * dim[[2]])
          return(TRUE)
    }
    FALSE
  }

  # Evaluate the workspace's code in the global environment and return its
  # variables in the order rws_save() writes them where it tries no matrix
  # product: by name, with data frames of at least 1,024 rows first,
  # longest first (tables_first() in src/rws-write.c).
  build_workspace <- function(workspace, data, build) {
    # what a new session starts without
    if (exists(".Random.seed", envir = globalenv(), inherits = FALSE))
      rm(".Random.seed", envir = globalenv())

    before <- ls(globalenv(), all.names = TRUE)
    kept <- mget(before, envir = globalenv())
    directory <- setwd(data)
    on.exit(setwd(directory))
    eval(workspace$code, globalenv())

    for (name in before)
      if (!identical(get(name, envir = globalenv()), kept[[name]]))
        stop("the workspace replaced '", name, "', which was there before it")

    created <- setdiff(ls(globalenv(), all.names = TRUE, sorted = TRUE), before)
    variables <- mget(created, envir = globalenv())
    rows <- vapply(variables, table_rows, 0, build = build)
    variables[order(-rows)]
  }

  # The variables of build_workspace() in the order rws_save() writes them
  # in 'mode'. Compact mode tries matrix products, and there a list that
  # may hold a product of a matrix that comes after it goes right behind
  # that matrix (tables_first() in src/rws-write.c). No table is such a
  # list or such a matrix, so the tables stay first. The writer stops
  # after 2^24 vectors of such lists, which no workspace measured here
  # comes near, and this does not.
  write_order <- function(variables, mode, build) {
    if (mode != "compact")
      return(variables)

    rows <- vapply(variables, table_rows, 0, build = build)
    position <- seq_along(variables)
    moved <- logical(length(variables))
    for (j in rev(seq_along(variables)[-1])) {
      dim <- long_matrix(variables[[j]], build)
      if (is.null(dim))
        next
      # over 64 MiB, a matrix is no source
      if (length(variables[[j]]) * (if (is.integer(variables[[j]])) 4 else 8) > 64 * 2^20)
        next

      for (i in seq_len(j - 1)) {
        if (rows[[i]] == 0 && !moved[[i]] && holds_product(variables[[i]], dim[[1]], dim[[2]], build)) {
          position[[i]] <- j
          moved[[i]] <- TRUE
        }
      }
    }
    variables[order(-rows, position, moved)]
  }

  # Everything that was not there before, even what reading a delayed
  # binding created.
  remove_workspace <- function(before) {
    rm(list = setdiff(ls(globalenv(), all.names = TRUE), before), envir = globalenv())
  }

  # Builds -----------------------------------------------------------------

  load_build <- function(library) {
    libs <- file.path(normalizePath(library, mustWork = TRUE), "rws", "libs")
    if (nzchar(.Platform$r_arch))
      libs <- file.path(libs, .Platform$r_arch)

    dll <- dyn.load(file.path(libs, paste0("rws", .Platform$dynlib.ext)), local = TRUE, now = TRUE)
    # Older builds lack the trailing wrap and unwrap arguments.
    writer <- getNativeSymbolInfo("r_rws_serialize", dll)
    reader <- getNativeSymbolInfo("r_rws_unserialize", dll)
    serialize_address <- writer$address
    unserialize_address <- reader$address
    if (writer$numParameters == 2L) {
      write <- function(x, mode) .Call(serialize_address, x, mode)
      read <- function(bytes) .Call(unserialize_address, bytes)
    } else {
      write <- function(x, mode) .Call(serialize_address, x, mode, TRUE)
      read <- function(bytes) .Call(unserialize_address, bytes, TRUE)
    }
    list(
      serialize = write,
      unserialize = read,
      is_altrep = is_altrep
    )
  }

  elapsed_ms <- function(start) {
    1000 * as.numeric(difftime(Sys.time(), start, units = "secs"))
  }

  # Whether R's serialize() sees each variable read back as the original.
  # Variable by variable, so that at most one copy is in memory at a time.
  same_as_original <- function(restored, variables) {
    if (!identical(names(restored), names(variables)))
      return(FALSE)

    for (name in names(variables))
      if (!identical(serialize(restored[[name]], NULL), serialize(variables[[name]], NULL))) {
        message("  '", name, "' differs after the round trip")
        return(FALSE)
      }
    TRUE
  }

  # A workspace that did not come back as it was written is saved in
  # 'failures', under 'label' and the build's name.
  measure <- function(builds, variables, mode, runs, label = mode, failures = ".") {
    # Both builds write before either's round trip is checked. The check
    # reads the variables, which leaves vectors looking shared, and a writer
    # gives what looks shared an id: the second build's bytes would differ
    # from the first's by those.
    bytes <- list()
    for (name in names(builds))
      bytes[[name]] <- builds[[name]]$serialize(variables, mode)

    same <- logical()
    for (name in names(builds)) {
      build <- builds[[name]]
      report <- check_round_trip(
        paste(label, name),
        variables,
        bytes[[name]],
        write = function() build$serialize(variables, mode),
        read = build$unserialize,
        same = same_as_original,
        directory = failures
      )
      same[[name]] <- is.null(report)
      if (!same[[name]])
        message(report)
    }

    save_ms <- c(before = Inf, after = Inf)
    load_ms <- save_ms
    for (run in seq_len(runs)) {
      turns <- if (run %% 2 == 1) c("before", "after") else c("after", "before")
      for (name in turns) {
        start <- Sys.time()
        builds[[name]]$serialize(variables, mode)
        save_ms[[name]] <- min(save_ms[[name]], elapsed_ms(start))
      }
      for (name in turns) {
        start <- Sys.time()
        builds[[name]]$unserialize(bytes[[name]])
        load_ms[[name]] <- min(load_ms[[name]], elapsed_ms(start))
      }
    }

    saved <- length(bytes$before) - length(bytes$after)
    data.frame(
      mode = mode,
      bytes_before = length(bytes$before),
      bytes_after = length(bytes$after),
      saved = saved / length(bytes$before),
      save_before = save_ms[["before"]],
      save_after = save_ms[["after"]],
      load_before = load_ms[["before"]],
      load_after = load_ms[["after"]],
      ms_per_mib = if (saved > 0) (save_ms[["after"]] - save_ms[["before"]]) / (saved / 2^20) else NA_real_,
      identical_before = same[["before"]],
      identical_after = same[["after"]]
    )
  }

  # Report -----------------------------------------------------------------

  before_after <- function(before, after) {
    paste(formatC(before, format = "f", digits = 1), "->", formatC(after, format = "f", digits = 1))
  }

  show_results <- function(results) {
    shown <- data.frame(
      workspace = results$workspace,
      mode = results$mode,
      before = format(results$bytes_before, big.mark = ","),
      after = format(results$bytes_after, big.mark = ","),
      saved = sprintf("%.1f%%", 100 * results$saved),
      `save ms` = before_after(results$save_before, results$save_after),
      `load ms` = before_after(results$load_before, results$load_after),
      `ms/MiB` = ifelse(is.na(results$ms_per_mib), "", formatC(results$ms_per_mib, format = "f", digits = 0)),
      identical = ifelse(
        results$identical_before & results$identical_after,
        "yes",
        paste0("before ", results$identical_before, ", after ", results$identical_after)
      ),
      check.names = FALSE
    )
    width <- options(width = 200)
    on.exit(options(width))
    print(shown, row.names = FALSE, right = TRUE)
  }

  main <- function(args) {
    if (getRversion() < "4.1.0")
      stop("compare-builds.R needs R 4.1 or later")
    if (any(startsWith(names(Sys.getenv()), "RWS_")))
      stop("unset the RWS_ environment variables before measuring")

    settings <- parse_options(args)
    workspaces <- read_definitions(settings$definitions, settings$workspaces)
    prepare(workspaces, settings$data)
    builds <- lapply(c(before = settings$libraries[[1]], after = settings$libraries[[2]]), load_build)

    cat(R.version.string, "on", R.version$platform, "\n")
    cat("before:", normalizePath(settings$libraries[[1]]), "\n")
    cat("after: ", normalizePath(settings$libraries[[2]]), "\n")
    cat("fastest of", settings$runs, "runs\n\n")

    results <- list()
    for (name in names(workspaces)) {
      message("building ", name)
      before <- ls(globalenv(), all.names = TRUE)
      variables <- build_workspace(workspaces[[name]], settings$data, builds$after)
      for (mode in settings$modes) {
        message("measuring ", name, ", ", mode)
        results[[length(results) + 1]] <- cbind(
          workspace = name,
          measure(
            builds,
            write_order(variables, mode, builds$after),
            mode,
            settings$runs,
            label = paste(name, mode)
          )
        )
      }
      rm(variables)
      remove_workspace(before)
      gc()
    }

    results <- do.call(rbind, results)
    show_results(results)
    if (!is.null(settings$output))
      write.csv(results, settings$output, row.names = FALSE)
  }
})

if (sys.nframe() == 0L)
  compare_builds$main(commandArgs(trailingOnly = TRUE))
