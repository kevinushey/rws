# What the fixture of the table coder is checked by: see
# tools/write-tablecodec-fixture.R and tests/suite/test-tablecodec.R.

# A number for the values of a column that comes out the same wherever it
# is computed: sums of whole numbers small enough for doubles to hold.
column_checksum <- function(x) {
  codes <- if (is.character(x))
    vapply(x, string_code, 0, USE.NAMES = FALSE)
  else
    as.numeric(unclass(x))
  codes[is.na(codes)] <- -7

  sum(((codes %% 65521) * (seq_along(codes) %% 251 + 1)) %% 65521)
}

string_code <- function(s) {
  if (is.na(s))
    return(-1)

  points <- utf8ToInt(s)
  sum(points * seq_along(points))
}
