# Writes the scores of five prcomp() fits in compact mode, with and without
# the matrix product, as the BLAS that this R uses computed them: see
# "Other BLAS" in tools/matrix-products.md. The rws that is measured is
# the installed one, so install the working tree first.
#
#   Rscript tools/product-blas.R [results.csv]
#
# Writes a row for each fit as CSV, to the named file or to the console,
# and stops if a fit does not come back to the bit.

library(rws)

args <- commandArgs(trailingOnly = TRUE)
csv <- if (length(args)) args[[1]] else ""

blas <- extSoftVersion()[["BLAS"]]
if (!nzchar(blas))
  blas <- "Rblas"

# A BLAS chooses its loops by the width of the matrices, so the fits
# differ in theirs.
set.seed(644)
narrow <- matrix(round(rnorm(8000L * 20L, 50, 10), 2), 8000L)
medium <- matrix(round(rnorm(8000L * 100L, 50, 10), 2), 8000L)
wide <- matrix(sample(c(0, 0, 0, round(runif(253L), 3)), 4000L * 784L, TRUE), 4000L)
counts <- matrix(rpois(8000L * 60L, 20), 8000L)

fits <- list(
  "20 columns" = list(narrow, prcomp(narrow)),
  "100 columns, 20 kept" = list(medium, prcomp(medium, rank. = 20)),
  "100 columns, scaled" = list(medium, prcomp(medium, scale. = TRUE, rank. = 20)),
  "784 columns, 50 kept" = list(wide, prcomp(wide, rank. = 50)),
  "60 columns of counts, scaled" = list(counts, prcomp(counts, scale. = TRUE))
)

# Whether the stream sets feature bit 53, which only a product sets: see
# has_feature() in tests/suite/helper.R.
sets_product_bit <- function(bytes) {
  i <- 53L %/% 8L
  i < as.integer(bytes[11]) && bitwAnd(as.integer(bytes[12L + i]), 2L^(53L %% 8L)) != 0L
}

rows <- list()
for (name in names(fits)) {
  fit <- fits[[name]]
  scores <- fit[[2L]]$x

  Sys.setenv(RWS_PRODUCTS = 0)
  without <- rws_serialize(fit, "compact")
  Sys.unsetenv("RWS_PRODUCTS")
  with <- rws_serialize(fit, "compact")

  written <- list("without the product" = without, "with the product" = with)
  for (how in names(written)) {
    if (!identical(rws_unserialize(written[[how]]), fit, num.eq = FALSE, single.NA = FALSE))
      stop("the fit of ", name, ", written ", how, ", does not come back to the bit")
  }

  rows[[name]] <- data.frame(
    blas = blas,
    fit = name,
    rows = nrow(scores),
    columns = ncol(scores),
    without = length(without),
    with = length(with),
    product = sets_product_bit(with)
  )
}

write.csv(do.call(rbind, rows), csv, row.names = FALSE)
