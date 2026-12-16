library(rws)
source("tests/suite/helper.R")

# Exercise multiple shapes, object flags, aliases and literal exceptions in
# the same block. Repeated shapes must actually change the encoded stream.
set.seed(279)
shape <- sample.int(16, 3000, replace = TRUE)
rows <- lapply(shape, function(i) {
  x <- list(value = runif(1), count = sample.int(100L, 1), code = sample(letters, 1))
  attr(x, "unit") <- paste0("unit", i)
  class(x) <- paste0("result", i)
  if (i %% 2 == 0) attributes(x) <- rev(attributes(x))
  x
})
# Stay past the first 16 payloads, which the record layout leaves in place.
rows[[508]] <- rows[[503]]
rows[[510]]$value <- -0
rows[[511]]$value <- NA_real_
rows[[512]]$value <- -NaN
rows[[522]] <- list(id = 2L, x = NULL)
rows[[523]] <- list(long = rep("a", 256), num = 12)
rows[[550]] <- asS4(rows[[551]])
rows[[560]] <- unserialize(serialize(rows[[561]], NULL))
input <- list(rows, rows[[513]], rows[[520]]$value, names(rows[[517]]), rows[[503]])

encode <- function(x, enabled, mode = "compact") {
  Sys.setenv(RWS_LAYOUTS = as.integer(enabled))
  rws_serialize(x, mode)
}

base <- encode(input, FALSE)
trial <- encode(input, TRUE)
stopifnot(length(trial) < length(base))
blocks <- written_blocks(trial)
stopifnot(nrow(blocks) == 1L, blocks$method == 6L, as.integer(trial[blocks$payload]) >= 128L)
Sys.unsetenv("RWS_LAYOUTS")
out <- rws_unserialize(trial)
stopifnot(identical(out, input, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
r <- out[[1]]
addr <- lobstr::obj_addr
stopifnot(
  is.object(r[[510]]), isS4(r[[550]]),
  addr(out[[2]]) == addr(r[[513]]),
  addr(out[[3]]) == addr(r[[520]]$value),
  addr(out[[4]]) == addr(names(r[[517]])),
  addr(out[[5]]) == addr(r[[503]]), addr(r[[503]]) == addr(r[[508]]),
  identical(r[[560]], r[[561]]), addr(r[[560]]) != addr(r[[561]]),
  addr(r[[560]]$value) != addr(r[[561]]$value)
)

# A large payload flushes the block. Use fresh allocations after the boundary.
boundary <- list(first = input, large = runif(32768), last = unserialize(serialize(rows, NULL)))
bytes <- encode(boundary, TRUE)
blocks <- written_blocks(bytes)
stopifnot(
  nrow(blocks) == 3L, blocks$size[2] == 2^18,
  all(blocks$method[c(1, 3)] == 6L),
  all(as.integer(bytes[blocks$payload[c(1, 3)]]) >= 128L)
)
stopifnot(identical(boundary, rws_unserialize(bytes), num.eq = FALSE, single.NA = FALSE))
for (mode in c("fast", "balanced")) {
  stopifnot(identical(encode(input, FALSE, mode), encode(input, TRUE, mode)))
}
stopifnot(identical(encode(iris, FALSE), encode(iris, TRUE)))

# The issue's regular metadata already compresses well in record blocks.
set.seed(9)
regular <- lapply(seq_len(50000), function(i) {
  structure(list(estimate = rnorm(1), stderr = runif(1), pvalue = runif(1)),
            class = "result", unit = "ms")
})
ordinary <- encode(regular, FALSE)
stopifnot(any(written_blocks(ordinary)$method == 6L))
stopifnot(identical(ordinary, encode(regular, TRUE)))
