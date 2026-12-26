# Run with Rscript --vanilla tools/panel/test.R from the repository root.
local({
  sys.source("tools/panel/codec.R", envir = environment())
  codec <- panel_codec()
  set.seed(128)
  same <- function(a, b) {
    identical(a, b, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
  }

  # Repeated measurements on a changing set of instruments. The original
  # order includes ties and inversions. Each reading has a rotating label.
  x <- expand.grid(sensor = 1:96, batch = 1:48, KEEP.OUT.ATTRS = FALSE)
  x <- x[sample.int(nrow(x)) %% 7L != 0L, ]
  rownames(x) <- NULL
  x$zone <- factor(x$sensor %% 5L)
  x$reading <- as.integer(x$sensor + rpois(nrow(x), 5))
  x$label <- sprintf("%04d%s", sample.int(100, nrow(x), TRUE), LETTERS[as.integer(x$zone)])
  x$label[seq(3L, nrow(x), 37L)] <- NA_character_
  x$reading[seq(7L, nrow(x), 31L)] <- NA_integer_
  x$constant <- TRUE
  # Field names must not influence the chosen rank streams.
  a <- panel_plan(x)
  b <- panel_plan(setNames(x, rev(names(x))))
  stopifnot(identical(a$ranks, b$ranks), identical(panel_header(a), panel_header(b)))
  packed <- codec$compress(x)
  encoded <- panel_labels(packed, TRUE)
  decoded <- panel_labels(encoded, FALSE)
  stopifnot(identical(packed, decoded), same(x, codec$expand(decoded)))

  # Check label rotations, including variable widths and leading zeroes.
  labels <- sort(paste0(0:999, rep(c("R", "FG"), 500)), method = "radix")
  attrs <- matrix(rep(1:10, 200), ncol = 2)
  trial <- pack_labels(labels, attrs)
  stopifnot(identical(unpack_labels(trial[[1]], trial[[2]]), list(labels, attrs)))

  roundtrip <- function(x, panel) {
    input <- tempfile()
    output <- tempfile()
    on.exit(unlink(c(input, output)))
    e <- new.env()
    e$observations <- x
    rws::rws_save(input, envir = e, compress = "none")
    codec$save(input, output)
    stopifnot(file.size(output) <= file.size(input))
    stopifnot(same(codec$load(output)$observations, x))
    stopifnot(identical(readBin(output, "raw", 9), charToRaw("RWSPanel1")) == panel)
    if (panel) {
      raw <- readBin(output, "raw", file.size(output))
      raw[length(raw)] <- xor(raw[length(raw)], as.raw(1))
      writeBin(raw, output)
      error <- tryCatch(codec$load(output), error = conditionMessage)
      stopifnot(identical(error, "Damaged panel archive."))
    }
  }
  roundtrip(x, TRUE)
  roundtrip(iris, FALSE)
  message("Panel and standard workspace round trips passed.")
})
