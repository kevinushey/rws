# Compare compiled closures with copies rebuilt from their expressions.
# Install rws, then run once per fresh process to avoid R's JIT cache:
#
#   Rscript --vanilla tools/bytecode.R
#
# See tools/bytecode.md. Needs bench for its high-resolution timer.

library(rws)
library(bench)

compiled <- function(f) typeof(.Internal(bodyCode(f))) == "bytecode"

# Only replace compiled closures in the supplied list. Do not walk into
# environments, promises or the constants of another compiled function.
expression_copy <- function(f) {
  if (!compiled(f))
    return(f)

  copy <- as.function(c(as.list(formals(f)), list(body(f))), envir = environment(f))
  attributes(copy) <- attributes(f)
  stopifnot(
    identical(formals(copy), formals(f)),
    identical(body(copy), body(f)),
    identical(environment(copy), environment(f)),
    identical(attributes(copy), attributes(f)),
    !compiled(copy)
  )
  copy
}

# A body assignment alone would drop these attributes.
example <- eval(parse(text = "function(x) x + 1", keep.source = TRUE))
attr(example, "label") <- "increment"
example <- compiler::cmpfun(example)
copy <- expression_copy(example)
stopifnot(
  compiled(example),
  !is.null(attr(copy, "srcref")),
  identical(attr(copy, "label"), "increment"),
  !identical(serialize(example, NULL), serialize(copy, NULL))
)

measure_size <- function(package) {
  objects <- as.list(asNamespace(package), all.names = TRUE)
  functions <- Filter(function(x) typeof(x) == "closure", objects)
  copies <- lapply(functions, expression_copy)
  modes <- c("none", "compact")
  size <- function(mode, object) {
    bytes <- rws_serialize(object, mode)
    out <- rws_unserialize(bytes)
    stopifnot(identical(serialize(object, NULL), serialize(out, NULL)))
    length(bytes)
  }
  data.frame(
    package = package,
    closures = length(functions),
    compiled = sum(vapply(functions, compiled, logical(1))),
    mode = modes,
    original = vapply(modes, size, integer(1), object = functions),
    expressions = vapply(modes, size, integer(1), object = copies)
  )
}

# Unique constants prevent a JIT compilation from serving all the
# functions. Mix functions with loops and short arithmetic expressions.
make_function <- function(i) {
  expr <- if (i %% 2L) {
    substitute(function(x) {
      total <- ID
      for (value in x)
        total <- total + value
      total
    }, list(ID = i))
  } else {
    substitute(function(x) sum(x) + ID, list(ID = i))
  }
  compiler::cmpfun(eval(expr, envir = globalenv()))
}

call_all <- compiler::cmpfun(function(functions) {
  vapply(functions, function(f) f(1:20), integer(1))
})

measure_calls <- function(functions, variant, jit) {
  previous <- compiler::enableJIT(jit)
  on.exit(compiler::enableJIT(previous))
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  rws_save(file, list2env(functions), "compact")
  target <- new.env()
  gc(FALSE)
  start <- hires_time()
  rws_load(file, target)
  load <- hires_time() - start
  restored <- mget(names(functions), target, inherits = FALSE)
  stopifnot(identical(serialize(functions, NULL), serialize(restored, NULL)))

  counts <- integer(4)
  times <- numeric(3)
  counts[1] <- sum(vapply(restored, compiled, logical(1)))
  for (i in seq_along(times)) {
    start <- hires_time()
    values <- call_all(restored)
    times[i] <- hires_time() - start
    stopifnot(identical(unname(values), seq_along(functions) + 210L))
    counts[i + 1L] <- sum(vapply(restored, compiled, logical(1)))
  }
  data.frame(
    bodies = variant,
    jit = jit,
    bytes = file.size(file),
    load_ms = load * 1000,
    first_ms = times[1] * 1000,
    second_ms = times[2] * 1000,
    third_ms = times[3] * 1000,
    compiled = paste(counts, collapse = "/")
  )
}

print(R.version.string)
print(rbind(measure_size("tools"), measure_size("stats")), row.names = FALSE)
functions <- lapply(seq_len(256), make_function)
names(functions) <- paste0("f", seq_along(functions))
copies <- lapply(functions, expression_copy)
runs <- lapply(c(0L, 3L), function(jit) {
  rbind(
    measure_calls(functions, "original", jit),
    measure_calls(copies, "expression", jit)
  )
})
print(do.call(rbind, runs), row.names = FALSE)
