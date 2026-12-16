# One fresh R process per measurement, after generating the inputs with bench.R.
library(rws)
source("tests/suite/helper.R")
Sys.unsetenv(compression_switches)
args <- commandArgs(trailingOnly = TRUE)
stopifnot(length(args) == 3L, args[2] %in% c("0", "4"), args[3] %in% c("save", "load"))
Sys.setenv(RWS_ENTROPY = args[2], RWS_ENTROPY_WINNER = 0)
path <- paste0(args[1], ".", args[2])
if (args[3] == "save") {
  x <- readRDS(paste0(args[1], ".rds"))
  bytes <- rws_serialize(x, "compact")
  stopifnot(length(bytes) == file.size(path))
} else {
  bytes <- readBin(path, "raw", file.size(path))
  x <- rws_unserialize(bytes)
}
