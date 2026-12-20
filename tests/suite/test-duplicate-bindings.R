test_that("duplicate names in an evaluation frame keep each binding in order", {
  frame <- evalq(with(list(x = 1, y = 2, x = 3, y = 4, x = 5), environment()), globalenv())
  other <- evalq(with(list(x = 1, y = 2, x = 3, y = 4, x = 6), environment()), globalenv())
  expect_false(identical(rws_serialize(frame), rws_serialize(other)))

  df <- data.frame(x = 1, x = 2, check.names = FALSE)
  from_df <- evalq(environment(), df, globalenv())
  # Find a second name in x's chain. Its cell must stay between the
  # two x cells, even though both are found through the same name.
  chain <- function(name) {
    probe <- new.env(parent = emptyenv(), size = 29L)
    assign(name, 1, probe)
    which(env.profile(probe)$counts == 1L)
  }
  pool <- sprintf("v%03d", 1:100)
  other_name <- pool[match(chain("x"), vapply(pool, chain, integer(1)))]
  interleaved <- c("x", other_name, "x")
  hashed <- attached_copy(setNames(list(1, 2, 3), interleaved))
  expect_identical(names(hashed), interleaved)
  expect_identical(env.profile(hashed)$nchains, 1L)

  for (e in list(frame, from_df, attached_copy(as.list(frame)), hashed)) {
    expected <- unserialize(serialize(e, NULL))
    for (mode in c("none", "fast", "balanced", "compact")) {
      out <- rws_unserialize(rws_serialize(e, compress = mode))
      expect_serialized_alike(out, e)
      expect_identical(env.profile(out), env.profile(expected))
      expect_identical(as.list(out), as.list(e))

      # Removing a visible binding exposes the one behind it.
      next_x <- as.list(e)[names(e) == "x"][[2L]]
      rm(x, envir = out)
      expect_identical(out$x, next_x)
    }
  }
})

test_that("shadowed bindings keep their values, locks, promises and sharing", {
  value <- runif(200)
  e <- evalq(environment(), list(x = 1, x = value), globalenv())
  e$self <- e
  lockBinding("x", e)
  out <- roundtrip(list(e, value))
  expect_identical(out[[1]]$self, out[[1]])
  expect_true(bindingIsLocked("x", out[[1]]))
  unlockBinding("x", out[[1]])
  rm(x, envir = out[[1]])
  expect_false(bindingIsLocked("x", out[[1]]))
  expect_true(same_object(out[[1]]$x, out[[2]]))

  f <- as.function(alist(a = 1, a = stop("forced"), environment()), envir = globalenv())
  e <- f()
  out <- roundtrip(e)
  expect_serialized_alike(out, e)
  expect_identical(out$a, 1)
  rm(a, envir = out)
  expect_true(evalq(missing(a), out))
  expect_error(out$a, "forced")

  # Saving the frame itself as a workspace uses named bindings.
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, e)
  into <- new.env(hash = FALSE, parent = baseenv())
  rws_load(file, into)
  expect_true(evalq(missing(a), into))
  expect_identical(into$a, 1)
  rm(a, envir = into)
  expect_true(evalq(missing(a), into))
  expect_error(into$a, "forced")
})

test_that("a workspace keeps a frame with duplicate names", {
  e <- evalq(with(list(x = 1, x = 2), environment()), globalenv())
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, list2env(list(e = e), parent = emptyenv()))
  into <- new.env(parent = emptyenv())
  rws_load(file, into)
  expect_serialized_alike(into$e, e)

  # The frame can itself supply the workspace bindings.
  rws_save(file, e)
  for (hash in c(FALSE, TRUE)) {
    into <- new.env(parent = emptyenv(), hash = hash)
    expect_identical(rws_load(file, into), c("x", "x"))
    expect_identical(as.list(into), list(x = 1, x = 2))
    expect_error(rws_load(file, into), "target already has shadowed bindings")
    expect_identical(as.list(into), list(x = 1, x = 2))
  }

  into <- new.env(parent = emptyenv())
  into$x <- 0
  lockEnvironment(into, bindings = FALSE)
  expect_error(rws_load(file, into), "locked environment")
  expect_identical(into$x, 0)
})

test_that("translating two names to one symbol cannot overwrite a binding", {
  skip_if_not(.Platform$OS.type == "unix" && isTRUE(l10n_info()[["UTF-8"]]))
  initial <- Sys.getlocale("LC_CTYPE")
  file <- tempfile()
  on.exit({
    Sys.setlocale("LC_CTYPE", initial)
    unlink(file)
  })

  for (hash in c(FALSE, TRUE)) {
    # A common final byte puts both names in one chain in a table
    # of size four. Let R recount the occupied chains so the reader
    # stages the first binding in a scratch table.
    src <- new.env(hash = hash, size = 4L, parent = baseenv())
    src[["\u00e9x"]] <- 1L
    src[["<U+00E9>x"]] <- 2L
    if (hash) {
      src <- unserialize(serialize(src, NULL))
      expect_identical(env.profile(src)$nchains, 1L)
    }
    rws_save(file, src)
    bytes <- rws_serialize(src)
    expect_length(ls(rws_unserialize(bytes)), 2L)

    Sys.setlocale("LC_CTYPE", "C")
    skip_if_not(identical(suppressWarnings(as.name("\u00e9x")), as.name("<U+00E9>x")))
    target <- new.env(hash = hash)
    expect_error(suppressWarnings(rws_load(file, target)), "binding names")
    expect_identical(ls(target), character())
    expect_error(suppressWarnings(rws_unserialize(bytes)), "binding names")
    Sys.setlocale("LC_CTYPE", initial)
  }
})

test_that("a change of encoding still allows intentional shadowed bindings", {
  initial <- Sys.getlocale("LC_CTYPE")
  on.exit(Sys.setlocale("LC_CTYPE", initial))
  other <- locale_of_another_encoding()
  skip_if(is.null(other), "no locale with another encoding")

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  src <- attached_copy(list(x = 1L, x = 2L))
  bytes <- rws_serialize(src)
  rws_save(file, src)
  Sys.setlocale("LC_CTYPE", other)

  expect_identical(as.list(rws_unserialize(bytes)), as.list(src))
  target <- new.env()
  expect_identical(rws_load(file, target), c("x", "x"))
  expect_identical(as.list(target), as.list(src))
})

test_that("only a repeated name can have a shadowed binding", {
  e <- attached_copy(list(x = 1, x = 2))
  bytes <- rws_serialize(e, compress = FALSE)
  at <- length(file_header(bytes)) + 8L
  expect_identical(bytes[at + 0:2], as.raw(c(0xff, 1, 0x80)))

  bad <- bytes
  bad[flags_byte] <- bad[flags_byte] & as.raw(0xbf)
  expect_error(rws_unserialize(redigest(bad)), "invalid binding flags")

  for (count in c(0, 2)) {
    bad <- bytes
    bad[at + 1L] <- as.raw(count)
    expect_error(rws_unserialize(redigest(bad)), "invalid shadowed binding count")
  }

  bad <- bytes
  bad[at + 2L] <- as.raw(0)
  expect_error(rws_unserialize(redigest(bad)), "invalid binding flags")

  # Change the later binding of y into a hidden one with no visible peer.
  e <- evalq(environment(), list(x = 1, y = 2), globalenv())
  bytes <- rws_serialize(e, compress = FALSE)
  at <- length(file_header(bytes)) + 6L
  bytes[flags_byte] <- bytes[flags_byte] | as.raw(0x40)
  bad <- c(bytes[seq_len(at - 1L)], as.raw(c(0xff, 1, 0x80)), bytes[-seq_len(at)])
  expect_error(rws_unserialize(redigest(bad)), "invalid shadowed binding")
})

test_that("a shadowed active binding is inspected without calling it", {
  fun <- global_fn(function() stop("active binding called"))
  # attach() installs the last x first in the chain.
  e <- attached_copy(list(x = fun, x = 1))
  bytes <- rws_serialize(e, compress = FALSE)
  # Mark the function in the second cell as a locked active binding.
  at <- length(file_header(bytes)) + 10L
  expect_identical(bytes[at], as.raw(0x80))
  bytes[at] <- as.raw(0x8c)
  out <- roundtrip(rws_unserialize(redigest(bytes)))
  expect_identical(out$x, 1)
  rm(x, envir = out)
  expect_true(bindingIsLocked("x", out))
  expect_true(bindingIsActive("x", out))
  expect_error(out$x, "active binding called")
})

test_that("a load cannot discard or strand existing shadowed bindings", {
  file <- tempfile()
  on.exit(unlink(file))
  e <- evalq(environment(), list(x = 1, x = 2), globalenv())
  # 'a' comes first, and is not to be assigned either
  ordinary <- list2env(list(a = "new", x = 3))
  active <- list2env(list(a = "new"))
  makeActiveBinding("x", global_fn(function() 4), active)
  for (hash in c(FALSE, TRUE)) {
    into <- new.env(hash = hash, parent = emptyenv())
    rws_save(file, e)
    rws_load(file, into)
    into$a <- "old"
    for (source in list(ordinary, active)) {
      rws_save(file, source)
      expect_error(rws_load(file, into), "target already has shadowed bindings")
      expect_identical(into$a, "old")
      values <- as.list(into)
      expect_identical(values[names(values) == "x"], list(x = 1, x = 2))
    }
  }
})

test_that("a name with shadowed bindings in the target stops the load before later values are read", {
  calls <- 0L
  unwrap <- function(x) {
    calls <<- calls + 1L
    x
  }
  rws_register_wrapper("after_shadowed", unclass, unwrap)
  on.exit(rws_unregister_wrapper("after_shadowed"))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  e <- evalq(environment(), list(x = 1, x = 2), globalenv())
  workspace <- list2env(list(x = 3, z = structure(4, class = "after_shadowed")))
  for (hash in c(FALSE, TRUE)) {
    into <- new.env(hash = hash, parent = emptyenv())
    rws_save(file, e)
    rws_load(file, into)
    rws_save(file, workspace)
    expect_error(rws_load(file, into), "target already has shadowed bindings for 'x'")
    expect_identical(calls, 0L)
    expect_identical(as.list(into), list(x = 1, x = 2))
  }
})

test_that("the header announces nested frames before a workspace load", {
  file <- tempfile()
  on.exit(unlink(file))
  frame <- evalq(environment(), list(x = 1, x = 2), globalenv())
  ws <- list2env(list(a = 1, z = frame))
  for (mode in c("none", "fast", "balanced", "compact")) {
    rws_save(file, ws, compress = mode)
    saved <- readBin(file, "raw", file.size(file))
    expect_true(has_feature(saved, "frame_cells"))
    repeated <- rws_serialize(frame, compress = mode)
    ordinary <- rws_serialize(list2env(list(a = 1), parent = emptyenv()), compress = mode)
    expect_true(has_feature(repeated, "frame_cells"))
    expect_false(has_feature(ordinary, "frame_cells"))
    expect_false(has_feature(ordinary, "shadowed"))

    # Simulate a reader that doesn't know the new bit.
    saved <- set_features(saved, "frame_cells", value = FALSE)
    end <- bitmap_end(saved)
    saved <- append(saved, as.raw(0x80), after = end)
    saved[11] <- as.raw(as.integer(saved[11]) + 1L)
    writeBin(saved, file)
    into <- list2env(list(a = 0))
    expect_error(rws_load(file, into), "format version")
    expect_identical(as.list(into), list(a = 0))
  }
})

test_that("a shadowed workspace binding must follow its visible binding", {
  file <- tempfile()
  on.exit(unlink(file))
  e <- evalq(environment(), list(x = 1, x = 2), globalenv())
  rws_save(file, e, compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  flags <- length(file_header(saved)) + c(4L, 18L)
  expect_identical(saved[flags], as.raw(c(0, 0x80)))
  saved[flags] <- rev(saved[flags])
  writeBin(saved, file)
  into <- list2env(list(x = 3))
  expect_error(rws_load(file, into), "invalid shadowed binding")
  expect_identical(into$x, 3)

  # A second visible binding for x must not overwrite the first.
  e <- evalq(environment(), list(x = 1, x = 2, y = 3), globalenv())
  rws_save(file, e, compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  flags <- length(file_header(saved)) + c(18L, 31L)
  expect_identical(saved[flags], as.raw(c(0x80, 0)))
  saved[flags] <- rev(saved[flags])
  writeBin(saved, file)
  expect_error(rws_load(file, into), "duplicate binding")
  expect_identical(as.list(into), list(x = 3))
})

test_that("a workspace cannot bind a name twice without marking one binding as shadowed", {
  file <- tempfile()
  on.exit(unlink(file))
  e <- list2env(list(qq = 1, qr = 2))
  lockBinding("qq", e)
  rws_save(file, e, compress = FALSE)
  saved <- readBin(file, "raw", file.size(file))
  at <- grepRaw("qr", saved, fixed = TRUE, all = TRUE)
  expect_length(at, 1L)
  saved[at + 1L] <- charToRaw("q")
  writeBin(saved, file)

  # The second binding would otherwise replace the first, and its lock.
  into <- list2env(list(z = 0))
  expect_error(rws_load(file, into), "duplicate binding")
  expect_identical(as.list(into), list(z = 0))
})

test_that("a shadowed name cannot occupy another hash chain", {
  e <- attached_copy(list(x = 1, x = 2))
  bytes <- rws_serialize(e, compress = FALSE)
  expect_serialized_alike(rws_unserialize(bytes), e)
  at <- length(file_header(bytes)) + 6L
  expect_identical(bytes[at + 0:3], as.raw(c(1, 2, 0xff, 1)))
  bytes[at] <- as.raw(2)
  expect_error(rws_unserialize(redigest(bytes)), "invalid shadowed binding count")

  # A declared table size of 2^21 is capped on read. The count of
  # occupied chains still has to fit the number of visible bindings.
  large <- c(bytes[seq_len(at - 2L)], as.raw(c(0x80, 0x80, 0x80, 1)), bytes[at:length(bytes)])
  expect_error(rws_unserialize(redigest(large)), "invalid shadowed binding count")
  large[at + 3L] <- as.raw(1)
  out <- rws_unserialize(redigest(large))
  expect_identical(as.list(out), as.list(e))
  expect_lt(env.profile(out)$size, 100L)
})

# A method must leave shared environments alone. Even a method that
# breaks that rule must not bypass checks on the caller's environment.
test_that("a workspace locked by an unwrap method cannot gain a hidden binding", {
  into <- new.env(parent = emptyenv())
  unwrap <- function(x) {
    lockEnvironment(into, bindings = FALSE)
    x
  }
  rws_register_wrapper("rws_lock_target", unclass, unwrap)
  on.exit(rws_unregister_wrapper("rws_lock_target"))
  hidden <- structure(2, class = "rws_lock_target")
  e <- evalq(environment(), list(x = 1, x = hidden), baseenv())
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, e)
  expect_error(rws_load(file, into), "locked environment")
  expect_identical(as.list(into), list())

  # A visible binding that can still be replaced waits for the check.
  into <- list2env(list(x = 0), parent = emptyenv())
  expect_error(rws_load(file, into), "shadowed bindings to a locked environment")
  expect_identical(as.list(into), list(x = 0))
})

test_that("an unwrap method cannot strand a new shadowed binding", {
  into <- new.env(parent = emptyenv())
  nested <- tempfile()
  file <- tempfile()
  on.exit(unlink(c(file, nested)))
  rws_save(nested, evalq(environment(), list(x = 1, x = 2), baseenv()))
  unwrap <- function(x) {
    rws_load(nested, into)
    x
  }
  rws_register_wrapper("rws_nested_load", unclass, unwrap)
  on.exit(rws_unregister_wrapper("rws_nested_load"), add = TRUE)
  value <- structure(3, class = "rws_nested_load")
  rws_save(file, list2env(list(x = value), parent = emptyenv()))
  expect_error(rws_load(file, into), "target already has shadowed bindings")
  expect_identical(as.list(into), list(x = 1, x = 2))
})

test_that("a hidden binding cannot take the place of the visible one during a save", {
  hidden <- structure(2, class = "rws_drop_visible")
  e <- attached_copy(list(x = hidden, x = 1))
  expect_identical(e$x, 1)
  wrap <- function(x) {
    rm(x, envir = e)
    unclass(x)
  }
  rws_register_wrapper("rws_drop_visible", wrap, identity)
  on.exit(rws_unregister_wrapper("rws_drop_visible"))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_write("previous", file)
  expect_error(rws_write(e, file), "binding changed")
  expect_identical(rws_read(file), "previous")
})

test_that("a later callback cannot release a hidden value before the writer commits", {
  e <- attached_copy(list(x = rep(as.raw(42), 32768L), x = 1))
  wrap <- function(x) {
    rm(x, envir = e)
    rm(x, envir = e)
    gc()
    unclass(x)
  }
  rws_register_wrapper("rws_drop_both", wrap, identity)
  on.exit(rws_unregister_wrapper("rws_drop_both"))
  trigger <- structure(1, class = "rws_drop_both")
  out <- rws_unserialize(rws_serialize(list(e, trigger), compress = "none"))
  expect_false(exists("x", envir = e, inherits = FALSE))
  expect_identical(out[[1L]]$x, 1)
  rm(x, envir = out[[1L]])
  expect_identical(out[[1L]]$x, rep(as.raw(42), 32768L))
})
