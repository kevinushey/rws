# Run in the checkout with the experimental build. stdout gets timings,
# stderr gets a separate, untimed log of the sample decisions.
library(rws)
library(bench)
source("tests/suite/helper.R")
Sys.unsetenv(compression_switches)

set.seed(4)
x <- rnorm(32768)
single <- readBin(writeBin(x, raw(), size = 4), "double", length(x), size = 4)
objects <- list(single = single, normals = x)
for (w in 7:20)
  objects[[paste0("binary", w)]] <- round(x * 2^w) / 2^w
for (w in seq(9, 29, 2))
  objects[[paste0("int", w)]] <- sample.int(2^w, 65536L, TRUE) - 1L

set.seed(274)
signal <- 12 + cumsum(rnorm(32768, sd = .01))
sensor <- round(signal, 3)
# One value just off the decimal grid in every 64.
j <- seq(1L, length(sensor), 64L)
almost <- sensor
almost[j] <- almost[j] + 2^-40
f <- nycflights13::flights
fit <- lm(arr_delay ~ dep_delay + air_time + distance, data = f)
objects <- c(objects, list(
  sensor = sensor,
  almost = almost,
  narrow = runif(32768, 1, 1.25),
  narrow_normal = 40 + x / 2,
  integer_fields = (sample.int(512L, 65536L, TRUE) - 1L) * 65536L + sample.int(512L, 65536L, TRUE),
  integer_random = sample.int(2^31 - 1, 65536L, TRUE),
  integer_steps = cumsum(sample(-50:50, 65536L, TRUE)),
  elevation = volcano,
  delay = f$dep_delay,
  residuals = unname(residuals(fit)),
  fitted = unname(fitted(fit)),
  humidity = nycflights13::weather$humid,
  diamonds = ggplot2::diamonds$carat,
  marginal = runif(32768, 1, 1.5),
  flights = as.data.frame(f)
))

modes <- c("off", "raw", "byte", "bit", "planes", "full", "sample", "one")
measure <- function(name, mode, round) {
  x <- objects[[name]]
  Sys.setenv(RWS_BIT_SHUFFLE = mode)
  start <- hires_time()
  stream <- rws_serialize(x, "compact")
  saved <- hires_time()
  y <- rws_unserialize(stream)
  loaded <- hires_time()
  stopifnot(identical(x, y, num.eq = FALSE, single.NA = FALSE))
  blocks <- written_blocks(stream)
  used <- sum(blocks$method %% 16L == 10L)
  stopifnot(has_feature(stream, 34L) == (used > 0L))
  if (name == "single" && mode == "bit")
    stopifnot(used == 1L)
  if (round > 0L)
    cat(sprintf(
      "%s,%s,%d,%d,%d,%.6f,%.6f\n",
      name, mode, round, length(stream), used, 1000 * (saved - start), 1000 * (loaded - saved)
    ))
  length(stream)
}

cat("input,mode,round,bytes,bit_blocks,save_ms,load_ms\n")
for (name in names(objects)) {
  sizes <- vapply(modes, function(mode) measure(name, mode, 0), numeric(1))
  stopifnot(sizes["full"] <= sizes["sample"], sizes["sample"] <= sizes["one"], sizes["one"] <= sizes["off"])
  message("# ", name)
  stopifnot(measure(name, "trace", 0) == sizes["sample"])
  for (i in 1:9) {
    gc(FALSE)
    for (mode in sample(modes))
      stopifnot(measure(name, mode, i) == sizes[mode])
  }
}
