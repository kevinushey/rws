# The coder of the columns of a table (src/rws-tablecodec.c), through
# experimental mode with the coder made to take every table that it can: what
# it is given comes back, whatever the kinds of the columns, their values
# and the order of the rows; and bytes that are not what it wrote are
# refused or read as some other table, and nothing more.
#
# Planning a table takes a second or so even for the fewest rows that are
# coded, so the tables here are small and few.
source("fixtures/experimental/values.R", local = TRUE)

scope_table_test <- function(frame = parent.frame()) {
  scope_envvars(
    c(compression_switches, "RWS_TABLES", "RWS_BYTE_MODEL"),
    RWS_TABLES = "1",
    RWS_BYTE_MODEL = "0",
    frame = frame
  )
}

same_values <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
}

# The fewest rows that are coded: see RWS_TABLE_MIN_ROWS.
min_rows <- 4096L

# Whether the columns of 'd' were coded together and come back as they were.
coded_and_back <- function(d) {
  bytes <- rws_serialize(d, "experimental")
  has_feature(bytes, "tables") && same_values(rws_unserialize(bytes), d)
}

rows_of <- function(values, n = min_rows) values[sample.int(length(values), n, TRUE)]

with_missing <- function(x, share = 0.1) {
  x[sample.int(length(x), ceiling(share * length(x)))] <- NA
  x
}

# Has the coder give up on a table once it has computed 'plan' units to
# code it or 'decode' to read it, where it would not anyway; zero for the
# limits that it has. Returns the two as they were.
table_work <- function(plan = 0, decode = 0) .Call(rws:::r_rws_table_test_work, plan, decode)

# What a reader makes of 'bytes' with the byte at 'at' set to 'value': what
# it says is wrong with them, or "read".
changed_outcome <- function(bytes, at, value) {
  bytes[[at]] <- as.raw(value)
  read_outcome(redigest(bytes))
}

# What a reader makes of 'bytes': what it says is wrong with them, or "read".
read_outcome <- function(bytes) {
  out <- tryCatch(rws_unserialize(bytes), rws_corrupt_error = conditionMessage)
  if (is.character(out))
    sub("^.*[(](.*)[)]$", "\\1", out)
  else
    "read"
}

# Where the head of the first coded table of 'bytes' starts: after the
# marker that stands where the length of the list would.
table_marker <- as.raw(c(234, rep(255, 8), 1))
table_head <- function(bytes) {
  starts <- which(bytes == table_marker[[1L]])
  starts <- starts[vapply(starts, function(at) identical(bytes[at + 0:9], table_marker), NA)]
  starts[[1L]] + 10L
}

# The stream of a list without attributes that has the coded table of
# 'bytes', two columns of numbers of 'n' rows: the head of the table, its
# coded bytes, and then 'elements', which are the length of the list and
# what it holds.
coded_list_stream <- function(bytes, n, elements) {
  blocks <- written_blocks(bytes)
  largest <- which.max(blocks$written)
  end <- length(file_header(bytes)) + sum(blocks$written[seq_len(largest)])
  coded <- bytes[seq(blocks$payload[[largest]], end)]
  data <- c(
    as.raw(17L), table_marker, varints(n), as.raw(c(2, 0, 0, 0, 0)), varints(length(coded)), coded,
    elements, as.raw(31L)
  )
  with_digest(c(file_header(bytes), varints(length(data)), as.raw(0), data))
}

# A vector of integers that is a column of a coded table: the marker
# stands where its length would, and then which column it is.
coded_integers <- function(index) c(as.raw(12L), table_marker, as.raw(index))

# Where the two columns of the coded table of 'bytes' say which of its
# columns they are, after the coded bytes: the bytes that are refused as
# columns when they name one past the last.
column_references <- function(bytes) {
  blocks <- written_blocks(bytes)
  largest <- which.max(blocks$written)
  end <- length(file_header(bytes)) + sum(blocks$written[seq_len(largest)])
  after <- seq(end + 1L, length(bytes))
  candidates <- after[bytes[after] %in% as.raw(0:1)]
  outcomes <- vapply(candidates, function(at) changed_outcome(bytes, at, 2L), "")
  candidates[outcomes == "invalid coded column"]
}

# A stream that ends with the head of a coded table of so many rows and
# columns whose coded bytes are said to be 'size': the header of 'bytes'
# and the start of its table, with nothing after the head.
table_head_stream <- function(bytes, rows, columns, size) {
  head <- table_head(bytes)
  data <- c(
    bytes[head - 11L], table_marker,
    varints(rows), varints(columns), rep(as.raw(c(0, 0)), columns), varints(size)
  )
  with_digest(c(file_header(bytes), varints(length(data)), as.raw(0), data))
}

test_that("columns of every kind come back, with missing values in each", {
  scope_table_test()
  set.seed(81)
  n <- min_rows
  d <- data.frame(
    int = with_missing(sample.int(500L, n, TRUE) - 100L),
    lgl = with_missing(sample(c(TRUE, FALSE), n, TRUE)),
    fct = with_missing(factor(rows_of(letters), levels = c(letters, "unused"))),
    whole = with_missing(as.numeric(sample.int(100000L, n, TRUE))),
    date = with_missing(as.Date("2013-01-01") + sort(sample.int(365L, n, TRUE))),
    time = with_missing(as.POSIXct("2013-01-01", tz = "UTC") + 60 * sort(sample.int(500000L, n, TRUE))),
    chr = with_missing(rows_of(c(state.name, "", "caf\u00e9"))),
    stringsAsFactors = FALSE
  )
  expect_true(coded_and_back(d))

  # nothing missing, and nearly everything
  whole <- lapply(d, function(x) {
    x[is.na(x)] <- x[!is.na(x)][[1L]]
    x
  })
  expect_true(coded_and_back(as.data.frame(whole, stringsAsFactors = FALSE)))
  sparse <- as.data.frame(lapply(d, with_missing, share = 0.97), stringsAsFactors = FALSE)
  expect_true(coded_and_back(sparse))
})

test_that("columns of one value and columns of none come back", {
  scope_table_test()
  set.seed(82)
  n <- min_rows
  constant <- data.frame(
    int = rep(7L, n),
    lgl = rep(TRUE, n),
    fct = factor(rep("b", n), levels = c("a", "b")),
    whole = rep(-3, n),
    date = rep(as.Date("2020-02-29"), n),
    chr = rep("same", n),
    stringsAsFactors = FALSE
  )
  expect_true(coded_and_back(constant))

  missing <- data.frame(
    int = rep(NA_integer_, n),
    lgl = rep(NA, n),
    fct = factor(rep(NA_character_, n), levels = c("a", "b")),
    whole = rep(NA_real_, n),
    chr = rep(NA_character_, n),
    stringsAsFactors = FALSE
  )
  expect_true(coded_and_back(missing))

  # among columns that have something to say
  mixed <- cbind(constant[c("int", "chr")], missing[c("whole", "fct")], id = sample.int(n), key = rows_of(1:9))
  expect_true(coded_and_back(mixed))
  expect_true(coded_and_back(data.frame(zero = integer(n))))
})

test_that("label sets from one label to more than there are rows come back", {
  scope_table_test()
  set.seed(83)
  n <- min_rows
  words <- sprintf("w%05d", 1:6000)
  d <- data.frame(
    one = factor(rep("only", n)),
    two = rows_of(c("yes", "no")),
    few = factor(rows_of(month.name), levels = month.name),
    many = rows_of(words[1:3000]),
    # more levels than rows, most of them never used
    wide = factor(rows_of(words[c(1:40, 5990:6000)]), levels = words),
    # nearly every row a label of its own
    own = sprintf("row %d", sample.int(n)),
    # labels that keep to the value of another column
    part = rows_of(1:12),
    stringsAsFactors = FALSE
  )
  d$kept <- sprintf("%02d-%03d", d$part, sample.int(40L, n, TRUE)^2 %/% 40L)
  expect_true(coded_and_back(d))
})

test_that("numbers far from zero and far apart come back", {
  scope_table_test()
  set.seed(84)
  n <- min_rows
  big <- .Machine$integer.max
  d <- data.frame(
    # within 32 bits of each other, far from zero
    offset = 2^52 + sample.int(100000L, n, TRUE),
    below = -2^53 + sample.int(1000L, n, TRUE) - 1,
    # too far apart for that: a few values, and thousands
    ends = rows_of(c(2^53, -2^53, 0, 1, NA)),
    spread = with_missing(round(runif(n, -2^52, 2^52))),
    # integers at both ends of their range
    int_ends = rows_of(c(big, -big, 0L, NA)),
    int_top = big - sample.int(1000L, n, TRUE),
    int_bottom = -big + sample.int(1000L, n, TRUE),
    seconds = as.POSIXct("1970-01-01", tz = "UTC") + round(runif(n, -1e15, 1e15))
  )
  expect_true(coded_and_back(d))
})

test_that("a coded number that the vector it is read for cannot hold is refused", {
  scope_table_test()
  set.seed(96)
  n <- min_rows
  # Whole numbers that are no integers, in a column of doubles: read for
  # the integers before them, the first would be cut short and the second
  # come out as a missing value. Each column names the other, so that
  # neither is asked for twice.
  for (far in c(2^53, -2^31)) {
    d <- data.frame(count = sample.int(1440L, n, TRUE) - 1L, far = rows_of(c(far, 0, 1, 2)))
    bytes <- rws_serialize(d, "experimental")
    expect_true(same_values(rws_unserialize(redigest(bytes)), d))
    references <- column_references(bytes)
    expect_identical(bytes[references], as.raw(0:1))
    swapped <- replace(bytes, references, as.raw(1:0))
    expect_identical(read_outcome(redigest(swapped)), "invalid coded column")
  }

  # Codes that start at one, as those of a factor do: the largest whole
  # number that a double holds for certain would be one more.
  d <- data.frame(count = sample.int(1440L, n, TRUE) - 1L, far = rows_of(c(2^53, 0, 1, 2)))
  bytes <- rws_serialize(d, "experimental")
  head <- table_head(bytes)
  expect_identical(bytes[head + 0:6], c(varints(n), as.raw(c(2, 0, 0, 0, 0))))
  expect_identical(changed_outcome(bytes, head + 6L, 1L), "invalid coded column")
})

test_that("sorted and shuffled rows, ties and repeated rows come back", {
  scope_table_test()
  set.seed(85)
  n <- min_rows
  d <- data.frame(
    group = sort(rows_of(1:60)),
    day = as.Date("2013-01-01") + rows_of(0:6),
    minute = sample.int(1440L, n, TRUE) - 1L,
    kind = rows_of(c("a", "b", "c", NA)),
    amount = round(rnorm(n, 100, 30)),
    stringsAsFactors = FALSE
  )
  d$hhmm <- d$minute %/% 60L * 100L + d$minute %% 60L
  sorted <- d[order(d$group, d$day, d$minute), ]
  rownames(sorted) <- NULL
  expect_true(coded_and_back(sorted))

  shuffled <- sorted[sample.int(n), ]
  rownames(shuffled) <- NULL
  expect_true(coded_and_back(shuffled))

  # sorted by a key with heavy ties, shuffled within them
  ties <- sorted[order(sorted$day, runif(n)), ]
  rownames(ties) <- NULL
  expect_true(coded_and_back(ties))

  # a few rows over and over, and one row only
  again <- sorted[rows_of(1:37), ]
  rownames(again) <- NULL
  expect_true(coded_and_back(again))
  one <- sorted[rep(1L, n), ]
  rownames(one) <- NULL
  expect_true(coded_and_back(one))
})

test_that("columns that are made of other columns come back", {
  scope_table_test()
  set.seed(86)
  n <- min_rows
  date <- as.Date("2011-11-11") + sort(sample.int(1500L, n, TRUE))
  lt <- as.POSIXlt(date)
  minute <- sample.int(1440L, n, TRUE) - 1L
  delay <- with_missing(as.integer(round(rexp(n, 1 / 20))) - 5L)
  d <- data.frame(
    date = date,
    year = lt$year + 1900L,
    month = lt$mon + 1L,
    day = lt$mday,
    planned = minute %/% 60L * 100L + minute %% 60L,
    delay = delay,
    hour = minute %/% 60L,
    part = minute %% 60L,
    a = sample.int(1000L, n, TRUE),
    b = sample.int(50L, n, TRUE)
  )
  actual <- (minute + delay) %% 1440L
  d$actual <- actual %/% 60L * 100L + actual %% 60L
  d$sum <- d$a + d$b
  d$scaled <- 100 * d$a + 3 * d$b - 7
  d$stamp <- as.POSIXct("2011-11-11", tz = "UTC") + 86400 * as.numeric(date - date[[1L]]) + 60 * minute
  expect_true(coded_and_back(d))
})

test_that("a change of offset leaves just two values to code for an hourly timestamp", {
  scope_table_test()
  set.seed(143)
  d <- data.frame(
    day = sample(0:364, min_rows, TRUE),
    hour = sample(0:23, min_rows, TRUE)
  )
  before <- rws_serialize(d, "experimental")
  d$seconds <- 86400 * d$day + 3600 * d$hour + 3600 * (d$day > 90 & d$day < 300)
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), d))
  # A fit off by even one second per day leaves about 3,200 bytes.
  expect_lt(length(bytes), length(before) + 750L)
})

test_that("a steady group mean leaves room for a late outlier", {
  scope_table_test()
  set.seed(145)
  n <- 160000L
  meter <- sample.int(12L, n, TRUE)
  # Two levels around each meter's usual reading. The range has to
  # include even a value past the rows that the planner tries.
  value <- 200L * meter + sample.int(32L, n, TRUE) + sample(c(-40L, 40L), n, TRUE)
  value[[n]] <- 10000L
  d <- data.frame(meter, value)
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), d))
  # About 197,200 bytes when the mean follows the recent readings.
  expect_lt(length(bytes), 196000L)
})

test_that("a table of many columns and the fewest rows comes back", {
  scope_table_test()
  set.seed(87)
  n <- min_rows
  # planning takes longer than in proportion to the columns: 64 take a minute
  columns <- lapply(1:16, function(j) {
    switch(
      j %% 4L + 1L,
      sample.int(j + 1L, n, TRUE),
      rows_of(c(letters[1:(j %% 20L + 1L)], NA)),
      as.numeric(cumsum(sample.int(3L, n, TRUE))),
      sample(c(TRUE, FALSE, NA), n, TRUE)
    )
  })
  names(columns) <- sprintf("c%02d", seq_along(columns))
  expect_true(coded_and_back(as.data.frame(columns, stringsAsFactors = FALSE)))
})

test_that("a table that would take too long to plan is written without the coder", {
  scope_table_test()
  set.seed(89)
  n <- 20000L
  d <- as.data.frame(matrix(sample.int(9L, n * 250L, TRUE), n))
  bytes <- rws_serialize(d, "experimental")
  expect_false(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), d))
})

test_that("a table that takes more work than it may is written without the coder, and refused by a reader", {
  scope_table_test()
  on.exit(table_work(), add = TRUE)
  set.seed(98)
  n <- min_rows
  d <- data.frame(
    group = rows_of(1:40),
    minute = sample.int(1440L, n, TRUE) - 1L,
    kind = rows_of(c("a", "b", NA)),
    stringsAsFactors = FALSE
  )
  d$both <- d$minute * 2L + d$group
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))

  # a plan that stops part of the way, and one that stops at once
  for (work in c(1e6, 1)) {
    table_work(plan = work)
    apart <- rws_serialize(d, "experimental")
    expect_false(has_feature(apart, "tables"))
    expect_true(same_values(rws_unserialize(apart), d))
  }

  # A reader that may do less than the plan asks of it. A writer reads
  # what it coded as a reader will, and so declines as well.
  table_work(decode = 1e4)
  expect_identical(read_outcome(bytes), "invalid coded table")
  expect_false(has_feature(rws_serialize(d, "experimental"), "tables"))

  expect_identical(table_work(), c(0, 1e4))
  expect_true(same_values(rws_unserialize(bytes), d))
  expect_identical(rws_serialize(d, "experimental"), bytes)
})

test_that("a column with the numbers of an earlier one is left for the writer to refer to that one", {
  scope_table_test()
  set.seed(99)
  n <- min_rows
  # numbers far apart, which a table has a dictionary for
  shared <- data.frame(group = rows_of(1:40), far = round(runif(n, -2^50, 2^50)), flag = rows_of(c(TRUE, FALSE)))
  shared$again <- shared$far
  copied <- shared
  copied$again <- shared$far + 0
  copied$flagged <- as.logical(shared$flag + 0L)

  bytes <- rws_serialize(copied, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(bytes), copied))
  shared$flagged <- shared$flag
  expect_lt(length(bytes), length(rws_serialize(shared, "experimental")) + 64L)
})

# The file was written once, on one platform: see
# tools/write-tablecodec-fixture.R. A reader on any other has to make the
# same table of it, which is what the integers-only models are for.
test_that("a table coded elsewhere is read the same here", {
  file <- file.path("fixtures", "experimental", "flights.rws")
  expected <- read.delim(file.path("fixtures", "experimental", "flights.tsv"), stringsAsFactors = FALSE)
  bytes <- readBin(file, "raw", file.size(file))
  expect_true(has_feature(bytes, "tables"))
  expect_false(has_feature(bytes, "byte_model"))

  d <- rws_unserialize(bytes)
  expect_identical(class(d), "data.frame")
  expect_identical(names(d), expected$column)
  expect_identical(unname(vapply(d, typeof, "")), expected$type)
  expect_identical(unname(vapply(d, length, 0L)), expected$rows)
  expect_identical(unname(vapply(d, column_checksum, 0)), as.numeric(expected$checksum))
})

test_that("the checksum of the fixture tells a missing value from a number, and values by their places", {
  x <- c(5, NA, -7, 3, as.numeric(1:600))
  expect_false(column_checksum(x) == column_checksum(replace(x, 2L, -7)))
  expect_false(column_checksum(x) == column_checksum(replace(x, 2L, 0)))
  # the weights of the places used to repeat after 251
  swapped <- replace(x, c(10L, 261L), x[c(261L, 10L)])
  expect_false(column_checksum(x) == column_checksum(swapped))

  words <- c("ab", NA, "ba", "", "a", "b")
  expect_false(column_checksum(words) == column_checksum(replace(words, 2L, "")))
  expect_false(column_checksum(words) == column_checksum(words[c(3L, 2L, 1L, 4:6)]))
  expect_false(column_checksum(words) == column_checksum(replace(words, 5:6, c("b", "a"))))
  expect_identical(column_checksum(words), column_checksum(words))
})

test_that("a column that names another column of its table than its own is refused", {
  scope_table_test()
  set.seed(90)
  n <- min_rows
  d <- data.frame(
    group = sort(rows_of(1:40)),
    minute = sample.int(1440L, n, TRUE) - 1L,
    kind = rows_of(c("a", "b", "c", NA)),
    stringsAsFactors = FALSE
  )
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))
  expect_true(same_values(rws_unserialize(redigest(bytes)), d))

  # here one of the integer columns, and then the strings
  references <- column_references(bytes)
  expect_identical(bytes[references], as.raw(0:1))

  # integers that name the column of strings, and strings that name the
  # column that the integers took
  expect_identical(changed_outcome(bytes, references[[1L]], 1L), "invalid coded column")
  expect_identical(changed_outcome(bytes, references[[2L]], 0L), "invalid coded column")

  # Each column named once, and the head no longer says that the second
  # of the two, with its three labels, is one of strings.
  head <- table_head(bytes)
  flags <- head + length(varints(n)) + 4L
  expect_identical(bytes[flags - 1:0], as.raw(c(3L, 2L)))
  expect_identical(changed_outcome(bytes, flags, 0L), "invalid coded column")
})

test_that("a coded column is given to the list that the table is of, and to no list inside it", {
  scope_table_test()
  set.seed(94)
  n <- min_rows
  d <- data.frame(a = sample.int(40L, n, TRUE), b = sample.int(1440L, n, TRUE))
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))

  # the two columns as the elements of the list, and then the second
  # inside a list of its own
  first <- coded_integers(0L)
  second <- coded_integers(1L)
  stream <- coded_list_stream(bytes, n, c(as.raw(2L), first, second))
  expect_true(same_values(rws_unserialize(stream), unname(as.list(d))))
  stream <- coded_list_stream(bytes, n, c(as.raw(2L), first, as.raw(c(17L, 1L)), second))
  expect_identical(read_outcome(stream), "unexpected coded column")
})

test_that("a coded column is given out once", {
  scope_table_test()
  set.seed(93)
  n <- min_rows
  d <- data.frame(a = sample.int(1440L, n, TRUE) - 1L, b = sample.int(900L, n, TRUE))
  bytes <- rws_serialize(d, "experimental")
  expect_true(same_values(rws_unserialize(redigest(bytes)), d))
  references <- column_references(bytes)
  expect_identical(bytes[references], as.raw(0:1))

  # Both columns are integers, so either could be read as the other:
  # what refuses the second is that its column is gone by then.
  expect_identical(changed_outcome(bytes, references[[2L]], 0L), "invalid coded column")
  expect_identical(changed_outcome(bytes, references[[1L]], 1L), "invalid coded column")
})

test_that("a column of a coded table has the flags that a writer sets and no other", {
  scope_table_test()
  set.seed(90)
  n <- min_rows
  d <- data.frame(
    group = sort(rows_of(1:40)),
    minute = sample.int(1440L, n, TRUE) - 1L,
    kind = rows_of(c("a", "b", "c", NA)),
    stringsAsFactors = FALSE
  )
  bytes <- rws_serialize(d, "experimental")
  expect_true(same_values(rws_unserialize(redigest(bytes)), d))

  # The head of a table is in a block of its own, before the coded bytes:
  # a marker, then the rows, the columns that are coded, and for each of
  # those its labels and its flags. Here an integer column that has
  # neither, and the strings, which have three labels and the flag of
  # strings.
  head <- table_head(bytes)
  expect_identical(bytes[head + 0:6], c(varints(n), as.raw(c(2, 0, 0, 3, 2))))
  flags <- head + c(4L, 6L)

  # a flag that there is none of, on either column
  expect_identical(changed_outcome(bytes, flags[[1L]], 4L), "invalid coded table")
  expect_identical(changed_outcome(bytes, flags[[2L]], 2L + 128L), "invalid coded table")
  # and strings whose codes start at one, as only those of a factor do
  expect_identical(changed_outcome(bytes, flags[[2L]], 3L), "invalid coded table")

  # fewer labels than the codes of the strings name, and none at all,
  # which only a column of nothing but missing strings has
  labels <- head + 5L
  expect_identical(changed_outcome(bytes, labels, 2L), "invalid coded table")
  expect_identical(changed_outcome(bytes, labels, 0L), "invalid coded table")
})

test_that("a table of more cells than a reader takes, or of more than its bytes can hold, is refused", {
  scope_table_test()
  set.seed(90)
  n <- min_rows
  d <- data.frame(group = sort(rows_of(1:40)), minute = sample.int(1440L, n, TRUE) - 1L)
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))

  # a head that a reader takes: it goes on to the coded bytes, and there
  # are none
  expect_false(read_outcome(table_head_stream(bytes, n, 3L, 6000L)) %in% c("invalid coded table", "read"))

  # the most rows with more columns than leave 2^26 cells, and with as
  # many as do
  expect_identical(read_outcome(table_head_stream(bytes, 2^24, 5L, 2^20)), "invalid coded table")
  expect_false(read_outcome(table_head_stream(bytes, 2^24, 4L, 2^20)) %in% c("invalid coded table", "read"))

  # columns of eight bytes a value from one coded byte, from none, and
  # from more bytes than the stream has
  expect_identical(read_outcome(table_head_stream(bytes, n, 3L, 1L)), "invalid coded table")
  expect_identical(read_outcome(table_head_stream(bytes, n, 3L, 0L)), "invalid coded table")
  expect_identical(read_outcome(table_head_stream(bytes, n, 3L, 2^30)), "invalid coded table")

  # fewer rows than are coded, and no column
  expect_identical(read_outcome(table_head_stream(bytes, n - 1L, 3L, 6000L)), "invalid coded table")
  expect_identical(read_outcome(table_head_stream(bytes, n, 0L, 6000L)), "invalid coded table")
})

test_that("a time that is a sum comes back when what was added follows from another column", {
  scope_table_test()
  set.seed(91)
  n <- 8000L
  day <- sample.int(30L, n, TRUE)
  planned <- sample(300:1380, n, TRUE)
  delay <- sample(-20:400, n, TRUE)
  actual <- (planned + delay) %% 1440L
  rows <- order(day, actual)
  delay <- delay[rows]
  # The delay is a column less 300, and is missing in some rows. The rows
  # are in the order of the time that it is added to, so it would be
  # coded ahead of the others: it has to wait for the column it is made
  # of, since only a column of its own has a mask for its missing values.
  shifted <- delay + 300L
  delay[sample.int(n, 40L)] <- NA
  d <- data.frame(
    day = day[rows],
    planned = planned[rows] %/% 60L * 100L + planned[rows] %% 60L,
    actual = actual[rows] %/% 60L * 100L + actual[rows] %% 60L,
    delay = delay,
    shifted = shifted,
    label = sample(letters[1:5], n, TRUE),
    stringsAsFactors = FALSE
  )
  expect_true(coded_and_back(d))

  # Without that column the delay is one of its own. What is coded where
  # the sum is missing then waits for the planned time, which the order
  # of the rows does not bring with it.
  expect_true(coded_and_back(d[c("day", "planned", "actual", "delay", "label")]))
})

test_that("a time that is a sum comes back when the sum would give what was added", {
  scope_table_test()
  set.seed(92)
  # Every delay at every planned time of one hour, and one time that is
  # missing. The sum of the two is then a column of the planner's own
  # with every value: the delay follows from it exactly, as it does from
  # the delay, and only one of the two can be made from the other.
  grid <- expand.grid(planned = 600L + 0:59, delay = 0:499)
  actual <- grid$planned + grid$delay
  d <- data.frame(
    planned = grid$planned %/% 60L * 100L + grid$planned %% 60L,
    delay = grid$delay,
    actual = actual %/% 60L * 100L + actual %% 60L
  )
  d$actual[[777L]] <- NA
  d <- d[sample.int(nrow(d)), ]
  rownames(d) <- NULL
  expect_true(coded_and_back(d))
})

test_that("a table of days comes back when its date is also seven times a column and a little", {
  scope_table_test()
  set.seed(92)
  days <- 1024L
  date <- rep(as.Date("2015-01-01") + seq_len(days) - 1L, each = 4L)
  lt <- as.POSIXlt(date)
  # The date that the planner makes of the year, the month and the day
  # is the week times seven and the day of the week. It is the grouping
  # of the rows that writes it, so nothing else may.
  d <- data.frame(
    year = lt$year + 1900L,
    month = lt$mon + 1L,
    day = lt$mday,
    week = as.integer(unclass(date)) %/% 7L,
    site = rep(c("north", "south", "east", "west"), days),
    count = sample.int(500L, length(date), TRUE),
    stringsAsFactors = FALSE
  )
  expect_true(coded_and_back(d))
})

test_that("bytes that the coder did not write are refused or read as another table", {
  scope_table_test()
  set.seed(88)
  n <- min_rows
  d <- data.frame(
    group = sort(rows_of(1:40)),
    minute = sample.int(1440L, n, TRUE) - 1L,
    kind = rows_of(c("a", "b", "c", NA)),
    amount = with_missing(round(rnorm(n, 100, 30))),
    wide = rows_of(c(2^53, -2^53, 0, 1)),
    stringsAsFactors = FALSE
  )
  bytes <- rws_serialize(d, "experimental")
  expect_true(has_feature(bytes, "tables"))

  # the coded bytes are most of the file, and their plan is at their head
  blocks <- written_blocks(bytes)
  largest <- which.max(blocks$written)
  end <- length(file_header(bytes)) + sum(blocks$written[seq_len(largest)])
  coded <- seq(blocks$payload[[largest]], end)
  expect_gt(length(coded), 2000L)

  outcome <- function(changed) {
    out <- tryCatch(rws_unserialize(redigest(changed)), error = identity)
    if (inherits(out, "rws_error"))
      "refused"
    else if (inherits(out, "error"))
      conditionMessage(out)
    else if (is.data.frame(out) && nrow(out) == n)
      "read"
    else
      "something else"
  }

  outcomes <- character()
  for (i in 1:150) {
    changed <- bytes
    # one case in two near the head, where the plan is
    at <- if (i %% 2L) coded[[sample.int(64L, 1L)]] else coded[[sample.int(length(coded), 1L)]]
    how <- i %% 3L
    if (how == 0L)
      changed[[at]] <- xor(changed[[at]], as.raw(2^sample(0:7, 1L)))
    else if (how == 1L)
      changed[[at]] <- as.raw(sample.int(256L, 1L) - 1L)
    else {
      run <- at + 0:min(15L, coded[[length(coded)]] - at)
      changed[run] <- as.raw(sample.int(256L, length(run), TRUE) - 1L)
    }
    outcomes[[i]] <- outcome(changed)
  }
  expect_true(all(outcomes %in% c("refused", "read")))
  expect_gt(sum(outcomes == "refused"), 30L)

  # the first byte is one that every coder writes as zero, and nothing
  # that is decoded depends on it
  changed <- bytes
  expect_identical(changed[[coded[[1L]]]], as.raw(0L))
  changed[[coded[[1L]]]] <- as.raw(1L)
  expect_identical(outcome(changed), "refused")

  # and the last is all that a decoder still holds when it has read the
  # others, which is nothing if a coder wrote them: one more changes no
  # value that is decoded
  changed <- bytes
  last <- coded[[length(coded)]]
  expect_lt(as.integer(changed[[last]]), 255L)
  changed[[last]] <- as.raw(as.integer(changed[[last]]) + 1L)
  expect_identical(outcome(changed), "refused")

  # nothing but zeros, and nothing but ones
  for (fill in as.raw(c(0L, 255L))) {
    changed <- bytes
    changed[coded] <- fill
    expect_true(outcome(changed) %in% c("refused", "read"))
  }
})
