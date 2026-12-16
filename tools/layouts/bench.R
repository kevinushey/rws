library(rws)
library(bench)

# Compact mode with and without the dictionary in one patched build.
stopifnot(!any(startsWith(names(Sys.getenv()), "RWS_")))
cases <- c("homogeneous", "alternating", "mixed", "decimal", "flights", "weather",
           "nested", "models", "unique", "table")

omit_na <- function(df, columns) {
  df <- as.data.frame(df)[columns]
  lapply(seq_len(nrow(df)), function(i) {
    row <- lapply(df, function(column) column[[i]])
    row[!vapply(row, is.na, TRUE)]
  })
}

make_input <- function(name) {
  set.seed(9)
  n <- 50000L
  if (name %in% c("homogeneous", "alternating", "mixed")) {
    rows <- lapply(seq_len(n), function(i) {
      structure(list(estimate = rnorm(1), stderr = runif(1), pvalue = runif(1)),
                class = "result", unit = "ms")
    })
    if (name == "homogeneous") return(rows)
    shape <- if (name == "alternating") rep(1:2, n / 2) else sample.int(16, n, TRUE)
    return(Map(function(row, i) {
      class(row) <- paste0("result", i)
      attr(row, "unit") <- paste0("unit", i)
      row
    }, rows, shape))
  }
  if (name == "decimal") {
    set.seed(206)
    return(lapply(seq_len(n), function(i) list(
      id = i,
      name = paste0("record-", i),
      x = round(runif(8), 2),
      tags = sample(letters, 3),
      n = sample.int(100L, 5)
    )))
  }
  if (name == "flights") {
    return(omit_na(
      nycflights13::flights[1:20000, ],
      c("month", "day", "carrier", "flight", "air_time", "dep_delay", "arr_delay", "tailnum", "dest")
    ))
  }
  if (name == "weather") {
    return(omit_na(
      nycflights13::weather,
      c("origin", "month", "day", "hour", "temp", "dewp", "wind_gust", "wind_dir",
        "wind_speed", "pressure", "precip", "visib")
    ))
  }
  if (name == "nested") {
    json <- jsonlite::toJSON(lapply(1:10000, function(i) {
      list(id = i, point = list(x = runif(1), y = runif(1)),
           info = if (i %% 3) list(value = runif(1), tag = sample(letters, 1)) else NULL)
    }), auto_unbox = TRUE)
    return(jsonlite::fromJSON(json, simplifyVector = FALSE))
  }
  if (name == "models") {
    form <- as.formula("mpg ~ wt + hp", env = globalenv())
    return(lapply(1:500, function(i) lm(form, mtcars[sample.int(32, 20), ])))
  }
  if (name == "unique") {
    return(lapply(1:20000, function(i) setNames(list(i, runif(1)), c("id", paste0("x", i)))))
  }
  stopifnot(name == "table")
  nycflights13::flights
}

run_case <- function(name, rounds) {
  x <- make_input(name)
  once <- function(enabled, round) {
    Sys.setenv(RWS_LAYOUTS = as.integer(enabled))
    before <- gc(reset = TRUE)
    start <- hires_time()
    bytes <- rws_serialize(x, "compact")
    written <- hires_time()
    heap <- gc()
    held <- gc(reset = TRUE)
    reading <- hires_time()
    y <- rws_unserialize(bytes)
    end <- hires_time()
    loaded <- gc()
    stopifnot(identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE))
    data.frame(
      name, round, enabled, bytes = length(bytes),
      save_ms = as.numeric(written - start) * 1000,
      load_ms = as.numeric(end - reading) * 1000,
      save_MiB = sum(heap[, ncol(heap)] - before[, 2]),
      load_MiB = sum(loaded[, ncol(loaded)] - held[, 2])
    )
  }
  once(FALSE, 0L)
  once(TRUE, 0L)
  set.seed(279)
  results <- lapply(seq_len(rounds), function(i) {
    do.call(rbind, lapply(sample(c(FALSE, TRUE)), once, round = i))
  })
  do.call(rbind, results)
}

args <- commandArgs(TRUE)
rounds <- if (length(args)) as.integer(args[1]) else 9L
for (name in cases) {
  message(name)
  result <- run_case(name, rounds)
  write.table(result, stdout(), sep = ",", col.names = name == cases[1], row.names = FALSE)
}
