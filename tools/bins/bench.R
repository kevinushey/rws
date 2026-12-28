# The inputs of tools/entropy/bench.R, with bins off and on.
library(rws)
set.seed(205)
n <- 1000000L
steps <- sample(c(1L, 1L, 1L, 2L, 7L), n, TRUE)
noise <- sample(-2L:2L, n, TRUE, prob = c(.01, .04, .90, .04, .01))
keys <- sample.int(100000L, n, TRUE)
flights <- nycflights13::flights
rows <- seq_len(524288L)
objects <- list(
  "1% TRUE" = runif(n) < .01,
  sparse5 = runif(n) < .05,
  "Five skewed integers" = sample.int(5L, n, TRUE, prob = .6^(1:5)),
  skew20 = sample.int(20L, n, TRUE, prob = .6^(1:20)),
  geometric = as.integer(rgeom(n, .3)),
  poisson = as.integer(rpois(n, 1000)),
  "Departure delays" = flights$dep_delay,
  airtime = flights$air_time,
  distance = flights$distance,
  "Positive steps" = cumsum(steps),
  "Walk with 90% zero steps" = cumsum(noise),
  "Key and noisy linear response" = list(keys[rows], 2L * keys[rows] + noise[rows]),
  "Uniform logicals" = runif(n) < .5,
  minute = flights$minute,
  "Runs of 1,024 equal integers" = rep(1:4, each = 1024L, length.out = n),
  "Entire flights table" = as.data.frame(flights),
  "Geometric counts, p = 0.01" = as.integer(rgeom(n, .01))
)
timed <- nzchar(Sys.getenv("TIMED"))
best <- function(f, reps) { t <- Inf; for (i in seq_len(reps)) { s <- Sys.time(); f(); t <- min(t, as.numeric(Sys.time() - s, units = "secs")) }; 1e3 * t }
for (name in names(objects)) {
  x <- objects[[name]]
  Sys.setenv(RWS_BINS = "0"); off <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_BINS"); on <- rws_serialize(x, "compact")
  stopifnot(identical(rws_unserialize(on), x, num.eq = FALSE, single.NA = FALSE))
  line <- sprintf("| %s | %s → %s | %.1f%% |", name, format(length(off), big.mark = ","), format(length(on), big.mark = ","), 100 * (1 - length(on) / length(off)))
  if (timed) {
    Sys.setenv(RWS_BINS = "0"); s0 <- best(function() rws_serialize(x, "compact"), 7)
    Sys.unsetenv("RWS_BINS"); s1 <- best(function() rws_serialize(x, "compact"), 7)
    line <- paste(line, sprintf("%.2f → %.2f | %.2f → %.2f |", s0, s1, best(function() rws_unserialize(off), 7), best(function() rws_unserialize(on), 7)))
  }
  cat(line, "\n")
}
