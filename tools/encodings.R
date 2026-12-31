# Measure what each optional encoding saves: see vignettes/encodings.Rmd.
#
# From the repository root, after installing the working tree:
#
#   Rscript tools/encodings.R [results.csv]
#
# Each case compares two in-memory writes of one input. The first turns
# the encoding off with its switch, or writes in a mode that skips it. The
# second uses the mode's defaults or explicitly opts in. Times are the
# minimum of several runs in milliseconds. The changed column compares
# the bytes even when sizes match. Installs bench where missing: see
# tools/packages.R.
#
# An input that does not come back as it was written stops the run, and is
# saved in the working directory: see tools/round-trip.R.

library(rws)

source(file.path("tools", "round-trip.R"))
source(file.path("tools", "packages.R"))
install_missing("bench")

if (any(startsWith(names(Sys.getenv()), "RWS_")))
  stop("unset the RWS_ environment variables before measuring")

runs <- 7L
args <- commandArgs(trailingOnly = TRUE)
output <- if (length(args) > 0) args[[1]] else NA_character_

serialize_with <- function(x, mode, switches) {
  if (length(switches) > 0) {
    do.call(Sys.setenv, as.list(switches))
    on.exit(Sys.unsetenv(names(switches)))
  }

  rws_serialize(x, compress = mode)
}

# The fastest of 'runs' writes, or reads when 'bytes' is given, in ms.
time_ms <- function(x, mode, switches, bytes = NULL) {
  best <- Inf
  for (i in seq_len(runs)) {
    start <- bench::hires_time()
    if (is.null(bytes))
      serialize_with(x, mode, switches)
    else
      rws_unserialize(bytes)
    best <- min(best, bench::hires_time() - start)
  }
  best * 1000
}

same_bits <- function(x, y) {
  identical(x, y, num.eq = FALSE, single.NA = FALSE)
}

# Stop unless 'bytes', written in 'mode' with 'switches', read back as 'x'.
# The mode and the switches go into the label, which is all that the saved
# file says of how to write the bytes again: cases share names.
stop_unless_same <- function(label, x, bytes, mode, switches) {
  report <- check_round_trip(
    paste(c(label, mode, sprintf("%s=%s", names(switches), unlist(switches))), collapse = " "),
    x,
    bytes,
    write = function() serialize_with(x, mode, switches),
    read = rws_unserialize,
    same = same_bits
  )
  if (!is.null(report))
    stop(report, call. = FALSE)
}

# The first write turns the encoding off, either with its switch or by
# writing in the baseline mode. The 'extra' switches apply to both
# writes, except for the switch under test, which can opt in on the second.
measure <- function(case, x) {
  before <- case$extra
  if (!is.na(case$switch))
    before[[case$switch]] <- "0"

  off <- serialize_with(x, case$baseline, before)
  on <- serialize_with(x, case$mode, case$extra)
  stop_unless_same(paste(case$name, "off"), x, off, case$baseline, before)
  stop_unless_same(paste(case$name, "on"), x, on, case$mode, case$extra)

  data.frame(
    encoding = case$name,
    switch = case$switch,
    baseline = case$baseline,
    mode = case$mode,
    extra = paste(names(case$extra), case$extra, sep = "=", collapse = " "),
    input = case$input,
    bytes_off = length(off),
    bytes_on = length(on),
    saved = 1 - length(on) / length(off),
    changed = !identical(on, off),
    save_off = time_ms(x, case$baseline, before),
    save_on = time_ms(x, case$mode, case$extra),
    load_off = time_ms(bytes = off),
    load_on = time_ms(bytes = on)
  )
}

# Inputs --------------------------------------------------------------------

n <- 200000L
inputs <- list()

set.seed(1)
inputs$meter <- cumsum(sample(0:5, n, replace = TRUE))

set.seed(2)
hours <- sample(0:8759, n, replace = TRUE)
inputs$hourly <- 1704067200 + hours * 3600

# Column difference predicts the older of the two most recent columns
# minus the newer, so the actual time comes first, and all three share a
# unit. In random order and in whole minutes, the times themselves leave
# adjacent values and a stride nothing to find.
set.seed(3)
scheduled <- sample(0:(365 * 1440), n, replace = TRUE)
actual <- scheduled + pmax(-10, round(rexp(n, 1 / 15)) - 5)
inputs$departures <- data.frame(
  actual = actual,
  scheduled = scheduled,
  delay = actual - scheduled
)

set.seed(4)
inputs$timestamps <- 1.7e9 + cumsum(rexp(n, 10))

# What a float32 array holds of temperatures in hundredths of a degree.
set.seed(21)
inputs$float32 <- readBin(
  writeBin(round(280 + cumsum(rnorm(n, 0, 0.3)), 2), raw(), size = 4L),
  "double",
  n,
  size = 4L
)

# The same on a grid with time first: 40 six-hourly steps that swing by
# several degrees, at 5,000 places a few hundredths apart.
set.seed(22)
grid <- outer(
  outer(28000 + round(500 * sin(2 * pi * (1:40) / 4)), 3 * 1:100, "+"),
  10 * 1:50,
  "+"
)
grid <- (as.vector(grid) + sample(-2:2, length(grid), replace = TRUE)) / 100
inputs$float32_grid <- array(
  readBin(writeBin(grid, raw(), size = 4L), "double", length(grid), size = 4L),
  c(40L, 100L, 50L)
)

# Tenths of a degree on a grid with time last. At about half of the 40
# steps, each float is the one nearest a number 2^-12 short of its tenth,
# as in NCEP's air.sig995.2023.nc (#776).
set.seed(776)
tenths <- outer(
  outer(3 * 1:100, 10 * 1:50, "+"),
  2800 + round(50 * sin(2 * pi * (1:40) / 4)),
  "+"
)
tenths <- as.vector(tenths) + sample(-2:2, length(tenths), replace = TRUE)
short <- rep(sample(c(0, 2^-12), 40L, replace = TRUE), each = 5000L)
inputs$float32_tenths <- array(
  readBin(writeBin((tenths - short) / 10, raw(), size = 4L), "double", length(tenths), size = 4L),
  c(100L, 50L, 40L)
)

set.seed(5)
inputs$thirds <- sample.int(10000L, n, replace = TRUE) / 3

set.seed(6)
inputs$significant <- signif(rlnorm(n, 0, 4), 3)

set.seed(7)
inputs$palette <- sample(rnorm(1000), n, replace = TRUE)

set.seed(9)
counts <- sample(0:15, n, replace = TRUE)
counts[sample(n, 400)] <- sample.int(1e9, 400)
inputs$counts <- counts

set.seed(503)
inputs$dominant <- numeric(n)
inputs$dominant[sample.int(n, n / 20)] <- rnorm(n / 20)

set.seed(1)
inputs$runs <- rep(rnorm(10000), times = sample(5:20, 10000, replace = TRUE))

set.seed(11)
missing <- runif(1e5) < 0.2
inputs$masked <- replicate(
  10,
  replace(rnorm(1e5), missing, NA_real_),
  simplify = FALSE
)
inputs$masked_logical <- replicate(
  10,
  replace(runif(1e5) < 0.5, missing, NA),
  simplify = FALSE
)

set.seed(13)
length_mm <- sample(3000:9000, n, replace = TRUE)
inputs$linear <- data.frame(
  length = length_mm,
  width = as.integer(length_mm * 1.01) + sample(-20:20, n, replace = TRUE)
)

set.seed(14)
minutes <- sort(sample(0:1439, n, replace = TRUE))
departed <- pmin(1439L, minutes + sample(0:30, n, replace = TRUE))
hhmm <- function(m) as.integer((m %/% 60) * 100 + m %% 60)
inputs$clock <- data.frame(
  scheduled = hhmm(minutes),
  departed = hhmm(departed),
  delay = departed - minutes
)

set.seed(15)
celsius <- round(rnorm(n, 15, 8), 1)
inputs$derived <- data.frame(celsius = celsius, fahrenheit = celsius * 1.8 + 32)

set.seed(1)
original <- rnorm(n)
cleaned <- replace(original, sample.int(n, n / 100L), NA_real_)
inputs$changes <- list(original = original, cleaned = cleaned)

# A change from baseline, which nobody computed for the baseline itself.
set.seed(16)
value <- replace(rnorm(n), sample.int(n, n / 20L), NA_real_)
baseline <- replace(rnorm(n), sample.int(n, n / 50L), NA_real_)
difference <- value - baseline
difference[is.na(difference) | runif(n) < 0.1] <- NA_real_
inputs$change <- data.frame(value, baseline, difference)

# Daily returns, from the closing prices of ten stocks.
set.seed(689)
closing <- round(50 * exp(apply(matrix(rnorm(n, 0, 0.01), ncol = 10L), 2L, cumsum)), 2)
inputs$returns <- list(prices = closing, returns = diff(log(closing)))

# lm.fit() computes the fitted values as y - residuals.
set.seed(17)
x <- rnorm(n)
y <- 2 * x + rnorm(n)
fit <- lm.fit(cbind(1, x), y)
inputs$sums <- list(y = y, residuals = fit$residuals, fitted = fit$fitted.values)

# A batting average is hits over at bats.
set.seed(463)
at_bats <- rpois(n, 150) + 1L
hits <- rbinom(n, at_bats, 0.26)
inputs$quotients <- data.frame(hits = hits, at_bats = at_bats, average = hits / at_bats)

# sweep() subtracts the mean of each cell from every layer of a grid.
set.seed(458)
grid <- array(round(rnorm(73 * 144 * 20, 280, 15), 2), c(73, 144, 20))
inputs$recycled <- list(grid = grid, anomaly = sweep(grid, c(1, 2), apply(grid, c(1, 2), mean)))

set.seed(16)
plane <- sample.int(5000L, n, replace = TRUE)
inputs$planes <- data.frame(
  plane = plane,
  model = sample.int(50L, 5000L, replace = TRUE)[plane]
)

set.seed(206)
inputs$records <- lapply(seq_len(20000), function(i) list(
  id = i,
  name = paste0("record-", i),
  x = round(runif(8), 2),
  tags = sample(letters, 3),
  n = sample.int(100L, 5)
))

set.seed(552)
inputs$adjacent <- local({
  daily <- sample.int(10^6, 289L)
  lapply(seq_len(600L), function(i) {
    daily <<- daily + sample(-2:5, length(daily), replace = TRUE)
    daily
  })
})

inputs$code <- unlist(lapply(
  Filter(is.function, as.list(asNamespace("tools"))),
  deparse
), use.names = FALSE)

set.seed(20)
decimals <- round(runif(n, 0, 100), 2)
decimals[sample(n, 20)] <- 1e9 + 0.5
inputs$outliers <- decimals
inputs$ranges <- rep(c(0, 1e6), each = 16384, length.out = n) + round(runif(n), 1)

set.seed(550)
s <- sample.int(31L * 86400L, n) - 1L
inputs$wall_times <- sprintf(
  "2023-01-%02d %02d:%02d:%02d",
  1L + s %/% 86400L,
  s %/% 3600L %% 24L,
  s %/% 60L %% 60L,
  s %% 60L
)
set.seed(649)
inputs$dates <- format(as.Date("1871-01-01") + sample.int(55883L, n, TRUE) - 1L)

set.seed(648)
inputs$accounts <- sprintf("%.0f", 5e9 + sample.int(50000L, n, replace = TRUE))

set.seed(775)
inputs$groups <- unname(split(seq_len(n), sample.int(40L, n, replace = TRUE)))

set.seed(17)
inputs$phones <- sprintf(
  "(%03d) 555-%04d",
  sample(200:999, n, replace = TRUE),
  sample(0:9999, n, replace = TRUE)
)

set.seed(8)
bytes <- as.raw(sample.int(256L, 16L * 50000L, replace = TRUE) - 1L)
hex <- do.call(paste0, as.data.frame(matrix(format(bytes), ncol = 16, byrow = TRUE)))
uuid <- sub("^(.{8})(.{4})(.{4})(.{4})(.{12})$", "\\1-\\2-\\3-\\4-\\5", hex)
inputs$hex <- ifelse(sample(c(TRUE, FALSE), length(hex), TRUE), hex, uuid)

set.seed(18)
ids <- sprintf("id%07d", sample.int(1e7, n))
inputs$subset <- list(ids, ids[sort(sample(n, n / 2))])

set.seed(19)
inputs$labels <- list(
  sprintf("x%07d", seq_len(1e5)),
  sample(sprintf("label%05d", 1:8000), n, replace = TRUE)
)

set.seed(270)
x <- runif(336776)
inputs$copies <- list(x, x + 0)

set.seed(7)
m <- matrix(rnorm(2e5), nrow = 1000)
inputs$transpose <- list(m, t(m))

set.seed(1)
group <- factor(sample.int(8, 50000, replace = TRUE))
site <- factor(sample.int(5, 50000, replace = TRUE))
inputs$qr <- lm(rnorm(50000) ~ group + site)$qr$qr

# Predictors that are whole numbers and decimals, which leave no two rows
# of the QR matrix equal.
set.seed(459)
visits <- sample.int(60, 50000, replace = TRUE)
price <- round(runif(50000, 1, 90), 2)
inputs$fit <- lm(rnorm(50000) ~ group + visits + price)$qr$qr

# What a fit of those predictors keeps of its arithmetic, with its
# response.
set.seed(642)
response <- round(visits / 7 + price * 0.3 + rnorm(50000), 2)
inputs$model <- c(
  unclass(lm(response ~ group + visits + price))[c("residuals", "effects", "rank", "qr", "df.residual")],
  list(y = response)
)

# A fit with its model frame, whose factors its model matrix has as
# indicators. The frame's terms are left out.
set.seed(694)
region <- sample(state.name[1:20], 50000, replace = TRUE)
inputs$factors <- c(
  unclass(lm(response ~ price + group + region))[c("effects", "rank", "qr", "df.residual")],
  list(model = data.frame(response, price, group, region, stringsAsFactors = FALSE))
)

# What a fit of glm() to those predictors keeps for each observation,
# with what the four vectors follow from. Its family and its terms are
# closures and environments, which are left out.
set.seed(643)
late <- as.double(runif(50000) < plogis(visits / 30 + price / 80 - 0.6))
inputs$glm <- unclass(glm(late ~ group + visits + price, binomial))[c(
  "coefficients", "residuals", "fitted.values", "effects", "R", "rank", "qr", "linear.predictors", "deviance",
  "aic", "null.deviance", "iter", "weights", "prior.weights", "df.residual", "df.null", "y", "converged", "boundary"
)]

set.seed(374)
dose <- sample(1:3000 / 10, 100000, replace = TRUE)
inputs$fitted <- unname(fitted(lm(log(dose) + rnorm(length(dose)) ~ log(dose))))

set.seed(1)
prices <- runif(20000)
inputs$prices <- replicate(3, sample(prices, 100000, replace = TRUE), simplify = FALSE)

set.seed(239)
k <- 50000L
inputs$wide <- rbind(
  seq_len(k),
  rep(1:50, length.out = k),
  sample(0:3, k, replace = TRUE),
  cumsum(sample(0:2, k, replace = TRUE))
)
storage.mode(inputs$wide) <- "integer"

set.seed(272)
table <- data.frame(id = sample(1e5), a = rnorm(1e5), b = rnorm(1e5), c = rnorm(1e5))
inputs$selection <- list(table, table[order(table$id), ])

set.seed(688)
table <- data.frame(
  id = sample(1e5),
  amount = round(rexp(1e5, 0.01), 2),
  city = sample(state.name, 1e5, TRUE),
  account = replicate(1e4, paste(sample(LETTERS, 6, TRUE), collapse = ""))[sample(1e4, 1e5, TRUE)],
  stringsAsFactors = FALSE
)
inputs$customers <- list(table, table[sort(sample(1e5, 8e4)), ])

set.seed(460)
x <- matrix(rnorm(2e5), nrow = 2000)
in_train <- sample(nrow(x), 1600)
inputs$split <- list(x, x[in_train, ], x[-in_train, ])

# The scores that prcomp() keeps, beside the data it was given (#644).
set.seed(644)
measures <- matrix(round(rnorm(4e5, 50, 10), 2), nrow = 8000)
inputs$scores <- list(measures, prcomp(measures, rank. = 10))

# A prediction for new observations, alongside its fit.
set.seed(712)
d <- data.frame(
  x = rnorm(20000), count = sample.int(100, 20000, TRUE),
  group = sample(letters[1:4], 20000, TRUE), y = rnorm(20000),
  stringsAsFactors = FALSE
)
model <- lm(y ~ x + count + group, data = d[1:5000, ])
held <- d[5001:20000, ]
held$value <- predict(model, newdata = held)
inputs$predictions <- list(model, held)

# A unit that follows from the test nine times in ten, and a flag that
# follows from the visit but for one row in twenty (#476).
set.seed(476)
test <- sample(40L, n, replace = TRUE)
visit <- sample(12L, n, replace = TRUE)
inputs$labs <- data.frame(
  test = test,
  visit = visit,
  unit = ifelse(runif(n) < 0.9, test %% 7L, sample(7L, n, replace = TRUE) - 1L),
  flag = as.integer(visit > 6L) + rbinom(n, 1, 0.05)
)

# Visits that start a few common gaps apart and end one of a few common
# durations later, in whole seconds (#486).
set.seed(486)
start <- 1.7e9 + cumsum(sample(c(0, 60, 300, 900, 3600), n, replace = TRUE))
inputs$visits <- data.frame(
  ward = sample(12L, n, replace = TRUE),
  start = .POSIXct(start, tz = "UTC"),
  end = .POSIXct(start + sample(c(900, 1800, 3600), n, replace = TRUE) + sample(0:59, n, replace = TRUE), tz = "UTC")
)

# An actual time before the schedule and delay that can predict it.
set.seed(44)
route <- sample.int(300L, n, TRUE)
slot <- sample.int(1200L, 300L)[route] + 100L
delay <- sample(-18L:18L, n, TRUE)
inputs$arrivals <- data.frame(route, actual = hhmm(slot + delay), planned = hhmm(slot), delay)

# Competing encodings with the compact defaults (#494). The narrower
# grid and shorter decimals above both take a one-column dictionary.
set.seed(5)
inputs$wide_thirds <- sample.int(1000000L, n, replace = TRUE) / 3
set.seed(6)
inputs$six_digits <- signif(rlnorm(n, 0, 4), 6)

set.seed(494)
id <- sample.int(4000L, n, replace = TRUE)
inputs$aircraft <- data.frame(id = id, value = runif(4000L)[id])
inputs$aircraft_list <- as.list(inputs$aircraft)

# The hour with a few especially common minute marks, and four actual
# series of closing prices with small steps.
set.seed(531)
inputs$minutes <- as.double(sample(c(0:59, rep(c(0, 15, 30, 45), 30)), n, replace = TRUE))
inputs$stocks <- datasets::EuStockMarkets

# Cases ---------------------------------------------------------------------

case <- function(
  name,
  mode,
  input,
  switch = NA_character_,
  baseline = mode,
  extra = character()
) {
  list(
    name = name,
    mode = mode,
    input = input,
    switch = switch,
    baseline = baseline,
    extra = extra
  )
}

# The one-column row dictionary takes these inputs with the defaults, so
# their cases turn it off to measure the encoding they were built for.
no_rows <- c(RWS_MATRIX_ROWS = "0")

# Derived columns can also store a difference or an exact copy. Measure
# prediction and payload reuse both with and without that alternative.
no_derived <- c(RWS_DERIVED = "0")

cases <- list(
  case(
    "outlier plan",
    "balanced",
    "outliers",
    baseline = "fast",
    extra = no_rows
  ),
  case("subdivision", "balanced", "ranges", baseline = "fast"),
  case("byte alignment", "balanced", "minutes", "RWS_ALIGN"),
  case("integer differences", "compact", "stocks", "RWS_DELTA"),
  case("integer differences", "balanced", "meter", "RWS_DELTA"),
  case(
    "integer differences",
    "balanced",
    "meter",
    "RWS_DELTA",
    extra = c(RWS_PREDICT = "0")
  ),
  case(
    "prediction: stride",
    "balanced",
    "hourly",
    "RWS_PREDICT",
    extra = no_rows
  ),
  case(
    "prediction: column difference",
    "balanced",
    "departures",
    "RWS_PREDICT"
  ),
  case(
    "prediction: column difference",
    "balanced",
    "departures",
    "RWS_PREDICT",
    extra = no_derived
  ),
  case("decimal prediction", "balanced", "stocks", "RWS_DECIMAL_PREDICTION"),
  case("ordered doubles", "compact", "timestamps", "RWS_ORDERED"),
  case(
    "float32 values",
    "balanced",
    "float32",
    "RWS_FLOAT32",
    extra = no_rows
  ),
  case("float32 strides", "balanced", "float32_grid", "RWS_FLOAT32_STRIDES"),
  case("float32 decimals", "balanced", "float32_tenths", "RWS_FLOAT32_LATTICE"),
  case("grid", "balanced", "thirds", "RWS_GRID", extra = no_rows),
  case("grid", "compact", "thirds", "RWS_GRID"),
  case("grid", "compact", "wide_thirds", "RWS_GRID"),
  case("per-element scales", "compact", "significant", "RWS_SCALES"),
  case("per-element scales", "compact", "six_digits", "RWS_SCALES"),
  case(
    "per-element scales",
    "compact",
    "significant",
    "RWS_SCALES",
    extra = no_rows
  ),
  case("palette", "compact", "palette", "RWS_PALETTE"),
  case("patches", "compact", "counts", "RWS_PATCHES"),
  case("dominant values", "compact", "dominant", "RWS_DOMINANT"),
  case("numeric runs", "compact", "runs", "RWS_RLE"),
  case("missing masks", "compact", "masked", "RWS_MISSING_MASKS"),
  case("missing masks", "compact", "masked_logical", "RWS_MISSING_MASKS"),
  case("linear prediction", "compact", "linear", "RWS_LINEAR"),
  case("mixed radix", "compact", "clock", "RWS_RADIX"),
  case("derived columns", "compact", "derived", "RWS_DERIVED"),
  case("missing terms", "compact", "change", "RWS_MISSING_TERMS"),
  case("scattered changes", "balanced", "changes", "RWS_CHANGES"),
  case("logarithms", "balanced", "returns", "RWS_LOG"),
  case("derived columns: sums", "compact", "sums", "RWS_DERIVED"),
  case("derived columns: quotients", "compact", "quotients", "RWS_DERIVED"),
  case("derived columns: recycled tables", "compact", "recycled", "RWS_DERIVED"),
  case("group lookup", "compact", "aircraft", "RWS_GROUP_LOOKUP"),
  case("group lookup", "compact", "aircraft_list", "RWS_GROUP_LOOKUP"),
  case(
    "group lookup",
    "compact",
    "aircraft_list",
    "RWS_GROUP_LOOKUP",
    extra = c(RWS_CONTEXTS = "0")
  ),
  case("group lookup", "compact", "planes", "RWS_GROUP_LOOKUP"),
  case(
    "group lookup",
    "compact",
    "planes",
    "RWS_GROUP_LOOKUP",
    extra = c(RWS_CONTEXTS = "0")
  ),
  case("records", "balanced", "records", "RWS_RECORDS"),
  case("adjacent columns", "compact", "adjacent", "RWS_ADJACENT"),
  case("level 6 text", "compact", "code", "RWS_TEXT_ZSTD"),
  case("level 6 text", "compact", "hex", "RWS_TEXT_ZSTD"),
  case("text prefix", "compact", "code", "RWS_TEXT_PREFIX"),
  case("timestamp strings", "balanced", "wall_times", "RWS_TIMESTAMPS"),
  case("date strings", "compact", "dates", "RWS_DATES"),
  case("digit strings", "balanced", "accounts", "RWS_DIGITS"),
  case("lists of row numbers", "balanced", "groups", "RWS_PARTITIONS"),
  case("string planes", "balanced", "phones", "RWS_STRING_PLANES"),
  case("hexadecimal keys", "balanced", "hex", "RWS_HEX"),
  case(
    "string deltas",
    "balanced",
    "subset",
    "RWS_STRING_DELTAS",
    extra = c(RWS_DIGITS = "0")
  ),
  case(
    "large dictionaries",
    "compact",
    "labels",
    "RWS_LARGE_DICTIONARIES",
    extra = c(RWS_DIGITS = "0")
  ),
  case("large dictionaries", "compact", "hex", "RWS_LARGE_DICTIONARIES"),
  case("equal payloads", "balanced", "copies", "RWS_DEDUP_PAYLOADS"),
  case(
    "equal payloads",
    "balanced",
    "copies",
    "RWS_DEDUP_PAYLOADS",
    extra = no_derived
  ),
  case("transposed matrices", "balanced", "transpose", "RWS_TRANSPOSE"),
  case(
    "matrix row dictionary",
    "balanced",
    "qr",
    "RWS_MATRIX_ROWS",
    extra = c(RWS_QR = "0")
  ),
  case("one-column row dictionary", "balanced", "fitted", "RWS_MATRIX_ROWS"),
  case("shared numeric dictionaries", "compact", "prices", "RWS_SHARED_DICTIONARIES"),
  case("wide matrices", "compact", "wide", "RWS_MATRIX_ROWS"),
  case("replayed QR matrix", "compact", "fit", "RWS_QR"),
  case("model matrix lookups", "compact", "factors", "RWS_QR_LOOKUPS"),
  case("replayed fit vectors", "compact", "model", "RWS_FIT"),
  case("computed vectors of glm fits", "compact", "glm", "RWS_GLM"),
  case("row maps", "compact", "selection", "RWS_ROW_MAPS"),
  case("character row maps", "compact", "customers", "RWS_STRING_ROW_MAPS"),
  case("matrix selections", "compact", "split", "RWS_MATRIX_SELECTIONS"),
  case("matrix products", "compact", "scores", "RWS_PRODUCTS"),
  case("replayed predictions", "compact", "predictions", "RWS_PREDICTIONS"),
  case("column contexts", "compact", "labs", "RWS_CONTEXTS"),
  case("column steps and differences", "compact", "visits", "RWS_CONTEXT_STEPS"),
  case("column order", "compact", "arrivals", "RWS_COLUMN_ORDER")
)

results <- do.call(rbind, lapply(cases, function(case) {
  message(case$name)
  measure(case, inputs[[case$input]])
}))

print(results, digits = 3, row.names = FALSE)
if (!is.na(output))
  utils::write.csv(results, output, row.names = FALSE)
