library(rws)

# Exercise multiple shapes, object flags, aliases and literal exceptions in
# the same block. Repeated shapes must actually change the encoded stream.
set.seed(279)
shape <- sample.int(16, 24000, replace = TRUE)
rows <- lapply(shape, function(i) {
  x <- list(value = runif(1), count = sample.int(100L, 1), code = sample(letters, 1))
  attr(x, "unit") <- paste0("unit", i)
  class(x) <- paste0("result", i)
  if (i %% 2 == 0) attributes(x) <- rev(attributes(x))
  x
})
rows[[8]] <- rows[[3]]
rows[[11]] <- list(id = c(-0, 0, NA_real_, -NaN), x = NULL)
rows[[122]] <- list(first = rows[[4]], second = runif(32768), third = rows[[5]])
rows[[123]] <- list(long = rep("a", 256), num = 12)
rows[[150]] <- asS4(rows[[151]])
rows[[160]] <- unserialize(serialize(rows[[161]], NULL))
input <- list(rows, rows[[13]], rows[[20]]$value, names(rows[[17]]), rows[[3]])

encode <- function(x, enabled, mode = "compact") {
  Sys.setenv(RWS_LAYOUTS = as.integer(enabled))
  rws_serialize(x, mode)
}

base <- encode(input, FALSE)
trial <- encode(input, TRUE)
stopifnot(length(trial) < length(base))
Sys.unsetenv("RWS_LAYOUTS")
out <- rws_unserialize(trial)
stopifnot(identical(out, input, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
r <- out[[1]]
addr <- lobstr::obj_addr
stopifnot(
  is.object(r[[10]]), isS4(r[[150]]),
  addr(out[[2]]) == addr(r[[13]]),
  addr(out[[3]]) == addr(r[[20]]$value),
  addr(out[[4]]) == addr(names(r[[17]])),
  addr(out[[5]]) == addr(r[[3]]), addr(r[[3]]) == addr(r[[8]]),
  identical(r[[160]], r[[161]]), addr(r[[160]]) != addr(r[[161]]),
  addr(r[[160]]$value) != addr(r[[161]]$value)
)
for (mode in c("fast", "balanced")) {
  stopifnot(identical(encode(input, FALSE, mode), encode(input, TRUE, mode)))
}
stopifnot(identical(encode(iris, FALSE), encode(iris, TRUE)))
