# Run in a checkout of the revision that README.md pins, against the
# temporary #280 benchmark build. It takes compression_test() from that
# revision's helper.R, not scope_compression_test().
library(rws)
source("tests/suite/helper.R")
set.seed(280)
Sys.unsetenv(c(compression_switches, "RWS_ENTROPY_WINNER", "RWS_ENTROPY"))
prefix <- c(pack = 0L, delta = 19L, predict = 20L, column = 20L)
check <- function(x, kind = NULL, win = TRUE, wide = FALSE) {
  Sys.unsetenv("RWS_ENTROPY")
  base <- rws_serialize(x, "compact")
  for (states in c(1L, 2L, 4L)) {
    Sys.setenv(RWS_ENTROPY = states)
    data <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_ENTROPY")
    stopifnot(identical(x, rws_unserialize(data), num.eq = FALSE, single.NA = FALSE))
    if (win) {
      stopifnot(length(data) < length(base), has_feature(data, 34))
      b <- written_blocks(data)
      active <- b$method %% 16L == 10L
      stopifnot(any(active & b$filter == kind))
      at <- b$payload[active] + prefix[b$filter[active]]
      stopifnot(all(as.integer(data[at]) == states))
      if (wide)
        stopifnot(any(as.integer(data[at + 1]) > 8 & as.integer(data[at + 2]) > 0))
    } else {
      stopifnot(identical(data, base))
    }
  }
}
for (n in 65533:65536) {
  check(runif(n) < .05, "pack")
  check(as.integer(rgeom(n, .01)), "pack", wide = TRUE)
  check(cumsum(sample(c(1L, 1L, 1L, 2L, 7L), n, TRUE)), "delta")
  keys <- sample.int(100000L, n, TRUE)
  noise <- sample(-2L:2L, n, TRUE, prob = c(.01, .04, .9, .04, .01))
  check(list(keys, 2L * keys + noise), "column")
}
check(runif(1e6) < .5, win = FALSE)
check(rep(1:4, each = 1024L, length.out = 1000000L), win = FALSE)
check(rep(1:2, 200), win = FALSE)
# Include bitwise-distinct exceptional doubles in both payload types.
n <- 32767L
keys <- sample.int(50000L, n, TRUE)
noise <- sample(-2L:2L, n, TRUE, prob = c(.01, .04, .90, .04, .01))
d <- as.double(2 * keys + noise)
d[c(2, 13, 18, 80, 30406)] <- c(-0, Inf, -Inf, NA_real_, NaN)
check(list(keys, d), "column")
d <- as.double(rgeom(n, .01))
d[c(2, 13, 18)] <- c(-0, NaN, NA_real_)
check(d, "pack", wide = TRUE)
steps <- cumsum(sample(c(1L, 1L, 1L, 2L, 7L), n, TRUE))
steps[c(3, 33, 37)] <- NA_integer_
check(steps, "delta")
Sys.setenv(RWS_DELTA = 0)
check(cumsum(noise), "predict")
Sys.unsetenv("RWS_DELTA")

# A narrower search keeps the ordinary predictor despite losing the
# delta trial, and each decoder reads its own lane count from the stream.
Sys.setenv(RWS_ENTROPY_WINNER = 1)
check(cumsum(noise), "predict")
check(list(keys, 2L * keys + noise), "column")

# Force the ordinary walk to keep fixed-width differences. The deferred
# search must copy those codes before subsequent filters reuse them.
Sys.setenv(RWS_PREDICT = 0)
ordinary <- written_blocks(rws_serialize(steps, "compact"))
stopifnot(any(ordinary$filter == "delta"))
check(steps, "delta")
Sys.unsetenv(c("RWS_PREDICT", "RWS_ENTROPY_WINNER"))

# Compact is the only mode in this experiment.
for (mode in c("fast", "balanced")) {
  Sys.setenv(RWS_ENTROPY = 4)
  data <- rws_serialize(steps, mode)
  Sys.unsetenv("RWS_ENTROPY")
  stopifnot(identical(data, rws_serialize(steps, mode)))
}
# Grid packing is the only packing plan for these ratios.
if (packs_decimals()) {
  set.seed(280)
  grid <- rgeom(32768L, .01) / 3
  Sys.setenv(RWS_ENTROPY_WINNER = 1)
  stopifnot(has_feature(rws_serialize(grid, "compact"), 18L))
  check(grid, "pack", wide = TRUE)
  Sys.unsetenv("RWS_ENTROPY_WINNER")
}

# Check the temporary reader's error paths on a one-bit model.
set.seed(281)
Sys.setenv(RWS_ENTROPY = 4)
data <- rws_serialize(runif(65536L) < .05, "compact")
Sys.unsetenv("RWS_ENTROPY")
b <- written_blocks(data)
at <- b$payload[b$method %% 16L == 10L]
stopifnot(length(at) == 1L, identical(data[at + 0:2], as.raw(c(4, 1, 0))))
reject <- function(index, value, message) {
  altered <- replace(data, index, as.raw(value))
  error <- tryCatch(rws_unserialize(altered), error = conditionMessage)
  stopifnot(is.character(error), grepl(message, error, fixed = TRUE))
}
# One byte each for packing and base precedes the two-byte payload size.
stopifnot(data[at - 4L] == as.raw(1L))
reject(at - 4L, 0, "invalid entropy parameters")
reject(at, 3, "invalid entropy parameters")
reject(at + 3:6, 0, "incomplete entropy table")
reject(at + 7:10, 0, "invalid entropy state")
bytes <- varint_at(data, at - 2L)
stopifnot(bytes[2] == at, bytes[1] > 128L)
reject(at - 2:1, varints(bytes[1] - 1), "short entropy stream")

# With the 3% gate relaxed to 0%, the complete 8,198-byte packed block
# becomes 8,053, 8,056 or 8,064 bytes for one, two or four states. All
# three improvements are too small to justify replacing the ordinary block.
set.seed(282)
draws <- runif(65536L)
borderline <- draws < .42
ordinary <- written_blocks(rws_serialize(borderline, "compact"))
stopifnot(sum(ordinary$filter == "pack") == 1L, ordinary$written[ordinary$filter == "pack"] == 8198)
check(borderline, win = FALSE)
check(draws < .05, "pack")

# Both double vectors pass the numeric block threshold. Only the second
# reaches 1,024 codes. Delta blocks exclude the separately stored first value.
set.seed(283)
sparse <- as.double(runif(1024L) < .05)
check(sparse[-1024L], win = FALSE)
check(sparse, "pack")
compression_test({
  Sys.setenv(RWS_DELTA = 1, RWS_ENTROPY_WINNER = 1)
  walk <- cumsum(sample(c(1L, 1L, 1L, 2L, 7L), 1025L, TRUE))
  check(walk[-1025L], win = FALSE)
  check(walk, "delta")

  # Use exact double differences to cross the 24-bit limit without
  # integer overflow. The two extremes fix the range of the codes.
  set.seed(284)
  low <- sample.int(65536L, 32767L, TRUE) - 1L
  high <- runif(32767L) < .2
  for (width in 24:25) {
    steps <- low + high * (2^width - 65536)
    steps[1:2] <- c(0, 2^width - 1)
    walk <- cumsum(c(0, steps))
    base <- rws_serialize(walk, "compact")
    b <- written_blocks(base)
    at <- b$payload[b$filter == "delta"]
    stopifnot(length(at) == 1L, as.integer(base[at + 16L]) == width)
    check(walk, "delta", win = width == 24L, wide = TRUE)
  }
  Sys.unsetenv("RWS_ENTROPY_WINNER")
})
cat("entropy checks passed\n")
