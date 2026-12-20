# What tools/encodings.R and tools/compare-builds.R do to see that an
# object comes back as it was written, and with one that does not.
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
#   both reads give the same             it happens every time, and the
#                                        saved file reproduces it
#   neither                              the bytes do not read the same
#                                        twice
#
# 'bytes' are what was written of 'x', 'write()' writes it again the same
# way, 'read(bytes)' reads, and 'same(result, x)' says whether what was
# read is the original. Returns NULL if it is, and otherwise the report as
# one string. The file is a list of 'label', 'x', 'bytes' and 'result', the
# first read, in 'directory'. Put how the bytes were written in the label:
# it is all that the file says of that.
#
# If the first read or the comparison raises an error, the file is saved
# all the same, with 'stage', "read" or "comparison", and 'error', its
# message, and without 'result' if the read raised it. Nothing is read or
# written a second time: the error is raised again with the file's path.
check_round_trip <- function(label, x, bytes, write, read, same, directory = ".") {
  # tryCatch() rather than withCallingHandlers(): the stack is unwound
  # before saving, so that a read that ran out of memory or C stack has
  # given back what saveRDS() needs
  result <- tryCatch(read(bytes), error = function(error) {
    stop_round_trip(list(label = label, x = x, bytes = bytes), "read", error, directory)
  })
  matches <- tryCatch(same(result, x), error = function(error) {
    stop_round_trip(list(label = label, x = x, bytes = bytes, result = result), "comparison", error, directory)
  })
  if (isTRUE(matches))
    return(NULL)

  path <- save_round_trip(list(label = label, x = x, bytes = bytes, result = result), directory)

  # a comparison that says what differs has said so once already
  second <- read(bytes)
  read_again <- isTRUE(suppressMessages(same(second, x)))
  read_alike <- isTRUE(suppressMessages(same(second, result)))
  written_again <- identical(write(), bytes)
  where <- if (read_again)
    "the first read went wrong"
  else if (!written_again)
    "the first write went wrong, or the object has changed since"
  else if (read_alike)
    "it happens every time"
  else
    "the bytes do not read the same twice"

  paste0(
    "'", label, "' did not come back as it was written: ", where, "\n",
    "  a second read of the same bytes gives the original: ", read_again, "\n",
    "  a second read gives what the first did: ", read_alike, "\n",
    "  a second write gives the same bytes: ", written_again, "\n",
    "  saved as ", path
  )
}

# Saves 'saved', a list with the label, in 'directory', and returns the
# file's path.
save_round_trip <- function(saved, directory) {
  name <- paste0("round-trip-", gsub("[^A-Za-z0-9]+", "-", saved$label), "-")
  path <- tempfile(name, tmpdir = directory, fileext = ".rds")
  saveRDS(saved, path)
  path
}

# Saves 'saved' with the stage that raised 'error' and its message, then
# raises it again with the file's path.
stop_round_trip <- function(saved, stage, error, directory) {
  saved$stage <- stage
  saved$error <- conditionMessage(error)
  path <- save_round_trip(saved, directory)
  stop(
    "'", saved$label, "' could not be checked: the ", stage, " raised an error: ", saved$error, "\n",
    "  saved as ", path,
    call. = FALSE
  )
}
