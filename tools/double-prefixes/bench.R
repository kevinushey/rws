# Run from the root of the temporary #273 build.
library(rws)
library(bench)
source("tests/suite/helper.R")
Sys.unsetenv(compression_switches)
set.seed(3)
n <- 32768L
issue <- 40 + rnorm(n, sd = .5)
clusters <- sample(c(-75, -122, 40, 52), n, TRUE) + rnorm(n, sd = .005)
f <- as.data.frame(nycflights13::flights)
fit <- lm(arr_delay ~ dep_delay + air_time + distance, data = f)
design <- model.matrix(fit)
response <- model.response(model.frame(fit))
# 4,096 regressions on successive sets of 64 complete flights.
coefs <- vapply(0:4095, function(i) {
  rows <- 64 * i + seq_len(64)
  unname(lm.fit(design[rows, ], response[rows])$coefficients)
}, numeric(4))
roads <- terra::unwrap(readRDS(system.file("ex/lux_highways.rds", package = "terra")))
xy <- terra::geom(roads)[, c("x", "y")]
dense <- matrix(rnorm(512L^2), nrow = 512L)
objects <- list(
  issue = issue,
  clusters = clusters,
  residuals = unname(fit$residuals),
  fitted = unname(fit$fitted.values),
  coefficients = coefs,
  longitude = xy[, 1],
  latitude = xy[, 2],
  coordinates = xy,
  humidity = nycflights13::weather$humid,
  noise = rnorm(n),
  matrix = dense,
  covariance = crossprod(dense) / nrow(dense),
  repeated = sample(rnorm(3000), n, TRUE),
  multiples = round(rnorm(n), 2),
  analysis = list(flights = f, design = design, fit = fit)
)

measure <- function(name) {
  x <- objects[[name]]
  run <- function(split) {
    Sys.setenv(RWS_DOUBLE_PREFIX = split)
    start <- hires_time()
    data <- rws_serialize(x, "compact")
    saved <- hires_time()
    y <- rws_unserialize(data)
    loaded <- hires_time()
    stopifnot(identical(x, y, num.eq = FALSE, single.NA = FALSE))
    b <- written_blocks(data)
    at <- b$payload[b$method == 0x62]
    stopifnot(has_feature(data, 33) == (length(at) > 0L))
    if (name == "clusters" && split == 1L)
      stopifnot(length(at) == 1L)
    widths <- if (length(at)) paste(as.integer(data[at]), as.integer(data[at + 1L]), sep = "/") else "-"
    data.frame(
      input = name,
      split = split,
      bytes = length(data),
      save_ms = 1000 * (saved - start),
      load_ms = 1000 * (loaded - saved),
      wins = length(at),
      widths = paste(unique(widths), collapse = "+")
    )
  }
  modes <- c(0, 1, 2, 13, 16, 19, 25)
  if (name == "analysis")
    modes <- c(0, 1, 2, 13)
  invisible(lapply(modes, run))
  rounds <- lapply(1:13, function(i) {
    gc(FALSE)
    result <- do.call(rbind, lapply(sample(modes), run))
    total <- result$save_ms + result$load_ms
    result$round <- i
    result$paired_ms <- total - total[result$split == 0]
    result
  })
  do.call(rbind, rounds)
}
trials <- do.call(rbind, lapply(names(objects), measure))
write.csv(trials, row.names = FALSE)
