test_that("block diagnostics retain their names and order", {
  compression_test({
    set.seed(259)
    x <- sample(rnorm(64), 32768L, TRUE)
    Sys.setenv(RWS_PALETTE = 1)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    methods <- c("stored", "plain", "shuffled", "packed", "repacked", "palette",
                 "float32", "delta", "patches", "predict", "column", "record")
    expect_identical(names(stats)[7:30], c(paste0(methods, "_bytes"), paste0(methods, "_blocks")))
    blocks <- written_blocks(rws_serialize(x))
    palettes <- blocks$method == 0x80
    expect_identical(sum(palettes), 1L)
    expect_identical(stats[["palette_blocks"]], 1)
    expect_identical(stats[["palette_bytes"]], sum(blocks$written[palettes]))
  })
})
