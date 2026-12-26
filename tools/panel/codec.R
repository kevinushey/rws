# Run from the repository root. The input is an existing RWS workspace.
# The encoder never needs a script, an import or a package dataset.
sys.source("tools/panel/plan.R", envir = environment())
sys.source("tools/panel/dictionary.R", envir = environment())

panel_codec <- function(executable = NULL) {
  magic <- charToRaw("RWSPanel1")
  read <- function(path) readBin(path, "raw", file.size(path))
  hash <- function(bytes) {
    file <- tempfile()
    on.exit(unlink(file))
    writeBin(bytes, file)
    unname(tools::md5sum(file))
  }
  run <- function(command, args) {
    if (system2(command, shQuote(args)) != 0L)
      stop(command, " failed.", call. = FALSE)
  }
  transform <- function(header, payload, encode) {
    if (is.null(executable)) {
      executable <<- tempfile()
      run(
        Sys.getenv("CXX", "clang++"),
        c("-O3", "-std=c++17", "-ffp-contract=off", "-fno-math-errno",
          "tools/panel/panel.cpp", "-o", executable)
      )
    }
    input <- tempfile()
    output <- tempfile()
    on.exit(unlink(c(input, output)))
    writeBin(c(writeBin(header, raw()), payload), input)
    run(executable, c(if (encode) "encode" else "decode", input, output))
    read(output)
  }

  # Use an ordinary compact serialization of the decoded table as a
  # Zstandard reference. All the ranks and dictionaries are in the file.
  basis <- function(x) {
    x <- unserialize(serialize(x, NULL))
    raw <- rws::rws_serialize(x, compress = "compact", wrap = FALSE)
    keep <- complete.cases(x)
    if (any(keep) && !all(keep)) {
      # Compact mode stores row selections as compressed bitmaps.
      # Offer the same writer a complete-case selection as a reference.
      class(x) <- "data.frame"
      pair <- unserialize(serialize(list(x, x[keep, , drop = FALSE]), NULL))
      pair <- rws::rws_serialize(pair, compress = "compact", wrap = FALSE)
      raw <- c(raw, tail(pair, 65536L))
    }
    raw
  }
  patch <- function(dict, bytes, encode) {
    ref <- tempfile()
    input <- tempfile()
    output <- tempfile()
    on.exit(unlink(c(ref, input, output)))
    writeBin(dict, ref)
    writeBin(bytes, input)
    run("zstd", c("-q", if (encode) "-19" else "-d", paste0("--patch-from=", ref), input, "-o", output))
    read(output)
  }

  compress <- function(x) {
    plan <- panel_plan(x)
    s <- plan$spec
    y <- panel_table(s, plan$ranks)
    stopifnot(identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    header <- panel_header(plan)
    ranks <- writeBin(unlist(plan$ranks), raw())
    stream <- transform(header, ranks, TRUE)
    list(spec = s, header = header, ranks = hash(ranks), stream = stream)
  }
  expand <- function(record) {
    bytes <- transform(record$header, record$stream, FALSE)
    if (!identical(hash(bytes), record$ranks))
      stop("Incorrect ranks. Check the compiler and platform.", call. = FALSE)
    s <- record$spec
    n <- sum(s$group)
    z <- readBin(bytes, "integer", n * length(s$keep))
    panel_table(s, asplit(matrix(z, nrow = n), 2L))
  }

  # Only use model objects already present in the workspace. Restrict
  # evaluation to ordinary additive models with named, untransformed inputs.
  fitted_columns <- function(e, tables, models) {
    codes <- list()
    for (k in tables) {
      x <- e[[k]]
      if (!nrow(x) || !any(vapply(x, is.double, TRUE))) next
      for (m in models) {
        fit <- e[[m]]
        vars <- as.list(attr(fit$terms, "variables"))[-(1:2)]
        if (!length(vars) || !all(vapply(vars, is.symbol, TRUE))) next
        inputs <- vapply(vars, as.character, "")
        if (!all(inputs %in% names(x))) next
        y <- tryCatch(stats::predict(fit, newdata = x), error = function(err) NULL)
        if (is.null(y)) next
        for (j in which(vapply(x, is.double, TRUE))) {
          if (names(x)[j] %in% inputs ||
              !identical(x[[j]], y, num.eq = FALSE, single.NA = FALSE)) next
          codes[[length(codes) + 1L]] <- list(k, j, m, hash(serialize(y, NULL)))
          x[[j]] <- numeric(length(y))
          e[[k]] <- x
        }
      }
    }
    codes
  }

  # These components of an unweighted linear model can often be generated
  # from its stored frame. Leave the terms, call and original frame intact.
  derived <- c("effects", "residuals", "fitted.values", "qr")
  regenerate <- function(model) {
    result <- stats::lm.fit(stats::model.matrix(model), stats::model.response(model$model))
    result[derived]
  }
  reduce_models <- function(e, models) {
    checks <- list()
    for (name in models) {
      fit <- e[[name]]
      if (!all(c(derived, "model", "terms") %in% names(fit)) ||
          !is.null(fit$weights) || !is.null(fit$offset)) next
      original <- fit[derived]
      fit[derived] <- list(NULL)
      values <- tryCatch(regenerate(fit), error = function(error) NULL)
      if (!identical(original, values, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
        next
      checks[[name]] <- hash(serialize(values, NULL))
      e[[name]] <- fit
    }
    checks
  }

  # Only package method definitions are candidates for code references.
  # Preserve any differences from the installed implementation explicitly.
  methods <- function(e, tables) {
    wrap <- function(v) {
      for (nm in names(tables)) {
        if (rlang::is_reference(v, tables[[nm]])) return(list(name = nm))
      }
      if (is.environment(v) && inherits(v, "ggproto")) {
        cl <- class(v)[1L]
        proto <- get0(cl, asNamespace("ggplot2"), inherits = FALSE)
        if (is.environment(proto) && identical(ls(v, all.names = TRUE), ls(proto, all.names = TRUE))) {
          x <- serialize(v, NULL)
          y <- serialize(proto, NULL)
          if (length(x) == length(y))
            return(list(class = cl, hash = hash(x), diff = if (!identical(x, y)) memCompress(xor(x,y), "xz")))
        }
      }
      # rws_save writes the original object on a wrapper failure.
      stop("ordinary instance", call. = FALSE)
    }
    unwrap <- function(x) {
      if (!is.null(x$name)) return(get(x$name, e, inherits = FALSE))
      proto <- get(x$class, asNamespace("ggplot2"), inherits = FALSE)
      bytes <- serialize(proto, NULL)
      if (!is.null(x$diff)) bytes <- xor(bytes, memDecompress(x$diff, "xz"))
      if (!identical(hash(bytes), x$hash)) stop("ggplot2 method mismatch.")
      unserialize(bytes)
    }
    list(wrappers = list(ggproto = list(wrap = wrap, unwrap = unwrap),
                          data.frame = list(wrap = wrap, unwrap = unwrap)))
  }

  # Default plot instances supply repeated package code. Create them in
  # an empty environment so no workspace data can enter this dictionary.
  blank <- function() {
    e <- new.env(parent = baseenv())
    file <- tempfile()
    old <- options(rws = methods(e, NULL))
    on.exit({options(old); unlink(file)})
    snapshot <- function() {
      suppressWarnings(rws::rws_save(file, envir = e, compress = "none"))
      read(file)
    }
    eval(quote(p <- ggplot2::ggplot(environment = environment())), e)
    raw <- snapshot()
    eval(quote(p <- ggplot2::ggplot(environment = environment()) + ggplot2::geom_blank()), e)
    raw <- c(raw, snapshot())
    eval(quote(p <- ggplot2::ggplot(environment = environment()) +
      ggplot2::scale_x_continuous() + ggplot2::scale_y_continuous()), e)
    c(raw, snapshot())
  }

  candidate <- function(input, output) {
    stopifnot(!file.exists(output))
    e <- new.env()
    n <- rws::rws_load(input, envir = e)
    tables <- Filter(function(k) is.data.frame(e[[k]]), n)
    models <- Filter(function(k) identical(class(e[[k]]), "lm"), n)
    plots <- Filter(function(k) inherits(e[[k]], "ggplot"), n)
    primary <- tables[which.max(vapply(tables, function(k) nrow(e[[k]]), 0L))]
    if (!length(primary)) stop("No top-level table.")
    record <- compress(e[[primary]])
    dict <- basis(e[[primary]])
    codes <- fitted_columns(e, setdiff(tables, primary), models)
    fits <- reduce_models(e, models)
    file <- tempfile()
    on.exit(unlink(file))
    refs <- mget(setdiff(n, plots), e)
    graphics <- NULL
    if (length(plots)) {
      rm(list = names(refs), envir = e)
      old <- options(rws = methods(e, refs[tables]))
      on.exit(options(old), add = TRUE)
      suppressWarnings(rws::rws_save(file, envir = e, compress = "none"))
      base <- blank()
      graphics <- list(dict = hash(base), bytes = patch(base, read(file), TRUE))
      options(old)
      rm(list = plots, envir = e)
      list2env(refs, envir = e)
    }
    rws::rws_save(file, envir = e, compress = "compact")
    bytes <- read(file)
    rest <- patch(dict, bytes, TRUE)
    record$workspace <- list(
      basis = hash(dict), codes = codes, main = hash(bytes), fits = fits,
      rest = rest, graphics = graphics
    )
    message("Main patch ", length(rest), ", graphics ", length(graphics$bytes))
    stream <- record$stream
    record$stream <- NULL
    packed <- panel_labels(record, TRUE)
    stopifnot(identical(record, panel_labels(packed, FALSE)))
    meta <- memCompress(serialize(packed, NULL), "xz")
    message("Table stream ", length(stream), ", metadata and other objects ", length(meta))
    body <- c(writeBin(length(meta), raw()), meta, stream)
    writeBin(c(magic, charToRaw(hash(body)), body), output)
  }

  # Compare complete files, including all lookup tables and checksums.
  # Keep a standard workspace if no panel plan applies or wins.
  save <- function(input, output) {
    if (file.exists(output)) stop("Choose a new output file.", call. = FALSE)
    info <- rws::rws_info(input)
    stopifnot(identical(info$content, "workspace"))
    ordinary <- tempfile()
    trial <- tempfile()
    on.exit(unlink(c(ordinary, trial)))
    original <- new.env()
    rws::rws_load(input, envir = original)
    rws::rws_save(ordinary, envir = original, compress = "compact")
    best <- if (file.size(ordinary) < file.size(input)) ordinary else input
    ok <- tryCatch({
      candidate(input, trial)
      TRUE
    }, error = function(err) {
      message("Panel trial skipped. ", conditionMessage(err))
      FALSE
    })
    if (ok && file.size(trial) < file.size(best)) best <- trial
    if (!file.copy(best, output)) stop("Cannot write archive.", call. = FALSE)
    invisible(file.size(output))
  }

  load <- function(input, envir = new.env(parent = globalenv())) {
    if (!identical(readBin(input, "raw", length(magic)), magic)) {
      rws::rws_load(input, envir = envir)
      return(envir)
    }
    file <- read(input)
    checksum <- file[length(magic) + seq_len(32L)]
    data <- file[-seq_len(length(magic) + 32L)]
    if (!identical(charToRaw(hash(data)), checksum))
      stop("Damaged panel archive.", call. = FALSE)
    n <- readBin(data, "integer", 1L)
    stopifnot(length(n) == 1L, n > 0, n < length(data) - 4L)
    record <- unserialize(memDecompress(data[4L + seq_len(n)], "xz"))
    record <- panel_labels(record, FALSE)
    record$stream <- data[-seq_len(n + 4L)]
    dict <- basis(expand(record))
    ws <- record$workspace
    stopifnot(identical(hash(dict), ws$basis))
    bytes <- patch(dict, ws$rest, FALSE)
    stopifnot(identical(hash(bytes), ws$main))
    file <- tempfile()
    on.exit(unlink(file))
    writeBin(bytes, file)
    rws::rws_load(file, envir = envir)
    for (name in names(ws$fits)) {
      fit <- envir[[name]]
      values <- regenerate(fit)
      stopifnot(identical(hash(serialize(values, NULL)), ws$fits[[name]]))
      fit[derived] <- values
      envir[[name]] <- fit
    }
    # An earlier prediction may use a column removed by a later one.
    for (code in rev(ws$codes)) {
      x <- envir[[code[[1]]]]
      y <- stats::predict(envir[[code[[3]]]], newdata = x)
      stopifnot(identical(hash(serialize(y, NULL)), code[[4]]))
      values <- unclass(x)
      values[[code[[2]]]] <- y
      attributes(values) <- attributes(x)
      envir[[code[[1]]]] <- values
    }
    if (length(ws$graphics)) {
      base <- blank()
      stopifnot(identical(hash(base), ws$graphics$dict))
      writeBin(patch(base, ws$graphics$bytes, FALSE), file)
      old <- options(rws = methods(envir, NULL), warn = 2L)
      on.exit(options(old), add = TRUE)
      rws::rws_load(file, envir = envir)
    }
    envir
  }
  list(compress = compress, expand = expand, save = save, load = load)
}
