# What tools/encodings.R and tools/compare-builds.R do with an object that
# did not come back as it was written.
#
# A failure of this kind may not happen a second time: one seen on
# 2026-12-17 did not in several hundred further runs, and with nothing kept
# of it, it could not be said whether the write, the read or the object
# was at fault (#427). So what there is of it is saved first, with R's own
# saveRDS(). The bytes are then read again and the object written again,
# and what that gives says where to look:
#
#   the second read gives the original   the first read went wrong
#   the second write gives other bytes   the first write went wrong, or the
#                                        object has changed since
#   neither                              it happens every time, and the
#                                        saved file reproduces it
#
# 'result' is what was read from 'bytes', 'write()' writes 'x' again the
# same way, 'read(bytes)' reads, and 'same(result, x)' is the comparison
# that failed. Returns the report as one string. The file is a list of
# 'label', 'x', 'bytes' and 'result', in 'directory'.
failed_round_trip <- function(label, x, bytes, result, write, read, same, directory = ".") {
  name <- paste0("round-trip-", gsub("[^A-Za-z0-9]+", "-", label), "-")
  path <- tempfile(name, tmpdir = directory, fileext = ".rds")
  saveRDS(list(label = label, x = x, bytes = bytes, result = result), path)

  read_again <- isTRUE(same(read(bytes), x))
  written_again <- identical(write(), bytes)
  where <- if (read_again)
    "the first read went wrong"
  else if (!written_again)
    "the first write went wrong, or the object has changed since"
  else
    "it happens every time"

  paste0(
    "'", label, "' did not come back as it was written: ", where, "\n",
    "  a second read of the same bytes gives the original: ", read_again, "\n",
    "  a second write gives the same bytes: ", written_again, "\n",
    "  saved as ", path
  )
}
