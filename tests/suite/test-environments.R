test_that("special environments keep their identity", {
  expect_true(same_object(roundtrip(globalenv()), globalenv()))
  expect_true(same_object(roundtrip(baseenv()), baseenv()))
  expect_true(same_object(roundtrip(emptyenv()), emptyenv()))
  expect_true(same_object(roundtrip(.BaseNamespaceEnv), .BaseNamespaceEnv))
  expect_true(same_object(roundtrip(asNamespace("stats")), asNamespace("stats")))
  expect_true(same_object(roundtrip(as.environment("package:stats")), as.environment("package:stats")))
})

test_that("environments round-trip", {
  e <- new.env(parent = globalenv())
  e$x <- 1:3
  e$.hidden <- "a"
  e$nested <- new.env(parent = e)
  e$nested$y <- 2

  out <- roundtrip(e)
  expect_setequal(ls(out, all.names = TRUE), c("x", ".hidden", "nested"))
  expect_identical(out$x, 1:3)
  expect_identical(out$.hidden, "a")
  expect_identical(out$nested$y, 2)
  expect_true(same_object(parent.env(out), globalenv()))
  expect_true(same_object(parent.env(out$nested), out))
})

test_that("large environments round-trip", {
  e <- new.env(parent = emptyenv())
  for (i in 1:2000)
    assign(paste0("v", i), i, envir = e)

  out <- roundtrip(e)
  expect_identical(length(ls(out)), 2000L)
  expect_identical(mget(sort(ls(out)), out), mget(sort(ls(e)), e))
})

test_that("environment attributes and locks are preserved", {
  e <- structure(new.env(parent = emptyenv()), class = "custom", note = "a")
  e$x <- 1
  e$y <- 2
  lockBinding("x", e)
  lockEnvironment(e)

  out <- roundtrip(e)
  expect_identical(attributes(out), attributes(e))
  expect_true(environmentIsLocked(out))
  expect_true(bindingIsLocked("x", out))
  expect_false(bindingIsLocked("y", out))
})

test_that("an environment that refers to itself round-trips", {
  e <- new.env(parent = emptyenv())
  e$self <- e
  e$list <- list(e, e)

  out <- roundtrip(e)
  expect_true(same_object(out$self, out))
  expect_true(same_object(out$list[[1]], out))
  expect_true(same_object(out$list[[2]], out))
})

test_that("a child environment reachable from its parent round-trips", {
  parent <- new.env(parent = emptyenv())
  child <- new.env(parent = parent)
  parent$child <- child
  child$x <- 1

  out <- roundtrip(child)
  expect_identical(out$x, 1)
  expect_true(same_object(parent.env(out)$child, out))

  out <- roundtrip(parent)
  expect_true(same_object(parent.env(out$child), out))
})

test_that("a closure stored in its own environment round-trips", {
  e <- new.env(parent = globalenv())
  e$value <- 42
  f <- function() value
  environment(f) <- e
  e$f <- f

  out <- roundtrip(f)
  expect_identical(out(), 42)
  expect_true(same_object(environment(out)$f, out))
})

test_that("delayed promises are saved without being forced", {
  e <- new.env(parent = globalenv())
  delayedAssign(
    "p",
    {
      assign("forced", TRUE, envir = environment())
      42
    },
    eval.env = e,
    assign.env = e
  )

  out <- roundtrip(e)
  expect_false(exists("forced", envir = e, inherits = FALSE))
  expect_false(exists("forced", envir = out, inherits = FALSE))

  expect_identical(out$p, 42)
  expect_true(out$forced)
  expect_false(exists("forced", envir = e, inherits = FALSE))
})

test_that("an interrupted promise warns once when evaluation restarts", {
  e <- new.env(parent = baseenv())
  e$ready <- FALSE
  delayedAssign("x", if (ready) 42 else stop("boom"), eval.env = e, assign.env = e)
  expect_false(has_feature(rws_serialize(e), "promise_state"))
  expect_error(e$x, "boom")
  e$ready <- TRUE

  file <- tempfile()
  on.exit(unlink(file))
  for (mode in c("none", "fast", "balanced", "compact")) {
    bytes <- rws_serialize(e, compress = mode)
    expect_true(has_feature(bytes, "promise_state"))
    rws_save(file, e, compress = mode, force = FALSE)
    target <- new.env(parent = baseenv())
    rws_load(file, target)
    for (out in list(rws_unserialize(bytes), target)) {
      expect_serialized_alike(out, e)
      expect_warning(value <- out$x, "restarting interrupted promise evaluation")
      expect_identical(value, 42)
      expect_silent(out$x)
    }
  }
})

test_that("a snapshot taken while forcing a default cannot evaluate it again", {
  f <- global_fn(function(x = list(serialize(environment(), NULL), rws_serialize(environment()))) x)
  snapshot <- f()
  out <- rws_unserialize(snapshot[[2L]])
  expect_identical(serialize(out, NULL), snapshot[[1L]])
  expect_true(evalq(missing(x), out))
  expect_error(out$x, "promise already under evaluation")
})

test_that("an interrupted promise in dots keeps its state", {
  f <- global_fn(function(...) {
    try(..1, silent = TRUE)
    environment()
  })
  expect_kept(global_call(f, quote(stop("boom"))))
})

test_that("forced promises keep their value and expression", {
  f <- capture(1 + 2)
  g <- roundtrip(f)

  expect_identical(g(), 3)
  expect_identical(eval(quote(substitute(value)), environment(g)), quote(1 + 2))
})

test_that("a promise that only one binding holds keeps its attributes (#868)", {
  # R code cannot give a promise an attribute, but C code can. These are
  # environments of one variable, x, bound to a promise with the attribute
  # note: one that is unevaluated and one that has its value.
  header <- file_header(rws_serialize(NULL, "none"))
  promise <- function(...) {
    binding <- c(0x95, 0x05, 0, 0, 1, 0, 0x89, 0x0a, 0x78)
    note <- c(0x89, 0x22, as.integer(charToRaw("note")), 0x0c, 0)
    rws_unserialize(with_digest(c(header, as.raw(c(binding, 0xbc, ..., note, 0, 0x1f)))))
  }
  has_note <- function(env) length(grepRaw("note", serialize(env, NULL), fixed = TRUE)) == 1L

  for (env in list(promise(0x00, 0, 0x03), promise(0x01, 0, 0))) {
    expect_true(has_note(env))
    expect_kept(env)

    file <- tempfile()
    rws_save(file, env, force = FALSE)
    loaded <- new.env(parent = emptyenv())
    rws_load(file, loaded)
    unlink(file)
    expect_true(has_note(loaded))
  }
})

test_that("missing arguments stay missing", {
  f <- global_fn(function(x, y) environment())

  out <- roundtrip(f(y = 1))
  expect_true(eval(quote(missing(x)), out))
  expect_false(eval(quote(missing(y)), out))
  expect_identical(out$y, 1)
})

test_that("arguments left to their defaults are still missing, and keep their value and expression", {
  f <- global_fn(function(x = 1 + 2, y = stop("forced"), z) {
    force(x)
    environment()
  })

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(f(), compress = compress))
    expect_true(eval(quote(missing(x)), out))
    expect_true(eval(quote(missing(y)), out))
    expect_true(eval(quote(missing(z)), out))

    expect_identical(out$x, 3)
    expect_identical(eval(quote(substitute(x)), out), quote(1 + 2))
    expect_identical(eval(quote(substitute(y)), out), quote(stop("forced")))
    expect_error(out$y, "forced")
  }

  out <- roundtrip(f(x = 5, y = 6))
  expect_false(eval(quote(missing(x)), out))
  expect_false(eval(quote(missing(y)), out))
  expect_true(eval(quote(missing(z)), out))

  # an assignment makes an argument no longer missing
  g <- global_fn(function(x = 1) {
    x <- 2
    environment()
  })
  expect_false(eval(quote(missing(x)), roundtrip(g())))
})

test_that("environments keep their layout", {
  grown <- new.env(parent = emptyenv())
  for (i in 1:1000)
    assign(paste0("v", i), i, grown)

  emptied <- new.env(parent = emptyenv())
  for (i in 1:1000)
    assign(paste0("v", i), i, emptied)
  rm(list = paste0("v", 1:990), envir = emptied)

  small <- new.env(parent = emptyenv(), size = 5L)
  for (i in 1:4)
    assign(paste0("v", i), i, small)

  empty <- new.env(parent = emptyenv())
  large <- new.env(parent = emptyenv(), size = 1000L)
  plain <- list2env(stats::setNames(as.list(1:50), paste0("v", 1:50)), hash = FALSE, parent = emptyenv())
  frame <- global_call(
    global_fn(function(a, b = 2, ...) {
      z <- 1
      environment()
    }),
    1,
    k = 3
  )

  for (e in list(grown, emptied, small, empty, large, plain, frame)) {
    out <- roundtrip(e)
    expected <- unserialize(serialize(e, NULL))

    # the order of the bindings, and what R goes by to decide whether to
    # make a hash table larger
    expect_identical(names(out), names(e))
    expect_identical(as.list(out, all.names = TRUE), as.list(e, all.names = TRUE))
    expect_identical(env.profile(out), env.profile(expected))
    expect_serialized_alike(out, e)
  }
})

test_that("a table far larger than the input is not made, compressed or not", {
  e <- new.env(parent = emptyenv(), size = 1100000L)
  expect_identical(env.profile(e)$size, 1100000L)

  for (compress in c(FALSE, TRUE)) {
    out <- rws_unserialize(rws_serialize(e, compress = compress))
    expect_lt(env.profile(out)$size, 100L)
  }
})

test_that("a hash table with chains in use that its bindings cannot fill is rejected", {
  e <- new.env(parent = emptyenv(), size = 29L)
  e$a <- 1
  bytes <- rws_serialize(e, compress = FALSE)

  # the size of the table, and the number of its chains in use
  at <- which(bytes[-length(bytes)] == as.raw(29) & bytes[-1] == as.raw(1))
  expect_length(at, 1L)

  # a binding and no chain, and a binding in two chains
  bytes[[at + 1L]] <- as.raw(0)
  expect_error(rws_unserialize(redigest(bytes)), "invalid hash table")
  bytes[[at + 1L]] <- as.raw(2)
  expect_error(rws_unserialize(redigest(bytes)), "invalid hash table")

  # a chain and no binding
  bytes <- rws_serialize(new.env(parent = emptyenv(), size = 29L), compress = FALSE)
  at <- which(bytes[-length(bytes)] == as.raw(29) & bytes[-1] == as.raw(0))
  expect_length(at, 1L)
  expect_identical(env.profile(rws_unserialize(bytes))$size, 29L)

  bytes[[at + 1L]] <- as.raw(1)
  expect_error(rws_unserialize(redigest(bytes)), "invalid hash table")
})

test_that("an environment with more bindings than a new table takes keeps its layout", {
  # names that share 10 of a table's 29 chains
  pool <- sprintf("v%03d", 1:400)
  chain <- integer(length(pool))
  for (i in seq_along(pool)) {
    probe <- new.env(parent = emptyenv(), size = 29L)
    assign(pool[[i]], i, probe)
    chain[[i]] <- which(env.profile(probe)$counts == 1L)
  }
  pool <- pool[chain <= 10L][1:100]

  crowded <- new.env(parent = emptyenv(), size = 29L)
  makeActiveBinding("a001", global_fn(function() "one"), crowded)
  makeActiveBinding("a002", global_fn(function() "two"), crowded)

  # R lets a table that it has read fill further than one that it made
  for (i in seq_along(pool)) {
    if (i %% 10L == 0L)
      crowded <- unserialize(serialize(crowded, NULL))
    assign(pool[[i]], i, crowded)
  }

  nms <- names(crowded)
  for (name in nms[c(TRUE, FALSE, FALSE)])
    lockBinding(name, crowded)

  # the reader has to go about it in more than two steps
  profile <- env.profile(crowded)
  expect_identical(profile$size, 29L)
  expect_gt(length(nms) - profile$nchains, 24)

  out <- roundtrip(crowded)
  expected <- unserialize(serialize(crowded, NULL))
  expect_identical(names(out), nms)
  expect_identical(env.profile(out), env.profile(expected))
  expect_identical(as.list(out, all.names = TRUE), as.list(crowded, all.names = TRUE))
  expect_identical(
    vapply(nms, bindingIsLocked, NA, env = out),
    vapply(nms, bindingIsLocked, NA, env = crowded)
  )
  expect_identical(
    vapply(nms, bindingIsActive, NA, env = out),
    vapply(nms, bindingIsActive, NA, env = crowded)
  )

  # and R makes the table larger when it would have
  assign("another", 1, out)
  assign("another", 1, expected)
  expect_identical(env.profile(out), env.profile(expected))

  # bindings are written last to first; one past the first 24 gets the
  # name of the first
  bytes <- rws_serialize(crowded, compress = FALSE)
  from <- charToRaw(nms[[length(nms) - 24L]])
  to <- charToRaw(nms[[length(nms)]])
  at <- grepRaw(from, bytes, fixed = TRUE, all = TRUE)
  expect_length(at, 1L)
  expect_identical(length(from), length(to))
  bytes[at + seq_along(to) - 1L] <- to
  expect_error(rws_unserialize(redigest(bytes)), "duplicate binding")

  # An earlier empty table can consume the stream's size allowance.
  # The later table must still reject a repeated visible binding.
  outer <- list(new.env(parent = emptyenv(), size = 2^20), crowded)
  bytes <- rws_serialize(outer, compress = FALSE)
  at <- grepRaw(from, bytes, fixed = TRUE, all = TRUE)
  expect_length(at, 1L)
  bytes[at + seq_along(to) - 1L] <- to
  expect_error(rws_unserialize(redigest(bytes)), "duplicate binding")
})

test_that("a fitted table still rejects duplicate visible bindings", {
  candidates <- character()
  for (i in 1:1200) {
    name <- sprintf("v%04d", i)
    probe <- new.env(parent = emptyenv(), size = 29L)
    assign(name, i, probe)
    if (which(env.profile(probe)$counts == 1L) == 1L)
      candidates <- c(candidates, name)
    if (length(candidates) == 27L)
      break
  }
  skip_if(length(candidates) < 27L, "not enough names share one hash chain")

  crowded <- new.env(parent = emptyenv(), size = 29L)
  for (i in seq_along(candidates)) {
    if (i %% 5L == 0L)
      crowded <- unserialize(serialize(crowded, NULL))
    assign(candidates[[i]], i, crowded)
  }
  expect_identical(env.profile(crowded)$size, 29L)
  expect_identical(which(env.profile(crowded)$counts > 0L), 1L)

  outer <- list(new.env(parent = emptyenv(), size = 2^20), crowded)
  bytes <- rws_serialize(outer, compress = FALSE)
  # The fitted table grows while R inserts these bindings.
  expect_gt(env.profile(rws_unserialize(bytes)[[2L]])$size, 29L)
  nms <- names(crowded)
  from <- charToRaw(nms[[length(nms) - 24L]])
  to <- charToRaw(nms[[length(nms)]])
  at <- grepRaw(from, bytes, fixed = TRUE, all = TRUE)
  expect_length(at, 1L)
  bytes[at + seq_along(to) - 1L] <- to
  expect_error(rws_unserialize(redigest(bytes)), "binding")
})

test_that("a forced promise keeps its environment, or the lack of one", {
  e <- new.env(parent = emptyenv())
  delayedAssign("x", 1 + 1, assign.env = e)
  force(e$x)

  # R's unserialize() gives a promise without an environment baseenv(), as
  # the promises in a package's lazy-load database have
  read_by_r <- unserialize(serialize(e, NULL))
  skip_if(identical(serialize(read_by_r, NULL), serialize(e, NULL)))

  expect_serialized_alike(roundtrip(e), e)
  expect_serialized_alike(roundtrip(read_by_r), read_by_r)
})

test_that("promises given their value by dispatch round-trip as they are", {
  # dispatch from a primitive gives the promise for the object its value
  # without forcing it, which leaves it its environment, and the method's
  # argument is another promise around that one
  registerS3method("[", "rws_promise_test", global_fn(function(x, i) environment()))
  caller <- global_fn(function() {
    obj <- structure(list(1), class = "rws_promise_test")
    obj[1]
  })
  frame <- caller()

  # before anything else has been near the promises
  before <- serialize(frame, NULL)

  # the promise that has its value has no environment, and R's
  # unserialize() would give it the base environment
  out <- roundtrip(frame)
  expect_identical(serialize(frame, NULL), before)
  expect_identical(serialize(out, NULL), before)
  expect_identical(eval(quote(x), out), structure(list(1), class = "rws_promise_test"))
})

test_that("an environment that was read can be added to", {
  e <- new.env(parent = emptyenv(), size = 5L)
  for (i in 1:4)
    assign(paste0("v", i), i, e)

  out <- roundtrip(e)
  for (i in 5:500)
    assign(paste0("v", i), i, out)

  expect_identical(sort(names(out)), sort(paste0("v", 1:500)))
  expect_identical(out$v3, 3L)
  expect_identical(out$v500, 500L)
  expect_gt(env.profile(out)$size, 400)
})

test_that("dots round-trip", {
  f <- global_fn(function(...) environment())

  out <- roundtrip(f(1, b = 2 + 3))
  expect_identical(eval(quote(list(...)), out), list(1, b = 5))

  out <- roundtrip(f())
  expect_identical(eval(quote(list(...)), out), list())

  # names, an argument that was left out, and arguments that are not
  # evaluated by being written or read
  counter <- new.env(parent = globalenv())
  counter$n <- 0
  frame <- eval(as.call(list(f, quote(n <- n + 1), quote(expr = ), named = quote(n <- n + 10))), counter)
  out <- roundtrip(frame)
  expect_serialized_alike(out, frame)
  expect_identical(counter$n, 0)

  # evaluated once, and in the environment that was read
  expect_identical(eval(quote(...length()), out), 3L)
  if (getRversion() >= "4.1.0")
    expect_identical(eval(quote(...names()), out)[[3]], "named")
  expect_identical(eval(quote(..3), out), 10)
  expect_identical(eval(quote(..3), out), 10)
  expect_identical(counter$n, 0)
})

test_that("an argument passed on through dots is still one promise", {
  scope <- new.env(parent = globalenv())
  scope$n <- 0
  scope$inner <- function(x) environment()
  scope$outer <- function(...) list(environment(), inner(...))
  environment(scope$inner) <- scope
  environment(scope$outer) <- scope

  frames <- eval(quote(outer(n <- n + 1)), scope)
  out <- roundtrip(frames)
  expect_serialized_alike(out, frames)

  # evaluated once, whichever of the two frames asks first
  read <- parent.env(out[[2]])
  expect_identical(read$n, 0)
  expect_identical(out[[2]]$x, 1)

  # From R 4.0 on, what is passed on is a new promise whose code is the one
  # that came in. R 3.6 passes on the promise itself, which the binding and
  # the dots list then both hold.
  expect_identical(eval(quote(..1), out[[1]]), 1)
  expect_identical(read$n, 1)

  # as it is in what was written
  expect_identical(frames[[2]]$x, 1)
  expect_identical(eval(quote(..1), frames[[1]]), 1)
  expect_identical(scope$n, 1)
})

test_that("the value of an argument in dots is shared with the rest", {
  f <- global_fn(function(...) {
    ..1
    environment()
  })
  scope <- new.env(parent = globalenv())
  scope$y <- runif(100)

  # a promise that has its value, and a value that needed no promise
  l <- list(scope$y, eval(as.call(list(f, quote(y))), scope), global_call(f, scope$y))
  out <- roundtrip(l)
  expect_identical(out[[1]], scope$y)
  expect_true(same_object(eval(quote(..1), out[[2]]), out[[1]]))
  expect_true(same_object(eval(quote(..1), out[[3]]), out[[1]]))
})

test_that("active bindings are saved without being evaluated", {
  e <- new.env(parent = emptyenv())
  counter <- new.env(parent = emptyenv())
  counter$n <- 0

  fn <- function() {
    counter$n <- counter$n + 1
    counter$n
  }
  environment(fn) <- list2env(list(counter = counter), parent = baseenv())
  makeActiveBinding("active", fn, e)

  out <- roundtrip(e)
  expect_identical(counter$n, 0)
  expect_true(bindingIsActive("active", out))
  expect_identical(out$active, 1)
  expect_identical(out$active, 2)
  expect_identical(counter$n, 0)
})

test_that("telling a namespace from other environments evaluates no active binding", {
  evaluated <- global_fn(function() stop("the binding was evaluated"))

  # an environment is a namespace if '.__NAMESPACE__.' in it is an
  # environment that has a 'spec', and either can be an active binding
  marked <- new.env(parent = baseenv())
  makeActiveBinding(".__NAMESPACE__.", evaluated, marked)

  info <- new.env(parent = baseenv())
  makeActiveBinding("spec", evaluated, info)
  described <- new.env(parent = baseenv())
  assign(".__NAMESPACE__.", info, described)

  for (env in list(marked, described)) {
    expect_error(out <- roundtrip(list(env, env)), NA)
    expect_true(same_object(out[[1]], out[[2]]))
    expect_identical(ls(out[[1]], all.names = TRUE), ".__NAMESPACE__.")

    # R's own serialization would call the binding before asking the hook.
    x <- as.character(1:10)
    attr(x, ".Data") <- env
    out <- roundtrip(list(x, env))
    expect_true(is_altrep(out[[1]]))
    expect_true(same_object(attr(out[[1]], ".Data"), out[[2]]))
  }
  expect_true(bindingIsActive(".__NAMESPACE__.", out <- roundtrip(marked)))
  expect_error(get(".__NAMESPACE__.", out), "the binding was evaluated")
  expect_true(bindingIsActive("spec", get(".__NAMESPACE__.", roundtrip(described))))

  # The environment that is saved is asked too, when it has compiled code.
  # Code with a function in it that refers to that environment is where
  # R's own serialization would ask, and it is not given the chance.
  for (direct in c(TRUE, FALSE)) {
    workspace <- new.env(parent = globalenv())
    workspace$value <- "saved"
    inner <- function() value
    environment(inner) <- workspace
    workspace$outer <- compiler::cmpfun(as.function(list(as.call(list(inner))), envir = workspace))
    workspace$plain <- compiler::cmpfun(sourceless_fn())
    expect_true(is_compiled(workspace$outer))
    expect_true(is_compiled(workspace$plain))

    # after the code is compiled: R's compiler asks as well
    if (direct) {
      makeActiveBinding(".__NAMESPACE__.", evaluated, workspace)
    } else {
      info <- new.env(parent = baseenv())
      makeActiveBinding("spec", evaluated, info)
      assign(".__NAMESPACE__.", info, workspace)
    }

    file <- tempfile(fileext = ".rws")
    expect_error(rws_save(file, workspace), NA)

    target <- new.env(parent = globalenv())
    expect_identical(rws_load(file, target), c(".__NAMESPACE__.", "outer", "plain", "value"))
    unlink(file)

    # and so the binding goes before the functions are called
    expect_identical(bindingIsActive(".__NAMESPACE__.", target), direct)
    rm(".__NAMESPACE__.", envir = target)

    target$value <- "loaded"
    expect_identical(target$outer(), "loaded")
    expect_identical(target$plain(1), 2)
    expect_true(is_compiled(target$plain))
  }
})

test_that("an environment that is made like a namespace is written as one", {
  # what R goes by, and so what is read is the namespace of that name
  info <- new.env(parent = baseenv())
  info$spec <- c(name = "stats", version = as.character(getRversion()))
  lookalike <- new.env(parent = baseenv())
  assign(".__NAMESPACE__.", info, lookalike)

  expect_true(isNamespace(lookalike))
  expect_true(same_object(roundtrip(lookalike), asNamespace("stats")))

  # a promise is not looked through, by R or here
  delayed <- new.env(parent = baseenv())
  delayedAssign(".__NAMESPACE__.", info, eval.env = environment(), assign.env = delayed)
  expect_false(isNamespace(delayed))
  expect_false(same_object(roundtrip(delayed), asNamespace("stats")))
})

test_that("a user-defined database is refused as what it is", {
  db <- database_env()
  expect_identical(class(db), "UserDefinedDatabase")
  refused <- "cannot save a user-defined database environment"

  # itself, in a list, as the parent of an environment and as the
  # environment of a function
  child <- new.env(parent = db)
  fn <- function() NULL
  environment(fn) <- db
  for (x in list(db, list(1, db), child, fn)) {
    expect_error(rws_serialize(x), refused)
    expect_identical(class(tryCatch(rws_serialize(x), error = identity))[[1]], "rws_error")
  }

  # as a variable of a workspace, and as the workspace, which is not
  # asked for its variables first
  file <- tempfile()
  on.exit(unlink(file))
  holder <- new.env()
  holder$db <- db
  listings <- database_listings()
  expect_error(rws_save(file, holder), refused)
  expect_error(rws_save(file, db), refused)
  expect_error(rws_save(file, db, force = FALSE), refused)
  expect_error(rws_write(db, file), refused)
  expect_false(file.exists(file))
  expect_identical(database_listings(), listings)
  expect_identical(ls(db), character())
  expect_identical(database_listings(), listings + 1L)
})

test_that("a user-defined database is refused as a workspace without HASHTAB", {
  .Call(rws:::r_rws_hide_internals, "HASHTAB")
  on.exit(.Call(rws:::r_rws_restore_internals, "HASHTAB"))

  # under an R that needs HASHTAB, this is the test above once more
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  expect_error(rws_save(file, database_env()), "cannot save a user-defined database environment")
  expect_false(file.exists(file))
})

test_that("a variable that C code left without a value is refused by name", {
  refused <- "no binding for 'b'"
  file <- tempfile()
  on.exit(unlink(file))

  for (hash in c(FALSE, TRUE)) {
    e <- new.env(hash = hash, parent = emptyenv())
    e$a <- 1
    e$b <- 2
    e$c <- 3
    unbind_cell(e, "b")

    expect_error(rws_serialize(e), refused)
    expect_error(rws_serialize(list(e)), refused)
    expect_identical(class(tryCatch(rws_serialize(e), error = identity))[[1]], "rws_error")
    expect_error(rws_save(file, e), refused)
    expect_false(file.exists(file))
  }

  # in a frame that is written cell by cell
  e <- evalq(environment(), pairlist(a = 1, b = 2, a = 3), globalenv())
  unbind_cell(e, "b")
  expect_error(rws_serialize(e), refused)
})

# What 'x' is bound to in an environment with no other binding: a promise
# of 'code' that is yet to be evaluated, and has no environment.
bound_without_environment <- function(code) {
  env <- new.env(parent = emptyenv())
  # not from a variable, which would be a second reference to the promise
  # and have it written as an object
  assign("x", .Call(rws:::r_rws_without_environment, "promise", code), envir = env)
  env
}

# The one byte that NULL, or an environment that every session has, is
# written as.
item_byte <- function(x) {
  bytes <- without_digest(rws_serialize(x, compress = FALSE))
  item <- bytes[-seq_along(file_header(bytes))]
  expect_length(item, 2L)
  item[1L]
}

# The bytes of 'x' with NULL in place of an environment, which is 'at'
# bytes into the items, or that many back from the marker that ends them
# when negative.
written_with_null <- function(x, at) {
  bytes <- without_digest(rws_serialize(x, compress = FALSE))
  at <- if (at > 0L) length(file_header(bytes)) + at else length(bytes) + at
  expect_true(bytes[at] %in% c(item_byte(baseenv()), item_byte(emptyenv())))
  bytes[at] <- item_byte(NULL)
  with_digest(bytes)
}

# Rf_allocSExp() leaves NULL where an environment, a closure or a promise
# refers to an environment. R's unserialize() does not read NULL back: it
# puts the base environment there, and from R 4.5.0 the empty environment
# as the parent of an environment.
test_that("an object that C code left without an environment is read as R reads it", {
  env <- without_environment("environment")
  assign("value", 1:3, envir = env)
  # a function is defined in the environment its definition is evaluated in
  code <- quote(environment(function() NULL))
  objects <- list(
    environment = env,
    closure = without_environment("closure"),
    promise = without_environment("promise", code),
    binding = bound_without_environment(code),
    # igraph 1.5.0 kept one as the tenth element of every graph
    graph = list(10, FALSE, env)
  )

  for (name in names(objects)) {
    x <- objects[[name]]
    read_by_r <- unserialize(serialize(x, NULL))
    for (mode in c("none", "fast", "balanced", "compact"))
      expect_serialized_alike(rws_unserialize(rws_serialize(x, compress = mode)), read_by_r)
  }

  out <- roundtrip(objects)
  expect_identical(out$environment$value, 1:3)
  expect_true(same_object(out$graph[[3L]], out$environment))
  parent <- if (getRversion() >= "4.5.0") emptyenv() else baseenv()
  expect_true(same_object(parent.env(out$environment), parent))
  expect_true(same_object(environment(out$closure), baseenv()))
  expect_null(out$closure())
  expect_true(same_object(out$binding$x, baseenv()))

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, list2env(objects), force = FALSE)
  target <- new.env()
  expect_setequal(rws_load(file, target), names(objects))
  expect_serialized_alike(as.list(target, sorted = TRUE), unserialize(serialize(objects[order(names(objects))], NULL)))
})

test_that("a reader refuses NULL in place of an environment", {
  env <- without_environment("environment")
  assign("value", 1:3, envir = env)
  code <- quote(environment(function() NULL))

  # the parent is the first thing in an environment
  expect_error(rws_unserialize(written_with_null(env, 2L)), "invalid parent environment")

  # the environment is the last thing in a closure but for its marker,
  # and the last thing in a promise
  closure <- without_environment("closure")
  expect_error(rws_unserialize(written_with_null(closure, -2L)), "invalid closure environment")

  promise <- without_environment("promise", code)
  expect_error(rws_unserialize(written_with_null(promise, -1L)), "invalid promise environment")

  binding <- bound_without_environment(code)
  expect_error(rws_unserialize(written_with_null(binding, -1L)), "invalid promise environment")

  # A forced promise that has an environment says so. R forgets the
  # environment of a promise it forces, and unserialize() gives such a
  # promise the base environment.
  forced <- new.env(parent = emptyenv())
  delayedAssign("x", 1 + 1, assign.env = forced)
  force(forced$x)
  read_by_r <- unserialize(serialize(forced, NULL))
  skip_if(identical(serialize(read_by_r, NULL), serialize(forced, NULL)))
  expect_error(rws_unserialize(written_with_null(read_by_r, -1L)), "invalid promise environment")
})
