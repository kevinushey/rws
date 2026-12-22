# Check that what rws writes under one version of R can be read under
# another: every R that is named writes a set of objects and a workspace
# in each compression mode, and every one of them then reads what each of
# them wrote.
#
#   Rscript tools/cross-version.R <R home> <R home> ...
#
# On Unix, set MC_CORES to run that many versions at a time (default 1).
#
# The R that runs this only drives the others, and need not be one of
# them. The working tree is installed for each R into a library of its
# own, in a temporary directory, so nothing that is installed already is
# used or replaced. Each R needs what 'R CMD INSTALL' needs to build the
# package. On Windows, an R older than 4.2 is built for with Rtools42,
# which is looked for at RTOOLS42_HOME, or at C:/rtools42 if that is not
# set.
#
# What a reader makes of a file is compared with what the same reader's
# readRDS() makes of the same object, saved by the same writer with
# saveRDS(): reading a file under another version of R should give what
# R's own serialization gives there. Where the two are meant to differ, or
# identical() cannot tell, a check_<name>() function below says what is
# expected instead.
#
# Prints a table of writers against readers, then each failure with the
# mode it was written in, and exits with a status of 1 if there were any.
# The files are kept if so.


# ---- the objects ----

# Raw bytes rather than escapes in a string literal: what R's parser makes
# of an escape depends on the version of R and on the session's encoding.
bytes_string <- function(bytes, encoding) {
  x <- rawToChar(as.raw(bytes))
  Encoding(x) <- encoding
  x
}

# A vector and a copy of it with an attribute, which R keeps as a wrapper
# around the vector rather than as a copy.
make_wrapper <- function() {
  v <- sqrt(as.double(1:50000))
  w <- v
  attr(w, "note") <- "a"
  list(v = v, w = w)
}

# The same for a list, which R wraps from 4.4.0 on.
make_list_wrapper <- function() {
  l <- as.list((1:200) * 0.5)
  w <- l
  attr(w, "note") <- "a"
  list(l = l, w = w)
}

# A list that holds, through two environments, a wrapper around itself
# that knows the list has no missing values: R wraps it from 4.4.0 on, and
# before is left with the list itself. The second environment reaches the
# wrapper again while the first is writing it.
make_held_list_wrapper <- function() {
  envs <- list(new.env(parent = emptyenv()), new.env(parent = emptyenv()))
  l <- c(envs, as.list((1:200) * 0.5))
  wrapped <- .Internal(wrap_meta(l, NA_integer_, 1L))
  envs[[1]]$wrapped <- wrapped
  envs[[2]]$wrapped <- wrapped
  l
}

make_counter <- function() {
  count <- 0
  function() {
    count <<- count + 1
    count
  }
}

make_env <- function() {
  e <- new.env(hash = TRUE, parent = globalenv(), size = 29L)
  assign("a", c(1L, 2L, 3L), envir = e)
  assign(".hidden", "h", envir = e)
  delayedAssign("lazy_error", stop("forced"), eval.env = e, assign.env = e)
  delayedAssign("lazy", a * 2L, eval.env = e, assign.env = e)

  f <- function() 42
  environment(f) <- globalenv()
  makeActiveBinding("active", f, e)

  g <- function() a
  environment(g) <- e
  assign("g", g, envir = e)

  lockBinding("a", e)
  lockEnvironment(e)
  e
}

# Nothing here is random, and vectors are long enough to be written in
# several blocks, and to be packed and shuffled when compressed.
make_objects <- function() {
  n <- 300000L
  i <- seq_len(n)
  scrambled <- (i * 7919) %% 100000

  objects <- list()

  objects$int_small <- c(1L, NA, -5L, .Machine$integer.max)
  objects$int_keys <- i * 3L
  objects$int_codes <- as.integer(scrambled %% 12)
  x <- as.integer(scrambled %% 1000)
  x[i %% 97L == 0L] <- NA
  objects$int_na <- x

  objects$lgl <- i %% 3L == 0L
  x <- i %% 3L == 0L
  x[i %% 11L == 0L] <- NA
  objects$lgl_na <- x

  objects$dbl_whole <- scrambled %% 1000
  objects$dbl_decimal <- scrambled / 100
  x <- scrambled / 100
  x[c(1, 5000, 100000)] <- c(NA, NaN, Inf)
  x[7] <- -Inf
  x[9] <- -0
  objects$dbl_special <- x
  objects$dbl_irrational <- sqrt(i)
  objects$dbl_small <- c(0.1, 1 / 3, -0, NA, NaN, Inf, .Machine$double.xmin)
  objects$dbl_zero <- numeric(n)
  objects$cplx <- complex(real = c(1, NA, 0.5), imaginary = c(-1, 2, NA))
  objects$raw <- as.raw((0:9999) %% 256)
  objects$empty <- list(integer(), character(), NULL, list())
  objects$compact_seq <- 1:1000000

  objects$chr_ascii <- sprintf("key-%d", as.integer(scrambled[1:50000] %% 5000))
  objects$chr_distinct <- sprintf("id-%d", 1:50000)
  objects$chr_na <- c("a", NA, "", "b")
  objects$chr_labels <- sprintf("label-%04d", as.integer(scrambled %% 1000))
  objects$chr_labels[i %% 97L == 0L] <- NA_character_
  objects$chr_utf8 <- c(
    bytes_string(c(0x63, 0x61, 0x66, 0xc3, 0xa9), "UTF-8"),
    bytes_string(c(0xe4, 0xb8, 0xad, 0xe6, 0x96, 0x87), "UTF-8"),
    bytes_string(c(0xf0, 0x9f, 0x98, 0x80), "UTF-8")
  )
  objects$chr_latin1 <- bytes_string(c(0x63, 0x61, 0x66, 0xe9), "latin1")
  objects$chr_bytes <- bytes_string(c(0xff, 0xfe), "bytes")

  # a string with no mark, in whatever the encoding of this session is
  x <- enc2native(objects$chr_utf8[[1]])
  Encoding(x) <- "unknown"
  objects$chr_native <- x

  objects$factor <- factor(c("a", "b", NA, "c")[(1:1000 %% 4L) + 1L], levels = c("a", "b", "c"))
  objects$date <- as.Date("2020-01-01") + 0:999
  objects$posixct <- .POSIXct(1.6e9 + (0:999) * 60.5, tz = "UTC")
  objects$difftime <- as.difftime(c(5, 10.5), units = "mins")
  objects$version <- numeric_version(c("1.2.3", "4.5"))
  objects$matrix <- matrix(as.double(1:12), 3, dimnames = list(c("a", "b", "c"), NULL))
  objects$df <- data.frame(
    id = 1:1000,
    x = (1:1000) / 8,
    g = factor(rep(c("u", "v"), 500)),
    s = rep(c("p", "q"), 500),
    stringsAsFactors = FALSE
  )
  objects$nested <- list(a = 1, b = list(c = "x", d = list(NULL, TRUE)), structure(list(), class = "foo"))

  shared <- sqrt(as.double(1:50000))
  objects$shared_columns <- list(a = list(v = shared), b = list(v = shared))
  objects$wrapper <- make_wrapper()
  objects$list_wrapper <- make_list_wrapper()
  objects$held_list_wrapper <- make_held_list_wrapper()

  objects$call <- quote(f(x, y = 2, ...)[[1L]] + g$h)
  objects$expression <- expression(a + b, sin(pi))
  f <- y ~ x + log(z)
  environment(f) <- globalenv()
  objects$formula <- f
  objects$pairlist <- pairlist(a = 1, b = "x", 3L)
  objects$symbol <- as.name("some symbol")
  objects$builtins <- list(sum, `if`, quote, `+`)

  f <- function(x, y = 2) {
    z <- x + y
    z * 2
  }
  environment(f) <- globalenv()
  objects$closure <- f
  objects$compiled <- compiler::cmpfun(f)
  objects$bytecode <- compiler::compile(quote(1 + 2))

  objects$counter <- make_counter()
  objects$env <- make_env()
  objects$s4 <- new("cross_version_point", x = c(1, 2), label = "p")

  objects
}

make_workspace <- function(objects) {
  ws <- new.env(parent = globalenv())
  ws$df <- objects$df
  ws$also_df <- ws$df
  ws$offset <- 10
  ws$.dot <- "dot"

  f <- function(a) a + offset
  environment(f) <- ws
  ws$f <- f
  ws$compiled <- compiler::cmpfun(f)

  delayedAssign("lazy", offset * 2, eval.env = ws, assign.env = ws)
  ws
}


# ---- what is expected of them ----

# Each read makes new environments, which identical() takes to differ, so
# these are only checked, and not read with readRDS() either: an R before
# 4.4.0 reads its own serialization of the held list wrapper as an empty
# list, with a warning.
by_check_only <- c("counter", "env", "held_list_wrapper")

# Where R keeps 'x', which is the same for two names of one object.
address <- function(x) {
  sub(" .*", "", utils::capture.output(.Internal(inspect(x)))[[1]])
}

# A check_<name>() returns TRUE, or what is wrong with what was read of the
# object of that name.

check_shared_columns <- function(got) {
  if (address(got$a$v) != address(got$b$v))
    return("the two columns are no longer one object")

  TRUE
}

check_wrapper <- function(got) {
  if (!identical(attributes(got$w), list(note = "a")) || !is.null(attributes(got$v)))
    return("the attribute is on the wrong vector")

  TRUE
}

check_list_wrapper <- function(got) {
  if (!identical(attributes(got$w), list(note = "a")) || !is.null(attributes(got$l)))
    return("the attribute is on the wrong list")

  if (address(got$l[[1]]) != address(got$w[[1]]))
    return("the two lists no longer share their elements")

  TRUE
}

check_held_list_wrapper <- function(got) {
  wrapped <- got[[1]]$wrapped
  if (length(wrapped) != length(got))
    return(sprintf("the wrapper has %d of the list's %d elements", length(wrapped), length(got)))

  if (address(got[[2]]$wrapped) != address(wrapped))
    return("the two environments no longer hold one wrapper")

  if (address(wrapped[[2]]) != address(got[[2]]) || address(wrapped[[202]]) != address(got[[202]]))
    return("the wrapper and the list no longer share their elements")

  if (!identical(unlist(wrapped[-(1:2)]), (1:200) * 0.5))
    return("the wrapper's elements are wrong")

  TRUE
}

check_closure <- function(got) {
  if (!identical(got(3, 4), 14))
    return("wrong result when called")

  TRUE
}

# Compiled code from another version of R may not be code that this one
# runs. R then evaluates what it was compiled from, so the call still works.
check_compiled <- function(got) {
  check_closure(got)
}

# R 3.6 reads compiled code that a later version wrote as the expression it
# was compiled from, and so does rws under it.
check_bytecode <- function(got) {
  if (!(typeof(got) %in% c("bytecode", "language")))
    return(paste("its type is", typeof(got)))

  if (!identical(eval(got), 3))
    return("wrong result when evaluated")

  TRUE
}

check_builtins <- function(got) {
  if (!identical(got[[1]](1, 2), 3) || !identical(got[[4]](1, 2), 3))
    return("wrong result when called")

  TRUE
}

check_counter <- function(got) {
  if (!identical(got(), 1) || !identical(got(), 2))
    return("it does not count")

  TRUE
}

check_env <- function(got) {
  if (!is.environment(got))
    return("not an environment")

  names <- sort(ls(got, all.names = TRUE))
  if (!identical(names, sort(c("a", ".hidden", "lazy_error", "lazy", "active", "g"))))
    return(paste("its names are", paste(names, collapse = " ")))

  if (!environmentIsLocked(got) || !bindingIsLocked("a", got))
    return("a lock is gone")

  if (!bindingIsActive("active", got) || !identical(got$active, 42))
    return("the active binding is not one")

  code <- eval(substitute(substitute(x, got), list(x = as.name("lazy_error"))))
  if (!identical(code, quote(stop("forced"))))
    return("the promise that was not forced is not its code")

  if (!identical(get("lazy", envir = got), c(2L, 4L, 6L)))
    return("a promise has the wrong value")

  if (!identical(environment(got$g), got) || !identical(got$g(), c(1L, 2L, 3L)))
    return("its function does not refer to it")

  if (!identical(parent.env(got), globalenv()))
    return("wrong parent")

  TRUE
}

check_s4 <- function(got) {
  if (!isS4(got) || !is(got, "cross_version_point") || !isTRUE(validObject(got, test = TRUE)))
    return("not a valid object of its class")

  TRUE
}

# The workspace that make_workspace() made, loaded from 'file'. 'df' is
# what readRDS() made of the data frame in it.
check_workspace <- function(file, df) {
  into <- new.env(parent = globalenv())
  names <- rws::rws_load(file, envir = into)

  expected <- sort(c(".dot", "also_df", "compiled", "df", "f", "lazy", "offset"))
  if (!identical(sort(names), expected))
    return(paste("the names returned are", paste(names, collapse = " ")))

  if (!identical(sort(ls(into, all.names = TRUE)), expected))
    return("the bindings are not the names returned")

  if (!strict_identical(into$df, df))
    return("the data frame differs from readRDS()")

  if (address(into$df$x) != address(into$also_df$x))
    return("the two data frames no longer share a column")

  if (!identical(environment(into$f), into) || !identical(environment(into$compiled), into))
    return("a function does not refer to the environment loaded into")

  if (!identical(into$f(1), 11) || !identical(into$compiled(1), 11))
    return("wrong result when called")

  if (!identical(into$lazy, 20))
    return("the promise has the wrong value")

  TRUE
}

# Bit for bit, and with attributes in the same order.
strict_identical <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
}

# What is wrong with 'got', the object of that name as rws read it, given
# what readRDS() made of it.
problems_with <- function(name, got, reference) {
  problems <- character()

  if (!(name %in% by_check_only)) {
    if (!strict_identical(got, reference))
      problems <- c(problems, "differs from readRDS()")

    # identical() takes a string to be the same string in another encoding
    if (is.character(got) && is.character(reference)) {
      if (!identical(lapply(got, charToRaw), lapply(reference, charToRaw)))
        problems <- c(problems, "its bytes differ from readRDS()")

      if (!identical(Encoding(got), Encoding(reference))) {
        marks <- sprintf(
          "its marks are %s, and %s from readRDS()",
          paste(Encoding(got), collapse = "/"),
          paste(Encoding(reference), collapse = "/")
        )
        problems <- c(problems, marks)
      }
    }
  }

  check <- get0(paste0("check_", name), envir = globalenv(), mode = "function", inherits = FALSE)
  if (!is.null(check)) {
    result <- check(got)
    if (!isTRUE(result))
      problems <- c(problems, result)
  }

  problems
}


# ---- under each R ----

# Every mode chooses its own encodings, and a reader must read them all.
modes <- c("none", "fast", "balanced", "compact")

# Files are named <writer>__<object>__<mode>, and <writer>__<object>.rds.

attach_rws <- function(lib) {
  library(methods)
  library(rws, lib.loc = lib)

  # so that only what is compiled on purpose is compiled
  compiler::enableJIT(0)

  setClass(
    "cross_version_point",
    representation(x = "numeric", label = "character"),
    where = globalenv()
  )
}

write_files <- function(label, lib, dir) {
  attach_rws(lib)
  objects <- make_objects()

  for (name in names(objects)) {
    stem <- file.path(dir, sprintf("%s__%s", label, name))
    saveRDS(objects[[name]], paste0(stem, ".rds"), version = 3)
    for (mode in modes)
      rws_write(objects[[name]], sprintf("%s__%s.rws", stem, mode), compress = mode)
  }

  ws <- make_workspace(objects)
  stem <- file.path(dir, sprintf("%s__workspace", label))
  for (mode in modes)
    rws_save(sprintf("%s__%s.rwsw", stem, mode), envir = ws, compress = mode, force = FALSE)
}

read_one_file <- function(dir, file, writer, name) {
  if (name == "workspace") {
    df <- readRDS(file.path(dir, sprintf("%s__df.rds", writer)))
    result <- check_workspace(file.path(dir, file), df)
    if (isTRUE(result))
      return(character())

    return(result)
  }

  reference <- NULL
  if (!(name %in% by_check_only))
    reference <- readRDS(file.path(dir, sprintf("%s__%s.rds", writer, name)))
  got <- rws_read(file.path(dir, file))
  problems_with(name, got, reference)
}

# A line of 'results' for each file: reader, writer, object, the mode it
# was written in, and what was wrong with it, if anything.
read_files <- function(label, lib, dir, results) {
  attach_rws(lib)

  for (file in sort(list.files(dir, pattern = "[.]rwsw?$"))) {
    parts <- strsplit(sub("[.]rwsw?$", "", file), "__", fixed = TRUE)[[1]]
    writer <- parts[[1]]
    name <- parts[[2]]

    # the last line of output says where a reader crashed, if it did
    cat(file, "\n", sep = "")
    flush(stdout())

    problems <- tryCatch(
      read_one_file(dir, file, writer, name),
      error = function(cnd) paste("error:", conditionMessage(cnd)),
      warning = function(cnd) paste("warning:", conditionMessage(cnd))
    )

    line <- paste(label, writer, name, parts[[3]], paste(problems, collapse = "; "), sep = "\t")
    cat(line, "\n", sep = "", file = results, append = TRUE)
  }
}


# ---- the driver ----

this_script <- function() {
  arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
  if (length(arg) != 1L)
    stop("run this with Rscript")

  # older versions of Rscript on Windows write a space in a path like this
  normalizePath(gsub("~+~", " ", sub("^--file=", "", arg), fixed = TRUE))
}

r_program <- function(home, name) {
  bin <- file.path(home, "bin")

  if (.Platform$OS.type == "windows") {
    if (dir.exists(file.path(bin, "x64")))
      bin <- file.path(bin, "x64")
    name <- paste0(name, ".exe")
  }

  program <- file.path(bin, name)
  if (!file.exists(program))
    stop("there is no ", program)

  program
}

# Set each variable to its value, or unset it where that is NA, and return
# what they were before, in the same form.
set_environment <- function(values) {
  old <- Sys.getenv(names(values), unset = NA, names = TRUE)

  unset <- is.na(values)
  if (!all(unset))
    do.call(Sys.setenv, as.list(values[!unset]))
  Sys.unsetenv(names(values)[unset])

  old
}

# What says which R it is that a program in the bin directory of 'home'
# starts. Rscript starts the R that RHOME names, if it is set, and the
# session that this runs in has the home of its own R in R_HOME: left as
# they are, they can make the Rscript of one version start another.
home_environment <- function(home) {
  c(R_HOME = home, RHOME = home)
}

# Run this script under the R at 'home', and return its exit status and
# its output.
run_under <- function(home, args) {
  old <- set_environment(home_environment(home))
  on.exit(set_environment(old))

  args <- c("--vanilla", shQuote(this_script()), shQuote(args))
  output <- suppressWarnings(system2(r_program(home, "Rscript"), args, stdout = TRUE, stderr = TRUE))

  status <- attr(output, "status")
  list(status = if (is.null(status)) 0L else status, output = as.character(output))
}

# The version of the R at 'home', once it is known to be the R that its
# front-end starts: some installations start another one.
describe_r <- function(home) {
  result <- run_under(home, "--describe")
  if (result$status != 0L)
    stop("cannot run the R at ", home, ":\n", paste(result$output, collapse = "\n"))

  # the line that says, among whatever else that R had to say
  described <- grep("^rws-cross-version\t", result$output, value = TRUE)
  if (length(described) != 1L)
    stop("cannot tell which R is at ", home, ":\n", paste(result$output, collapse = "\n"))

  other <- setdiff(result$output, described)
  if (length(other) > 0L)
    message("the R at ", home, " says:\n", paste(other, collapse = "\n"))

  fields <- strsplit(described, "\t", fixed = TRUE)[[1]]
  if (normalizePath(fields[[3]]) != normalizePath(home))
    stop("the R at ", home, " starts the R at ", fields[[3]])

  fields[[2]]
}

# A copy of the package's sources without anything built, so that each R
# builds its own objects, and none are left in the working tree.
copy_sources <- function(root, to) {
  dir.create(to)

  parts <- c("DESCRIPTION", "NAMESPACE", "LICENSE", "R", "inst", "man", "src")
  if (!all(file.copy(file.path(root, parts), to, recursive = TRUE)))
    stop("cannot copy the sources of the package from ", root)

  built <- list.files(file.path(to, "src"), pattern = "[.](o|so|dll|dylib|a)$", recursive = TRUE, full.names = TRUE)
  file.remove(built)
}

# What 'R CMD INSTALL' needs in its environment under that version of R,
# beyond what it has. On Windows there is no Rtools left for an R older
# than 4.2, and Rtools42 builds for one once BINPREF says where its
# compilers are. A later R finds its own Rtools, and must not be given
# these: it would link with the tools of one and the libraries of another.
install_environment <- function(version) {
  if (.Platform$OS.type != "windows" || numeric_version(version) >= "4.2.0")
    return(character())

  rtools <- Sys.getenv("RTOOLS42_HOME", "C:/rtools42")
  compilers <- file.path(rtools, "x86_64-w64-mingw32.static.posix", "bin")
  if (!dir.exists(compilers))
    stop("R ", version, " needs Rtools42 to build with, and there is none at ", rtools, "; set RTOOLS42_HOME")

  tools <- normalizePath(c(compilers, file.path(rtools, "usr", "bin")), winslash = "\\")
  c(
    BINPREF = paste0(chartr("\\", "/", compilers), "/"),
    PATH = paste(c(tools, Sys.getenv("PATH")), collapse = ";")
  )
}

install_under <- function(home, version, sources, lib, log) {
  dir.create(lib)

  old <- set_environment(c(home_environment(home), install_environment(version)))
  on.exit(set_environment(old))

  args <- c("CMD", "INSTALL", "--no-multiarch", paste0("--library=", shQuote(lib)), shQuote(sources))
  status <- system2(r_program(home, "R"), args, stdout = log, stderr = log)
  if (status != 0L) {
    writeLines(utils::tail(readLines(log, warn = FALSE), 30L))
    stop("cannot install the package for the R at ", home, "; see ", log)
  }
}

# Finish each phase before starting the next: every file must have been
# written by the time the first reader starts.
for_each_r <- function(rs, f) {
  cores <- if (.Platform$OS.type == "windows") 1L else as.integer(Sys.getenv("MC_CORES", "1"))
  indices <- seq_len(nrow(rs))
  done <- parallel::mclapply(indices, function(k) {
    f(k)
    TRUE
  }, mc.cores = cores, mc.preschedule = FALSE)

  # mclapply returns errors from workers as values.
  for (k in indices) {
    if (!isTRUE(done[[k]]))
      stop("worker for R ", rs$label[[k]], " failed:\n", done[[k]])
  }
}

# One row for each R: its home, a label that no other R has, and its library.
set_up <- function(homes, versions, root, work) {
  rs <- data.frame(
    home = homes,
    label = make.unique(versions, sep = "-"),
    stringsAsFactors = FALSE
  )
  rs$lib <- file.path(work, paste0("lib-", rs$label))

  for_each_r(rs, function(k) {
    message("installing for R ", rs$label[[k]])

    sources <- file.path(work, paste0("source-", rs$label[[k]]))
    copy_sources(root, sources)
    install_under(
      rs$home[[k]],
      versions[[k]],
      sources,
      rs$lib[[k]],
      file.path(work, paste0("install-", rs$label[[k]], ".log"))
    )
  })

  rs
}

# What every reader found, with a row that says so for each file that a
# reader did not get to, and for each mode that a writer left out.
collect_results <- function(rs, files, results) {
  columns <- c("reader", "writer", "name", "mode", "problem")

  found <- data.frame(matrix(character(), 0L, length(columns)), stringsAsFactors = FALSE)
  # A reader can stop before it creates its file or writes the first line.
  for (file in results[which(file.size(results) > 0)]) {
    rows <- utils::read.delim(file, header = FALSE, quote = "", colClasses = "character", na.strings = character())
    found <- rbind(found, rows)
  }
  names(found) <- columns

  parts <- strsplit(sub("[.]rwsw?$", "", list.files(files, pattern = "[.]rwsw?$")), "__", fixed = TRUE)
  written <- data.frame(
    writer = vapply(parts, `[[`, character(1), 1L),
    name = vapply(parts, `[[`, character(1), 2L),
    mode = vapply(parts, `[[`, character(1), 3L),
    stringsAsFactors = FALSE
  )

  expected <- merge(unique(written[c("writer", "name")]), data.frame(mode = modes, stringsAsFactors = FALSE))
  expected <- merge(data.frame(reader = rs$label, stringsAsFactors = FALSE), expected)
  all <- merge(expected, found, all.x = TRUE)
  all$problem[is.na(all$problem)] <- "not read: the reader stopped before it"

  wrote <- paste(all$writer, all$name, all$mode, sep = "__") %in% paste(written$writer, written$name, written$mode, sep = "__")
  all$problem[!wrote] <- "not written"

  all
}

report <- function(rs, all) {
  failed <- all[all$problem != "", ]

  counts <- matrix(
    "ok",
    nrow(rs),
    nrow(rs),
    dimnames = list(paste("written by", rs$label), paste("read by", rs$label))
  )
  for (k in seq_len(nrow(failed))) {
    cell <- cbind(match(failed$writer[[k]], rs$label), match(failed$reader[[k]], rs$label))
    counts[cell] <- if (counts[cell] == "ok") "1" else as.character(as.integer(counts[cell]) + 1L)
  }

  cat(
    sprintf(
      "\n%d files for each writer, in the modes %s; a number is how many of them failed\n\n",
      nrow(all) / nrow(rs)^2,
      paste(modes, collapse = ", ")
    )
  )
  print(noquote(counts))

  if (nrow(failed) > 0L) {
    cat("\n")
    cat(
      sprintf(
        "read by %s, written by %s: %s (compress = \"%s\"): %s\n",
        failed$reader,
        failed$writer,
        failed$name,
        failed$mode,
        failed$problem
      ),
      sep = ""
    )
  }

  nrow(failed) == 0L
}

drive <- function(homes) {
  root <- dirname(dirname(this_script()))

  # This R set these for itself, and an R that is started from here would
  # take them for its own, and look for packages in the library of another
  # version.
  Sys.unsetenv(c("R_LIBS_USER", "R_LIBS_SITE"))

  # before there is anything to leave behind if one of them is not usable
  versions <- vapply(homes, describe_r, character(1))

  # beside this session's temporary directory, which R removes when it ends
  work <- tempfile("rws-cross-version-", tmpdir = dirname(tempdir()))
  dir.create(work)
  message("working in ", work)

  # A profile is for its owner's sessions. One that loads a package stops
  # 'R CMD INSTALL' under an R whose library does not have that package.
  profile <- file.path(work, "no-profile.R")
  file.create(profile)
  Sys.setenv(R_PROFILE_USER = profile)

  files <- file.path(work, "files")
  dir.create(files)

  rs <- set_up(homes, versions, root, work)

  for_each_r(rs, function(k) {
    message("writing under R ", rs$label[[k]])
    result <- run_under(rs$home[[k]], c("--write", rs$label[[k]], rs$lib[[k]], files))
    if (result$status != 0L)
      stop("writing failed under R ", rs$label[[k]], ":\n", paste(result$output, collapse = "\n"))
  })

  # Each reader appends to its own file, including when another crashes.
  results <- file.path(work, paste0("results-", rs$label, ".tsv"))
  for_each_r(rs, function(k) {
    message("reading under R ", rs$label[[k]])
    result <- run_under(rs$home[[k]], c("--read", rs$label[[k]], rs$lib[[k]], files, results[[k]]))
    if (result$status != 0L)
      message("reading stopped under R ", rs$label[[k]], ":\n", paste(utils::tail(result$output, 10L), collapse = "\n"))
  })

  ok <- report(rs, collect_results(rs, files, results))
  if (ok)
    unlink(work, recursive = TRUE)
  else
    cat("\nthe files are in ", work, "\n", sep = "")

  ok
}

main <- function(args) {
  if (length(args) == 0L)
    stop("usage: Rscript tools/cross-version.R <R home> <R home> ...")

  if (args[[1]] == "--describe") {
    cat("rws-cross-version", as.character(getRversion()), normalizePath(R.home()), sep = "\t")
    cat("\n")
    return(invisible())
  }

  if (args[[1]] == "--write")
    return(invisible(write_files(args[[2]], args[[3]], args[[4]])))

  if (args[[1]] == "--read")
    return(invisible(read_files(args[[2]], args[[3]], args[[4]], args[[5]])))

  # one R can be named twice: rig has a link to the default version
  # beside the versions themselves
  if (!drive(unique(normalizePath(args, mustWork = TRUE))))
    quit(status = 1L)
}

if (sys.nframe() == 0L)
  main(commandArgs(trailingOnly = TRUE))
