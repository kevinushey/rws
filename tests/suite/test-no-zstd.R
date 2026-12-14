test_that("without Zstandard all writers default to uncompressed output", {
  skip_if(rws_has_zstd())
  file <- tempfile()
  on.exit(unlink(file))
  x <- list(1:20, raw(2^18))
  env <- list2env(list(x = x))
  bytes <- rws_serialize(x)
  expect_identical(bytes, rws_serialize(x, FALSE))
  expect_identical(bytes, rws_serialize(x, "none"))
  expect_identical(rws_unserialize(bytes), x)
  rws_write(x, file)
  expect_identical(readBin(file, "raw", file.size(file)), bytes)
  expect_identical(rws_read(file), x)
  rws_save(file, env)
  workspace <- readBin(file, "raw", file.size(file))
  expect_identical(bitwAnd(as.integer(workspace[14]), 1L), 0L)
  out <- new.env()
  rws_load(file, out)
  expect_identical(out$x, x)

  for (mode in list(TRUE, "fast", "balanced", "compact")) {
    expect_error(rws_serialize(x, mode), "without Zstandard support")
    expect_error(rws_write(x, file, mode), "without Zstandard support")
    expect_error(rws_save(file, env, mode), "without Zstandard support")
    expect_identical(readBin(file, "raw", file.size(file)), workspace)
  }
})

test_that("without Zstandard the header alone identifies unsupported input", {
  skip_if(rws_has_zstd())
  file <- tempfile()
  on.exit(unlink(file))
  block_header <- function(bytes) {
    header <- file_header(bytes)
    header[14] <- header[14] | as.raw(1)
    header
  }
  bytes <- block_header(rws_serialize(42))
  expect_error(rws_unserialize(bytes), "compressed input without Zstandard support")
  writeBin(bytes, file)
  expect_error(rws_read(file), "compressed input without Zstandard support")

  env <- list2env(list(x = 1))
  rws_save(file, env)
  writeBin(block_header(readBin(file, "raw", file.size(file))), file)
  expect_error(rws_load(file, env), "compressed input without Zstandard support")
  expect_identical(env$x, 1)
})
