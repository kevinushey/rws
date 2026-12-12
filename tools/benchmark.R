# Compare rws with R's own serialization and with qs2: time to save, time to
# load, and size, for several kinds of data.
#
#   R CMD INSTALL .
#   Rscript tools/benchmark.R [results.csv]
#
# Prints one Markdown table for each dataset, and writes all of the results
# to the CSV file if one is named. The rws that is measured is the installed
# one, so install the working tree first. Needs the bench package; the qs2
# rows are left out if qs2 is not installed.

library(rws)

for (package in c("bench", "parallel")) {
  if (!requireNamespace(package, quietly = TRUE))
    stop("the ", package, " package is needed to run the benchmark")
}

has_qs2 <- requireNamespace("qs2", quietly = TRUE)
if (!has_qs2)
  message("qs2 is not installed; leaving it out")

has_zstd <- !inherits(
  try(saveRDS(1, tempfile(), compress = "zstd"), silent = TRUE),
  "try-error"
)

args <- commandArgs(trailingOnly = TRUE)
csv <- if (length(args)) args[[1L]]

threads <- min(8L, parallel::detectCores())
set.seed(1)


# ---- timing ----

time_once <- function(f) {
  gc(FALSE)
  start <- bench::hires_time()
  f()
  bench::hires_time() - start
}

# The minimum of up to 5 runs, with no new run once 3 seconds have been
# spent. A fixed count would not do: an uncompressed save of 100 MB takes
# tens of milliseconds, where the minimum of several runs is needed, and a
# gzip one takes many seconds, where one run is enough and all that is
# affordable.
time_min <- function(f) {
  times <- numeric()

  while (length(times) < 5L && sum(times) < 3)
    times <- c(times, time_once(f))

  min(times)
}


# ---- methods ----

# A method's save(x, file) returns what its load() takes and its size()
# measures: the file, or a raw vector for a method that works in memory.
# qd_save() only takes data, so data_only keeps it away from the datasets
# that hold environments and language objects.

file_method <- function(name, save, load, data_only = FALSE) {
  list(
    name = name,
    save = function(x, file) {
      save(x, file)
      file
    },
    load = load,
    size = file.size,
    data_only = data_only
  )
}

memory_method <- function(name, save, load) {
  list(
    name = name,
    save = function(x, file) save(x),
    load = load,
    size = length,
    data_only = FALSE
  )
}

methods <- list(
  file_method(
    "saveRDS, uncompressed",
    function(x, file) saveRDS(x, file, compress = FALSE),
    readRDS
  ),
  file_method(
    "rws_write",
    function(x, file) rws_write(x, file),
    rws_read
  ),
  file_method(
    "saveRDS, gzip (default)",
    function(x, file) saveRDS(x, file),
    readRDS
  ),
  if (has_zstd) file_method(
    "saveRDS, zstd",
    function(x, file) saveRDS(x, file, compress = "zstd"),
    readRDS
  ),
  file_method(
    "rws_write, compress",
    function(x, file) rws_write(x, file, compress = TRUE),
    rws_read
  ),
  if (has_qs2) file_method(
    "qs_save, level 1",
    function(x, file) qs2::qs_save(x, file, compress_level = 1L, nthreads = 1L),
    function(file) qs2::qs_read(file, nthreads = 1L)
  ),
  if (has_qs2) file_method(
    "qs_save (default, level 3)",
    function(x, file) qs2::qs_save(x, file, nthreads = 1L),
    function(file) qs2::qs_read(file, nthreads = 1L)
  ),
  if (has_qs2) file_method(
    sprintf("qs_save, %d threads", threads),
    function(x, file) qs2::qs_save(x, file, nthreads = threads),
    function(file) qs2::qs_read(file, nthreads = threads)
  ),
  if (has_qs2) file_method(
    "qd_save (default, level 3)",
    function(x, file) qs2::qd_save(x, file, nthreads = 1L),
    function(file) qs2::qd_read(file, nthreads = 1L),
    data_only = TRUE
  ),
  if (has_qs2) file_method(
    sprintf("qd_save, %d threads", threads),
    function(x, file) qs2::qd_save(x, file, nthreads = threads),
    function(file) qs2::qd_read(file, nthreads = threads),
    data_only = TRUE
  ),
  memory_method(
    "serialize, xdr = FALSE (memory)",
    function(x) serialize(x, NULL, xdr = FALSE),
    unserialize
  ),
  memory_method(
    "rws_serialize (memory)",
    function(x) rws_serialize(x),
    rws_unserialize
  )
)
methods <- Filter(Negate(is.null), methods)


# ---- data ----

n <- 5e6

mixed <- data.frame(
  id = seq_len(n),
  group = factor(sample(month.abb, n, TRUE), levels = month.abb),
  flag = sample(c(TRUE, FALSE), n, TRUE),
  value = runif(n),
  price = round(runif(n, 0, 1000), 2),
  label = sample(sprintf("customer-%06d", seq_len(1e5)), n, TRUE),
  stringsAsFactors = FALSE
)

# Each of these has one column of its own and shares the other six with
# the rest, as copies of a data frame do in a session.
base <- mixed[seq_len(1e6), ]
derived <- lapply(seq_len(10), function(i) {
  out <- base
  out[[paste0("extra", i)]] <- runif(nrow(base))
  out
})

records <- lapply(seq_len(2e5), function(i) {
  list(id = i, name = paste0("record-", i), x = runif(8))
})

fits <- lapply(seq_len(2000), function(i) {
  lm(mpg ~ wt + hp, data = mtcars[sample(32, 32, TRUE), ])
})

datasets <- list(
  list(
    name = "data frame, 5e6 rows x 6 mixed columns",
    value = mixed,
    data_only = TRUE
  ),
  list(
    name = "runif(1e7)",
    value = runif(1e7),
    data_only = TRUE
  ),
  list(
    name = "5e6 strings, 5e5 distinct",
    value = sample(sprintf("customer-%06d", seq_len(5e5)), n, TRUE),
    data_only = TRUE
  ),
  list(
    name = "2e5 small lists",
    value = records,
    data_only = TRUE
  ),
  list(
    name = "2000 lm fits",
    value = fits,
    data_only = FALSE
  ),
  list(
    name = "10 data frames sharing 6 columns of 1e6 rows",
    value = derived,
    data_only = FALSE
  )
)


# ---- run ----

run_method <- function(method, dataset, file) {
  x <- dataset$value
  message(dataset$name, ": ", method$name)

  handle <- method$save(x, file)
  if (!isTRUE(all.equal(x, method$load(handle))))
    stop(method$name, " did not give back '", dataset$name, "'")

  save_time <- time_min(function() method$save(x, file))
  load_time <- time_min(function() method$load(handle))

  data.frame(
    data = dataset$name,
    method = method$name,
    size_mb = round(method$size(handle) / 2^20, 1),
    save_ms = round(save_time * 1000, 1),
    load_ms = round(load_time * 1000, 1)
  )
}

print_table <- function(dataset, rows) {
  cat(sprintf("\n### %s\n\n", dataset$name))

  cat("| Method | Size (MB) | Save (ms) | Load (ms) |\n")
  cat("|---|---:|---:|---:|\n")
  cat(
    sprintf(
      "| %s | %.1f | %.1f | %.1f |\n",
      rows$method,
      rows$size_mb,
      rows$save_ms,
      rows$load_ms
    ),
    sep = ""
  )
}

cat(sprintf(
  "%s, %s, rws %s%s\n",
  R.version.string,
  R.version$platform,
  packageVersion("rws"),
  if (has_qs2) paste0(", qs2 ", packageVersion("qs2")) else ""
))

file <- tempfile("rws-benchmark-")
results <- list()

for (dataset in datasets) {
  applicable <- Filter(
    function(method) dataset$data_only || !method$data_only,
    methods
  )

  rows <- do.call(rbind, lapply(applicable, run_method, dataset, file))
  print_table(dataset, rows)

  results[[length(results) + 1L]] <- rows
}

unlink(file)

if (!is.null(csv))
  write.csv(do.call(rbind, results), csv, row.names = FALSE)
