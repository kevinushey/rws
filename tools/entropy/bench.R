# Run in a checkout of the revision that README.md pins. It has no
# tools/packages.R, so install bench, ggplot2 and nycflights13 first.
library(rws)
library(bench)
source("tests/suite/helper.R")
Sys.unsetenv(compression_switches)
set.seed(205)
n <- 1000000L
steps <- sample(c(1L, 1L, 1L, 2L, 7L), n, TRUE)
noise <- sample(-2L:2L, n, TRUE, prob = c(.01, .04, .90, .04, .01))
keys <- sample.int(100000L, n, TRUE)
flights <- nycflights13::flights
diamonds <- ggplot2::diamonds
rows <- seq_len(524288L)
objects <- list(
  sparse1 = runif(n) < .01,
  sparse5 = runif(n) < .05,
  skew5 = sample.int(5L, n, TRUE, prob = .6^(1:5)),
  skew20 = sample.int(20L, n, TRUE, prob = .6^(1:20)),
  geometric = as.integer(rgeom(n, .3)),
  poisson = as.integer(rpois(n, 1000)),
  delays = flights$dep_delay,
  airtime = flights$air_time,
  distance = flights$distance,
  cut = diamonds$cut,
  depth = diamonds$depth,
  table = diamonds$table,
  deltas = cumsum(steps),
  predicted = cumsum(noise),
  linear = list(keys[rows], 2L * keys[rows] + noise[rows]),
  uniform = runif(n) < .5,
  color = diamonds$color,
  minute = flights$minute,
  runs = rep(1:4, each = 1024L, length.out = n),
  flights = as.data.frame(flights),
  short = sample.int(3L, 37L, TRUE),
  wide = as.integer(rgeom(n, .01))
)
states <- c("off" = 0L, "one" = 1L, "two" = 2L, "four" = 4L, "winner" = 4L)
# Use separate invocations for peak RSS. Keep data generation outside
# the measured processes, including the input streams for the load run.
args <- commandArgs(trailingOnly = TRUE)
if (length(args)) {
  stopifnot(length(args) == 1L, dir.exists(args))
  Sys.unsetenv("RWS_ENTROPY_WINNER")
  for (name in names(objects)) {
    x <- objects[[name]]
    path <- file.path(args, name)
    saveRDS(x, paste0(path, ".rds"), compress = FALSE)
    for (k in c(0L, 4L)) {
      Sys.setenv(RWS_ENTROPY = k)
      raw <- rws_serialize(x, "compact")
      if (name == "sparse1")
        stopifnot(has_feature(raw, 34L) == (k == 4L))
      writeBin(raw, paste0(path, ".", k))
    }
  }
  quit(save = "no")
}

measure <- function(name) {
  x <- objects[[name]]
  run <- function(state) {
    Sys.setenv(RWS_ENTROPY = states[[state]], RWS_ENTROPY_WINNER = as.integer(state == "winner"))
    start <- hires_time()
    bytes <- rws_serialize(x, "compact")
    saved <- hires_time()
    restored <- rws_unserialize(bytes)
    loaded <- hires_time()
    stopifnot(identical(x, restored, num.eq = FALSE, single.NA = FALSE))
    b <- written_blocks(bytes)
    active <- b$method %% 16L == 10L
    stopifnot(has_feature(bytes, 34L) == any(active))
    if (name == "sparse1" && state == "four")
      stopifnot(any(active))
    data.frame(
      states = state,
      bytes = length(bytes),
      save_ms = 1000 * (saved - start),
      load_ms = 1000 * (loaded - saved),
      method = paste(unique(b$filter[active]), collapse = "/")
    )
  }
  invisible(lapply(names(states), run))
  rounds <- lapply(1:7, function(i) {
    gc(FALSE)
    do.call(rbind, lapply(sample(names(states)), run))
  })
  trials <- do.call(rbind, rounds)
  for (k in names(states)) {
    t <- trials[trials$states == k, ]
    cat(
      name,
      k,
      t$bytes[1],
      sprintf("%.2f", median(t$save_ms)),
      sprintf("%.2f", median(t$load_ms)),
      t$method[1],
      "\n"
    )
  }
}
cat("input states bytes save_ms load_ms methods\n")
invisible(lapply(names(objects), measure))
