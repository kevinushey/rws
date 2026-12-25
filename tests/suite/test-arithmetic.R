# What a reader computes, it computes as every machine does: rounded to
# nearest, with subnormals kept. Other code in the process can have set
# another mode. tests/embed/embed.c has it change during a read.

source("fixtures/values.R", local = TRUE)

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

# One variable for each kind of numbers that a reader computes, and one that
# it does not. All are bare vectors and matrices, to compare to the bit.
computed_values <- function() {
  x <- (fixture_keys(5000L) %% 4093) / 4
  list(
    derived = data.frame(km = x, miles = x * 0.621371),
    fit = fixture_fit_native(),
    glm = fixture_glm()$inverse,
    keep = 42,
    products = fixture_products(),
    qr = fixture_qr()$plain
  )
}

save_values <- function(values, file) {
  ws <- list2env(values, envir = new.env(parent = emptyenv()))
  rws_save(file, ws, compress = "compact")
}

load_values <- function(file) {
  into <- new.env(parent = emptyenv())
  rws_load(file, into)
  mget(sort(ls(into)), envir = into)
}

test_that("a workspace is read where subnormals are flushed to zero", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  values <- computed_values()
  save_values(values, file)
  bytes <- readBin(file, "raw", file.size(file))
  for (feature in c("derived", "fit", "glm", "products", "qr"))
    expect_true(has_feature(bytes, feature))

  read <- local({
    scope_flushed_subnormals()
    read <- load_values(file)
    # the caller's setting is back
    expect_true(flushes_subnormals())
    read
  })
  expect_false(flushes_subnormals())
  expect_identical(names(read), names(values))
  for (name in names(values))
    expect_true(same_bits(read[[name]], values[[name]]))
})

# Each difference is subnormal, and would come back as zero, with no hash to
# tell, if the reader did not see that they are flushed.
test_that("a derived column of subnormals is read where they are flushed to zero", {
  skip_if_not(packs_decimals())
  scope_envvars(compression_switches)
  k <- fixture_keys(5000L)
  least <- .Machine$double.xmin
  x <- list(least * (1 + k / 2^20), least * (1 + rev(k) / 2^20))
  x[[3L]] <- x[[1L]] - x[[2L]]
  skip_if_not(all(x[[3L]] != 0))
  bytes <- rws_serialize(x, "compact")
  expect_true(has_feature(bytes, "sums"))

  read <- local({
    scope_flushed_subnormals()
    rws_unserialize(bytes)
  })
  expect_true(same_bits(read, x))
})

# These have an example of every encoding, each in a file of its own, so that
# no other one has the reader leave the mode first.
test_that("every fixture is read where arithmetic rounds down", {
  skip_if_not(replays_qr())
  # two are workspaces, and one needs a wrapper
  others <- c("bindings.rws", "workspace.rws", "wrapper.rws", if (!computes_logarithms()) "logarithms.rws")
  files <- setdiff(list.files(file.path("fixtures", "v1"), pattern = "[.]rws$"), others)
  for (file in file.path("fixtures", "v1", files)) {
    bytes <- readBin(file, "raw", file.size(file))
    expected <- rws_unserialize(bytes)
    read <- local({
      scope_rounding_down()
      read <- rws_unserialize(bytes)
      if (!rounds_down())
        stop("the rounding mode was not put back: ", basename(file))
      read
    })
    if (!identical(rws_serialize(read, FALSE), rws_serialize(expected, FALSE)))
      stop("not read as it is in the default mode: ", basename(file))
  }
  expect_false(rounds_down())
})

# A file with a workspace of 'keep' and a matrix 'm', whose hash is wrong:
# it is read to the end of the matrix before that is seen.
write_wrong_hash <- function(file) {
  m <- fixture_qr()$plain
  save_values(list(keep = 42, m = m), file)
  bytes <- readBin(file, "raw", file.size(file))
  at <- grepRaw(.Call(rws:::r_rws_qr_hash, as.vector(m)), bytes, fixed = TRUE)
  expect_length(at, 1L)
  bytes[at] <- xor(bytes[at], as.raw(1))
  writeBin(redigest(bytes), file)
}

test_that("a read that fails puts the setting for subnormals back", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  write_wrong_hash(file)

  scope_flushed_subnormals()
  expect_error(load_values(file), "not restored as it was saved")
  expect_true(flushes_subnormals())

  # The products whose steps round twice are read once subnormals are kept.
  # The fused one is then refused, which is not a second setting to go back to.
  scope_fused_steps("never_once")
  expect_error(rws_read(file.path("fixtures", "v1", "products.rws")), "numbers in a form that cannot be read exactly")
  expect_true(flushes_subnormals())
})

test_that("an error of arithmetic that is not exact names the variable", {
  skip_if_not(replays_qr())
  scope_envvars(compression_switches)
  file <- tempfile()
  on.exit(unlink(file), add = TRUE)

  write_wrong_hash(file)
  expect_error(load_values(file), "cannot load 'm': a QR matrix was not restored as it was saved")

  # the steps of one of these products were fused where they were computed
  products <- rws_read(file.path("fixtures", "v1", "products.rws"))
  save_values(list(keep = 42, products = products), file)
  scope_fused_steps("never_once")
  into <- new.env(parent = emptyenv())
  refused <- tryCatch(rws_load(file, into), error = identity)
  expect_s3_class(refused, "rws_unsupported_error")
  expect_match(
    conditionMessage(refused),
    "cannot load 'products', which holds numbers in a form that cannot be read exactly"
  )
  expect_identical(ls(into), character())
})
