test_that("block diagnostics retain their names, order and grouping", {
  compression_test({
    set.seed(259)
    x <- list(sample(rnorm(64), 32768L, TRUE), sample(rnorm(5000), 32768L, TRUE))
    Sys.setenv(RWS_PALETTE = 1, RWS_DOUBLE_DICTIONARY = 1)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    methods <- c("stored", "plain", "shuffled", "packed", "repacked", "palette",
                 "float32", "delta", "patches", "predict", "column", "record")
    expect_identical(names(stats)[7:30], c(paste0(methods, "_bytes"), paste0(methods, "_blocks")))
    blocks <- written_blocks(rws_serialize(x))
    dictionaries <- blocks$method %in% c(0x80, 0x52)
    expect_identical(blocks$method[dictionaries], c(0x80L, 0x52L))
    expect_identical(stats[["palette_blocks"]], 2)
    expect_identical(stats[["palette_bytes"]], sum(blocks$written[dictionaries]))
  })
})
