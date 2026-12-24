# Writes the QR matrices of three fits of 60,000 rows in compact mode, with
# and without the replay, as the BLAS that this R uses computed them: see
# "Other BLAS" in tools/qr-replay.md. Then writes each fit's elements, with
# and without the replay of its effects and residuals: see "Other BLAS" in
# tools/fit-replay.md. The rws that is measured is the installed one, so
# install the working tree first.
#
#   Rscript tools/qr-blas.R [results.csv]
#
# Writes a row for each fit as CSV, to the named file or to the console,
# and stops if a matrix or a fit does not come back to the bit.

library(rws)

args <- commandArgs(trailingOnly = TRUE)
csv <- if (length(args)) args[[1]] else ""

blas <- extSoftVersion()[["BLAS"]]
if (!nzchar(blas))
  blas <- "Rblas"

set.seed(478)
n <- 60000L
d <- data.frame(
  group = factor(sample(letters[1:5], n, TRUE)),
  count = sample.int(40L, n, TRUE),
  price = round(runif(n, 1, 90), 2),
  weight = sample(c(0.5, 1, 2, 3.25), n, TRUE)
)
d$y <- 2 + d$count / 7 + d$price * 0.3 + rnorm(n)
d$late <- as.integer(d$y + rnorm(n) > 20)

fits <- list(
  lm = lm(y ~ group + count + price, d),
  weighted = lm(y ~ group + count + price, d, weights = weight),
  glm = glm(late ~ group + count + price, binomial, d)
)

# A count as the stream writes it: seven bits a byte, low bits first.
varint <- function(value) {
  bytes <- integer()
  while (value >= 128) {
    bytes <- c(bytes, value %% 128 + 128)
    value <- value %/% 128
  }
  as.raw(c(bytes, value))
}

# Whether the stream sets feature bit 42, which only a replay sets: see
# has_feature() in tests/suite/helper.R.
sets_replay_bit <- function(bytes) {
  i <- 42L %/% 8L
  i < as.integer(bytes[11]) && bitwAnd(as.integer(bytes[12L + i]), 2L^(42L %% 8L)) != 0L
}

# The flags and the byte of each column, from the layout's header, which
# compact mode writes in a block that it stores as it is (the marker, the
# shape, the flags, a byte a column: see "Stream layout" in
# tools/qr-replay.md). NULL if the matrix was not replayed.
replay_header <- function(bytes, rows, columns) {
  prefix <- c(as.raw(c(245, rep(255, 8), 1)), varint(rows), varint(columns))
  at <- grepRaw(prefix, bytes, fixed = TRUE, all = TRUE)
  if (length(at) != as.integer(sets_replay_bit(bytes)))
    stop("found ", length(at), " replay headers where feature bit 42 says otherwise")
  if (!length(at))
    return(NULL)

  i <- at + length(prefix)
  flags <- as.integer(bytes[i])
  kinds <- as.integer(bytes[i + seq_len(columns)])
  if (flags > 3L || any(kinds > 1L))
    stop("the bytes after a replay's marker are not its flags and columns")
  list(flags = flags, kinds = kinds)
}

rows <- list()
for (name in names(fits)) {
  qr <- fits[[name]]$qr$qr

  Sys.setenv(RWS_QR = 0)
  without <- rws_serialize(qr, "compact")
  Sys.unsetenv("RWS_QR")
  with <- rws_serialize(qr, "compact")

  written <- list("without the replay" = without, "with the replay" = with)
  for (how in names(written)) {
    if (!identical(rws_unserialize(written[[how]]), qr, num.eq = FALSE, single.NA = FALSE))
      stop("the QR matrix of the ", name, " fit, written ", how, ", does not come back to the bit")
  }

  header <- replay_header(with, nrow(qr), ncol(qr))
  rows[[name]] <- data.frame(
    blas = blas,
    fit = name,
    rows = nrow(qr),
    columns = ncol(qr),
    without = length(without),
    with = length(with),
    fused = if (is.null(header)) NA else bitwAnd(header$flags, 1L) != 0L,
    scaled = if (is.null(header)) NA else bitwAnd(header$flags, 2L) != 0L,
    # the columns written as they are, counted from 1
    raw = if (is.null(header)) NA else paste(which(header$kinds == 0L), collapse = " ")
  )

  # The fit as a list of its elements, without those that hold the
  # environment of the formula, which is this script's, or the data.
  fit <- unclass(fits[[name]])
  fit <- fit[!names(fit) %in% c("terms", "call", "formula", "model", "family", "data")]
  fit$y <- fits[[name]]$model[[1L]]

  Sys.setenv(RWS_FIT = 0)
  without <- rws_serialize(fit, "compact")
  Sys.unsetenv("RWS_FIT")
  with <- rws_serialize(fit, "compact")
  for (bytes in list(without, with)) {
    if (!identical(rws_unserialize(bytes), fit, num.eq = FALSE, single.NA = FALSE))
      stop("the ", name, " fit does not come back to the bit")
  }

  # how many of its vectors of effects and of residuals are replays, and
  # how many elements of the two are corrected
  replayed <- .Call(rws:::r_rws_compact_trials, fit)[c("fit_effects", "fit_residuals", "fit_corrections")]
  rows[[name]] <- cbind(
    rows[[name]],
    fit_without = length(without),
    fit_with = length(with),
    effects = replayed[[1L]] == 1,
    residuals = replayed[[2L]] == 1,
    corrections = replayed[[3L]]
  )
}

write.csv(do.call(rbind, rows), csv, row.names = FALSE)
