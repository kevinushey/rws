# Write the fixture of tests/suite/test-bytecoder.R: text that the byte
# model of experimental mode (src/rws-bytecoder.c) coded, after a block
# that it only took in. From the repository root, with the intended writer
# installed in a private library, run
#
#   R_LIBS=/path/to/library Rscript --vanilla tools/write-bytecoder-fixture.R
#
# The test reads the file on every platform, which is how a model that a
# compiler somewhere computes differently is found. The file has to be
# written again when the model changes what it reads: until experimental
# mode is part of the stable format, that is allowed.
library(rws)
source("tests/fixtures/experimental/values.R")
Sys.unsetenv(grep("^RWS_", names(Sys.getenv()), value = TRUE))
# the model alone, with no table for it to follow
Sys.setenv(RWS_TABLES = "0")

x <- model_fixture()
bytes <- rws_serialize(x, "experimental")
stopifnot(identical(rws_unserialize(bytes), x))

writeBin(bytes, file.path("tests", "fixtures", "experimental", "text.rws"))
