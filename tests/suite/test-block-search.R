test_that("a palette replaces packing only when the complete block is smaller", {
  compression_test({
    set.seed(258)
    x <- sample(rep(0:255 + 256L * (0:255 %% 16L), 8))

    # Packing uses 12 bits per value. The palette uses 256 four-byte
    # entries, one byte per index and a two-byte count. Its header adds
    # five bytes. A three-byte base makes the two blocks tie at 3079.
    check <- function(base, packed, winner) {
      values <- x + base
      Sys.setenv(RWS_PALETTE = 0, RWS_DELTA = 0, RWS_PATCHES = 0)
      ordinary <- rws_serialize(values)
      expect_identical(written_blocks(ordinary)$written[2], packed)

      Sys.setenv(RWS_PALETTE = 1, RWS_DELTA = 1, RWS_PATCHES = 1)
      bytes <- rws_serialize(values)
      expect_identical(written_blocks(bytes)$filter[2], winner)
      expect_identical(written_blocks(bytes)$written[2], min(packed, 3079))
      expect_identical(written_bytes(values, TRUE), bytes)
      expect_identical(rws_unserialize(bytes), values)
      stats <- .Call(rws:::r_rws_diagnostics, values)
      expect_identical(stats[["palette_blocks"]], as.numeric(winner == "palette"))
      if (winner == "pack")
        expect_identical(bytes, ordinary)
    }

    check(0L, 3077, "pack")
    check(8192L, 3079, "pack")
    check(1048576L, 3080, "palette")
  })
})
