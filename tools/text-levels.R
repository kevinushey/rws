# From the repository root, after building the temporary package as in
# text-levels.md, run in a fresh R process for each object and trial.
# Rscript --vanilla tools/text-levels.R <library> <object> <trial>
args <- commandArgs(TRUE)
stopifnot(length(args) == 3L)
library(rws, lib.loc = args[[1L]])
name <- args[[2L]]
trial <- match.arg(args[[3L]], c("6", "15", "19", "btopt"))
Sys.setenv(RWS_TEXT_ZSTD = 1)
set.seed(201)
n <- 1000000L
ids <- function(i) sprintf("customer-%07d", i)
lines_of_code <- function(pkg) {
  objects <- as.list(asNamespace(pkg), all.names = TRUE)
  unlist(lapply(Filter(is.function, objects), deparse), use.names = FALSE)
}

x <- switch(name,
  shuffled = ids(sample.int(n)),
  ordered = ids(seq_len(n)),
  repeated = ids(sample.int(n / 2, n, TRUE)),
  timestamps = format(
    as.POSIXct(1.7e9 + cumsum(rexp(n)), origin = "1970-01-01", tz = "UTC"),
    "%Y-%m-%d %H:%M:%S"
  ),
  news = unlist(lapply(
    list.files(R.home("doc"), "^NEWS(\\.[0-9]+)?$", full.names = TRUE),
    readLines, warn = FALSE
  ), use.names = FALSE),
  code = unlist(lapply(
    c("stats", "utils", "graphics", "grDevices", "tools", "methods"),
    lines_of_code
  ), use.names = FALSE),
  tools = as.list(asNamespace("tools"), all.names = TRUE),
  records = lapply(seq_len(50000), function(i) list(
    id = i, name = paste0("record-", i), x = round(runif(8), 2),
    tags = sample(letters, 3), n = sample.int(100L, 5)
  )),
  numeric = runif(n),
  raw = charToRaw(paste(ids(seq_len(100000L)), collapse = "\n")),
  stop("unknown workload")
)
stopifnot(length(x) > 0L)

# Warm the writer and compare the exact same object in the same process.
Sys.setenv(RWS_BENCH_LEVEL = "6")
reference <- rws_serialize(x, "compact")
Sys.setenv(RWS_BENCH_LEVEL = trial)
path <- tempfile()
elapsed <- function(expr) {
  gc(FALSE)
  start <- bench::hires_time()
  force(expr)
  as.numeric(bench::hires_time() - start) * 1000
}
save_ms <- median(replicate(3, elapsed(rws_write(x, path, "compact"))))
load_ms <- median(replicate(5, elapsed(rws_read(path))))
bytes <- readBin(path, "raw", file.size(path))
unlink(path)
stopifnot(length(bytes) <= length(reference))
if (name %in% c("numeric", "raw") || trial == "6")
  stopifnot(identical(bytes, reference))
if (name %in% c("shuffled", "records") && trial != "6")
  stopifnot(length(bytes) < length(reference))
# Compare through the reader, including bytecode, without depending on
# equality of newly constructed environments inside namespace objects.
if (name == "tools") {
  stopifnot(identical(serialize(rws_unserialize(bytes), NULL),
                      serialize(rws_unserialize(reference), NULL)))
} else {
  stopifnot(identical(x, rws_unserialize(bytes), num.eq = FALSE, single.NA = FALSE))
}
cat(name, trial, length(bytes), round(save_ms, 2), round(load_ms, 2), "\n")
