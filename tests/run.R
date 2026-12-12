# Runs the tests in suite/. To run some of them by hand, from this directory:
#
#   RWS_TESTS=sharing Rscript run.R
#
# where the value is a regular expression for the names of the test files.

library(rws)

# some tests match the text of R's own warnings, which R translates
Sys.setenv(LANGUAGE = "en")

# On the search path, where the tests find it and it is still outside of
# the environments they are evaluated in: see run_suite().
sys.source("suite/harness.R", envir = attach(NULL, name = "tests:harness"))

if (!run_suite("suite", Sys.getenv("RWS_TESTS")))
  stop("tests failed")
