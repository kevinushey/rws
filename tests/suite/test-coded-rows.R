# The selection of a row map coded from what a reader knows of each row of
# the source by then: which columns are missing there, which earlier
# selections had the row, and the value of one column (src/rws-rows.c).
# Experimental mode alone writes it, under the feature bit of coded tables.
coded_rows_switches <- c("RWS_TABLES", "RWS_BYTE_MODEL", "RWS_CODED_ROWS")

# The other two coders of experimental mode are off, so that sizes are those of
# compact mode and the selections.
scope_coded_rows_test <- function(..., frame = parent.frame()) {
  scope_envvars(
    c(compression_switches, coded_rows_switches),
    RWS_TABLES = "0",
    RWS_BYTE_MODEL = "0",
    ...,
    frame = frame
  )
}

same_values <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
}

# What 'x' takes with the selections coded, and without.
coded_sizes <- function(x) {
  coded <- rws_serialize(x, "experimental")
  old <- Sys.getenv("RWS_CODED_ROWS", NA)
  Sys.setenv(RWS_CODED_ROWS = "0")
  plain <- rws_serialize(x, "experimental")
  if (is.na(old))
    Sys.unsetenv("RWS_CODED_ROWS")
  else
    Sys.setenv(RWS_CODED_ROWS = old)
  list(coded = coded, plain = plain)
}

# The rows 'keep' of 'd', numbered from one again as dplyr and data.table
# leave them: the row names of d[keep, ] are the rows' numbers in 'd',
# which take more than the selection does.
take <- function(d, keep) {
  sub <- d[keep, , drop = FALSE]
  row.names(sub) <- NULL
  sub
}

# A table of the columns 'numbers' and the one of 'sites' that 'site' has
# for each row, and the numbers of the rows of the first site: which rows
# those are, only the character column says.
site_tables <- function(numbers, site, sites) {
  list(cbind(numbers, site = sites[site], stringsAsFactors = FALSE), take(numbers, site == 1L))
}

# What a writer made of a selection of 4,066 of 4,096 rows that nothing
# tells apart, coded with the second of the limits: the bits, and the rows
# that are left out.
coded_map_bits <- as.raw(c(
  210, 138, 64, 56, 150, 34, 191, 57, 232, 167, 16, 218, 62, 168, 68, 84, 118, 31, 26, 114, 202,
  22, 14, 201, 193, 232, 204, 37, 36, 119, 207, 224, 125, 144, 114, 210, 231, 99, 170, 159, 128
))
coded_map_dropped <- c(
  156, 464, 475, 641, 663, 827, 830, 951, 1123, 1315, 1493, 1571, 1624, 1845, 2023, 2634, 2683,
  2744, 2775, 2780, 2892, 3222, 3296, 3347, 3423, 3569, 3668, 3669, 3738, 3802
)

# A stream written by hand: the integers from 1 to 4,096, and 'n' of them
# that a coded selection picks. 'how' has the limit and the kind of value
# that tells rows apart, 'mask' the columns whose missing values do, 'slot'
# the column of the value if there is one, and 'size' the bytes that the
# bits are said to take.
coded_map_stream <- function(
  n = 4066L,
  how = 1L,
  mask = 0,
  slot = raw(),
  bits = coded_map_bits,
  size = length(bits)
) {
  header <- set_features(set_features(file_header(rws_serialize(1L, TRUE)), "row_maps"), "tables")
  marker <- as.raw(c(250, rep(255, 8), 1))
  data <- c(
    as.raw(c(17, 2, 12)), varints(4096), writeBin(1:4096, raw()),
    as.raw(12), marker, as.raw(c(0, 3)), varints(n),
    as.raw(how), varints(mask), slot, varints(size), bits,
    as.raw(31)
  )
  with_digest(c(header, varints(length(data)), as.raw(0), data))
}

# 'n' of 'values', in no order.
sampled <- function(values, n) {
  values[sample.int(length(values), n, TRUE)]
}

# A table of 'n' rows in no order, with missing values in some columns.
coded_rows_table <- function(n) {
  d <- data.frame(
    year = rep(2013L, n),
    id = sample.int(n),
    month = sampled(1:12, n),
    carrier = sampled(c("AA", "B6", "DL", "UA", NA), n),
    group = factor(sampled(letters[1:6], n)),
    x = rnorm(n),
    y = rnorm(n),
    z = round(rnorm(n), 2),
    flag = sampled(0:1, n),
    stringsAsFactors = FALSE
  )
  d$x[sample.int(n, n %/% 40L)] <- NA
  d$y[sample.int(n, n %/% 25L)] <- NA
  d$y[sample.int(n, 5L)] <- NaN
  d$month[sample.int(n, n %/% 100L)] <- NA
  d
}

test_that("the rows without missing values take a few bytes", {
  scope_coded_rows_test()
  set.seed(701)
  n <- 30000L
  d <- coded_rows_table(n)
  alone <- length(rws_serialize(d, "experimental"))

  subsets <- list(
    take(d, complete.cases(d[c("x", "y")])),
    take(d, complete.cases(d)),
    take(d, !is.na(d$month)),
    take(d, is.na(d$x) | is.na(d$y))
  )
  for (sub in subsets) {
    input <- list(d, sub)
    sizes <- coded_sizes(input)
    expect_true(has_feature(sizes$coded, "tables"))
    expect_true(has_row_map(sizes$coded))
    expect_false(has_feature(sizes$plain, "tables"))
    expect_identical(sizes$plain, rws_serialize(input, "compact"))

    # a bitmap of rows in no order takes most of a bit a row
    expect_lt(length(sizes$coded), length(sizes$plain) - 500)
    expect_lt(length(sizes$coded) - alone, 700)
    expect_identical(written_bytes(input, "experimental"), sizes$coded)
    expect_true(same_values(rws_unserialize(sizes$coded), input))
  }
})

test_that("a selection within another, and the rest of it, follow from it", {
  scope_coded_rows_test()
  set.seed(702)
  n <- 40000L
  d <- coded_rows_table(n)
  completed <- take(d, complete.cases(d[c("x", "y")]))
  completed$gain <- completed$x - completed$y

  # by a number, by a factor, by a string, and by a column of two values
  alone <- length(rws_serialize(d, "experimental"))
  splits <- list(
    completed$month %in% 1:9,
    completed$group %in% c("a", "c"),
    completed$carrier %in% c("AA", "UA"),
    completed$flag == 1L
  )
  for (keep in splits) {
    input <- list(d, completed, take(completed, which(keep)), take(completed, which(!keep)))
    sizes <- coded_sizes(input)
    expect_lt(length(sizes$coded), length(sizes$plain) - 4000)
    expect_lt(length(sizes$coded) - alone, 2500)
    expect_true(same_values(rws_unserialize(sizes$coded), input))
  }

  # by nothing that a column tells: a bit for each row of the selection it
  # is taken from, once, since the rest still follows from it
  keep <- runif(nrow(completed)) < 0.5
  input <- list(d, completed, take(completed, which(keep)), take(completed, which(!keep)))
  sizes <- coded_sizes(input)
  expect_lt(length(sizes$coded), length(sizes$plain) - 4000)
  expect_gt(length(sizes$coded) - alone, nrow(completed) / 8)
  expect_lt(length(sizes$coded) - alone, nrow(completed) / 8 + 1000)
  expect_true(same_values(rws_unserialize(sizes$coded), input))

  # the test set alone, after the training set, is what is left
  train <- take(completed, which(completed$z > 0))
  test <- take(completed, which(!(completed$z > 0)))
  with_train <- coded_sizes(list(d, completed, train, test))
  without <- coded_sizes(list(d, completed, test))
  input <- list(d, completed, train, test)
  expect_true(same_values(rws_unserialize(with_train$coded), input))
  expect_lt(
    length(with_train$coded) - length(coded_sizes(list(d, completed, train))$coded),
    length(without$coded) - length(coded_sizes(list(d, completed))$coded) - 2000
  )
})

test_that("a sample of the rows takes what its share of them makes it", {
  scope_coded_rows_test()
  set.seed(703)
  n <- 50000L
  d <- coded_rows_table(n)
  alone <- length(rws_serialize(d, "experimental"))
  # a selection of fewer than 1,024 rows has no row map
  for (share in c(0.03, 0.2, 0.5, 0.97)) {
    keep <- sort(sample.int(n, round(share * n)))
    input <- list(d, take(d, keep))
    sizes <- coded_sizes(input)
    entropy <- -n * (share * log2(share) + (1 - share) * log2(1 - share)) / 8
    expect_lt(length(sizes$coded) - alone, 1.03 * entropy + 600)
    expect_lte(length(sizes$coded), length(sizes$plain))
    expect_true(same_values(rws_unserialize(sizes$coded), input))
  }
})

test_that("a run of rows left out of a table in order takes a few bytes", {
  scope_coded_rows_test()
  set.seed(704)
  n <- 60000L
  d <- coded_rows_table(n)
  d$time <- as.POSIXct("2013-01-01", tz = "UTC") + cumsum(sample.int(600L, n, TRUE))
  alone <- length(rws_serialize(d, "experimental"))

  # no column of few values tells the rows apart
  cut <- d$time[40000L]
  input <- list(d, take(d, d$time < cut & !is.na(d$x)), take(d, d$time >= cut & !is.na(d$x)))
  sizes <- coded_sizes(input)
  expect_lt(length(sizes$coded) - alone, 1200)
  expect_true(same_values(rws_unserialize(sizes$coded), input))
})

test_that("a reader keeps what a coded selection is told apart by", {
  scope_coded_rows_test()
  set.seed(709)
  n <- 30000L
  labels <- sprintf("%s-%05d", sampled(c("north", "south", "east"), 4000L), sample.int(99999L, 4000L))

  # Both number columns are constants where they are not missing, and
  # cheaper as they are than as rows of the source: only the character
  # column has the map, and number columns still tell its rows apart.
  d <- data.frame(
    a = rep(7L, n),
    b = rep(3, n),
    label = sampled(labels, n),
    stringsAsFactors = FALSE
  )
  d$a[sample.int(n, n %/% 30L)] <- NA
  d$b[sample.int(n, n %/% 50L)] <- NA
  input <- list(d, take(d, complete.cases(d)))
  sizes <- coded_sizes(input)
  expect_true(has_feature(sizes$plain, "string_rows"))
  expect_false(has_feature(sizes$plain, "row_maps"))
  expect_true(has_feature(sizes$coded, "tables"))
  expect_true(has_feature(sizes$coded, "row_maps"))
  expect_lt(length(sizes$coded), length(sizes$plain) - 500)
  expect_true(same_values(rws_unserialize(sizes$coded), input))

  # only number columns have the map, and a character column tells its
  # rows apart
  d <- data.frame(
    id = sample.int(n),
    x = rnorm(n),
    site = sampled(c("a", "b", "c", "d"), n),
    stringsAsFactors = FALSE
  )
  input <- list(d, take(d, d$site %in% c("a", "c"))[c("id", "x")])
  sizes <- coded_sizes(input)
  expect_false(has_feature(sizes$plain, "string_rows"))
  expect_true(has_feature(sizes$coded, "tables"))
  expect_true(has_feature(sizes$coded, "string_rows"))
  expect_lt(length(sizes$coded), length(sizes$plain) - 3000)
  expect_true(same_values(rws_unserialize(sizes$coded), input))
})

test_that("a selection follows no character column whose strings another encoding has fewer of", {
  scope_coded_rows_test()
  set.seed(710)
  n <- 30000L
  site <- sample.int(4L, n, TRUE)
  numbers <- data.frame(id = sample.int(n), x = rnorm(n))
  marked <- "caf\xc3\xa9"
  Encoding(marked) <- "UTF-8"

  input <- site_tables(numbers, site, c(marked, "b", "c", "d"))
  bytes <- rws_serialize(input, "experimental")
  expect_true(has_feature(bytes, "string_rows"))
  expect_true(same_values(rws_unserialize(bytes), input))

  # a string without a mark is translated where another encoding reads
  # it, and can come out as a string that the column has too
  input <- site_tables(numbers, site, c("caf\xc3\xa9", "b", "c", "d"))
  bytes <- rws_serialize(input, "experimental")
  expect_false(has_feature(bytes, "string_rows"))
  expect_true(same_values(rws_unserialize(bytes), input))

  # as it does here: the first two sites are one string once they are read
  skip_if_not(isTRUE(l10n_info()[["UTF-8"]]))
  initial <- Sys.getlocale("LC_CTYPE")
  on.exit(Sys.setlocale("LC_CTYPE", initial), add = TRUE)
  skip_if_not(set_latin1_locale())
  input <- site_tables(numbers, site, c("caf\xe9", marked, "c", "d"))
  bytes <- rws_serialize(input, "experimental")

  Sys.setlocale("LC_CTYPE", initial)
  out <- rws_unserialize(bytes)
  expect_identical(out[[1L]]$site == marked, site <= 2L)
  expect_true(same_values(out[[2L]], input[[2L]]))
})

test_that("rows that are repeated or out of order keep their index", {
  scope_coded_rows_test()
  set.seed(705)
  n <- 20000L
  d <- coded_rows_table(n)
  inputs <- list(
    list(d, d[order(d$id), ]),
    list(d, d[sample.int(n, n, TRUE), ]),
    list(d, d[rev(which(!is.na(d$x))), ]),
    list(d, d[c(1:5000, 5000:9000), ])
  )
  for (input in inputs) {
    sizes <- coded_sizes(input)
    expect_true(has_row_map(sizes$coded))
    expect_false(has_feature(sizes$coded, "tables"))
    expect_identical(sizes$coded, sizes$plain)
    expect_true(same_values(rws_unserialize(sizes$coded), input))
  }

  # and a coded selection after one of them still has what it follows from
  input <- list(d, d[order(d$id), ], d[!is.na(d$y), ], d[sample.int(n, 100L), ], d[!is.na(d$x) & !is.na(d$y), ])
  bytes <- rws_serialize(input, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), input))
})

test_that("coded selections take what the history has when they are written", {
  scope_coded_rows_test()
  set.seed(706)
  n <- 20000L
  d <- coded_rows_table(n)

  # more selections of one source than are remembered, each within the last
  keep <- seq_len(n)
  input <- list(d)
  for (i in 1:7) {
    keep <- keep[sort(sample.int(length(keep), length(keep) - 1500L))]
    input[[i + 1L]] <- d[keep, ]
  }
  bytes <- rws_serialize(input, "experimental")
  expect_true(same_values(rws_unserialize(bytes), input))

  # two sources of as many rows, whose selections come in turns
  other <- coded_rows_table(n)
  input <- list(
    d,
    other,
    d[!is.na(d$x), ],
    other[!is.na(other$y), ],
    d[!is.na(d$x) & d$month %in% 1:6, ],
    other[which(other$group == "b"), ]
  )
  bytes <- rws_serialize(input, "experimental")
  expect_true(same_values(rws_unserialize(bytes), input))

  # a subset as long as its source, whose first columns go out as they
  # are and become keys of as many rows before the map is written
  full <- d[seq_len(n), ]
  full$extra <- seq_len(n)
  input <- list(d, full, d[d$month %in% 3:5, ])
  bytes <- rws_serialize(input, "experimental")
  expect_true(same_values(rws_unserialize(bytes), input))

  # more patterns of missing values than get a number of their own, and
  # columns of more values than a selection follows from
  wide <- as.data.frame(replicate(16L, sample(c(1:3, NA), n, TRUE), simplify = FALSE), col.names = sprintf("v%02d", 1:16))
  wide$many <- sample.int(5000L, n, TRUE)
  input <- list(wide, wide[rowSums(is.na(wide)) < 4L, ], wide[wide$many < 2500L, ], wide[which(wide$v01 == 2L), ])
  sizes <- coded_sizes(input)
  expect_true(has_feature(sizes$coded, "tables"))
  expect_lt(length(sizes$coded), length(sizes$plain))
  expect_true(same_values(rws_unserialize(sizes$coded), input))
})

test_that("tibbles, data.tables and workspaces keep their coded selections", {
  scope_envvars(c(compression_switches, coded_rows_switches))
  set.seed(707)
  n <- 20000L
  e <- new.env()
  e$d <- coded_rows_table(n)
  e$completed <- e$d[complete.cases(e$d), ]
  e$train <- e$completed[e$completed$month < 10L, ]
  e$test <- e$completed[e$completed$month >= 10L, ]
  if (requireNamespace("tibble", quietly = TRUE)) {
    e$tbl <- tibble::as_tibble(e$d)
    e$tbl_sub <- e$tbl[!is.na(e$tbl$y), ]
  }
  # the class is all that a writer tells a data.table by: test-data-tables.R
  dt <- coded_rows_table(n)
  e$dt <- structure(dt, class = c("data.table", "data.frame"))
  e$dt_sub <- structure(take(dt, !is.na(dt$y)), class = c("data.table", "data.frame"))

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  for (tables in c("0", "1")) {
    Sys.setenv(RWS_TABLES = tables)
    rws_save(file, e, compress = "experimental")
    # without the coder of tables, the feature is that of the selections
    expect_true(has_feature(readBin(file, "raw", file.size(file)), "tables"))
    into <- new.env()
    rws_load(file, into)
    expect_setequal(ls(into), ls(e))
    for (name in ls(e))
      expect_true(same_values(into[[name]], e[[name]]))
  }
})

test_that("only experimental mode codes selections, and a reader wants them announced", {
  scope_coded_rows_test()
  set.seed(708)
  n <- 8192L
  d <- coded_rows_table(n)
  input <- list(d, d[!is.na(d$x), ])
  for (mode in c("fast", "balanced", "compact"))
    expect_false(has_feature(rws_serialize(input, mode), "tables"))

  bytes <- rws_serialize(input, "experimental")
  expect_true(has_feature(bytes, "tables"))
  unmarked <- redigest(set_features(bytes, "tables", value = FALSE))
  expect_error(rws_unserialize(unmarked), "invalid row map dimensions")
  expect_identical(class(tryCatch(rws_unserialize(unmarked), error = identity))[1:2], c("rws_corrupt_error", "rws_error"))
})

test_that("a coded selection checks how it is coded, what it follows, its bits and its count", {
  kept <- as.integer(setdiff(1:4096, coded_map_dropped))
  expect_identical(rws_unserialize(coded_map_stream()), list(1:4096, kept))
  # the one column has no missing values, so naming it changes nothing
  expect_identical(rws_unserialize(coded_map_stream(mask = 1)), list(1:4096, kept))

  # a limit and a kind of value that there are none of, and limits that
  # the bits were not coded with
  for (how in c(3L, 12L, 0L, 2L))
    expect_error(rws_unserialize(coded_map_stream(how = how)), "invalid coded row map")

  # a column that the reader has not, for its missing values and for its
  # values, and one that has too many values
  expect_error(rws_unserialize(coded_map_stream(mask = 2)), "invalid coded row map")
  for (slot in 1:0)
    expect_error(rws_unserialize(coded_map_stream(how = 5L, slot = as.raw(slot))), "invalid coded row map")

  # bits that end before the rows do or after them, and a size that is
  # not theirs
  expect_error(rws_unserialize(coded_map_stream(bits = head(coded_map_bits, -1L))), "invalid coded row map")
  expect_error(rws_unserialize(coded_map_stream(bits = c(coded_map_bits, raw(1)))), "invalid coded row map")
  for (size in c(40L, 42L))
    expect_error(rws_unserialize(coded_map_stream(size = size)), "invalid coded row map")

  # a row fewer and a row more than are selected
  for (n in c(4065L, 4067L))
    expect_error(rws_unserialize(coded_map_stream(n = n)), "invalid coded row map")
})

test_that("damaged streams with coded selections are refused or read as something", {
  scope_coded_rows_test()
  set.seed(709)
  n <- 4096L
  d <- data.frame(a = sample(c(1:5, NA), n, TRUE), b = sample(c(0.5, NA), n, TRUE), c = sample.int(3L, n, TRUE))
  input <- list(d, d[!is.na(d$a), ], d[!is.na(d$a) & d$c == 2L, ], d[sort(sample.int(n, 2000L)), ])
  bytes <- rws_serialize(input, "experimental")
  expect_true(has_feature(bytes, "tables"))

  # the selections are in the last part of the stream, after the table
  body <- without_digest(bytes)
  from <- length(body) - 700L
  refused <- 0L
  for (at in sample(from:length(body), 300L)) {
    damaged <- body
    damaged[at] <- as.raw(bitwXor(as.integer(damaged[at]), sample.int(255L, 1L)))
    out <- tryCatch(rws_unserialize(with_digest(damaged)), rws_error = identity)
    refused <- refused + inherits(out, "rws_error")
    expect_true(inherits(out, "rws_error") || is.list(out))
  }
  expect_gt(refused, 100L)
})
