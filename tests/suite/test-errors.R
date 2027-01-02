test_that("arguments are checked", {
  expect_error(rws_save(1, globalenv()), "single string")
  expect_error(rws_save(c("a", "b"), globalenv()), "single string")
  expect_error(rws_load(NA_character_), "single string")
  expect_error(rws_save(tempfile(), list()), "environment")
  expect_error(rws_load(tempfile(), "a"), "environment")
  expect_error(rws_unserialize("a"), "raw vector")

  file <- tempfile()
  on.exit(unlink(file))
  for (invalid in list(NULL, NA, 0, "TRUE", logical(), c(TRUE, FALSE))) {
    write <- "'wrap' must be TRUE or FALSE"
    read <- "'unwrap' must be TRUE or FALSE"
    expect_error(rws_save(file, new.env(), wrap = invalid), write)
    expect_error(rws_write(1, file, wrap = invalid), write)
    expect_error(rws_serialize(1, wrap = invalid), write)
    expect_error(rws_load(file, new.env(), unwrap = invalid), read)
    expect_error(rws_read(file, unwrap = invalid), read)
    expect_error(rws_unserialize(raw(), unwrap = invalid), read)
  }
  expect_false(file.exists(file))
})

test_that("files that cannot be opened are reported", {
  missing <- file.path(tempfile(), "missing.rws")
  expect_error(rws_load(missing, new.env()), "cannot open")
  expect_error(rws_read(missing), "cannot open")
  expect_error(rws_save(missing, new.env()), "cannot open")
  expect_error(rws_write(1, missing), "cannot open")
})

test_that("a write never uses or removes another writer's temporary file", {
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  file <- file.path(dir, "object.rws")
  temp <- sprintf("%s.%d.0.tmp", file, Sys.getpid())
  writeLines("other writer", temp)

  for (compress in c(FALSE, TRUE)) {
    rws_write("after", file, compress)
    expect_identical(rws_read(file), "after")
    expect_identical(readLines(temp), "other writer")
    expect_setequal(list.files(dir), basename(c(file, temp)))
  }
})

test_that("saving over a file respects its permissions", {
  skip_if(.Platform$OS.type == "windows")
  dir <- tempfile()
  dir.create(dir)
  file <- file.path(dir, "private.rws")
  mask <- Sys.umask("022")
  on.exit({
    Sys.umask(mask)
    unlink(dir, recursive = TRUE)
  })

  # Use a reference file in the same directory so that any default
  # ACL applies to both files, along with the current umask.
  reference <- file.path(dir, "reference")
  stopifnot(file.create(reference))
  rws_write("before", file)
  expect_identical(file.info(file)$mode, file.info(reference)$mode)
  unlink(reference)
  Sys.chmod(file, "600")
  rws_save(file, list2env(list(x = 1)))
  expect_identical(format(file.info(file)$mode), "600")

  # The umask applies to a new file, even when updating would keep
  # permissions that it would otherwise remove.
  Sys.chmod(file, "640")
  Sys.umask("077")
  rws_write("after", file)
  expect_identical(format(file.info(file)$mode), "640")
  fresh <- file.path(dir, "new.rws")
  stopifnot(file.create(reference))
  rws_write(1, fresh)
  expect_identical(file.info(fresh)$mode, file.info(reference)$mode)
  unlink(reference)

  Sys.chmod(file, "751", use_umask = FALSE)
  rws_write("after", file)
  expect_identical(format(file.info(file)$mode), "751")

  # The owner may have no write permission when the other classes do.
  Sys.chmod(file, "466", use_umask = FALSE)
  if (file.access(file, 2L) != 0L) {
    expect_error(rws_write("replaced", file), "cannot open")
    expect_identical(format(file.info(file)$mode), "466")
  }
  Sys.chmod(file, "444", use_umask = FALSE)
  expect_error(rws_write("replaced", file), "cannot open")
  expect_identical(rws_read(file), "after")
  expect_identical(format(file.info(file)$mode), "444")
  expect_setequal(list.files(dir), basename(c(file, fresh)))
})

test_that("a save through symbolic links replaces the target and keeps the links", {
  skip_if(.Platform$OS.type == "windows")
  dir <- tempfile()
  links <- file.path(dir, "links")
  dir.create(links, recursive = TRUE)
  on.exit(unlink(dir, recursive = TRUE))
  real <- file.path(dir, "real.rws")
  link <- file.path(links, "relative.rws")
  via <- file.path(dir, "absolute.rws")
  rws_write("before", real)
  Sys.chmod(real, "600")
  skip_if_not(file.symlink("../real.rws", link))
  skip_if_not(file.symlink(link, via))

  rws_write("after", via)
  expect_identical(Sys.readlink(via), link)
  expect_identical(Sys.readlink(link), "../real.rws")
  expect_identical(rws_read(real), "after")
  expect_identical(format(file.info(real)$mode), "600")

  Sys.chmod(real, "444", use_umask = FALSE)
  message <- signalled(rws_write(3, via), "error")
  expect_true(grepl(via, message, fixed = TRUE))

  # A link to a file that does not exist yet still names its target.
  unlink(real)
  rws_save(link, list2env(list(x = 2)))
  expect_identical(Sys.readlink(link), "../real.rws")
  target <- new.env()
  rws_load(real, target)
  expect_identical(target$x, 2)
  expect_identical(list.files(links), "relative.rws")

  # A cycle must fail without replacing either link.
  unlink(real)
  skip_if_not(file.symlink("absolute.rws", real))
  expect_error(rws_write(3, via), "cannot open")
  expect_identical(Sys.readlink(real), "absolute.rws")
  expect_identical(Sys.readlink(via), link)
  expect_identical(Sys.readlink(link), "../real.rws")
})

test_that("a wrapper cannot redirect a replacement or its cleanup through a directory link", {
  skip_if(.Platform$OS.type == "windows")
  dir <- tempfile()
  a <- file.path(dir, "a")
  b <- file.path(dir, "b")
  dir.create(a, recursive = TRUE)
  dir.create(b)
  on.exit(unlink(dir, recursive = TRUE))
  path <- file.path(dir, "link")
  via <- file.path(dir, "via")
  skip_if_not(file.symlink("link/object", via))
  skip_if_not(file.symlink(a, path))
  wrap <- function(x) {
    unlink(path)
    stopifnot(file.symlink(b, path))
    if (fail)
      stop("wrapper failed")
    unclass(x)
  }
  set_wrapper("move_directory_link", wrap, identity)
  x <- structure(42, class = "move_directory_link")
  temp <- file.path(b, sprintf("object.%d.0.tmp", Sys.getpid()))
  for (fail in c(TRUE, FALSE)) {
    unlink(path)
    stopifnot(file.symlink(a, path))
    rws_write(1, file.path(a, "object"))
    rws_write(2, file.path(b, "object"))
    writeLines("other writer", temp)
    if (fail)
      expect_error(rws_write(x, via), "wrapper failed")
    else
      rws_write(x, via)
    expect_identical(rws_read(file.path(a, "object")), if (fail) 1 else 42)
    expect_identical(list.files(a), "object")
    expect_identical(rws_read(file.path(b, "object")), 2)
    expect_identical(readLines(temp), "other writer")
  }
})

test_that("a save respects permissions changed by a wrapper", {
  skip_if(.Platform$OS.type == "windows")
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  file <- file.path(dir, "object.rws")
  wrap <- function(x) {
    Sys.chmod(file, mode, use_umask = FALSE)
    unclass(x)
  }
  set_wrapper("change_mode", wrap, identity)
  x <- structure(1, class = "change_mode")
  rws_write(0, file)
  Sys.chmod(file, "644", use_umask = FALSE)
  mode <- "600"
  rws_write(x, file)
  expect_identical(format(file.info(file)$mode), mode)
  mode <- "444"
  expect_error(rws_write(structure(2, class = "change_mode"), file), "cannot open")
  expect_identical(rws_read(file), 1)
  expect_identical(format(file.info(file)$mode), mode)
  expect_identical(list.files(dir), "object.rws")
})

test_that("a save cannot replace a Linux descriptor link or its displayed pathname", {
  skip_if_not(identical(unname(Sys.info()["sysname"]), "Linux"))
  skip_if_not(dir.exists("/proc/self/fd"))
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  path <- file.path(dir, "object")
  rws_write(1, path)
  con <- file(path, "rb")
  on.exit(close(con), add = TRUE, after = FALSE)
  entries <- list.files("/proc/self/fd", full.names = TRUE)
  fd <- entries[which(Sys.readlink(entries) == normalizePath(path))]
  skip_if_not(length(fd) == 1L)
  link <- file.path(dir, "link")
  skip_if_not(file.symlink(fd, link))
  expect_error(rws_write(2, fd), "cannot open")
  expect_identical(rws_read(path), 1)

  unlink(path)
  displayed <- paste0(path, " (deleted)")
  rws_write(3, displayed)
  expect_error(rws_write(4, link), "cannot open")
  expect_identical(rws_read(displayed), 3)
  expect_identical(rws_read(fd), 1)
})

test_that("a save leaves a named pipe alone", {
  skip_if(.Platform$OS.type == "windows")
  mkfifo <- Sys.which("mkfifo")
  skip_if_not(nzchar(mkfifo))
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  pipe <- file.path(dir, "pipe")
  link <- file.path(dir, "link")
  skip_if_not(system2(mkfifo, shQuote(pipe)) == 0)
  skip_if_not(file.symlink("pipe", link))
  expect_error(rws_write(1, pipe), "cannot open")
  expect_error(rws_write(2, link), "cannot open")
  expect_identical(Sys.readlink(link), "pipe")
  expect_identical(list.files(dir), c("link", "pipe"))
})

test_that("a failed replacement leaves the destination intact and removes the temporary file", {
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  target <- file.path(dir, "existing")
  file <- file.path(target, "object.rws")

  # a directory that is there before the wrapper is refused before it runs
  wrap <- function(x) {
    dir.create(target)
    rws_write("before", file)
    unclass(x)
  }
  set_wrapper("makes_directory", wrap, identity)

  for (compress in c(FALSE, TRUE)) {
    x <- structure(42, class = "makes_directory")
    expect_error(rws_write(x, target, compress), "cannot move '.*' to '.*': .")
    expect_identical(list.files(dir), "existing")
    expect_identical(rws_read(file), "before")
    unlink(target, recursive = TRUE)
  }
})

test_that("an empty path and a directory are refused before anything is written", {
  old <- getwd()
  dir <- tempfile()
  dir.create(dir)
  on.exit({
    setwd(old)
    unlink(dir, recursive = TRUE)
  })
  setwd(dir)
  dir.create("existing")

  wrapped <- FALSE
  wrap <- function(x) {
    wrapped <<- TRUE
    unclass(x)
  }
  set_wrapper("notes_writing", wrap, identity)
  x <- structure(42, class = "notes_writing")
  env <- list2env(list(x = x), parent = emptyenv())

  paths <- c("", ".", "existing", "existing/", file.path(dir, "existing"))
  if (.Platform$OS.type != "windows" && file.symlink("existing", "link"))
    paths <- c(paths, "link", "link/")
  files <- list.files(all.files = TRUE)
  for (path in paths) {
    for (compress in c(FALSE, TRUE)) {
      error <- tryCatch(rws_write(x, path, compress), error = identity)
      expect_true(inherits(error, "rws_io_error"))
      expect_true(startsWith(conditionMessage(error), sprintf("rws: cannot open '%s' for writing: ", path)))
      expect_error(rws_save(path, env, compress), "cannot open '.*' for writing: .")
    }
  }
  expect_false(wrapped)
  expect_identical(list.files(all.files = TRUE), files)
  expect_identical(list.files("existing"), character())
})

test_that("a program that a wrapper starts does not get the files that are open", {
  windows <- .Platform$OS.type == "windows"
  skip_if_not(windows || dir.exists("/dev/fd"), "the system does not list what a program has open")
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  file <- file.path(dir, "file")

  # Windows does not move a file that another program has open. Each of
  # these programs has a file for as long as it runs, and ends when the
  # test removes it.
  script <- file.path(dir, "script.R")
  writeLines(c(
    "running <- commandArgs(TRUE)",
    "file.create(running)",
    "until <- Sys.time() + 120",
    "while (file.exists(running) && Sys.time() < until)",
    "  Sys.sleep(0.1)",
    "unlink(running)"
  ), script)
  running <- character()
  counts <- integer()
  start <- function() {
    if (windows) {
      running <<- c(running, file.path(dir, paste0("running-", length(running))))
      args <- c("--vanilla", shQuote(c(script, running[length(running)])))
      system2(file.path(R.home("bin"), "Rscript"), args, stdout = FALSE, stderr = FALSE, wait = FALSE)
    } else {
      counts <<- c(counts, length(system("ls /dev/fd", intern = TRUE)))
    }
  }
  start()
  wrap <- function(x) {
    start()
    unclass(x)
  }
  unwrap <- function(x) {
    start()
    x
  }
  set_wrapper("starts_program", wrap, unwrap)

  for (compress in c(FALSE, TRUE)) {
    rws_write(structure(42, class = "starts_program"), file, compress)
    expect_identical(rws_read(file), 42)
    rws_write(1, file)
  }

  if (windows) {
    until <- Sys.time() + 60
    while (!all(file.exists(running)) && Sys.time() < until)
      Sys.sleep(0.1)
    expect_identical(file.exists(running), rep(TRUE, 5L))
  } else {
    expect_identical(counts, rep(counts[1L], 5L))
  }
})

test_that("a directory that cannot be synced leaves the previous file intact", {
  skip_if(.Platform$OS.type == "windows")
  dir <- tempfile()
  dir.create(dir)
  on.exit({
    Sys.chmod(dir, "700")
    unlink(dir, recursive = TRUE)
  })
  file <- file.path(dir, "object.rws")
  rws_write("before", file)
  Sys.chmod(dir, "300")
  skip_if(file.access(dir, 4L) == 0L, "directory is still readable")
  Sys.chmod(dir, "700")

  wrap <- function(x) {
    Sys.chmod(dir, "300")
    unclass(x)
  }
  set_wrapper("remove_directory_read", wrap, identity)

  for (compress in c(FALSE, TRUE)) {
    Sys.chmod(dir, "700")
    x <- structure("after", class = "remove_directory_read")
    expect_error(rws_write(x, file, compress), "cannot sync directory")
    expect_identical(rws_read(file), "before")
  }
  Sys.chmod(dir, "700")
  expect_identical(list.files(dir), "object.rws")
})

test_that("a file with the longest name there can be is written and replaced", {
  old <- getwd()
  dir <- tempfile()
  dir.create(dir)
  on.exit({
    setwd(old)
    unlink(dir, recursive = TRUE)
  })

  # No suffix fits after a name of 255 bytes, the limit of most file
  # systems. Windows before R 4.3 has no path that long to begin with.
  name <- strrep("n", 255L)
  file <- file.path(dir, name)
  skip_if_not(suppressWarnings(file.create(file)), "no file can have a name of 255 bytes here")
  unlink(file)

  # with a directory ahead of the name, in each spelling, and without one
  paths <- c(file, name)
  if (.Platform$OS.type == "windows")
    paths <- c(paths, chartr("/", "\\", file))
  setwd(dir)

  value <- 0
  for (path in paths) {
    for (compress in c(FALSE, TRUE)) {
      value <- value + 1
      rws_write(value, path, compress)
      expect_identical(rws_read(path), value)
      expect_identical(list.files(dir), name)
    }
  }

  env <- new.env(parent = emptyenv())
  env$x <- "workspace"
  rws_save(file, env)
  into <- new.env(parent = emptyenv())
  rws_load(file, into)
  expect_identical(into$x, "workspace")
  expect_identical(list.files(dir), name)

  # the short name is taken by another writer
  temp <- file.path(dir, sprintf("rws.%d.0.tmp", Sys.getpid()))
  writeLines("other writer", temp)
  rws_write("after", file)
  expect_identical(rws_read(file), "after")
  expect_identical(readLines(temp), "other writer")
  expect_setequal(list.files(dir), c(name, basename(temp)))
  unlink(c(file, temp))

  # a replacement that fails removes the temporary file of either name
  wrap <- function(x) {
    dir.create(file)
    unclass(x)
  }
  set_wrapper("makes_directory", wrap, identity)
  expect_error(rws_write(structure(42, class = "makes_directory"), file), "cannot move")
  expect_identical(list.files(dir), name)
})

test_that("a relative destination need not fit in an absolute path", {
  skip_if(.Platform$OS.type == "windows")
  old <- getwd()
  dir <- tempfile()
  dir.create(dir)
  on.exit({
    setwd(old)
    unlink(dir, recursive = TRUE)
  })

  # Approach the 1024-byte limit on macOS, leaving the directory
  # itself short enough for setwd() and cleanup.
  deep <- dir
  while (nchar(deep, "bytes") < 850L) {
    deep <- file.path(deep, strrep("d", 80L))
    skip_if_not(dir.create(deep))
  }
  setwd(deep)
  file <- strrep("n", 200L)
  skip_if_not(file.create(file))
  on.exit(unlink(file), add = TRUE, after = FALSE)

  rws_write(42, file)
  expect_identical(rws_read(file), 42)

  # The link's own path fits, but spelling out its target need not.
  link <- file.path(deep, "link")
  skip_if_not(file.symlink(file, link))
  skip_if_not(file.exists(link))
  rws_write(43, link)
  expect_identical(rws_read(file), 43)
  expect_identical(Sys.readlink(link), file)
})

test_that("a directory link counts towards the system's link limit", {
  skip_if_not(identical(unname(Sys.info()["sysname"]), "Linux"))
  dir <- tempfile()
  files <- file.path(dir, "files")
  via <- file.path(dir, "via")
  dir.create(files, recursive = TRUE)
  on.exit(unlink(dir, recursive = TRUE))
  skip_if_not(file.symlink(files, via))
  real <- file.path(files, "0")
  rws_write(1, real)
  for (i in 1:40)
    stopifnot(file.symlink(as.character(i - 1L), file.path(files, i)))
  link <- file.path(via, "40")
  skip_if(file.exists(link))
  expect_error(rws_write(2, link), "cannot open")
  expect_identical(rws_read(real), 1)
})

test_that("a workspace and an object are not confused", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))

  rws_write(1, file)
  expect_error(rws_load(file, new.env()), "single object")

  rws_save(file, new.env(parent = emptyenv()))
  expect_error(rws_read(file), "workspace")
})

test_that("input that rws did not write is rejected", {
  expect_error(rws_unserialize(raw()), "corrupt or truncated")
  expect_error(rws_unserialize(as.raw(1:100)), "not written by rws")
  expect_error(rws_unserialize(serialize(1, NULL)), "not written by rws")

  bytes <- rws_serialize(1)
  bytes[[10]] <- as.raw(99)
  expect_error(rws_unserialize(bytes), "format version")
})

test_that("an integer that does not fit in 64 bits is rejected", {
  bytes <- rws_serialize(c(1, 2), compress = FALSE)
  header <- file_header(bytes)
  tag <- bytes[[length(header) + 1L]]

  # the length of a vector in ten bytes, the last of which has one bit
  # left to give
  nine <- as.raw(rep(0xff, 9))
  expect_error(rws_unserialize(with_digest(c(header, tag, nine, as.raw(0x02), raw(16)))), "overlong integer")
  expect_error(rws_unserialize(with_digest(c(header, tag, nine, as.raw(0x7e), raw(16)))), "overlong integer")
  expect_error(rws_unserialize(with_digest(c(header, tag, nine, as.raw(0x81), raw(16)))), "overlong integer")
  expect_error(rws_unserialize(with_digest(c(header, tag, nine, as.raw(0x01), raw(16)))), "length exceeds input size")

  # and the size of a block
  header <- file_header(rws_serialize(c(1, 2), compress = TRUE))
  expect_error(rws_unserialize(with_digest(c(header, nine, as.raw(0x02), raw(16)))), "overlong integer")
  expect_error(rws_unserialize(with_digest(c(header, nine, as.raw(0x01), raw(16)))), "invalid block size")
})

test_that("promises and lists that make no sense are rejected", {
  header <- file_header(rws_serialize(1, compress = FALSE))
  item <- function(...) with_digest(c(header, as.raw(c(...)), as.raw(0x1f)))

  # A promise with its value after its code, which is read. What R makes
  # of a promise that is not in an environment depends on its version.
  expect_error(rws_unserialize(item(0x9c, 0x01, 0x00, 0x00)), NA)

  # An evaluation state without its feature bit, and an environment
  # that only a promise with a value says it has.
  expect_error(rws_unserialize(item(0x9c, 0x04, 0x00, 0x00)), "invalid promise flags")
  expect_error(rws_unserialize(item(0x9c, 0x02, 0x00, 0x05)), "invalid promise flags")

  # A promise with its value cannot still be under evaluation or
  # interrupted. R knows only two nonzero states.
  header <- set_features(header, "promise_state")
  for (flags in c(0x05, 0x09, 0x0c, 0x10))
    expect_error(rws_unserialize(item(0x9c, flags, 0x00, 0x05)), "invalid promise flags")
  header <- set_features(header, "promise_state", value = FALSE)

  # A promise without a value, to be evaluated in the missing argument or
  # in NULL, and one with a value that still has NULL to be evaluated in.
  expect_error(rws_unserialize(item(0x9c, 0x00, 0x00, 0x02)), "invalid promise environment")
  expect_error(rws_unserialize(item(0x9c, 0x00, 0x00, 0x00)), "invalid promise environment")
  expect_error(rws_unserialize(item(0x9c, 0x03, 0x00, 0x00, 0x00)), "invalid promise environment")

  # a list of one cell: a kind of list that there is not, and a kind
  # of cell that there is not
  expect_identical(rws_unserialize(item(0x13, 0x01, 0x00, 0x00, 0x00, 0x00)), pairlist(NULL))
  expect_error(rws_unserialize(item(0x13, 0x01, 0x04, 0x00, 0x00, 0x00)), "invalid pairlist shape")
  expect_error(rws_unserialize(item(0x13, 0x01, 0x02, 0x02, 0x00, 0x00, 0x00)), "invalid pairlist shape")
  expect_error(rws_unserialize(item(0x13, 0x01, 0x02, 0x04, 0x00, 0x00, 0x00)), "invalid pairlist shape")
})

test_that("a name that is bound twice does not have reading run a function", {
  # without source references, which would have the names in them again
  run <- as.function(alist(value = , stop("a function that was read has been run")), envir = globalenv())

  # An active binding and an ordinary one, in a hashed and in an unhashed
  # frame. Which of the two is written first depends on their names in the
  # one and on the order they were made in in the other, so each has
  # either name and is made first or last.
  cases <- expand.grid(
    active = c("rwsBoundA", "rwsBoundB"),
    active_first = c(TRUE, FALSE),
    hash = c(TRUE, FALSE),
    stringsAsFactors = FALSE
  )
  read_first <- character()

  for (i in seq_len(nrow(cases))) {
    active <- cases$active[[i]]
    ordinary <- setdiff(c("rwsBoundA", "rwsBoundB"), active)

    env <- new.env(hash = cases$hash[[i]], parent = emptyenv())
    if (cases$active_first[[i]])
      makeActiveBinding(active, run, env)
    assign(ordinary, 1, env)
    if (!cases$active_first[[i]])
      makeActiveBinding(active, run, env)

    bytes <- rws_serialize(env, compress = FALSE)
    at <- c(
      active = grepRaw(active, bytes, fixed = TRUE, all = TRUE),
      ordinary = grepRaw(ordinary, bytes, fixed = TRUE, all = TRUE)
    )
    expect_length(at, 2L)
    first <- names(which.min(at))
    read_first <- c(read_first, paste(first, if (cases$hash[[i]]) "hashed" else "unhashed"))

    # both names become the first one
    bytes[at + 8L] <- charToRaw("A")
    expect_error(out <- rws_unserialize(redigest(bytes)), NA)
    expect_identical(ls(out), "rwsBoundA")

    # the binding that is read last is the one that the name has
    expect_identical(bindingIsActive("rwsBoundA", out), first == "ordinary")
    if (first == "active")
      expect_identical(out$rwsBoundA, 1)
  }

  expect_setequal(read_first, c("active hashed", "ordinary hashed", "active unhashed", "ordinary unhashed"))
})

test_that("a vector cannot contain itself through its elements or attributes", {
  header <- file_header(rws_serialize(NULL, "none"))
  item <- function(...) with_digest(c(header, as.raw(c(..., 0x1f))))

  # The outer object has id zero. Neither an ordinary reference nor
  # a copy sharing its data can be one of its own elements.
  expect_error(rws_unserialize(item(0x91, 1, 0x01, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x91, 1, 0x1b, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x92, 1, 0x11, 1, 0x01, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x91, 1, 0x91, 1, 0x01, 0)), "object contains itself")

  # A shared empty list or integer vector with an attribute named a.
  for (tag in c(0xb1, 0xac))
    expect_error(rws_unserialize(item(tag, 0, 0x89, 0x0a, 0x61, 0x01, 0, 0)), "object contains itself")

  # The second vector (id one) shares data with the first (id zero).
  # Its attribute can refer to the first vector or another completed id.
  shared <- function(id) item(0x11, 2, 0x8c, 0, 0xbb, 0, 0x89, 0x0a, 0x61, 0x01, id, 0)
  expect_error(rws_unserialize(shared(1)), "object contains itself")
  expect_identical(rws_unserialize(shared(0)), list(integer(), structure(integer(), a = integer())))

  # Returning through an environment is legitimate, as is a reference
  # to a list whose elements and attributes have already been read.
  env <- new.env(parent = emptyenv())
  x <- list(env, NULL)
  env$x <- x
  out <- roundtrip(list(x, x))
  expect_true(same_object(out[[1]], out[[2]]))
  expect_true(same_object(out[[1]], out[[1]][[1]]$x))

  # Replace the trailing NULL with a direct reference to the list.
  # The exception for the environment no longer applies to this element.
  bytes <- without_digest(rws_serialize(x, "none"))
  bad <- with_digest(c(bytes[seq_len(length(bytes) - 2L)], as.raw(c(0x01, 0, 0x1f))))
  expect_error(rws_unserialize(bad), "object contains itself")
})

test_that("no other object can contain itself except through an environment", {
  header <- file_header(rws_serialize(NULL, "none"))
  item <- function(...) with_digest(c(header, as.raw(c(..., 0x1f))))
  # An environment whose one binding, x, is the given item.
  env <- function(...) c(0x95, 0x05, 0, 0, 1, 0, 0x89, 0x0a, 0x78, ...)
  # An attribute named a.
  attribute <- function(...) c(0x89, 0x0a, 0x61, ...)

  # A shared S4 object or closure (id zero) with an attribute that is
  # the object itself, or an environment that holds it.
  s4 <- function(...) item(0xf8, attribute(...), 0)
  closure <- function(...) item(0xb4, 0, 0, 0, 0x03, 0, attribute(...), 0)
  expect_error(rws_unserialize(s4(0x01, 0)), "object contains itself")
  expect_error(rws_unserialize(closure(0x01, 0)), "object contains itself")
  out <- rws_unserialize(s4(env(0x01, 0)))
  expect_true(isS4(out) && same_object(attr(out, "a")$x, out))
  out <- rws_unserialize(closure(env(0x01, 0)))
  expect_true(is.function(out) && same_object(attr(out, "a")$x, out))

  # A promise with its value, whose value or attribute is the promise
  # itself; one without, whose code is. Its environment can hold it.
  expect_error(rws_unserialize(item(0x9c, 0x01, 0, 0x01, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0xbc, 0x01, 0, 0, attribute(0x01, 0), 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x9c, 0x00, 0x01, 0, 0x03)), "object contains itself")
  expect_error(rws_unserialize(item(0x9c, 0x00, 0, env(0x01, 0))), NA)

  # A pairlist (id zero) of one cell, or one whose cell is a call, with
  # the pairlist as its value, tag, attribute or tail.
  expect_error(rws_unserialize(item(0x93, 1, 0, 0, 0x01, 0, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x93, 1, 1, 0, 0x01, 0, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x93, 1, 0, 0x01, 0x01, 0, 0, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x93, 1, 0, 0x02, 0, attribute(0x01, 0), 0, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x93, 1, 0, 0, 0, 0x01, 0)), "object contains itself")

  # The second of two runs of cells (id one) holds the first, or is the
  # tail of the second. An element of the first run with an id (one) is
  # complete by then and can be in the second (id two) too, and a list
  # that is complete can be in another list twice.
  expect_error(rws_unserialize(item(0x93, 1, 0, 0, 0, 0x93, 1, 0, 0, 0x01, 0, 0)), "object contains itself")
  expect_error(rws_unserialize(item(0x93, 1, 0, 0, 0, 0x93, 1, 0, 0, 0, 0x01, 1)), "object contains itself")
  out <- rws_unserialize(item(0x93, 1, 0, 0, 0x8c, 0, 0x93, 1, 0, 0, 0x01, 1, 0))
  expect_identical(out, pairlist(integer(), integer()))
  expect_true(same_object(out[[1]], out[[2]]))
  out <- rws_unserialize(item(0x11, 2, 0x93, 1, 0, 0, 0, 0, 0x01, 0))
  expect_identical(out, list(pairlist(NULL), pairlist(NULL)))
  expect_true(same_object(out[[1]], out[[2]]))

  # Through an environment, a pairlist can hold itself.
  out <- rws_unserialize(item(0x93, 1, 0, 0, env(0x01, 0), 0))
  expect_true(same_object(out[[1]]$x, out))

  # A cell tagged a (id one) whose value is a closure with the pairlist
  # being read as its formals. They are a valid list of formals while the
  # closure is made, and could be given any tail after it.
  expect_error(
    rws_unserialize(item(0x93, 1, 0, 0x01, 0x89, 0x0a, 0x61, 0x14, 0, 0x01, 0, 0, 0x03, 0)),
    "object contains itself"
  )

  # What the writer makes of a closure held by an environment in its
  # attributes still reads.
  f <- as.function(alist(NULL), envir = globalenv())
  holder <- new.env(parent = emptyenv())
  attr(f, "holder") <- holder
  holder$f <- f
  out <- roundtrip(f)
  expect_true(same_object(attr(out, "holder")$f, out))
})

test_that("an object read inside an environment cannot then hold what holds it directly", {
  header <- file_header(rws_serialize(NULL, "none"))
  item <- function(...) with_digest(c(header, as.raw(c(..., 0x1f))))
  # An environment whose one binding, x, is the given item.
  env <- function(...) c(0x95, 0x05, 0, 0, 1, 0, 0x89, 0x0a, 0x78, ...)
  # An attribute named a.
  attribute <- function(...) c(0x89, 0x0a, 0x61, ...)
  back <- c(0x01, 0)

  # A list (id zero) of an environment and of the object B (id three) that
  # the environment holds. B refers back to the list, which is legitimate
  # while the environment is between them, but not once B is in the list
  # itself. B is a list, possibly through one without an id; a pairlist
  # through its value, its tail or its second run of cells (id four); a
  # vector, S4 object or closure through an attribute; a promise through
  # its value; or a vector that shares the list's data.
  outside <- function(..., id = 3) item(0x91, 2, env(...), 0x01, id)
  b <- list(
    c(0x91, 1, back),
    c(0x91, 1, 0x11, 1, back),
    c(0x93, 1, 0, 0, back, 0),
    c(0x93, 1, 0, 0, 0, back),
    c(0x93, 1, 0, 0, 0, 0x93, 1, 0, 0, back, 0),
    c(0xac, 0, attribute(back), 0),
    c(0xf8, attribute(back), 0),
    c(0xb4, 0, 0, 0, 0x03, 0, attribute(back), 0),
    c(0x9c, 0x01, 0, back),
    c(0x9b, 0)
  )
  # Or B is a wrapper, through its attribute or the list it wraps; or
  # what R's serialization makes of the list referred to by its hook.
  hooked <- as.integer(serialize(list(new.env()), NULL, refhook = function(x) "0"))
  b <- c(b, list(
    c(0xb9, 0, 0x0c, 0, 0, attribute(back), 0),
    c(0x99, 0, 0x11, 1, back, 0),
    c(0x9a, 1, back, 0, length(hooked), hooked)
  ))
  # An R before 4.4.0 copies lists, so the vector that shares the list's
  # data is refused there before anything else is checked.
  copies_lists <- getRversion() < "4.4.0"
  unwrapped <- "^rws: R [0-9.]+ does not have wrappers for lists, which rws needs for ALTREP wrappers$"
  for (bytes in if (copies_lists) b[-10] else b) {
    expect_error(rws_unserialize(item(0x91, 2, env(bytes), 0)), NA)
    expect_error(rws_unserialize(outside(bytes)), "object contains itself")
  }
  if (copies_lists) {
    expect_error(rws_unserialize(item(0x91, 2, env(b[[10]]), 0)), unwrapped)
    expect_error(rws_unserialize(outside(b[[10]])), unwrapped)
  }
  expect_error(rws_unserialize(outside(b[[5]], id = 4)), "object contains itself")

  # When only the first run of cells (id three) refers back, the second
  # (id four) is a tail that the outer list can share.
  runs <- c(0x93, 1, 0, 0, back, 0x93, 1, 0, 0, 0, 0)
  expect_error(rws_unserialize(outside(runs)), "object contains itself")
  out <- rws_unserialize(outside(runs, id = 4))
  expect_true(same_object(out[[2]], cdr(out[[1]]$x)))
  expect_true(same_object(out[[1]]$x[[1]], out))

  # What B held before an environment of its own still counts after it.
  expect_error(rws_unserialize(outside(c(0x91, 2, back, env(0)))), "object contains itself")
  out <- rws_unserialize(item(0x91, 2, env(b[[13]]), 0))
  expect_true(same_object(out[[1]]$x[[1]], out))

  # A vector that shares the data of B counts as holding what B holds,
  # attributes included. It cannot be in the list itself, nor can the list
  # refer to it where it is read beside B (id four) in the environment, as
  # the vector with id six, or five after B without an attribute. There it
  # is a wrapper around B, unless B is a wrapper itself, or a list under an
  # R before 4.4.0, which copies lists.
  sharing <- function(...) item(0x91, 2, env(...), 0x1b, 3)
  beside <- function(..., after) item(0x91, 2, env(0x91, 2, ..., 0x9b, 4), after)
  attributed <- list(b[[6]], c(0xb1, 1, 0, attribute(back), 0), b[[11]])
  for (bytes in c(b[c(1, 2, if (!copies_lists) 10, 12, 13)], attributed))
    expect_error(rws_unserialize(sharing(bytes)), "object contains itself")
  if (copies_lists)
    expect_error(rws_unserialize(sharing(b[[10]])), unwrapped)
  for (bytes in b[c(1, 12)])
    expect_error(rws_unserialize(beside(bytes, after = c(0x01, 5))), "object contains itself")
  for (bytes in attributed)
    expect_error(rws_unserialize(beside(bytes, after = c(0x01, 6))), "object contains itself")
  for (bytes in attributed[1:2]) {
    pair <- rws_unserialize(beside(bytes, after = 0))[[1]]$x
    if (is.list(pair[[2]]) && getRversion() < "4.4.0")
      expect_null(attributes(pair[[2]]))
    else
      expect_true(same_object(altrep_data1(pair[[2]]), pair[[1]]))
  }

  # The same with a pairlist (id zero) of one cell holding the environment,
  # and B as its tail.
  pairlist <- item(0x93, 1, 0, 0, env(0x93, 1, 0, 0, 0, back), 0x01, 3)
  expect_error(rws_unserialize(pairlist), "object contains itself")

  # A list B (id six) held by an environment in a list C (id three) held
  # by an environment in the outer list, where B holds both lists. C cannot
  # hold B once the inner environment is complete, and neither can the
  # outer list once C and the outer environment are.
  nested <- function(c, after) item(0x91, 2, env(0x91, c, env(0x91, 2, back, 0x01, 3), after))
  expect_error(rws_unserialize(nested(2, c(0x01, 6, 0))), "object contains itself")
  expect_error(rws_unserialize(nested(1, c(0x01, 6))), "object contains itself")
  expect_error(rws_unserialize(nested(1, 0)), NA)

  # The same where B (id six) holds both lists only through a list D (id
  # seven), and where D holds only C, which B can then be outside of.
  through <- function(c, after) item(0x91, 2, env(0x91, c, env(0x91, 1, 0x91, 2, back, 0x01, 3), after))
  expect_error(rws_unserialize(through(2, c(0x01, 6, 0))), "object contains itself")
  expect_error(rws_unserialize(through(1, c(0x01, 6))), "object contains itself")
  out <- rws_unserialize(item(0x91, 2, env(0x91, 1, env(0x91, 1, 0x91, 1, 0x01, 3)), 0x01, 6))
  expect_true(same_object(out[[2]], out[[1]]$x[[1]]$x))
  expect_true(same_object(out[[2]][[1]][[1]], out[[1]]$x))

  # B (id six) refers only to C (id three), which goes on to hold the
  # outer list directly: once C is complete, B leads back through it.
  expect_error(
    rws_unserialize(item(0x91, 2, env(0x91, 2, env(0x91, 1, 0x01, 3), back), 0x01, 6)),
    "object contains itself"
  )
  out <- rws_unserialize(item(0x91, 2, env(0x91, 2, env(0x91, 1, 0x01, 3), 0), 0x01, 6))
  expect_true(same_object(out[[2]], out[[1]]$x[[1]]$x))
  expect_true(same_object(out[[2]][[1]], out[[1]]$x))

  # Two objects far apart (ids six and 107) in a list C (id three): the one
  # holds the outer list, and the other C. C can hold only the first, and
  # the outer list only the second, once C is complete.
  far <- c(0x11, 102, 0x91, 1, back, rep(c(0x8c, 0), 100), 0x91, 1, 0x01, 3)
  apart <- function(c, after) rws_unserialize(item(0x91, 2, env(0x91, 2, env(far), c), after))
  expect_error(apart(c(0x01, 107), 0), "object contains itself")
  expect_error(apart(0, c(0x01, 6)), "object contains itself")
  out <- apart(c(0x01, 6), 0)
  expect_true(same_object(out[[1]]$x[[2]][[1]], out))
  out <- apart(0, c(0x01, 107))
  expect_true(same_object(out[[2]][[1]], out[[1]]$x))

  # What an unwrap method returns can hold what it was given: here a list
  # (id three) of the outer list, under a header that allows the method.
  set_wrapper("rws_held", unclass, function(x) list(x))
  custom_header <- file_header(rws_serialize(structure(1, class = "rws_held"), compress = FALSE))
  held <- c(0x9e, 0x42, as.integer(charToRaw("rws_held")), 0x02, back)
  out <- rws_unserialize(with_digest(c(custom_header, as.raw(c(0x91, 2, env(held), 0, 0x1f)))))
  expect_true(same_object(out[[1]]$x[[1]], out))
  expect_error(
    rws_unserialize(with_digest(c(custom_header, as.raw(c(0x91, 2, env(held), 0x01, 3, 0x1f))))),
    "object contains itself"
  )

  # An external pointer, through what it protects, or a weak reference,
  # through an attribute, is between the outer list and B (id one) as an
  # environment is. The list can hold B twice, unless B also holds the
  # list directly.
  for (via in list(c(0x96, 0, back), c(0xb7, attribute(back), 0))) {
    out <- rws_unserialize(item(0x91, 2, 0x91, 1, via, 0x01, 1))
    expect_true(same_object(out[[1]], out[[2]]))
    expect_error(rws_unserialize(item(0x91, 2, 0x91, 2, via, back, 0x01, 1)), "object contains itself")
  }
  expect_true(same_object(attr(out[[1]][[1]], "a"), out))

  # What R can make of these shapes reads: every cycle passes through an
  # environment. Here B holds the outer list and a list held by the first
  # of its environments, and the second environment holds B as well.
  e1 <- new.env(parent = emptyenv())
  e2 <- new.env(parent = emptyenv())
  e3 <- new.env(parent = emptyenv())
  inner <- list(e2)
  outer <- list(e1, e3)
  b <- list(outer, inner)
  e1$x <- inner
  e2$x <- b
  e3$x <- b
  out <- roundtrip(outer)
  expect_true(same_object(out[[2]]$x, out[[1]]$x[[1]]$x))
  expect_true(same_object(out[[2]]$x[[1]], out))
  expect_true(same_object(out[[2]]$x[[2]], out[[1]]$x))

  # A model refers to itself from the environment of its formula, and
  # its frame holds the same terms.
  fit <- local({
    d <- data.frame(x = 1:4, y = c(1, 3, 2, 4))
    fit <- lm(y ~ x, d)
    fit
  })
  out <- roundtrip(fit)
  expect_true(same_object(environment(out$terms)$fit, out))
  expect_true(same_object(attr(out$model, "terms"), out$terms))

  # A promise refers to the list that holds the environment of the call
  # it was an argument of.
  holder <- new.env(parent = emptyenv())
  x <- list(holder)
  frame <- function(object) {
    force(object)
    environment()
  }
  environment(frame) <- globalenv()
  holder$frame <- frame(x)
  out <- roundtrip(x)
  expect_true(same_object(out[[1]]$frame$object, out))
})

test_that("a reader finds objects that hold an open one as fast whatever their ids are (#725)", {
  # A list (id zero) of an environment, whose x is a list of 'objects' and
  # then of a reference to each that 'holds' the outer list. These have the
  # ids from three. The others are empty vectors, there to use up ids.
  header <- file_header(rws_serialize(NULL, "none"))
  objects <- list(as.raw(c(0x8c, 0)), as.raw(c(0x91, 1, 0x01, 0)))
  stream <- function(holds) with_digest(c(
    header,
    as.raw(c(0x91, 1, 0x95, 0x05, 0, 0, 1, 0, 0x89, 0x0a, 0x78, 0x11, 2)),
    as.raw(0x11), varints(length(holds)), unlist(objects[holds + 1L]),
    as.raw(0x11), varints(sum(holds)), varints(c(rbind(1, which(holds) + 2))),
    as.raw(0x1f)
  ))

  # Some 65,000 objects with ids that a hash table of 2^17 slots has start
  # in the first eighth of them, if it goes by the bits from the 32nd up of
  # an id times 0x9e3779b97f4a7c15. With that table, these took 2.1 s to
  # read, against 0.02 s for as many at random.
  set.seed(725)
  ids <- seq_len(2^19) + 2
  slots <- ((ids * 0x7f4a7c15) %/% 2^32 + ids * (0x9e3779b9 %% 2^17)) %% 2^17
  holds <- slots < 2^14
  crafted <- stream(holds)
  control <- stream(sample(holds))

  times <- replicate(3, c(
    system.time(rws_unserialize(crafted))[["elapsed"]],
    system.time(rws_unserialize(control))[["elapsed"]]
  ))
  expect_lt(min(times[1, ]), max(20 * min(times[2, ]), 1))

  out <- rws_unserialize(crafted)
  x <- out[[1]]$x
  expect_identical(lengths(x[[1]]), as.integer(holds))
  held <- x[[1]][holds]
  expect_true(all(mapply(same_object, x[[2]], held)))
  expect_true(all(vapply(held, function(object) same_object(object[[1]], out), NA)))
})

test_that("attribute names must be symbols and the list must end correctly", {
  header <- file_header(rws_serialize(NULL, compress = "none"))
  # A shared empty integer vector with attributes. Its own ID is zero.
  item <- function(...) with_digest(c(header, as.raw(c(0xac, 0, ..., 0x1f))))
  expect_identical(rws_unserialize(item(0)), integer())
  expect_error(rws_unserialize(item(0x80)), "invalid attribute terminator")
  expect_error(rws_unserialize(item(0x0c, 0, 0, 0)), "invalid attribute name")
  expect_error(rws_unserialize(item(0x01, 0, 0, 0)), "attribute name is not a symbol")
})

test_that("an item has only the flags that a writer gives its kind (#556)", {
  header <- file_header(rws_serialize(NULL, compress = "none"))
  object <- function(...) with_digest(c(header, as.raw(c(...)), as.raw(0x1f)))
  # the only element of a list, for what is not returned on its own
  element <- function(...) object(0x11, 0x01, ...)
  flags <- c(0x20, 0x40, 0x80)

  # NULL, the missing argument, the global, base, empty and root
  # environments, a string, and a reference to a shared empty integer
  # vector, which have no flags
  expect_null(rws_unserialize(object(0x00)))
  expect_identical(rws_unserialize(object(0x11, 0x02, 0x8c, 0x00, 0x01, 0x00)), list(integer(), integer()))
  for (flag in flags) {
    expect_error(rws_unserialize(object(flag)), "invalid item flags")
    for (kind in 0x02:0x06)
      expect_error(rws_unserialize(element(kind + flag)), "invalid item flags")
    expect_error(rws_unserialize(element(0x0a + flag, 0x0a, 0x61)), "invalid item flags")
    expect_error(rws_unserialize(object(0x11, 0x02, 0x8c, 0x00, 0x01 + flag, 0x00)), "invalid item flags")
  }

  # A symbol, namespace, package environment or natively serialized
  # object is shared, and has no other flag.
  expect_identical(rws_unserialize(object(0x89, 0x0a, 0x61)), quote(a))
  for (tag in c(0x09, 0xa9, 0xc9))
    expect_error(rws_unserialize(object(tag, 0x0a, 0x61)), "invalid item flags")
  exact <- list(asNamespace("stats"), as.environment("package:stats"), sum)
  for (x in exact) {
    bytes <- rws_serialize(x, compress = "none")
    at <- length(file_header(bytes)) + 1L
    expect_identical(bytes[at] & as.raw(0xe0), as.raw(0x80))
    expect_identical(rws_unserialize(bytes), x)
    for (tag in c(bytes[at] & as.raw(0x1f), bytes[at] | as.raw(0x20), bytes[at] | as.raw(0x40))) {
      changed <- bytes
      changed[at] <- tag
      expect_error(rws_unserialize(redigest(changed)), "invalid item flags")
    }
  }

  # Every other kind with identity is shared: an environment, an external
  # pointer, a weak reference and a promise (one of NULL to be evaluated
  # in the global environment).
  for (x in list(new.env(), new("externalptr"))) {
    bytes <- rws_serialize(x, compress = "none")
    at <- length(file_header(bytes)) + 1L
    expect_identical(bytes[at] & as.raw(0x80), as.raw(0x80))
    expect_identical(typeof(rws_unserialize(bytes)), typeof(x))
    bytes[at] <- bytes[at] & as.raw(0x7f)
    expect_error(rws_unserialize(redigest(bytes)), "invalid item flags")
  }
  expect_identical(typeof(rws_unserialize(element(0x97))[[1]]), "weakref")
  expect_error(rws_unserialize(element(0x17)), "invalid item flags")
  expect_length(rws_unserialize(element(0x9c, 0x00, 0x00, 0x03)), 1L)
  expect_error(rws_unserialize(element(0x1c, 0x00, 0x00, 0x03)), "invalid item flags")

  # A pairlist's attributes and S4 bit are its cells', in any run of them.
  # Bit 3 of a cell's flags is unassigned. One cell that holds NULL, and
  # then a second run of one.
  cell <- c(0x01, 0x00, 0x00, 0x00)
  expect_identical(rws_unserialize(object(0x13, cell, 0x00)), pairlist(NULL))
  expect_identical(rws_unserialize(object(0x13, cell, 0x13, cell, 0x00)), pairlist(NULL, NULL))
  for (flag in c(0x20, 0x40)) {
    expect_error(rws_unserialize(object(0x13 + flag, cell, 0x00)), "invalid item flags")
    expect_error(rws_unserialize(object(0x13, cell, 0x13 + flag, cell, 0x00)), "invalid item flags")
  }
  expect_error(rws_unserialize(object(0x13, 0x01, 0x00, 0x08, 0x00, 0x00)), "invalid pairlist cell flags")
})

test_that("closure formals must be a pairlist of symbols that ends in NULL", {
  header <- file_header(rws_serialize(NULL, "none"))
  # A closure in the global environment with the body NULL, whose formals
  # are a shared pairlist (id zero) of the given count, shape, cells and
  # tail. Each of 'a' and 'b' is a cell tagged with that symbol, which
  # takes the next id, and has an empty default.
  closure <- function(...) with_digest(c(header, as.raw(c(0x14, 0, 0x93, ..., 0, 0x03, 0x1f))))
  a <- c(0x01, 0x89, 0x0a, 0x61, 0x02)
  b <- c(0x01, 0x89, 0x0a, 0x62, 0x02)
  expect_identical(rws_unserialize(closure(1, 0, a, 0)), as.function(alist(a = , NULL), envir = globalenv()))

  # A tail that is the integer 5, which R_mkClosure() follows into the
  # vector's data. One that is the head of one or two cells, or a second
  # run of cells (id two) that is its own tail, would have it go around
  # the cycle forever; the list is refused before the closure is made.
  expect_error(rws_unserialize(closure(1, 0, a, 0x0c, 1, 5, 0, 0, 0)), "invalid closure formals")
  expect_error(rws_unserialize(closure(1, 0, a, 0x01, 0)), "object contains itself")
  expect_error(rws_unserialize(closure(2, 0, a, b, 0x01, 0)), "object contains itself")
  expect_error(rws_unserialize(closure(1, 0, a, 0x93, 1, 0, b, 0x01, 2)), "object contains itself")

  # a tag that is the integer 5, no tag, and a call cell after the first
  expect_error(rws_unserialize(closure(1, 0, 0x01, 0x0c, 1, 5, 0, 0, 0, 0x02, 0)), "invalid closure formals")
  expect_error(rws_unserialize(closure(1, 0, 0x00, 0x02, 0)), "invalid closure formals")
  expect_error(rws_unserialize(closure(2, 2, 0, 1, a, b, 0)), "invalid closure formals")
})

test_that("non-character and repeated class attributes keep their values and object bit", {
  check <- function(x, object) {
    # R stores the object bit separately. Changing a tag leaves it
    # alone even when the last class would imply a different bit.
    value <- unserialize(rename_tag(serialize(x, NULL), "CLASS", "class"))
    expect_identical(is.object(value), object)
    out <- roundtrip(value)
    expect_identical(is.object(out), object)
    expect_serialized_alike(out, value)
  }

  check(structure(1L, CLASS = 7L), FALSE)
  check(structure(1L, CLASS = "first"), FALSE)
  check(structure(1L, CLASS = 7L, class = "last"), TRUE)

  # In an rws stream without the inversion bit, the last class sets
  # the default. Changing the same tag here leaves the object bit off.
  x <- structure(1L, class = "first", CLASS = 7L)
  check(x, TRUE)
  bytes <- redigest(rename_tag(rws_serialize(x, compress = FALSE), "CLASS", "class"))
  expect_false(is.object(rws_unserialize(bytes)))
})

test_that("the reader rejects attribute and S4 flags on attribute names", {
  check <- function(x, offset, tag) {
    bytes <- rws_serialize(x, compress = "none")
    at <- length(file_header(bytes)) + offset
    expect_identical(bytes[[at]], as.raw(tag))
    expect_true(identical(rws_unserialize(bytes), x, attrib.as.set = FALSE))

    # A valid dim and dimnames pair used to make the reader act on
    # the swap marker (0x20). The slot marker (0x40) was ignored.
    for (flags in as.raw(c(0x20, 0x40, 0x60))) {
      marked <- bytes
      marked[at] <- bytes[at] | flags
      expect_error(rws_unserialize(redigest(marked)), "invalid attribute name")
    }
  }

  # The first name follows the tag, length and one integer. Putting
  # the dim symbol first adds a list header and the five-byte symbol.
  x <- matrix(1L, 1L, 1L, dimnames = list("r", "c"))
  check(x, 7L, 0x89)
  check(list(quote(dim), x), 14L, 0x01)
})

test_that("repeated dimension and dimnames attributes retain their stored order", {
  # R-devel checks each dim on read, so both shapes must fit the data.
  extra <- list(DIM = c(3L, 2L), DIMNAMES = list(c("a", "b"), NULL))
  for (name in names(extra)) {
    x <- matrix(1L, 2L, 3L, dimnames = list(NULL, NULL))
    attr(x, name) <- extra[[name]]
    tag <- chartr("A-Z", "a-z", name)
    bytes <- redigest(rename_tag(rws_serialize(x, compress = "none"), name, tag))
    # attributes() can return the first value twice for a repeated tag.
    # R's serialization records both values in their stored order.
    expected <- unserialize(rename_tag(serialize(x, NULL), name, tag))
    out <- rws_unserialize(bytes)
    expect_identical(names(attributes(out)), c("dim", "dimnames", tag))
    expect_serialized_alike(out, expected)
    expect_serialized_alike(roundtrip(out), out)
  }
})

test_that("an encoding name that is not one is rejected", {
  bytes <- rws_serialize(1)
  rest <- without_digest(bytes)[-seq_along(file_header(bytes))]

  # a header that says a name follows, whatever this session wrote
  header <- bytes[seq_len(writer_end(bytes))]
  header[flags_byte] <- as.raw(bitwOr(as.integer(header[flags_byte]), 0x02L))

  # two names that are names
  expect_identical(rws_unserialize(with_digest(c(header, as.raw(0x05), charToRaw("UTF-8"), rest))), 1)
  expect_identical(rws_unserialize(with_digest(c(header, as.raw(0x06), charToRaw("latin1"), rest))), 1)

  # no name, a name longer than there is room for, and names with a
  # byte that ends them early or is not ASCII
  expect_error(rws_unserialize(with_digest(c(header, as.raw(0x00), rest))), "invalid encoding name")
  expect_error(rws_unserialize(with_digest(c(header, as.raw(0x40), rep(charToRaw("A"), 64), rest))), "invalid encoding name")
  expect_error(rws_unserialize(with_digest(c(header, as.raw(c(0x05, 0x55, 0x54, 0x00, 0x2d, 0x38)), rest))), "invalid encoding name")
  expect_error(rws_unserialize(with_digest(c(header, as.raw(c(0x05, 0x55, 0x54, 0xe9, 0x2d, 0x38)), rest))), "invalid encoding name")

  # a name is printed, in the warning for one that cannot be converted
  # from, so every character of it prints: the first and the last that do
  # are fine, and those on either side of them are not
  named <- function(byte) with_digest(c(header, as.raw(c(0x05, 0x55, 0x54, byte, 0x2d, 0x38)), rest))
  expect_identical(rws_unserialize(named(0x20)), 1)
  expect_identical(rws_unserialize(named(0x7e)), 1)
  for (byte in c(0x01, 0x0a, 0x1b, 0x1f, 0x7f))
    expect_error(rws_unserialize(named(byte)), "invalid encoding name")
})

test_that("flags of closures, environments and wrappers that are not known are rejected", {
  f <- sourceless_fn()
  bytes <- rws_serialize(f, compress = FALSE)
  at <- length(file_header(bytes)) + 2L
  expect_identical(bytes[[at]], as.raw(0x00))

  bytes[[at]] <- as.raw(0x04)
  expect_error(rws_unserialize(redigest(bytes)), "invalid closure flags")

  # after the environment's parent, and a byte that says it is not yet read
  bytes <- rws_serialize(new.env(hash = FALSE, parent = emptyenv()), compress = FALSE)
  at <- length(file_header(bytes)) + 4L
  expect_identical(bytes[at - 2:0], as.raw(c(0x05, 0x00, 0x00)))

  bytes[[at]] <- as.raw(0x04)
  expect_error(rws_unserialize(redigest(bytes)), "invalid environment flags")

  # a vector that is sorted upwards and has no NA
  sorted <- sort(runif(100))
  skip_if_not(is_altrep(sorted))
  bytes <- rws_serialize(sorted, compress = FALSE)
  at <- length(file_header(bytes)) + 2L
  expect_identical(bytes[[at]], as.raw(0x0c))

  # a flag that there is not, and two ways of being sorted that there are not
  for (flags in as.raw(c(0x1c, 0x0e, 0x0f))) {
    corrupt <- bytes
    corrupt[[at]] <- flags
    expect_error(rws_unserialize(redigest(corrupt)), "invalid wrapper flags")
  }
})

test_that("binding flags that make no sense are rejected", {
  e <- new.env(hash = FALSE, parent = emptyenv())
  e$a <- 1
  bytes <- rws_serialize(e, compress = FALSE)

  # the environment, its one binding, and the flags of that: a value
  at <- length(file_header(bytes)) + 6L
  expect_identical(bytes[at - 1:0], as.raw(c(0x01, 0x00)))

  # a value or an active binding that is a missing argument, a value
  # with the environment of a promise, and a flag that there is not
  for (flags in as.raw(c(0x10, 0x14, 0x40, 0x80))) {
    corrupt <- bytes
    corrupt[[at]] <- flags
    expect_error(rws_unserialize(redigest(corrupt)), "invalid binding flags")
  }

  # and a delayed promise with the environment of a forced one
  corrupt <- bytes
  corrupt[[at]] <- as.raw(0x42)
  expect_error(rws_unserialize(redigest(corrupt)), "invalid binding flags")

  # A default must keep the flags of a delayed binding even when its
  # promise is shared. An ordinary binding cannot carry the missing bits.
  delayed <- global_fn(function(a = 1 + 1) environment())()
  copy <- attached_copy(delayed)
  expect_true(same_promise("a", delayed, copy))
  promise <- rws_serialize(delayed, compress = FALSE)
  expect_identical(promise[at - 1:0], as.raw(c(0x01, 0x22)))

  for (missing in as.raw(c(0x02, 0x12))) {
    noted <- promise
    noted[[at]] <- missing
    expect_identical(ls(rws_unserialize(redigest(noted))), "a")
  }

  promise[[at]] <- as.raw(0x32)
  expect_error(rws_unserialize(redigest(promise)), "invalid binding flags")

  # in a workspace, where the binding is then not made
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, e, compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  at <- length(file_header(saved)) + 2L
  expect_identical(saved[at - 1:0], as.raw(c(0x01, 0x00)))

  saved[[at]] <- as.raw(0x80)
  writeBin(saved, file)
  target <- new.env(parent = emptyenv())
  expect_error(rws_load(file, target), "invalid binding flags")
  expect_identical(ls(target, all.names = TRUE), character())

  rws_save(file, delayed, compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  expect_identical(saved[at - 1:0], as.raw(c(0x01, 0x22)))

  saved[[at]] <- as.raw(0x32)
  writeBin(saved, file)
  expect_error(rws_load(file, target), "invalid binding flags")
  expect_identical(ls(target, all.names = TRUE), character())
})

test_that("truncated input is an error", {
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  x <- list(1:10, "a", quote(f(x)), e, sourceless_fn(), 1:3 + 0L, sum)

  # Each cut gets a digest, so that the decoder is what finds it.
  stream <- without_digest(rws_serialize(x, compress = FALSE))
  for (n in seq_len(length(stream) - 1L))
    expect_error(rws_unserialize(with_digest(stream[seq_len(n)])), "rws: |unserialize|ReadItem|read")

  expect_error(rws_unserialize(with_digest(c(stream, as.raw(0)))), "trailing")
})

test_that("a persistent name must give an index and end there", {
  header <- file_header(rws_serialize(NULL, "none"))
  read <- function(name) {
    bytes <- serialize(list(new.env()), NULL, refhook = function(x) name)
    # The two hooks are the global and base environments.
    native <- as.raw(c(0x9a, 2, 0x03, 0x04, 0))
    rws_unserialize(with_digest(c(header, native, varints(length(bytes)), bytes, as.raw(0x1f))))
  }
  expect_identical(read("0"), list(globalenv()))
  expect_identical(read("01"), list(baseenv()))
  for (name in c("", "1x", "2", "18446744073709551616"))
    expect_error(read(name), "invalid persistent name")
})

test_that("a run of short string references stops at an unknown or longer id", {
  for (count in c(128L, 4096L, 4097L, 16384L)) {
    distinct <- sprintf("ref-%d", seq_len(count))
    x <- c(distinct, rep(distinct[[1L]], 64L))
    bytes <- without_digest(rws_serialize(x, compress = FALSE))

    # Replace a one-byte reference in the middle of the run. A fourth
    # byte can still name the first string, or change the id entirely.
    at <- length(bytes) - 32L
    before <- bytes[seq_len(at - 1L)]
    after <- bytes[(at + 1L):length(bytes)]
    expect_error(rws_unserialize(with_digest(c(before, varints(2 * count + 1), after))), "unknown string")

    more <- as.raw(c(0x81, 0x80, 0x80))
    expect_identical(rws_unserialize(with_digest(c(before, more, as.raw(0), after))), x)
    expect_error(rws_unserialize(with_digest(c(before, more, as.raw(1), after))), "unknown string")
    expect_error(rws_unserialize(with_digest(c(before, more))), "corrupt or truncated")
  }
})

test_that("a reference to a string that was not read is rejected wherever it is", {
  x <- c("a", "b", "a", "b", "a", "b", NA)
  bytes <- without_digest(rws_serialize(x, compress = FALSE))
  n <- length(bytes)

  # four references, NA, and the end of the input
  expect_identical(bytes[n - 5:0], as.raw(c(0x01, 0x03, 0x01, 0x03, 0x00, 0x1f)))

  for (at in n - 5:2) {
    before <- bytes[seq_len(at - 1L)]
    after <- bytes[(at + 1L):n]

    # the third string, of two
    expect_error(rws_unserialize(with_digest(c(before, as.raw(0x05), after))), "unknown string")

    # the same in two bytes, and a string far from any, in five and in six
    expect_error(rws_unserialize(with_digest(c(before, as.raw(c(0x85, 0x00)), after))), "unknown string")
    expect_error(rws_unserialize(with_digest(c(before, as.raw(c(0x81, 0x80, 0x80, 0x80, 0x08)), after))), "unknown string")
    expect_error(rws_unserialize(with_digest(c(before, as.raw(c(0x81, 0x80, 0x80, 0x80, 0x80, 0x01)), after))), "unknown string")

    # the first string in two bytes and in six, which is longer than the
    # reference to any string that a writer has: it is read all the same
    first <- replace(x, at - (n - 6L) + 2L, "a")
    expect_identical(rws_unserialize(with_digest(c(before, as.raw(c(0x81, 0x00)), after))), first)
    expect_identical(rws_unserialize(with_digest(c(before, as.raw(c(0x81, 0x80, 0x80, 0x80, 0x80, 0x00)), after))), first)

    # input that ends inside a reference, and after one
    expect_error(rws_unserialize(with_digest(c(before, as.raw(c(0x81, 0x80))))), "corrupt or truncated")
    expect_error(rws_unserialize(with_digest(c(before, as.raw(0x81)))), "corrupt or truncated")
    expect_error(rws_unserialize(with_digest(before)), "corrupt or truncated")
  }
})

test_that("corrupt input does not crash", {
  # Nothing here is an ALTREP vector or another object stored with R's own
  # serialization: R's unserialize() does not survive corrupt input.
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  x <- list(c(1L, 5L, 3L), c("a", "b", "a"), quote(f(x, y = 1)), e, sourceless_fn(), mtcars[1:2, 1:2])

  # Each change gets a digest, so that the decoder reads it.
  stream <- without_digest(rws_serialize(x, compress = FALSE))
  for (i in seq_along(stream)) {
    for (value in as.raw(c(0, 1, 127, 128, 255))) {
      corrupt <- stream
      corrupt[[i]] <- value
      suppressMessages(suppressWarnings(try(rws_unserialize(with_digest(corrupt)), silent = TRUE)))
    }
  }

  succeed()
})

test_that("a truncated pairlist creates cells only as they are read", {
  header <- file_header(rws_serialize(NULL, "fast"))
  data <- c(as.raw(0x13), varints(10000), as.raw(c(0x00, 0x00, 0x1f)), raw(64))
  bytes <- with_digest(c(header, varints(length(data)), as.raw(0x00), data))

  before <- gc(reset = TRUE)["Ncells", "used"]
  error <- tryCatch(rws_unserialize(bytes), error = conditionMessage)
  peak <- gc()["Ncells", "max used"] - before
  expect_match(error, "unknown item kind")
  expect_lt(peak, 2000)
})

test_that("a truncated frame creates cells only as they are read", {
  frame <- evalq(environment(), pairlist(1, x = 2), baseenv())
  full <- rws_serialize(frame, "fast")
  expect_true(has_feature(full, "frame_cells"))

  # An environment in the empty environment claiming 2e6 frame cells. The
  # first 'valid' cells are unnamed and NULL, and the next one has a name
  # of no known item kind. 100 cells take the reader past its first batch.
  header <- file_header(full)
  for (valid in c(0L, 100L)) {
    cells <- c(rep(as.raw(0x00), 3L * valid), as.raw(c(0x00, 0x1f)))
    data <- c(as.raw(c(0x95, 0x05, 0x00, 0x04)), varints(2e6), cells, raw(64))
    bytes <- with_digest(c(header, varints(length(data)), as.raw(0x00), data))

    before <- gc(reset = TRUE)[, "used"]
    error <- tryCatch(rws_unserialize(bytes), error = conditionMessage)
    peak <- gc()[, "max used"] - before
    expect_match(error, "unknown item kind")
    expect_lt(peak[["Ncells"]], 2000)
    expect_lt(peak[["Vcells"]], 2000)
  }
})

test_that("empty hashed environments share a table-size budget", {
  header <- file_header(rws_serialize(NULL, "none"))
  env <- c(as.raw(c(0x95, 0x05, 0x00, 0x02)), varints(1e6), as.raw(c(0x00, 0x00)))
  bytes <- with_digest(c(header, as.raw(c(0x11, 2)), rep(env, 2), as.raw(0x1f)))
  x <- rws_unserialize(bytes)
  expect_identical(env.profile(x[[1]])$size, 1000000L)
  expect_lt(env.profile(x[[2]])$size, 1000000)
})

test_that("a declared binding count cannot enlarge the initial table past the input allowance", {
  header <- file_header(rws_serialize(NULL, "fast"))
  count <- 2e6
  data <- c(as.raw(c(0x95, 0x05, 0x00, 0x02)), varints(count),
            as.raw(0x01), varints(count), as.raw(0x1f), raw(70))
  bytes <- with_digest(c(header, varints(length(data)), as.raw(0x00), data))

  before <- gc(reset = TRUE)["Vcells", "used"]
  error <- tryCatch(rws_unserialize(bytes), error = conditionMessage)
  peak <- gc()["Vcells", "max used"] - before
  expect_match(error, "binding name is not a symbol")
  expect_lt(peak, 3.5e6 * .Machine$sizeof.pointer / 8)
})

test_that("a declared workspace binding count cannot enlarge what is staged past the input allowance", {
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, new.env(), "fast")
  header <- file_header(readBin(file, "raw", file.size(file)))
  count <- 2e6
  # the count, and a binding named NULL
  data <- c(varints(count), as.raw(c(0x01, 0x00, 0x1f)), raw(70))
  writeBin(with_digest(c(header, varints(length(data)), as.raw(0x00), data)), file)

  before <- gc(reset = TRUE)["Vcells", "used"]
  error <- tryCatch(rws_load(file, new.env()), error = conditionMessage)
  peak <- gc()["Vcells", "max used"] - before
  expect_match(error, "binding name is not a symbol")
  expect_lt(peak, 3.5e6 * .Machine$sizeof.pointer / 8)
})

test_that("containers inside one another share what the input can hold (#716)", {
  header <- set_features(file_header(rws_serialize(NULL, "fast")), "shadowed")
  count <- varints(5e5)

  # Each has the next as its first element, or in its first binding: lists;
  # environments without a hash table, with some of the names repeated, and
  # with a table; and what an object in R's own serialization refers to.
  vector <- c(as.raw(0x11), count)
  plain <- c(as.raw(c(0x95, 0x05, 0x00, 0x00)), count)
  repeated <- c(plain, as.raw(c(0xff, 0x01)))
  hashed <- c(as.raw(c(0x95, 0x05, 0x00, 0x02)), count, count, count)
  native <- c(as.raw(0x9a), count)
  first <- c(as.raw(c(0x00, 0x89, 0x0a)), charToRaw("a"))
  again <- as.raw(c(0x00, 0x89, 0x01))
  environments <- function(start) c(start, first, rep(c(start, again), 59))
  streams <- list(
    rep(vector, 60),
    environments(plain),
    environments(repeated),
    environments(hashed),
    rep(native, 60)
  )

  for (body in streams) {
    frame <- zstd_frame(body)
    bytes <- with_digest(c(header, varints(length(body)), as.raw(0x01), varints(length(frame)), frame))

    before <- gc(reset = TRUE)["Vcells", "used"]
    error <- tryCatch(rws_unserialize(bytes), error = conditionMessage)
    peak <- gc()["Vcells", "max used"] - before
    expect_match(error, "length exceeds input size")

    # A byte can stand for RWS_MAX_EXPANSION decoded ones. Of those, an
    # element claims one for its pointer, and a binding two for its name
    # and for a chain in each of two tables.
    expect_lt(peak, 2 * 65536 * length(bytes) * .Machine$sizeof.pointer / 8)
  }
})

test_that("what a vector takes of the input is not left for a list to claim (#716)", {
  header <- file_header(rws_serialize(NULL, "none"))
  count <- varints(1000)

  # Raw bytes, strings that are all NA, integers and doubles, by the bytes
  # that an element takes. After each comes a list with no elements. It has
  # room enough if a number claims no more than a byte.
  widths <- c("0f" = 1, "10" = 1, "0c" = 4, "0d" = 8)
  for (kind in names(widths)) {
    vector <- c(as.raw(strtoi(kind, 16L)), count, raw(1000 * widths[[kind]]))
    whole <- c(header, vector, as.raw(0x1f))
    expect_length(rws_unserialize(with_digest(whole)), 1000L)

    bytes <- with_digest(c(header, as.raw(c(0x11, 2)), vector, as.raw(0x11), count, as.raw(0x1f)))
    expect_error(rws_unserialize(bytes), "length exceeds input size")
  }

  # The strings of a dictionary take four bytes each, for their indices.
  # Only a stream with blocks can hold one, and there a byte stands for up
  # to RWS_MAX_EXPANSION. This dictionary has no entries, and is in a list
  # of 1000 elements. It takes all that the list left, and then one more.
  header <- set_features(file_header(rws_serialize(NULL, "fast")), "dictionaries")
  start <- c(as.raw(0x11), count, as.raw(0x1d))
  size <- length(header) + 2 + length(start) + 4 + digest_size
  most <- (65536 * size - 1000) / 4
  errors <- c("invalid string dictionary size", "length exceeds input size")
  for (i in 1:2) {
    data <- c(start, varints(most + i - 1), as.raw(0x00))
    bytes <- with_digest(c(header, varints(length(data)), as.raw(0x00), data))
    expect_length(bytes, size)
    expect_error(rws_unserialize(bytes), errors[[i]])
  }
})

test_that("a stream can hold as much as its counts claim (#716)", {
  # without compression, all but the header and the lengths are claimed
  x <- lapply(1:100, function(i) vector("list", 100))
  x[[101]] <- raw(1e4)
  x[[102]] <- lapply(1:1e4, function(i) vector("list", 1))
  bytes <- rws_serialize(x, compress = FALSE)
  claimed <- 102 + 100 * 100 + 1e4 + 1e4 + 1e4
  expect_lt(claimed, length(bytes))
  expect_gt(claimed, 0.79 * length(bytes))
  expect_identical(rws_unserialize(bytes), x)

  # A shadowed binding is one of those that were counted already. These have
  # no value, and take three bytes each where a binding claims two.
  e <- attached_copy(rep(alist(x = ), 1000))
  bytes <- rws_serialize(e, compress = FALSE)
  expect_true(has_feature(bytes, "shadowed"))
  expect_lt(length(bytes), 2 * 1000 + 2 * 999)
  expect_serialized_alike(rws_unserialize(bytes), e)

  # A vector that is a reference to an earlier one claims nothing, so that
  # these can come to more than the input can hold.
  scope_compression_test("RWS_DEDUP_PAYLOADS")
  x <- lapply(1:100, function(i) rep(1, 2^15))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "payloads"))
  expect_gt(8 * length(unlist(x)), 65536 * length(bytes))
  expect_identical(rws_unserialize(bytes), x)
})

# Wraps objects of class rws_short by failing to allocate, 'times' times,
# and then with 1.
set_short_wrapper <- function(times) {
  wrap <- function(x) {
    if (times > 0) {
      times <<- times - 1
      .Call(rws:::r_rws_no_memory)
    }
    1
  }
  set_wrapper("rws_short", wrap, identity)
}

test_that("a file is written without compression when memory for compressing runs out", {
  dir <- tempfile()
  dir.create(dir)
  file <- file.path(dir, "object.rws")
  on.exit(unlink(dir, recursive = TRUE))
  x <- list(a = rep("value", 1e4), b = structure(list(), class = "rws_short"))
  plain <- list(a = x$a, b = 1)

  for (compress in list(TRUE, "fast", "balanced", "compact")) {
    set_short_wrapper(1)
    expect_warning(
      result <- rws_write(x, file, compress),
      "not enough memory to compress '.*', so it was saved without compression"
    )
    expect_null(result)
    expect_identical(rws_read(file), plain)
    expect_false(has_feature(readBin(file, "raw", 100), "blocks"))

    set_short_wrapper(1)
    expect_warning(rws_save(file, list2env(x), compress), "without compression")
    expect_false(has_feature(readBin(file, "raw", 100), "blocks"))
    env <- new.env()
    rws_load(file, env)
    expect_identical(as.list(env, sorted = TRUE), plain)
    expect_identical(list.files(dir), "object.rws")
  }
})

test_that("a save that starts again warns only of the wrappers that failed in the end", {
  file <- tempfile()
  on.exit(unlink(file))
  failed <- FALSE
  wrap <- function(x) {
    if (!failed) {
      failed <<- TRUE
      stop("only the first time")
    }
    "wrapped"
  }
  set_wrapper("rws_once", wrap, function(value) paste(value, "and back"))
  set_short_wrapper(1)

  # 'a' is written first, so its failure is noted before 'b' runs out of memory
  workspace <- list2env(list(
    a = structure(list(), class = "rws_once"),
    b = structure(list(), class = "rws_short")
  ))
  result <- with_warnings(rws_save(file, workspace, "balanced"))
  expect_true(failed)
  expect_identical(length(result$warnings), 1L)
  expect_match(result$warnings, "without compression")

  target <- new.env()
  rws_load(file, target)
  expect_identical(as.list(target, sorted = TRUE), list(a = "wrapped and back", b = 1))
})

test_that("a write that runs out of memory without compression leaves the file alone", {
  dir <- tempfile()
  dir.create(dir)
  file <- file.path(dir, "object.rws")
  on.exit(unlink(dir, recursive = TRUE))
  rws_write("before", file)
  x <- structure(list(), class = "rws_short")

  for (compress in list("none", FALSE, TRUE)) {
    # once is enough where there is no second attempt
    set_short_wrapper(if (isTRUE(compress)) 2 else 1)
    condition <- tryCatch(rws_write(x, file, compress), error = identity)
    expect_s3_class(condition, "rws_memory_error")
    expect_match(conditionMessage(condition), "cannot allocate memory for a test")
    expect_identical(rws_read(file), "before")
    expect_identical(list.files(dir), "object.rws")
  }

  # the result would not be what was asked for
  set_short_wrapper(1)
  expect_error(rws_serialize(x), "cannot allocate memory for a test")
})

test_that("strings that a callback drops keep their ids, however many there are", {
  scope_envvars(RWS_DIGITS = "0")
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  # The writer lists up to 4,096 new strings, or a sixteenth of its table's
  # slots if more, and looks for a longer run of them in the table.
  for (n in c(100L, 5000L, 200000L)) {
    env <- new.env()
    wrap <- function(x) {
      rm("a", envir = env)
      gc()
      sprintf("new-%d-%d", n, seq_len(n))
    }
    set_wrapper("rws_dropping", wrap, identity)

    for (compress in c("none", "balanced")) {
      env$a <- sprintf("old-%d-%d", n, seq_len(n))
      env$b <- structure(list(), class = "rws_dropping")
      env$c <- sprintf("last-%d", seq_len(n))
      rws_save(file, env, compress)

      # what was read holds the strings, and the next write has to drop them
      restored <- new.env()
      rws_load(file, restored)
      expect_identical(restored$a, sprintf("old-%d-%d", n, seq_len(n)))
      expect_identical(restored$b, sprintf("new-%d-%d", n, seq_len(n)))
      expect_identical(restored$c, sprintf("last-%d", seq_len(n)))
      rm(restored)
    }
  }
})

test_that("trying again without compression cannot write to another file", {
  old <- getwd()
  dir <- normalizePath(tempdir())
  a <- tempfile("a", dir)
  b <- tempfile("b", dir)
  link <- tempfile("link", dir)
  dir.create(a)
  dir.create(b)
  on.exit({
    setwd(old)
    unlink(c(link, a, b), recursive = TRUE)
  })

  # Redirects the write, fails to allocate and then wraps.
  redirect <- NULL
  failed <- FALSE
  wrap <- function(x) {
    if (!failed) {
      failed <<- TRUE
      redirect()
      .Call(rws:::r_rws_no_memory)
    }
    "after"
  }
  set_wrapper("rws_redirect", wrap, identity)
  x <- structure(list(), class = "rws_redirect")
  before <- function() {
    failed <<- FALSE
    rws_write("a", file.path(a, "object"))
    rws_write("b", file.path(b, "object"))
  }
  contents <- function() {
    c(rws_read(file.path(a, "object")), rws_read(file.path(b, "object")))
  }

  redirect <- function() setwd(b)
  before()
  setwd(a)
  expect_warning(rws_write(x, "object"), "memory to compress 'object'")
  expect_identical(contents(), c("after", "b"))

  # a file that does not exist yet
  failed <- FALSE
  setwd(a)
  expect_warning(rws_write(x, "new"), "without compression")
  expect_identical(rws_read(file.path(a, "new")), "after")
  expect_identical(list.files(b), "object")
  setwd(old)

  skip_if(.Platform$OS.type == "windows")
  relink <- function(target) {
    unlink(link)
    stopifnot(file.symlink(target, link))
  }

  # through a link to the directory, and to the file
  redirect <- function() relink(b)
  before()
  relink(a)
  expect_warning(rws_write(x, file.path(link, "object")), "without compression")
  expect_identical(contents(), c("after", "b"))

  redirect <- function() relink(file.path(b, "object"))
  before()
  relink(file.path(a, "object"))
  expect_warning(rws_write(x, link), "without compression")
  expect_identical(contents(), c("after", "b"))

  # where the directory itself has moved, with another in its place
  moved <- tempfile("moved", dir)
  on.exit(unlink(moved, recursive = TRUE), add = TRUE)
  redirect <- function() {
    stopifnot(file.rename(a, moved), file.rename(b, a))
  }
  before()
  expect_warning(rws_write(x, file.path(a, "object")), "without compression")
  expect_identical(rws_read(file.path(moved, "object")), "after")
  expect_identical(rws_read(file.path(a, "object")), "b")
  stopifnot(file.rename(a, b), file.rename(moved, a))

  # where the file itself is now a link to another
  redirect <- function() {
    unlink(file.path(a, "object"))
    stopifnot(file.symlink(file.path(b, "object"), file.path(a, "object")))
  }
  before()
  expect_error(rws_write(x, file.path(a, "object")), "not a regular file")
  expect_identical(rws_read(file.path(b, "object")), "b")
  expect_identical(list.files(a), c("new", "object"))
})

test_that("the warning of a second attempt comes once the file is in place", {
  file <- tempfile()
  on.exit(unlink(file))
  x <- structure(list(), class = "rws_short")
  warnings <- 0
  write <- function() {
    withCallingHandlers(rws_write(x, file), warning = function(condition) {
      warnings <<- warnings + 1
      expect_identical(rws_read(file), 1)
      invokeRestart("muffleWarning")
    })
  }

  rws_write("before", file)
  set_short_wrapper(1)
  write()
  expect_identical(warnings, 1)

  rws_write("before", file)
  set_short_wrapper(2)
  expect_error(write(), "cannot allocate memory for a test")
  expect_identical(warnings, 1)
  expect_identical(rws_read(file), "before")
})

test_that("nothing of the first attempt is left in the file", {
  file <- tempfile()
  on.exit(unlink(file))

  # The first attempt writes a megabyte that does not compress before it
  # fails, and the second a few bytes.
  first <- TRUE
  shrink <- function(x) {
    size <- if (first) 2^20 else 1
    first <<- FALSE
    as.raw(sample.int(256L, size, replace = TRUE) - 1L)
  }
  set_wrapper("rws_shrinking", shrink, length)
  set_short_wrapper(1)
  x <- list(
    structure(list(), class = "rws_shrinking"),
    structure(list(), class = "rws_short")
  )

  expect_warning(rws_write(x, file), "without compression")
  expect_lt(file.size(file), 1000)
  expect_identical(rws_read(file), list(1L, 1))
})

test_that("arguments that change the directory do so for both attempts", {
  old <- getwd()
  dir <- tempfile()
  dir.create(dir)
  on.exit({
    setwd(old)
    unlink(dir, recursive = TRUE)
  })
  set_short_wrapper(1)
  x <- structure(list(), class = "rws_short")
  expect_warning(rws_write({ setwd(dir); x }, "object"), "without compression")
  expect_identical(rws_read(file.path(dir, "object")), 1)
})

test_that("an error in saving reports the call that saved", {
  missing <- file.path(tempfile(), "missing.rws")
  for (compress in c("none", "balanced")) {
    condition <- tryCatch(rws_write(1, missing, compress), error = identity)
    expect_identical(conditionCall(condition), quote(rws_write(1, missing, compress)))
  }

  evaluated <- 0
  path <- function() {
    evaluated <<- evaluated + 1
    stop("no path")
  }
  expect_error(rws_write(1, path()), "no path")
  expect_identical(evaluated, 1)
})

table_sizes <- function(x, compress) {
  out <- .Call(rws:::r_rws_table_sizes, x, compress)
  names(out) <- c("count", "slots", "listed", "dictionary")
  out
}

test_that("large temporary string dictionaries are released after the trial", {
  scope_envvars(compression_switches)
  set.seed(742)
  n <- 32768L
  s <- seq_len(n)
  columns <- list(
    dates = format(as.Date("1900-01-01") + sample.int(n)),
    timestamps = sprintf("2024-01-01 %02d:%02d:%02d", s %/% 3600L, s %/% 60L %% 60L, s %% 60L),
    digits = sprintf("%08d", sample.int(65536L, n, TRUE))
  )
  for (feature in names(columns)) {
    x <- columns[[feature]]
    object <- list(x, x[c(17L, 4L, 12L)])
    bytes <- rws_serialize(object, "compact")
    expect_true(has_feature(bytes, feature))
    expect_identical(rws_unserialize(bytes), object)
    expect_identical(table_sizes(x, "compact")[["dictionary"]], 0)

    # Keep the ordinary table for another column.
    expect_identical(table_sizes(x[1:8192], "compact")[["dictionary"]], 2^14)

    # For digits the fallback would itself trim the table. Make both
    # stretches that periodic_strings() checks repeat, so it skips it.
    if (feature == "digits") {
      for (start in c(1L, 2L) * (n %/% 3L))
        x[start + seq_len(257L)] <- x[1L]
    }
    x[n - 1L] <- "invalid"
    bytes <- rws_serialize(x, "compact")
    expect_false(has_feature(bytes, feature))
    expect_identical(rws_unserialize(bytes), x)
    expect_identical(table_sizes(x, "compact")[["dictionary"]], 0)
  }

  # A timestamp trial also stops early when only half the strings
  # are distinct. Let it see the repeats by skipping chunk dictionaries.
  Sys.setenv(RWS_LARGE_DICTIONARIES = 0)
  x <- rep(columns$timestamps, 2L)
  bytes <- rws_serialize(x, "compact")
  expect_false(has_feature(bytes, "timestamps"))
  expect_identical(rws_unserialize(bytes), x)
  expect_identical(table_sizes(x, "compact")[["dictionary"]], 0)
})

test_that("distinct strings take little more memory than their table", {
  sizes <- function(n) table_sizes(sprintf("%d", seq_len(n)), "none")

  # five eighths of a small table's slots
  small <- sizes(6e5)
  expect_identical(small[["slots"]], 2^20)
  expect_identical(sizes(3.2e5)[["slots"]], 2^19)
  expect_identical(sizes(3.3e5)[["slots"]], 2^20)

  # three quarters of a large one's
  large <- sizes(7e5)
  expect_identical(large[["slots"]], 2^20)
  expect_identical(sizes(8e5)[["slots"]], 2^21)

  for (x in list(small, large))
    expect_lte(x[["listed"]], x[["slots"]] / 16)
})
