# What the fixture of the table coder is checked by: see
# tools/write-tablecodec-fixture.R and tests/suite/test-tablecodec.R.

# A number for the values of a column that comes out the same wherever it
# is computed: whole numbers small enough for doubles to hold. A value
# counts with its place, and a missing one as none of the numbers.
checksum_modulus <- 2147483647
checksum_base <- 65599

column_checksum <- function(x) {
  codes <- if (is.character(x))
    vapply(x, string_code, 0, USE.NAMES = FALSE)
  else
    as.numeric(unclass(x))
  missing <- is.na(codes)
  codes[missing] <- 0
  codes <- codes %% checksum_modulus

  sum <- 0
  for (i in seq_along(codes)) {
    sum <- (sum * checksum_base + missing[[i]]) %% checksum_modulus
    sum <- (sum * checksum_base + codes[[i]]) %% checksum_modulus
  }
  sum
}

string_code <- function(s) {
  if (is.na(s))
    return(NA_real_)

  sum <- 1
  for (point in utf8ToInt(s))
    sum <- (sum * checksum_base + point) %% checksum_modulus
  sum
}
