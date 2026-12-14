# Compare compact mode with and without entropy coding. Run from the
# repository root after installing rws, bench, ggplot2 and nycflights13.
#
#   Rscript --vanilla tools/code-entropy.R

library(rws)
library(bench)
source("tests/suite/helper.R")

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
  # Compare the residuals separately to estimate what remains to gain.
  # These vectors omit predictor headers and resets at block boundaries.
  delta_codes = steps - 1L,
  prediction_codes = ifelse(noise >= 0, 2L * noise, -2L * noise - 1L)
)

measure <- function(name) {
  x <- objects[[name]]
  run <- function(enabled) {
    if (enabled)
      Sys.unsetenv("RWS_ENTROPY")
    else
      Sys.setenv(RWS_ENTROPY = "0")
    bytes <- rws_serialize(x, "compact")
    stopifnot(identical(x, rws_unserialize(bytes), num.eq = FALSE, single.NA = FALSE))
    blocks <- written_blocks(bytes)
    gc(FALSE)
    save <- load <- numeric(7)
    for (i in seq_along(save)) {
      start <- hires_time()
      bytes <- rws_serialize(x, "compact")
      save[i] <- hires_time() - start
      start <- hires_time()
      restored <- rws_unserialize(bytes)
      load[i] <- hires_time() - start
    }
    data.frame(
      case = name,
      entropy = enabled,
      bytes = length(bytes),
      blocks = sum(blocks$method %% 16L == 4L),
      save_ms = round(median(save) * 1000, 2),
      load_ms = round(median(load) * 1000, 2)
    )
  }
  rbind(run(FALSE), run(TRUE))
}

results <- do.call(rbind, lapply(names(objects), measure))
print(results, row.names = FALSE)
