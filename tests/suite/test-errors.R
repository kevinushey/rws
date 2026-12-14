test_that("arguments are checked", {
  expect_error(rws_save(1, globalenv()), "single string")
  expect_error(rws_save(c("a", "b"), globalenv()), "single string")
  expect_error(rws_load(NA_character_), "single string")
  expect_error(rws_save(tempfile(), list()), "environment")
  expect_error(rws_load(tempfile(), "a"), "environment")
  expect_error(rws_unserialize("a"), "raw vector")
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

test_that("a failed replacement leaves the destination intact and removes the temporary file", {
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  target <- file.path(dir, "existing")
  dir.create(target)
  file <- file.path(target, "object.rws")
  rws_write("before", file)

  for (compress in c(FALSE, TRUE)) {
    expect_error(rws_write(42, target, compress), "cannot move")
    expect_identical(list.files(dir), "existing")
    expect_identical(rws_read(file), "before")
  }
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
  bytes <- rws_serialize(c(1, 2))
  header <- file_header(bytes)
  tag <- bytes[[length(header) + 1L]]

  # the length of a vector in ten bytes, the last of which has one bit
  # left to give
  nine <- as.raw(rep(0xff, 9))
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x02), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x7e), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x81), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, tag, nine, as.raw(0x01), raw(16))), "length exceeds input size")

  # and the size of a block
  header <- file_header(rws_serialize(c(1, 2), compress = TRUE))
  expect_error(rws_unserialize(c(header, nine, as.raw(0x02), raw(16))), "overlong integer")
  expect_error(rws_unserialize(c(header, nine, as.raw(0x01), raw(16))), "invalid block size")
})

test_that("promises and lists that make no sense are rejected", {
  header <- file_header(rws_serialize(1))
  item <- function(...) c(header, as.raw(c(...)), as.raw(0x1f))

  # A promise with its value after its code, which is read. What R makes
  # of a promise that is not in an environment depends on its version.
  expect_error(rws_unserialize(item(0x9c, 0x01, 0x00, 0x00)), NA)

  # a flag that there is not, and an environment that only a promise
  # with a value says it has
  expect_error(rws_unserialize(item(0x9c, 0x04, 0x00, 0x00)), "invalid promise flags")
  expect_error(rws_unserialize(item(0x9c, 0x02, 0x00, 0x05)), "invalid promise flags")

  # a promise without a value, to be evaluated in NULL, and one with a
  # value that still has NULL to be evaluated in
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

    bytes <- rws_serialize(env)
    at <- c(
      active = grepRaw(active, bytes, fixed = TRUE, all = TRUE),
      ordinary = grepRaw(ordinary, bytes, fixed = TRUE, all = TRUE)
    )
    expect_length(at, 2L)
    first <- names(which.min(at))
    read_first <- c(read_first, paste(first, if (cases$hash[[i]]) "hashed" else "unhashed"))

    # both names become the first one
    bytes[at + 8L] <- charToRaw("A")
    expect_error(out <- rws_unserialize(bytes), NA)
    expect_identical(ls(out), "rwsBoundA")

    # the binding that is read last is the one that the name has
    expect_identical(bindingIsActive("rwsBoundA", out), first == "ordinary")
    if (first == "active")
      expect_identical(out$rwsBoundA, 1)
  }

  expect_setequal(read_first, c("active hashed", "ordinary hashed", "active unhashed", "ordinary unhashed"))
})

test_that("stored attributes are restored without setter validation", {
  # the bytes of 'from' where they come once in those of 'x', replaced
  patched <- function(x, from, to) {
    replace_raw_once(rws_serialize(x), from, to)
  }
  int_bytes <- function(x) writeBin(as.integer(x), raw())

  # A one-dimensional array can carry more names than values.
  x <- structure(c(1, 2), dim = 2L, NAMES = letters[1:3])
  expect_error(rws_unserialize(patched(x, charToRaw("NAMES"), charToRaw("names"))), NA)

  # Reading restores the saved order even where an attribute setter
  # would change or reject the labels.
  for (labels in list(list("a"), list(c("a", "b")))) {
    x <- structure(c(4, 5), DIMNAMES = labels)
    attr(x, "dim") <- 2L
    bytes <- patched(x, charToRaw("DIMNAMES"), charToRaw("dimnames"))
    expect_error(rws_unserialize(bytes), NA)

    # The old slot marker does not alter the stored labels.
    at <- grepRaw("dimnames", bytes, fixed = TRUE) - 2L
    expect_identical(bytes[[at]], as.raw(0x89))
    bytes[[at]] <- as.raw(0xc9)
    expect_error(rws_unserialize(bytes), NA)
  }

  # Short names and dimnames may coexist as stored attributes.
  x <- structure(c(4, 5), dim = 2L, DIMNAMES = list("bad"), NAMES = "replacement")
  bytes <- patched(x, charToRaw("DIMNAMES"), charToRaw("dimnames"))
  at <- grepRaw("NAMES", bytes, fixed = TRUE)
  bytes[at + 0:4] <- charToRaw("names")
  expect_error(rws_unserialize(bytes), NA)

  # Duplicate labels are kept as separate entries.
  x <- matrix(1:4, 2L, dimnames = list(c("a", "b"), NULL))
  attr(x, "DIMNAMES") <- list(NULL, c("c", "d"))
  bytes <- patched(x, charToRaw("DIMNAMES"), charToRaw("dimnames"))
  out <- rws_unserialize(bytes)
  expect_identical(names(attributes(out)), c("dim", "dimnames", "dimnames"))
  expect_serialized_alike(out, native_patched(x, charToRaw("DIMNAMES"), charToRaw("dimnames")))
  expect_serialized_alike(roundtrip(out), out)
  # The first axis now has the wrong number of labels but the second
  # list still fits. Both dimensions multiply out to four.
  x <- matrix(1:4, 2L, dimnames = list(c("a", "b"), NULL))
  attr(x, "DIMNAMES") <- list(NULL, NULL)
  bytes <- patched(x, int_bytes(c(2, 2)), int_bytes(c(1, 4)))
  at <- grepRaw("DIMNAMES", bytes, fixed = TRUE)
  bytes[at + 0:7] <- charToRaw("dimnames")
  out <- rws_unserialize(bytes)
  expect_identical(names(attributes(out)), c("dim", "dimnames", "dimnames"))
  expect_identical(dim(out), c(1L, 4L))
  expect_serialized_alike(roundtrip(out), out)

  # A pairlist can retain dimensions that disagree with its shared tail.
  cells <- pairlist(NULL, NULL)
  dim(cells) <- c(2L, 1L)
  shared <- list(cells, cdr(cells))
  expect_error(rws_unserialize(patched(shared, int_bytes(c(2, 1)), int_bytes(c(3, 1)))), NA)

  # A call can inherit its dimensions and labels from a pairlist.
  args <- pairlist(quote(sum), 1, 2)
  dim(args) <- c(3L, 1L)
  dimnames(args) <- list(c("fn", "a", "b"), "column")
  expr <- as.call(args)
  expect_error(rws_unserialize(patched(expr, int_bytes(c(3, 1)), int_bytes(c(4, 1)))), NA)
  expect_error(rws_unserialize(patched(expr, int_bytes(c(3, 1)), int_bytes(c(1, 3)))), NA)

  attr(expr, "DIM") <- c(1L, 3L)
  bytes <- patched(expr, charToRaw("DIM"), charToRaw("dim"))
  out <- rws_unserialize(bytes)
  expect_identical(names(attributes(out)), c("dim", "dimnames", "dim"))
  expect_serialized_alike(out, native_patched(expr, charToRaw("DIM"), charToRaw("dim")))
  expect_serialized_alike(roundtrip(out), out)

  expr <- structure(quote(sum(1, 2)), DIMNAMES = list(c("fn", "a", "b")))
  bytes <- patched(expr, charToRaw("DIMNAMES"), charToRaw("dimnames"))
  expect_error(rws_unserialize(bytes), NA)

  # six elements said to be in three rows of three, and in rows that have
  # three names, with and without the S4 bit
  m <- matrix(c(11L, 12L, 13L, 14L, 15L, 16L), 2, dimnames = list(c("a", "b"), NULL))
  for (x in list(m, asS4(m))) {
    expect_identical(rws_unserialize(patched(x, int_bytes(c(2, 3)), int_bytes(c(2, 3)))), x)
    expect_error(rws_unserialize(patched(x, int_bytes(c(2, 3)), int_bytes(c(3, 3)))), NA)
    expect_error(rws_unserialize(patched(x, int_bytes(c(2, 3)), int_bytes(c(3, 2)))), NA)
  }

  # the same where the names are shared, and R stores a copy of them
  shared <- list(m, attr(m, "dimnames"))
  expect_identical(rws_unserialize(patched(shared, int_bytes(c(2, 3)), int_bytes(c(2, 3)))), shared)
  expect_error(rws_unserialize(patched(shared, int_bytes(c(2, 3)), int_bytes(c(3, 2)))), NA)

  # Two different shapes for one array, each valid on its own.
  x <- matrix(1:4, 2)
  attr(x, "DIM") <- c(1L, 4L)
  out <- rws_unserialize(patched(x, charToRaw("DIM"), charToRaw("dim")))
  expect_identical(names(attributes(out)), c("dim", "dim"))
  expect_serialized_alike(out, native_patched(x, charToRaw("DIM"), charToRaw("dim")))
  expect_serialized_alike(roundtrip(out), out)

  x <- asS4(matrix(1:4, 2))
  attr(x, "DIM") <- c(1, 4)
  bytes <- patched(x, charToRaw("DIM"), charToRaw("dim"))
  out <- rws_unserialize(bytes)
  expect_identical(names(attributes(out)), c("dim", "dim"))
  expect_serialized_alike(out, native_patched(x, charToRaw("DIM"), charToRaw("dim")))

  # Class attributes are restored as stored, including unusual values.
  x <- structure(c(1, 2), CLASS = 1L)
  out <- rws_unserialize(patched(x, charToRaw("CLASS"), charToRaw("class")))
  expect_identical(names(attributes(out)), "class")
  expect_serialized_alike(out, native_patched(x, charToRaw("CLASS"), charToRaw("class")))
  expect_serialized_alike(roundtrip(out), out)
  x <- structure(c(1, 2), CLASS = "factor")
  expect_error(rws_unserialize(patched(x, charToRaw("CLASS"), charToRaw("class"))), NA)

  # Comment and row names can have values their setters would reject.
  v <- structure(c(1, 2), COMMENT = 7L, ROW.NAMES = 1.5)
  expect_error(rws_unserialize(patched(v, charToRaw("COMMENT"), charToRaw("comment"))), NA)
  expect_error(rws_unserialize(patched(v, charToRaw("ROW.NAMES"), charToRaw("row.names"))), NA)

  # A span can outlive a change in the row count or frequency.
  x <- ts(matrix(1:4, 2L), start = 2000) + 1
  for (frequency in c(0, -1)) {
    bytes <- patched(x, writeBin(tsp(x), raw()), writeBin(c(2000, 2001, frequency), raw()))
    expect_error(rws_unserialize(bytes), NA)
  }

  for (span in list(c(1, 2), "a", c(1L, 2L, 0L), factor(1:3))) {
    x <- structure(c(1, 2), TSP = span)
    bytes <- patched(x, charToRaw("TSP"), charToRaw("tsp"))
    expect_error(rws_unserialize(bytes), NA)
  }

  x <- structure(numeric(), TSP = c(1, 2, 1))
  bytes <- patched(x, charToRaw("TSP"), charToRaw("tsp"))
  expect_error(rws_unserialize(bytes), NA)
})

test_that("a swapped dimension requires a matching dimnames attribute", {
  mark <- function(bytes, name = "dim") {
    at <- grepRaw(name, bytes, fixed = TRUE)
    expect_identical(bytes[[at - 2L]], as.raw(0x89))
    bytes[[at - 2L]] <- as.raw(0xa9)
    bytes[at + 0:2] <- charToRaw("dim")
    bytes
  }

  m <- matrix(1L, 1L, 1L)
  bytes <- rws_serialize(m, compress = "none")
  expect_identical(rws_unserialize(bytes), m)
  marked <- mark(bytes)
  expect_error(rws_unserialize(marked), "missing dimnames after swapped dimensions")

  # Replace the dimension vector with NULL, keeping the two end tags.
  end <- grepRaw("dim", marked, fixed = TRUE) + 2L
  missing <- c(marked[seq_len(end)], as.raw(0), tail(marked, 2L))
  expect_error(rws_unserialize(missing), "invalid swapped dimensions")

  # Mark two dimensions on the same object, and one on a non-vector.
  attr(m, "DIM") <- dim(m)
  twice <- mark(mark(rws_serialize(m, compress = "none")), "DIM")
  expect_error(rws_unserialize(twice), "invalid swapped dimensions")

  f <- sourceless_fn()
  attr(f, "DIM") <- c(1L, 1L)
  other <- mark(rws_serialize(f, compress = "none"), "DIM")
  expect_error(rws_unserialize(other), "invalid swapped dimensions")
})

test_that("a legacy dimension swap with duplicate keys is ambiguous", {
  ordered <- methods::setClass(
    "RwsLegacyDuplicateDimensions",
    contains = "numeric",
    slots = c(dimnames = "list", dim = "integer", DIMNAMES = "list"),
    where = environment()
  )
  on.exit(methods::removeClass("RwsLegacyDuplicateDimensions", where = environment()))

  x <- ordered(dimnames = list(NULL, NULL), dim = c(0L, 1L), DIMNAMES = list("other", NULL))
  bytes <- rws_serialize(x, compress = "none")
  expect_serialized_alike(rws_unserialize(bytes), x)

  # The old writer could emit this after losing a second dim value.
  bytes <- replace_raw_once(bytes, charToRaw("DIMNAMES"), charToRaw("dimnames"))
  expect_error(rws_unserialize(bytes), "ambiguous swapped dimensions")
})

test_that("an encoding name that is not one is rejected", {
  bytes <- rws_serialize(1)
  rest <- bytes[-seq_along(file_header(bytes))]

  # a header that says a name follows, whatever this session wrote
  header <- bytes[1:14]
  header[[14]] <- as.raw(bitwOr(as.integer(header[[14]]), 0x02L))

  # two names that are names
  expect_identical(rws_unserialize(c(header[1:14], as.raw(0x05), charToRaw("UTF-8"), rest)), 1)
  expect_identical(rws_unserialize(c(header[1:14], as.raw(0x06), charToRaw("latin1"), rest)), 1)

  # no name, a name longer than there is room for, and names with a
  # byte that ends them early or is not ASCII
  expect_error(rws_unserialize(c(header[1:14], as.raw(0x00), rest)), "invalid encoding name")
  expect_error(rws_unserialize(c(header[1:14], as.raw(0x40), rep(charToRaw("A"), 64), rest)), "invalid encoding name")
  expect_error(rws_unserialize(c(header[1:14], as.raw(c(0x05, 0x55, 0x54, 0x00, 0x2d, 0x38)), rest)), "invalid encoding name")
  expect_error(rws_unserialize(c(header[1:14], as.raw(c(0x05, 0x55, 0x54, 0xe9, 0x2d, 0x38)), rest)), "invalid encoding name")
})

test_that("flags of closures, environments and wrappers that are not known are rejected", {
  f <- sourceless_fn()
  bytes <- rws_serialize(f)
  at <- length(file_header(bytes)) + 2L
  expect_identical(bytes[[at]], as.raw(0x00))

  bytes[[at]] <- as.raw(0x04)
  expect_error(rws_unserialize(bytes), "invalid closure flags")

  # after the environment's parent, and a byte that says it is not yet read
  bytes <- rws_serialize(new.env(hash = FALSE, parent = emptyenv()))
  at <- length(file_header(bytes)) + 4L
  expect_identical(bytes[at - 2:0], as.raw(c(0x05, 0x00, 0x00)))

  bytes[[at]] <- as.raw(0x04)
  expect_error(rws_unserialize(bytes), "invalid environment flags")

  # a vector that is sorted upwards and has no NA
  sorted <- sort(runif(100))
  skip_if_not(is_altrep(sorted))
  bytes <- rws_serialize(sorted)
  at <- length(file_header(bytes)) + 2L
  expect_identical(bytes[[at]], as.raw(0x0c))

  # a flag that there is not, and two ways of being sorted that there are not
  for (flags in as.raw(c(0x1c, 0x0e, 0x0f))) {
    corrupt <- bytes
    corrupt[[at]] <- flags
    expect_error(rws_unserialize(corrupt), "invalid wrapper flags")
  }
})

test_that("binding flags that make no sense are rejected", {
  e <- new.env(hash = FALSE, parent = emptyenv())
  e$a <- 1
  bytes <- rws_serialize(e)

  # the environment, its one binding, and the flags of that: a value
  at <- length(file_header(bytes)) + 6L
  expect_identical(bytes[at - 1:0], as.raw(c(0x01, 0x00)))

  # a value or an active binding that is a missing argument, a value
  # with the environment of a promise, and a flag that there is not
  for (flags in as.raw(c(0x10, 0x14, 0x40, 0x80))) {
    corrupt <- bytes
    corrupt[[at]] <- flags
    expect_error(rws_unserialize(corrupt), "invalid binding flags")
  }

  # and a delayed promise with the environment of a forced one
  corrupt <- bytes
  corrupt[[at]] <- as.raw(0x42)
  expect_error(rws_unserialize(corrupt), "invalid binding flags")

  # A default must keep the flags of a delayed binding even when its
  # promise is shared. An ordinary binding cannot carry the missing bits.
  delayed <- global_fn(function(a = 1 + 1) environment())()
  copy <- attached_copy(delayed)
  expect_true(same_promise("a", delayed, copy))
  promise <- rws_serialize(delayed)
  expect_identical(promise[at - 1:0], as.raw(c(0x01, 0x22)))

  for (missing in as.raw(c(0x02, 0x12))) {
    noted <- promise
    noted[[at]] <- missing
    expect_identical(ls(rws_unserialize(noted)), "a")
  }

  promise[[at]] <- as.raw(0x32)
  expect_error(rws_unserialize(promise), "invalid binding flags")

  # in a workspace, where the binding is then not made
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, e)
  saved <- readBin(file, "raw", file.size(file))
  at <- length(file_header(saved)) + 2L
  expect_identical(saved[at - 1:0], as.raw(c(0x01, 0x00)))

  saved[[at]] <- as.raw(0x80)
  writeBin(saved, file)
  target <- new.env(parent = emptyenv())
  expect_error(rws_load(file, target), "invalid binding flags")
  expect_identical(ls(target, all.names = TRUE), character())

  rws_save(file, delayed)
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

  bytes <- rws_serialize(x)
  for (n in seq_len(length(bytes) - 1L))
    expect_error(rws_unserialize(bytes[seq_len(n)]), "rws: |unserialize|ReadItem|read")

  expect_error(rws_unserialize(c(bytes, as.raw(0))), NA)
})

test_that("a run of short string references stops at an unknown or longer id", {
  for (count in c(128L, 16384L)) {
    distinct <- sprintf("ref-%d", seq_len(count))
    x <- c(distinct, rep(distinct[[1L]], 64L))
    bytes <- rws_serialize(x)

    # Replace a one-byte reference in the middle of the run. A fourth
    # byte can still name the first string, or change the id entirely.
    at <- length(bytes) - 32L
    before <- bytes[seq_len(at - 1L)]
    after <- bytes[(at + 1L):length(bytes)]
    expect_error(rws_unserialize(c(before, varints(2 * count + 1), after)), "unknown string")

    more <- as.raw(c(0x81, 0x80, 0x80))
    expect_identical(rws_unserialize(c(before, more, as.raw(0), after)), x)
    expect_error(rws_unserialize(c(before, more, as.raw(1), after)), "unknown string")
    expect_error(rws_unserialize(c(before, more)), "corrupt or truncated")
  }
})

test_that("a reference to a string that was not read is rejected wherever it is", {
  x <- c("a", "b", "a", "b", "a", "b", NA)
  bytes <- rws_serialize(x)
  n <- length(bytes)

  # four references, NA, and the end of the input
  expect_identical(bytes[n - 5:0], as.raw(c(0x01, 0x03, 0x01, 0x03, 0x00, 0x1f)))

  for (at in n - 5:2) {
    before <- bytes[seq_len(at - 1L)]
    after <- bytes[(at + 1L):n]

    # the third string, of two
    expect_error(rws_unserialize(c(before, as.raw(0x05), after)), "unknown string")

    # the same in two bytes, and a string far from any, in five and in six
    expect_error(rws_unserialize(c(before, as.raw(c(0x85, 0x00)), after)), "unknown string")
    expect_error(rws_unserialize(c(before, as.raw(c(0x81, 0x80, 0x80, 0x80, 0x08)), after)), "unknown string")
    expect_error(rws_unserialize(c(before, as.raw(c(0x81, 0x80, 0x80, 0x80, 0x80, 0x01)), after)), "unknown string")

    # the first string in two bytes and in six, which is longer than the
    # reference to any string that a writer has: it is read all the same
    first <- replace(x, at - (n - 6L) + 2L, "a")
    expect_identical(rws_unserialize(c(before, as.raw(c(0x81, 0x00)), after)), first)
    expect_identical(rws_unserialize(c(before, as.raw(c(0x81, 0x80, 0x80, 0x80, 0x80, 0x00)), after)), first)

    # input that ends inside a reference, and after one
    expect_error(rws_unserialize(c(before, as.raw(c(0x81, 0x80)))), "corrupt or truncated")
    expect_error(rws_unserialize(c(before, as.raw(0x81))), "corrupt or truncated")
    expect_error(rws_unserialize(before), "corrupt or truncated")
  }
})

test_that("corrupt input does not crash", {
  # Nothing here is an ALTREP vector or another object stored with R's own
  # serialization: R's unserialize() does not survive corrupt input.
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  x <- list(c(1L, 5L, 3L), c("a", "b", "a"), quote(f(x, y = 1)), e, sourceless_fn(), mtcars[1:2, 1:2])

  bytes <- rws_serialize(x)
  for (i in seq_along(bytes)) {
    for (value in as.raw(c(0, 1, 127, 128, 255))) {
      corrupt <- bytes
      corrupt[[i]] <- value
      suppressMessages(suppressWarnings(try(rws_unserialize(corrupt), silent = TRUE)))
    }
  }

  succeed()
})
