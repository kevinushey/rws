test_that("a wrapper can restore a live external pointer", {
  handle <- function(label) {
    ptr <- .Call(rws:::r_rws_new_extptr, NULL, NULL)
    structure(ptr, class = "rws_handle", label = label)
  }
  x <- handle("example")
  plain <- rws_serialize(x)

  rws_register_wrapper("rws_handle", function(x) attr(x, "label"), handle)
  on.exit(rws_unregister_wrapper("rws_handle"))

  # A registration applies only to objects that were written with it.
  expect_true(.Call(rws:::r_rws_extptr_is_null, rws_unserialize(plain)))

  for (compress in c(FALSE, TRUE)) {
    file <- tempfile()
    rws_write(x, file, compress = compress)
    restored <- rws_read(file)
    unlink(file)

    expect_s3_class(restored, "rws_handle")
    expect_identical(attr(restored, "label"), "example")
    expect_false(.Call(rws:::r_rws_extptr_is_null, restored))
    expect_serialized_as_written(x, compress)
  }
})

test_that("a representation is written once and shares data with other objects", {
  wrapped <- unwrapped <- 0L
  wrap <- function(x) {
    wrapped <<- wrapped + 1L
    x$value
  }
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    structure(list(value = value), class = "rws_cached")
  }
  rws_register_wrapper("rws_cached", wrap, unwrap)
  on.exit(rws_unregister_wrapper("rws_cached"))

  value <- runif(1000)
  x <- structure(list(value = value, cache = runif(10000)), class = "rws_cached")
  items <- list(x, list(x), structure(1, cached = x), value)
  for (compress in c(FALSE, TRUE)) {
    wrapped <- unwrapped <- 0L
    bytes <- rws_serialize(items, compress)
    out <- rws_unserialize(bytes)
    expect_lt(length(bytes), 10000)
    expect_identical(wrapped, 1L)
    expect_identical(unwrapped, 1L)
    expect_true(same_object(out[[1]], out[[2]][[1]]))
    expect_true(same_object(out[[1]], attr(out[[3]], "cached")))
    expect_true(same_object(out[[1]]$value, out[[4]]))
    expect_null(out[[1]]$cache)
    expect_identical(out[[1]]$value, value)
  }
})

test_that("an unshared pairlist tail uses its wrapper to restore a live pointer", {
  make_tail <- function(value) {
    ptr <- .Call(rws:::r_rws_new_extptr, NULL, NULL)
    structure(pairlist(value), class = "rws_tail", handle = ptr)
  }
  wrap <- function(x) {
    wrapped <<- wrapped + 1L
    x[[1]]
  }
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    make_tail(value)
  }
  register <- function(x) {
    rws_register_wrapper("rws_tail", wrap, unwrap)
    1
  }
  rws_register_wrapper("rws_head", register, identity)
  on.exit({
    rws_unregister_wrapper("rws_head")
    rws_unregister_wrapper("rws_tail")
  })

  for (late in c(FALSE, TRUE)) {
    wrapped <- unwrapped <- 0L
    head <- if (late) structure(1, class = "rws_head") else register(1)
    # Keeping a separate reference to the tail would already start a new run.
    out <- roundtrip(cons(head, make_tail(42)))
    rws_unregister_wrapper("rws_tail")
    expect_identical(wrapped, 1L)
    expect_identical(unwrapped, 1L)
    expect_identical(cdr(out)[[1]], 42)
    expect_false(.Call(rws:::r_rws_extptr_is_null, attr(cdr(out), "handle")))
  }
})

test_that("an unwrapped classed pairlist tail keeps its attributes without an extra id", {
  rws_register_wrapper("rws_other", function(x) stop("unexpected wrapper"), identity)
  on.exit(rws_unregister_wrapper("rws_other"))

  plain <- function() structure(pairlist(42), class = "rws_plain", label = "tail")
  bytes <- rws_serialize(cons(NULL, plain()), compress = FALSE)
  expect_identical(cdr(rws_unserialize(bytes)), plain())
  if (getRversion() >= "4.0.0") {
    # The first run has three header bytes, the cell flags and a NULL.
    # The next tag is a pairlist without the shared bit.
    expect_identical(bytes[[length(file_header(bytes)) + 6L]], as.raw(0x13))
  }
})

test_that("a shared pairlist tail uses its wrapper once in either order", {
  make_tail <- function(x) structure(pairlist(x), class = "rws_tail")
  wrap <- function(x) {
    wrapped <<- wrapped + 1L
    x[[1]]
  }
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    make_tail(value)
  }
  rws_register_wrapper("rws_tail", wrap, unwrap)
  on.exit(rws_unregister_wrapper("rws_tail"))

  tail <- make_tail("value")
  # A dimension on the head must not make the writer skip a wrapper
  # on a later cell when it groups the cells of a pairlist.
  head <- cons(1, tail)
  array <- cons(1, tail)
  attr(array, "dim") <- 2L
  for (x in list(head, array)) {
    items <- list(x, tail)
    for (tail_first in c(FALSE, TRUE)) {
      wrapped <- unwrapped <- 0L
      out <- roundtrip(if (tail_first) rev(items) else items)
      if (tail_first)
        out <- rev(out)
      expect_identical(wrapped, 1L)
      expect_identical(unwrapped, 1L)
      expect_identical(out, items)
      expect_true(same_object(cdr(out[[1]]), out[[2]]))
    }
  }
})

test_that("workspace bindings and nested wrappers share the restored object", {
  box <- function(x) structure(list(value = x), class = "rws_box")
  rws_register_wrapper("rws_box", function(x) x$value, box)
  rws_register_wrapper("rws_inner", function(x) NULL, function(x) new.env(parent = emptyenv()))
  on.exit({
    rws_unregister_wrapper("rws_box")
    rws_unregister_wrapper("rws_inner")
  })

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  env <- new.env(parent = emptyenv())
  env$inner <- structure(1, class = "rws_inner")
  env$a <- env$b <- box(env$inner)
  env$self <- box(env)
  delayedAssign("lazy", stop("forced"), assign.env = env)
  makeActiveBinding("active", function() stop("called"), env)

  for (compress in c(FALSE, TRUE)) {
    rws_save(file, env, compress, force = FALSE)
    out <- new.env(parent = emptyenv())
    expect_identical(rws_load(file, out), ls(env))
    expect_true(same_object(out$a, out$b))
    expect_true(is.environment(out$inner))
    expect_identical(out$a$value, out$inner)
    expect_identical(out$self$value, out)
    expect_true(bindingIsActive("active", out))
  }
})

test_that("the first matching explicit class chooses both methods", {
  x <- structure(1, class = c("other", "rws_child", "rws_parent"))
  plain <- rws_serialize(mtcars)
  rws_register_wrapper("rws_parent", function(x) 1, function(x) "parent")
  on.exit(rws_unregister_wrapper("rws_parent"))
  parent <- rws_serialize(x)

  rws_register_wrapper("rws_child", function(x) 1, function(x) "child")
  on.exit(rws_unregister_wrapper("rws_child"), add = TRUE)
  expect_identical(roundtrip(x), "child")
  expect_identical(rws_unserialize(parent), "parent")
  expect_identical(rws_serialize(mtcars), plain)
})

# slot<-(check = FALSE) attaches a class without setting the object bit.
# R code still dispatches on that class, so the wrapper applies (#518).
test_that("a class without the object bit still chooses its wrapper", {
  handle <- function() list(.Call(rws:::r_rws_new_extptr, NULL, NULL))
  wrap <- function(x) {
    wrapped <<- wrapped + 1L
    NULL
  }
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    structure(handle(), class = "rws_handle")
  }
  rws_register_wrapper("rws_handle", wrap, unwrap)
  on.exit(rws_unregister_wrapper("rws_handle"))

  for (x in list(handle(), asS4(handle()))) {
    methods::slot(x, "class", check = FALSE) <- "rws_handle"
    expect_false(is.object(x))
    for (mode in c("none", "fast", "balanced", "compact")) {
      wrapped <- unwrapped <- 0L
      out <- rws_unserialize(rws_serialize(list(x, x), compress = mode))
      expect_identical(wrapped, 1L)
      expect_identical(unwrapped, 1L)
      expect_true(same_object(out[[1]], out[[2]]))
      expect_false(.Call(rws:::r_rws_extptr_is_null, out[[1]][[1]]))
    }
  }
})

test_that("a pairlist tail with a class but no object bit uses its wrapper", {
  make_tail <- function(value) {
    tail <- pairlist(value)
    methods::slot(tail, "class", check = FALSE) <- "rws_tail"
    attr(tail, "handle") <- .Call(rws:::r_rws_new_extptr, NULL, NULL)
    tail
  }
  wrap <- function(x) {
    wrapped <<- wrapped + 1L
    x[[1]]
  }
  unwrap <- function(value) {
    unwrapped <<- unwrapped + 1L
    make_tail(value)
  }
  rws_register_wrapper("rws_tail", wrap, unwrap)
  on.exit(rws_unregister_wrapper("rws_tail"))

  wrapped <- unwrapped <- 0L
  # An unshared tail would otherwise continue the run of its head.
  out <- roundtrip(cons(1, make_tail(42)))
  expect_identical(wrapped, 1L)
  expect_identical(unwrapped, 1L)
  expect_identical(cdr(out)[[1]], 42)
  expect_false(.Call(rws:::r_rws_extptr_is_null, attr(cdr(out), "handle")))
})

test_that("hidden ALTREP data with a class but no object bit is not dispatched", {
  calls <- 0L
  wrap <- function(x) {
    calls <<- calls + 1L
    as.integer(x)
  }
  rws_register_wrapper("tagged", wrap, identity)
  on.exit(rws_unregister_wrapper("tagged"))

  for (compress in c(FALSE, TRUE)) {
    # A wrapper with metadata, so the data is not written as a bare twin.
    # Made afresh each time: from R 4.6.2, comparing the wrapper reads its
    # data pointer, which clears that metadata.
    data <- seq_len(1000L) + 0L
    methods::slot(data, "class", check = FALSE) <- "tagged"
    x <- .Internal(wrap_meta(data, 1L, 1L))
    attr(x, "class") <- NULL
    skip_if_not(is_altrep(x) && same_object(altrep_data1(x), data))

    calls <- 0L
    out <- rws_unserialize(rws_serialize(x, compress))
    expect_identical(calls, 0L)
    # The data goes out without the attributes it hides, as it would with
    # the object bit set.
    expect_null(attributes(altrep_data1(out)))
    expect_identical(out, x)
  }
})

test_that("new registrations keep existing methods and object ids in a write", {
  early <- structure(list(value = 1), class = "rws_late")
  late <- structure(list(value = 2), class = "rws_late")
  wrap <- function(x) {
    if (x == 2)
      return("original")
    rws_register_wrapper("rws_late", function(x) x$value, identity)
    rws_unregister_wrapper("rws_first")
    rws_register_wrapper("rws_first", function(x) stop("replaced"), identity)
    list(early, late)
  }
  rws_register_wrapper("rws_first", wrap, identity)
  on.exit({
    rws_unregister_wrapper("rws_first")
    rws_unregister_wrapper("rws_late")
  })

  x <- structure(1, class = "rws_first")
  y <- structure(2, class = "rws_first")
  out <- roundtrip(list(early, x, late, x, y))
  expect_identical(out[[1]], early)
  expect_true(same_object(out[[1]], out[[2]][[1]]))
  expect_identical(out[[2]][[2]], 2)
  expect_identical(out[[3]], 2)
  expect_true(same_object(out[[2]], out[[4]]))
  expect_identical(out[[5]], "original")
})

test_that("a registration in a parent keeps its reference to the child being written", {
  parent <- new.env(parent = emptyenv())
  child <- new.env(parent = parent)
  class(child) <- "rws_child_env"
  parent$items <- list(structure(1, class = "rws_trigger"), child)

  trigger <- function(x) {
    rws_register_wrapper("rws_child_env", function(x) NULL, function(x) new.env(parent = emptyenv()))
    NULL
  }
  rws_register_wrapper("rws_trigger", trigger, identity)
  on.exit({
    rws_unregister_wrapper("rws_trigger")
    rws_unregister_wrapper("rws_child_env")
  })

  out <- roundtrip(child)
  expect_null(parent.env(out)$items[[1]])
  expect_true(same_object(parent.env(out)$items[[2]], out))
  out$value <- 42
  expect_identical(parent.env(out)$items[[2]]$value, 42)
})

test_that("methods receive calls and symbols without evaluation", {
  x <- structure(quote(stop("evaluated")), class = "rws_call")
  rws_register_wrapper("rws_call", unclass, function(x) structure(x, class = "rws_call"))
  on.exit(rws_unregister_wrapper("rws_call"))
  expect_roundtrip(x)

  rws_register_wrapper("rws_symbol", function(x) quote(not_bound), identity)
  on.exit(rws_unregister_wrapper("rws_symbol"), add = TRUE)
  expect_identical(roundtrip(structure(1, class = "rws_symbol")), quote(not_bound))
})

test_that("borrowed blocks keep their positions across callbacks", {
  set.seed(245)
  rws_register_wrapper("rws_boundary", unclass, identity)
  on.exit(rws_unregister_wrapper("rws_boundary"))
  marker <- function(i) structure(i, class = "rws_boundary")
  x <- random_raw(2^19)
  y <- random_raw(2^18)
  v <- list(x, 10L, y, x[], marker(1), y[], marker(2), x[], x[])
  for (mode in c("none", "fast", "balanced", "compact")) {
    # A callback can release the only reference to a borrowed vector.
    expect_identical(borrowed_size(x, mode), 2^19)
    expect_identical(borrowed_size(list(x, marker(1)), mode), 0)
    expect_serialized_as_written(v, mode)
    out <- rws_unserialize(rws_serialize(v, mode))
    expect_identical(out, list(x, 10L, y, x, 1, y, 2, x, x))
    expect_false(same_object(out[[1]], out[[4]]))
  }
})

test_that("temporary representations stay alive until borrowed bytes are copied", {
  rws_register_wrapper("rws_pattern", function(x) rep(as.raw(x), 5000), identity)
  on.exit(rws_unregister_wrapper("rws_pattern"))
  x <- lapply(1:3, function(i) structure(i, class = "rws_pattern"))
  bytes <- serialize_collecting(x)
  expect_identical(rws_unserialize(bytes), lapply(1:3, function(i) rep(as.raw(i), 5000)))
})

test_that("forcing a promise in its code keeps its evaluation environment alive", {
  input <- new.env(parent = emptyenv())
  context <- new.env(parent = baseenv())
  collected <- new.env(parent = emptyenv())
  collected$yes <- FALSE
  reg.finalizer(context, function(e) collected$yes <- TRUE)

  value <- structure(42L, class = "rws_forcing")
  do.call(delayedAssign, list("p", value, eval.env = context, assign.env = input))
  rm(context)

  rws_register_wrapper("rws_forcing", function(x) {
    invisible(input$p)
    gc()
    if (collected$yes)
      stop("promise environment was collected during its write")
    unclass(x)
  }, identity)
  on.exit(rws_unregister_wrapper("rws_forcing"))

  expect_identical(rws_unserialize(rws_serialize(input))$p, 42L)
})

test_that("a promise environment stays alive until borrowed bytes are copied", {
  input <- new.env(parent = emptyenv())
  context <- new.env(parent = baseenv())
  context$payload <- rep(as.raw(71), 5000)
  collected <- new.env(parent = emptyenv())
  collected$yes <- FALSE
  reg.finalizer(context, function(e) collected$yes <- TRUE)
  delayedAssign("p", identical(payload, rep(as.raw(71), 5000)), eval.env = context, assign.env = input)
  rm(context)

  rws_register_wrapper("rws_forcing", function(x) {
    invisible(input$p)
    gc()
    if (collected$yes)
      stop("borrowed data was collected before commit")
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_forcing"))

  x <- list(input, structure(1L, class = "rws_forcing"))
  bytes <- rws_serialize(x)
  expect_identical(rws_unserialize(bytes)[[1]]$p, TRUE)
})

test_that("the writer holds an object dropped in a callback until it is done", {
  collected <- new.env(parent = emptyenv())
  mark <- function(e) collected$yes <- TRUE
  holder <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_drop", function(x) {
    rm("victim", envir = holder)
    gc()
    collected$during <- collected$yes
    if (unclass(x))
      stop("the callback failed")
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_drop"))

  # Only 'holder' refers to the environment. The callback comes after it,
  # when it has an id, or while writing its enclosure, before it has one.
  for (inside in c(FALSE, TRUE)) {
    for (fail in c(FALSE, TRUE)) {
      collected$yes <- FALSE
      drop <- structure(fail, class = "rws_drop")
      local({
        enclosure <- new.env(parent = emptyenv())
        if (inside)
          enclosure$drop <- drop
        victim <- new.env(parent = enclosure)
        reg.finalizer(holder$victim <- victim, mark)
      })
      x <- if (inside) list(holder) else list(holder, drop)
      if (fail)
        expect_error(rws_serialize(x), "the callback failed")
      else
        rws_serialize(x)

      expect_false(collected$during)
      gc()
      expect_true(collected$yes)
    }
  }
})

test_that("objects dropped in a callback do not lend their ids to new objects", {
  # Each makes objects that the writer looks up by address. Strings of one
  # length, and vectors of one size, can be put where the old ones were.
  makers <- list(
    strings = function(sign) sprintf("x%+07d", sign * 1:20000),
    vectors = function(sign) {
      vectors <- lapply(1:20000, function(i) c(i, sign * i))
      list(vectors, lapply(vectors, identity))
    },
    wrapped = function(sign) lapply(1:5000, function(i) structure(sign * i, class = "rws_item"))
  )

  before <- new.env(parent = emptyenv())
  after <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_recycle", function(x) {
    rm("value", envir = before)
    gc()
    after$value <- make(-1)
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_recycle"))
  rws_register_wrapper("rws_item", unclass, function(x) structure(x, class = "rws_item"))
  on.exit(rws_unregister_wrapper("rws_item"), add = TRUE)

  for (make in makers) {
    for (mode in c("none", "fast", "balanced", "compact")) {
      # R keeps one string of each content. If the last round's were
      # still held, the callback would get those instead of new ones.
      after$value <- NULL
      before$value <- make(1)
      x <- list(before, structure(0, class = "rws_recycle"), after)
      expect_identical(rws_unserialize(rws_serialize(x, mode))[[3]]$value, after$value)
    }
  }
})

test_that("a list dropped in a callback while it is written is written whole", {
  holder <- new.env(parent = emptyenv())
  taken <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_drop", function(x) {
    rm("value", envir = holder)
    gc()
    taken$filler <- lapply(1:20000, function(i) c(-i, -i))
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_drop"))

  # Only 'holder' refers to the list, so it is written inline, and the
  # elements after the first are written after the callback.
  make <- function() c(list(structure(0, class = "rws_drop")), lapply(1:20000, function(i) c(i, i)))
  for (mode in c("none", "fast", "balanced", "compact")) {
    holder$value <- make()
    read <- rws_unserialize(rws_serialize(holder, mode))
    expect_false(exists("value", envir = holder, inherits = FALSE))
    expect_identical(read$value[-1], make()[-1])
  }
})

test_that("an object written inline is held across a callback while it is written", {
  skip_if(getRversion() < "4.0.0")
  holder <- new.env(parent = emptyenv())
  seen <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_look", function(x) {
    seen$during <- .Call(rws:::r_rws_maybe_shared, holder$value[[1]])
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_look"))

  # Only the outer list, which is what the binding holds, refers to the
  # inner one.
  holder$value <- list(list(structure(0, class = "rws_look"), 1))
  skip_if(.Call(rws:::r_rws_maybe_shared, holder$value[[1]]))

  rws_serialize(holder)
  expect_true(seen$during)
  expect_false(.Call(rws:::r_rws_maybe_shared, holder$value[[1]]))
})

test_that("a forced binding removed while its code is written keeps its value", {
  holder <- new.env(parent = emptyenv())
  taken <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_drop", function(x) {
    rm("value", envir = holder)
    gc()
    taken$filler <- lapply(1:20000, function(i) c(-i, -i))
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_drop"))

  # The writer looks at the binding, writes the code of its promise, which
  # makes the callback, and only then writes the value.
  code <- bquote(identity(.(structure(0, class = "rws_drop"))))
  make <- function() lapply(1:20000, function(i) c(i, i))
  eval(bquote(delayedAssign("value", { .(code); make() }, assign.env = holder)))
  get("value", envir = holder)

  read <- rws_unserialize(rws_serialize(holder))
  expect_false(exists("value", envir = holder, inherits = FALSE))
  expect_identical(get("value", envir = read), make())
})

test_that("a pairlist changed in a callback while it is written is written as it was", {
  holder <- new.env(parent = emptyenv())
  taken <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_splice", function(x) {
    # In place if nothing else refers to the pairlist, which takes the cell
    # being written out of it.
    p <- holder$value
    holder$value <- NULL
    p[["b"]] <- NULL
    holder$value <- p
    gc()
    taken$filler <- lapply(1:20000, function(i) pairlist(-i))
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_splice"))

  # The callback comes while the writer is at the cell 'b'.
  make <- function() {
    elements <- c(list(a = 1, b = structure(0, class = "rws_splice")), as.list(1:2000))
    as.pairlist(setNames(elements, c("a", "b", paste0("x", 1:2000))))
  }
  holder$value <- make()
  read <- rws_unserialize(rws_serialize(holder))
  expect_false("b" %in% names(holder$value))
  expect_identical(as.list(read$value)[-2], as.list(make())[-2])
})

test_that("an attribute removed in a callback still leads to the rest", {
  holder <- new.env(parent = emptyenv())
  taken <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_unset", function(x) {
    # R changes the attributes of an environment in place, however many
    # refer to it.
    attr(holder$value, "a") <- NULL
    gc()
    taken$filler <- lapply(1:20000, function(i) pairlist(-i))
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_unset"))

  # Before R 4.6, which has R_mapAttrib(), rws goes through the attribute
  # cells itself.
  make <- function() lapply(1:2000, function(i) c(i, i))
  holder$value <- new.env(parent = emptyenv())
  attributes(holder$value) <- list(a = structure(0, class = "rws_unset"), b = make(), c = "end")
  read <- rws_unserialize(rws_serialize(holder))
  expect_null(attr(holder$value, "a"))
  expect_identical(attributes(read$value)[c("b", "c")], list(b = make(), c = "end"))
})

test_that("a wrapper needs a valid registration to write and read", {
  for (name in list(NULL, 1L, "", NA_character_, c("a", "b")))
    expect_error(rws_register_wrapper(name, identity, identity), "class")
  expect_error(rws_register_wrapper("rws_test", 1, identity), "functions")
  expect_error(rws_register_wrapper("rws_test", identity, NULL), "functions")

  x <- structure(42, class = "rws_test")
  plain <- rws_serialize(x)
  expect_invisible(rws_register_wrapper("rws_test", unclass, identity))
  on.exit(rws_unregister_wrapper("rws_test"))
  expect_error(rws_register_wrapper("rws_test", unclass, identity), "already registered")
  bytes <- rws_serialize(x)
  expect_invisible(rws_unregister_wrapper("rws_test"))
  expect_error(rws_unserialize(bytes), "no wrapper registered.*rws_test")
  expect_identical(rws_serialize(x), plain)

  bytes[flags_byte] <- plain[flags_byte]
  expect_error(rws_unserialize(redigest(bytes)), "invalid wrapped object")
})

test_that("a wrapper's class stays distinct from its native escape", {
  skip_if_not(.Platform$OS.type == "unix" && isTRUE(l10n_info()[["UTF-8"]]))
  initial <- Sys.getlocale("LC_CTYPE")
  utf8 <- "\u00e9"
  latin1 <- iconv(utf8, "UTF-8", "latin1")
  escaped <- "<U+00E9>"
  on.exit({
    Sys.setlocale("LC_CTYPE", initial)
    rws_unregister_wrapper(utf8)
    rws_unregister_wrapper(escaped)
  })

  rws_register_wrapper(utf8, unclass, identity)
  bytes <- rws_serialize(structure(41L, class = utf8))
  rws_unregister_wrapper(utf8)

  skip_if_not(nzchar(Sys.setlocale("LC_CTYPE", "C")))
  register <- function(x) {
    rws_register_wrapper(utf8, unclass, identity)
    structure(unclass(x), class = utf8)
  }
  rws_register_wrapper(escaped, register, function(x) list(literal = x))
  expect_error(rws_unserialize(bytes), "no wrapper registered")
  rws_unregister_wrapper(utf8)

  # The writer must pick up the new wrapper while writing the literal one.
  expect_identical(roundtrip(structure(1, class = escaped)), list(literal = 1))
  expect_identical(rws_unserialize(bytes), 41L)
  expect_error(rws_register_wrapper(latin1, unclass, identity), "already registered")
  rws_unregister_wrapper(latin1)
  expect_error(rws_unserialize(bytes), "no wrapper registered")
})

test_that("malformed wrapper tags and names are rejected before unwrapping", {
  calls <- 0L
  unwrap <- function(x) {
    calls <<- calls + 1L
    x
  }
  rws_register_wrapper("rws_test", unclass, unwrap)
  on.exit(rws_unregister_wrapper("rws_test"))
  bytes <- rws_serialize(structure(42, class = "rws_test"), compress = FALSE)
  tag <- length(file_header(bytes)) + 1L

  # Clear the shared bit, or add attributes or the S4 bit.
  for (flag in as.raw(c(0x80, 0x20, 0x40))) {
    bad <- bytes
    bad[[tag]] <- as.raw(bitwXor(as.integer(bytes[[tag]]), as.integer(flag)))
    expect_error(rws_unserialize(redigest(bad)), "invalid wrapped object")
  }

  # Both names here have one-byte lengths. Replace the class by NA or
  # the empty string, then replace just the package by NA.
  package <- tag + 2L + nchar("rws_test")
  for (name in as.raw(c(0, 2))) {
    bad <- c(bytes[seq_len(tag)], name, bytes[package:length(bytes)])
    expect_error(rws_unserialize(redigest(bad)), "invalid wrapper name")
  }
  bad <- bytes
  bad[[package]] <- as.raw(0)
  expect_error(rws_unserialize(redigest(bad)), "invalid wrapper name")
  expect_identical(calls, 0L)
})

test_that("only defaults can use their class and owner in the file", {
  for (class in c("SpatRaster", "SpatVector")) {
    expr <- substitute(rws_register_wrapper(name, unclass, identity), list(name = class))
    expect_error(eval(expr, asNamespace("rws")), "reserved for its default wrapper")
    rws_register_wrapper(class, unclass, identity)
    expect_identical(roundtrip(structure(42, class = class)), 42)
    rws_unregister_wrapper(class)
  }
})

test_that("a different registration for the same class cannot read a package's data", {
  evalq(rws_register_wrapper("rws_owned", unclass, identity), asNamespace("rws"))
  on.exit(rws_unregister_wrapper("rws_owned"))

  bytes <- rws_serialize(structure(42, class = "rws_owned"))
  expect_identical(rws_unserialize(bytes), 42)
  rws_unregister_wrapper("rws_owned")

  rws_register_wrapper("rws_owned", unclass, function(x) stop("wrong wrapper"))
  expect_error(rws_unserialize(bytes), "no wrapper registered.*rws_owned.*package 'rws'")
})

test_that("a caller's wrapper cannot read a former built-in XML representation", {
  # Recreate the old representation of an empty node set without loading xml2.
  evalq({
    rws_register_wrapper("xml_nodeset", function(x) list(nodes = unclass(x)), identity)
  }, asNamespace("rws"))
  on.exit(rws_unregister_wrapper("xml_nodeset"))
  x <- structure(list(), class = "xml_nodeset")
  bytes <- rws_serialize(x)
  rws_unregister_wrapper("xml_nodeset")

  expect_error(rws_unserialize(bytes), "no wrapper registered.*xml_nodeset.*package 'rws'")
  rws_register_wrapper("xml_nodeset", function(x) "custom", identity)
  expect_identical(roundtrip(x), "custom")
  expect_error(rws_unserialize(bytes), "no wrapper registered.*xml_nodeset.*package 'rws'")
})

test_that("a wrapper changing directory cannot redirect a write or its cleanup", {
  old <- getwd()
  dir <- tempfile()
  other <- tempfile()
  dir.create(dir)
  dir.create(other)
  on.exit({
    setwd(old)
    unlink(c(dir, other), recursive = TRUE)
    rws_unregister_wrapper("rws_move")
  })

  wrap <- function(x) {
    setwd(other)
    if (fail)
      stop("wrapper failed")
    unclass(x)
  }
  rws_register_wrapper("rws_move", wrap, identity)
  x <- structure(42, class = "rws_move")
  file <- file.path(dir, "object.rws")
  # The same relative temporary name in the other directory belongs
  # to someone else. Neither cleanup nor rename may touch it.
  temp <- file.path(other, sprintf("object.rws.%d.0.tmp", Sys.getpid()))
  writeLines("other writer", temp)
  for (compress in c(FALSE, TRUE)) {
    rws_write("before", file)
    setwd(dir)
    fail <- TRUE
    expect_error(rws_write(x, "object.rws", compress), "wrapper failed")
    expect_identical(list.files(dir), "object.rws")
    expect_identical(rws_read(file), "before")

    setwd(dir)
    fail <- FALSE
    rws_write(x, "object.rws", compress)
    expect_identical(rws_read(file), 42)
    expect_identical(list.files(dir), "object.rws")
    expect_identical(list.files(other), basename(temp))
    expect_identical(readLines(temp), "other writer")
  }
})

test_that("a failed outer write leaves a nested write to the same file intact", {
  dir <- tempfile()
  dir.create(dir)
  file <- file.path(dir, "object.rws")
  on.exit(unlink(dir, recursive = TRUE))

  wrap <- function(x) {
    rws_write("inner", file)
    expect_identical(rws_read(file), "inner")
    unclass(x)
  }
  rws_register_wrapper("rws_outer", wrap, identity)
  rws_register_wrapper("rws_failure", function(x) stop("outer failed"), identity)
  on.exit({
    rws_unregister_wrapper("rws_outer")
    rws_unregister_wrapper("rws_failure")
  }, add = TRUE)

  x <- structure(42, class = "rws_outer")
  fail <- structure(1, class = "rws_failure")
  for (compress in c(FALSE, TRUE)) {
    rws_write(x, file, compress)
    expect_identical(rws_read(file), 42)

    # Write more than one buffer before the outer callback fails.
    expect_error(rws_write(list(x, raw(2^20), fail), file, compress), "outer failed")
    expect_identical(rws_read(file), "inner")
    expect_identical(list.files(dir), "object.rws")
  }
})

test_that("errors and cycles in wrappers leave the writer and reader usable", {
  x <- structure(42, class = "rws_test")
  file <- tempfile()
  rws_write("before", file)
  on.exit(unlink(file))
  on.exit(rws_unregister_wrapper("rws_test"), add = TRUE)

  check_failure <- function(wrap, pattern) {
    rws_register_wrapper("rws_test", wrap, identity)
    on.exit(rws_unregister_wrapper("rws_test"))
    expect_error(rws_write(x, file), pattern)
    expect_identical(rws_read(file), "before")
  }
  fail <- function(x) stop("method failed")
  check_failure(fail, "method failed")
  check_failure(identity, "same wrapper")
  check_failure(list, "refers back")

  calls <- 0L
  check_failure(function(x) {
    calls <<- calls + 1L
    if (calls > 1L)
      stop("called twice")
    structure(43, class = "rws_test")
  }, "same wrapper")
  expect_identical(calls, 1L)

  # The same class without the object bit selects the same wrapper (#518).
  calls <- 0L
  check_failure(function(x) {
    calls <<- calls + 1L
    if (calls > 1L)
      stop("called twice")
    value <- 43
    methods::slot(value, "class", check = FALSE) <- "rws_test"
    value
  }, "same wrapper")
  expect_identical(calls, 1L)

  rws_register_wrapper("rws_test", unclass, fail)
  expect_error(roundtrip(x), "method failed")
  expect_roundtrip(1:10)
})

test_that("different wrappers keep sharing the same deferred data", {
  rws_register_wrapper("tagged", unclass, identity)
  on.exit(rws_unregister_wrapper("tagged"))
  x <- as.character(1:1000)
  class(x) <- "tagged"
  a <- unclass(x)
  b <- unclass(x)
  skip_if_not(is_altrep(x) && is_altrep(a) && is_altrep(b))
  skip_if_not(same_object(altrep_data1(a), x) && same_object(altrep_data1(b), x))

  out <- roundtrip(list(a, b))
  expect_false(same_object(out[[1]], out[[2]]))
  data <- altrep_data1(out[[1]])
  expect_true(is_altrep(data))
  expect_identical(typeof(altrep_data1(data)), "pairlist")
  expect_true(same_object(data, altrep_data1(out[[2]])))
  expect_identical(out, list(a, b))
})

test_that("a late registration keeps the original ALTREP backing vector", {
  x <- as.character(1:1000)
  class(x) <- "tagged"
  a <- unclass(x)
  b <- unclass(x)
  skip_if_not(is_altrep(x) && is_altrep(a) && is_altrep(b))
  skip_if_not(same_object(altrep_data1(a), x) && same_object(altrep_data1(b), x))

  register <- function(value) {
    rws_register_wrapper("tagged", unclass, identity)
    NULL
  }
  rws_register_wrapper("late", register, identity)
  on.exit({
    rws_unregister_wrapper("late")
    rws_unregister_wrapper("tagged")
  })
  out <- roundtrip(list(a, structure(1, class = "late"), b))
  expect_true(same_object(altrep_data1(out[[1]]), altrep_data1(out[[3]])))
})

test_that("unclass does not dispatch a wrapper on the hidden ALTREP data", {
  calls <- 0L
  wrap <- function(x) {
    calls <<- calls + 1L
    unclass(x)
  }
  rws_register_wrapper("tagged", wrap, function(x) structure(x, class = "tagged"))
  on.exit(rws_unregister_wrapper("tagged"))

  for (compress in c(FALSE, TRUE)) {
    x <- as.character(1:1000)
    class(x) <- "tagged"
    plain <- unclass(x)
    calls <- 0L
    out <- rws_unserialize(rws_serialize(plain, compress))
    expect_identical(calls, 0L)
    expect_identical(out, plain)

    x <- as.character(1:1000)
    class(x) <- "tagged"
    out <- rws_unserialize(rws_serialize(list(x, x, unclass(x)), compress))
    expect_identical(calls, 1L)
    expect_true(same_object(out[[1]], out[[2]]))
    expect_identical(out[[1]], x)
    expect_identical(out[[3]], unclass(x))
  }
})

test_that("a late registration keeps the id of a pending ordinary object", {
  e <- new.env(hash = FALSE, parent = emptyenv())
  x <- as.character(1:1000)
  attr(x, "owner") <- e
  class(x) <- "tagged"
  e$trigger <- structure(1, class = "late")
  e$view <- unclass(x)
  skip_if_not(is_altrep(x) && is_altrep(e$view) && same_object(altrep_data1(e$view), x))

  register <- function(value) {
    rws_register_wrapper("tagged", unclass, identity)
    NULL
  }
  rws_register_wrapper("late", register, identity)
  on.exit({
    rws_unregister_wrapper("late")
    rws_unregister_wrapper("tagged")
  })
  out <- roundtrip(x)
  expect_true(same_object(altrep_data1(attr(out, "owner")$view), out))
})

test_that("a late registration keeps the id of a pending object without the object bit", {
  # Called directly, slot<- keeps the deferred string that the
  # replacement form would copy. unclass() leaves an object without the
  # bit as it is, so the view is a wrapper with metadata whose class is
  # then removed (#518).
  e <- new.env(hash = FALSE, parent = emptyenv())
  x <- methods::`slot<-`(as.character(1:1000), "class", check = FALSE, value = "tagged")
  attr(x, "owner") <- e
  e$trigger <- structure(1, class = "late")
  view <- .Internal(wrap_meta(x, NA_integer_, 1L))
  attr(view, "class") <- NULL
  e$view <- view
  skip_if_not(is_altrep(x) && is_altrep(e$view) && same_object(altrep_data1(e$view), x))

  # The representation of the trigger has the same class without the
  # bit, and does use the new registration.
  register <- function(value) {
    rws_register_wrapper("tagged", function(x) "kept", function(value) "restored")
    methods::`slot<-`(list(), "class", check = FALSE, value = "tagged")
  }
  rws_register_wrapper("late", register, identity)
  on.exit({
    rws_unregister_wrapper("late")
    rws_unregister_wrapper("tagged")
  })
  out <- roundtrip(x)
  expect_false(is.object(out))
  expect_identical(attr(out, "owner")$trigger, "restored")
  expect_true(same_object(altrep_data1(attr(out, "owner")$view), out))
})

test_that("a wrapper reached while writing the hidden state shares that state", {
  e <- new.env(parent = emptyenv())
  x <- fresh_state(structure(seq_len(1000L) + 0L, owner = e))
  class(x) <- "tagged"
  e$view <- unclass(x)
  a <- unclass(x)
  skip_if_not(is_altrep(x) && is_altrep(a) && is_altrep(e$view))
  skip_if_not(same_object(altrep_data1(a), x) && same_object(altrep_data1(e$view), x))

  rws_register_wrapper("tagged", unclass, identity)
  on.exit(rws_unregister_wrapper("tagged"))
  data <- altrep_data1(roundtrip(a))
  view <- attr(altrep_data1(data), "owner")$view
  expect_true(same_object(altrep_data1(view), data))
})

test_that("a metadata wrapper hides the classes of both inner vectors", {
  data <- c(1, 2, 3)
  class(data) <- "inner_data"
  inner <- .Internal(wrap_meta(data, 1L, 1L))
  class(inner) <- "inner_view"
  outer <- .Internal(wrap_meta(inner, 1L, 1L))
  class(outer) <- NULL
  skip_if_not(!is_altrep(data) && is_altrep(inner) && is_altrep(outer))
  skip_if_not(same_object(altrep_data1(outer), inner) && same_object(altrep_data1(inner), data))

  calls <- character()
  wrap <- function(x) {
    calls <<- c(calls, class(x))
    NULL
  }
  rws_register_wrapper("inner_data", wrap, function(x) new.env(parent = emptyenv()))
  rws_register_wrapper("inner_view", wrap, function(x) c(1, 2, 3))
  on.exit({
    rws_unregister_wrapper("inner_view")
    rws_unregister_wrapper("inner_data")
  })
  out <- roundtrip(list(outer, data, inner))
  expect_identical(out[[1]], c(1, 2, 3))
  expect_true(is.environment(out[[2]]))
  expect_identical(out[[3]], c(1, 2, 3))
  expect_identical(calls, c("inner_data", "inner_view"))
})

test_that("detaching a view in a callback keeps borrowed data and ids alive", {
  n <- 100000L
  data <- rep(1, n)
  class(data) <- "inner_data"
  view <- unclass(data)
  skip_if_not(is_altrep(view) && same_object(altrep_data1(view), data))

  replace <- function(x) {
    # On R versions which detach the backing data when read, this
    # releases its last reference and allows its address to be reused.
    c(view)
    data <<- NULL
    gc()
    other <- rep(2, n)
    class(other) <- "inner_data"
    meta <- .Internal(wrap_meta(other, 1L, 1L))
    class(meta) <- NULL
    list(meta, other)
  }
  rws_register_wrapper("inner_data", function(x) NULL, function(x) new.env(parent = emptyenv()))
  rws_register_wrapper("trigger", replace, identity)
  on.exit({
    rws_unregister_wrapper("trigger")
    rws_unregister_wrapper("inner_data")
  })

  out <- roundtrip(list(view, structure(1, class = "trigger")))
  expect_true(identical(out[[1]], rep(1, n)))
  expect_true(identical(out[[2]][[1]], rep(2, n)))
  expect_true(is.environment(out[[2]][[2]]))
})

test_that("finishing a view keeps the backing id used in its attributes", {
  data <- rep(1, 1000L)
  class(data) <- "inner_data"
  meta <- function(x) {
    y <- .Internal(wrap_meta(x, 1L, 1L))
    class(y) <- NULL
    y
  }
  a <- meta(data)
  b <- meta(data)
  view <- unclass(data)
  attr(view, "nested") <- a
  for (x in list(a, b, view))
    skip_if_not(is_altrep(x) && same_object(altrep_data1(x), data))

  rws_register_wrapper("inner_data", function(x) NULL, function(x) new.env(parent = emptyenv()))
  on.exit(rws_unregister_wrapper("inner_data"))
  out <- roundtrip(list(view, b))
  inside <- attr(out[[1]], "nested")
  expect_true(same_object(altrep_data1(inside), altrep_data1(out[[2]])))
  expect_false(same_object(altrep_data1(out[[2]]), out[[1]]))
  expect_identical(out, list(view, b))
})

test_that("a metadata wrapper after a view whose attribute leads back shares the data", {
  # The view is written first, inside an environment, and its attribute is
  # the list that holds the metadata wrapper. The wrapper shares the data
  # with the view, not the view itself, which would put it inside itself.
  data <- rep(1, 1000L)
  class(data) <- "inner_data"
  meta <- .Internal(wrap_meta(data, 1L, 1L))
  class(meta) <- NULL
  e <- new.env(parent = emptyenv())
  outer <- list(e, meta)
  view <- unclass(data)
  attr(view, "back") <- outer
  e$view <- view
  for (x in list(meta, view))
    skip_if_not(is_altrep(x) && same_object(altrep_data1(x), data))

  rws_register_wrapper("inner_data", function(x) NULL, function(x) new.env(parent = emptyenv()))
  on.exit(rws_unregister_wrapper("inner_data"))
  out <- roundtrip(outer)
  view_out <- out[[1]]$view
  expect_true(same_object(altrep_data1(out[[2]]), altrep_data1(view_out)))
  expect_null(attributes(altrep_data1(view_out)))
  expect_true(same_object(attr(view_out, "back"), out))
  expect_identical(c(out[[2]]), rep(1, 1000L))
  expect_identical(c(view_out), rep(1, 1000L))
})

test_that("a wrapper whose data pointer was read keeps exclusive access", {
  rws_register_wrapper("inner_view", unclass, identity)
  on.exit(rws_unregister_wrapper("inner_view"))

  for (nested in c(FALSE, TRUE)) {
    data <- rep(1, 1000L)
    view <- .Internal(wrap_meta(data, 1L, 1L))
    if (nested)
      class(view) <- "inner_view"

    # Reading the data pointer locks the wrapper's private copy from
    # R 4.6.2 on. A second read checks it still has just one reference.
    expected <- c(view)
    x <- view
    if (nested) {
      x <- .Internal(wrap_meta(view, 1L, 1L))
      class(x) <- NULL
    }
    out <- roundtrip(x)
    expect_identical(c(view), expected)
    expect_identical(out, x)
  }
})

test_that("the locked data of a wrapper is not held while it is written", {
  # R 4.6.2 locks the data of a wrapper whose data pointer was read, and
  # refuses the pointer once the data has a second owner.
  skip_if(getRversion() < "4.6.2")
  peeked <- new.env(parent = emptyenv())
  rws_register_wrapper("rws_peek", function(x) {
    peeked$value <- c(view)
    NULL
  }, identity)
  on.exit(rws_unregister_wrapper("rws_peek"))

  # Reading the data pointer clears a wrapper's metadata, and a wrapper
  # without any around a plain vector is written as that vector. Around
  # another wrapper it is written as a wrapper with data of its own, more
  # than the writer reads between looks for an interrupt. Without R's
  # interrupt flags, each look is a callback.
  flags <- c("R_interrupts_pending", "R_interrupts_suspended", "UserBreak")
  .Call(rws:::r_rws_hide_internals, flags)
  on.exit(.Call(rws:::r_rws_restore_internals, flags), add = TRUE)
  view <- .Internal(wrap_meta(.Internal(wrap_meta(runif(3e6), NA_integer_, 0L)), 1L, 1L))
  expected <- c(view)
  for (mode in c("fast", "balanced")) {
    peeked$value <- NULL
    read <- rws_unserialize(rws_serialize(list(view, structure(0, class = "rws_peek")), mode))
    expect_identical(peeked$value, expected)
    expect_identical(read[[1]], expected)
  }
})

test_that("an initially private wrapper can begin sharing in a callback", {
  n <- 200000L
  view <- .Internal(wrap_meta(rep(1, n), NA_integer_, 0L))
  skip_if_not(is_altrep(view))
  gc()

  replace <- function(x) {
    # A shallow copy shares the data. Reading the pointer then detaches
    # the original wrapper, leaving the copy as the only owner.
    copy <- .Internal(wrap_meta(view, NA_integer_, 0L))
    c(view)
    copy <- NULL
    gc()
    rep(2, n)
  }
  rws_register_wrapper("trigger", replace, identity)
  on.exit(rws_unregister_wrapper("trigger"))

  out <- roundtrip(list(view, structure(1, class = "trigger")))
  expect_true(identical(out[[1]], rep(1, n)))
  expect_true(identical(out[[2]], rep(2, n)))
})
