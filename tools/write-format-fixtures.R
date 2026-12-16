# Capture format fixtures in an empty directory. From the repository
# root, with the intended writer installed in a private library, run
#
#   R_LIBS=/path/to/library Rscript --vanilla tools/write-format-fixtures.R /path/to/output
#
# The first snapshot used afe854b70bba9be46f966902113e0ef91577ba17,
# R 4.6.1, aarch64-apple-darwin23 and C.UTF-8. Tests only read the
# checked-in files. Add new cases without replacing existing snapshots.
args <- commandArgs(TRUE)
stopifnot(length(args) == 1L, dir.exists(args[[1L]]))
library(rws)
source("tests/fixtures/v1/values.R")
options(keep.source = FALSE)
invisible(compiler::enableJIT(0))
Sys.unsetenv(grep("^RWS_", names(Sys.getenv()), value = TRUE))

path <- function(name) {
  file <- file.path(args[[1L]], paste0(name, ".rws"))
  stopifnot(!file.exists(file))
  file
}

e <- new.env(parent = baseenv())
e$self <- e
v <- c(1L, NA_integer_, -3L)
e$v <- v
data <- rep(c(1, 2, 3), 100L)
labelled <- data
attr(labelled, "note") <- "shared data"
value <- list(
  v = v,
  again = v,
  copy = v[],
  env = e,
  data = data,
  labelled = labelled,
  logical = c(TRUE, NA, FALSE),
  real = c(0, v1_negative_zero, NA_real_, v1_nan, -Inf, Inf),
  complex = c(1+2i, NA_complex_),
  raw = as.raw(0:255),
  strings = c("", NA_character_, intToUtf8(233), "abc", "abc"),
  call = quote(f(, x = 2L)),
  expr = expression(x + 1),
  builtin = sum,
  sequence = 1:10000,
  factor = factor(c("b", NA, "a"), levels = c("a", "b"))
)
rws_write(value, path("objects"), "none")

ws <- new.env(parent = baseenv())
ws$x <- rep(c(3L, 1L, NA_integer_), 4096L)
ws$y <- ws$x
ws$self <- ws
ws$offset <- 5L
ws$add <- as.function(alist(n = , n + offset), envir = ws)
delayedAssign("lazy", add(10L), eval.env = ws, assign.env = ws)
makeActiveBinding("active", as.function(alist(offset * 2L), envir = ws), ws)
lockBinding("x", ws)
rws_save(path("workspace"), ws, "balanced")

# Attribute order, a shared attribute, and the object bit in both directions.
m <- asS4(c(1L, 2L))
methods::slot(m, "dimnames", check = FALSE) <- list(c("a", "b"))
methods::slot(m, "comment", check = FALSE) <- 7L
methods::slot(m, "dim", check = FALSE) <- 2L
m <- asS3(m)
x <- I(1:3)
x[1] <- list(4L)
z <- asS4(list(1L))
methods::slot(z, "class", check = FALSE) <- "rws_test"
rws_write(list(m, dimnames(m), x, z), path("attributes"), "none")

ws <- evalq(environment(), list(x = 1L, x = 2L), baseenv())
ws$frame <- evalq(environment(), pairlist(y = 3L, y = 4L), baseenv())
ws$ready <- FALSE
delayedAssign("lazy", if (ready) 42L else stop("wait"), eval.env = ws, assign.env = ws)
try(ws$lazy, silent = TRUE)
ws$ready <- TRUE
rws_save(path("bindings"), ws, "fast")

rws_register_wrapper("v1_square", function(x) x$value, identity)
wrapped <- structure(list(value = 7L), class = "v1_square")
rws_write(list(wrapped, wrapped), path("wrapper"), "none")

rws_write(v1_payload_window(), path("payload-window"), "compact")
rws_write(v1_payloads(), path("payloads"), "balanced")
rws_write(v1_records(), path("records"), "balanced")
rws_write(v1_vector_chunks(), path("vector-chunks"), "balanced")
rws_write(v1_columns(), path("columns"), "compact")
rws_write(v1_row_maps(), path("row-maps"), "compact")
rws_write(v1_decimals(), path("decimals"), "compact")
rws_write(v1_ordered(), path("ordered"), "compact")
rws_write(v1_text(), path("text"), "compact")
rws_write(v1_strings(), path("strings"), "balanced")
rws_write(v1_wide(), path("wide"), "compact")
rws_write(v1_doubles(), path("doubles"), "compact")
rws_write(v1_masks(), path("masks"), "compact")

# Keep competing predictors from displacing the individual filters.
Sys.setenv(
  RWS_GROUP = 0,
  RWS_LINEAR = 0,
  RWS_RADIX = 0,
  RWS_DERIVED = 0,
  RWS_PREDICT = 0,
  RWS_ORDERED = 0
)
rws_write(v1_filters(), path("filters"), "compact")

# Show which features each candidate actually uses before selecting
# files for the manifest. Never replace the manifest during generation.
files <- list.files(args[[1L]], pattern = "[.]rws$", full.names = TRUE)
headers <- vapply(files, function(file) {
  bytes <- readBin(file, "raw", 11L + 255L)
  version <- as.integer(bytes[10])
  stopifnot(version %in% 1:2)
  end <- if (version == 1L) 14L else 11L + as.integer(bytes[11])
  paste(bytes[10:end], collapse = " ")
}, character(1))
print(data.frame(file = basename(files), md5 = tools::md5sum(files), header = headers), row.names = FALSE)
