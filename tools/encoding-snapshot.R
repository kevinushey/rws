# Refresh the table in vignettes/encodings.Rmd from three runs of
# tools/encodings.R with the same installed writer.
args <- commandArgs(trailingOnly = TRUE)
if (length(args) != 4L)
  stop("usage: Rscript tools/encoding-snapshot.R writer run1.csv run2.csv run3.csv")

runs <- lapply(args[-1L], read.csv, stringsAsFactors = FALSE)
result <- runs[[1L]]
times <- c("save_off", "save_on", "load_off", "load_on")
fixed <- setdiff(names(result), times)
for (run in runs) {
  if (!identical(result[fixed], run[fixed]))
    stop("inputs, switches or results differ across runs")
}

for (field in times) {
  values <- vapply(runs, `[[`, numeric(nrow(result)), field)
  result[[field]] <- round(apply(values, 1L, median), 3L)
}

# Keep the input names for matching the measurements to the script.
labels <- c(
  outliers = "decimals with 20 outliers",
  ranges = "decimals whose range changes",
  minutes = "minutes with frequent quarter hours",
  stocks = "European stock market indices",
  meter = "running total of small steps",
  hourly = "hourly timestamps",
  departures = "delay = actual - scheduled",
  timestamps = "sorted fractional timestamps",
  float32 = "float32 temperatures in hundredths",
  float32_grid = "float32 grid with time first",
  thirds = "integers up to 10,000 divided by 3",
  wide_thirds = "integers up to a million divided by 3",
  significant = "three significant digits",
  six_digits = "six significant digits",
  palette = "1,000 distinct doubles",
  counts = "0 to 15 with 400 large outliers",
  dominant = "95% zeros with scattered random doubles",
  runs = "10,000 measurements repeated 5 to 20 times each",
  heights = "heights in millimeters around their average",
  drift = "a reading that drifts by small steps",
  masked = "10 double vectors sharing NAs",
  masked_logical = "10 logical vectors sharing NAs",
  linear = "width close to length",
  clock = "HHMM times and delays",
  derived = "Fahrenheit from Celsius",
  change = "differences with NAs of their own and of a term",
  returns = "closing prices and their daily log returns",
  changes = "normal doubles and a copy with 1% replaced by NA",
  sums = "response, residuals and fitted values",
  quotients = "batting averages",
  recycled = "a grid and deviations from each cell's mean",
  aircraft = "one random value per aircraft in a data frame",
  aircraft_list = "one random value per aircraft in a list",
  planes = "aircraft model by plane",
  records = "20,000 small records",
  adjacent = "daily counts in 600 short integer columns",
  code = "deparsed functions",
  hex = "mixed keys and UUIDs",
  phones = "phone numbers",
  wall_times = "timestamp strings from one month",
  dates = "date strings from 153 years",
  accounts = "ten-digit account numbers, with repeats",
  subset = "identifiers and a sorted half",
  labels = "8,000 labels after 100,000 strings",
  copies = "`list(x, x + 0)`",
  transpose = "`list(m, t(m))`",
  qr = "QR matrix of a model with two factors",
  fitted = "fitted values for 3,000 doses",
  prices = "three samples from one price list",
  wide = "four rows of 50,000 integers",
  fit = "QR matrix of a model with a factor, a count and a price",
  factors = "effects, QR matrix and variables of a model with two factors and a price",
  model = "residuals, effects, QR matrix and response of such a model",
  glm = "vectors, QR matrix and response of a logistic model of them",
  selection = "table and a sorted copy",
  customers = "table with two character columns and 80% of its rows",
  split = "matrix, training rows and test rows",
  scores = "decimals and their first 10 principal components",
  predictions = "a linear fit and predictions on new rows",
  labs = "units by test and flags by visit",
  visits = "visits with common gaps and durations",
  arrivals = "arrival before scheduled time and delay"
)

result$description <- unname(labels[result$input])
stopifnot(!anyNA(result$description))
result$writer <- args[[1L]]
result$saved <- result$changed <- NULL
write.csv(result, "vignettes/encodings.csv", row.names = FALSE)
