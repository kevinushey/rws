# Capture format fixtures in an empty directory. From the repository
# root, with the intended writer installed in a private library, run
#
#   R_LIBS=/path/to/library Rscript --vanilla tools/write-format-fixtures.R /path/to/output
#
# Tests only read the checked-in files, whose blocks rws 0.3.0 wrote and
# which are never written again. "Check format compatibility" in
# vignettes/development.Rmd says how a case is added beside them.
args <- commandArgs(TRUE)
stopifnot(length(args) == 1L, dir.exists(args[[1L]]))
library(rws)
source("tests/fixtures/values.R")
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
  real = c(0, fixture_negative_zero, NA_real_, fixture_nan, -Inf, Inf),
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
rws_save(path("workspace"), ws, "balanced", force = FALSE)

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
rws_save(path("bindings"), ws, "fast", force = FALSE)

pair <- list(wrap = function(x) x$value, unwrap = identity)
options(rws = list(wrappers = setNames(list(pair), fixture_wrapper_class)))
wrapped <- structure(list(value = 7L), class = fixture_wrapper_class)
rws_write(list(wrapped, wrapped), path("wrapper"), "none")

# A wrapper reached from inside the list it wraps, which only an R that
# wraps lists makes (4.4.0 on). The writer wraps a twin of the list, which
# an earlier R reads as a copy.
stopifnot(getRversion() >= "4.4.0")
scope <- new.env(parent = emptyenv())
l <- list(scope, 1, 2)
scope$wrapped <- .Internal(wrap_meta(l, NA_integer_, 1L))
rws_write(l, path("list-wrapper"), "none")

rws_write(fixture_payload_window(), path("payload-window"), "compact")
rws_write(fixture_payloads(), path("payloads"), "balanced")
rws_write(fixture_hex(), path("hex"), "balanced")
rws_write(fixture_records(), path("records"), "balanced")
rws_write(fixture_adjacent(), path("adjacent"), "compact")
rws_write(fixture_dominant(), path("dominant"), "compact")
rws_write(fixture_runs(), path("runs"), "compact")
rws_write(fixture_changes(), path("changes"), "balanced")
rws_write(fixture_row_maps(), path("row-maps"), "compact")
rws_write(fixture_row_pins(), path("row-pins"), "compact")
rws_write(fixture_string_rows(), path("string-rows"), "compact")
rws_write(fixture_decimals(), path("decimals"), "compact")
rws_write(fixture_decimal_prediction(), path("decimal-prediction"), "balanced")
rws_write(fixture_ordered(), path("ordered"), "compact")
rws_write(fixture_float32(), path("float32"), "compact")
rws_write(fixture_float32_strides(), path("float32-strides"), "compact")
rws_write(fixture_float32_lattice(), path("float32-lattice"), "balanced")
rws_write(fixture_text(), path("text"), "compact")
rws_write(fixture_strings(), path("strings"), "balanced")
rws_write(fixture_transpose(), path("transpose"), "balanced")
rws_write(fixture_wide(), path("wide"), "compact")
rws_write(fixture_masks(), path("masks"), "compact")
rws_write(fixture_radix(), path("radix"), "compact")
rws_write(fixture_vector_dictionary(), path("vector-dictionary"), "balanced")
rws_write(fixture_shared_dictionaries(), path("shared-dictionaries"), "balanced")
rws_write(fixture_sums(), path("sums"), "compact")
rws_write(fixture_mapped_keys(), path("mapped-keys"), "compact")
rws_write(fixture_prefix_runs(), path("prefix-runs"), "compact")
rws_write(fixture_reference_columns(), path("reference-columns"), "compact")
rws_write(fixture_recycled(), path("recycled"), "compact")
rws_write(fixture_matrix_selections(), path("matrix-selections"), "compact")
rws_write(fixture_long_keys(), path("long-keys"), "compact")
rws_write(fixture_wide_rows(), path("wide-rows"), "compact")
rws_write(fixture_quotients(), path("quotients"), "compact")
rws_write(fixture_missing_terms(), path("missing-terms"), "compact")
rws_write(fixture_column_order(), path("column-order"), "compact")
rws_write(fixture_timestamps(), path("timestamps"), "compact")
rws_write(fixture_dates(), path("dates"), "compact")
rws_write(fixture_digits(), path("digits"), "compact")
rws_write(fixture_contexts(), path("contexts"), "compact")
rws_write(fixture_large_contexts(), path("large-contexts"), "compact")
rws_write(list(events = fixture_context_steps(), mapped = fixture_mapped_steps()), path("context-steps"), "compact")
rws_write(fixture_reference_contexts(), path("reference-contexts"), "compact")

# A QR matrix as this platform's qr() leaves it comes back only as these
# bytes say, so the test has their checksum to go by.
native <- fixture_qr_native()
rws_write(c(fixture_qr(), list(native = native)), path("qr"), "compact")
bytes <- tempfile()
writeBin(as.vector(native), bytes)
cat("md5 of the native QR matrix:", tools::md5sum(bytes), "\n")

# The vectors of a fit as this platform's glm.fit() leaves them come back
# only as these bytes say, so the test has their checksums to go by.
native <- fixture_glm_native()
rws_write(c(fixture_glm(), native), path("glm"), "compact")
for (name in names(native)) {
  for (element in c("linear.predictors", "weights", "fitted.values", "residuals")) {
    writeBin(as.vector(native[[name]][[element]]), bytes)
    cat("md5 of", element, "of the native", name, "fit:", tools::md5sum(bytes), "\n")
  }
}
unlink(bytes)

# The same for the effects and the residuals of a fit as this platform's
# lm.fit() leaves them.
native <- fixture_fit_native()
rws_write(c(fixture_fit(), list(native = native)), path("fit"), "compact")
for (name in c("effects", "residuals")) {
  bytes <- tempfile()
  writeBin(as.vector(native[[name]]), bytes)
  cat("md5 of the native", name, "of a fit:", tools::md5sum(bytes), "\n")
  unlink(bytes)
}

rws_write(fixture_fit_corrected(), path("fit-corrections"), "compact")
rws_write(fixture_qr_lookups(), path("qr-lookups"), "compact")
rws_write(fixture_predictions(), path("predictions"), "compact")
rws_write(fixture_partitions(), path("partitions"), "balanced")

# So does a product as this platform's %*% leaves it.
native <- fixture_product_native()
rws_write(c(fixture_products(), list(native = native)), path("products"), "compact")
bytes <- tempfile()
writeBin(as.vector(native), bytes)
cat("md5 of the native matrix product:", tools::md5sum(bytes), "\n")
unlink(bytes)

# And the logarithms that this platform's C library gives.
native <- fixture_logarithms_native()
rws_write(c(fixture_logarithm_keys(), native), path("logarithms"), "compact")
for (name in names(native)) {
  bytes <- tempfile()
  writeBin(as.vector(native[[name]]), bytes)
  cat("md5 of the native logarithms", name, ":", tools::md5sum(bytes), "\n")
  unlink(bytes)
}

# A derived difference displaces the difference of two prediction keys,
# which no other file has. derived.rws has the quotient instead.
Sys.setenv(RWS_DERIVED = 0)
rws_write(fixture_columns(), path("columns"), "compact")
Sys.unsetenv("RWS_DERIVED")

# Linear prediction can displace the affine one, and derived columns
# the lookup.
Sys.setenv(RWS_LINEAR = 0)
rws_write(fixture_derived(), path("derived"), "compact")
rws_write(fixture_derived_history(), path("derived-history"), "compact")
Sys.setenv(RWS_DERIVED = 0)
rws_write(fixture_lookup(), path("lookup"), "compact")

# Keep competing predictors from displacing the individual filters.
Sys.setenv(RWS_RADIX = 0, RWS_PREDICT = 0, RWS_ORDERED = 0)
rws_write(fixture_filters(), path("filters"), "compact")

# Show which features each candidate actually uses before selecting
# files for the manifest. Never replace the manifest during generation.
files <- list.files(args[[1L]], pattern = "[.]rws$", full.names = TRUE)
headers <- vapply(files, function(file) {
  bytes <- readBin(file, "raw", 11L + 255L)
  stopifnot(bytes[10] == as.raw(2))
  end <- 11L + as.integer(bytes[11])
  paste(bytes[10:end], collapse = " ")
}, character(1))
print(data.frame(file = basename(files), md5 = tools::md5sum(files), header = headers), row.names = FALSE)
