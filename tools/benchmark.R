# Compare all four rws compression modes with R's own serialization and
# with qs2. Measure save time, load time and size for several kinds of data.
#
#   R CMD INSTALL .
#   Rscript tools/benchmark.R [--no-open] [results.csv] [report.html]
#   Rscript tools/benchmark.R --diagnostics [--equal-payloads] [results.csv]
#
# Prints one Markdown table for each dataset, writes all of the results to
# the CSV file if one is named, and writes an HTML report and opens it in the
# browser. The report goes to the named HTML file, or to a new file in the
# temporary directory if none is named; --no-open leaves it unopened. The rws
# that is measured is the installed one, so install the working tree first.
# Diagnostics measure balanced compression only.
# Needs the bench package. The qs2 rows are left out if qs2 is not installed,
# the flights datasets if nycflights13 is not, and the plots if ggplot2 is not.

library(rws)

for (package in c("bench", "parallel")) {
  if (!requireNamespace(package, quietly = TRUE))
    stop("the ", package, " package is needed to run the benchmark")
}

has_qs2 <- requireNamespace("qs2", quietly = TRUE)
if (!has_qs2)
  message("qs2 is not installed; leaving it out")

has_flights <- requireNamespace("nycflights13", quietly = TRUE)
if (!has_flights)
  message("nycflights13 is not installed; leaving the flights datasets out")

has_plots <- has_flights && requireNamespace("ggplot2", quietly = TRUE)
if (has_flights && !has_plots)
  message("ggplot2 is not installed; leaving the plots out")

has_zstd <- !inherits(
  try(saveRDS(1, tempfile(), compress = "zstd"), silent = TRUE),
  "try-error"
)

args <- commandArgs(trailingOnly = TRUE)
open_report <- !("--no-open" %in% args)

csv <- NULL
report <- NULL

diagnostics <- "--diagnostics" %in% args
equal_payloads <- "--equal-payloads" %in% args
if (equal_payloads && !diagnostics)
  stop("--equal-payloads needs --diagnostics")
for (arg in setdiff(args, c("--no-open", "--diagnostics", "--equal-payloads"))) {
  extension <- tolower(tools::file_ext(arg))

  if (extension == "csv")
    csv <- arg
  else if (extension == "html")
    report <- arg
  else
    stop("'", arg, "' is neither a .csv file nor a .html file")
}

# Beside the session's temporary directory and not in it, since that one is
# deleted when the script ends, and the browser may load the report later.
if (is.null(report)) {
  report <- file.path(
    dirname(tempdir()),
    format(Sys.time(), "rws-benchmark-%Y%m%d-%H%M%S.html")
  )
}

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

rws_modes <- c("none", "fast", "balanced", "compact")

rws_files <- lapply(rws_modes, function(mode) {
  file_method(
    paste0("rws_write, ", mode),
    function(x, file) rws_write(x, file, compress = mode),
    rws_read
  )
})

rws_memory <- lapply(rws_modes, function(mode) {
  memory_method(
    paste0("rws_serialize, ", mode, " (memory)"),
    function(x) rws_serialize(x, compress = mode),
    rws_unserialize
  )
})

rds_methods <- list(
  file_method(
    "saveRDS, uncompressed",
    function(x, file) saveRDS(x, file, compress = FALSE),
    readRDS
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
  )
)

qs_methods <- list(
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
  )
)

base_memory <- memory_method(
  "serialize, xdr = FALSE (memory)",
  function(x) serialize(x, NULL, xdr = FALSE),
  unserialize
)

methods <- c(rds_methods, rws_files, qs_methods, list(base_memory), rws_memory)
methods <- Filter(Negate(is.null), methods)


# The equality probe is deliberately limited to ordinary top-level atomic
# columns and list elements. Ignore aliases and strip attributes only on
# the comparison copies. No class-specific comparison methods are called.
equal_bytes <- function(x) {
  if (!is.list(x) || (is.object(x) && !is.data.frame(x)))
    return(NA_real_)
  values <- unclass(x)
  values <- Filter(function(v) {
    typeof(v) %in% c("integer", "logical", "double", "complex", "raw") &&
      !is.object(v) && !.Call(rws:::r_rws_is_altrep, v)
  }, values)
  if (length(values) > 128)
    return(NA_real_)

  total <- 0
  for (i in seq_along(values)) {
    v <- values[[i]]
    earlier <- values[seq_len(i - 1L)]
    if (any(vapply(earlier, function(y) .Call(rws:::r_rws_same_object, v, y), logical(1))))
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

if (diagnostics) {
  n <- 65536L
  values <- runif(n)
  corpus <- list(
    noise = values,
    copies = list(values, values[], values),
    ordered = cumsum(sample.int(8L, n, TRUE)),
    measurements = replace(round(values, 2), seq(1, n, 3001), pi),
    labels = sample(sprintf("id-%05d", 1:8000), n, TRUE),
    categories = sample(letters, n, TRUE),
    models = lapply(1:10, function(i) lm(mpg ~ wt + hp, data = mtcars))
  )
  if (has_flights) {
    corpus$flights <- nycflights13::flights
    corpus$weather <- nycflights13::weather
  }
  if (has_plots)
    corpus$plot <- ggplot2::ggplot(mtcars, ggplot2::aes(wt, mpg)) + ggplot2::geom_point()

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
  quit(save = "no")
}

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

if (has_flights)
  flights <- nycflights13::flights

# Four of the plots hold the flights, as plots of one data frame do in a
# session. They are made here and not in a function, so that the environment
# each of them keeps is the global one, which is saved as a reference to it,
# and not a frame whose variables would be saved with the plot.
if (has_plots) {
  library(ggplot2)

  daily <- aggregate(
    dep_delay ~ month + day + origin,
    data = flights,
    FUN = mean
  )
  daily$date <- as.Date(sprintf("2013-%02d-%02d", daily$month, daily$day))

  plots <- list(
    delays = ggplot(flights, aes(dep_delay, arr_delay)) +
      geom_point(alpha = 0.1) +
      geom_smooth(method = "lm"),
    air_time = ggplot(flights, aes(air_time, fill = origin)) +
      geom_histogram(binwidth = 10) +
      facet_wrap(~ origin),
    carriers = ggplot(flights, aes(carrier, distance)) +
      geom_boxplot() +
      coord_flip() +
      theme_minimal(),
    departures = ggplot(flights, aes(factor(hour), fill = origin)) +
      geom_bar(position = "dodge") +
      labs(x = "Hour of departure", y = "Flights"),
    daily = ggplot(daily, aes(date, dep_delay, colour = origin)) +
      geom_line() +
      scale_x_date(date_breaks = "1 month", date_labels = "%b")
  )
}

# A dataset's compared(), if it has one, gives what run_method() compares of
# the value and of what a method gave back for it, in place of the two.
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
  ),
  if (has_flights) list(
    name = "nycflights13 flights, 336776 rows x 19 columns",
    value = flights,
    data_only = TRUE
  ),
  # all.equal() takes any two plots as equal, since it does not look into an
  # S7 object, so the plots are compared by their attributes, which hold
  # their properties.
  if (has_plots) list(
    name = "5 ggplot2 plots, 4 of them of the flights",
    value = plots,
    data_only = FALSE,
    compared = function(plots) lapply(plots, attributes)
  )
)
datasets <- Filter(Negate(is.null), datasets)


# ---- run ----

run_method <- function(method, dataset, file) {
  x <- dataset$value
  message(dataset$name, ": ", method$name)

  compared <- if (is.null(dataset$compared)) identity else dataset$compared
  handle <- method$save(x, file)
  if (!isTRUE(all.equal(compared(x), compared(method$load(handle)))))
    stop(method$name, " did not give back '", dataset$name, "'")

  save_time <- time_min(function() method$save(x, file))
  load_time <- time_min(function() method$load(handle))

  data.frame(
    data = dataset$name,
    method = method$name,
    size_mb = round(method$size(handle) / 2^20, 1),
    save_ms = round(save_time * 1000, 1),
    load_ms = round(load_time * 1000, 1),
    stringsAsFactors = FALSE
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



# ---- report ----

report_style <- '
:root {
  color-scheme: light dark;
  --page: #f9f9f9;
  --surface: #ffffff;
  --ink: #191919;
  --ink-secondary: #666666;
  --hairline: #e7e7e7;
  --baseline: #c2c2c2;
  --bar-rws: #257de0;
  --bar-other: #8f8f8f;
}

@media (prefers-color-scheme: dark) {
  :root {
    --page: #0b0b0b;
    --surface: #191919;
    --ink: #efefef;
    --ink-secondary: #9c9c9c;
    --hairline: #303030;
    --baseline: #474747;
    --bar-rws: #338ced;
    --bar-other: #6f6f6f;
  }
}

body {
  margin: 0;
  padding: 32px 24px 64px;
  background: var(--page);
  color: var(--ink);
  font: 14px/1.5 system-ui, -apple-system, "Segoe UI", sans-serif;
}

main {
  max-width: 1080px;
  margin: 0 auto;
}

h1 {
  margin: 0 0 4px;
  font-size: 22px;
}

h2 {
  margin: 0 0 12px;
  font-size: 15px;
}

p {
  margin: 0 0 8px;
  color: var(--ink-secondary);
}

.legend span {
  margin-right: 16px;
  white-space: nowrap;
}

.legend i {
  display: inline-block;
  width: 10px;
  height: 10px;
  margin-right: 6px;
  border-radius: 2px;
  background: var(--bar-other);
}

.legend .rws i {
  background: var(--bar-rws);
}

section {
  margin-top: 20px;
  padding: 16px 20px;
  overflow-x: auto;
  background: var(--surface);
  border: 1px solid var(--hairline);
  border-radius: 8px;
}

table {
  width: 100%;
  min-width: 720px;
  border-collapse: collapse;
  table-layout: fixed;
}

th, td {
  padding: 5px 8px;
  border-top: 1px solid var(--hairline);
  font-weight: 400;
  text-align: left;
}

thead th {
  border-top: 0;
  color: var(--ink-secondary);
  font-size: 12px;
}

tbody tr:hover {
  background: var(--page);
}

tr.rws th {
  font-weight: 600;
}

.measure {
  display: flex;
  align-items: center;
  gap: 10px;
}

.figure {
  display: inline-block;
  flex: none;
  width: 6em;
  text-align: right;
  font-variant-numeric: tabular-nums;
}

.best .figure {
  font-weight: 700;
}

.track {
  flex: 1;
  padding: 3px 0;
  border-left: 1px solid var(--baseline);
}

.bar {
  display: block;
  min-width: 1px;
  height: 10px;
  border-radius: 0 4px 4px 0;
  background: var(--bar-other);
}

tr.rws .bar {
  background: var(--bar-rws);
}

td:hover .bar {
  filter: brightness(1.15);
}
'

report_page <- '<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>rws benchmark</title>
<style>%s</style>
</head>
<body>
<main>
<h1>rws benchmark</h1>
<p>%s</p>
<p>%s</p>
<p class="legend">
<span class="rws"><i></i>rws</span>
<span><i></i>other methods</span>
</p>
<p>
Less is better. A time is the least of up to 5 runs. A bar is as long as its
figure is against the largest in its column of the table, and the figure in
bold is the least of the column.
</p>
%s
</main>
</body>
</html>'

report_section <- '<section>
<h2>%s</h2>
<table>
<colgroup><col style="width: 25%%"><col><col><col></colgroup>
<thead>
<tr>
<th scope="col">Method</th>
<th scope="col"><span class="figure">Size (MB)</span></th>
<th scope="col"><span class="figure">Save (ms)</span></th>
<th scope="col"><span class="figure">Load (ms)</span></th>
</tr>
</thead>
<tbody>
%s
</tbody>
</table>
</section>'

report_cell <- paste0(
  '<td%s title="%s: %s">',
  '<div class="measure">',
  '<span class="figure">%s</span>',
  '<span class="track"><span class="bar" style="width: %.1f%%"></span></span>',
  '</div>',
  '</td>'
)

html_escape <- function(x) {
  x <- gsub("&", "&amp;", x, fixed = TRUE)
  x <- gsub("<", "&lt;", x, fixed = TRUE)
  x <- gsub(">", "&gt;", x, fixed = TRUE)
  gsub("\"", "&quot;", x, fixed = TRUE)
}

# One column of a dataset's table, as a cell for each of its methods.
report_cells <- function(rows, column, least) {
  values <- rows[[column]]
  is_least <- values == min(values)

  sprintf(
    report_cell,
    ifelse(is_least, ' class="best"', ""),
    html_escape(rows$method),
    ifelse(
      is_least,
      paste("the", least),
      sprintf("%.1f times the %s", values / min(values), least)
    ),
    formatC(values, format = "f", digits = 1L, big.mark = ","),
    100 * values / max(values)
  )
}

report_table <- function(rows) {
  cells <- paste0(
    sprintf('<th scope="row">%s</th>', html_escape(rows$method)),
    report_cells(rows, "size_mb", "smallest"),
    report_cells(rows, "save_ms", "fastest save"),
    report_cells(rows, "load_ms", "fastest load")
  )

  sprintf(
    report_section,
    html_escape(rows$data[[1L]]),
    paste0(
      ifelse(startsWith(rows$method, "rws_"), '<tr class="rws">', "<tr>"),
      cells,
      "</tr>",
      collapse = "\n"
    )
  )
}

# 'results' holds the rows of each dataset, as run_method() gives them.
write_report <- function(results, versions, path) {
  page <- sprintf(
    report_page,
    report_style,
    html_escape(versions),
    format(Sys.time(), "%Y-%m-%d %H:%M"),
    paste(vapply(results, report_table, character(1L)), collapse = "\n")
  )

  writeLines(page, path)
}

versions <- sprintf(
  "%s, %s, rws %s%s",
  R.version.string,
  R.version$platform,
  packageVersion("rws"),
  if (has_qs2) paste0(", qs2 ", packageVersion("qs2")) else ""
)

cat(versions, "\n", sep = "")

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

write_report(results, versions, report)
message("the report is in ", normalizePath(report))

if (open_report)
  browseURL(normalizePath(report))
