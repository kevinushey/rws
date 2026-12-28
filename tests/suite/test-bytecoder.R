# The byte model of experimental mode (src/rws-bytecoder.c): every block of the
# writer's buffer goes through it, whether or not the block then goes out
# as the model coded it, and a reader's model has to be what the writer's
# was at each one. The coded columns of tables are left out here.
scope_byte_model_test <- function(frame = parent.frame()) {
  scope_envvars(c(compression_switches, "RWS_TABLES", "RWS_BYTE_MODEL"), RWS_TABLES = "0", frame = frame)
}

source("fixtures/experimental/values.R", local = TRUE)

# 'n' strings of text that are nearly all different.
phrases <- function(n) {
  paste0(sample(state.name, n, TRUE), " in ", sample(month.name, n, TRUE), ", ", sample(letters, n, TRUE), sample(LETTERS, n, TRUE))
}

# Which blocks the model coded, which it only took in, and which are the
# headers of blocks that it took in.
modelled <- function(blocks) blocks$method %% 16L == 7L
learned <- function(blocks) blocks$method %% 16L == 8L
announced <- function(blocks) blocks$method %% 16L == 9L

# Where the bytes that a block was coded to are.
stored_bytes <- function(bytes, blocks, i) {
  end <- length(file_header(bytes)) + sum(blocks$written[seq_len(i)])
  seq(blocks$payload[[i]], end)
}

# What reading 'changed' comes to once its checksum is right again: a
# value, or the error.
read_changed <- function(changed) {
  tryCatch(rws_unserialize(redigest(changed)), error = identity)
}

experimental_roundtrip <- function(x) {
  rws_unserialize(rws_serialize(x, "experimental"))
}

# The file was written once, on one platform: see
# tools/write-bytecoder-fixture.R. A reader on any other has to bring its
# model to what the writer's was, block by block, or it reads other text.
test_that("text that the model coded elsewhere is read the same here", {
  file <- file.path("fixtures", "experimental", "text.rws")
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "byte_model"))
  expect_false(has_feature(bytes, "tables"))

  # a block that the model took in, and blocks that it coded after that
  blocks <- written_blocks(bytes)
  expect_true(learned(blocks)[[1L]])
  expect_gt(sum(modelled(blocks)), 1L)
  expect_identical(rws_unserialize(bytes), model_fixture())
})

test_that("a model takes in each history once, only when asked", {
  scope_byte_model_test()
  # The strings are hints to the writer. Ordinary text can have them too.
  # Use distinct payloads to end blocks, so none is shared with another.
  x <- list(
    "C_plot_new", integer(6000L), "(Intercept)", double(7000L),
    "ggplot2", logical(9000L), "ggproto", raw(8000L),
    c("ggplot2::ggplot", "coefficients")
  )
  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  expect_identical(rws_unserialize(bytes), x)
  expect_identical(written_bytes(x, "experimental"), bytes)

  flags <- ifelse(blocks$method %% 16L %in% 7:9, bitwAnd(blocks$method, 240L), 0L)
  expect_identical(flags[flags != 0L], c(64L, 16L, 128L, 32L))

  # Each history changes what the model makes of the blocks after it: a
  # reader that is not told to take one in reads something else. Were a
  # history nothing to learn from, both sides would agree without it.
  expect_true(modelled(blocks)[[nrow(blocks)]])
  for (i in which(flags != 0L)) {
    at <- length(file_header(bytes)) + sum(blocks$written[seq_len(i - 1L)]) + length(varints(blocks$size[i])) + 1L
    untold <- replace(bytes, at, as.raw(blocks$method[i] %% 16L))
    expect_false(identical(read_changed(untold), x))
  }

  i <- which(flags == 128L)[[1L]]
  at <- length(file_header(bytes)) + sum(blocks$written[seq_len(i - 1L)]) + length(varints(blocks$size[i])) + 1L
  bytes[[at]] <- as.raw(blocks$method[i] + 64L)
  expect_error(rws_unserialize(redigest(bytes)), "repeated model history")

  together <- c("ggplot2", "ggproto", "C_plot_new", "coefficients")
  bytes <- rws_serialize(together, "experimental")
  expect_true(any(bitwAnd(written_blocks(bytes)$method, 240L) == 240L))
  expect_identical(rws_unserialize(bytes), together)
})

test_that("a read of text that the model coded can be stopped", {
  scope_byte_model_test()
  set.seed(7)
  n <- 80000L
  workspace <- new.env(parent = emptyenv())
  workspace$x <- sprintf("id%07d-%s%s", sample.int(n), sample(letters, n, TRUE), sample(LETTERS, n, TRUE))

  file <- tempfile(fileext = ".rws")
  on.exit(
    {
      setTimeLimit()
      unlink(file)
    },
    add = TRUE
  )

  # A megabyte, which the model takes seconds to decode: far less than
  # goes by between two looks for an interrupt where a byte counts as
  # one, so a block of the model's counts for more.
  rws_save(file, workspace, compress = "experimental")
  blocks <- written_blocks(readBin(file, "raw", file.size(file)))
  expect_gt(sum(modelled(blocks)), 2L)
  expect_lt(sum(blocks$size), 2^21)

  # R does not look at the clock each time it is asked to look for an
  # interrupt: see "a read that ends in strings that repeat can be
  # stopped" in test-compression.R. Without a look, no read is stopped.
  stopped <- FALSE
  for (attempt in 1:10) {
    target <- new.env(parent = emptyenv())
    try(
      {
        setTimeLimit(elapsed = 0.01, transient = TRUE)
        rws_load(file, target)
        setTimeLimit()
      },
      silent = TRUE
    )
    setTimeLimit()

    stopped <- length(ls(target)) == 0L
    if (stopped)
      break
  }
  expect_true(stopped)
})

test_that("a recorded plot can be replayed after experimental compression", {
  scope_byte_model_test()
  grDevices::pdf(NULL)
  on.exit(grDevices::dev.off(), add = TRUE)
  grDevices::dev.control(displaylist = "enable")
  graphics::plot(1:20, sin(1:20))
  plot <- grDevices::recordPlot()
  bytes <- rws_serialize(plot, "experimental")
  out <- rws_unserialize(bytes)
  expect_identical(serialize(out, NULL), serialize(plot, NULL))
  grDevices::replayPlot(out)
})

test_that("a model stays in step over many blocks of every size", {
  scope_byte_model_test()
  set.seed(71)
  # a vector that is a payload ends the block of what came before it
  x <- lapply(1:500, function(i) {
    list(
      name = sprintf("item %d of %s", i, paste(sample(letters, i %% 7L, TRUE), collapse = "")),
      call = bquote(f(.(i), x = .(as.character(i %% 13L)))),
      small = sample.int(100L, i %% 40L, TRUE),
      values = rnorm(600L)
    )
  })

  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  expect_true(has_feature(bytes, "byte_model"))
  expect_gt(sum(modelled(blocks)), 400L)
  expect_identical(rws_unserialize(bytes), x)
  expect_identical(written_bytes(x, "experimental"), bytes)

  # the blocks after the first cost less for what the model has seen
  coded <- blocks$written[modelled(blocks)]
  expect_lt(mean(tail(coded, 100L)), 0.9 * mean(head(coded, 100L)))
})

test_that("blocks of every byte value and of none come back", {
  scope_byte_model_test()
  set.seed(72)
  bytes_string <- function(values) {
    s <- rawToChar(as.raw(values))
    Encoding(s) <- "bytes"
    s
  }
  x <- list(
    as.raw(0:255),
    as.raw(sample.int(256L, 4000L, TRUE) - 1L),
    raw(3000L),
    as.raw(rep(255L, 3000L)),
    rep(as.raw(c(0, 255, 128, 127)), 900L),
    vapply(1:255, bytes_string, ""),
    bytes_string(255:1),
    raw(0L)
  )
  out <- experimental_roundtrip(x)
  expect_identical(out, x)
  expect_identical(Encoding(out[[6L]]), Encoding(x[[6L]]))

  for (small in list(NULL, list(), raw(0L), character(), "", NA, quote(x), as.raw(0L), as.raw(255L)))
    expect_identical(experimental_roundtrip(small), small)
})

test_that("a stream starts from a model that knows nothing of the one before", {
  scope_byte_model_test()
  set.seed(73)
  x <- list(lapply(1:300, function(i) bquote(g(.(i)))), state.name, month.name)
  y <- list(sprintf("word%d", sample.int(5000L)), as.raw(sample.int(256L, 3000L, TRUE) - 1L))

  first <- rws_serialize(x, "experimental")
  other <- rws_serialize(y, "experimental")
  expect_identical(rws_serialize(x, "experimental"), first)
  expect_identical(rws_unserialize(other), y)
  expect_identical(rws_unserialize(first), x)
  expect_identical(rws_unserialize(other), y)

  # and two that are open at once keep apart
  files <- c(tempfile(), tempfile())
  on.exit(unlink(files), add = TRUE)
  rws_save(files[[1L]], list2env(list(x = x)), compress = "experimental")
  rws_save(files[[2L]], list2env(list(y = y, x = x)), compress = "experimental")
  into <- new.env()
  rws_load(files[[2L]], into)
  rws_load(files[[1L]], into)
  expect_identical(into$x, x)
  expect_identical(into$y, y)
})

test_that("a stream written while another is being written leaves its model alone", {
  scope_byte_model_test()
  set.seed(74)
  y <- list(phrases(3000L), state.name)
  alone <- rws_serialize(y, "experimental")

  # The wrapper runs after two blocks of the first phrases went out, and
  # the phrases after it are coded from what the model made of those.
  x <- list(phrases(25000L), structure(1:10, class = "bytecoder_test_nested"), phrases(3000L))
  old <- options(rws = NULL)
  on.exit(options(old), add = TRUE)
  nests <- FALSE
  nested <- NULL
  set_wrapper(
    "bytecoder_test_nested",
    function(x) {
      if (nests)
        nested <<- rws_serialize(y, "experimental")
      list(values = unclass(x))
    },
    function(x) structure(x$values, class = "bytecoder_test_nested")
  )

  plain <- rws_serialize(x, "experimental")
  blocks <- written_blocks(plain)
  expect_true(all(modelled(blocks)))
  expect_gt(sum(cumsum(blocks$size) < sum(nchar(x[[1L]]))), 1L)
  nests <- TRUE
  bytes <- rws_serialize(x, "experimental")
  expect_identical(nested, alone)
  expect_identical(bytes, plain)
  expect_identical(rws_unserialize(bytes), x)
  expect_identical(rws_unserialize(nested), y)
})

test_that("a long repeat costs next to nothing, wherever it ends", {
  scope_byte_model_test()
  n <- 300000L
  names <- rep("", n)
  names[1:3] <- c("(Intercept)", "x", "z")
  # the repeat is broken twice, once across the end of a block
  names[c(100000L, 262144L - 40L)] <- c("here", "there")
  x <- list(effects = names, after = c("one", "two", "", ""), again = rep("", 5000L))

  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  expect_identical(rws_unserialize(bytes), x)
  # every block is the model's, with no header for one written otherwise
  expect_true(all(modelled(blocks) | learned(blocks)))
  expect_lt(sum(blocks$written), 600)

  # bytes that repeat with a period, and stop repeating
  period <- as.raw(c(1:37, 0, 0, 0))
  x <- list(rep(period, 90L), rep(period, 95L)[-1200L], rev(rep(period, 99L)))
  expect_identical(experimental_roundtrip(x), x)
})

test_that("code, serializations and what only looks like one come back", {
  scope_byte_model_test()
  set.seed(74)
  compiled <- compiler::cmpfun(function(x, ...) {
    for (i in seq_along(x))
      x[[i]] <- if (is.na(x[[i]])) 0 else sqrt(abs(x[[i]])) + i
    paste(names(x), x, sep = "=", collapse = ", ")
  })
  blob <- serialize(list(stats::lm, compiled, quote(f(x, y = 2)), letters), NULL, xdr = FALSE)
  damaged <- blob[seq_len(3500L)]
  at <- sample.int(3500L, 60L)
  damaged[at] <- as.raw(sample.int(256L, 60L, TRUE) - 1L)

  x <- list(
    stats::lm, stats::glm, stats::nls, utils::head, compiled, compiled,
    # in a raw vector of fewer than 4,096 bytes, which the buffer holds
    blob[seq_len(4000L)], blob[seq_len(40L)], damaged,
    c(charToRaw("B\n"), as.raw(c(3, 0, 0, 0)), as.raw(sample.int(256L, 2000L, TRUE) - 1L)),
    rep(c(charToRaw("B\n"), as.raw(c(3, 0, 0, 0, 255, 255, 255, 127))), 300L),
    # items that only look like the pairlists a call is written as
    as.raw(rep(c(0x13, 0x93, 0x01, 0x13, 0x7f, 0x13, 0x02, 0x02), 400L)),
    as.raw(sample(c(0x13, 0x93, 0x10, 0x11, 0x01, 0x30, 0x00, 0xff), 3900L, TRUE))
  )
  out <- experimental_roundtrip(x)
  expect_identical(out[7:13], x[7:13])
  for (i in 1:6)
    expect_identical(deparse(out[[i]]), deparse(x[[i]]))
  expect_true(is_compiled(out[[5L]]))
  expect_identical(out[[5L]](c(a = 4, b = NA)), compiled(c(a = 4, b = NA)))

  # calls nested deeper than the model follows them
  deep <- quote(x)
  for (i in 1:1500)
    deep <- call("f", deep, i)
  expect_identical(experimental_roundtrip(list(deep, deep)), list(deep, deep))
})

# Short vectors of integers fill blocks that compact mode codes in less than
# the model does, as records: running totals, each vector a little on from
# the last.
running_totals <- function(vectors, n) {
  total <- sample.int(1000000L, n, TRUE)
  lapply(seq_len(vectors), function(i) {
    total <<- total + sample.int(1000L, n, TRUE) * (runif(n) < 0.4)
    as.integer(total)
  })
}

test_that("a block goes out the way that takes less, and the model takes it in either way", {
  scope_byte_model_test()
  set.seed(76)
  f <- lapply(1:2000, function(i) bquote(f(.(i), x = .(as.character(i %% 17L)))))
  h <- lapply(1:500, function(i) bquote(h(z = .(as.character(i)), .(i %% 7L))))
  # 450 of the vectors fill two blocks and start a third
  totals <- running_totals(900L, 300L)
  x <- list(totals[1:450], f, totals[451:900], h)

  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  expect_identical(rws_unserialize(bytes), x)

  # the header of a block that the model only took in has nothing of its
  # own, and the block after it is of another codec
  headers <- which(announced(blocks))
  expect_gt(length(headers), 2L)
  expect_true(all(blocks$written[headers] <= 4L))
  inner <- blocks[headers + 1L, ]
  expect_identical(inner$size, blocks$size[headers])
  expect_false(any(modelled(inner) | learned(inner) | announced(inner)))
  expect_true(all(inner$filter == "none"))

  # blocks that the model coded lie between those and after them, and
  # decode by what the model took in of the others
  coded <- which(modelled(blocks))
  expect_true(any(coded > min(headers) & coded < max(headers)))
  expect_gt(max(coded), max(headers) + 1L)

  # no block takes more than it does in compact mode, but for its header
  compact <- rws_serialize(x, "compact")
  expect_lt(length(bytes), length(compact))
  expect_identical(blocks$written[headers + 1L], written_blocks(compact)$written[headers - seq_along(headers) + 1L])
})

test_that("the text of earlier blocks is found again beside the model", {
  scope_byte_model_test()
  set.seed(77)
  words <- function(n) {
    vapply(seq_len(n), function(i) paste(sample(c(letters, LETTERS, 0:9), 600L, TRUE), collapse = ""), "")
  }
  # Strings that nothing guesses, and a megabyte on the same with one
  # character more: further back than the model looks, and within what a
  # prefix reaches. The blocks in between are the model's.
  first <- words(500L)
  x <- list(first, words(1500L), paste0(first, "!"))

  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  expect_identical(rws_unserialize(bytes), x)

  prefixed <- which(blocks$method == 3L)
  expect_gt(length(prefixed), 0L)
  expect_true(all(announced(blocks)[prefixed - 1L]))
  last <- prefixed[[length(prefixed)]]
  expect_true(any(modelled(blocks)[seq_len(last)]))
  # the prefix of the last reaches back over blocks that the model coded
  reach <- readBin(bytes[blocks$payload[[last]] + 0:3], integer(), 1L)
  expect_gt(reach, 4L * 262144L)
  expect_lt(length(bytes), length(rws_serialize(x, "compact")))
})

test_that("a block that follows the header of one that the model takes in has to be that block", {
  scope_byte_model_test()
  set.seed(78)
  x <- list(running_totals(230L, 300L), lapply(1:500, function(i) bquote(g(.(i)))))
  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  header <- which(announced(blocks))[[1L]]
  expect_identical(rws_unserialize(bytes), x)

  # the byte that says how the block after the header was coded
  start <- length(file_header(bytes)) + sum(blocks$written[seq_len(header)]) + 1L
  method <- start + length(varints(blocks$size[[header]]))
  expect_identical(as.integer(bytes[[method]]), blocks$method[[header + 1L]])

  # one of the model's own
  for (codec in 7:9) {
    changed <- bytes
    changed[[method]] <- as.raw(codec)
    expect_error(rws_unserialize(redigest(changed)), "invalid modelled block")
  }

  # of another size than the header gives
  changed <- bytes
  changed[[start]] <- xor(changed[[start]], as.raw(1L))
  expect_error(rws_unserialize(redigest(changed)), "invalid modelled block")

  # with a filter
  changed <- bytes
  changed[[method]] <- as.raw(as.integer(bytes[[method]]) + 16L)
  expect_true(inherits(read_changed(changed), "rws_corrupt_error"))

  # cut short, or changed in what it stores
  expect_true(inherits(read_changed(c(bytes[seq_len(method + 20L)], tail(bytes, 8L))), "rws_corrupt_error"))
  outcomes <- character()
  for (i in 1:6) {
    stored <- stored_bytes(bytes, blocks, header + 1L)
    at <- stored[[sample.int(length(stored), 1L)]]
    changed <- bytes
    changed[[at]] <- xor(changed[[at]], as.raw(2^sample(0:7, 1L)))
    out <- read_changed(changed)
    outcomes[[i]] <- if (inherits(out, "rws_error")) "refused" else if (inherits(out, "error")) "error" else "read"
  }
  expect_true(all(outcomes %in% c("refused", "read")))
  expect_gt(sum(outcomes == "refused"), 2L)
})

test_that("a block that the model takes in is refused if it has a filter", {
  scope_byte_model_test()
  header <- file_header(rws_serialize(letters, "experimental"))
  expect_true(has_feature(header, "byte_model"))

  # A list of 64 integers and three times NULL, in bytes that are a
  # multiple of four: as they are, and with every fourth byte together,
  # which Zstandard then makes less of.
  x <- list(rep(7L, 64L), NULL, NULL, NULL)
  data <- c(as.raw(c(17L, 4L, 12L, 64L)), writeBin(x[[1L]], raw()), raw(3L), as.raw(31L))
  size <- varints(length(data))
  frame <- zstd_frame(shuffle_bytes(data, 4L)[seq_along(data)])
  filtered <- c(size, as.raw(17L), varints(length(frame)), frame)
  expect_lt(length(frame), length(data))

  # either block alone, and the first after the header of a block that
  # the model takes in
  expect_identical(rws_unserialize(with_digest(c(header, size, as.raw(0L), data))), x)
  expect_identical(rws_unserialize(with_digest(c(header, filtered))), x)
  expect_identical(rws_unserialize(with_digest(c(header, size, as.raw(9L), size, as.raw(0L), data))), x)

  expect_error(rws_unserialize(with_digest(c(header, size, as.raw(9L), filtered))), "invalid modelled block")
})

test_that("a modelled block that was changed is refused, or read as what it came to", {
  scope_byte_model_test()
  set.seed(75)
  # no closure: one is in the file as R serializes it, and what a changed
  # block makes of that is R's to read, with errors of its own
  x <- list(lapply(1:400, function(i) bquote(h(.(i), y = .(letters[i %% 26L + 1L])))), state.name)
  bytes <- rws_serialize(x, "experimental")
  blocks <- written_blocks(bytes)
  coded <- which(modelled(blocks))
  expect_gt(length(coded), 0L)

  # The last bits of a block can change without changing what it decodes
  # to, so a value that is read may be 'x' itself.
  outcomes <- character()
  for (i in 1:60) {
    stored <- stored_bytes(bytes, blocks, coded[[sample.int(length(coded), 1L)]])
    at <- stored[[sample.int(length(stored), 1L)]]
    changed <- bytes
    changed[[at]] <- xor(changed[[at]], as.raw(2^sample(0:7, 1L)))
    out <- read_changed(changed)
    outcomes[[i]] <- if (inherits(out, "rws_error")) "refused" else if (inherits(out, "error")) "error" else "read"
  }
  expect_true(all(outcomes %in% c("refused", "read")))
  expect_gt(sum(outcomes == "refused"), 20L)

  # A coder starts from a range of 2^32 - 1, and the number that it
  # writes is within it: four bytes of ones are not, though every bit
  # that is decoded from them is a zero and none is left over.
  ones <- c(file_header(bytes), varints(8L), as.raw(7L), varints(4L), as.raw(rep(255L, 4L)))
  expect_error(rws_unserialize(with_digest(ones)), "invalid compressed block")

  # a coded block has at least one byte, and its last is not zero
  stored <- stored_bytes(bytes, blocks, coded[[length(coded)]])
  changed <- bytes
  changed[[stored[[length(stored)]]]] <- as.raw(0L)
  expect_error(rws_unserialize(redigest(changed)), "invalid compressed block")
  expect_true(inherits(read_changed(changed), "rws_corrupt_error"))

  # Nor does a block have bytes that its decoder never comes to. Zeros
  # after the last are what a decoder reads there anyway, so the block
  # decodes as before, and the byte after them is left over.
  size <- varints(length(stored))
  start <- stored[[1L]] - length(size)
  expect_identical(bytes[start + seq_along(size) - 1L], size)
  extra <- c(raw(64L), as.raw(1L))
  expect_lt(length(stored) + length(extra), blocks$size[[coded[[length(coded)]]]])
  padded <- c(
    bytes[seq_len(start - 1L)],
    varints(length(stored) + length(extra)),
    bytes[stored],
    extra,
    bytes[-seq_len(stored[[length(stored)]])]
  )
  expect_error(rws_unserialize(redigest(padded)), "invalid compressed block")
})
