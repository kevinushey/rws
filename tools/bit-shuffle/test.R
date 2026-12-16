# Requires the experimental build. Run from the repository root.
library(rws)
source("tests/suite/helper.R")
Sys.unsetenv(compression_switches)

# Check the uncompressed planes independently of the C reader.
reference <- function(x) {
  bytes <- matrix(writeBin(x, raw()), ncol = length(x))
  parts <- lapply(seq_len(nrow(bytes)), function(i) {
    row <- bytes[i, ]
    whole <- seq_len(length(row) %/% 8L * 8L)
    bits <- matrix(rawToBits(row[whole]), nrow = 8L)
    c(packBits(as.vector(t(bits))), row[-whole])
  })
  do.call(c, parts)
}

check <- function(x, force = TRUE) {
  Sys.unsetenv("RWS_BIT_SHUFFLE")
  base <- rws_serialize(x, "compact")
  stopifnot(!has_feature(base, 34L))
  for (mode in c("raw", "byte", "bit", "planes", "full", "sample", "one")) {
    Sys.setenv(RWS_BIT_SHUFFLE = mode)
    stream <- rws_serialize(x, "compact")
    Sys.unsetenv("RWS_BIT_SHUFFLE")
    restored <- rws_unserialize(stream)
    stopifnot(identical(writeBin(restored, raw()), writeBin(x, raw())))
    blocks <- written_blocks(stream)
    bit <- blocks$method %% 16L == 10L
    stopifnot(has_feature(stream, 34L) == any(bit))
    if (mode %in% c("bit", "planes") && force)
      stopifnot(any(bit), all(blocks$filter[bit] == "shuffle"))
    if (mode == "bit" && force && sum(bit) == 1L && blocks$size[bit] == length(writeBin(x, raw()))) {
      end <- length(file_header(stream)) + cumsum(blocks$written)[bit]
      plane <- memDecompress(stream[blocks$payload[bit]:end], "zstd")
      stopifnot(identical(plane, reference(x)))
    }
    if (mode %in% c("full", "sample", "one"))
      stopifnot(length(stream) <= length(base))
  }
}

set.seed(274)
nan <- writeBin(NaN, raw())
nan[1] <- as.raw(123)
special <- c(NA_real_, NaN, readBin(nan, "double", 1), -0, 0, Inf, -Inf)
stopifnot(!identical(writeBin(special[2], raw()), writeBin(special[3], raw())))
for (tail in 0:7) {
  x <- runif(32760 + tail, 1, 1.0001)
  x[length(x) - 0:6] <- special
  check(x)
  y <- sample.int(2^11, 65528 + tail, TRUE)
  y[length(y)] <- NA_integer_
  check(y)
  check(c(x, x, special))
  check(c(y, y, NA_integer_))
  check(x[seq_len(8 + tail)], FALSE)
  check(y[seq_len(8 + tail)], FALSE)
}

# Interleaved bit fields leave uniform noise in otherwise quiet bytes.
fields <- sample.int(512L, 65536L, TRUE) - 1L
fields <- fields * 65536L + sample.int(512L, 65536L, TRUE)
for (mode in c("full", "sample", "one")) {
  Sys.setenv(RWS_BIT_SHUFFLE = mode)
  stream <- rws_serialize(fields, "compact")
  stopifnot(has_feature(stream, 34L), identical(rws_unserialize(stream), fields))
  Sys.unsetenv("RWS_BIT_SHUFFLE")
  stopifnot(length(stream) < length(rws_serialize(fields, "compact")))
}
for (mode in c("fast", "balanced")) {
  Sys.setenv(RWS_BIT_SHUFFLE = "bit")
  stream <- rws_serialize(fields, mode)
  Sys.unsetenv("RWS_BIT_SHUFFLE")
  stopifnot(identical(stream, rws_serialize(fields, mode)))
}
