# Writes the QR matrices of three fits of 60,000 rows in compact mode, with
# and without the replay, as the BLAS that this R uses computed them: see
# "Other BLAS" in tools/qr-replay.md. The rws that is measured is the
# installed one, so install the working tree first.
#
#   Rscript tools/qr-blas.R [results.csv]
#
# Writes a row for each fit as CSV, to the named file or to the console,
# and stops if a matrix does not come back to the bit.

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

# The flags and the byte of each column, from the layout's header, which
# compact mode writes in a block that it stores as it is. NULL if the
# matrix was not replayed, or the header is not found as it was written.
replay_header <- function(bytes, columns) {
  marker <- as.raw(c(244, rep(255, 8), 1))
  at <- grepRaw(marker, bytes, fixed = TRUE, all = TRUE)
  if (length(at) != 1L)
    return(NULL)

  # past the marker and the two varints of the shape
  i <- at + length(marker)
  for (varint in 1:2) {
    while (as.integer(bytes[i]) >= 128L)
      i <- i + 1L
    i <- i + 1L
  }

  list(
    flags = as.integer(bytes[i]),
    kinds = as.integer(bytes[i + seq_len(columns)])
  )
}

rows <- list()
for (name in names(fits)) {
  qr <- fits[[name]]$qr$qr

  Sys.setenv(RWS_QR = 0)
  without <- rws_serialize(qr, "compact")
  Sys.unsetenv("RWS_QR")
  with <- rws_serialize(qr, "compact")

  if (!identical(rws_unserialize(with), qr, num.eq = FALSE, single.NA = FALSE))
    stop("the QR matrix of the ", name, " fit does not come back to the bit")

  header <- replay_header(with, ncol(qr))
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
}

write.csv(do.call(rbind, rows), csv, row.names = FALSE)
