# Called by bench.py with a fresh directory for each series of ten files.
library(rws)
args <- commandArgs(TRUE)
kind <- args[1L]
stopifnot(dir.create(args[2L]))
setwd(args[2L])

set.seed(10)
x <- rnorm(if (kind == "large") 1e6 else 1e5)
if (kind == "flights") {
  fields <- c("month", "day", "carrier", "flight", "air_time", "dep_delay",
              "arr_delay", "tailnum", "dest")
  x <- as.data.frame(nycflights13::flights)[seq_len(25000L), fields]
  form <- as.formula("arr_delay ~ dep_delay + air_time", env = globalenv())
}

workspace <- function(i) {
  e <- new.env(parent = globalenv())
  e$data <- switch(kind,
    edit = replace(x, 50000L, as.double(i)),
    rewrite = rnorm(length(x)),
    x
  )
  e$iteration <- i
  if (kind == "bindings" && i %% 2L)
    e$extra <- seq_len(1000L)^2
  if (kind == "flights") {
    rows <- sample.int(nrow(x), 1000L)
    e$model <- lm(form, x[rows, ])
  }
  if (kind == "sharing") {
    e$alias <- e$data
    e$copy <- e$data + 0
    e$self <- e
    lockBinding("alias", e)
  }
  e
}

elapsed <- function(expr) {
  start <- Sys.time()
  force(expr)
  as.numeric(difftime(Sys.time(), start, units = "secs")) * 1000
}

# Warm up both directions. Keep data construction and checks outside the timers.
rws_save("warm", workspace(0L), "compact")
invisible(rws_load("warm", new.env()))
save <- load <- numeric(10L)
files <- paste0(seq_len(10L), ".rws")
versions <- lapply(seq_along(files), workspace)
for (i in seq_along(files))
  save[i] <- elapsed(rws_save(files[i], versions[[i]], "compact"))

for (i in sample(seq_along(files))) {
  out <- new.env()
  load[i] <- elapsed(rws_load(files[i], out))
  source <- versions[[i]]
  stopifnot(identical(ls(out, all.names = TRUE), ls(source, all.names = TRUE)))
  for (name in setdiff(ls(source), "self"))
    stopifnot(identical(out[[name]], source[[name]], num.eq = FALSE, single.NA = FALSE))
  if (kind == "sharing") {
    stopifnot(
      identical(out$self, out),
      bindingIsLocked("alias", out),
      lobstr::obj_addr(out$data) == lobstr::obj_addr(out$alias),
      lobstr::obj_addr(out$data) != lobstr::obj_addr(out$copy)
    )
  }
}
write.csv(data.frame(save, load), "timings.csv", row.names = FALSE)
