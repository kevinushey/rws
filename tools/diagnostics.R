# Measure where the bytes of balanced compression go, for several kinds of
# data: see tools/diagnostics.md.
#
#   R CMD INSTALL .
#   Rscript tools/diagnostics.R [--equal-payloads] [results.csv]
#
# Writes a row for each dataset as CSV, to the named file or to the console.
# The rws that is measured is the installed one, so install the working tree
# first. Installs bench, ggplot2 and nycflights13 where missing: see
# tools/packages.R.

library(rws)

source(file.path("tools", "packages.R"))
# is_altrep() and same_object(), which R has no functions for
source(file.path("tests", "suite", "helper.R"))
install_missing(c("bench", "ggplot2", "nycflights13"))

args <- commandArgs(trailingOnly = TRUE)
equal_payloads <- "--equal-payloads" %in% args

csv <- NULL
for (arg in setdiff(args, "--equal-payloads")) {
  if (tolower(tools::file_ext(arg)) != "csv")
    stop("'", arg, "' is not a .csv file")
  csv <- arg
}

set.seed(1)

time_once <- function(f) {
  gc(FALSE)
  start <- bench::hires_time()
  f()
  bench::hires_time() - start
}

# The equality probe is deliberately limited to ordinary top-level atomic
# columns and list elements. Ignore aliases and strip attributes only on
# the comparison copies. No class-specific comparison methods are called.
equal_bytes <- function(x) {
  if (!is.list(x) || (is.object(x) && !is.data.frame(x)))
    return(NA_real_)
  values <- unclass(x)
  values <- Filter(function(v) {
    typeof(v) %in% c("integer", "logical", "double", "complex", "raw") &&
      !is.object(v) && !is_altrep(v)
  }, values)
  if (length(values) > 128)
    return(NA_real_)

  total <- 0
  for (i in seq_along(values)) {
    v <- values[[i]]
    earlier <- values[seq_len(i - 1L)]
    if (any(vapply(earlier, function(y) same_object(v, y), logical(1))))
      next
    attributes(v) <- NULL
    for (y in earlier) {
      attributes(y) <- NULL
      if (identical(v, y, num.eq = FALSE, single.NA = FALSE)) {
        total <- total + length(v) * switch(typeof(v), raw = 1, double = 8, complex = 16, 4)
        break
      }
    }
  }
  total
}

n <- 65536L
values <- runif(n)
corpus <- list(
  noise = values,
  copies = list(values, values[], values),
  ordered = cumsum(sample.int(8L, n, TRUE)),
  measurements = replace(round(values, 2), seq(1, n, 3001), pi),
  labels = sample(sprintf("id-%05d", 1:8000), n, TRUE),
  categories = sample(letters, n, TRUE),
  models = lapply(1:10, function(i) lm(mpg ~ wt + hp, data = mtcars)),
  flights = nycflights13::flights,
  weather = nycflights13::weather,
  plot = ggplot2::ggplot(mtcars, ggplot2::aes(wt, mpg)) + ggplot2::geom_point()
)

measure <- function(name) {
  x <- corpus[[name]]
  file <- tempfile()
  on.exit(unlink(file))
  save <- time_once(function() rws_write(x, file, TRUE))
  load <- time_once(function() rws_read(file))
  counters <- .Call(rws:::r_rws_diagnostics, x)
  bytes <- file.size(file)
  categories <- c("metadata", "numeric", "character", "native", "raw", "mixed")
  stopifnot(sum(counters[categories]) == bytes)
  data.frame(
    dataset = name, R = R.version.string, rws = as.character(packageVersion("rws")),
    policy = "compress=TRUE", bytes = bytes, save_seconds = save, load_seconds = load,
    equal_bytes = if (equal_payloads) equal_bytes(x) else NA_real_,
    as.list(counters), check.names = FALSE, stringsAsFactors = FALSE
  )
}

results <- do.call(rbind, lapply(names(corpus), measure))
write.csv(results, if (is.null(csv)) stdout() else csv, row.names = FALSE)
