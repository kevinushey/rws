# Codes that end alike can be consecutive even when they share few
# leading characters. Try a rotation, store sorted base-37 differences
# and apply the same permutation to the two category lookup vectors.
panel_alphabet <- c("", as.character(0:9), LETTERS)

pack_labels <- function(x, lookup) {
  width <- max(nchar(x))
  if (length(x) < 256L || width > 9L || any(!grepl("^[A-Z0-9]+$", x)))
    return(list(x, lookup))
  cost <- function(d) length(memCompress(serialize(d, NULL), "xz"))
  best <- list(x, lookup)
  bytes <- cost(best)
  for (suffix in 0:min(nchar(x))) {
    at <- nchar(x) - suffix
    y <- paste0(substring(x, at + 1L), substring(x, 1L, at))
    number <- numeric(length(x))
    for (i in seq_len(width))
      number <- number * 37 + match(substr(y, i, i), panel_alphabet) - 1
    idx <- order(number, method = "radix")
    gaps <- diff(c(0, number[idx]))
    if (max(gaps) > .Machine$integer.max) next
    candidate <- list(list(width, suffix, as.integer(gaps)), lookup[idx, , drop = FALSE])
    size <- cost(candidate)
    if (size < bytes) {
      best <- candidate
      bytes <- size
    }
  }
  best
}

unpack_labels <- function(d, lookup) {
  if (is.character(d)) return(list(d, lookup))
  number <- cumsum(as.double(d[[3]]))
  text <- rep("", length(number))
  for (j in seq_len(d[[1]])) {
    text <- paste0(panel_alphabet[1 + number %% 37], text)
    number <- floor(number / 37)
  }
  x <- paste0(substring(text, d[[2]] + 1L), substr(text, 1L, d[[2]]))
  idx <- order(x, method = "radix")
  list(x[idx], lookup[idx, , drop = FALSE])
}

panel_labels <- function(record, encode) {
  s <- record$spec
  p <- length(s$keep)
  at <- 7L + length(s$group) + 5L * p + p^2
  for (k in which(s$categorical & seq_len(p) > s$keys + s$stable)) {
    n <- record$header[7L + length(s$group) + k]
    index <- at + 1L + seq_len(n)
    positions <- c(index, index + n + 1L)
    lookup <- matrix(record$header[positions], ncol = 2L)
    f <- if (encode) pack_labels else unpack_labels
    pair <- f(s$dictionaries[[k]], lookup)
    record$spec$dictionaries[[k]] <- pair[[1]]
    record$header[positions] <- pair[[2]]
    at <- at + 2L * (n + 1L)
  }
  record
}
