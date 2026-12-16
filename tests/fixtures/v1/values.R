# Inputs to tools/write-format-fixtures.R and expected values for the reader.
# Use small, deterministic integer calculations so that checking every
# element needs neither a reference file nor a particular R random seed.
v1_keys <- function(n = 1024L) {
  as.integer((seq_len(n)^2 * 7919) %% 104729)
}

# Use the NaN bits in the snapshot, including the sign, on every platform.
v1_nan <- readBin(as.raw(c(0, 0, 0, 0, 0, 0, 248, 127)), "double", 1L, endian = "little")

# The byte compiler can pool the literals 0 and -0 into one constant.
v1_negative_zero <- readBin(as.raw(c(0, 0, 0, 0, 0, 0, 0, 128)), "double", 1L, endian = "little")

v1_filters <- function() {
  a <- v1_keys()
  k <- a %% 23L + 1L
  steps <- a %% 8L
  delta <- cumsum(steps - 3L)
  list(
    replace(a %% 511L, c(1, 777, 1024), c(NA_integer_, -2000000000L, 2000000000L)),
    replace(as.double(a), 1 + 180 * (0:5), c(NA_real_, v1_nan, v1_negative_zero, Inf, -Inf, pi)),
    c(NA_integer_, a[1:22] * 1000L)[k],
    c(0, v1_negative_zero, v1_nan, Inf, -Inf, NA_real_, pi, (1:16) * pi)[k],
    delta,
    as.double(delta),
    1 + cumsum(steps + 1L) * 2^-40
  )
}

v1_columns <- function() {
  a <- v1_keys()
  b <- as.integer((seq_along(a)^2 * 107) %% 65521)
  k <- a %% 23L
  time <- 3600L * k + 1000000L
  list(a, b, as.double(a - b), a %/% 100L, k, time, as.double(time))
}

v1_row_maps <- function() {
  id <- v1_keys(1025L)
  d <- data.frame(id = id, value = (id %% 193L) * 2^-10)
  filtered <- d[2:1025, ]
  reversed <- d[1024:1, ]
  row.names(filtered) <- row.names(reversed) <- NULL
  list(d, filtered, reversed, filtered$id, reversed$value)
}

v1_decimals <- function() {
  a <- v1_keys()
  exponent <- a %% 31L - 15L
  scale <- 10^abs(exponent)
  list((a %% 23L) / 7, ifelse(exponent < 0L, 1 / scale, scale))
}

v1_ordered <- function() {
  a <- v1_keys()
  list(
    1 + cumsum(a %% 8L + 1L) * 2^-40,
    1 + cumsum(2^24 + cumsum(a %% 23L)) * 2^-48
  )
}

v1_vector_chunks <- function() {
  x <- rep_len(as.raw(0:255), 262145L)
  # One literal chunk followed by matches from the start and the end.
  y <- x[-131073L]
  y[1:4096] <- as.raw(0)
  attr(y, "note") <- "shifted"
  list(x, y, y, x)
}

v1_records <- function() {
  a <- v1_keys()
  k <- a %% 23L
  lapply(seq_len(512L), function(i) {
    list(id = i, y = a[i + 0:6], x = k[i + 0:4])
  })
}

v1_payload_window <- function() {
  # Slot 16 is the first new slot. Its payload exceeds the old 1 MiB limit.
  prefix <- lapply(1:16, function(i) rep(as.raw(i), 16384L))
  x <- rep(as.raw(0:255), length.out = 1048577L)
  list(prefix, x, x[], x)
}

v1_payloads <- function() {
  # Wrap the 16-slot payload history. The shorter vector takes no slot.
  prefix <- lapply(1:17, function(i) rep.int(i, 4096L))
  a <- v1_keys()
  rows <- matrix(a[1:160] * pi, ncol = 5L)
  m <- rows[a %% 23L + 1L, ]
  list(prefix, rep.int(-1L, 4095L), m, m, m + 0, prefix[[17L]] + 0L)
}

v1_text <- function() {
  labels <- c(letters, NA_character_)[1L + v1_keys(4096L) %% 27L]
  block <- paste(letters[1L + v1_keys() %% 23L], collapse = "")
  list(
    labels,
    c(sprintf("id%04d", 1:4096), rep(labels, 16L)),
    strrep(block, 512L)
  )
}

v1_strings <- function() {
  ids <- sprintf("item-%04d", 1:1024)
  list(ids, rev(ids))
}

v1_wide <- function() {
  n <- 16384L
  rbind(seq_len(n), rep_len(0:1, n), rep(0L, n), rep(NA_integer_, n))
}

v1_doubles <- function() {
  values <- (1:2050) * pi
  c(values, values[1L + v1_keys(4096L) %% 2050L])
}

v1_masks <- function() {
  missing <- v1_keys(4096L) %% 3L == 0L
  first <- replace(integer(4096L), missing, NA_integer_)
  values <- rep(NA_real_, 4096L)
  values[!missing] <- rep_len(c(0, v1_negative_zero, v1_nan, 1), sum(!missing))
  list(first, values, values, values[])
}
