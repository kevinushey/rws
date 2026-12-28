# The trials of a vector take working space from the writer, which is done
# with once the vector is written: see rws_writer_trim_work().

# A matrix of 'n' rows, ten of them different. The trial of a dictionary of
# its rows takes 32 bytes of working space for each row.
few_rows <- function(n) {
  set.seed(1)
  rows <- matrix(as.numeric(sample.int(1000L, 30L)), 10L)
  rows[sample.int(10L, n, TRUE), ]
}

test_that("the space of a large trial is given back once its vector is written", {
  scope_envvars(compression_switches)
  large <- few_rows(200000L)
  for (compress in c("balanced", "compact")) {
    # not kept beside whatever the vectors after it take
    expect_identical(work_space(list(large, 1:10), compress), c(released = 32 * 200000, held = 0))
    expect_identical(work_space(large, compress), c(released = 32 * 200000, held = 0))
    expect_identical(rws_unserialize(rws_serialize(list(large, 1:10), compress = compress)), list(large, 1:10))
  }
})

test_that("the space of a small trial is kept for the next one", {
  scope_envvars(compression_switches)
  small <- few_rows(20000L)
  for (compress in c("balanced", "compact"))
    expect_identical(work_space(list(small, 1:10), compress), c(released = 0, held = 32 * 20000))
})

test_that("a write without trials takes no working space", {
  scope_envvars(compression_switches)
  large <- few_rows(200000L)
  for (compress in c("none", "fast"))
    expect_identical(work_space(list(large, 1:10), compress), c(released = 0, held = 0))
})
