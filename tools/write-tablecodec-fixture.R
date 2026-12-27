# Write the fixture of tests/suite/test-tablecodec.R: a table coded by the
# table coder of experimental mode (src/rws-tablecodec.c), and a number for
# each of its columns. From the repository root, with nycflights13 and
# the intended writer installed in a private library, run
#
#   R_LIBS=/path/to/library Rscript --vanilla tools/write-tablecodec-fixture.R
#
# The test reads the file on every platform, which is how a model that a
# compiler somewhere computes differently is found. The file has to be
# written again when the models change what they read: until experimental mode
# is part of the stable format, that is allowed.
library(rws)
source("tests/fixtures/experimental/values.R")
Sys.unsetenv(grep("^RWS_", names(Sys.getenv()), value = TRUE))
# the coder for every table it can take, and nothing else of experimental mode
Sys.setenv(RWS_TABLES = "1", RWS_BYTE_MODEL = "0")

d <- as.data.frame(nycflights13::flights)[1:8000, ]
bytes <- rws_serialize(d, "experimental")
stopifnot(identical(rws_unserialize(bytes), d))

dir <- file.path("tests", "fixtures", "experimental")
writeBin(bytes, file.path(dir, "flights.rws"))
write.table(
  data.frame(
    column = names(d),
    type = vapply(d, typeof, ""),
    rows = vapply(d, length, 0L),
    checksum = vapply(d, column_checksum, 0)
  ),
  file.path(dir, "flights.tsv"),
  sep = "\t",
  quote = FALSE,
  row.names = FALSE
)
