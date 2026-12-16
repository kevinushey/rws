results <- read.csv(commandArgs(TRUE)[1])
summarize <- function(name) {
  a <- results[results$name == name & !results$enabled, ]
  b <- results[results$name == name & results$enabled, ]
  stopifnot(identical(a$round, b$round))
  saved <- median(a$bytes - b$bytes)
  extra <- median((b$save_ms + b$load_ms) - (a$save_ms + a$load_ms))
  data.frame(
    name,
    bytes_off = median(a$bytes), bytes_on = median(b$bytes),
    pct_saved = 100 * saved / median(a$bytes),
    save_off = median(a$save_ms), save_on = median(b$save_ms),
    load_off = median(a$load_ms), load_on = median(b$load_ms),
    extra_ms = extra, ms_per_MiB = if (saved > 0) extra * 2^20 / saved else NA_real_,
    save_MiB_off = median(a$save_MiB), save_MiB_on = median(b$save_MiB),
    load_MiB_off = median(a$load_MiB), load_MiB_on = median(b$load_MiB)
  )
}
write.csv(do.call(rbind, lapply(unique(results$name), summarize)), row.names = FALSE)
