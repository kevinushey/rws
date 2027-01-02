test_that("a workspace round-trips through a file", {
  workspace <- new.env(parent = globalenv())
  workspace$x <- runif(100)
  workspace$y <- workspace$x
  workspace$.hidden <- "a"
  workspace$f <- function() length(x)
  environment(workspace$f) <- workspace

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  expect_invisible(rws_save(file, workspace))

  target <- new.env(parent = globalenv())
  names <- rws_load(file, target)
  expect_identical(names, ls(workspace, all.names = TRUE))
  expect_identical(target$x, workspace$x)
  expect_identical(target$.hidden, "a")
  expect_true(same_object(target$x, target$y))
})

test_that("compiled code that refers to the global environment goes where that is loaded", {
  # all of the global environment is saved
  skip_if_not(length(setdiff(ls(globalenv(), all.names = TRUE), ".Random.seed")) == 0L)
  on.exit(rm(list = c("value", "outer", "plain", "code", "nested"), envir = globalenv()))

  # a function that is in the code of another, and not there by name
  assign("value", "saved", globalenv())
  inner <- global_fn(function() value)
  outer <- compiler::cmpfun(as.function(list(as.call(list(inner))), envir = globalenv()))
  plain <- compiler::cmpfun(global_fn(function() value))
  expect_true(is_compiled(outer))
  assign("outer", outer, globalenv())
  assign("plain", plain, globalenv())

  # compiled code that is a value
  assign("code", compiler::compile(as.call(list(inner))), globalenv())

  # A function with an attribute that has two paths to what is under it,
  # and that 25 times over. R's compiler goes along every path, which is
  # why there are no more, and the time it takes is the measure of what
  # going along them all costs on this machine.
  shared <- list(1)
  for (i in 1:25)
    shared <- list(shared, shared)
  heavy <- structure(inner, shared = shared)
  compiling <- system.time(
    nested <- compiler::cmpfun(as.function(list(as.call(list(heavy))), envir = globalenv()))
  )[["elapsed"]]
  assign("nested", nested, globalenv())

  file <- tempfile(fileext = ".rws")
  empty <- tempfile(fileext = ".rws")
  on.exit(unlink(c(file, empty)), add = TRUE)
  rws_save(file, globalenv())
  rws_save(empty, new.env())

  # The best of three, so that a machine that is busy for a moment does
  # not fail this, and never less than was allowed when the limit was fixed.
  # An empty workspace saved alongside takes out what any save costs the
  # system, such as replacing the file, which on a GitHub Windows runner
  # can take more than the 0.2 s allowed.
  times <- replicate(3, c(
    system.time(rws_save(file, globalenv()))[["elapsed"]],
    system.time(rws_save(empty, new.env()))[["elapsed"]]
  ))
  saving <- min(times[1, ]) - min(times[2, ])
  expect_lt(saving, max(compiling / 4, 0.2))

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  assign("value", "loaded", target)
  expect_identical(target$outer(), "loaded")
  expect_identical(target$plain(), "loaded")
  expect_identical(environment(body(target$outer)[[1]]), target)

  # code that has only names in it is still compiled
  expect_true(is_compiled(target$plain))

  # and so is code that is a value, which goes on referring to the
  # global environment
  expect_identical(typeof(target$code), "bytecode")
  expect_identical(eval(target$code), "saved")
  utils::capture.output({
    loaded <- compiler::disassemble(target$code)
    saved <- compiler::disassemble(get("code", globalenv()))
  })
  expect_identical(loaded, saved)

  expect_identical(target$nested(), "loaded")
})

test_that("searching compiled constants stops at the C stack limit", {
  skip_if_not(length(setdiff(ls(globalenv(), all.names = TRUE), ".Random.seed")) == 0L)
  size <- Cstack_info()[["size"]]
  skip_if(is.na(size) || size > 8e6, "the C stack limit is unknown or too large")
  depth <- 100000L

  # The global environment at the end of the constant makes the writer
  # write the expression if the search finishes. A wrapper at the front
  # stops it before it could overflow while writing the list instead. An
  # error there would not: the object would be saved as it is.
  set_wrapper("rws_search", function(x) invokeRestart("finished"), identity)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  save <- function(x) {
    constant <- list(structure(1L, class = "rws_search"), x, globalenv())
    f <- compiler::cmpfun(as.function(list(call("quote", constant)), envir = globalenv()))
    assign("f", f, globalenv())
    on.exit(rm(f, envir = globalenv()))
    # A stack overflow can bypass the calling handlers in expect_error().
    tryCatch(
      withRestarts(rws_save(file, globalenv()), finished = function() "finished the search"),
      error = conditionMessage
    )
  }

  expect_identical(save(list()), "finished the search")
  x <- NULL
  for (i in seq_len(depth))
    x <- list(x)
  result <- save(x)
  skip_if(identical(result, "finished the search"), "the search fits this C stack")
  expect_match(result, "C stack")
})

test_that("a list that drops an element does not hide a reference to the global environment", {
  # all of the global environment is saved
  skip_if_not(length(setdiff(ls(globalenv(), all.names = TRUE), ".Random.seed")) == 0L)

  x <- forgetful_list(global_fn(function() value))
  f <- compiler::cmpfun(as.function(list(call("quote", x)), envir = globalenv()))
  assign("f", f, globalenv())
  file <- tempfile()
  on.exit({
    rm(f, envir = globalenv())
    unlink(file)
  })

  start_forgetting(x)
  rws_save(file, globalenv())
  target <- new.env()
  rws_load(file, target)

  # The search for the reference finds it in the second element, and the
  # expression goes out for R to compile where it is loaded.
  expect_false(is_compiled(target$f))
})

test_that("a function in an attribute of an ALTREP vector goes where the global environment is loaded", {
  # all of the global environment is saved
  skip_if_not(length(setdiff(ls(globalenv(), all.names = TRUE), ".Random.seed")) == 0L)
  on.exit(rm(list = c("value", "strings", "nested", "bare", "formatted", "labelled", "view", "direct"), envir = globalenv()))

  assign("value", "saved", globalenv())
  getter <- global_fn(function() value)

  # Vectors of strings that R has yet to make, with the function as an
  # attribute and inside one. They are what R lets have an attribute and
  # stay as they are: a sequence that it keeps as its ends is copied.
  strings <- as.character(1:1e5)
  attr(strings, "get") <- getter
  nested <- as.character(1:10)
  attr(nested, "get") <- list(1, list(getter))
  # A .Data attribute used to leave all the attributes to R's serialization.
  attr(nested, ".Data") <- 1L
  expect_true(is_altrep(strings))
  expect_true(is_altrep(nested))

  # One with the object bit and no class, whose attributes used to be left
  # to R's serialization as well (#869).
  bare <- as.character(1:10)
  class(bare) <- "rws_test"
  bare <- unserialize(rename_tag(serialize(bare, NULL), "class", "other"))
  attr(bare, "get") <- getter
  expect_true(is_altrep(bare) && is.object(bare) && is.null(attr(bare, "class")))

  # Vectors of a package's ALTREP class, whose methods see the attributes as
  # they are. The function is an attribute, and inside the class attribute.
  formatted <- formatted_state(c(10L, 255L))
  attr(formatted, "get") <- getter
  labelled <- fresh_state(1:3)
  attr(labelled, "class") <- structure("rws_test", get = getter)
  expect_true(is_altrep(formatted))
  expect_true(is_altrep(labelled))

  # And one that is hidden in a wrapper from the method for its class.
  hidden <- formatted_state(c(10L, 255L))
  attr(hidden, "get") <- getter
  attr(hidden, "class") <- c("rws_hidden", "hexmode")
  view <- hiding_view(hidden)
  expect_true(is_altrep(hidden) && same_object(altrep_data1(view), hidden))
  set_wrapper("rws_hidden", function(x) stop("called"), identity)

  assign("strings", strings, globalenv())
  assign("nested", nested, globalenv())
  assign("bare", bare, globalenv())
  assign("formatted", formatted, globalenv())
  assign("labelled", labelled, globalenv())
  assign("view", view, globalenv())
  assign("direct", getter, globalenv())

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file), add = TRUE)
  rws_save(file, globalenv(), compress = FALSE)

  # the strings are not in it: they are still to be made
  expect_lt(file.size(file), 1e5)

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  assign("value", "loaded", target)

  expect_identical(target$direct(), "loaded")
  expect_identical(attr(target$strings, "get")(), "loaded")
  expect_identical(attr(target$nested, "get")[[2]][[1]](), "loaded")
  expect_identical(environment(attr(target$strings, "get")), target)
  expect_identical(environment(attr(target$nested, "get")[[2]][[1]]), target)

  # the function is the one function that it was
  expect_true(same_object(attr(target$strings, "get"), target$direct))
  expect_true(same_object(attr(target$nested, "get")[[2]][[1]], target$direct))
  expect_true(same_object(attr(target$bare, "get"), target$direct))
  expect_true(same_object(attr(target$formatted, "get"), target$direct))
  expect_true(same_object(attr(attr(target$labelled, "class"), "get"), target$direct))
  expect_true(same_object(attr(altrep_data1(target$view), "get"), target$direct))

  # and the vectors are what they were
  expect_true(is_altrep(target$strings))
  expect_true(is_altrep(target$nested))
  expect_identical(names(attributes(target$strings)), "get")
  expect_identical(attr(target$nested, ".Data"), 1L)
  expect_identical(as.vector(target$strings), as.character(1:1e5))
  expect_identical(as.vector(target$nested), as.character(1:10))
  expect_true(is_altrep(target$bare) && is.object(target$bare))
  expect_identical(names(attributes(target$bare)), c("other", "get"))
  expect_true(is_altrep(target$formatted))
  expect_true(is_altrep(target$labelled))
  expect_true(is_altrep(altrep_data1(target$view)))
  expect_identical(as.integer(target$formatted), c(10L, 255L))
  expect_identical(as.integer(target$view), c(10L, 255L))
  expect_identical(class(target$formatted), "hexmode")
  expect_identical(as.integer(target$labelled), 1:3)
})

test_that("arguments that are not evaluated are evaluated where they are loaded", {
  # all of the global environment is saved
  skip_if_not(length(setdiff(ls(globalenv(), all.names = TRUE), ".Random.seed")) == 0L)
  on.exit(rm(list = c("value", "inner", "outer", "passed_on", "in_dots"), envir = globalenv()))

  assign("value", "saved", globalenv())
  assign("inner", global_fn(function(x) environment()), globalenv())
  assign("outer", global_fn(function(...) inner(...)), globalenv())

  # an argument passed on through dots, which is a promise for another
  # promise, and the dots themselves
  assign("passed_on", eval(quote(outer(value)), globalenv()), globalenv())
  assign("in_dots", eval(quote((function(...) environment())(value)), globalenv()), globalenv())

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file), add = TRUE)
  rws_save(file, globalenv())

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  assign("value", "loaded", target)
  expect_identical(target$passed_on$x, "loaded")
  expect_identical(eval(quote(..1), target$in_dots), "loaded")
})

test_that("the base environment can be saved", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))

  # its bindings are in the symbols themselves, and many of them are the
  # promises of a lazy-load database
  rws_save(file, baseenv())

  target <- new.env(parent = globalenv())
  names <- rws_load(file, target)
  expect_identical(names, ls(baseenv(), all.names = TRUE))
  for (name in c("pi", "paste", "-.Date", "sum", "letters"))
    expect_identical(target[[name]], get(name, baseenv()))
})

test_that("references to the saved environment follow the load", {
  workspace <- new.env(parent = globalenv())
  workspace$value <- 1
  workspace$f <- function() value
  environment(workspace$f) <- workspace
  workspace$self <- workspace

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  target <- new.env(parent = globalenv())
  rws_load(file, target)
  expect_true(same_object(environment(target$f), target))
  expect_true(same_object(target$self, target))

  target$value <- 2
  expect_identical(target$f(), 2)
})

test_that("bindings keep their kind in a workspace", {
  workspace <- new.env(parent = globalenv())
  workspace$locked <- 1
  lockBinding("locked", workspace)
  delayedAssign("delayed", stop("forced"), eval.env = workspace, assign.env = workspace)
  makeActiveBinding("active", global_fn(function() "active"), workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace, force = FALSE)

  target <- new.env(parent = globalenv())
  target$active <- "replaced by the active binding"
  rws_load(file, target)

  expect_true(bindingIsLocked("locked", target))
  expect_true(bindingIsActive("active", target))
  expect_identical(target$active, "active")
  expect_error(target$delayed, "forced")
})

test_that("workspace values and binding flags stay together through two doublings", {
  workspace <- new.env(parent = globalenv())
  keys <- sprintf("item%03d", 1:129)
  for (i in seq_along(keys))
    workspace[[keys[i]]] <- i
  for (key in keys[c(1, 64, 65, 128, 129)])
    lockBinding(key, workspace)

  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, workspace)
  target <- new.env(parent = globalenv())
  rws_load(file, target)

  expect_identical(mget(keys, target), mget(keys, workspace))
  expect_identical(
    vapply(keys, bindingIsLocked, NA, env = target),
    vapply(keys, bindingIsLocked, NA, env = workspace)
  )
})

test_that("a workspace with a locked binding can be loaded twice", {
  workspace <- list2env(list(a = 1, b = 2))
  lockBinding("b", workspace)
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, workspace)

  for (hash in c(TRUE, FALSE)) {
    target <- new.env(hash = hash)
    rws_load(file, target)
    target$a <- 10
    expect_identical(rws_load(file, target), c("a", "b"))
    expect_identical(target$a, 1)
    expect_identical(target$b, 2)
    expect_true(bindingIsLocked("b", target))

    # A matching lock set by the caller has the same effect.
    unlockBinding("b", target)
    target$b <- 20
    lockBinding("b", target)
    rws_load(file, target)
    expect_identical(target$b, 2)
    expect_true(bindingIsLocked("b", target))

    lockEnvironment(target, bindings = FALSE)
    expect_error(rws_load(file, target), "locked binding")
    expect_true(bindingIsLocked("b", target))
  }
})

test_that("a locked workspace name stops the load before reading its value or later ones", {
  calls <- 0L
  unwrap <- function(x) {
    calls <<- calls + 1L
    x
  }
  set_wrapper("after_lock", unclass, unwrap)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  wrapped <- structure(2, class = "after_lock")
  rws_save(file, list2env(list(a = 1, b = wrapped)))

  target <- list2env(list(a = 0))
  lockBinding("a", target)
  expect_error(rws_load(file, target), "locked binding")
  expect_identical(calls, 0L)
  expect_identical(target$a, 0)
  expect_true(bindingIsLocked("a", target))

  rws_save(file, list2env(list(a = wrapped)))
  expect_error(rws_load(file, target), "locked binding")
  expect_identical(calls, 0L)
  expect_identical(target$a, 0)
  expect_true(bindingIsLocked("a", target))
})

test_that("a locked replacement is decoded before unlocking and locked again immediately", {
  file <- tempfile()
  on.exit(unlink(file))
  workspace <- new.env()
  workspace$a <- 1
  workspace$b <- structure(list(root = workspace), class = "check_lock")
  workspace$c <- workspace$b
  workspace$c$second <- TRUE
  lockBinding("b", workspace)
  abandon <- FALSE
  unwrap <- function(x) {
    expect_true(bindingIsLocked("b", x$root))
    if (abandon)
      invokeRestart("abandoned")
    if (isTRUE(x$second))
      x$root$b
    else
      x$root$a
  }
  set_wrapper("check_lock", unclass, unwrap)
  rws_save(file, workspace)

  target <- list2env(list(a = 10, b = 20))
  lockBinding("b", target)
  # an error would only leave the object wrapped, but an interrupt or a
  # restart ends the load
  abandon <- TRUE
  expect_identical(withRestarts(rws_load(file, target), abandoned = function() "abandoned"), "abandoned")
  expect_identical(target$a, 10)
  expect_identical(target$b, 20)
  expect_true(bindingIsLocked("b", target))

  # The methods see the destination as it was before the load.
  abandon <- FALSE
  rws_load(file, target)
  expect_identical(target$a, 1)
  expect_identical(target$b, 10)
  expect_identical(target$c, 20)
  expect_true(bindingIsLocked("b", target))
})

test_that("a load that cannot assign every binding assigns none", {
  file <- tempfile()
  on.exit(unlink(file))

  for (mode in c("none", "fast", "balanced", "compact")) {
    rws_save(file, list2env(list(a = "new", z = "new")), mode)
    for (hash in c(TRUE, FALSE)) {
      target <- new.env(hash = hash)
      target$a <- "old"
      target$z <- "old"
      lockBinding("z", target)
      expect_error(rws_load(file, target), "locked binding for 'z'")
      expect_identical(c(target$a, target$z), c("old", "old"))
      expect_identical(sort(ls(target)), c("a", "z"))
    }
  }

  # In a locked environment, 'z' can be neither added nor changed between
  # an ordinary binding and an active one, and 'a' is assigned first.
  ordinary <- list2env(list(a = "new", z = "new"))
  active <- list2env(list(a = "new"))
  makeActiveBinding("z", global_fn(function() "new"), active)
  for (hash in c(TRUE, FALSE)) {
    rws_save(file, ordinary)
    target <- new.env(hash = hash)
    target$a <- "old"
    lockEnvironment(target)
    expect_error(rws_load(file, target), "cannot add binding of 'z' to a locked environment")
    expect_identical(ls(target), "a")
    expect_identical(target$a, "old")

    target <- new.env(hash = hash)
    target$a <- "old"
    makeActiveBinding("z", global_fn(function() "old"), target)
    lockEnvironment(target)
    expect_error(rws_load(file, target), "cannot remove binding of 'z' from a locked environment")
    expect_identical(c(target$a, target$z), c("old", "old"))
    expect_true(bindingIsActive("z", target))

    # bindings of the same kind can still be replaced
    target <- new.env(hash = hash)
    target$a <- "old"
    target$z <- "old"
    lockEnvironment(target)
    expect_identical(rws_load(file, target), c("a", "z"))
    expect_identical(c(target$a, target$z), c("new", "new"))

    rws_save(file, active)
    target <- new.env(hash = hash)
    target$a <- "old"
    target$z <- "old"
    lockEnvironment(target)
    expect_error(rws_load(file, target), "cannot remove binding of 'z' from a locked environment")
    expect_identical(c(target$a, target$z), c("old", "old"))
    expect_false(bindingIsActive("z", target))

    target <- new.env(hash = hash)
    target$a <- "old"
    makeActiveBinding("z", global_fn(function() "old"), target)
    lockEnvironment(target)
    expect_identical(rws_load(file, target), c("a", "z"))
    expect_identical(c(target$a, target$z), c("new", "new"))
    expect_true(bindingIsActive("z", target))
  }
})

test_that("a method that changes the destination while reading stops the load before any assignment", {
  file <- tempfile()
  on.exit(unlink(file))
  target <- list2env(list(a = "old", b = "old"))
  unwrap <- function(x) {
    lockBinding("b", target)
    unclass(x)
  }
  set_wrapper("lock_destination", unclass, unwrap)

  # 'b' can be replaced when its name is read, but not once 'c' is read,
  # and 'a' is assigned before it.
  c <- structure("new", class = "lock_destination")
  rws_save(file, list2env(list(a = "new", b = "new", c = c)))
  expect_error(rws_load(file, target), "locked binding for 'b'")
  expect_identical(sort(ls(target)), c("a", "b"))
  expect_identical(c(target$a, target$b), c("old", "old"))
})

test_that("what R code does while the bindings are assigned is checked", {
  # Where R has no R_removeVarFromFrame(), rws removes a binding by
  # calling rm(), and a tracer on rm() runs between two assignments:
  # here, between replacing the active binding of 'a' and assigning 'b'.
  file <- tempfile()
  nested <- tempfile()
  on.exit(unlink(c(file, nested)))
  rws_save(file, list2env(list(a = "new", b = "new")))
  rws_save(nested, evalq(environment(), list(b = 1, b = 2), baseenv()))

  called <- FALSE
  action <- function() NULL
  tracer <- function() {
    called <<- TRUE
    action()
  }
  suppressMessages(trace("rm", as.call(list(tracer)), print = FALSE, where = baseenv()))
  on.exit(suppressMessages(untrace("rm", where = baseenv())), add = TRUE)

  # The code locks 'b'.
  target <- new.env()
  makeActiveBinding("a", global_fn(function() "old"), target)
  target$b <- "old"
  action <- function() lockBinding("b", target)
  error <- tryCatch(rws_load(file, target), error = conditionMessage)
  skip_if_not(called, "bindings are removed without calling rm()")
  expect_match(error, "locked binding for 'b'")
  expect_true(bindingIsLocked("b", target))
  expect_identical(target$b, "old")

  # The code loads two bindings of 'b', and replacing the visible one
  # would strand the other.
  target <- new.env()
  makeActiveBinding("a", global_fn(function() "old"), target)
  target$b <- "old"
  action <- function() rws_load(nested, target)
  expect_error(rws_load(file, target), "target already has shadowed bindings for 'b'")
  values <- as.list(target)
  expect_identical(values[names(values) == "b"], list(b = 1, b = 2))
})

test_that("loaded values are not left looking shared", {
  skip_if(getRversion() < "4.0.0")
  file <- tempfile()
  on.exit(unlink(file))
  workspace <- list2env(list(x = runif(10), y = list(1, 2)))
  delayedAssign("forced", runif(10), assign.env = workspace)
  workspace$forced
  rws_save(file, workspace)

  target <- new.env()
  rws_load(file, target)
  expect_false(.Call(rws:::r_rws_maybe_shared, target[["x"]]))
  expect_false(.Call(rws:::r_rws_maybe_shared, target[["y"]]))
  expect_false(.Call(rws:::r_rws_maybe_shared, target[["forced"]]))
})

test_that("reloading keeps locked active bindings and promises", {
  workspace <- new.env(parent = baseenv())
  workspace$original <- 42
  delayedAssign("forced", original + 1, eval.env = workspace, assign.env = workspace)
  force(workspace$forced)
  makeActiveBinding("active", global_fn(function() "loaded"), workspace)
  lockBinding("forced", workspace)
  lockBinding("active", workspace)
  file <- tempfile()
  on.exit(unlink(file))
  rws_save(file, workspace)

  target <- new.env()
  rws_load(file, target)
  rws_load(file, target)
  expect_true(bindingIsActive("active", target))
  expect_true(bindingIsLocked("active", target))
  expect_identical(target$active, "loaded")
  target$original <- 0
  expect_identical(target$forced, 43)
  expect_identical(evalq(substitute(forced), target), quote(original + 1))
  expect_true(bindingIsLocked("forced", target))

  target <- list2env(list(active = 1))
  lockBinding("active", target)
  expect_error(rws_load(file, target), "locked binding")
  expect_false(bindingIsActive("active", target))
  expect_true(bindingIsLocked("active", target))
})

test_that("an active binding replaces one that is already there", {
  workspace <- new.env(parent = globalenv())
  makeActiveBinding("active", global_fn(function() "loaded"), workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  # in a hashed and in an unhashed frame, which R looks up differently
  for (hash in c(TRUE, FALSE)) {
    target <- new.env(hash = hash, parent = globalenv())
    makeActiveBinding("active", function() stop("the old binding was evaluated"), target)

    expect_error(rws_load(file, target), NA)
    expect_true(bindingIsActive("active", target))
    expect_identical(target$active, "loaded")
  }
})

test_that("a binding that is not active replaces an active one that is already there", {
  # the frame of a call, for an argument that was left out
  workspace <- global_fn(function(absent) environment())()
  workspace$value <- 42
  delayedAssign("delayed", "evaluated later", eval.env = workspace, assign.env = workspace)
  delayedAssign("forced", "evaluated", eval.env = workspace, assign.env = workspace)
  force(workspace$forced)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace, force = FALSE)

  # in a hashed and in an unhashed frame, which R looks up differently
  for (hash in c(TRUE, FALSE)) {
    target <- new.env(hash = hash, parent = globalenv())
    calls <- 0L
    for (name in c("absent", "delayed", "forced", "value")) {
      makeActiveBinding(name, function(value) {
        calls <<- calls + 1L
        "the old binding"
      }, target)
    }

    # the old bindings are not asked to take the values, which they could
    # as well ignore
    expect_identical(rws_load(file, target), c("absent", "delayed", "forced", "value"))
    expect_identical(calls, 0L)

    for (name in c("absent", "delayed", "forced", "value"))
      expect_false(bindingIsActive(name, target))
    expect_identical(target$value, 42)
    expect_true(eval(quote(missing(absent)), target))
    expect_identical(target$delayed, "evaluated later")
    expect_identical(target$forced, "evaluated")
    expect_identical(calls, 0L)
  }
})

test_that("an active binding that cannot be replaced is left as it was", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, list2env(list(value = 42)))

  calls <- 0L
  active <- function(value) {
    calls <<- calls + 1L
    "the old binding"
  }

  # a locked binding, which R does not change whether it is active or not
  target <- new.env(parent = globalenv())
  makeActiveBinding("value", active, target)
  lockBinding("value", target)
  expect_error(rws_load(file, target), "locked binding")
  expect_true(bindingIsActive("value", target))

  # and a locked environment, which does not let a binding be removed
  target <- new.env(parent = globalenv())
  makeActiveBinding("value", active, target)
  lockEnvironment(target)
  expect_error(rws_load(file, target))
  expect_true(bindingIsActive("value", target))

  # neither was asked to take the value
  expect_identical(calls, 0L)
})

test_that("loading an active binding leaves a locked ordinary binding alone", {
  workspace <- new.env(parent = globalenv())
  makeActiveBinding("x", global_fn(function() "loaded"), workspace)
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  for (hash in c(TRUE, FALSE)) {
    target <- new.env(hash = hash, parent = globalenv())
    target$x <- "ordinary"
    lockBinding("x", target)

    expect_error(rws_load(file, target), "locked binding")
    expect_true(bindingIsLocked("x", target))
    expect_false(bindingIsActive("x", target))
    expect_identical(target$x, "ordinary")
  }
})

test_that("a binding that cannot be removed is left as it was", {
  workspace <- new.env(parent = globalenv())
  makeActiveBinding("active", global_fn(function() "loaded"), workspace)

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  # an ordinary binding has to be removed to make way for an active one,
  # and a locked environment does not allow that
  target <- new.env(parent = globalenv())
  target$active <- "ordinary"
  lockEnvironment(target)

  expect_error(rws_load(file, target))
  expect_false(bindingIsActive("active", target))
  expect_identical(target$active, "ordinary")
})

test_that("changing a loaded object leaves the objects it is shared with alone", {
  workspace <- new.env(parent = globalenv())
  workspace$x <- c(1, 2, 3)
  workspace$y <- workspace$x
  workspace$l <- list(workspace$x, c(4, 5, 6))
  workspace$l[[3]] <- workspace$l[[2]]

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, workspace)

  # The changes come before anything looks at the bindings, because looking
  # is enough for R 3.6 to treat a value as shared from then on.
  target <- new.env(parent = globalenv())
  rws_load(file, target)
  evalq(y[1] <- 0, target)
  evalq(l[[2]][1] <- 0, target)

  expect_identical(target$y, c(0, 2, 3))
  expect_identical(target$x, c(1, 2, 3))
  expect_identical(target$l, list(c(1, 2, 3), c(0, 5, 6), c(4, 5, 6)))
})

test_that("saving replaces a file and leaves nothing else behind", {
  dir <- tempfile()
  dir.create(dir)
  on.exit(unlink(dir, recursive = TRUE))
  file <- file.path(dir, "workspace.rws")

  workspace <- new.env(parent = emptyenv())
  workspace$x <- 1
  rws_save(file, workspace)
  workspace$x <- 2
  rws_save(file, workspace)
  expect_identical(list.files(dir, all.files = TRUE, no.. = TRUE), "workspace.rws")

  target <- new.env(parent = emptyenv())
  rws_load(file, target)
  expect_identical(target$x, 2)
})

test_that("an empty workspace round-trips", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_save(file, new.env(parent = emptyenv()))

  target <- new.env(parent = emptyenv())
  expect_identical(rws_load(file, target), character())
  expect_identical(ls(target, all.names = TRUE), character())
})

test_that("single objects round-trip through a file", {
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))

  expect_invisible(rws_write(mtcars, file))
  expect_identical(rws_read(file), mtcars)
})
