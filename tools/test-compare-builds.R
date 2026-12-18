# The parts of tools/compare-builds.R that need no build of rws.
source("tools/compare-builds.R")

# A build stands in as a function saying which objects count as ALTREP.
is_altrep <- function(x, build) build(x)
no_altrep <- function(x) FALSE
data <- tempfile()
dir.create(data)

errors <- function(expr) {
  tryCatch({
    expr
    ""
  }, error = conditionMessage)
}

definitions <- function(code) {
  path <- tempfile(fileext = ".R")
  writeLines(code, path)
  path
}

# Options and definitions --------------------------------------------------

settings <- parse_options(c("--runs=3", "--modes=compact", "before", "after"))
stopifnot(
  identical(settings$runs, 3L),
  identical(settings$modes, "compact"),
  identical(settings$libraries, c("before", "after")),
  identical(settings$definitions, file.path("tools", "workspaces.R")),
  grepl("unknown option", errors(parse_options(c("--run=3", "a", "b")))),
  grepl("usage", errors(parse_options("a"))),
  grepl("unknown mode", errors(parse_options(c("--modes=small", "a", "b")))),
  grepl("positive", errors(parse_options(c("--runs=0", "a", "b"))))
)

two <- definitions(c(
  "fields <- list(description = '', data = '', packages = character(), downloads = character())",
  "workspaces <- list(",
  "  first = c(fields, code = list(quote({ set.seed(1); x <- runif(3); shared <- 'first' }))),",
  "  second = c(fields, code = list(quote({ y <- 1:3; shared <- 'second' })))",
  ")"
))
stopifnot(
  identical(names(read_definitions(two, NULL)), c("first", "second")),
  identical(names(read_definitions(two, "second")), "second"),
  grepl("unknown workspace", errors(read_definitions(two, "third"))),
  grepl("exactly these fields", errors(read_definitions(definitions("workspaces <- list(a = list(code = 1))"), NULL))),
  grepl("no named list", errors(read_definitions(definitions("x <- 1"), NULL)))
)

# Every bundled workspace has the fields, so the file parses under this R.
stopifnot(length(read_definitions(file.path("tools", "workspaces.R"), NULL)) > 0)

# Workspaces ---------------------------------------------------------------

# Each workspace sees only its own variables and random state, and none of
# them is left behind.
workspaces <- read_definitions(two, NULL)
first <- build_workspace(workspaces$first, data, no_altrep)
stopifnot(
  identical(names(first), c(".Random.seed", "shared", "x")),
  identical(first$shared, "first")
)
remove_workspace(first)
stopifnot(!any(c(".Random.seed", "shared", "x") %in% ls(globalenv(), all.names = TRUE)))

second <- build_workspace(workspaces$second, data, no_altrep)
stopifnot(identical(names(second), c("shared", "y")), identical(second$shared, "second"))
remove_workspace(second)
stopifnot(!any(c("shared", "y") %in% ls(globalenv(), all.names = TRUE)))

# The code runs in the folder of the downloads, and the working directory
# comes back afterwards.
writeLines("text", file.path(data, "file.txt"))
reader <- list(code = quote(lines <- readLines("file.txt")))
directory <- getwd()
read <- build_workspace(reader, data, no_altrep)
stopifnot(identical(read$lines, "text"), identical(getwd(), directory))
remove_workspace(read)

# A workspace cannot replace what the script itself uses.
kept <- measure
clash <- list(code = quote(measure <- 1))
stopifnot(grepl("replaced 'measure'", errors(build_workspace(clash, data, no_altrep))))
measure <- kept

# Tables of at least 1,024 rows come first, longest first, then the rest
# by name, as rws_save() writes them.
tables <- list(code = quote({
  a_fit <- list(1)
  b_table <- structure(data.frame(x = seq_len(2000), z = 1), class = c("b_frame", "data.frame"))
  c_longer <- data.frame(x = seq_len(3000), y = 1)
  d_short <- data.frame(x = seq_len(1023), y = 1)
  e_column <- data.frame(x = seq_len(4000))
  f_named <- data.frame(x = seq_len(2000), y = 1, row.names = paste0("r", seq_len(2000)))
}))
ordered <- build_workspace(tables, data, no_altrep)
stopifnot(identical(names(ordered), c("c_longer", "b_table", "f_named", "a_fit", "d_short", "e_column")))
remove_workspace(ordered)

# rws_save() leaves a table in name order when it or its row names, names
# or class are ALTREP. Only b_table has these values.
altrep_parts <- list(
  table = function(x) identical(class(x), c("b_frame", "data.frame")) && is.list(x),
  row.names = function(x) identical(x, .row_names_info(get("b_table", envir = globalenv()), 0L)),
  names = function(x) identical(x, c("x", "z")),
  class = function(x) identical(x, c("b_frame", "data.frame"))
)
for (altrep_part in altrep_parts) {
  ordered <- build_workspace(tables, data, altrep_part)
  stopifnot(identical(names(ordered), c("c_longer", "f_named", "a_fit", "b_table", "d_short", "e_column")))
  remove_workspace(ordered)
}

# Round trips --------------------------------------------------------------

original <- list(x = c(1, NA, NaN), f = local(y ~ x))
copy <- list(x = c(1, NA, NaN), f = local(y ~ x))
changed <- copy
changed$x[[1]] <- 1 + .Machine$double.eps
stopifnot(
  # environments differ by identity, not by what serialize() writes
  !identical(original, copy),
  same_as_original(copy, original),
  !suppressMessages(same_as_original(changed, original)),
  !same_as_original(rev(copy), original),
  !same_as_original(copy["x"], original)
)

unlink(data, recursive = TRUE)
