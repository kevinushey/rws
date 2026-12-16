# Run from the root of the temporary #273 build.
library(rws)
source("tests/suite/helper.R")
Sys.unsetenv(compression_switches)
set.seed(273)
check <- function(x, width, win = TRUE) {
  Sys.unsetenv("RWS_DOUBLE_PREFIX")
  ordinary <- rws_serialize(x, "compact")
  Sys.setenv(RWS_DOUBLE_PREFIX = width)
  bytes <- rws_serialize(x, "compact")
  Sys.unsetenv("RWS_DOUBLE_PREFIX")
  stopifnot(identical(x, rws_unserialize(bytes), num.eq = FALSE, single.NA = FALSE))
  stopifnot(has_feature(bytes, 33L) == win)
  if (win) {
    b <- written_blocks(bytes)
    at <- b$payload[b$method == 0x62]
    stopifnot(length(at) > 0, length(bytes) < length(ordinary))
    if (width > 2)
      stopifnot(all(as.integer(bytes[at]) == width))
  } else {
    stopifnot(identical(ordinary, bytes))
  }
  invisible(bytes)
}

# Distinct NaN payloads, signs, infinities and missing values must
# survive the rare-prefix path in blocks of varying alignment.
nan <- readBin(as.raw(c(0x42, 0, 0, 0, 0, 0, 0xf8, 0x7f)), "double", 1, endian = "little")
special <- c(0, -0, Inf, -Inf, NA_real_, NaN, nan)
for (n in 32761:32769) {
  x <- sample(c(-75, -122, 40, 52), n, TRUE) + rnorm(n, sd = .005)
  x[2:8] <- special
  check(x, 1L)
  check(x, 2L)
  check(x, 25L)
}
check(rep(x, 3L), 1L)
check(rep(c(1, 2, 3, NA_real_), 8192L), 1L, FALSE)
check(x[1:100], 1L, FALSE)
set.seed(3)
check(40 + rnorm(32768, sd = .5), 16L, FALSE)
for (mode in c("fast", "balanced")) {
  Sys.setenv(RWS_DOUBLE_PREFIX = 1L)
  bytes <- rws_serialize(x, mode)
  Sys.unsetenv("RWS_DOUBLE_PREFIX")
  stopifnot(identical(bytes, rws_serialize(x, mode)))
}

# Invalid parameters and an impossible packed size must be rejected.
bytes <- check(x, 25L)
b <- written_blocks(bytes)
at <- b$payload[b$method == 0x62]
stopifnot(length(at) == 1L)
reject <- function(index, value, message) {
  bad <- replace(bytes, index, as.raw(value))
  error <- tryCatch(rws_unserialize(bad), error = conditionMessage)
  stopifnot(is.character(error), grepl(message, error, fixed = TRUE))
}
reject(at, 33L, "invalid prefix widths")
reject(at + 1L, 0L, "invalid prefix widths")
reject(at, 13L, "short prefix block")
