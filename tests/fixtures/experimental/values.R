# What the fixtures of experimental mode are checked by. For the table
# coder see tools/write-tablecodec-fixture.R and
# tests/suite/test-tablecodec.R, for the byte model
# tools/write-bytecoder-fixture.R and tests/suite/test-bytecoder.R.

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

# What the fixture of the byte model holds, made of whole numbers small
# enough for doubles to hold, so that it is the same wherever it is made:
# bytes that no coder makes smaller, which the model only takes in, and
# text for it to code. The vectors of zeros end the blocks that those
# are in.
model_fixture <- function() {
  keys <- (seq_len(1800L)^2 * 7919) %% 104729
  noise <- as.raw(keys[1:600] %% 256)
  parts <- matrix(keys[601:1800], 300L)
  text <- paste0(
    state.name[parts[, 1L] %% 50 + 1],
    " in ",
    month.name[parts[, 2L] %% 12 + 1],
    ", ",
    letters[parts[, 3L] %% 26 + 1],
    LETTERS[parts[, 4L] %% 26 + 1]
  )
  list(noise = noise, gap = integer(6000L), text = text, after = integer(7000L), names = state.name)
}
